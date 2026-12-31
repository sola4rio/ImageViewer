#include "ui/settings_dialog.h"

#include "core/amount_text.h"
#include "core/utf8.h"
#include "platform/copy_folder.h"
#include "platform/folder_reader.h"
#include "ui/confirm.h"
#include "ui/folder_picker.h"
#include "ui/resource.h"
#include "ui/theme.h"
#include "ui/window.h"

#include <commctrl.h>
#include <initguid.h> // PROPID_ACC_NAME の実体を、ここに置く
#include <oleacc.h>
#include <wrl/client.h>

#include <algorithm>
#include <array>
#include <filesystem>
#include <memory>
#include <mutex>
#include <thread>

namespace iv {

namespace {

constexpr UINT kCheckedMessage = WM_APP + 20; // 結果は Check が持つので、引数は使わない
constexpr int kAmountDigits = 9;
constexpr UINT_PTR kUsageTimer = 1;
constexpr UINT kUsageIntervalMs = 1000, kBusyIntervalMs = 100; // 後者は、全削除か更新の確認の間

struct Text {
    int control;
    UINT text;
};
constexpr Text kTexts[] = {
    {IDC_PRELOAD_HEADING, IDS_PRELOAD_HEADING}, {IDC_MEMORY_LABEL, IDS_MEMORY_LABEL}, {IDC_COPY_HEADING, IDS_COPY_HEADING},
    {IDC_COPY, IDS_COPY_ENABLED}, {IDC_FOLDER_LABEL, IDS_FOLDER_LABEL}, {IDC_BROWSE, IDS_BROWSE},
    {IDC_CAPACITY_LABEL, IDS_CAPACITY_LABEL}, {IDC_DAYS_LABEL, IDS_DAYS_LABEL}, {IDC_KEEP_RATING_LABEL, IDS_KEEP_RATING_LABEL}, {IDC_SHRINK, IDS_SHRINK},
    {IDC_SHRINK_NOTE, IDS_SHRINK_NOTE}, {IDC_SHRINK_SIZE_LABEL, IDS_SHRINK_SIZE_LABEL}, {IDC_SHRINK_TIMES, IDS_SHRINK_TIMES},
    {IDC_HISTORY_HEADING, IDS_HISTORY}, {IDC_HISTORY_DAYS_LABEL, IDS_HISTORY_DAYS_LABEL},
    {IDC_HISTORY_DAYS_NOTE, IDS_HISTORY_DAYS_NOTE}, {IDOK, IDS_OK}, {IDCANCEL, IDS_CANCEL},
};
// 数値の欄と、その値を選ぶスライダー
struct Amount {
    int edit, slider;
    UINT label;
    uint64_t step;
    int page; // PageUp、PageDown と、溝を押したときに動く数
};
constexpr Amount kAmounts[] = {
    {IDC_MEMORY, IDC_MEMORY_SLIDER, IDS_MEMORY_LABEL, 256, 4},
    {IDC_CAPACITY, IDC_CAPACITY_SLIDER, IDS_CAPACITY_LABEL, 10, 5},
    {IDC_DAYS, IDC_DAYS_SLIDER, IDS_DAYS_LABEL, 1, 7},
    {IDC_HISTORY_DAYS, IDC_HISTORY_DAYS_SLIDER, IDS_HISTORY_DAYS_LABEL, 1, 7},
};
// 複製をオフにすると変えられないもの
constexpr int kCopyControls[] = {IDC_FOLDER_LABEL, IDC_FOLDER, IDC_BROWSE, IDC_CAPACITY_LABEL, IDC_CAPACITY, IDC_CAPACITY_SLIDER, IDC_CAPACITY_RANGE,
                                 IDC_DAYS_LABEL, IDC_DAYS, IDC_DAYS_SLIDER, IDC_DAYS_RANGE, IDC_KEEP_RATING_LABEL, IDC_KEEP_RATING, IDC_SHRINK};
// 縮小しなければ、変えられないもの
constexpr int kShrinkControls[] = {IDC_SHRINK_SIZE_LABEL, IDC_SHRINK_SIZE, IDC_SHRINK_NOTE};
constexpr int kSideControls[] = {IDC_SHRINK_WIDTH, IDC_SHRINK_TIMES, IDC_SHRINK_HEIGHT};

// 見出しの文字から、アクセスキーを除く
std::wstring LabelName(UINT label)
{
    std::wstring name = LoadText(label);
    name.resize(std::min(name.size(), name.find(L"(&")));
    return name;
}

// スライダーは、選ばれたことを親に知らせない。太い枠を描き直させる
LRESULT CALLBACK SliderProc(HWND hwnd, UINT message, WPARAM wParam, LPARAM lParam, UINT_PTR id, DWORD_PTR) noexcept
{
    if (message == WM_SETFOCUS || message == WM_KILLFOCUS) InvalidateRect(GetParent(hwnd), nullptr, TRUE);
    if (message == WM_NCDESTROY) RemoveWindowSubclass(hwnd, SliderProc, id);
    return DefSubclassProc(hwnd, message, wParam, lParam);
}

UINT ProblemText(FolderProblem problem)
{
    switch (problem) {
    case FolderProblem::Invalid: return IDS_FOLDER_INVALID;
    case FolderProblem::Network: return IDS_FOLDER_NETWORK;
    case FolderProblem::Overlap: return IDS_FOLDER_OVERLAP;
    default: return IDS_FOLDER_NOT_WRITABLE;
    }
}

bool ConfirmClearCopies(HWND owner, const CopyStore::Storage& used, size_t unreachable)
{
    std::wstring detail = FormatText(IDS_CLEAR_CONFIRM_DETAIL, {ToWide(FormatBytes(used.bytes)), ToWide(FormatCount(used.count))});
    if (unreachable > 0) detail = FormatText(IDS_CLEAR_CONFIRM_UNREACHABLE, {ToWide(FormatCount(unreachable))}) + L"\n\n" + detail;
    return Confirm(owner, LoadText(IDS_SETTINGS), LoadText(IDS_CLEAR_CONFIRM), detail, LoadText(IDS_CLEAR_CONFIRM_CLEAR));
}

class SettingsDialog {
public:
    explicit SettingsDialog(const SettingsContext& context) : context_(context) {}

