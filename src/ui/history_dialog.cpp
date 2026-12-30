#include "ui/history_dialog.h"

#include "core/utf8.h"
#include "platform/date_time.h"
#include "platform/folder_reader.h"
#include "ui/resource.h"
#include "ui/theme.h"
#include "ui/window.h"

#include <commctrl.h>

#include <algorithm>
#include <iterator>

namespace iv {

namespace {

constexpr UINT kSelectionMessage = WM_APP + 21; // 選択が変わった。まとめて1回だけ反映する
constexpr UINT kRebuildMessage = WM_APP + 22;   // DPI が変わり、標準の処理が終わった
// ダイアログの単位
constexpr int kMargin = 8, kGap = 6, kLabelHeight = 10, kButtonHeight = 15;
constexpr SIZE kMinimumClient{340, 140};

enum Column { kName, kPlace, kViewedAt, kListed, kColumns };
constexpr UINT kColumnTexts[] = {IDS_HISTORY_NAME, IDS_HISTORY_PLACE, IDS_HISTORY_VIEWED, IDS_HISTORY_STATE};

struct Button {
    int control;
    UINT text;
    int width;
};
constexpr Button kLeftButtons[] = {
    {IDOK, IDS_HISTORY_OPEN, 56}, {IDC_HISTORY_ADD, IDS_HISTORY_ADD, 72}, {IDC_HISTORY_REMOVE, IDS_HISTORY_REMOVE, 48}, {IDC_HISTORY_CLEAR, IDS_HISTORY_CLEAR, 72}};
constexpr Button kCloseButton{IDCANCEL, IDS_HISTORY_CLOSE, 56};

bool ConfirmClear(HWND owner, size_t count)
{
    const std::wstring title = LoadText(IDS_HISTORY), text = FormatText(IDS_HISTORY_CONFIRM, {std::to_wstring(count)}),
                       detail = LoadText(IDS_HISTORY_CONFIRM_DETAIL), clear = LoadText(IDS_HISTORY_CONFIRM_CLEAR);
    const TASKDIALOG_BUTTON buttons[] = {{IDOK, clear.c_str()}};
    TASKDIALOGCONFIG config{sizeof config};
    config.hwndParent = owner;
    config.dwFlags = TDF_ALLOW_DIALOG_CANCELLATION | TDF_POSITION_RELATIVE_TO_WINDOW;
    config.dwCommonButtons = TDCBF_CANCEL_BUTTON;
    config.pszWindowTitle = title.c_str();
    config.pszMainIcon = TD_WARNING_ICON;
    config.pszMainInstruction = text.c_str();
    config.pszContent = detail.c_str();
    config.cButtons = static_cast<UINT>(std::size(buttons));
    config.pButtons = buttons;
    config.nDefaultButton = IDCANCEL;
    int pressed = 0;
    if (const HRESULT hr = TaskDialogIndirect(&config, &pressed, nullptr, nullptr); FAILED(hr)) {
        LogFailure("TaskDialogIndirect", static_cast<DWORD>(hr));
        return false; // 確認できなければ、消さない
    }
    return pressed == IDOK;
}

class HistoryDialog {
public:
    explicit HistoryDialog(const HistoryContext& context) : context_(context) {}

    std::optional<std::string> Show(HWND owner)
    {
        entries_ = context_.entries();
        const INT_PTR result = DialogBoxParamW(GetModuleHandleW(nullptr), MAKEINTRESOURCEW(IDD_HISTORY), owner, Proc, reinterpret_cast<LPARAM>(this));
        if (result == -1) LogFailure("DialogBoxParamW", GetLastError());
        return result == IDOK ? std::optional(std::move(opened_)) : std::nullopt;
    }

private:
    static INT_PTR CALLBACK Proc(HWND hwnd, UINT message, WPARAM wParam, LPARAM lParam) noexcept
    {
        if (message == WM_INITDIALOG) {
            SetWindowLongPtrW(hwnd, GWLP_USERDATA, lParam);
            reinterpret_cast<HistoryDialog*>(lParam)->hwnd_ = hwnd;
        }
        auto* self = reinterpret_cast<HistoryDialog*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
        if (!self) return FALSE;
        if (message == WM_NCDESTROY) {
            SetWindowLongPtrW(hwnd, GWLP_USERDATA, 0);
            self->hwnd_ = nullptr;
            return FALSE;
        }
        try {
            return self->OnMessage(message, wParam, lParam);
        } catch (const std::exception& e) { // 続けて操作できる
            LogFailure(e.what(), 0);
        }
        return FALSE;
    }

