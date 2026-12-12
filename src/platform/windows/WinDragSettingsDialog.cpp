#include "WinDragSettingsDialog.h"

#include "windowmark/core/DragModifiers.h"

#include <algorithm>
#include <shellscalingapi.h>
#include <vector>

namespace windowmark::win {
namespace {

constexpr wchar_t kDragSettingsClass[] = L"WindowMark.DragSettingsDialog";

constexpr int kNoteId = 4300;
constexpr int kFirstPresetId = 4301;   // 六个复选框占 4301..4306
constexpr int kHintId = 4310;
constexpr int kOkId = 4311;
constexpr int kCancelId = 4312;

constexpr int kWidth = 452;
constexpr int kHeight = 458;
constexpr int kDwellId = 4314;
constexpr int kPushId = 4315;
constexpr int kVerticalId = 4316;
constexpr int kHorizontalId = 4317;
constexpr int kDelayId = 4318;
constexpr int kSensitivityId = 4319;
constexpr int kEdgeRevealId = 4313;

HFONT CreateUiFont(int dpi) {
    NONCLIENTMETRICSW ncm{};
    ncm.cbSize = sizeof(ncm);
    if (!SystemParametersInfoForDpi(SPI_GETNONCLIENTMETRICS, sizeof(ncm), &ncm, 0,
                                    static_cast<UINT>(dpi))) {
        return nullptr;
    }
    return CreateFontIndirectW(&ncm.lfMessageFont);
}

class Prompt {
public:
    Prompt(std::string& modifiers, EdgeSettings& edge)
        : modifiers_(modifiers), edge_(edge) {
        current_ = ParseDragModifiers(modifiers);
    }

    bool Run(HWND owner) {
        owner_ = owner;

        WNDCLASSEXW wc{};
        wc.cbSize = sizeof(wc);
        wc.hInstance = GetModuleHandleW(nullptr);
        wc.lpfnWndProc = WndProc;
        wc.lpszClassName = kDragSettingsClass;
        wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
        wc.hbrBackground = reinterpret_cast<HBRUSH>(COLOR_3DFACE + 1);
        if (RegisterClassExW(&wc) == 0 && GetLastError() != ERROR_CLASS_ALREADY_EXISTS) {
            return false;
        }

        POINT cursor{};
        GetCursorPos(&cursor);
        const RECT bounds = Bounds(cursor, true);
        hwnd_ = CreateWindowExW(WS_EX_DLGMODALFRAME | WS_EX_TOPMOST, kDragSettingsClass,
                                L"WindowMark - 拖动设置",
                                WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU, bounds.left, bounds.top,
                                bounds.right - bounds.left, bounds.bottom - bounds.top,
                                owner_, nullptr, GetModuleHandleW(nullptr), this);
        if (!hwnd_) return false;

        font_ = CreateUiFont(dpi_);
        Build();

        const bool ownerWasEnabled = owner_ && IsWindowEnabled(owner_);
        if (ownerWasEnabled) EnableWindow(owner_, FALSE);
        ShowWindow(hwnd_, SW_SHOW);
        SetForegroundWindow(hwnd_);

        MSG msg{};
        while (hwnd_) {
            const BOOL got = GetMessageW(&msg, nullptr, 0, 0);
            if (got <= 0) {
                if (got == 0) PostQuitMessage(static_cast<int>(msg.wParam));
                break;
            }
            if (hwnd_ && IsDialogMessageW(hwnd_, &msg)) continue;
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }

        if (ownerWasEnabled) EnableWindow(owner_, TRUE);
        if (font_) DeleteObject(font_);
        return accepted_;
    }

private:
    int S(int value) const { return MulDiv(value, dpi_, 96); }

