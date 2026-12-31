#include "ui/ratings_dialog.h"

#include "ui/resource.h"
#include "ui/theme.h"
#include "ui/window.h"

namespace iv {

namespace {

class RatingsDialog {
public:
    explicit RatingsDialog(const RatingsContext& context) : context_(context) {}

    std::optional<RatingSet> Show(HWND owner)
    {
        const INT_PTR result = DialogBoxParamW(GetModuleHandleW(nullptr), MAKEINTRESOURCEW(IDD_RATINGS), owner, Proc, reinterpret_cast<LPARAM>(this));
        if (result == -1) LogFailure("DialogBoxParamW", GetLastError());
        return result == IDOK ? std::optional(chosen_) : std::nullopt;
    }

private:
    static INT_PTR CALLBACK Proc(HWND hwnd, UINT message, WPARAM wParam, LPARAM lParam) noexcept
    {
        if (message == WM_INITDIALOG) {
            SetWindowLongPtrW(hwnd, GWLP_USERDATA, lParam);
            reinterpret_cast<RatingsDialog*>(lParam)->hwnd_ = hwnd;
        }
        auto* self = reinterpret_cast<RatingsDialog*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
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

    void Fill() const
    {
        SetWindowTextW(hwnd_, LoadText(context_.adding ? IDS_ADD_RATED_TITLE : IDS_FILTER_TITLE).c_str());
        SetWindowTextW(Item(IDC_RATINGS_LABEL), LoadText(context_.adding ? IDS_ADD_RATED_LABEL : IDS_FILTER_LABEL).c_str());
        SetWindowTextW(Item(IDOK), LoadText(context_.adding ? IDS_ADD_RATED_ADD : IDS_OK).c_str());
        SetWindowTextW(Item(IDCANCEL), LoadText(IDS_CANCEL).c_str());
        const std::wstring star = LoadText(IDS_STAR);
        for (int rating = 0; rating <= kMaxRating; ++rating) {
            std::wstring name = rating ? std::wstring() : LoadText(IDS_RATING_NONE);
            for (int i = 0; i < rating; ++i) name += star;
            const HWND box = Item(IDC_RATINGS_NONE + rating);
            const size_t count = context_.counts[static_cast<size_t>(rating)];
            SetWindowTextW(box, FormatText(IDS_RATING_CHOICE, {name, std::to_wstring(rating), std::to_wstring(count)}).c_str());
            if (context_.chosen.Contains(rating)) SendMessageW(box, BM_SETCHECK, BST_CHECKED, 0);
            if (context_.adding) EnableWindow(box, count > 0);
        }
        if (context_.adding) ShowWindow(Item(IDC_RATINGS_NONE), SW_HIDE);
        UpdateButton();
    }

    RatingSet Chosen() const
    {
        RatingSet chosen;
        for (int rating = 0; rating <= kMaxRating; ++rating)
            if (SendMessageW(Item(IDC_RATINGS_NONE + rating), BM_GETCHECK, 0, 0) == BST_CHECKED) chosen.Add(rating);
        return chosen;
    }
    void UpdateButton() const
    {
        if (context_.adding) EnableWindow(Item(IDOK), !Chosen().Empty());
    }

    void OnCommand(int id, int notification)
    {
        if (notification == BN_SETFOCUS || notification == BN_KILLFOCUS) InvalidateRect(hwnd_, nullptr, TRUE);
        if (notification != BN_CLICKED) return;
        if (id >= IDC_RATINGS_NONE && id <= IDC_RATINGS_5) UpdateButton();
        if (id == IDCANCEL) EndDialog(hwnd_, IDCANCEL);
        if (id != IDOK || !IsWindowEnabled(Item(IDOK))) return; // ボタンが使えないときも、Enter で届く
        chosen_ = Chosen();
        EndDialog(hwnd_, IDOK);
    }

    const RatingsContext& context_;
    HWND hwnd_ = nullptr;
    RatingSet chosen_;
};

} // namespace

std::optional<RatingSet> ChooseRatings(HWND owner, const RatingsContext& context) { return RatingsDialog(context).Show(owner); }

} // namespace iv
