#include "ui/filter_dialog.h"

#include "ui/ratings_dialog.h"
#include "ui/resource.h"
#include "ui/theme.h"
#include "ui/window.h"

namespace iv {

namespace {

constexpr int kWithinDays = 7, kNotWithinDays = 30; // 日数の初期値
constexpr int kDigits = 4;

class FilterDialog {
public:
    explicit FilterDialog(const FilterContext& context) : context_(context) {}

    std::optional<FolderFilter> Show(HWND owner)
    {
        const INT_PTR result = DialogBoxParamW(GetModuleHandleW(nullptr), MAKEINTRESOURCEW(IDD_FILTER), owner, Proc, reinterpret_cast<LPARAM>(this));
        if (result == -1) LogFailure("DialogBoxParamW", GetLastError());
        return result == IDOK ? std::optional(chosen_) : std::nullopt;
    }

private:
    static INT_PTR CALLBACK Proc(HWND hwnd, UINT message, WPARAM wParam, LPARAM lParam) noexcept
    {
        if (message == WM_INITDIALOG) {
            SetWindowLongPtrW(hwnd, GWLP_USERDATA, lParam);
            reinterpret_cast<FilterDialog*>(lParam)->hwnd_ = hwnd;
        }
        auto* self = reinterpret_cast<FilterDialog*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
        if (!self) return FALSE;
        if (message == WM_NCDESTROY) {
            SetWindowLongPtrW(hwnd, GWLP_USERDATA, 0);
            self->hwnd_ = nullptr;
            return FALSE;
        }
        try {
            return self->OnMessage(message, wParam);
        } catch (const std::exception& e) { // 続けて操作できる
            LogFailure(e.what(), 0);
        }
        return FALSE;
    }

