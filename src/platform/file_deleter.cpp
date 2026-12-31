#include "platform/file_deleter.h"

#include "core/reload_queue.h"
#include "core/utf8.h"
#include "platform/folder_reader.h"
#include "platform/handles.h"
#include "platform/latest_runner.h"
#include "platform/location.h"
#include "platform/win_error.h"

#include <windows.h>
#include <winternl.h> // cfapi.h が使う NTSTATUS

#include <cfapi.h>
#include <shellapi.h>
#include <shobjidl.h>
#include <wrl/client.h>
#include <wrl/implements.h>

#include <algorithm>
#include <exception>
#include <thread>

using Microsoft::WRL::ComPtr;

namespace iv {

namespace {

// 結果が分かっている失敗だけ、理由を区別する
LoadError ReasonOf(DWORD code, LocationKind location)
{
    const LoadError reason = ClassifyError(code, location);
    return reason == LoadError::None ? LoadError::ReadFailed : reason;
}

// ごみ箱を使えるか。ネットワークとリムーバブルドライブにはない
bool HasRecycleBin(const std::wstring& folder)
{
    if (GetLocationKind(folder) != LocationKind::Fixed) return false;
    wchar_t root[MAX_PATH + 1]{};
    if (!GetVolumePathNameW(folder.c_str(), root, MAX_PATH)) {
        LogFailure("GetVolumePathNameW", GetLastError());
        return false;
    }
    SHQUERYRBINFO info{sizeof info};
    return GetDriveTypeW(root) == DRIVE_FIXED && SUCCEEDED(SHQueryRecycleBinW(root, &info));
}

// クラウドと同期しているフォルダーか
bool IsCloudFolder(const std::wstring& folder)
{
    static const HMODULE library = LoadLibraryExW(L"cldapi.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32); // 起動を遅らせないよう、使うときに読む
    if (!library) return false;
    static const auto query = reinterpret_cast<decltype(&CfGetSyncRootInfoByPath)>(reinterpret_cast<void*>(GetProcAddress(library, "CfGetSyncRootInfoByPath")));
    CF_SYNC_ROOT_BASIC_INFO info{};
    return query && SUCCEEDED(query(folder.c_str(), CF_SYNC_ROOT_INFO_BASIC, &info, sizeof info, nullptr));
}

enum class Found { Same, Changed, Missing, Failed };

// 消すファイルを開き、印を付けたときのままかを確かめる。開いている間は、ほかのアプリは書き換えられない。
struct Target {
    Target(const std::wstring& path, const FileMark& mark, DWORD access, LocationKind location)
        // リンクなら、指す先ではなくリンク自体を開く
        : path(path), file(CreateFileW(ExtendedPath(path).c_str(), access, FILE_SHARE_READ | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, FILE_FLAG_OPEN_REPARSE_POINT, nullptr))
    {
        if (file) {
            Compare(mark, location);
            return;
        }
        const DWORD code = GetLastError();
        if (code == ERROR_FILE_NOT_FOUND) found = Found::Missing;
        else Fail("CreateFileW", code, location);
    }
    void Compare(const FileMark& mark, LocationKind location)
    {
        BY_HANDLE_FILE_INFORMATION info{};
        FILE_ATTRIBUTE_TAG_INFO tag{};
        if (!GetFileInformationByHandle(file.Get(), &info)) return Fail("GetFileInformationByHandle", GetLastError(), location);
        if ((info.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) && !GetFileInformationByHandleEx(file.Get(), FileAttributeTagInfo, &tag, sizeof tag))
            return Fail("GetFileInformationByHandleEx", GetLastError(), location);
        const uint64_t bytes = uint64_t{info.nFileSizeHigh} << 32 | info.nFileSizeLow,
                       modified = uint64_t{info.ftLastWriteTime.dwHighDateTime} << 32 | info.ftLastWriteTime.dwLowDateTime;
        const bool plain = !(info.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) && !IsReparseTagNameSurrogate(tag.ReparseTag);
        found = plain && bytes == mark.bytes && modified == mark.modified ? Found::Same : Found::Changed;
    }
    void Fail(const char* api, DWORD code, LocationKind location)
    {
        LogFailure(api, code, path.c_str());
        found = Found::Failed;
        reason = ReasonOf(code, location);
    }

    std::wstring path;
    UniqueHandle file;
    Found found = Found::Failed;
    LoadError reason = LoadError::None;
};

// 確かめたファイルを、開いたまま消す。間に入れ替わったファイルを消すことはない。
Target DeletePermanently(const std::wstring& path, const FileMark& mark, LocationKind location)
{
    Target target(path, mark, DELETE | FILE_READ_ATTRIBUTES, location);
    if (target.found != Found::Same) return target;
    FILE_DISPOSITION_INFO disposition{TRUE};
    if (!SetFileInformationByHandle(target.file.Get(), FileDispositionInfo, &disposition, sizeof disposition)) target.Fail("SetFileInformationByHandle", GetLastError(), location);
    return target;
}

// ごみ箱へ移せないものを、完全に消される前に止める。
class RecycleSink : public Microsoft::WRL::RuntimeClass<Microsoft::WRL::RuntimeClassFlags<Microsoft::WRL::ClassicCom>, IFileOperationProgressSink> {
public:
    HRESULT Result() const { return result_; }

    IFACEMETHODIMP PreDeleteItem(DWORD flags, IShellItem*) override
    {
        if (flags & TSF_DELETE_RECYCLE_IF_POSSIBLE) return S_OK;
        result_ = E_ABORT;
        return E_ABORT;
    }
    IFACEMETHODIMP PostDeleteItem(DWORD, IShellItem*, HRESULT result, IShellItem*) override
    {
        result_ = result;
        return S_OK;
    }
    IFACEMETHODIMP StartOperations() override { return S_OK; }
    IFACEMETHODIMP FinishOperations(HRESULT) override { return S_OK; }
    IFACEMETHODIMP PreRenameItem(DWORD, IShellItem*, LPCWSTR) override { return E_ABORT; }
    IFACEMETHODIMP PostRenameItem(DWORD, IShellItem*, LPCWSTR, HRESULT, IShellItem*) override { return S_OK; }
    IFACEMETHODIMP PreMoveItem(DWORD, IShellItem*, IShellItem*, LPCWSTR) override { return E_ABORT; }
    IFACEMETHODIMP PostMoveItem(DWORD, IShellItem*, IShellItem*, LPCWSTR, HRESULT, IShellItem*) override { return S_OK; }
    IFACEMETHODIMP PreCopyItem(DWORD, IShellItem*, IShellItem*, LPCWSTR) override { return E_ABORT; }
    IFACEMETHODIMP PostCopyItem(DWORD, IShellItem*, IShellItem*, LPCWSTR, HRESULT, IShellItem*) override { return S_OK; }
    IFACEMETHODIMP PreNewItem(DWORD, IShellItem*, LPCWSTR) override { return E_ABORT; }
    IFACEMETHODIMP PostNewItem(DWORD, IShellItem*, LPCWSTR, LPCWSTR, DWORD, HRESULT, IShellItem*) override { return S_OK; }
    IFACEMETHODIMP UpdateProgress(UINT, UINT) override { return S_OK; }
    IFACEMETHODIMP ResetTimer() override { return S_OK; }
    IFACEMETHODIMP PauseTimer() override { return S_OK; }
    IFACEMETHODIMP ResumeTimer() override { return S_OK; }

private:
    HRESULT result_ = E_FAIL; // 消したと分かるまでは、失敗とする
};

HRESULT MoveToRecycleBin(const std::wstring& path)
{
    ComPtr<IFileOperation> operation;
    ComPtr<IShellItem> item;
    const ComPtr<RecycleSink> sink = Microsoft::WRL::Make<RecycleSink>();
    if (!sink) return E_OUTOFMEMORY;
    HRESULT hr = CoCreateInstance(CLSID_FileOperation, nullptr, CLSCTX_ALL, IID_PPV_ARGS(&operation));
    if (SUCCEEDED(hr))
        hr = operation->SetOperationFlags(FOF_ALLOWUNDO | FOF_NOCONFIRMATION | FOF_SILENT | FOF_NOERRORUI | FOF_NO_CONNECTED_ELEMENTS | FOFX_RECYCLEONDELETE | FOFX_EARLYFAILURE);
    if (SUCCEEDED(hr)) hr = SHCreateItemFromParsingName(path.c_str(), nullptr, IID_PPV_ARGS(&item));
    if (SUCCEEDED(hr)) hr = operation->DeleteItem(item.Get(), sink.Get());
    if (SUCCEEDED(hr)) hr = operation->PerformOperations();
    return FAILED(sink->Result()) || SUCCEEDED(hr) ? sink->Result() : hr;
}

Target Recycle(const std::wstring& path, const FileMark& mark, LocationKind location)
{
    // 移し終えるまで開いておき、確かめた後に入れ替えられないようにする
    Target target(path, mark, FILE_READ_DATA | FILE_READ_ATTRIBUTES, location);
    if (target.found != Found::Same) return target;
    if (const HRESULT hr = MoveToRecycleBin(path); FAILED(hr)) {
        LogFailure("IFileOperation", static_cast<DWORD>(hr), path.c_str());
        const LoadError reason = HRESULT_FACILITY(hr) == FACILITY_WIN32 ? ClassifyError(static_cast<DWORD>(HRESULT_CODE(hr)), location) : LoadError::NotRecycled;
        target.found = Found::Failed;
        target.reason = hr == COPYENGINE_E_SHARING_VIOLATION_SRC ? LoadError::InUse
                        : hr == COPYENGINE_E_ACCESS_DENIED_SRC   ? LoadError::AccessDenied
                        : reason == LoadError::ReadFailed        ? LoadError::NotRecycled
                                                                 : reason;
    }
    return target;
}

template <class Delete>
DeletionResult DeleteEach(const std::wstring& folder, const std::vector<FileMark>& targets, const std::function<void()>& advanced, const std::stop_token& stop, Delete&& remove)
{
    DeletionResult result;
    result.deleted.reserve(targets.size()); // 消した後に、記録できなくなることを防ぐ
    const LocationKind location = GetLocationKind(folder);
    for (size_t i = 0; i < targets.size(); ++i) {
        const IoCancelScope cancel(stop);
        if (stop.stop_requested()) {
            result.stopped = true;
            break;
        }
        const FileMark& mark = targets[i];
        std::string name = mark.name;
        const std::wstring wide = ToWide(name);
        if (wide.find_first_of(L"\\/:") != std::wstring::npos) { // フォルダーの外は、決して消さない
            ++result.failed;
            advanced();
            continue;
        }
        const Target target = remove(JoinPath(folder, wide), mark, location);
        if (target.found == Found::Failed && stop.stop_requested()) { // 中止の要求で打ち切った
            result.stopped = true;
            break;
        }
        switch (target.found) {
        case Found::Same: result.deleted.push_back(std::move(name)); break;
        case Found::Changed: result.changed.push_back(std::move(name)); break;
        case Found::Missing: result.missing.push_back(std::move(name)); break;
        case Found::Failed:
            ++result.failed;
            if (result.reason == LoadError::None) result.reason = target.reason;
            if (IsConnectionError(target.reason)) { // 残りも同じ結果になるので、1件ずつ待たない
                result.failed += targets.size() - i - 1;
                return result;
            }
            break;
        }
        advanced();
    }
    return result;
}

} // namespace

DeletionPlan PlanDeletion(const std::wstring& folder, const std::vector<FileMark>& marks, const std::stop_token& stop)
{
    try {
        DeletionPlan plan = SelectTargets(std::make_shared<const std::vector<PageInfo>>(ReadFolder(folder, stop)), marks);
        const IoCancelScope cancel(stop);
        plan.readConcurrency = ReadConcurrency(folder);
        plan.method = HasRecycleBin(folder) ? DeleteMethod::Recycle : DeleteMethod::Permanent;
        plan.cloud = std::ranges::any_of(*plan.pages, &PageInfo::notDownloaded) || IsCloudFolder(folder);
        return plan;
    } catch (const LoadFailure& e) {
        DeletionPlan failed;
        failed.error = e.Reason();
        return failed;
    }
}

DeletionResult DeleteFiles(const std::wstring& folder, const std::vector<FileMark>& targets, DeleteMethod method, const std::function<void()>& advanced,
                           const std::stop_token& stop)
{
    if (method == DeleteMethod::Permanent) return DeleteEach(folder, targets, advanced, stop, DeletePermanently);

    // ごみ箱へ移す処理は、STA のスレッドで行う決まりになっている
    DeletionResult result;
    std::exception_ptr failure;
    std::thread worker([&] {
        const HRESULT com = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
        try {
            if (FAILED(com)) {
                LogFailure("CoInitializeEx", static_cast<DWORD>(com));
                result.failed = targets.size();
                result.reason = LoadError::NotRecycled;
            } else {
                result = DeleteEach(folder, targets, advanced, stop, Recycle);
            }
        } catch (...) {
            failure = std::current_exception();
        }
        if (SUCCEEDED(com)) CoUninitialize();
    });
    worker.join();
    if (failure) std::rethrow_exception(failure);
    return result;
}

} // namespace iv