    std::optional<Settings> Show(HWND owner)
    {
        const INT_PTR result = DialogBoxParamW(GetModuleHandleW(nullptr), MAKEINTRESOURCEW(IDD_SETTINGS), owner, Proc, reinterpret_cast<LPARAM>(this));
        if (result == -1) LogFailure("DialogBoxParamW", GetLastError());
        return result == IDOK ? std::optional(std::move(edited_)) : std::nullopt;
    }

private:
    // 裏で保存先を確かめた結果。画面を閉じた後に届いても、触れる先が残るようにする
    struct Check {
        std::mutex mutex;
        std::optional<FolderProblem> result;
        bool failed = false;
    };

    static INT_PTR CALLBACK Proc(HWND hwnd, UINT message, WPARAM wParam, LPARAM lParam) noexcept
    {
        if (message == WM_INITDIALOG) {
            SetWindowLongPtrW(hwnd, GWLP_USERDATA, lParam);
            reinterpret_cast<SettingsDialog*>(lParam)->hwnd_ = hwnd;
        }
        auto* self = reinterpret_cast<SettingsDialog*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
        if (!self) return FALSE;
        if (message == WM_NCDESTROY) {
            SetWindowLongPtrW(hwnd, GWLP_USERDATA, 0);
            self->hwnd_ = nullptr;
            return FALSE;
        }
        try {
            return self->OnMessage(message, wParam, lParam);
        } catch (const std::exception& e) { // 確定せずに続けられる
            LogFailure(e.what(), 0);
        }
        return FALSE;
    }

