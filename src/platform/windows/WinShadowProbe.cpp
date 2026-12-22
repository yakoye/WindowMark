#include "WinShadowProbe.h"

#include "WinUtil.h"
#include "windowmark/core/ShadowMeasure.h"

#include <condition_variable>
#include <cstdint>
#include <deque>
#include <iterator>
#include <mutex>
#include <optional>
#include <thread>
#include <unordered_map>

namespace windowmark::win {
namespace {

// 阴影最厚认到多少（96 DPI 下的像素）。Chatterfly 是 36。
constexpr int kReachDip = 64;
// 比这还小的是提示气泡之类，不值得抓。
constexpr LONG kMinSide = 120;
// 拖着改大小时尺寸一直在变，两次测量之间至少隔这么久。
constexpr ULONGLONG kMinIntervalMs = 250;
// 说不准时再试几次：窗口刚出现时内容常常还没画好。试完就算了，等下次尺寸变化。
constexpr ULONGLONG kRetryMs[] = {250, 500, 1500, 3000};

struct Entry {
    DWORD pid{};
    LONG width{};           // 上一次安排测量时的尺寸
    LONG height{};
    UINT dpi{};
    bool pending{};
    unsigned unknowns{};    // 当前尺寸下连续几次说不准
    ULONGLONG nextAt{};     // 早于这个时刻不再安排
    ShadowMargins margins{};   // 屏幕像素；全零就是不收
};

struct Job {
    HWND hwnd{};
    DWORD pid{};
};

struct State {
    std::mutex mutex;
    std::condition_variable wake;
    std::deque<Job> jobs;
    std::unordered_map<HWND, Entry> entries;
    HWND notify{};
    UINT message{};
    bool started{};
};

// 故意不释放：PrintWindow 可能被对面卡死的程序拖住，退出时等不得它，线程随进程一起结束。
State& Shared() {
    static State* state = new State;
    return *state;
}

[[nodiscard]] UINT MonitorDpiOf(HWND hwnd) {
    // 屏幕 DPI 从自家消息窗口问不出来；用显示器的物理尺寸与窗口看到的逻辑尺寸都绕远，
    // GetDpiForMonitor 最直接。shcore 按需加载，不多加一个链接依赖。
    using Fn = HRESULT(WINAPI*)(HMONITOR, int, UINT*, UINT*);
    static const Fn fn = [] {
        const HMODULE module = LoadLibraryExW(L"shcore.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
        return module ? reinterpret_cast<Fn>(
                            reinterpret_cast<void*>(GetProcAddress(module, "GetDpiForMonitor")))
                      : nullptr;
    }();
    UINT x{}, y{};
    if (fn && SUCCEEDED(fn(MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST), 0, &x, &y)) && x) {
        return x;
    }
    return 96;
}

[[nodiscard]] ShadowReading Measure(HWND hwnd) {
    ShadowReading none;
    if (!IsWindowVisible(hwnd) || IsIconic(hwnd) || IsHungAppWindow(hwnd)) return none;
    RECT rect{};
    if (!GetWindowRect(hwnd, &rect)) return none;
    const int width = rect.right - rect.left;
    const int height = rect.bottom - rect.top;
    if (width < kMinSide || height < kMinSide || width > 16384 || height > 16384) return none;

    const HDC dc = CreateCompatibleDC(nullptr);
    if (!dc) return none;
    BITMAPINFO info{};
    info.bmiHeader.biSize = sizeof(info.bmiHeader);
    info.bmiHeader.biWidth = width;
    info.bmiHeader.biHeight = -height;
    info.bmiHeader.biPlanes = 1;
    info.bmiHeader.biBitCount = 32;
    info.bmiHeader.biCompression = BI_RGB;
    void* bits{};
    const HBITMAP bitmap = CreateDIBSection(dc, &info, DIB_RGB_COLORS, &bits, nullptr, 0);
    ShadowReading reading;
    if (bitmap && bits) {
        const HGDIOBJ previous = SelectObject(dc, bitmap);
        constexpr UINT kRenderFullContent = 2;   // PW_RENDERFULLCONTENT，旧 SDK 头里没有
        const bool printed = PrintWindow(hwnd, dc, kRenderFullContent) != FALSE;
        GdiFlush();
        // 抓的过程中改了大小，这张图对不上任何一个尺寸。
        RECT now{};
        const bool same = GetWindowRect(hwnd, &now) && now.right - now.left == width &&
                          now.bottom - now.top == height;
        if (printed && same) {
            // 不认 DPI 的程序由系统放大显示，抓到的却是放大前的小图，画在左上角。
            const UINT screen = MonitorDpiOf(hwnd);
            const UINT own = GetDpiForWindow(hwnd);
            const bool scaled = own != 0 && own < screen;
            const int w = scaled ? MulDiv(width, static_cast<int>(own), static_cast<int>(screen)) : width;
            const int h = scaled ? MulDiv(height, static_cast<int>(own), static_cast<int>(screen)) : height;
            const UINT basis = scaled ? own : screen;
            reading = MeasureShadowOnBlack(static_cast<const std::uint32_t*>(bits), w, h,
                                           static_cast<std::size_t>(width),
                                           MulDiv(kReachDip, static_cast<int>(basis), 96));
            if (scaled && reading.verdict == ShadowVerdict::Found) {
                const auto up = [&](int v) {
                    return MulDiv(v, static_cast<int>(screen), static_cast<int>(own));
                };
                auto& m = reading.margins;
                m = {up(m.left), up(m.top), up(m.right), up(m.bottom)};
            }
        }
        SelectObject(dc, previous);
    }
    if (bitmap) DeleteObject(bitmap);
    DeleteDC(dc);
    return reading;
}

void Work() {
    SetThreadDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    State& state = Shared();
    for (;;) {
        Job job;
        {
            std::unique_lock lock(state.mutex);
            state.wake.wait(lock, [&] { return !state.jobs.empty(); });
            job = state.jobs.front();
            state.jobs.pop_front();
        }
        const ShadowReading reading = Measure(job.hwnd);

        std::lock_guard lock(state.mutex);
        const auto it = state.entries.find(job.hwnd);
        if (it == state.entries.end() || it->second.pid != job.pid) continue;
        Entry& entry = it->second;
        entry.pending = false;
        const ULONGLONG now = GetTickCount64();
        if (reading.verdict == ShadowVerdict::Unknown) {
            // 说不准就留着上一次的结果，过一会儿再试。
            entry.nextAt = entry.unknowns < std::size(kRetryMs) ? now + kRetryMs[entry.unknowns] : 0;
            ++entry.unknowns;
            continue;
        }
        entry.unknowns = 0;
        entry.nextAt = now + kMinIntervalMs;
        const ShadowMargins margins =
            reading.verdict == ShadowVerdict::Found ? reading.margins : ShadowMargins{};
        if (margins == entry.margins) continue;
        entry.margins = margins;
        if (state.notify) PostMessageW(state.notify, state.message, 0, 0);
    }
}

// 值不值得量。每次取窗口边界都会问，所以便宜的判断放前面。
[[nodiscard]] bool Candidate(HWND hwnd, const RECT& rect) {
    const LONG_PTR style = GetWindowLongPtrW(hwnd, GWL_EXSTYLE);
    // 鼠标穿透的是画轨迹、画标注的覆盖层，不是界面。
    if ((style & WS_EX_LAYERED) == 0 || (style & WS_EX_TRANSPARENT) != 0) return false;
    // 用 SetLayeredWindowAttributes 的只是整体调透明度，边界照样由系统管，不会自绘阴影。
    if (GetLayeredWindowAttributes(hwnd, nullptr, nullptr, nullptr)) return false;
    if (rect.right - rect.left < kMinSide || rect.bottom - rect.top < kMinSide) return false;
    // 系统报的边界和窗口矩形不一样，说明它有系统画的边，不是自绘。
    RECT window{};
    if (!GetWindowRect(hwnd, &window) || !EqualRect(&window, &rect)) return false;
    // 铺满整块屏幕的是截图、手势一类的全屏层，抓一帧又慢又没有意义。
    MONITORINFO monitor{};
    monitor.cbSize = sizeof(monitor);
    if (GetMonitorInfoW(MonitorFromRect(&rect, MONITOR_DEFAULTTONEAREST), &monitor)) {
        const RECT& m = monitor.rcMonitor;
        if (rect.left <= m.left && rect.top <= m.top && rect.right >= m.right &&
            rect.bottom >= m.bottom) return false;
    }
    return !IsCloaked(hwnd);
}

} // namespace

void SetShadowProbeNotify(HWND window, UINT message) {
    State& state = Shared();
    std::lock_guard lock(state.mutex);
    state.notify = window;
    state.message = message;
}

void ApplyMeasuredShadow(HWND hwnd, RECT& rect) {
    if (!Candidate(hwnd, rect)) return;
    DWORD pid{};
    GetWindowThreadProcessId(hwnd, &pid);
    const LONG width = rect.right - rect.left;
    const LONG height = rect.bottom - rect.top;
    const UINT dpi = GetDpiForWindow(hwnd);
    const ULONGLONG now = GetTickCount64();

    State& state = Shared();
    std::lock_guard lock(state.mutex);
    auto it = state.entries.find(hwnd);
    // 句柄会被系统拿去给别的窗口用，换了进程就当没见过。
    if (it != state.entries.end() && it->second.pid != pid) {
        state.entries.erase(it);
        it = state.entries.end();
    }
    if (it == state.entries.end()) {
        std::erase_if(state.entries, [](const auto& one) { return !IsWindow(one.first); });
        it = state.entries.emplace(hwnd, Entry{}).first;
        it->second.pid = pid;
    }
    Entry& entry = it->second;
    const bool resized = entry.width != width || entry.height != height || entry.dpi != dpi;
    const bool retry = entry.unknowns > 0 && entry.unknowns <= std::size(kRetryMs);
    if (!entry.pending && (resized || retry) && now >= entry.nextAt) {
        if (resized) entry.unknowns = 0;
        entry.width = width;
        entry.height = height;
        entry.dpi = dpi;
        entry.pending = true;
        state.jobs.push_back({hwnd, pid});
        if (!state.started) {
            state.started = true;
            std::thread(Work).detach();
        }
        state.wake.notify_one();
    }

    const ShadowMargins& m = entry.margins;
    if (m.left + m.right < width && m.top + m.bottom < height) {
        rect.left += m.left;
        rect.top += m.top;
        rect.right -= m.right;
        rect.bottom -= m.bottom;
    }
}

} // namespace windowmark::win
