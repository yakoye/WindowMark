#include "WinThemeSwitch.h"

#include "windowmark/core/Hotkey.h"

#include <commctrl.h>
#include <shellscalingapi.h>

#include <algorithm>
#include <string>
#include <vector>

namespace windowmark::win {
namespace {

enum : int { kEnabled = 10, kMode, kLightAt, kDarkAt, kCity, kLatitude, kLongitude, kSunrise, kSunset,
             kApps, kSystem, kHotkey, kPreview };

class ThemeDialog {
public:
    ThemeSettings value;
    bool accepted{};

    ~ThemeDialog() { if (font_) DeleteObject(font_); }

    bool Run(HWND owner) {
        WNDCLASSW cls{};
        cls.hInstance = GetModuleHandleW(nullptr);
        cls.lpfnWndProc = Proc;
        cls.lpszClassName = L"WindowMark.ThemeSettings";
        cls.hCursor = LoadCursorW(nullptr, IDC_ARROW);
        cls.hbrBackground = reinterpret_cast<HBRUSH>(COLOR_3DFACE + 1);
        if (!RegisterClassW(&cls) && GetLastError() != ERROR_CLASS_ALREADY_EXISTS) return false;
        POINT point{};
        GetCursorPos(&point);
        MONITORINFO info{sizeof(info)};
        const auto monitor = MonitorFromPoint(point, MONITOR_DEFAULTTOPRIMARY);
        GetMonitorInfoW(monitor, &info);
        UINT x{96}, y{96};
        GetDpiForMonitor(monitor, MDT_EFFECTIVE_DPI, &x, &y);
        dpi_ = static_cast<int>(x);
        NONCLIENTMETRICSW metrics{};
        metrics.cbSize = sizeof(metrics);
        if (SystemParametersInfoForDpi(SPI_GETNONCLIENTMETRICS, sizeof(metrics), &metrics, 0, x))
            font_ = CreateFontIndirectW(&metrics.lfMessageFont);
        const bool rival = WinThemeSwitch::PowerToysAlsoSwitching();
        const int content = rival ? 432 : 388;
        RECT rect{0, 0, S(500), S(content)};
        const DWORD style = WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU;
        AdjustWindowRectExForDpi(&rect, style, FALSE, WS_EX_DLGMODALFRAME, x);
        const int width = rect.right - rect.left, height = rect.bottom - rect.top;
        if (!CreateWindowExW(WS_EX_DLGMODALFRAME, cls.lpszClassName, L"明暗主题", style,
                             info.rcWork.left + (info.rcWork.right - info.rcWork.left - width) / 2,
                             info.rcWork.top + (info.rcWork.bottom - info.rcWork.top - height) / 2,
                             width, height, owner, nullptr, cls.hInstance, this)) return false;
        Build(rival, content);
        EnableWindow(owner, FALSE);
        ShowWindow(window_, SW_SHOW);
        SetForegroundWindow(window_);
        MSG message{};
        while (IsWindow(window_)) {
            const auto result = GetMessageW(&message, nullptr, 0, 0);
            if (result <= 0) { if (!result) PostQuitMessage(static_cast<int>(message.wParam)); break; }
            if (!IsDialogMessageW(window_, &message)) { TranslateMessage(&message); DispatchMessageW(&message); }
        }
        if (IsWindow(window_)) DestroyWindow(window_);
        EnableWindow(owner, TRUE);
        return accepted;
    }

private:
    HWND window_{};
    HFONT font_{};
    int dpi_{96};
    bool building_{true};
    std::vector<std::string> cities_;

    int S(int v) const { return MulDiv(v, dpi_, 96); }