    INT_PTR OnMessage(UINT message, WPARAM wParam, LPARAM lParam)
    {
        switch (message) {
        case WM_INITDIALOG: Fill(); return TRUE;
        case WM_COMMAND: OnCommand(LOWORD(wParam), HIWORD(wParam)); return TRUE;
        case kCheckedMessage: OnChecked(); return TRUE;
        case WM_TIMER:
            UpdateUsage();
            ShowUpdate();
            return TRUE;
        case WM_HSCROLL: OnSlider(reinterpret_cast<HWND>(lParam)); return TRUE;
        case WM_DESTROY:
            for (const Amount& amount : kAmounts) ClearAccessibleName(amount.slider);
            for (const int id : {IDC_SHRINK_WIDTH, IDC_SHRINK_HEIGHT}) ClearAccessibleName(id);
            return FALSE;
        case WM_ERASEBKGND: {
            const auto dc = reinterpret_cast<HDC>(wParam);
            RECT client{};
            GetClientRect(hwnd_, &client);
            FillRect(dc, &client, GetSysColorBrush(COLOR_BTNFACE));
            if (const HWND focus = GetFocus(); focus && IsChild(hwnd_, focus)) DrawFocusFrame(dc, hwnd_, focus, kFocusOnLight);
            SetWindowLongPtrW(hwnd_, DWLP_MSGRESULT, 1);
            return TRUE;
        }
        default: return FALSE;
        }
    }

    HWND Item(int id) const { return GetDlgItem(hwnd_, id); }
    void SetText(int id, const std::wstring& text) const { SetWindowTextW(Item(id), text.c_str()); }
    // 書き直すたびにちらつき、読み上げ直されるのを防ぐ
    void SetChangedText(int id, const std::wstring& text) const
    {
        if (GetText(id) != text) SetText(id, text);
    }
    void Announce(const std::wstring& message) const
    {
        SetText(IDC_MESSAGE, message);
        NotifyWinEvent(EVENT_SYSTEM_ALERT, Item(IDC_MESSAGE), OBJID_CLIENT, CHILDID_SELF); // 読み上げる
    }
    std::wstring GetText(int id) const
    {
        std::wstring text(static_cast<size_t>(GetWindowTextLengthW(Item(id))) + 1, L'\0');
        text.resize(static_cast<size_t>(GetWindowTextW(Item(id), text.data(), static_cast<int>(text.size()))));
        return text;
    }
    bool Checked(int id) const { return IsDlgButtonChecked(hwnd_, id) == BST_CHECKED; }

    void Fill()
    {
        const Settings& settings = context_.settings;
        SetWindowTextW(hwnd_, LoadText(IDS_SETTINGS).c_str());
        for (const Text& text : kTexts) SetText(text.control, LoadText(text.text));
        const auto amount = [this](int control, uint64_t value, int rangeControl, UINT rangeText, Range range) {
            SendMessageW(Item(control), EM_LIMITTEXT, kAmountDigits, 0);
            SetText(control, std::to_wstring(value));
            SetText(rangeControl, FormatText(rangeText, {std::to_wstring(range.min), std::to_wstring(range.max)}));
        };
        PrepareSliders(); // 数値を入れると、位置が決まる
        const uint64_t memory = settings.memoryMb ? std::clamp(settings.memoryMb, context_.memoryRange.min, context_.memoryRange.max) : context_.defaultMemoryMb;
        amount(IDC_MEMORY, memory, IDC_MEMORY_RANGE, IDS_MEMORY_RANGE, context_.memoryRange);
        amount(IDC_CAPACITY, settings.copyGb, IDC_CAPACITY_RANGE, IDS_CAPACITY_RANGE, kCopyGbRange);
        amount(IDC_DAYS, settings.copyDays, IDC_DAYS_RANGE, IDS_DAYS_RANGE, kCopyDaysRange);
        amount(IDC_HISTORY_DAYS, settings.historyDays, IDC_HISTORY_DAYS_RANGE, IDS_DAYS_RANGE, kHistoryDaysRange);
        SendMessageW(Item(IDC_FOLDER), EM_SETCUEBANNER, TRUE, reinterpret_cast<LPARAM>(LoadText(IDS_FOLDER_DEFAULT).c_str())); // 空なら、アプリの保存領域
        SetText(IDC_FOLDER, ToWide(settings.copyFolder));
        CheckDlgButton(hwnd_, IDC_COPY, settings.copy ? BST_CHECKED : BST_UNCHECKED);
        CheckDlgButton(hwnd_, IDC_SHRINK, settings.shrink ? BST_CHECKED : BST_UNCHECKED);
        PrepareRatings();
        PrepareSizes();
        EnableControls(true);
        ShowUpdate();
        UpdateUsage();
    }