    // 非客户区由系统按显示器 DPI 绘制。客户区按可用尺寸等比缩小，保留底部按钮。
    RECT Bounds(POINT anchor, bool opening) {
        const auto monitor = MonitorFromPoint(anchor, MONITOR_DEFAULTTONEAREST);
        MONITORINFO info{};
        info.cbSize = sizeof(info);
        GetMonitorInfoW(monitor, &info);
        const RECT& work = info.rcWork;
        UINT dx = 96, dy = 96;
        GetDpiForMonitor(monitor, MDT_EFFECTIVE_DPI, &dx, &dy);
        RECT frame{};
        AdjustWindowRectExForDpi(&frame, WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU,
                                FALSE, WS_EX_DLGMODALFRAME | WS_EX_TOPMOST, dx);
        const int extraW = frame.right - frame.left;
        const int extraH = frame.bottom - frame.top;
        const int maxW = work.right - work.left - extraW;
        const int maxH = work.bottom - work.top - extraH;
        dpi_ = std::max(1, std::min({static_cast<int>(dx), maxW * 96 / kWidth, maxH * 96 / kHeight}));
        const int width = S(kWidth) + extraW;
        const int height = S(kHeight) + extraH;
        const int x = opening ? anchor.x - width / 2 : anchor.x;
        const int y = opening ? anchor.y - height - S(12) : anchor.y;
        const int left = std::clamp<int>(x, work.left, std::max(work.left, work.right - width));
        const int top = std::clamp<int>(y, work.top, std::max(work.top, work.bottom - height));
        return {left, top, left + width, top + height};
    }

    void Relayout(POINT anchor) {
        if (layoutBusy_ || controls_.empty()) return;
        layoutBusy_ = true;
        const auto bounds = Bounds(anchor, false);
        SetWindowPos(hwnd_, nullptr, bounds.left, bounds.top, bounds.right - bounds.left,
                     bounds.bottom - bounds.top, SWP_NOACTIVATE | SWP_NOZORDER);
        const auto next = CreateUiFont(dpi_);
        for (const auto& c : controls_) {
            MoveWindow(c.window, S(c.x), S(c.y), S(c.w), S(c.h), TRUE);
            if (next) SendMessageW(c.window, WM_SETFONT, reinterpret_cast<WPARAM>(next), TRUE);
        }
        if (next) {
            if (font_) DeleteObject(font_);
            font_ = next;
        }
        layoutBusy_ = false;
    }

    HWND Add(const wchar_t* cls, const wchar_t* text, DWORD style, int x, int y, int w,
             int h, int id) {
        HWND control = CreateWindowExW(0, cls, text, WS_CHILD | WS_VISIBLE | style, S(x),
                                       S(y), S(w), S(h), hwnd_,
                                       reinterpret_cast<HMENU>(static_cast<INT_PTR>(id)),
                                       GetModuleHandleW(nullptr), nullptr);
        if (control) controls_.push_back({control, x, y, w, h});
        if (control && font_) {
            SendMessageW(control, WM_SETFONT, reinterpret_cast<WPARAM>(font_), TRUE);
        }
        return control;
    }