    HWND Add(const wchar_t* cls, const std::wstring& text, DWORD style, int x, int y, int w, int h, int id = -1) {
        const HWND control = CreateWindowExW(0, cls, text.c_str(), WS_CHILD | WS_VISIBLE | style, S(x), S(y),
                                             S(w), S(h), window_, reinterpret_cast<HMENU>(static_cast<INT_PTR>(id)),
                                             GetModuleHandleW(nullptr), nullptr);
        SendMessageW(control, WM_SETFONT,
                     reinterpret_cast<WPARAM>(font_ ? font_ : GetStockObject(DEFAULT_GUI_FONT)), TRUE);
        return control;
    }
    void Label(const wchar_t* text, int x, int y, int w) { Add(L"STATIC", text, 0, x, y + 3, w, 22); }
    void Edit(const std::string& text, int x, int y, int w, int id) {
        Add(L"EDIT", std::wstring(text.begin(), text.end()), WS_BORDER | WS_TABSTOP | ES_AUTOHSCROLL, x, y, w, 25, id);
    }
    void Check(const wchar_t* text, int x, int y, int w, int id, bool on) {
        SendMessageW(Add(L"BUTTON", text, BS_AUTOCHECKBOX | WS_TABSTOP, x, y, w, 26, id), BM_SETCHECK,
                     on ? BST_CHECKED : BST_UNCHECKED, 0);
    }
    HWND Combo(int x, int y, int w, int id) {
        return Add(L"COMBOBOX", L"", CBS_DROPDOWNLIST | WS_VSCROLL | WS_TABSTOP, x, y, w, 320, id);
    }

    void Build(bool rival, int content) {
        Check(L"启用明暗主题", 16, 14, 220, kEnabled, value.enabled);
        Label(L"怎么切：", 16, 52, 70);
        const HWND mode = Combo(90, 50, 250, kMode);
        for (const wchar_t* one : {L"按日出日落", L"按固定时间", L"只手动（快捷键或菜单）"})
            SendMessageW(mode, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(one));
        SendMessageW(mode, CB_SETCURSEL, value.mode == ThemeMode::Sun ? 0 : value.mode == ThemeMode::Fixed ? 1 : 2, 0);

        Label(L"浅色从", 16, 90, 56);
        Edit(FormatClock(value.lightMinute), 90, 88, 64, kLightAt);
        Label(L"深色从", 180, 90, 56);
        Edit(FormatClock(value.darkMinute), 240, 88, 64, kDarkAt);
        Label(L"（24 小时制，如 07:00）", 314, 90, 180);

        Label(L"地点：", 16, 128, 70);
        const HWND city = Combo(90, 126, 160, kCity);
        const auto now = WinThemeSwitch::SystemNow();
        const auto* local = ThemeCityForZone(now.zone);
        const auto add = [&](const std::string& key, const std::wstring& label) {
            const auto index = SendMessageW(city, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(label.c_str()));
            cities_.push_back(key);
            if (value.city == key) SendMessageW(city, CB_SETCURSEL, static_cast<WPARAM>(index), 0);
        };
        add("auto", std::wstring(L"按系统时区") + (local ? std::wstring(L"（") + local->label + L"）" : L""));
        for (const auto& one : kThemeCities) add(one.key, one.label);
        add("custom", L"自己填经纬度");
        Label(L"纬度", 264, 128, 34);
        Edit(Number(value.latitude), 300, 126, 70, kLatitude);
        Label(L"经度", 382, 128, 34);
        Edit(Number(value.longitude), 418, 126, 70, kLongitude);

        Label(L"日出后", 16, 166, 56);
        Edit(std::to_string(value.sunriseOffset), 90, 164, 50, kSunrise);
        Label(L"分钟变浅，日落后", 146, 166, 126);
        Edit(std::to_string(value.sunsetOffset), 276, 164, 50, kSunset);
        Label(L"分钟变深（负数 = 提前）", 332, 166, 164);

        Add(L"STATIC", L"", 0, 16, 200, 470, 24, kPreview);

        Check(L"应用窗口", 16, 230, 130, kApps, value.apps);
        Check(L"任务栏和开始菜单", 156, 230, 200, kSystem, value.system);

        Label(L"快捷键：", 16, 268, 70);
        Edit(value.hotkey, 90, 266, 170, kHotkey);
        Label(L"随时切换明暗；留空 = 不用", 270, 268, 220);
        Add(L"STATIC", L"手动切换后保持到下一次到点。关闭此功能不会改回原来的颜色。", 0, 16, 306, 470, 22);
        if (rival) {
            Add(L"STATIC", L"PowerToys 的 Light Switch 也在运行，两边会各切各的。\n"
                           L"建议在 PowerToys 里关掉它，或把这里设成「只手动」并换一个快捷键。", 0, 16, 332, 470, 44);
        }
        Add(L"BUTTON", L"保存", BS_DEFPUSHBUTTON | WS_TABSTOP, 302, content - 42, 80, 28, IDOK);
        Add(L"BUTTON", L"取消", BS_PUSHBUTTON | WS_TABSTOP, 398, content - 42, 80, 28, IDCANCEL);
        building_ = false;
        Refresh();
    }