    SliderScale ScaleOf(const Amount& amount) const
    {
        const Range range = amount.edit == IDC_MEMORY ? context_.memoryRange : amount.edit == IDC_CAPACITY ? kCopyGbRange : amount.edit == IDC_DAYS ? kCopyDaysRange : kHistoryDaysRange;
        return {range, amount.step};
    }

    void PrepareSliders()
    {
        if (const HRESULT hr = CoCreateInstance(__uuidof(CAccPropServices), nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&names_)); FAILED(hr))
            LogFailure("CoCreateInstance(CAccPropServices)", static_cast<DWORD>(hr)); // 読み上げに名前が出ないだけなので、続ける
        for (const Amount& amount : kAmounts) {
            const HWND slider = Item(amount.slider);
            SendMessageW(slider, TBM_SETRANGEMAX, FALSE, static_cast<LPARAM>(ScaleOf(amount).Last()));
            SendMessageW(slider, TBM_SETPAGESIZE, 0, amount.page);
            if (!SetWindowSubclass(slider, SliderProc, 0, 0)) LogFailure("SetWindowSubclass", GetLastError());
            SetAccessibleName(amount.slider, amount.label);
        }
    }
    void SetAccessibleName(int id, UINT label) const
    {
        if (names_) names_->SetHwndPropStr(Item(id), static_cast<DWORD>(OBJID_CLIENT), CHILDID_SELF, PROPID_ACC_NAME, LabelName(label).c_str());
    }
    void ClearAccessibleName(int id) const
    {
        const MSAAPROPID name = PROPID_ACC_NAME;
        if (names_) names_->ClearHwndProps(Item(id), static_cast<DWORD>(OBJID_CLIENT), CHILDID_SELF, &name, 1);
    }

    // 1つ加えるたびに、開いたときの大きさを計算し直して画面を開くのが遅くならないよう、加える間は1行分にしておく
    static void FillList(HWND list, const std::vector<std::wstring>& texts)
    {
        const LRESULT visible = SendMessageW(list, CB_GETMINVISIBLE, 0, 0);
        SendMessageW(list, WM_SETREDRAW, FALSE, 0);
        SendMessageW(list, CB_SETMINVISIBLE, 1, 0);
        for (const std::wstring& text : texts) SendMessageW(list, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(text.c_str()));
        SendMessageW(list, CB_SETMINVISIBLE, static_cast<WPARAM>(visible), 0);
        SendMessageW(list, WM_SETREDRAW, TRUE, 0);
    }

    // 一覧の番号が、そのまま Settings::keepRating になる
    void PrepareRatings() const
    {
        const HWND list = Item(IDC_KEEP_RATING);
        std::vector<std::wstring> texts{LoadText(IDS_KEEP_RATING_NONE)};
        for (int rating = 1; rating <= 5; ++rating) texts.push_back(FormatText(rating < 5 ? IDS_KEEP_RATING_FROM : IDS_RATING_SHORT, {std::to_wstring(rating)}));
        FillList(list, texts);
        SendMessageW(list, CB_SETCURSEL, static_cast<WPARAM>(context_.settings.keepRating), 0);
    }