    void Build() {
        Add(L"STATIC",
            L"手动拖动：按住任一勾选的键。全部取消不影响自动移窗。\n"
            L"左键拖 = 移动，右键拖 = 缩放（按鼠标在窗口内的位置决定拉哪条边）",
            0, 14, 12, 424, 40, kNoteId);

        const auto& presets = PresetModifiers();
        for (std::size_t i = 0; i < presets.size(); ++i) {
            const int col = static_cast<int>(i) % 2;
            const int row = static_cast<int>(i) / 2;
            const int id = kFirstPresetId + static_cast<int>(i);
            Add(L"BUTTON", presets[i].label,
                WS_TABSTOP | BS_AUTOCHECKBOX | (i == 0 ? WS_GROUP : 0), 14 + col * 212,
                60 + row * 30, 202, 26, id);
            CheckDlgButton(hwnd_, id,
                           current_.Contains(presets[i].vk) ? BST_CHECKED : BST_UNCHECKED);
        }

        Add(L"STATIC",
            L"配置文件里还可以写其他按键（如 F13），这里不显示，但确定时不会被抹掉。\n"
            L"勾选 Win 键会额外装一个键盘钩子，用来吞掉抬起时弹出的开始菜单；\n"
            L"只用 Alt / Ctrl 时不会安装。",
            0, 14, 156, 424, 56, kHintId);

        Add(L"BUTTON", L"启用边缘自动移窗", WS_GROUP | WS_TABSTOP | BS_AUTOCHECKBOX,
            14, 216, 420, 25, kEdgeRevealId);
        CheckDlgButton(hwnd_, kEdgeRevealId, edge_.enabled ? BST_CHECKED : BST_UNCHECKED);
        Add(L"BUTTON", L"边缘停留", WS_GROUP | WS_TABSTOP | BS_AUTORADIOBUTTON,
            28, 247, 175, 24, kDwellId);
        Add(L"BUTTON", L"持续推动", WS_TABSTOP | BS_AUTORADIOBUTTON,
            226, 247, 210, 24, kPushId);
        CheckRadioButton(hwnd_, kDwellId, kPushId, edge_.mode == EdgeMode::Push ? kPushId : kDwellId);

        Add(L"BUTTON", L"上下移动", WS_GROUP | WS_TABSTOP | BS_AUTOCHECKBOX,
            28, 277, 175, 24, kVerticalId);
        Add(L"BUTTON", L"左右移动", WS_TABSTOP | BS_AUTOCHECKBOX,
            226, 277, 175, 24, kHorizontalId);
        CheckDlgButton(hwnd_, kVerticalId, edge_.vertical ? BST_CHECKED : BST_UNCHECKED);
        CheckDlgButton(hwnd_, kHorizontalId, edge_.horizontal ? BST_CHECKED : BST_UNCHECKED);
        Add(L"STATIC", L"停留时间 (ms)", 0, 28, 313, 108, 24, 4320);
        Add(L"STATIC", L"推动灵敏度 (%)", 0, 226, 313, 120, 24, 4321);
        const DWORD input = WS_TABSTOP | WS_BORDER | ES_NUMBER | ES_CENTER;
        Add(L"EDIT", L"", input, 139, 309, 65, 25, kDelayId);
        Add(L"EDIT", L"", input, 350, 309, 65, 25, kSensitivityId);
        SetDlgItemInt(hwnd_, kDelayId, edge_.dwellMs, FALSE);
        SetDlgItemInt(hwnd_, kSensitivityId, edge_.sensitivity, FALSE);
        Add(L"STATIC",
            L"鼠标推到屏幕最外沿后继续向外推，停手即停。\n灵敏度默认 150%，可调 10% 至 300%，数值越大越快。\nToDesk 等绝对坐标输入：抵边持续移动，离边即停。",
            0, 28, 348, 401, 58, 4322);

        Add(L"BUTTON", L"确定", WS_GROUP | WS_TABSTOP | BS_DEFPUSHBUTTON, 250, 416, 84, 28, kOkId);
        Add(L"BUTTON", L"取消", WS_TABSTOP, 344, 416, 84, 28, kCancelId);
        UpdateControls();
    }

    bool Checked(int id) const { return IsDlgButtonChecked(hwnd_, id) == BST_CHECKED; }

    void UpdateControls() {
        const bool enabled = Checked(kEdgeRevealId);
        for (int id : {kDwellId, kPushId, kVerticalId, kHorizontalId})
            EnableWindow(GetDlgItem(hwnd_, id), enabled);
        EnableWindow(GetDlgItem(hwnd_, kDelayId), enabled && Checked(kDwellId));
        EnableWindow(GetDlgItem(hwnd_, kSensitivityId), enabled && Checked(kPushId));
    }

    bool CollectEdges() {
        EdgeSettings next = edge_;
        next.enabled = Checked(kEdgeRevealId);
        next.mode = Checked(kPushId) ? EdgeMode::Push : EdgeMode::Dwell;
        next.vertical = Checked(kVerticalId);
        next.horizontal = Checked(kHorizontalId);
        if (next.enabled && !next.vertical && !next.horizontal) {
            MessageBoxW(hwnd_, L"请至少选择一个移动方向。", L"自动移窗", MB_OK | MB_ICONINFORMATION);
            return false;
        }
        const UINT delay = GetDlgItemInt(hwnd_, kDelayId, nullptr, FALSE);
        const UINT percent = GetDlgItemInt(hwnd_, kSensitivityId, nullptr, FALSE);
        const bool delayOk = delay >= 100 && delay <= 1500;
        const bool percentOk = percent >= 10 && percent <= 300;
        if (next.enabled && (next.mode == EdgeMode::Dwell ? !delayOk : !percentOk)) {
            MessageBoxW(hwnd_, next.mode == EdgeMode::Dwell ? L"停留时间范围为 100 至 1500 毫秒。"
                        : L"推动灵敏度范围为 10% 至 300%。", L"自动移窗", MB_OK | MB_ICONINFORMATION);
            return false;
        }
        if (delayOk) next.dwellMs = static_cast<int>(delay);
        if (percentOk) next.sensitivity = static_cast<int>(percent);
        edge_ = next;
        return true;
    }