    INT_PTR OnMessage(UINT message, WPARAM wParam)
    {
        switch (message) {
        case WM_INITDIALOG: Fill(); return TRUE;
        case WM_COMMAND: OnCommand(LOWORD(wParam), HIWORD(wParam)); return TRUE;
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

    void Fill()
    {
        SetWindowTextW(hwnd_, LoadText(IDS_FILTER_TITLE).c_str());
        for (const auto& [id, text] : {std::pair{IDC_FILTER_LABEL, IDS_FILTER_LABEL}, {IDC_FILTER_RATINGS, IDS_FILTER_RATINGS}, {IDC_FILTER_VIEWED, IDS_FILTER_VIEWED},
                                       {IDC_FILTER_ANY, IDS_FILTER_ANY}, {IDC_FILTER_NEVER, IDS_FILTER_NEVER}, {IDC_FILTER_WITHIN_TEXT, IDS_FILTER_WITHIN_TEXT},
                                       {IDC_FILTER_NOT_WITHIN_TEXT, IDS_FILTER_NOT_WITHIN_TEXT}, {IDC_FILTER_RESET, IDS_FILTER_RESET}, {IDOK, IDS_OK}, {IDCANCEL, IDS_CANCEL}})
            SetText(id, LoadText(text));
        for (int rating = 0; rating <= kMaxRating; ++rating) SetText(IDC_RATINGS_NONE + rating, RatingChoice(rating, context_.counts[static_cast<size_t>(rating)]));
        for (const int id : {IDC_FILTER_WITHIN_DAYS, IDC_FILTER_NOT_WITHIN_DAYS}) SendMessageW(Item(id), EM_SETLIMITTEXT, kDigits, 0);
        Set(context_.chosen);
    }

    void Set(const FolderFilter& filter)
    {
        filling_ = true;
        for (int rating = 0; rating <= kMaxRating; ++rating) CheckDlgButton(hwnd_, IDC_RATINGS_NONE + rating, filter.ratings.Contains(rating) ? BST_CHECKED : BST_UNCHECKED);
        SetText(IDC_FILTER_WITHIN_DAYS, std::to_wstring(filter.viewed == ViewedFilter::Within ? filter.days : kWithinDays));
        SetText(IDC_FILTER_NOT_WITHIN_DAYS, std::to_wstring(filter.viewed == ViewedFilter::NotWithin ? filter.days : kNotWithinDays));
        SelectViewed(IDC_FILTER_ANY + static_cast<int>(filter.viewed));
        filling_ = false;
        Update();
    }

    void SelectViewed(int id) const { CheckRadioButton(hwnd_, IDC_FILTER_ANY, IDC_FILTER_NEVER, id); }

    // 入力欄の日数。範囲の外なら空
    std::optional<int> Days(int id) const
    {
        BOOL valid = FALSE;
        const UINT days = GetDlgItemInt(hwnd_, id, &valid, FALSE);
        return valid && days >= kFewestFilterDays && days <= kMostFilterDays ? std::optional(static_cast<int>(days)) : std::nullopt;
    }

    // 選んだ条件。日数が範囲の外なら空
    std::optional<FolderFilter> Chosen() const
    {
        FolderFilter filter;
        for (int rating = 0; rating <= kMaxRating; ++rating)
            if (IsDlgButtonChecked(hwnd_, IDC_RATINGS_NONE + rating) == BST_CHECKED) filter.ratings.Add(rating);
        for (const ViewedFilter viewed : {ViewedFilter::Within, ViewedFilter::NotWithin, ViewedFilter::Never})
            if (IsDlgButtonChecked(hwnd_, IDC_FILTER_ANY + static_cast<int>(viewed)) == BST_CHECKED) filter.viewed = viewed;
        if (!filter.UsesDays()) return filter;
        const std::optional<int> days = Days(filter.viewed == ViewedFilter::Within ? IDC_FILTER_WITHIN_DAYS : IDC_FILTER_NOT_WITHIN_DAYS);
        if (!days) return std::nullopt;
        filter.days = *days;
        return filter;
    }

    // 件数と、読み上げに使う名前を、今の入力に合わせる
    void Update() const
    {
        const std::optional<FolderFilter> chosen = Chosen();
        SetText(IDC_FILTER_COUNT, chosen ? FormatText(IDS_FILTER_COUNT, {std::to_wstring(context_.matching(*chosen))})
                                         : FormatText(IDS_FILTER_DAYS_RANGE, {std::to_wstring(kFewestFilterDays), std::to_wstring(kMostFilterDays)}));
        EnableWindow(Item(IDOK), chosen.has_value());
        const auto name = [this](int radio, int text, int days) { SetText(radio, FormatText(static_cast<UINT>(text), {std::to_wstring(GetDlgItemInt(hwnd_, days, nullptr, FALSE))})); };
        name(IDC_FILTER_WITHIN, IDS_FILTER_WITHIN, IDC_FILTER_WITHIN_DAYS);
        name(IDC_FILTER_NOT_WITHIN, IDS_FILTER_NOT_WITHIN, IDC_FILTER_NOT_WITHIN_DAYS);
    }

    void OnCommand(int id, int notification)
    {
        if (filling_) return;
        if (notification == BN_SETFOCUS || notification == BN_KILLFOCUS || notification == EN_SETFOCUS || notification == EN_KILLFOCUS) InvalidateRect(hwnd_, nullptr, TRUE);
        if (notification == EN_CHANGE) { // 日数を変えたら、その条件を選んだことにする
            SelectViewed(id == IDC_FILTER_WITHIN_DAYS ? IDC_FILTER_WITHIN : IDC_FILTER_NOT_WITHIN);
            Update();
        }
        if (notification != BN_CLICKED) return; // 文を押したときの STN_CLICKED も同じ値
        switch (id) {
        case IDC_FILTER_WITHIN_TEXT: SelectViewed(IDC_FILTER_WITHIN); break;
        case IDC_FILTER_NOT_WITHIN_TEXT: SelectViewed(IDC_FILTER_NOT_WITHIN); break;
        case IDC_FILTER_RESET: Set({}); return;
        case IDCANCEL: EndDialog(hwnd_, IDCANCEL); return;
        case IDOK: // ボタンが使えないときも、Enter で届く
            if (const std::optional<FolderFilter> chosen = Chosen()) {
                chosen_ = *chosen;
                EndDialog(hwnd_, IDOK);
            }
            return;
        default: break;
        }
        Update();
    }

    const FilterContext& context_;
    HWND hwnd_ = nullptr;
    FolderFilter chosen_;
    bool filling_ = false; // 画面の側から値を入れている
};

} // namespace

std::optional<FolderFilter> ChooseFilter(HWND owner, const FilterContext& context) { return FilterDialog(context).Show(owner); }

} // namespace iv