    // 縮小する大きさの一覧を作り、今の大きさを選ぶ。まだ選んでいなければ、一番大きいモニターにする
    void PrepareSizes()
    {
        const HWND list = Item(IDC_SHRINK_SIZE);
        const Settings& settings = context_.settings;
        sizes_ = ShrinkChoices(context_.monitors);
        std::vector<std::wstring> texts;
        for (const ShrinkChoice& choice : sizes_)
            texts.push_back(FormatText(choice.monitor ? IDS_SHRINK_MONITOR : IDS_SHRINK_COMMON, {std::to_wstring(choice.size.width), std::to_wstring(choice.size.height)}));
        texts.push_back(LoadText(IDS_SHRINK_CUSTOM));
        FillList(list, texts);
        const Size size = settings.shrink || settings.shrinkSize.width ? ShrinkArea(settings) : sizes_.front().size;
        SendMessageW(list, CB_SETCURSEL, static_cast<WPARAM>(std::ranges::find(sizes_, size, &ShrinkChoice::size) - sizes_.begin()), 0); // なければ、最後の「数値で指定」
        for (const int id : {IDC_SHRINK_WIDTH, IDC_SHRINK_HEIGHT}) SendMessageW(Item(id), EM_LIMITTEXT, kAmountDigits, 0);
        SetAccessibleName(IDC_SHRINK_WIDTH, IDS_SHRINK_WIDTH);
        SetAccessibleName(IDC_SHRINK_HEIGHT, IDS_SHRINK_HEIGHT);
        ShowSides(size);
    }
    void ShowSides(Size size) const
    {
        SetText(IDC_SHRINK_WIDTH, std::to_wstring(size.width));
        SetText(IDC_SHRINK_HEIGHT, std::to_wstring(size.height));
    }
    // 選んだ項目の番号。「数値で指定」なら sizes_.size()
    size_t ChosenSize() const { return std::min(sizes_.size(), static_cast<size_t>(SendMessageW(Item(IDC_SHRINK_SIZE), CB_GETCURSEL, 0, 0))); }
    void OnSizeChosen()
    {
        if (const size_t chosen = ChosenSize(); chosen < sizes_.size()) ShowSides(sizes_[chosen].size); // 数値で指定するときは、今の値から直せる
        EnableControls(true);
        if (!check_) SetText(IDC_MESSAGE, {});
    }

    // 数値に合わせて、スライダーを動かす。範囲の外なら、そのままにする
    void MoveSlider(int edit)
    {
        const auto amount = std::ranges::find(kAmounts, edit, &Amount::edit);
        if (amount == std::end(kAmounts)) return;
        const SliderScale scale = ScaleOf(*amount);
        const std::optional<uint64_t> value = ParseAmount(ToUtf8(GetText(edit)), scale.range);
        if (!value) return;
        size_t& position = positions_[static_cast<size_t>(amount - std::begin(kAmounts))];
        position = scale.PositionOf(*value);
        SendMessageW(Item(amount->slider), TBM_SETPOS, TRUE, static_cast<LPARAM>(position));
    }
    // スライダーを動かしたら、数値を変える。触れただけで動いていなければ、刻みの間の値を残す
    void OnSlider(HWND slider)
    {
        const auto amount = std::ranges::find_if(kAmounts, [&](const Amount& a) { return Item(a.slider) == slider; });
        if (amount == std::end(kAmounts)) return;
        const auto position = static_cast<size_t>(SendMessageW(slider, TBM_GETPOS, 0, 0));
        if (position != positions_[static_cast<size_t>(amount - std::begin(kAmounts))]) SetText(amount->edit, std::to_wstring(ScaleOf(*amount).ValueAt(position)));
    }

    // 先読みの使用量と、複製の使用量か全削除の進み具合を示す。
    void UpdateUsage()
    {
        if (context_.preloadUsed) {
            const PreloadUsage preload = context_.preloadUsed();
            SetChangedText(IDC_MEMORY_USAGE, FormatText(IDS_MEMORY_USAGE, {ToWide(FormatBytes(preload.used)), ToWide(FormatBytes(preload.limit))}));
        }
        const CopyStore::Storage used = context_.copiesUsed ? context_.copiesUsed() : CopyStore::Storage{0, 0, true};
        const std::wstring count = ToWide(FormatCount(used.count));
        SetChangedText(IDC_COPY_USAGE, used.clearing ? FormatText(IDS_CLEARING, {count})
                                       : used.counted ? FormatText(IDS_COPY_USAGE, {ToWide(FormatBytes(used.bytes)), count})
                                                      : LoadText(IDS_COPY_COUNTING));
        SetChangedText(IDC_CLEAR_COPIES, LoadText(used.clearing ? IDS_CLEAR_STOP : IDS_CLEAR_COPIES));
        const HWND button = Item(IDC_CLEAR_COPIES);
        const bool enabled = used.clearing || (used.counted && used.count > 0);
        if (!enabled && GetFocus() == button) SendMessageW(hwnd_, WM_NEXTDLGCTL, 0, FALSE); // 無効にする前に、フォーカスを移す
        EnableWindow(button, enabled);
        if (clearing_ && !used.clearing && !check_) {
            if (used.left > 0) Announce(FormatText(IDS_CLEAR_LEFT, {ToWide(FormatCount(used.left))}));
            else Announce(LoadText(used.failed ? IDS_CLEAR_FAILED : cancelled_ ? IDS_CLEAR_STOPPED : IDS_CLEARED));
        }
        clearing_ = used.clearing;
        SetInterval();
    }