    static std::string Number(double value) {
        std::string text = std::to_string(value);   // 六位小数，去掉尾巴上的零
        text.erase(text.find_last_not_of('0') + 1);
        if (!text.empty() && text.back() == '.') text.pop_back();
        return text;
    }
    std::string Text(int id) const {
        wchar_t buffer[64]{};
        GetDlgItemTextW(window_, id, buffer, 64);
        std::string out;
        // 中文输入法下很容易打成全角冒号和全角数字，认得出来就别让用户重打。
        for (const wchar_t* c = buffer; *c; ++c)
            out.push_back(*c >= 0xFF01 && *c <= 0xFF5E ? static_cast<char>(*c - 0xFEE0)
                          : *c < 0x80                  ? static_cast<char>(*c)
                                                       : '?');
        return out;
    }
    bool Checked(int id) const { return IsDlgButtonChecked(window_, id) == BST_CHECKED; }
    std::size_t Selected(int id) const {
        return static_cast<std::size_t>(std::max<LRESULT>(0, SendDlgItemMessageW(window_, id, CB_GETCURSEL, 0, 0)));
    }
    static bool ReadNumber(const std::string& text, double low, double high, double& out) {
        try {
            std::size_t used = 0;
            const double number = std::stod(text, &used);
            if (text.find_first_not_of(' ', used) != std::string::npos || !(number >= low && number <= high)) return false;
            out = number;
            return true;
        } catch (...) {
            return false;
        }
    }

    // 读出整个表单；有填错的就返回一句话，并把 wrong 指到那一格。只检查当前方式用得到的格子。
    std::wstring Collect(ThemeSettings& out, int& wrong) const {
        out = value;
        out.enabled = Checked(kEnabled);
        const auto mode = Selected(kMode);
        out.mode = mode == 0 ? ThemeMode::Sun : mode == 1 ? ThemeMode::Fixed : ThemeMode::Manual;
        out.city = cities_[std::min(Selected(kCity), cities_.size() - 1)];
        out.apps = Checked(kApps);
        out.system = Checked(kSystem);
        if (out.mode == ThemeMode::Fixed) {
            const auto light = ParseClock(Text(kLightAt)), dark = ParseClock(Text(kDarkAt));
            if (!light) { wrong = kLightAt; return L"浅色开始的时间请写成 07:00 这样。"; }
            if (!dark) { wrong = kDarkAt; return L"深色开始的时间请写成 19:00 这样。"; }
            if (*light == *dark) { wrong = kDarkAt; return L"浅色和深色开始的时间不能相同。"; }
            out.lightMinute = *light;
            out.darkMinute = *dark;
        }
        if (out.mode == ThemeMode::Sun) {
            if (out.city == "custom") {
                if (!ReadNumber(Text(kLatitude), -90, 90, out.latitude)) { wrong = kLatitude; return L"纬度请输入 -90 到 90，北纬为正。"; }
                if (!ReadNumber(Text(kLongitude), -180, 180, out.longitude)) { wrong = kLongitude; return L"经度请输入 -180 到 180，东经为正。"; }
            }
            double sunrise{}, sunset{};
            if (!ReadNumber(Text(kSunrise), -180, 180, sunrise)) { wrong = kSunrise; return L"日出偏移请输入 -180 到 180 分钟。"; }
            if (!ReadNumber(Text(kSunset), -180, 180, sunset)) { wrong = kSunset; return L"日落偏移请输入 -180 到 180 分钟。"; }
            out.sunriseOffset = static_cast<int>(sunrise);
            out.sunsetOffset = static_cast<int>(sunset);
        }
        if (!out.apps && !out.system) { wrong = kApps; return L"「应用窗口」和「任务栏和开始菜单」至少选一个。"; }
        const std::string typed = Text(kHotkey);
        const Hotkey hotkey = ParseHotkey(typed);
        if (typed.find_first_not_of(' ') != std::string::npos && !hotkey.Valid()) {
            wrong = kHotkey;
            return L"快捷键请写成 Ctrl+Shift+Win+D 这样，至少带一个修饰键。";
        }
        out.hotkey = FormatHotkey(hotkey);
        return {};
    }