    INT_PTR OnMessage(UINT message, WPARAM wParam, LPARAM lParam)
    {
        switch (message) {
        case WM_INITDIALOG: Fill(); return TRUE;
        case WM_COMMAND: OnCommand(LOWORD(wParam), HIWORD(wParam)); return TRUE;
        case WM_NOTIFY: return OnNotify(*reinterpret_cast<const NMHDR*>(lParam), lParam);
        case WM_SIZE:
            Layout();
            return TRUE;
        case WM_GETMINMAXINFO: {
            RECT least = Units({0, 0, kMinimumClient.cx, kMinimumClient.cy});
            AdjustWindowRectExForDpi(&least, static_cast<DWORD>(GetWindowLongW(hwnd_, GWL_STYLE)), FALSE, static_cast<DWORD>(GetWindowLongW(hwnd_, GWL_EXSTYLE)), GetDpiForWindow(hwnd_));
            reinterpret_cast<MINMAXINFO*>(lParam)->ptMinTrackSize = {least.right - least.left, least.bottom - least.top};
            return TRUE;
        }
        case WM_DPICHANGED: PostMessageW(hwnd_, kRebuildMessage, 0, 0); return FALSE; // 文字と大きさは、標準の処理が変える
        case kRebuildMessage:
            SetColumnWidths();
            Layout();
            return TRUE;
        case kSelectionMessage:
            selectionChanged_ = false;
            UpdateButtons();
            return TRUE;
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
    HWND List() const { return Item(IDC_HISTORY_LIST); }
    RECT Units(RECT units) const
    {
        MapDialogRect(hwnd_, &units);
        return units;
    }

    void Fill()
    {
        SetWindowTextW(hwnd_, LoadText(IDS_HISTORY).c_str());
        SetWindowTextW(Item(IDC_HISTORY_LABEL), LoadText(IDS_HISTORY_LABEL).c_str());
        for (const Button& button : kLeftButtons) SetWindowTextW(Item(button.control), LoadText(button.text).c_str());
        SetWindowTextW(Item(kCloseButton.control), LoadText(kCloseButton.text).c_str());
        ListView_SetExtendedListViewStyle(List(), LVS_EX_FULLROWSELECT | LVS_EX_DOUBLEBUFFER | LVS_EX_LABELTIP);
        for (int i = 0; i < kColumns; ++i) {
            std::wstring text = LoadText(kColumnTexts[i]);
            LVCOLUMNW column{};
            column.mask = LVCF_TEXT | LVCF_SUBITEM;
            column.pszText = text.data();
            column.iSubItem = i;
            if (ListView_InsertColumn(List(), i, &column) < 0) LogFailure("LVM_INSERTCOLUMN", GetLastError());
        }
        SetColumnWidths();
        ListView_SetItemCountEx(List(), static_cast<int>(entries_.size()), 0);
        Layout();
        Select(0);
        UpdateButtons();
    }

    // 日時と状態は、文字がちょうど入る幅にする。名前と場所で、残りを分ける
    void SetColumnWidths() const
    {
        const int padding = Units({0, 0, kMargin, 0}).right;
        const auto width = [&](const std::wstring& text) { return ListView_GetStringWidth(List(), text.c_str()) + 2 * padding; };
        ListView_SetColumnWidth(List(), kViewedAt, std::max(width(LoadText(IDS_HISTORY_VIEWED)), width(LocalDateTime(UtcSeconds()))));
        ListView_SetColumnWidth(List(), kListed, std::max(width(LoadText(IDS_HISTORY_STATE)), width(LoadText(IDS_HISTORY_LISTED))));
        ListView_SetColumnWidth(List(), kName, Units({0, 0, 110, 0}).right);
    }

    void Layout()
    {
        RECT client{};
        GetClientRect(hwnd_, &client);
        if (client.right == 0 || !List()) return; // 最小化した
        const RECT margin = Units({kMargin, kMargin, kGap, kGap}), height = Units({0, kLabelHeight, 0, kButtonHeight});
        const int left = margin.left, right = client.right - margin.left, buttons = client.bottom - margin.top - height.bottom,
                  message = buttons - margin.bottom - height.top, list = margin.top + height.top + margin.bottom / 2;
        const auto place = [this](int id, int x, int y, int width, int tall) {
            SetWindowPos(Item(id), nullptr, x, y, std::max(0, width), std::max(0, tall), SWP_NOZORDER | SWP_NOACTIVATE);
        };
        place(IDC_HISTORY_LABEL, left, margin.top, right - left, height.top);
        place(IDC_HISTORY_LIST, left, list, right - left, message - margin.bottom - list);
        place(IDC_HISTORY_MESSAGE, left, message, right - left, height.top);
        int x = left;
        for (const Button& button : kLeftButtons) {
            const int width = Units({0, 0, button.width, 0}).right;
            place(button.control, x, buttons, width, height.bottom);
            x += width + margin.right;
        }
        const int close = Units({0, 0, kCloseButton.width, 0}).right;
        place(kCloseButton.control, right - close, buttons, close, height.bottom);

        RECT inside{};
        GetClientRect(List(), &inside);
        int rest = inside.right;
        for (const int column : {kName, kViewedAt, kListed}) rest -= ListView_GetColumnWidth(List(), column);
        ListView_SetColumnWidth(List(), kPlace, std::max<int>(rest, Units({0, 0, 80, 0}).right));
        InvalidateRect(hwnd_, nullptr, TRUE);
    }

    INT_PTR OnNotify(const NMHDR& header, LPARAM lParam)
    {
        if (header.idFrom != IDC_HISTORY_LIST) return FALSE;
        switch (header.code) {
        case LVN_GETDISPINFOW: {
            LVITEMW& item = reinterpret_cast<NMLVDISPINFOW*>(lParam)->item;
            if (!(item.mask & LVIF_TEXT) || item.iItem < 0 || static_cast<size_t>(item.iItem) >= entries_.size()) return TRUE;
            wcsncpy_s(item.pszText, static_cast<size_t>(item.cchTextMax), CellText(entries_[static_cast<size_t>(item.iItem)], item.iSubItem).c_str(), _TRUNCATE);
            return TRUE;
        }
        case LVN_GETEMPTYMARKUP: {
            auto& empty = *reinterpret_cast<NMLVEMPTYMARKUP*>(lParam);
            empty.dwFlags = EMF_CENTERED;
            wcsncpy_s(empty.szMarkup, LoadText(IDS_HISTORY_EMPTY).c_str(), _TRUNCATE);
            SetWindowLongPtrW(hwnd_, DWLP_MSGRESULT, TRUE);
            return TRUE;
        }
        case LVN_ITEMCHANGED:
        case LVN_ODSTATECHANGED:
            if (!selectionChanged_) selectionChanged_ = PostMessageW(hwnd_, kSelectionMessage, 0, 0) != FALSE;
            return TRUE;
        case LVN_KEYDOWN: {
            const WORD key = reinterpret_cast<const NMLVKEYDOWN*>(lParam)->wVKey;
            if (key == VK_DELETE) Remove();
            else if (key == 'A' && GetKeyState(VK_CONTROL) < 0) ListView_SetItemState(List(), -1, LVIS_SELECTED, LVIS_SELECTED);
            return TRUE;
        }
        case NM_DBLCLK: {
            const int item = reinterpret_cast<const NMITEMACTIVATE*>(lParam)->iItem;
            if (item >= 0) Open(static_cast<size_t>(item));
            return TRUE;
        }
        case NM_SETFOCUS:
        case NM_KILLFOCUS: InvalidateRect(hwnd_, nullptr, TRUE); return TRUE; // 太い枠を描き直す
        default: return FALSE;
        }
    }

    static std::wstring CellText(const HistoryEntry& entry, int column)
    {
        switch (column) {
        case kName: return FolderName(ToWide(entry.path));
        case kPlace: return ToWide(entry.path);
        case kViewedAt: return LocalDateTime(entry.viewedAt);
        case kListed: return entry.listed ? LoadText(IDS_HISTORY_LISTED) : std::wstring();
        default: return {};
        }
    }

    void OnCommand(int id, int notification)
    {
        if (notification == BN_SETFOCUS || notification == BN_KILLFOCUS) InvalidateRect(hwnd_, nullptr, TRUE);
        if (notification != BN_CLICKED) return;
        switch (id) {
        case IDOK: // ボタンが使えないときも、Enter で届く
            if (const std::vector<size_t> selected = Selected(); selected.size() == 1) Open(selected.front());
            break;
        case IDC_HISTORY_ADD: Add(); break;
        case IDC_HISTORY_REMOVE: Remove(); break;
        case IDC_HISTORY_CLEAR: Clear(); break;
        case IDCANCEL: EndDialog(hwnd_, IDCANCEL); break;
        default: break;
        }
    }

    std::vector<size_t> Selected() const
    {
        std::vector<size_t> selected;
        for (int item = -1; (item = ListView_GetNextItem(List(), item, LVNI_SELECTED)) >= 0;)
            if (static_cast<size_t>(item) < entries_.size()) selected.push_back(static_cast<size_t>(item));
        return selected;
    }
    void Select(size_t index) const
    {
        ListView_SetItemState(List(), -1, 0, LVIS_SELECTED);
        if (entries_.empty()) return;
        const int item = static_cast<int>(std::min(index, entries_.size() - 1));
        ListView_SetItemState(List(), item, LVIS_FOCUSED | LVIS_SELECTED, LVIS_FOCUSED | LVIS_SELECTED);
        ListView_SetSelectionMark(List(), item);
        ListView_EnsureVisible(List(), item, FALSE);
    }

    void UpdateButtons() const
    {
        const std::vector<size_t> selected = Selected();
        const bool enabled[] = {selected.size() == 1, std::ranges::any_of(selected, [this](size_t i) { return !entries_[i].listed; }), !selected.empty(), !entries_.empty()};
        for (size_t i = 0; i < std::size(kLeftButtons); ++i) {
            const HWND button = Item(kLeftButtons[i].control);
            if (!enabled[i] && GetFocus() == button) FocusList(); // 使えなくなるボタンに、フォーカスを残さない
            EnableWindow(button, enabled[i]);
        }
    }
    void FocusList() const { SendMessageW(hwnd_, WM_NEXTDLGCTL, reinterpret_cast<WPARAM>(List()), TRUE); }

    void Open(size_t index)
    {
        opened_ = entries_[index].path;
        EndDialog(hwnd_, IDOK);
    }

    // 画面の内容を取り直し、件数を知らせる
    void Refresh(UINT text, size_t count)
    {
        ListView_SetItemCountEx(List(), static_cast<int>(entries_.size()), 0);
        InvalidateRect(List(), nullptr, FALSE);
        SetWindowTextW(Item(IDC_HISTORY_MESSAGE), FormatText(text, {std::to_wstring(count)}).c_str());
        NotifyWinEvent(EVENT_SYSTEM_ALERT, Item(IDC_HISTORY_MESSAGE), OBJID_CLIENT, CHILDID_SELF); // 読み上げる
        UpdateButtons();
    }

    void Add()
    {
        std::vector<std::string> paths;
        for (const size_t i : Selected())
            if (!entries_[i].listed) paths.push_back(entries_[i].path);
        if (paths.empty()) return;
        context_.add(paths);
        // 並びは変えずに、状態だけを取り直す。閲覧中のフォルダーの日時が変わっていても、選択がずれない
        std::vector<std::string> listed;
        for (HistoryEntry& entry : context_.entries())
            if (entry.listed) listed.push_back(std::move(entry.path));
        std::ranges::sort(listed);
        size_t added = 0;
        for (HistoryEntry& entry : entries_) {
            const bool now = std::ranges::binary_search(listed, entry.path);
            added += now && !entry.listed;
            entry.listed = now;
        }
        Refresh(IDS_HISTORY_ADDED, added);
    }

    void Remove()
    {
        const std::vector<size_t> selected = Selected();
        if (selected.empty()) return;
        std::vector<std::string> paths;
        paths.reserve(selected.size());
        for (const size_t i : selected) paths.push_back(entries_[i].path);
        context_.remove(paths);
        Reload(IDS_HISTORY_REMOVED);
        Select(selected.front());
        FocusList();
    }

    void Clear()
    {
        if (entries_.empty()) return;
        if (!(context_.confirmClear ? context_.confirmClear(hwnd_, entries_.size()) : ConfirmClear(hwnd_, entries_.size())) || !hwnd_) return;
        context_.clear();
        Reload(IDS_HISTORY_REMOVED);
        FocusList();
    }

    void Reload(UINT text)
    {
        const size_t before = entries_.size();
        entries_ = context_.entries();
        ListView_SetItemState(List(), -1, 0, LVIS_SELECTED);
        Refresh(text, before - std::min(before, entries_.size()));
    }

    const HistoryContext& context_;
    HWND hwnd_ = nullptr;
    std::vector<HistoryEntry> entries_;
    std::string opened_;
    bool selectionChanged_ = false; // kSelectionMessage を待っている
};

} // namespace

std::optional<std::string> ShowHistory(HWND owner, const HistoryContext& context) { return HistoryDialog(context).Show(owner); }

} // namespace iv