    void SetInterval()
    {
        const UINT interval = clearing_ || update_.status == UpdateStatus::Checking || update_.opening ? kBusyIntervalMs : kUsageIntervalMs;
        if (interval != interval_ && SetTimer(hwnd_, kUsageTimer, interval, nullptr)) interval_ = interval;
    }

    // 版と、更新の様子を示す。
    void ShowUpdate()
    {
        const UpdateState state = context_.update ? context_.update() : UpdateState{};
        const std::wstring version = ToWide(context_.version);
        const auto text = [&] {
            switch (state.status) {
            case UpdateStatus::NotInstalled: return FormatText(IDS_VERSION_NOT_INSTALLED, {version});
            case UpdateStatus::Checking: return FormatText(IDS_VERSION_CHECKING, {version});
            case UpdateStatus::Latest: return FormatText(IDS_VERSION_LATEST, {version});
            case UpdateStatus::Available: return FormatText(IDS_VERSION_AVAILABLE, {version, ToWide(FormatVersion(state.latest))});
            case UpdateStatus::Unreachable: return FormatText(IDS_VERSION_UNREACHABLE, {version});
            default: return FormatText(IDS_VERSION, {version});
            }
        };
        SetChangedText(IDC_UPDATE_STATUS, text());
        SetChangedText(IDC_UPDATE, LoadText(state.status == UpdateStatus::Available ? IDS_UPDATE_OPEN : IDS_UPDATE_CHECK));
        EnableWindow(Item(IDC_UPDATE), state.status != UpdateStatus::NotInstalled);
        if (update_.status == UpdateStatus::Checking && state.status != UpdateStatus::Checking) NotifyWinEvent(EVENT_SYSTEM_ALERT, Item(IDC_UPDATE_STATUS), OBJID_CLIENT, CHILDID_SELF); // 読み上げる
        if (update_.opening && state.openFailed && !check_) Announce(LoadText(IDS_UPDATE_NOT_OPENED));
        update_ = state;
        SetInterval();
    }

    // 確かめるか、見つかっていれば更新の画面を開く。
    void Update()
    {
        if (!context_.checkUpdate || !context_.startUpdate) return;
        if (!check_) SetText(IDC_MESSAGE, {});
        if (update_.status == UpdateStatus::Available) context_.startUpdate();
        else context_.checkUpdate();
        ShowUpdate();
    }

    // 複製を消し始めるか、途中で止める。
    void ClearCopies()
    {
        if (!context_.copiesUsed || !context_.clearCopies || !context_.cancelClearing) return;
        CopyStore::Storage used = context_.copiesUsed();
        if (used.clearing) {
            cancelled_ = true;
            context_.cancelClearing();
            return;
        }
        if (clearing_) return UpdateUsage(); // 「中止」を押す直前に終わった
        const size_t unreachable = context_.unreachable ? context_.unreachable() : 0;
        if (!(context_.confirmClearCopies ? context_.confirmClearCopies(hwnd_, used, unreachable) : ConfirmClearCopies(hwnd_, used, unreachable)) || !hwnd_) return;
        if (!check_) SetText(IDC_MESSAGE, {});
        cancelled_ = false;
        try {
            context_.clearCopies();
        } catch (const std::bad_alloc&) { // 何も消していない
            return Announce(LoadText(IDS_CLEAR_FAILED));
        }
        clearing_ = true; // すぐに終わっても、結果を示す
        UpdateUsage();
    }