    void Refresh() {
        if (building_) return;
        const auto mode = Selected(kMode);
        const bool custom = cities_[std::min(Selected(kCity), cities_.size() - 1)] == "custom";
        for (const int id : {kLightAt, kDarkAt}) EnableWindow(GetDlgItem(window_, id), mode == 1);
        for (const int id : {kCity, kSunrise, kSunset}) EnableWindow(GetDlgItem(window_, id), mode == 0);
        for (const int id : {kLatitude, kLongitude}) EnableWindow(GetDlgItem(window_, id), mode == 0 && custom);
        ThemeSettings draft;
        int wrong = 0;
        const std::wstring problem = Collect(draft, wrong);
        SetDlgItemTextW(window_, kPreview, (problem.empty() ? Preview(draft) : problem).c_str());
    }

    static std::wstring Preview(const ThemeSettings& draft) {
        const auto now = WinThemeSwitch::SystemNow();
        if (draft.mode != ThemeMode::Sun) return L"下一次：" + WinThemeSwitch::DescribeNext(draft, now);
        const auto sun = SunTimesFor(now.minute / 1440, ThemeLocation(draft, now.zone, now.utcOffsetMinutes),
                                     now.utcOffsetMinutes);
        if (sun.kind != SunDay::Normal) return WinThemeSwitch::DescribeNext(draft, now);
        const auto clock = [](long long minute) {
            const std::string text = FormatClock(static_cast<int>(((minute % 1440) + 1440) % 1440));
            return std::wstring(text.begin(), text.end());
        };
        return L"今天日出 " + clock(sun.sunrise) + L"，日落 " + clock(sun.sunset) + L"。下一次：" +
               WinThemeSwitch::DescribeNext(draft, now);
    }

    static LRESULT CALLBACK Proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
        auto* self = reinterpret_cast<ThemeDialog*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
        if (msg == WM_NCCREATE) {
            self = static_cast<ThemeDialog*>(reinterpret_cast<CREATESTRUCTW*>(lp)->lpCreateParams);
            self->window_ = hwnd;
            SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
        }
        if (self && msg == WM_COMMAND) {
            if (LOWORD(wp) == IDCANCEL) { DestroyWindow(hwnd); return 0; }
            if (LOWORD(wp) == IDOK) {
                ThemeSettings next;
                int wrong = 0;
                const std::wstring problem = self->Collect(next, wrong);
                if (!problem.empty()) {
                    MessageBoxW(hwnd, problem.c_str(), L"明暗主题", MB_OK | MB_ICONINFORMATION);
                    SetFocus(GetDlgItem(hwnd, wrong));
                    return 0;
                }
                self->value = next;
                self->accepted = true;
                DestroyWindow(hwnd);
                return 0;
            }
            if (HIWORD(wp) == CBN_SELCHANGE || HIWORD(wp) == EN_CHANGE || LOWORD(wp) == kApps || LOWORD(wp) == kSystem)
                self->Refresh();
        }
        if (self && msg == WM_CLOSE) { DestroyWindow(hwnd); return 0; }
        return DefWindowProcW(hwnd, msg, wp, lp);
    }
};

} // namespace

bool ShowThemeSettings(HWND owner, ThemeSettings& settings) {
    ThemeDialog dialog;
    dialog.value = settings;
    if (!dialog.Run(owner)) return false;
    settings = dialog.value;
    return true;
}

} // namespace windowmark::win