    [[nodiscard]] std::string Collect() const {
        // 先把配置文件里那些非预设的键原样搬过来。界面不显示它们，更不该悄悄删掉——
        // 用户手写进配置的东西，从设置界面点一次确定就消失，是最让人措手不及的那种
        // 数据丢失。
        DragModifiers next;
        const auto& presets = PresetModifiers();
        for (const unsigned vk : current_.keys) {
            const bool isPreset =
                std::any_of(presets.begin(), presets.end(),
                            [vk](const PresetModifier& p) { return p.vk == vk; });
            if (!isPreset) next.keys.push_back(vk);
        }
        for (std::size_t i = 0; i < presets.size(); ++i) {
            const int id = kFirstPresetId + static_cast<int>(i);
            if (IsDlgButtonChecked(hwnd_, id) == BST_CHECKED &&
                !next.Contains(presets[i].vk)) {
                next.keys.push_back(presets[i].vk);
            }
        }
        // FormatDragModifiers 只认规范顺序，而这里是按「非预设在前」拼起来的。
        // 走一趟解析把它归位——不然写回去的字符串顺序和下次读出来的对不上。
        return FormatDragModifiers(ParseDragModifiers(FormatDragModifiers(next)));
    }

    LRESULT Handle(UINT msg, WPARAM wParam, LPARAM lParam) {
        switch (msg) {
        case WM_DPICHANGED: {
            const RECT& suggested = *reinterpret_cast<const RECT*>(lParam);
            Relayout({suggested.left, suggested.top});
            return 0;
        }
        case WM_DISPLAYCHANGE:
        case WM_SETTINGCHANGE:
        case WM_EXITSIZEMOVE: {
            RECT r{};
            if (GetWindowRect(hwnd_, &r)) Relayout({r.left, r.top});
            break;
        }
        case WM_COMMAND:
            switch (LOWORD(wParam)) {
            case kEdgeRevealId:
            case kDwellId:
            case kPushId:
                UpdateControls();
                return 0;
            case kOkId:
                if (!CollectEdges()) return 0;
                modifiers_ = Collect();
                accepted_ = true;
                DestroyWindow(hwnd_);
                return 0;
            case kCancelId:
            case IDCANCEL:
                DestroyWindow(hwnd_);
                return 0;
            default:
                break;
            }
            break;
        case WM_CLOSE:
            DestroyWindow(hwnd_);
            return 0;
        case WM_DESTROY:
            // 只清句柄，**不发 PostQuitMessage**：这个模态循环嵌在托盘应用自己的消息
            // 循环里，发 WM_QUIT 会把整个应用带走。
            hwnd_ = nullptr;
            return 0;
        default:
            break;
        }
        return DefWindowProcW(hwnd_, msg, wParam, lParam);
    }

    static LRESULT CALLBACK WndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
        auto* self = reinterpret_cast<Prompt*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
        if (msg == WM_NCCREATE) {
            auto* cs = reinterpret_cast<CREATESTRUCTW*>(lParam);
            self = static_cast<Prompt*>(cs->lpCreateParams);
            SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
            self->hwnd_ = hwnd;
        }
        if (!self) return DefWindowProcW(hwnd, msg, wParam, lParam);
        return self->Handle(msg, wParam, lParam);
    }

    std::string& modifiers_;
    EdgeSettings& edge_;
    DragModifiers current_;
    HWND owner_{};
    HWND hwnd_{};
    HFONT font_{};
    int dpi_{96};
    struct Control { HWND window; int x, y, w, h; };
    std::vector<Control> controls_;
    bool layoutBusy_{};
    bool accepted_{false};
};

} // namespace

bool WinDragSettingsDialog::ShowModal(HWND owner, std::string& modifiers, EdgeSettings& edge) {
    Prompt prompt(modifiers, edge);
    return prompt.Run(owner);
}

} // namespace windowmark::win