    void EnableControls(bool enabled) const
    {
        const bool copy = enabled && Checked(IDC_COPY);
        const bool shrink = copy && Checked(IDC_SHRINK);
        for (const int id : kCopyControls) EnableWindow(Item(id), copy);
        for (const int id : kShrinkControls) EnableWindow(Item(id), shrink);
        for (const int id : kSideControls) EnableWindow(Item(id), shrink && ChosenSize() == sizes_.size());
        for (const int id : {IDC_MEMORY_LABEL, IDC_MEMORY, IDC_MEMORY_SLIDER, IDC_MEMORY_RANGE, IDC_COPY, IDC_HISTORY_DAYS_LABEL, IDC_HISTORY_DAYS, IDC_HISTORY_DAYS_SLIDER, IDC_HISTORY_DAYS_RANGE, IDC_HISTORY_DAYS_NOTE, IDOK}) EnableWindow(Item(id), enabled);
    }

    void OnCommand(int id, int notification)
    {
        if (id == IDC_SHRINK_SIZE || id == IDC_KEEP_RATING) {
            if (notification == CBN_SETFOCUS || notification == CBN_KILLFOCUS) InvalidateRect(hwnd_, nullptr, TRUE); // 太い枠を描き直す
            if (notification == CBN_SELCHANGE && id == IDC_SHRINK_SIZE) OnSizeChosen();
            return;
        }
        const bool edit = id == IDC_MEMORY || id == IDC_FOLDER || id == IDC_CAPACITY || id == IDC_DAYS || id == IDC_HISTORY_DAYS || id == IDC_SHRINK_WIDTH || id == IDC_SHRINK_HEIGHT;
        if (edit ? notification == EN_SETFOCUS || notification == EN_KILLFOCUS : notification == BN_SETFOCUS || notification == BN_KILLFOCUS)
            InvalidateRect(hwnd_, nullptr, TRUE); // 太い枠を描き直す
        if (edit && notification == EN_CHANGE) MoveSlider(id);
        const bool changed = (edit && notification == EN_CHANGE) || (id == IDC_COPY && notification == BN_CLICKED);
        if (changed && !check_) SetText(IDC_MESSAGE, {}); // 直し始めたら、前の指摘を消す
        if (edit || notification != BN_CLICKED) return;
        switch (id) {
        case IDC_COPY:
        case IDC_SHRINK: EnableControls(true); break;
        case IDC_BROWSE:
            if (const auto folder = PickFolder(hwnd_)) SetText(IDC_FOLDER, *folder);
            break;
        case IDC_CLEAR_COPIES: ClearCopies(); break;
        case IDC_UPDATE: Update(); break;
        case IDOK:
            if (!check_) Accept();
            break;
        case IDCANCEL: EndDialog(hwnd_, IDCANCEL); break;
        default: break;
        }
    }

    void Reject(int control, const std::wstring& message) const
    {
        Announce(message);
        MessageBeep(MB_ICONWARNING);
        SendMessageW(hwnd_, WM_NEXTDLGCTL, reinterpret_cast<WPARAM>(Item(control)), TRUE);
        SendMessageW(Item(control), EM_SETSEL, 0, -1);
    }

    bool ReadAmount(int control, UINT label, Range range, uint64_t& value) const
    {
        const std::optional<uint64_t> amount = ParseAmount(ToUtf8(GetText(control)), range);
        if (amount) return value = *amount, true;
        Reject(control, FormatText(IDS_AMOUNT_ERROR, {LabelName(label), std::to_wstring(range.min), std::to_wstring(range.max)}));
        return false;
    }

    void Accept()
    {
        SetText(IDC_MESSAGE, {});
        Settings next = context_.settings;
        if (!ReadAmount(IDC_MEMORY, IDS_MEMORY_LABEL, context_.memoryRange, next.memoryMb)) return;
        if (next.memoryMb == context_.defaultMemoryMb) next.memoryMb = 0; // 搭載メモリが変わったら、既定値も変わるようにする
        next.copy = Checked(IDC_COPY);
        if (next.copy) { // オフなら、変えられない項目は前の値のままにする
            if (!ReadAmount(IDC_CAPACITY, IDS_CAPACITY_LABEL, kCopyGbRange, next.copyGb) || !ReadAmount(IDC_DAYS, IDS_DAYS_LABEL, kCopyDaysRange, next.copyDays)) return;
            next.keepRating = std::clamp(static_cast<int>(SendMessageW(Item(IDC_KEEP_RATING), CB_GETCURSEL, 0, 0)), 0, 5);
            next.shrink = Checked(IDC_SHRINK);
            if (next.shrink) {
                uint64_t width = 0, height = 0;
                if (!ReadAmount(IDC_SHRINK_WIDTH, IDS_SHRINK_WIDTH, kShrinkSideRange, width) || !ReadAmount(IDC_SHRINK_HEIGHT, IDS_SHRINK_HEIGHT, kShrinkSideRange, height)) return;
                next.shrinkSize = {static_cast<uint32_t>(width), static_cast<uint32_t>(height)};
            }
            next.copyFolder = ToUtf8(EnteredFolder());
        }
        if (!ReadAmount(IDC_HISTORY_DAYS, IDS_HISTORY_DAYS_LABEL, kHistoryDaysRange, next.historyDays)) return;
        edited_ = std::move(next);
        const auto folderOf = [this](const Settings& settings) { return settings.copyFolder.empty() ? context_.defaultFolder : ToWide(settings.copyFolder); };
        const std::wstring folder = folderOf(edited_);
        if (PathKey(ToUtf8(folder)) == PathKey(ToUtf8(folderOf(context_.settings)))) EndDialog(hwnd_, IDOK);
        else StartCheck(folder);
    }

    // 入力した保存先。アプリの保存領域と同じなら空
    std::wstring EnteredFolder() const
    {
        std::wstring text = GetText(IDC_FOLDER);
        text.erase(0, text.find_first_not_of(L" \""));
        text.erase(text.find_last_not_of(L" \"") + 1);
        if (text.empty()) return {};
        text = std::filesystem::path(text).lexically_normal().make_preferred().wstring();
        return PathKey(ToUtf8(text)) == PathKey(ToUtf8(context_.defaultFolder)) ? std::wstring() : text;
    }

    // 眠っているドライブなどは応答に時間がかかるので、裏で確かめる。その間も取り消せる。
    void StartCheck(const std::wstring& folder)
    {
        auto check = std::make_shared<Check>();
        std::thread([check, folder, opened = context_.opened, dialog = hwnd_] {
            std::optional<FolderProblem> result;
            try {
                result = CheckCopyFolder(folder, opened);
            } catch (const std::exception& e) {
                LogFailure(e.what(), 0);
            }
            {
                const std::scoped_lock lock(check->mutex);
                check->result = result;
                check->failed = !result;
            }
            if (!PostMessageW(dialog, kCheckedMessage, 0, 0)) LogFailure("PostMessageW", GetLastError()); // 画面を閉じた
        }).detach();
        check_ = std::move(check);
        SetText(IDC_MESSAGE, LoadText(IDS_FOLDER_CHECKING));
        SendMessageW(hwnd_, WM_NEXTDLGCTL, reinterpret_cast<WPARAM>(Item(IDCANCEL)), TRUE); // 無効にする前に、フォーカスを移す
        EnableControls(false);
    }

    void OnChecked()
    {
        if (!check_) return;
        std::optional<FolderProblem> result;
        {
            const std::scoped_lock lock(check_->mutex);
            if (!check_->result && !check_->failed) return;
            result = check_->result;
        }
        check_.reset();
        if (result == FolderProblem::None) {
            EndDialog(hwnd_, IDOK);
            return;
        }
        EnableControls(true);
        Reject(IDC_FOLDER, LoadText(result ? ProblemText(*result) : IDS_FOLDER_CHECK_FAILED));
    }

    const SettingsContext& context_;
    HWND hwnd_ = nullptr;
    Settings edited_;
    Microsoft::WRL::ComPtr<IAccPropServices> names_; // スライダーの読み上げの名前
    std::vector<ShrinkChoice> sizes_; // 縮小する大きさの一覧。この後に「数値で指定」が並ぶ
    std::array<size_t, std::size(kAmounts)> positions_{}; // スライダーの、前に決めた位置
    std::shared_ptr<Check> check_; // 確かめている間だけ
    bool clearing_ = false, cancelled_ = false; // 前に見たときの様子
    UpdateState update_;
    UINT interval_ = 0; // タイマーの間隔。0 なら、まだ動いていない
};

} // namespace

std::optional<Settings> EditSettings(HWND owner, const SettingsContext& context) { return SettingsDialog(context).Show(owner); }

} // namespace iv
