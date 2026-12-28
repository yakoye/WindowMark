#include "windowmark/core/BorderGeometry.h"
#include "windowmark/core/BorderOcclusion.h"
#include "windowmark/core/ConfigLocation.h"
#include "windowmark/core/DragGeometry.h"
#include "windowmark/core/DragModifiers.h"
#include "windowmark/core/Coordinator.h"
#include "windowmark/core/Hotkey.h"
#include "windowmark/core/ImeGuardPolicy.h"
#include "windowmark/core/LayoutEngine.h"
#include "windowmark/core/LogRetention.h"
#include "windowmark/core/MagneticDock.h"
#include "windowmark/core/PreviewStack.h"
#include "windowmark/core/PinRegistry.h"
#include "windowmark/core/PointerTrail.h"
#include "windowmark/core/Settings.h"
#include "windowmark/core/ShadowMeasure.h"
#include "windowmark/core/ThemeSchedule.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <optional>
#include <random>
#include <unordered_map>

using namespace windowmark;

// assert() expands to nothing under NDEBUG, so a Release test binary would drop
// both the check and any call written inside it. CHECK always evaluates its
// expression, in every configuration.
#define CHECK(...)                                                     \
    do {                                                               \
        if (!(__VA_ARGS__)) {                                          \
            std::fprintf(stderr, "CHECK failed: %s\n  at %s:%d\n",     \
                         #__VA_ARGS__, __FILE__, __LINE__);            \
            std::fflush(stderr);                                       \
            std::exit(1);                                              \
        }                                                              \
    } while (false)

namespace {

class MockWindowBackend final : public IWindowBackend {
public:
    bool Start(EventSink sink) override {
        sink_ = std::move(sink);
        return true;
    }
    void SetGeometrySink(GeometrySink sink) override { geometrySink_ = std::move(sink); }
    void Stop() noexcept override { sink_ = {}; geometrySink_ = {}; }
    std::vector<WindowInfo> EnumerateWindows() override { return windows; }
    std::optional<WindowInfo> QueryWindow(WindowId id) override {
        ++fullQueries;
        for (const auto& w : windows) {
            if (w.id == id) return w;
        }
        return std::nullopt;
    }
    std::optional<Rect> QueryFrame(WindowId id) override {
        ++frameQueries;
        for (const auto& w : windows) {
            if (w.id == id) return w.frame;
        }
        return std::nullopt;
    }
    bool ActivateWindow(WindowId id) override {
        activated = id;
        return true;
    }
    void Resync() override { ++resyncs; }
    void Emit(WindowEvent e) { if (sink_) sink_(e); }
    void EmitGeometry(WindowId id, const Rect& frame) {
        if (geometrySink_) geometrySink_(id, frame);
    }

    std::vector<WindowInfo> windows;
    WindowId activated{};
    // A move must not go down the expensive path. Counted rather than asserted on shape,
    // because the whole point is how often each is called.
    int fullQueries{0};
    int frameQueries{0};
    int resyncs{0};
    EventSink sink_;
    GeometrySink geometrySink_;
};

class MockBorderBackend final : public IBorderBackend {
public:
    bool Start(const Settings& settings) override {
        settings_ = settings;
        started = true;
        return true;
    }
    void Apply(const std::vector<BorderModel>& models) override { last = models; ++applyCount; }
    void MoveBorder(WindowId id, const Rect& frame) override { moves.emplace_back(id, frame); }
    void UpdateSettings(const Settings& settings) override { settings_ = settings; }
    void HealthTick() override { ++healthTicks; }
    void Stop() noexcept override { started = false; last.clear(); }

    Settings settings_{};
    std::vector<BorderModel> last;
    std::vector<std::pair<WindowId, Rect>> moves;
    int applyCount{0};
    int healthTicks{0};
    bool started{false};
};

class MockOverlayBackend final : public IOverlayBackend {
public:
    bool Start(const Settings& settings, OverlayCallbacks callbacks) override {
        settings_ = settings;
        callbacks_ = std::move(callbacks);
        return true;
    }
    void Apply(const std::vector<OverlayModel>& models) override {
        last = models;
        ++applyCount;
    }
    void MoveOverlay(WindowId hostId, const Rect& hostFrame) override {
        moves.emplace_back(hostId, hostFrame);
    }
    void UpdateSettings(const Settings& settings) override {
        settings_ = settings;
        ++settingsUpdates;
    }
    void Stop() noexcept override { last.clear(); }

    Settings settings_;
    OverlayCallbacks callbacks_;
    std::vector<OverlayModel> last;
    // 拖动时书签条走的快路径：只挪位置，不重建模型。两者分开计数才看得出走的是哪条。
    std::vector<std::pair<WindowId, Rect>> moves;
    int applyCount{0};
    int settingsUpdates{0};
};

class MockPreviewBackend final : public IPreviewBackend {
public:
    bool Start(const PreviewSettings&) override { return true; }
    void Show(const PreviewRequest& request) override { last = request; visible = true; }
    void UpdateSettings(const PreviewSettings& settings) override {
        settings_ = settings;
        ++settingsUpdates;
    }
    void Hide() noexcept override { visible = false; }
    void Stop() noexcept override { visible = false; }

    PreviewSettings settings_{};
    PreviewRequest last{};
    bool visible{false};
    int settingsUpdates{0};
};

WindowInfo Make(WindowId id, std::string group, std::string title, int x, bool active = false) {
    return WindowInfo{
        id,
        std::move(group),
        "Code",
        std::move(title),
        Rect{x, 100, x + 700, 800},
        Rect{0, 0, 2560, 1440},
        true,
        false,
        false,
        active,
    };
}

void TestGroupingAndSelfState() {
    Settings settings;
    MockWindowBackend windows;
    MockOverlayBackend overlays;
    MockPreviewBackend previews;

    windows.windows = {
        Make(1, "code.exe", "Grace", 100, true),
        Make(2, "code.exe", "PCIe", 850),
        Make(3, "code.exe", "YeBoard", 1600),
        Make(9, "other.exe", "Single", 300),
    };

    Coordinator coordinator(settings, windows, overlays, previews);
    CHECK(coordinator.Start());
    CHECK(overlays.last.size() == 3);

    for (const auto& model : overlays.last) {
        CHECK(model.items.size() == 3);
        int selfCount = 0;
        int activeCount = 0;
        for (const auto& item : model.items) {
            selfCount += item.isSelf ? 1 : 0;
            activeCount += item.isActive ? 1 : 0;
        }
        CHECK(selfCount == 1);
        CHECK(activeCount == 1);
    }

    const auto colorBefore = overlays.last.front().items[1].color;
    windows.windows[1].frame.left += 20;
    windows.windows[1].frame.right += 20;
    windows.Emit({WindowEventKind::GeometryChanged, 2});
    const auto colorAfter = overlays.last.front().items[1].color;
    CHECK(colorBefore.r == colorAfter.r && colorBefore.g == colorAfter.g && colorBefore.b == colorAfter.b);

    overlays.callbacks_.onActivate(3);
    CHECK(windows.activated == 3);

    coordinator.Stop();
}

// Overlays are owned popups of windows in other processes, and Windows does not keep
// cross-process owner/owned z-order in sync, so a background strip could float above an
// unrelated foreground window. The default is therefore to build a model for every host
// but only mark the active one visible.
void TestActiveWindowOnlyVisibility() {
    Settings settings;
    CHECK(settings.drawer.activeWindowOnly);

    MockWindowBackend windows;
    MockOverlayBackend overlays;
    MockPreviewBackend previews;
    windows.windows = {
        Make(1, "code.exe", "Grace", 100, true),
        Make(2, "code.exe", "PCIe", 850),
        Make(3, "code.exe", "YeBoard", 1600),
    };

    Coordinator coordinator(settings, windows, overlays, previews);
    CHECK(coordinator.Start());
    CHECK(overlays.last.size() == 3);

    const auto visibleHost = [&overlays]() -> WindowId {
        WindowId host = 0;
        int count = 0;
        for (const auto& model : overlays.last) {
            if (model.visible) {
                host = model.hostWindowId;
                ++count;
            }
        }
        return count == 1 ? host : 0;
    };

    CHECK(visibleHost() == 1);

    // Focus moves to another window in the same group: exactly one strip follows it.
    windows.windows[0].active = false;
    windows.windows[2].active = true;
    windows.Emit({WindowEventKind::ActiveChanged, 3});
    CHECK(visibleHost() == 3);

    // With the policy off, every non-minimized host shows its own strip again.
    Settings always = settings;
    always.drawer.activeWindowOnly = false;
    MockWindowBackend windows2;
    MockOverlayBackend overlays2;
    MockPreviewBackend previews2;
    windows2.windows = windows.windows;
    Coordinator permissive(always, windows2, overlays2, previews2);
    CHECK(permissive.Start());
    CHECK(overlays2.last.size() == 3);
    for (const auto& model : overlays2.last) CHECK(model.visible);
    permissive.Stop();

    coordinator.Stop();
}

// Renaming is session-only by design (a generic OS window has no reliable cross-session
// identity), so the contract is: it overrides the title while the window lives, survives
// refreshes, clears on empty, and disappears with the window.
void TestCustomLabels() {
    Settings settings;
    MockWindowBackend windows;
    MockOverlayBackend overlays;
    MockPreviewBackend previews;
    windows.windows = {
        Make(1, "code.exe", "Grace", 100, true),
        Make(2, "code.exe", "PCIe", 850),
    };

    Coordinator coordinator(settings, windows, overlays, previews);
    CHECK(coordinator.Start());

    const auto labelOf = [&overlays](WindowId id) -> std::string {
        for (const auto& model : overlays.last) {
            for (const auto& item : model.items) {
                if (item.targetWindowId == id) return item.label;
            }
        }
        return {};
    };

    CHECK(labelOf(2) == "PCIe");
    CHECK(coordinator.CustomLabel(2).empty());
    CHECK(coordinator.DefaultLabel(2) == "PCIe");

    coordinator.SetCustomLabel(2, "\xE6\x8E\xA5\xE5\x8F\xA3");  // UTF-8 "接口"
    CHECK(coordinator.CustomLabel(2) == "\xE6\x8E\xA5\xE5\x8F\xA3");
    CHECK(labelOf(2) == "\xE6\x8E\xA5\xE5\x8F\xA3");
    CHECK(labelOf(1) == "Grace");

    // A geometry refresh rebuilds every model; the custom name must not be lost.
    windows.windows[1].frame.left += 20;
    windows.Emit({WindowEventKind::GeometryChanged, 2});
    CHECK(labelOf(2) == "\xE6\x8E\xA5\xE5\x8F\xA3");

    // Clearing falls back to the live window title.
    coordinator.SetCustomLabel(2, "");
    CHECK(coordinator.CustomLabel(2).empty());
    CHECK(labelOf(2) == "PCIe");

    // A name attached to a window that goes away must not linger on a recycled id.
    coordinator.SetCustomLabel(2, "gone");
    windows.windows.pop_back();
    windows.Emit({WindowEventKind::StructureChanged, 0});
    CHECK(coordinator.CustomLabel(2).empty());

    coordinator.Stop();
}

// A collapsed tab shows the first few characters of a title, so a title whose first
// characters draw nothing produces a blank tab. Real case: a Chrome page carrying fifty
// zero-width code points before its first glyph.
void TestTitleSanitising() {
    // Ordinary titles come through untouched, including CJK and emoji.
    CHECK(SanitizeTitle("PCIe Report") == "PCIe Report");
    CHECK(SanitizeTitle("\xE6\x8E\xA5\xE5\x8F\xA3") == "\xE6\x8E\xA5\xE5\x8F\xA3");
    CHECK(SanitizeTitle("\xF0\x9F\x93\x8A x") == "\xF0\x9F\x93\x8A x");  // U+1F4CA, 4-byte
    CHECK(SanitizeTitle("").empty());

    // Each invisible class is stripped: ZWNJ, BOM, invisible separator, bidi isolate,
    // soft hyphen, LRM.
    CHECK(SanitizeTitle("\xE2\x80\x8C\xEF\xBB\xBF\xE2\x81\xA3""ab") == "ab");
    CHECK(SanitizeTitle("\xE2\x81\xA6""x\xE2\x81\xA9") == "x");
    CHECK(SanitizeTitle("a\xC2\xAD""b") == "ab");
    CHECK(SanitizeTitle("\xE2\x80\x8E\xE2\x80\x8F""hi") == "hi");

    // The real shape of the bug: the first three characters were all invisible, so a
    // three-character label rendered empty. After stripping, the label starts at a glyph.
    const std::string chrome =
        "\xE2\x80\x8C\xEF\xBB\xBF\xE2\x81\xA2\xE2\x81\xA1\xE2\x81\xA2\xE2\x81\xA4"
        "5.haps";
    CHECK(SanitizeTitle(chrome) == "5.haps");

    // Leading whitespace would take a visible character's place just the same.
    CHECK(SanitizeTitle("  \t x ") == "x");
    CHECK(SanitizeTitle("\xE2\x80\x8B  Report") == "Report");

    // A title that is nothing but invisibles has no glyph to offer; the caller falls back
    // to the app name, which is what an empty title already means.
    CHECK(SanitizeTitle("\xE2\x80\x8C\xE2\x80\x8D\xEF\xBB\xBF").empty());

    // Malformed UTF-8 must not swallow the rest of the string.
    CHECK(SanitizeTitle("a\xFF""b") == "a\xFF""b");
    CHECK(SanitizeTitle("a\xE4\xB8") == "a\xE4\xB8");  // truncated 3-byte sequence
}

// A window that only moved must not be re-queried in full. One 80-step drag of an Excel
// window delivers 274 location events, and the full query costs ~0.7ms of cross-process
// calls each - to re-derive a class name, process path and title that a move cannot have
// changed.
void TestMoveDoesNotRequery() {
    Settings settings;
    MockWindowBackend windows;
    MockOverlayBackend overlays;
    MockPreviewBackend previews;
    windows.windows = {
        Make(1, "code.exe", "A", 100, true),
        Make(2, "code.exe", "B", 900),
    };

    Coordinator coordinator(settings, windows, overlays, previews);
    CHECK(coordinator.Start());

    windows.fullQueries = 0;
    windows.frameQueries = 0;

    // Ten moves of a tracked window.
    for (int i = 0; i < 10; ++i) {
        windows.windows[1].frame.left += 7;
        windows.windows[1].frame.right += 7;
        windows.Emit({WindowEventKind::GeometryChanged, 2});
    }
    CHECK(windows.frameQueries == 10);
    CHECK(windows.fullQueries == 0);

    // A resize can cross a monitor edge or change the maximized state, so it still has to
    // take the full path.
    windows.fullQueries = 0;
    windows.windows[1].frame.right += 50;
    windows.Emit({WindowEventKind::GeometryChanged, 2});
    CHECK(windows.fullQueries == 1);

    // An untracked id has to be looked at properly - it may have just become eligible.
    windows.fullQueries = 0;
    windows.Emit({WindowEventKind::GeometryChanged, 999});
    CHECK(windows.fullQueries == 1);

    // 拖动时的快路径：位置事件直接把书签条挪过去，不重建模型，也不回头去查窗口——
    // 重建走的是节流的那条路。书签条贴在窗口内侧，慢一拍就和窗口内容错开。
    overlays.moves.clear();
    const int appliesBefore = overlays.applyCount;
    windows.fullQueries = 0;
    windows.frameQueries = 0;
    Rect moved = windows.windows[1].frame;
    for (int i = 0; i < 5; ++i) {
        moved.left += 11;
        moved.right += 11;
        windows.EmitGeometry(2, moved);
    }
    CHECK(overlays.moves.size() == 5);
    CHECK(overlays.moves.back().first == 2);
    CHECK(overlays.moves.back().second.left == moved.left);
    CHECK(overlays.applyCount == appliesBefore);
    CHECK(windows.fullQueries == 0 && windows.frameQueries == 0);

    // 书签关掉时这条路也要安静：没有书签条可挪。
    Settings off = coordinator.CurrentSettings();
    off.drawer.enabled = false;
    coordinator.UpdateSettings(off);
    overlays.moves.clear();
    moved.left += 11;
    moved.right += 11;
    windows.EmitGeometry(2, moved);
    CHECK(overlays.moves.empty());

    coordinator.Stop();
}

// The settings UI edits a copy and hands it back; backends must see it without a restart.
void TestSettingsHotUpdate() {
    Settings settings;
    MockWindowBackend windows;
    MockOverlayBackend overlays;
    MockPreviewBackend previews;
    windows.windows = {
        Make(1, "code.exe", "Grace", 100, true),
        Make(2, "code.exe", "PCIe", 850),
    };

    Coordinator coordinator(settings, windows, overlays, previews);
    CHECK(coordinator.Start());
    CHECK(overlays.settingsUpdates == 0);
    CHECK(coordinator.CurrentSettings().drawer.transparency == 0);
    const auto beforeIme = overlays.applyCount;
    coordinator.SetImeGuardEnabled(true);
    CHECK(coordinator.CurrentSettings().imeGuard.enabled);
    CHECK(overlays.settingsUpdates == 0);
    CHECK(previews.settingsUpdates == 0);
    CHECK(overlays.applyCount == beforeIme);
    coordinator.SetImeGuardEnabled(false);
    CHECK(!coordinator.CurrentSettings().imeGuard.enabled);
    CHECK(overlays.applyCount == beforeIme);

    Settings edited = coordinator.CurrentSettings();
    edited.drawer.transparency = 35;
    edited.drawer.collapsedExtent = 44;
    edited.preview.delayMs = 900;
    coordinator.UpdateSettings(edited);

    CHECK(coordinator.CurrentSettings().drawer.transparency == 35);
    CHECK(overlays.settingsUpdates == 1);
    CHECK(overlays.settings_.drawer.collapsedExtent == 44);
    CHECK(previews.settingsUpdates == 1);
    CHECK(previews.settings_.delayMs == 900);
    // Models are re-applied so the new geometry takes effect immediately.
    CHECK(overlays.last.size() == 2);

    coordinator.Stop();
}

// Borders are a separate feature sharing only window tracking: their own switch, every
// top-level window (not just grouped ones), and an unthrottled move path so they do not
// trail a drag.
void TestPinRegistry() {
    PinRegistry pins;
    CHECK(pins.Empty());

    // A window that was ordinary before we pinned it.
    CHECK(pins.Add(1, false));
    CHECK(pins.Contains(1));
    CHECK(pins.Size() == 1);

    // A window that was already always-on-top on its own.
    CHECK(pins.Add(2, true));

    // Pinning twice must not overwrite the recorded original state. If it did, pin, pin
    // again, unpin would leave the window in the state it had after the first pin rather
    // than the one it started in - which for window 2 means silently clearing an
    // always-on-top setting the user made themselves.
    CHECK(!pins.Add(2, false));
    const auto restored = pins.Remove(2);
    CHECK(restored.has_value());
    CHECK(*restored == true);
    CHECK(!pins.Contains(2));

    // Removing something that was never pinned reports nothing rather than guessing.
    CHECK(!pins.Remove(99).has_value());

    // Insertion order is stable, so the tray menu does not reshuffle between openings.
    CHECK(pins.Add(3, false));
    CHECK(pins.Add(4, false));
    const auto snapshot = pins.Snapshot();
    CHECK(snapshot.size() == 3);
    CHECK(snapshot[0].windowId == 1);
    CHECK(snapshot[1].windowId == 3);
    CHECK(snapshot[2].windowId == 4);

    // Drain hands back everything needed to restore, and empties the registry.
    const auto drained = pins.Drain();
    CHECK(drained.size() == 3);
    CHECK(pins.Empty());
    CHECK(pins.Drain().empty());
}

// 边框默认值是在屏幕上试出来的，不是算出来的——代码里看不出为什么是 3 而不是 4。
// 这条测试不验证任何行为，只是不让它们被顺手改掉：真要改，得连这里一起改，那时至少
// 是有意识的。
void TestClipToBounds() {
    using windowmark::ClipToBounds;
    using windowmark::Rect;

    const Rect bounds{0, 0, 100, 100};
    {
        // 整个在框里：原样留下。
        const auto got = ClipToBounds({Rect{10, 10, 20, 20}}, bounds);
        CHECK(got.size() == 1);
        CHECK(got[0].left == 10 && got[0].right == 20);
    }
    {
        // 跨过边界：切掉外面那截。这是边框压任务栏时的形状——窗口贴着工作区底边，
        // 边框往外那两像素落在任务栏上。
        const auto got = ClipToBounds({Rect{10, 90, 20, 110}}, bounds);
        CHECK(got.size() == 1);
        CHECK(got[0].top == 90 && got[0].bottom == 100);
    }
    {
        // 整个在外面：丢掉，不留下空矩形让下游去判。
        CHECK(ClipToBounds({Rect{10, 200, 20, 210}}, bounds).empty());
    }
    {
        // 贴着边界但没越过：不动。
        const auto got = ClipToBounds({Rect{0, 0, 100, 4}}, bounds);
        CHECK(got.size() == 1);
        CHECK(got[0].right == 100);
    }
    {
        // 多段一起，只有越界的那段被切。
        const auto got = ClipToBounds({Rect{0, 0, 10, 10}, Rect{50, 95, 60, 120}}, bounds);
        CHECK(got.size() == 2);
        CHECK(got[1].bottom == 100);
    }
}

void TestImeGuardSettings() {
    using namespace windowmark;
    CHECK(!Settings{}.imeGuard.enabled);
    CHECK(Settings{}.imeGuard.showHints);
    CHECK(ImeGuardPlatformEligible(26300));
    CHECK(!ImeGuardPlatformEligible(19045));
    CHECK(!ImeGuardPlatformEligible(21999));
    CHECK(ImeGuardPlatformEligible(22000));
    CHECK(ImeGuardPlatformEligible(26100));
    CHECK(ImeGuardActuallyActive(true, false, 3, 0));
    CHECK(!ImeGuardActuallyActive(false, false, 3, 0));
    CHECK(!ImeGuardActuallyActive(true, true, 3, 0));
    CHECK(!ImeGuardActuallyActive(true, false, 2, 0));
    CHECK(!ImeGuardActuallyActive(true, false, 3, 1));
    CHECK(ImeGuardRestored(false, 0, 5, 1, 1, 0));
    CHECK(!ImeGuardRestored(false, 3, 5, 1, 1, 0));
    CHECK(!ImeGuardRestored(false, 0, 5, 1, 0, 0));
    CHECK(!ImeGuardRestored(false, 0, 5, 1, 1, 1));
    CHECK(!ImeGuardRestored(true, 0, 5, 1, 1, 0));
    CHECK(!ImeGuardRestored(false, 0, 3, 1, 1, 0));
    const auto path = std::filesystem::temp_directory_path() / "windowmark-ime-guard-test.conf";
    Settings value;
    value.imeGuard.enabled = true;
    value.imeGuard.showHints = false;
    CHECK(Settings::Save(path, value));
    const auto enabled = Settings::LoadOrCreate(path);
    CHECK(enabled.imeGuard.enabled);
    CHECK(!enabled.imeGuard.showHints);
    CHECK(enabled.drawer.enabled == value.drawer.enabled);
    CHECK(enabled.drag.enabled == value.drag.enabled);
    value.imeGuard.enabled = false;
    value.imeGuard.showHints = true;
    CHECK(Settings::Save(path, value));
    CHECK(!Settings::LoadOrCreate(path).imeGuard.enabled);
    CHECK(Settings::LoadOrCreate(path).imeGuard.showHints);
    { std::ofstream out(path); out << "ime_guard.enabled=garbage\n"; }
    CHECK(!Settings::LoadOrCreate(path).imeGuard.enabled);
    { std::ofstream out(path); out << "drawer.enabled=true\n"; }
    CHECK(!Settings::LoadOrCreate(path).imeGuard.enabled);
    std::filesystem::remove(path);
}

void TestDragSettingsRoundTrip() {
    using windowmark::DragModifiers;
    using windowmark::ParseDragModifiers;
    using windowmark::Settings;

    // 默认值：功能默认关闭（它接管全局鼠标事件，不该在用户没要求时就生效），
    // 触发键默认只有右 Alt
    const Settings fresh;
    CHECK(!fresh.drag.enabled);
    CHECK(fresh.drag.modifiers == "RAlt");
    CHECK(fresh.drag.edge.enabled);
    CHECK(fresh.drag.edge.mode == windowmark::EdgeMode::Dwell);
    CHECK(fresh.drag.edge.vertical && fresh.drag.edge.horizontal);
    CHECK(fresh.drag.edge.dwellMs == 250 && fresh.drag.edge.sensitivity == 150);
    CHECK(fresh.drag.excludedAppKeys.empty());

    // 存一次读回来，三个字段都不能变——这是发现读写不对称最有效的手段
    const auto path = std::filesystem::temp_directory_path() / "windowmark-drag-test.conf";
    { std::ofstream out(path); out << "drag.edge_mode=push\n"; }
    CHECK(Settings::LoadOrCreate(path).drag.edge.sensitivity == 150);
    for (const int custom : {10, 100, 175, 300}) {
        { std::ofstream out(path); out << "drag.edge_sensitivity=" << custom << "\n"; }
        const auto loaded = Settings::LoadOrCreate(path);
        CHECK(loaded.drag.edge.sensitivity == custom);
        CHECK(Settings::Save(path, loaded));
        CHECK(Settings::LoadOrCreate(path).drag.edge.sensitivity == custom);
    }
    Settings written;
    written.drag.enabled = true;
    written.drag.edge.enabled = false;
    written.drag.edge.mode = windowmark::EdgeMode::Push;
    written.drag.edge.dwellMs = 600;
    written.drag.edge.sensitivity = 85;
    written.drag.edge.horizontal = false;
    written.drag.modifiers = "RAlt|LWin";
    written.drag.excludedAppKeys = {"c:/apps/photoshop.exe", "c:/apps/gimp.exe"};
    CHECK(Settings::Save(path, written));

    const Settings read = Settings::LoadOrCreate(path);
    CHECK(read.drag.enabled);
    CHECK(!read.drag.edge.enabled);
    CHECK(read.drag.edge.mode == windowmark::EdgeMode::Push);
    CHECK(read.drag.edge.dwellMs == 600 && read.drag.edge.sensitivity == 85);
    CHECK(read.drag.edge.vertical && !read.drag.edge.horizontal);
    CHECK(read.drag.modifiers == "RAlt|LWin");
    CHECK(read.drag.excludedAppKeys.size() == 2);
    // 读回来是排好序的：EncodeList 会排序去重，这样配置文件不会因为勾选顺序不同
    // 而产生无谓的 diff。断言按排序后的顺序写，是在钉住这个行为而不是迁就它。
    CHECK(read.drag.excludedAppKeys[0] == "c:/apps/gimp.exe");
    CHECK(read.drag.excludedAppKeys[1] == "c:/apps/photoshop.exe");

    // 存进去的修饰键必须能被解析回同一组键
    const DragModifiers parsed = ParseDragModifiers(read.drag.modifiers);
    CHECK(parsed.keys.size() == 2);
    CHECK(parsed.Contains(0xA5));   // VK_RMENU
    CHECK(parsed.Contains(0x5B));   // VK_LWIN

    written.drag.modifiers.clear();
    written.drag.edge.enabled = true;
    written.drag.edge.sensitivity = 150;
    CHECK(Settings::Save(path, written));
    const auto automatic = Settings::LoadOrCreate(path).drag;
    CHECK(automatic.enabled && automatic.modifiers.empty());
    CHECK(automatic.edge.enabled && automatic.edge.mode == windowmark::EdgeMode::Push);
    CHECK(automatic.edge.sensitivity == 150);

    std::error_code ec;
    std::filesystem::remove(path, ec);
}

void TestRoundedRing() {
    using windowmark::RingInnerEdge;
    using windowmark::RingOuterEdge;
    using windowmark::RoundedRing;
    using windowmark::RoundedRingOf;

    // 用户定过的那套：width=3、offset=-1（于是 reach=2）、corner_width_extra=1。
    // 往外 3px、往内 1px，整条线 4px。这三个数是用户在屏幕上定的，改动要先问过。
    {
        const RoundedRing ring = RoundedRingOf(3, 1, 0);
        CHECK(ring.width == 4.0F);
        CHECK(RingInnerEdge(ring, 2) == 1.0F);        // 窗口内只盖 1px = -offset
        CHECK(RingOuterEdge(ring, 2) == -3.0F);       // 往窗口外 3px
        CHECK(ring.grow >= 1);                        // 长出去的那截不能被自己裁掉
    }

    // 加宽更大时同样只往外长，内沿纹丝不动
    {
        const RoundedRing ring = RoundedRingOf(3, 3, 0);
        CHECK(ring.width == 6.0F);
        CHECK(RingInnerEdge(ring, 2) == 1.0F);
        CHECK(RingOuterEdge(ring, 2) == -5.0F);
        CHECK(ring.grow >= 3);
    }

    // 加宽为 0 时退化成「线宽就是 border.width」：外 reach、内 -offset，加起来正好 stroke。
    {
        const RoundedRing ring = RoundedRingOf(3, 0, 0);
        CHECK(ring.width == 3.0F);
        CHECK(RingInnerEdge(ring, 2) == 1.0F);
        CHECK(RingOuterEdge(ring, 2) == -2.0F);
        CHECK(ring.grow == 0);
    }

    // 关键不变量：内沿只跟 stroke - reach 有关，**加多少宽都不动**。
    // 加宽往内长正是这次要修的 bug——那会让 offset 说了不算。
    {
        for (int extra = 0; extra <= 12; ++extra) {
            const RoundedRing ring = RoundedRingOf(3, extra, 0);
            CHECK(RingInnerEdge(ring, 2) == 1.0F);
        }
    }

    // 置顶走同一套，只是 stroke 换成 pin.width。内沿同样只盖 1px。
    {
        const RoundedRing ring = RoundedRingOf(10, 3, 0);
        CHECK(ring.width == 13.0F);
        CHECK(RingInnerEdge(ring, 9) == 1.0F);
        CHECK(RingOuterEdge(ring, 9) == -12.0F);
    }

    // cornerInset 把整圈往窗口中心挪，正数往里、负数往外，两条沿一起动。
    {
        const RoundedRing inward = RoundedRingOf(3, 3, 2);
        CHECK(RingInnerEdge(inward, 2) == 3.0F);
        CHECK(RingOuterEdge(inward, 2) == -3.0F);

        const RoundedRing outward = RoundedRingOf(3, 3, -2);
        CHECK(RingInnerEdge(outward, 2) == -1.0F);
        CHECK(RingOuterEdge(outward, 2) == -7.0F);
        // 往外挪得越多，裁剪单元要放得越大，否则挪出去的部分被自己切掉，调了等于没调
        CHECK(outward.grow >= 5);
    }

    // 线宽下限：stroke + extra 再小也得画得出来
    {
        const RoundedRing ring = RoundedRingOf(1, -5, 0);
        CHECK(ring.width >= 1.0F);
    }
}

void TestMagneticDock() {
    using windowmark::DockArrange;
    using windowmark::DockBaseStarts;
    using windowmark::DockItemAt;
    using windowmark::DockItemBase;
    using windowmark::DockItemVisual;
    using windowmark::DockMaxGrowth;
    using windowmark::DockParams;
    using windowmark::DockPrimary;
    using windowmark::DockTargetSizes;
    using windowmark::LayoutDock;
    using windowmark::MagnetInfluence;
    using windowmark::SmoothToward;

    const auto near = [](float a, float b, float eps) { return std::fabs(a - b) <= eps; };

    // --- 衰减函数 ---
    CHECK(MagnetInfluence(0.0F, 120.0F) == 1.0F);
    CHECK(MagnetInfluence(120.0F, 120.0F) == 0.0F);
    CHECK(MagnetInfluence(500.0F, 120.0F) == 0.0F);
    CHECK(near(MagnetInfluence(60.0F, 120.0F), 0.5F, 1e-5F));
    // 余弦，不是直线：R/4 处余弦是 0.8536，直线是 0.75
    CHECK(near(MagnetInfluence(30.0F, 120.0F), 0.8535534F, 1e-4F));
    // 中心是平顶：离中心 1px 几乎不衰减。直线在这里已经掉到 0.9917
    CHECK(MagnetInfluence(1.0F, 120.0F) > 0.9998F);
    CHECK(near(MagnetInfluence(-30.0F, 120.0F), MagnetInfluence(30.0F, 120.0F), 1e-6F));
    for (float d = 0.0F; d < 120.0F; d += 0.5F) {
        CHECK(MagnetInfluence(d + 0.5F, 120.0F) <= MagnetInfluence(d, 120.0F));
    }

    // 七个横排书签：base 宽 44、高 17；第 3 个是激活标签，宽 54、高 23
    std::vector<DockItemBase> items(7, DockItemBase{44.0F, 17.0F});
    items[3] = DockItemBase{54.0F, 23.0F};
    const DockParams params{6.0F, 72.0F, 36.0F, 120.0F};
    const std::vector<float> starts = DockBaseStarts(items, params.gap, 100.0F);
    const auto center = [&](std::size_t i) { return starts[i] + items[i].main * 0.5F; };
    const float lo = starts.front() - params.radius - 20.0F;
    const float hi = starts.back() + items.back().main + params.radius + 20.0F;
    std::vector<DockItemVisual> v;

    // --- 峰值固定：鼠标在任何一个书签中心，它都精确到达峰值，激活标签也一样 ---
    for (std::size_t i = 0; i < items.size(); ++i) {
        LayoutDock(items, starts, params, center(i), 1.0F, v);
        CHECK(near(v[i].influence, 1.0F, 1e-6F));
        CHECK(near(v[i].main, 72.0F, 1e-3F));
        CHECK(near(v[i].cross, 36.0F, 1e-3F));
    }

    // base 已经比峰值大的书签被吸到时保持原样，不会反而缩小
    {
        const std::vector<DockItemBase> tall{{44.0F, 40.0F}};
        const std::vector<float> tallStarts = DockBaseStarts(tall, 6.0F, 0.0F);
        LayoutDock(tall, tallStarts, params, 22.0F, 1.0F, v);
        CHECK(near(v[0].cross, 40.0F, 1e-4F));
    }

    // --- 距离达到半径的书签严格保持 base ---
    LayoutDock(items, starts, params, center(0), 1.0F, v);
    for (std::size_t i = 0; i < items.size(); ++i) {
        if (std::fabs(center(i) - center(0)) >= params.radius) {
            CHECK(v[i].main == items[i].main);
            CHECK(v[i].cross == items[i].cross);
        }
    }

    // --- 间隙不是死区：正中间两侧受力相等且都接近峰值 ---
    {
        const float mid = starts[0] + items[0].main + params.gap * 0.5F;
        LayoutDock(items, starts, params, mid, 1.0F, v);
        CHECK(near(v[0].influence, v[1].influence, 1e-5F));
        CHECK(v[0].influence > 0.85F);
        CHECK(near(v[0].main, v[1].main, 1e-3F));
    }
    // 从第一个书签中心扫到最后一个，任何位置都有书签受到强磁力，不存在「谁都没被选中」
    for (float p = center(0); p <= center(items.size() - 1); p += 0.5F) {
        DockTargetSizes(items, starts, params, p, 1.0F, v);
        float strongest = 0.0F;
        for (const DockItemVisual& item : v) strongest = std::max(strongest, item.influence);
        CHECK(strongest > 0.85F);
    }

    // --- 连续：0.25px 步长正着扫一遍、倒着扫一遍，每一步任何书签的尺寸和位置都没有跳变 ---
    {
        const float pi = 3.14159265F;
        const float slopeMain = (params.peakMain - 44.0F) * pi / (2.0F * params.radius);
        const float slopeCross = (params.peakCross - 17.0F) * pi / (2.0F * params.radius);
        const float slopeStart = 1.0F + static_cast<float>(items.size() + 1) * slopeMain;
        const float step = 0.25F;
        const auto sweep = [&](float from, float to) {
            std::vector<DockItemVisual> prev;
            const float dir = to > from ? step : -step;
            for (float p = from; dir > 0.0F ? p <= to : p >= to; p += dir) {
                LayoutDock(items, starts, params, p, 1.0F, v);
                if (!prev.empty()) {
                    for (std::size_t i = 0; i < items.size(); ++i) {
                        CHECK(std::fabs(v[i].main - prev[i].main) <= step * slopeMain * 1.02F + 1e-3F);
                        CHECK(std::fabs(v[i].cross - prev[i].cross) <= step * slopeCross * 1.02F + 1e-3F);
                        CHECK(std::fabs(v[i].start - prev[i].start) <= step * slopeStart * 1.02F + 1e-3F);
                    }
                }
                prev = v;
            }
        };
        sweep(lo, hi);
        sweep(hi, lo);
    }

    // --- 不动点：鼠标下面那个点始终在鼠标下面；相邻书签之间正好隔一个 gap，不重叠 ---
    for (float p = starts.front(); p < starts.back() + items.back().main; p += 3.7F) {
        LayoutDock(items, starts, params, p, 1.0F, v);
        const int k = DockItemAt(items, starts, p);
        if (k >= 0) {
            const auto ks = static_cast<std::size_t>(k);
            const float f = (p - starts[ks]) / items[ks].main;
            CHECK(near(v[ks].start + f * v[ks].main, p, 1e-3F));
        } else {
            for (std::size_t i = 0; i + 1 < items.size(); ++i) {
                const float end = starts[i] + items[i].main;
                if (p >= end && p < starts[i + 1]) {
                    CHECK(near(v[i].start + v[i].main + (p - end), p, 1e-3F));
                }
            }
        }
        for (std::size_t i = 0; i + 1 < items.size(); ++i) {
            CHECK(near(v[i + 1].start, v[i].start + v[i].main + params.gap, 1e-3F));
        }
    }

    // --- 鼠标在栏外时栏首 / 栏尾原地不动：只向另一侧挤，整条栏不跟着鼠标平移 ---
    {
        const float before = starts.front() - 30.0F;
        LayoutDock(items, starts, params, before, 1.0F, v);
        CHECK(near(v.front().start, starts.front(), 1e-3F));
        const float lastEnd = starts.back() + items.back().main;
        const float after = lastEnd + 30.0F;
        LayoutDock(items, starts, params, after, 1.0F, v);
        CHECK(near(v.back().start + v.back().main, lastEnd, 1e-3F));
    }

    // --- 磁场强度：0 时完全回到 base，0.5 时 influence 减半 ---
    LayoutDock(items, starts, params, center(3), 0.0F, v);
    for (std::size_t i = 0; i < items.size(); ++i) {
        CHECK(v[i].influence == 0.0F);
        CHECK(v[i].main == items[i].main);
        CHECK(v[i].cross == items[i].cross);
        CHECK(near(v[i].start, starts[i], 1e-3F));
    }
    LayoutDock(items, starts, params, center(3), 0.5F, v);
    CHECK(near(v[3].influence, 0.5F, 1e-6F));

    // --- base 与 visual 分离：同样的输入反复算，结果一模一样，base 不被改动 ---
    {
        const std::vector<float> startsBefore = starts;
        std::vector<DockItemVisual> again;
        LayoutDock(items, starts, params, center(2) + 7.0F, 1.0F, v);
        LayoutDock(items, starts, params, center(2) + 7.0F, 1.0F, again);
        for (std::size_t i = 0; i < items.size(); ++i) {
            CHECK(v[i].main == again[i].main);
            CHECK(v[i].start == again[i].start);
        }
        CHECK(starts == startsBefore);
    }

    // --- 主标签：中点附近小幅抖动不来回切换；真的移过去才切；离开磁场没有主标签 ---
    {
        const float mid = starts[0] + items[0].main + params.gap * 0.5F;
        LayoutDock(items, starts, params, mid - 3.0F, 1.0F, v);
        int primary = DockPrimary(v, -1, 0.02F);
        CHECK(primary == 0);
        for (int t = 0; t < 20; ++t) {
            LayoutDock(items, starts, params, mid + ((t % 2) != 0 ? 0.4F : -0.4F), 1.0F, v);
            primary = DockPrimary(v, primary, 0.02F);
            CHECK(primary == 0);
        }
        LayoutDock(items, starts, params, center(1), 1.0F, v);
        primary = DockPrimary(v, primary, 0.02F);
        CHECK(primary == 1);
        LayoutDock(items, starts, params, -1000.0F, 1.0F, v);
        CHECK(DockPrimary(v, primary, 0.02F) == -1);
    }

    // --- 最大挤开量：和更密的采样一致，给窗口留的余量不会不够 ---
    {
        const float growth = DockMaxGrowth(items, params);
        float dense = 0.0F;
        for (float p = lo; p <= hi; p += 0.25F) {
            DockTargetSizes(items, starts, params, p, 1.0F, v);
            float total = 0.0F;
            for (std::size_t i = 0; i < items.size(); ++i) total += v[i].main - items[i].main;
            dense = std::max(dense, total);
        }
        CHECK(growth > 0.0F);
        CHECK(std::fabs(growth - dense) <= 0.05F);
    }

    // --- 指数逼近 ---
    CHECK(SmoothToward(10.0F, 20.0F, 0.0F, 30.0F) == 10.0F);
    CHECK(SmoothToward(10.0F, 20.0F, 5.0F, 0.0F) == 20.0F);
    CHECK(SmoothToward(10.0F, 20.0F, 1000.0F, 30.0F) == 20.0F);
    CHECK(near(SmoothToward(10.0F, 20.0F, 30.0F, 30.0F), 10.0F + 10.0F * (1.0F - std::exp(-1.0F)),
               1e-3F));
    CHECK(SmoothToward(20.0F, 10.0F, 30.0F, 30.0F) < 20.0F);
    CHECK(SmoothToward(10.0F, 10.005F, 1.0F, 30.0F) == 10.005F);

    // --- 命中：左闭右开，间隙和栏外都是 -1 ---
    CHECK(DockItemAt(items, starts, center(2)) == 2);
    CHECK(DockItemAt(items, starts, starts[2]) == 2);
    CHECK(DockItemAt(items, starts, starts[2] + items[2].main) == -1);
    CHECK(DockItemAt(items, starts, starts[0] - 1.0F) == -1);
}

void TestPreviewStack() {
    using windowmark::LayoutPreviewStack;
    using windowmark::Placement;
    using windowmark::PreviewStackInput;
    using windowmark::PreviewStackLayout;
    using windowmark::RectF;
    using windowmark::RectsOverlap;

    const auto near = [](float a, float b) { return std::fabs(a - b) <= 1e-3F; };
    const RectF work{0.0F, 0.0F, 1920.0F, 1080.0F};

    // 五个书签，主轴每个 44、间距 6，从 400 开始；深度 17 25 36 25 17（主标签是第 2 个）
    const float depths[5] = {17.0F, 25.0F, 36.0F, 25.0F, 17.0F};
    const auto makeInput = [&](Placement placement, float root) {
        PreviewStackInput in;
        in.placement = placement;
        in.workArea = work;
        in.rootEdge = root;
        for (int i = 0; i < 5; ++i) {
            const float start = 400.0F + 50.0F * static_cast<float>(i);
            const float end = start + 44.0F;
            const float d = depths[i];
            switch (placement) {
            case Placement::Top: in.tabs.push_back(RectF{start, root, end, root + d}); break;
            case Placement::Left: in.tabs.push_back(RectF{root, start, root + d, end}); break;
            case Placement::Right: in.tabs.push_back(RectF{root - d, start, root, end}); break;
            default: in.tabs.push_back(RectF{start, root - d, end, root}); break;
            }
        }
        in.anchorMain = 400.0F + 100.0F + 22.0F;   // 主标签中心
        const bool side = placement == Placement::Left || placement == Placement::Right;
        in.titleMain = side ? 180.0F : 200.0F;      // 竖排标题主轴是高度
        in.titleCross = 24.0F;
        in.thumbnailMain = side ? 300.0F : 480.0F;
        in.thumbnailCross = side ? 480.0F : 300.0F;
        in.titleGap = 7.0F;
        in.thumbnailGap = 10.0F;
        in.minThumbnailMain = 80.0F;
        in.minThumbnailCross = 80.0F;
        return in;
    };
    const auto noOverlap = [&](const PreviewStackInput& in, const PreviewStackLayout& out) {
        if (RectsOverlap(out.title, out.thumbnail)) return false;
        for (const RectF& tab : in.tabs) {
            if (RectsOverlap(out.title, tab)) return false;
            if (out.thumbnailVisible && RectsOverlap(out.thumbnail, tab)) return false;
        }
        return true;
    };

    // --- Bottom：从下往上 书签 → 标题 → 缩略图，间距精确 ---
    {
        const PreviewStackInput in = makeInput(Placement::Bottom, 1000.0F);
        const PreviewStackLayout out = LayoutPreviewStack(in);
        CHECK(noOverlap(in, out));
        CHECK(out.thumbnailVisible);
        CHECK(near(out.title.bottom, 1000.0F - 36.0F - 7.0F));
        CHECK(near(out.title.height(), 24.0F));
        CHECK(near((out.title.left + out.title.right) * 0.5F, in.anchorMain));
        CHECK(near(out.thumbnail.bottom, out.title.top - 10.0F));
        CHECK(near(out.thumbnail.height(), 300.0F));
        CHECK(near((out.thumbnail.left + out.thumbnail.right) * 0.5F, in.anchorMain));
    }

    // --- 四个方向：三段都不重叠；Top/Bottom、Left/Right 严格镜像 ---
    {
        const PreviewStackInput bIn = makeInput(Placement::Bottom, 1000.0F);
        const PreviewStackInput tIn = makeInput(Placement::Top, 80.0F);
        const PreviewStackInput lIn = makeInput(Placement::Left, 300.0F);
        const PreviewStackInput rIn = makeInput(Placement::Right, 1600.0F);
        const PreviewStackLayout b = LayoutPreviewStack(bIn);
        const PreviewStackLayout t = LayoutPreviewStack(tIn);
        const PreviewStackLayout l = LayoutPreviewStack(lIn);
        const PreviewStackLayout r = LayoutPreviewStack(rIn);
        CHECK(noOverlap(bIn, b));
        CHECK(noOverlap(tIn, t));
        CHECK(noOverlap(lIn, l));
        CHECK(noOverlap(rIn, r));

        // Top：从上往下，离根边的距离和 Bottom 完全一样
        CHECK(near(t.title.top - 80.0F, 1000.0F - b.title.bottom));
        CHECK(near(t.thumbnail.top - 80.0F, 1000.0F - b.thumbnail.bottom));
        CHECK(near(t.title.left, b.title.left));
        // Left：从左往右；Right：从右往左，离根边的距离一样
        CHECK(near(l.title.left, 300.0F + 36.0F + 7.0F));
        CHECK(near(l.thumbnail.left, l.title.right + 10.0F));
        CHECK(near(1600.0F - r.title.right, l.title.left - 300.0F));
        CHECK(near(1600.0F - r.thumbnail.right, l.thumbnail.left - 300.0F));
        CHECK(near(r.title.top, l.title.top));
        // 竖排标题：主轴是高度
        CHECK(near(l.title.height(), 180.0F));
        CHECK(near(l.title.width(), 24.0F));
    }

    // --- 标题比主标签宽，盖到一个更深的邻居：必须躲开那个邻居，而不是只看主标签 ---
    {
        PreviewStackInput in = makeInput(Placement::Bottom, 1000.0F);
        in.tabs[3].top = 1000.0F - 40.0F;   // 右边邻居比主标签还深
        const PreviewStackLayout out = LayoutPreviewStack(in);
        CHECK(noOverlap(in, out));
        CHECK(near(out.title.bottom, 1000.0F - 40.0F - 7.0F));
    }

    // --- 贴近工作区边缘：主轴夹回工作区，不跑出屏幕 ---
    {
        PreviewStackInput in = makeInput(Placement::Bottom, 1000.0F);
        in.anchorMain = 30.0F;
        PreviewStackLayout out = LayoutPreviewStack(in);
        CHECK(near(out.title.left, 0.0F));
        CHECK(near(out.thumbnail.left, 0.0F));
        in.anchorMain = 1900.0F;
        out = LayoutPreviewStack(in);
        CHECK(near(out.title.right, 1920.0F));
        CHECK(near(out.thumbnail.right, 1920.0F));
    }

    // --- 交叉轴放不下：缩略图等比缩小，仍不重叠、不出工作区 ---
    {
        PreviewStackInput in = makeInput(Placement::Bottom, 200.0F);
        const PreviewStackLayout out = LayoutPreviewStack(in);
        CHECK(out.thumbnailVisible);
        CHECK(noOverlap(in, out));
        CHECK(out.thumbnail.top >= -1e-3F);
        CHECK(out.thumbnail.height() < 300.0F);
        CHECK(near(out.thumbnail.width() / out.thumbnail.height(), 480.0F / 300.0F));
        CHECK(near(out.thumbnail.bottom, out.title.top - 10.0F));
    }
    // 缩到比下限还小：不显示，标题照样摆好
    {
        PreviewStackInput in = makeInput(Placement::Bottom, 140.0F);
        const PreviewStackLayout out = LayoutPreviewStack(in);
        CHECK(!out.thumbnailVisible);
        CHECK(near(out.title.bottom, 140.0F - 36.0F - 7.0F));
    }
    // 没有缩略图（书签指向宿主自己）：只有标题
    {
        PreviewStackInput in = makeInput(Placement::Bottom, 1000.0F);
        in.thumbnailMain = 0.0F;
        const PreviewStackLayout out = LayoutPreviewStack(in);
        CHECK(!out.thumbnailVisible);
        CHECK(near(out.title.bottom, 1000.0F - 36.0F - 7.0F));
    }

    // --- 主标签长高时：标题和缩略图同步外移，两个间距始终不变 ---
    for (float depth = 17.0F; depth <= 36.0F; depth += 0.5F) {
        PreviewStackInput in = makeInput(Placement::Bottom, 1000.0F);
        in.tabs[2].top = 1000.0F - depth;
        in.tabs[1].top = 1000.0F - 17.0F;
        in.tabs[3].top = 1000.0F - 17.0F;
        const PreviewStackLayout out = LayoutPreviewStack(in);
        CHECK(noOverlap(in, out));
        CHECK(near(out.title.bottom, 1000.0F - depth - 7.0F));
        CHECK(near(out.thumbnail.bottom, out.title.top - 10.0F));
    }
}

void TestContinuousPush() {
    using namespace windowmark;
    EdgePush x, y;
    const Rect screen{0, 0, 1920, 1080};
    const Rect work{0, 0, 1920, 1040};
    const Rect over{1700, 800, 2050, 1090};
    const auto right = RevealOffset(SwapAxes(over), SwapAxes(screen), SwapAxes(work), 900,
                                    RevealEdge::Bottom);
    const auto down = RevealOffset(over, screen, work, 1919, RevealEdge::Bottom);
    CHECK(right == -130 && down == -50);
    x.Add(1918, 0, 1920, 12, 100);
    CHECK(!x.Pending());
    x.Add(1919, 0, 1920, 12, 100);
    y.Add(1079, 0, 1080, 15, 100);
    CHECK(LimitPush(x.Take(1919, 0, 1920), right) == -12);
    CHECK(LimitPush(y.Take(1079, 0, 1080), down) == -15);
    CHECK(!x.Pending() && !y.Pending());
    CHECK(x.Take(1919, 0, 1920) == 0);  // 停手不漂移
    CHECK(LimitPush(-100, -5) == -5);
    CHECK(LimitPush(8, 3) == 3);
    CHECK(LimitPush(12, -10) == 0);
    CHECK(LimitPush(-12, 0) == 0);

    // 7.100 的对话框会将请求的 358 回读成 357、353 回读成 352。
    EdgePush pixels;
    int actual = 360;
    for (int i = 1; i <= 10; ++i) {
        const int desired = actual + pixels.Step(actual, -1, -180, i * 50);
        CHECK(desired == 360 - i);
        actual = desired == 358 || desired == 353 ? desired - 1 : desired;
    }
    CHECK(actual == 350);
    CHECK(pixels.Step(349, 0, -180, 550) == 0);
    CHECK(pixels.Step(349, -1, -180, 850) == -1);  // 停顿后重新取实测值
    CHECK(pixels.Step(347, 2, 20, 880) == 2);  // 反向不继承误差
    CHECK(pixels.Step(350, 2, 20, 900) == 1);
    CHECK(pixels.Step(350, 8, 2, 930) == 2);  // 修正后仍受余量约束
    CHECK(pixels.Step(390, 2, 20, 950) == 2);

    // 右侧副屏只从 y=600 开始相接。上半段能推窗，下半段留给跨屏。
    const auto beside = [](int px, int py) { return px >= 1920 && py >= 600; };
    int dx = -12, dy = 0;
    RespectDisplaySeams(screen, 1919, 500, dx, dy, beside);
    CHECK(dx == -12);
    RespectDisplaySeams(screen, 1919, 800, dx, dy, beside);
    CHECK(dx == 0);
    dx = -12;
    dy = -15;
    RespectDisplaySeams(screen, 1919, 1079, dx, dy, beside);
    CHECK(dx == 0 && dy == -15);
    dx = -12;
    RespectDisplaySeams(screen, 1919, 1079, dx, dy,
                        [](int px, int py) { return px == 1920 && py == 1080; });
    CHECK(dx == 0 && dy == 0);
    dx = 9;
    dy = 11;
    RespectDisplaySeams(screen, 0, 0, dx, dy,
                        [](int px, int py) { return px < 0 || py < 0; });
    CHECK(dx == 0 && dy == 0);
    const Rect left{-35, 10, 200, 500};
    CHECK(RevealOffset(SwapAxes(left), SwapAxes(screen), SwapAxes(work), 200, RevealEdge::Top) == 35);

    // 副屏负坐标，左推、上推、反向取消和离开边缘。
    x.Add(-1920, -1920, 0, -5, 100);
    y.Add(360, 360, 1440, -15, 100);
    CHECK(x.Take(-1920, -1920, 0) == 5);
    CHECK(y.Take(360, 360, 1440) == 15);
    x.Add(-1920, -1920, 0, -10, 100);
    x.Add(-1920, -1920, 0, 1, 100);
    CHECK(!x.Pending());
    x.Add(-1, -1920, 0, 15, 100);
    CHECK(x.Take(-2, -1920, 0) == 0);

    // 同一帧的多个报告累加，小数余量跨帧保存，换边清空。
    x.Add(0, 0, 1920, -1, 50);
    CHECK(!x.Pending());
    x.Add(0, 0, 1920, -2, 50);
    CHECK(x.Take(0, 0, 1920) == 1);
    x.Add(0, 0, 1920, -1, 50);
    CHECK(x.Take(0, 0, 1920) == 1);
    x.Add(0, 0, 1920, -1, 50);
    x.Add(1919, 0, 1920, 1, 50);
    x.Add(1919, 0, 1920, 1, 50);
    CHECK(x.Take(1919, 0, 1920) == -1);
    y.Add(1079, 0, 1080, 3, 200);
    y.Add(1079, 0, 1080, 5, 200);
    CHECK(y.Take(1079, 0, 1080) == -16);
    y.Add(1079, 0, 1080, 0, 100);
    CHECK(!y.Pending());
    EdgeHover hover;
    const Rect sx = SwapAxes(screen), wx = SwapAxes(work);
    CHECK(hover.Sample(0, sx, wx, 900, 1300, 0, 600) == RevealEdge::None);
    CHECK(hover.Sample(7, sx, wx, 900, 1919, 100, 600) == RevealEdge::None);
    CHECK(hover.Sample(7, sx, wx, 900, 1919, 699, 600) == RevealEdge::None);
    CHECK(hover.Sample(7, sx, wx, 900, 1919, 700, 600) == RevealEdge::Bottom);
}

void TestDragGeometry() {
    using windowmark::ApplyDrag;
    using windowmark::CenterInWorkArea;
    using windowmark::DragEdges;
    using windowmark::HitZone;
    using windowmark::IsTap;
    using windowmark::Rect;

    // 300x300 的窗口，九宫格每格正好 100
    const Rect frame{0, 0, 300, 300};

    // 四角各拉两条边
    {
        const DragEdges tl = HitZone(frame, 50, 50);
        CHECK(tl.left && tl.top && !tl.right && !tl.bottom);
        const DragEdges br = HitZone(frame, 250, 250);
        CHECK(!br.left && !br.top && br.right && br.bottom);
        const DragEdges tr = HitZone(frame, 250, 50);
        CHECK(!tr.left && tr.top && tr.right && !tr.bottom);
        const DragEdges bl = HitZone(frame, 50, 250);
        CHECK(bl.left && !bl.top && !bl.right && bl.bottom);
    }

    // 四边各拉一条
    {
        const DragEdges top = HitZone(frame, 150, 50);
        CHECK(!top.left && top.top && !top.right && !top.bottom);
        const DragEdges right = HitZone(frame, 250, 150);
        CHECK(!right.left && !right.top && right.right && !right.bottom);
    }

    // 正中间 = 移动（四条边一起动），否则中间按下无事可做
    {
        const DragEdges middle = HitZone(frame, 150, 150);
        CHECK(middle.IsMove());
    }

    // 边界值：正好落在格线上。100 属于中间格（左闭右开），这条必须钉死，
    // 否则 off-by-one 会让某一列的行为随窗口尺寸漂移。
    //
    // y 取 50 而不是 150：正中格（中列 + 中行）有「等同于移动」这条特殊规则，四条边
    // 全为真，会把要测的列归属整个盖过去。测哪一维的格线，另一维就得避开中间。
    {
        CHECK(!HitZone(frame, 100, 50).left);
        CHECK(HitZone(frame, 99, 50).left);
        CHECK(HitZone(frame, 200, 50).right);
        CHECK(!HitZone(frame, 199, 50).right);
        // 行方向同理，x 避开中间
        CHECK(!HitZone(frame, 50, 100).top);
        CHECK(HitZone(frame, 50, 99).top);
        CHECK(HitZone(frame, 50, 200).bottom);
        CHECK(!HitZone(frame, 50, 199).bottom);
    }

    // 极窄窗口：格子退化也不能崩，也不能算出既 left 又 right
    {
        const Rect thin{0, 0, 2, 2};
        const DragEdges e = HitZone(thin, 1, 1);
        CHECK(!(e.left && e.right && !e.IsMove()));
    }

    // 窗口不在原点时，命中判断按相对位置
    {
        const Rect offset{1000, 500, 1300, 800};
        CHECK(HitZone(offset, 1050, 550).left);
        CHECK(HitZone(offset, 1250, 750).bottom);
    }

    // 移动：四条边同幅度平移，尺寸不变
    {
        const DragEdges move{true, true, true, true};
        const Rect moved = ApplyDrag(frame, move, 40, -20, 100, 100);
        CHECK(moved.left == 40);
        CHECK(moved.top == -20);
        CHECK(moved.width() == 300);
        CHECK(moved.height() == 300);
    }

    // 缩放右下角
    {
        const DragEdges br{false, false, true, true};
        const Rect sized = ApplyDrag(frame, br, 50, 30, 100, 100);
        CHECK(sized.left == 0);
        CHECK(sized.top == 0);
        CHECK(sized.right == 350);
        CHECK(sized.bottom == 330);
    }

    // 缩放左上角：动的是左上，右下不动
    {
        const DragEdges tl{true, true, false, false};
        const Rect sized = ApplyDrag(frame, tl, 20, 10, 100, 100);
        CHECK(sized.left == 20);
        CHECK(sized.top == 10);
        CHECK(sized.right == 300);
        CHECK(sized.bottom == 300);
    }

    // --- 单击判定 ---

    // 一动没动，和手抖一两个像素，都算单击
    {
        CHECK(IsTap(0, 0, 4));
        CHECK(IsTap(2, -3, 4));
        CHECK(IsTap(4, 4, 4));
        CHECK(IsTap(-4, -4, 4));
    }

    // 越过阈值就是拖动。两个方向分别判断，一个方向超了就够。
    {
        CHECK(!IsTap(5, 0, 4));
        CHECK(!IsTap(0, -5, 4));
        CHECK(!IsTap(300, 200, 4));
    }

    // slop 为 0：只有纹丝不动才算单击。负数当 0 用，不能反过来把什么都算成单击。
    {
        CHECK(IsTap(0, 0, 0));
        CHECK(!IsTap(1, 0, 0));
        // 负 slop 归零后仍然认得「纹丝不动」。用 (1,0,-10) 测不出来：夹与不夹都是 false，
        // 那条断言在两种实现下都通过，等于没测。
        CHECK(IsTap(0, 0, -10));
        CHECK(!IsTap(1, 0, -10));
    }

    // 7.100 副屏的 Recording Options。可见边框与原始矩形相差 9px。
    {
        using windowmark::EdgeHover;
        using windowmark::RevealEdge;
        using windowmark::RevealOffset;
        const Rect monitor{-1920, 360, 0, 1440};
        const Rect work{-1920, 360, 0, 1380};
        const Rect dialog{-1511, 360, -409, 1570};
        const auto bottom = RevealEdge::Bottom;
        const auto top = RevealEdge::Top;
        const auto none = RevealEdge::None;
        CHECK(RevealOffset(dialog, monitor, work, -900, bottom) == -190);
        CHECK(RevealOffset(dialog, monitor, work, -409, bottom) == 0);
        CHECK(RevealOffset(dialog, monitor, work, -900, top) == 0);
        CHECK(RevealOffset(monitor, monitor, work, -900, bottom) == 0);
        CHECK(RevealOffset(work, monitor, work, -900, bottom) == 0);
        const Rect moved = ApplyDrag(dialog, {true, true, true, true}, 0, -190, 1, 1);
        CHECK(moved.bottom == work.bottom && moved.height() == dialog.height());
        CHECK(RevealOffset(moved, monitor, work, -900, top) == 190);
        CHECK(RevealOffset(moved, monitor, work, -900, bottom) == 0);
        CHECK(RevealOffset({-1100, 940, -700, 1400}, monitor, work, -900, bottom) == -20);

        EdgeHover hover;
        CHECK(hover.Sample(1, monitor, work, -960, 1439, 0) == none);
        CHECK(hover.Sample(1, monitor, work, -960, 1439, 500) == none);
        CHECK(hover.Sample(1, monitor, work, -960, 800, 510) == none);
        CHECK(hover.Sample(1, monitor, work, -960, 1439, 520) == none);
        CHECK(hover.Sample(1, monitor, work, -960, 1439, 769) == none);
        CHECK(hover.Sample(1, monitor, work, -960, 1438, 770) == bottom);
        CHECK(hover.Sample(1, monitor, work, -960, 1438, 1200) == none);
        CHECK(hover.Sample(1, monitor, work, -960, 360, 1210) == none);
        CHECK(hover.Sample(1, monitor, work, -960, 360, 1460) == top);
        CHECK(hover.Sample(1, monitor, work, -960, 1379, 1470) == none);
        CHECK(hover.Sample(1, monitor, work, -960, 1379, 1720) == bottom);
        CHECK(hover.Sample(1, monitor, work, -960, 360, 1800) == none);
        CHECK(hover.Sample(2, monitor, work, -960, 360, 2070) == none);
        CHECK(hover.Sample(2, monitor, work, -960, 1439, 2200) == none);
        CHECK(hover.Sample(2, {0, 0, 2560, 1440}, {0, 0, 2560, 1380}, 960, 1439, 2500) == none);
        CHECK(hover.Sample(2, monitor, work, -960, 1020, 2800) == none);
        CHECK(hover.Sample(2, monitor, work, -960, 1439, 2900) == none);
        CHECK(hover.Sample(2, monitor, work, -960, 1150, 3050) == none);
        CHECK(hover.Sample(2, monitor, work, -960, 1150, 3350) == none);

        // 副屏有可见的非前台对话框。中部不查窗口，触边后才知道目标。
        EdgeHover visible;
        CHECK(visible.Sample(0, monitor, work, -960, 800, 0) == none);
        CHECK(visible.Sample(7, monitor, work, -960, 367, 50) == none);
        CHECK(visible.Sample(7, monitor, work, -960, 360, 300) == top);
        CHECK(visible.Sample(7, monitor, work, -960, 360, 600) == none);
        CHECK(visible.Sample(0, monitor, work, -960, 800, 700) == none);
        CHECK(visible.Sample(7, monitor, work, -960, 1439, 800) == none);
        CHECK(visible.Sample(7, monitor, work, -960, 1439, 1050) == bottom);
        // 指针静止时被别的窗口盖住，不能移动被盖住的对话框或新窗口。
        CHECK(visible.Sample(7, monitor, work, -960, 360, 1100) == none);
        CHECK(visible.Sample(8, monitor, work, -960, 360, 1300) == none);
        CHECK(visible.Sample(8, monitor, work, -960, 360, 1600) == none);
        // 沿上沿横移进入目标，停留时间重新计算。
        CHECK(visible.Sample(7, monitor, work, -800, 360, 1700) == none);
        CHECK(visible.Sample(7, monitor, work, -800, 360, 1949) == none);
        CHECK(visible.Sample(7, monitor, work, -800, 360, 1950) == top);
    }

    // ToDesk 输入的是绝对位置。重复抵边不重置时间，离开或过期立即停止。
    {
        using windowmark::AbsolutePush;
        CHECK(AbsolutePush::Direction(-1920, -1920, 0) == 1);
        CHECK(AbsolutePush::Direction(-2, -1920, 0) == -1);
        CHECK(AbsolutePush::Direction(-3, -1920, 0) == 0);
        CHECK(AbsolutePush::Direction(0, -1920, 0) == 0);
        AbsolutePush push;
        push.Enter(-1, 1000);
        push.Enter(-1, 1080);
        CHECK(push.Tick(-1, 150, 1119) == 0);
        CHECK(push.Tick(-1, 150, 1140) == -12);
        CHECK(push.Tick(-1, 150, 1160) == -12);
        CHECK(push.Tick(0, 150, 1170) == 0 && !push.Active());
        CHECK(push.Tick(-1, 150, 1250) == 0);
        push.Enter(1, 1300);
        CHECK(push.Tick(1, 10, 1430) == 0);
        CHECK(push.Tick(1, 10, 1445) == 1);
        CHECK(push.Tick(1, 300, 1465) == 24);
        CHECK(push.Tick(1, 300, 2400) == 0 && !push.Active());
        push.Enter(-1, 3000);
        CHECK(push.Tick(1, 100, 3200) == 0 && !push.Active());
    }

    // --- 居中 ---

    // 普通情形：尺寸不变，四周留白相等
    {
        const Rect work{0, 0, 1000, 800};
        const Rect centered = CenterInWorkArea(Rect{700, 600, 900, 700}, work);
        CHECK(centered.width() == 200);
        CHECK(centered.height() == 100);
        CHECK(centered.left == 400);
        CHECK(centered.top == 350);
        CHECK(centered.left - work.left == work.right - centered.right);
        CHECK(centered.top - work.top == work.bottom - centered.bottom);
    }

    // 工作区不在原点（副屏、任务栏占掉一条）时按工作区自己的坐标算
    {
        const Rect work{-1920, 360, 0, 1400};
        const Rect centered = CenterInWorkArea(Rect{5000, 5000, 5400, 5200}, work);
        CHECK(centered.width() == 400);
        CHECK(centered.height() == 200);
        CHECK(centered.left == -1160);
        CHECK(centered.top == 780);
    }

    // 窗口比工作区高：纵向夹到顶，标题栏必须留在屏幕里——这个手势就是为「够不着标题栏」
    // 而存在的，居中反而把它顶出去就本末倒置了。
    {
        const Rect work{0, 100, 1000, 700};
        const Rect centered = CenterInWorkArea(Rect{0, 0, 300, 900}, work);
        CHECK(centered.top == 100);
        CHECK(centered.height() == 900);
    }

    // 窗口比工作区宽：横向不夹，左右均等溢出，两边都还够得着
    {
        const Rect work{0, 0, 1000, 800};
        const Rect centered = CenterInWorkArea(Rect{0, 0, 1400, 200}, work);
        CHECK(centered.left == -200);
        CHECK(centered.right == 1200);
        CHECK(centered.left - work.left == work.right - centered.right);
    }

    // 最小尺寸：继续拖也不会缩过头，更不会反转
    {
        const DragEdges br{false, false, true, true};
        const Rect clamped = ApplyDrag(frame, br, -400, -400, 100, 100);
        CHECK(clamped.width() == 100);
        CHECK(clamped.height() == 100);
        CHECK(clamped.left == 0);
        CHECK(clamped.top == 0);
    }

    // 从左上角缩到下限时，固定的应当是右下角
    {
        const DragEdges tl{true, true, false, false};
        const Rect clamped = ApplyDrag(frame, tl, 400, 400, 100, 100);
        CHECK(clamped.width() == 100);
        CHECK(clamped.height() == 100);
        CHECK(clamped.right == 300);
        CHECK(clamped.bottom == 300);
    }

    // 移动不受最小尺寸影响——把窗口拖出屏幕是用户的自由，Windows 自己也允许
    {
        const DragEdges move{true, true, true, true};
        const Rect moved = ApplyDrag(frame, move, -5000, -5000, 100, 100);
        CHECK(moved.width() == 300);
        CHECK(moved.height() == 300);
    }
}

void TestDragModifiers() {
    using windowmark::DragModifiers;
    using windowmark::FormatDragModifiers;
    using windowmark::ParseDragModifiers;
    using windowmark::ParseKeyName;
    using windowmark::PresetModifiers;

    // 六个预设各自能解析，且往返稳定
    for (const auto& preset : PresetModifiers()) {
        const DragModifiers one = ParseDragModifiers(preset.name);
        CHECK(one.keys.size() == 1);
        CHECK(one.Contains(preset.vk));
        CHECK(FormatDragModifiers(one) == preset.name);
    }

    // 左右必须分得开——整个功能的前提。不分的话按左 Alt 也会触发，和应用自己的
    // Alt+拖动撞上，而这种错误肉眼极难发现。
    const DragModifiers rightAlt = ParseDragModifiers("RAlt");
    CHECK(rightAlt.Contains(0xA5));    // VK_RMENU
    CHECK(!rightAlt.Contains(0xA4));   // VK_LMENU

    // 多个键：任一按下即触发，所以是集合不是组合
    const DragModifiers two = ParseDragModifiers("RAlt|LWin");
    CHECK(two.keys.size() == 2);
    CHECK(two.Contains(0xA5));
    CHECK(two.Contains(0x5B));         // VK_LWIN

    // 大小写、空格、顺序都不影响
    CHECK(ParseDragModifiers("ralt | lwin") == two);
    CHECK(ParseDragModifiers("LWin|RAlt") == two);
    // 规范形式按固定顺序输出，与输入顺序无关——否则配置文件会因为重排产生无谓的 diff
    CHECK(FormatDragModifiers(ParseDragModifiers("LWin|RAlt")) == "RAlt|LWin");

    // 配置文件是手写的：一个拼错的名字只跳过它自己，不该让整个功能静默失效
    const DragModifiers partial = ParseDragModifiers("RAlt|Nonsense|LCtrl");
    CHECK(partial.keys.size() == 2);
    CHECK(partial.Contains(0xA5));
    CHECK(partial.Contains(0xA2));     // VK_LCONTROL

    // 空 = 不启用任何触发键
    CHECK(ParseDragModifiers("").Empty());
    CHECK(ParseDragModifiers("   ").Empty());
    CHECK(FormatDragModifiers(DragModifiers{}) == "");

    // 重复的名字不该产生重复的键
    CHECK(ParseDragModifiers("RAlt|RAlt").keys.size() == 1);

    // 预设之外的任意键：复用 Hotkey 的键名表，spec 要求配置文件能补任意按键
    const DragModifiers f13 = ParseDragModifiers("F13");
    CHECK(f13.keys.size() == 1);
    CHECK(f13.Contains(0x7C));         // VK_F13

    // ParseKeyName 本身
    CHECK(ParseKeyName("F5") == 0x74);
    CHECK(ParseKeyName("space") == 0x20);
    CHECK(ParseKeyName("A") == 'A');
    CHECK(ParseKeyName("Nonsense") == 0);
}

void TestBorderDefaults() {
    const Settings settings;
    CHECK(settings.border.enabled);
    CHECK(settings.border.width == 3);
    CHECK(settings.border.offset == -1);
    CHECK(settings.border.corners == BorderCorners::Custom);
    CHECK(settings.border.cornerRadius == 12);
    // 加宽方向从「往窗口内」改成「往窗口外」之后，这个数的含义就变了，得重新定：
    // 以前它决定往窗口里吃多少（3 -> 吃 4px），现在决定往窗口外伸多远（reach + extra）。
    // 1 是用户在屏幕上定的——往外 3px、往内 1px。
    CHECK(settings.border.cornerWidthExtra == 1);
    CHECK(settings.border.cornerInset == 0);
}

void TestBorders() {
    Settings settings;
    // 默认是开着的。这条测试考的是「关掉不画、打开才画」，所以显式关掉起步，不靠
    // 默认值——默认值是产品决定，改了不该让这条测试红。
    settings.border.enabled = false;

    MockWindowBackend windows;
    MockOverlayBackend overlays;
    MockPreviewBackend previews;
    MockBorderBackend borders;
    windows.windows = {
        Make(1, "code.exe", "Grace", 100, true),
        Make(2, "code.exe", "PCIe", 850),
        Make(9, "solo.exe", "Alone", 300),   // single-window app: no bookmarks, but a border
    };

    Coordinator coordinator(settings, windows, overlays, previews, &borders);
    CHECK(coordinator.Start());
    CHECK(borders.started);
    // Turned off, so nothing is drawn even though the backend is running.
    CHECK(borders.last.empty());

    Settings enabled = coordinator.CurrentSettings();
    enabled.border.enabled = true;
    coordinator.UpdateSettings(enabled);

    // Every tracked window, including the one that never gets a bookmark strip.
    CHECK(borders.last.size() == 3);
    const auto find = [&borders](WindowId id) -> const BorderModel* {
        for (const auto& m : borders.last) {
            if (m.windowId == id) return &m;
        }
        return nullptr;
    };
    CHECK(find(9) != nullptr);
    CHECK(find(1) != nullptr && find(1)->active);
    CHECK(find(2) != nullptr && !find(2)->active);

    // Focus change repaints borders even though bookmarks are switched off.
    coordinator.SetOverlayEnabled(false);
    windows.windows[0].active = false;
    windows.windows[1].active = true;
    windows.Emit({WindowEventKind::ActiveChanged, 2});
    CHECK(find(2) != nullptr && find(2)->active);
    CHECK(find(1) != nullptr && !find(1)->active);

    // The unthrottled sink reaches the backend as a move, not a rebuild.
    const int appliesBefore = borders.applyCount;
    windows.EmitGeometry(2, Rect{10, 20, 110, 120});
    CHECK(borders.moves.size() == 1);
    CHECK(borders.moves.back().first == 2);
    CHECK(borders.moves.back().second.left == 10);
    CHECK(borders.applyCount == appliesBefore);

    // Turning borders off clears them.
    Settings off = coordinator.CurrentSettings();
    off.border.enabled = false;
    coordinator.UpdateSettings(off);
    CHECK(borders.last.empty());

    coordinator.Stop();
    CHECK(!borders.started);
}

void TestSelectionFiltering() {
    Settings settings;
    MockWindowBackend windows;
    MockOverlayBackend overlays;
    MockPreviewBackend previews;
    windows.windows = {
        Make(1, "code.exe", "Grace", 100, true),
        Make(2, "code.exe", "PCIe", 850),
        Make(3, "code.exe", "YeBoard", 1600),
        Make(10, "chrome.exe", "ChatGPT", 100),
        Make(11, "chrome.exe", "Jira", 850),
    };

    Coordinator coordinator(settings, windows, overlays, previews);
    CHECK(coordinator.Start());
    CHECK(overlays.last.size() == 5);

    auto selection = coordinator.SelectionSnapshot();
    CHECK(selection.size() == 2);

    for (auto& app : selection) {
        if (app.groupKey == "code.exe") {
            CHECK(app.windows.size() == 3);
            app.windows[1].enabled = false;
        }
    }
    coordinator.ApplySelection(selection);

    int codeHosts = 0;
    int chromeHosts = 0;
    for (const auto& model : overlays.last) {
        if (model.items.front().targetWindowId <= 3) {
            ++codeHosts;
            CHECK(model.items.size() == 2);
            CHECK(model.hostWindowId != 2);
        } else {
            ++chromeHosts;
        }
    }
    CHECK(codeHosts == 2);
    CHECK(chromeHosts == 2);

    selection = coordinator.SelectionSnapshot();
    for (auto& app : selection) {
        if (app.groupKey == "chrome.exe") app.enabled = false;
    }
    coordinator.ApplySelection(selection);
    CHECK(coordinator.CurrentSettings().selection.disabledAppKeys.size() == 1);
    for (const auto& model : overlays.last) {
        for (const auto& item : model.items) CHECK(item.targetWindowId <= 3);
    }

    coordinator.Stop();
}

void TestSelectionSettingsPersistence() {
    Settings settings;
    settings.selection.disabledAppKeys = {
        "c:\\program files\\google\\chrome\\application\\chrome.exe",
        "/Applications/Visual Studio Code.app",
    };

    const auto path = std::filesystem::temp_directory_path() / "windowmark-settings-test.conf";
    CHECK(Settings::Save(path, settings));
    const Settings loaded = Settings::LoadOrCreate(path);
    CHECK(loaded.selection.disabledAppKeys.size() == 2);
    CHECK(loaded.selection.disabledAppKeys[0] == settings.selection.disabledAppKeys[0] ||
           loaded.selection.disabledAppKeys[1] == settings.selection.disabledAppKeys[0]);
    CHECK(loaded.selection.disabledAppKeys[0] == settings.selection.disabledAppKeys[1] ||
           loaded.selection.disabledAppKeys[1] == settings.selection.disabledAppKeys[1]);
    std::error_code ec;
    std::filesystem::remove(path, ec);
}

// Row placements (maximized hosts) measure a tab's extent as width and rest at part of
// their thickness, so they cannot reuse the side numbers.
void TestRowPlacementMetrics() {
    Settings settings;

    const auto side = LayoutEngine::MetricsFor(Placement::Left, settings.drawer);
    CHECK(!LayoutEngine::IsRowPlacement(Placement::Left));
    CHECK(side.collapsedExtent == settings.drawer.collapsedExtent);
    CHECK(side.restThickness == side.fullThickness);
    // Side tabs are all one height - the active one is told apart by reaching further
    // in - so the row-only active height must not shrink them.
    CHECK(side.activeThickness == side.fullThickness);

    const auto row = LayoutEngine::MetricsFor(Placement::Bottom, settings.drawer);
    CHECK(LayoutEngine::IsRowPlacement(Placement::Bottom));
    CHECK(LayoutEngine::IsRowPlacement(Placement::Top));
    CHECK(row.collapsedExtent == settings.drawer.bottomCollapsedExtent);
    CHECK(row.collapsedExtent != side.collapsedExtent);
    // Rest at half thickness by default, leaving room to grow upward on hover.
    CHECK(row.restThickness == settings.drawer.thickness / 2);
    CHECK(row.restThickness < row.fullThickness);

    Settings custom = settings;
    custom.drawer.bottomCollapsedThickness = 12;
    CHECK(LayoutEngine::MetricsFor(Placement::Bottom, custom.drawer).restThickness == 12);

    // The active row tab has its own height, independent of `thickness`. It used to be
    // hard-wired to `thickness`, so changing it meant changing every tab and the strip.
    CHECK(settings.drawer.bottomActiveThickness == 23);
    CHECK(row.activeThickness == 23);
    CHECK(row.restThickness < row.activeThickness);
    CHECK(row.activeThickness < row.fullThickness);

    // 0 means "same as thickness", which is what the behaviour was before the setting.
    Settings legacy = settings;
    legacy.drawer.bottomActiveThickness = 0;
    const auto legacyRow = LayoutEngine::MetricsFor(Placement::Bottom, legacy.drawer);
    CHECK(legacyRow.activeThickness == legacy.drawer.thickness);

    // Clamped: never under the resting height (the active tab would sink below its
    // neighbours) and never over the full thickness (the strip is only that tall).
    Settings tooSmall = settings;
    tooSmall.drawer.bottomActiveThickness = 4;
    const auto smallRow = LayoutEngine::MetricsFor(Placement::Bottom, tooSmall.drawer);
    CHECK(smallRow.activeThickness == smallRow.restThickness);
    Settings tooBig = settings;
    tooBig.drawer.bottomActiveThickness = 500;
    CHECK(LayoutEngine::MetricsFor(Placement::Bottom, tooBig.drawer).activeThickness ==
          tooBig.drawer.thickness);
}

void TestLayout() {
    Settings settings;

    // The default is a fixed bottom edge. An explicit placement is always honoured as-is.
    CHECK(settings.drawer.placement == Placement::Bottom);
    WindowInfo normal = Make(1, "code.exe", "A", 300);
    CHECK(LayoutEngine::ResolvePlacement(normal, settings.drawer) == Placement::Bottom);

    // Auto 不再看窗口外有没有地方——书签条已经在窗口里面了：普通窗口左侧，最大化底部。
    // 窗口贴着屏幕左边、左边一点地方都没有，也还是左侧，不会跳到右边去。
    Settings autoPlaced = settings;
    autoPlaced.drawer.placement = Placement::Auto;
    CHECK(LayoutEngine::ResolvePlacement(normal, autoPlaced.drawer) == Placement::Left);
    WindowInfo flush = Make(2, "code.exe", "B", 0);
    CHECK(LayoutEngine::ResolvePlacement(flush, autoPlaced.drawer) == Placement::Left);

    normal.maximized = true;
    normal.frame = normal.workArea;
    CHECK(LayoutEngine::ResolvePlacement(normal, autoPlaced.drawer) == Placement::Bottom);
}

// 书签条窗口的几何：四个方向都贴在宿主内侧，厚度 = 峰值深度，主轴两侧留足挤开的余量。
void TestDockGeometry() {
    const Settings settings;
    const DrawerSettings& d = settings.drawer;

    // --- base 尺寸与磁场参数 ---
    // 横排：main 是宽度，cross 是高度。激活标签宽 active_extra_extent、高到 bottom_active_thickness
    const DockSpec row = LayoutEngine::DockSpecFor(Placement::Bottom, 3, 1, d);
    CHECK(row.items.size() == 3);
    CHECK(row.items[0].main == 44.0F && row.items[0].cross == 17.0F);
    CHECK(row.items[1].main == 54.0F && row.items[1].cross == 23.0F);
    CHECK(row.items[2].main == 44.0F && row.items[2].cross == 17.0F);
    CHECK(row.params.gap == 6.0F && row.params.radius == 120.0F);
    CHECK(row.params.peakMain == 72.0F && row.params.peakCross == 36.0F);
    // Top 和 Bottom 完全同一套
    const DockSpec top = LayoutEngine::DockSpecFor(Placement::Top, 3, 1, d);
    CHECK(top.items[1].main == row.items[1].main && top.items[1].cross == row.items[1].cross);

    // 侧边：main 是高度，cross 是伸进窗口的深度。激活标签伸得更深，高度不变
    const DockSpec left = LayoutEngine::DockSpecFor(Placement::Left, 3, 0, d);
    CHECK(left.items[0].main == 34.0F && left.items[0].cross == 40.0F);
    CHECK(left.items[1].main == 34.0F && left.items[1].cross == 30.0F);
    CHECK(left.params.peakMain == 52.0F && left.params.peakCross == 56.0F);
    const DockSpec right = LayoutEngine::DockSpecFor(Placement::Right, 3, 0, d);
    CHECK(right.items[0].cross == left.items[0].cross && right.params.peakCross == 56.0F);

    // 没有激活标签时全部一样大
    const DockSpec none = LayoutEngine::DockSpecFor(Placement::Bottom, 4, -1, d);
    for (const auto& item : none.items) CHECK(item.main == 44.0F && item.cross == 17.0F);

    // --- 窗口位置 ---
    WindowInfo maxed = Make(1, "code.exe", "A", 0);
    maxed.maximized = true;
    maxed.frame = maxed.workArea;   // 0,0,2560,1440
    const float rowGrowth = DockMaxGrowth(row.items, row.params);
    CHECK(rowGrowth > 0.0F);
    const int margin = static_cast<int>(std::ceil(rowGrowth));
    const int rowBase = 44 + 54 + 44 + 2 * 6;

    const DockBounds bottom =
        LayoutEngine::ComputeOverlayBounds(maxed, row, rowGrowth, Placement::Bottom, d);
    CHECK(bottom.bounds.height() == 36);                       // 峰值高度
    CHECK(bottom.bounds.bottom == maxed.frame.bottom);         // 贴着宿主下边、在里面
    CHECK(bottom.bounds.width() == rowBase + 2 * margin);
    CHECK(bottom.baseOrigin == static_cast<float>(margin));
    // base 在宿主上居中
    CHECK(bottom.bounds.left + margin == (2560 - rowBase) / 2);

    const DockBounds topBounds =
        LayoutEngine::ComputeOverlayBounds(maxed, row, rowGrowth, Placement::Top, d);
    CHECK(topBounds.bounds.top == maxed.frame.top);
    CHECK(topBounds.bounds.left == bottom.bounds.left);

    // 侧边贴在宿主**内侧**：Left 的左沿就是宿主左沿，Right 的右沿就是宿主右沿
    WindowInfo normal = Make(2, "code.exe", "B", 300);   // 300,100,1000,800
    const float sideGrowth = DockMaxGrowth(left.items, left.params);
    const int sideMargin = static_cast<int>(std::ceil(sideGrowth));
    const int sideBase = 3 * 34 + 2 * 6;
    const DockBounds l =
        LayoutEngine::ComputeOverlayBounds(normal, left, sideGrowth, Placement::Left, d);
    CHECK(l.bounds.left == normal.frame.left);
    CHECK(l.bounds.width() == 56);                              // 峰值深度
    CHECK(l.bounds.height() == sideBase + 2 * sideMargin);
    // base 从 top_offset 开始
    CHECK(static_cast<float>(l.bounds.top) + l.baseOrigin ==
          static_cast<float>(normal.frame.top + d.topOffset));
    const DockBounds r =
        LayoutEngine::ComputeOverlayBounds(normal, left, sideGrowth, Placement::Right, d);
    CHECK(r.bounds.right == normal.frame.right);
    CHECK(r.bounds.top == l.bounds.top && r.bounds.height() == l.bounds.height());

    // 宿主贴着屏幕顶：窗口被夹进工作区，base 跟着往下挪，窗口不出屏
    WindowInfo high = normal;
    high.frame.top = 0;
    high.frame.bottom = 700;
    Settings noOffset = settings;
    noOffset.drawer.topOffset = 0;
    const DockBounds clamped = LayoutEngine::ComputeOverlayBounds(
        high, left, sideGrowth, Placement::Left, noOffset.drawer);
    CHECK(clamped.bounds.top == high.workArea.top);
    CHECK(clamped.baseOrigin == static_cast<float>(sideMargin));

    // 某个 base 比峰值还深时，窗口按那个 base 算，不会把它裁掉
    Settings deep = settings;
    deep.drawer.activeExtraExtent = 70;   // 30 + 70 = 100 > 峰值 56
    const DockSpec deepSpec = LayoutEngine::DockSpecFor(Placement::Left, 3, 0, deep.drawer);
    const DockBounds deepBounds = LayoutEngine::ComputeOverlayBounds(
        normal, deepSpec, DockMaxGrowth(deepSpec.items, deepSpec.params), Placement::Left,
        deep.drawer);
    CHECK(deepBounds.bounds.width() == 100);

    // 拖动窗口时书签条走的快路径：尺寸和 base 起点都不重算，只用 PlaceDock 重新摆位置。
    // 它必须和整份重算逐像素一致，否则松手那一下书签条会跳一下。
    const DockSize rowSize = LayoutEngine::DockSizeFor(row, rowGrowth, maxed.workArea,
                                                       Placement::Bottom);
    CHECK(rowSize.mainLength == bottom.bounds.width());
    CHECK(rowSize.cross == bottom.bounds.height());
    CHECK(rowSize.baseLength == rowBase);
    CHECK(rowSize.baseOrigin == bottom.baseOrigin);
    const DockSize sideSize = LayoutEngine::DockSizeFor(left, sideGrowth, normal.workArea,
                                                        Placement::Left);
    for (const int dx : {-900, -37, 0, 41, 1200}) {
        for (const int dy : {-700, -18, 0, 23, 900}) {
            WindowInfo movedHost = normal;
            movedHost.frame = Rect{normal.frame.left + dx, normal.frame.top + dy,
                                   normal.frame.right + dx, normal.frame.bottom + dy};
            for (const Placement placement : {Placement::Bottom, Placement::Top, Placement::Left,
                                              Placement::Right}) {
                const bool sidePlacement =
                    placement == Placement::Left || placement == Placement::Right;
                const DockSpec& spec = sidePlacement ? left : row;
                const DockSize& size = sidePlacement ? sideSize : rowSize;
                const float growth = sidePlacement ? sideGrowth : rowGrowth;
                const Rect fast =
                    LayoutEngine::PlaceDock(movedHost.frame, movedHost.workArea, size, placement, d);
                const DockBounds full =
                    LayoutEngine::ComputeOverlayBounds(movedHost, spec, growth, placement, d);
                CHECK(fast.left == full.bounds.left && fast.top == full.bounds.top);
                CHECK(fast.right == full.bounds.right && fast.bottom == full.bounds.bottom);
            }
        }
    }

    // 关键性质：鼠标在任何位置、磁场全开时，每个标签画出来都完整落在窗口里——不被裁掉
    const auto fits = [](const DockSpec& spec, const DockBounds& b, bool side) {
        const std::vector<float> starts =
            DockBaseStarts(spec.items, spec.params.gap, b.baseOrigin);
        const float length = static_cast<float>(side ? b.bounds.height() : b.bounds.width());
        const float depth = static_cast<float>(side ? b.bounds.width() : b.bounds.height());
        std::vector<DockItemVisual> visual;
        const float from = starts.front() - spec.params.radius - 10.0F;
        const float to = starts.back() + spec.items.back().main + spec.params.radius + 10.0F;
        for (float p = from; p <= to; p += 0.5F) {
            LayoutDock(spec.items, starts, spec.params, p, 1.0F, visual);
            for (const auto& v : visual) {
                if (v.start < -0.01F || v.start + v.main > length + 0.01F) return false;
                if (v.cross > depth + 0.01F) return false;
            }
        }
        return true;
    };
    CHECK(fits(row, bottom, false));
    CHECK(fits(left, l, true));
    CHECK(fits(deepSpec, deepBounds, true));
    const DockSpec many = LayoutEngine::DockSpecFor(Placement::Bottom, 9, 8, d);
    const DockBounds manyBounds = LayoutEngine::ComputeOverlayBounds(
        maxed, many, DockMaxGrowth(many.items, many.params), Placement::Bottom, d);
    CHECK(fits(many, manyBounds, false));
}

// 磁性书签栏和三段式预览栈新增的设置：默认值是用户定过的，写出去再读回来一个都不能变。
// 退役的键照常读写——不再生效，但用户写过的值不能在一次保存里悄悄丢掉。
void TestMagnetSettingsRoundTrip() {
    const Settings fresh;
    CHECK(fresh.drawer.magnetMaxExtent == 56);
    CHECK(fresh.drawer.magnetMaxThickness == 52);
    CHECK(fresh.drawer.bottomMagnetMaxExtent == 72);
    CHECK(fresh.drawer.bottomMagnetMaxThickness == 36);
    CHECK(fresh.drawer.magnetRadius == 120);
    CHECK(fresh.drawer.magnetGraceMs == 60);
    CHECK(fresh.preview.titleGap == 7);
    CHECK(fresh.preview.thumbnailGap == 10);
    CHECK(fresh.preview.crossfadeMs == 100);

    Settings written;
    written.drawer.magnetMaxExtent = 61;
    written.drawer.magnetMaxThickness = 47;
    written.drawer.bottomMagnetMaxExtent = 88;
    written.drawer.bottomMagnetMaxThickness = 41;
    written.drawer.magnetRadius = 150;
    written.drawer.magnetGraceMs = 0;
    written.preview.titleGap = 6;
    written.preview.thumbnailGap = 12;
    written.preview.crossfadeMs = 80;
    written.drawer.expandedExtent = 222;
    written.drawer.bottomExpandedExtent = 133;
    written.drawer.attachOverlap = 9;

    const auto path = std::filesystem::temp_directory_path() / "windowmark-magnet-test.conf";
    CHECK(Settings::Save(path, written));
    const Settings read = Settings::LoadOrCreate(path);
    CHECK(read.drawer.magnetMaxExtent == 61);
    CHECK(read.drawer.magnetMaxThickness == 47);
    CHECK(read.drawer.bottomMagnetMaxExtent == 88);
    CHECK(read.drawer.bottomMagnetMaxThickness == 41);
    CHECK(read.drawer.magnetRadius == 150);
    CHECK(read.drawer.magnetGraceMs == 0);
    CHECK(read.preview.titleGap == 6);
    CHECK(read.preview.thumbnailGap == 12);
    CHECK(read.preview.crossfadeMs == 80);
    CHECK(read.drawer.expandedExtent == 222);
    CHECK(read.drawer.bottomExpandedExtent == 133);
    CHECK(read.drawer.attachOverlap == 9);
    std::error_code ec;
    std::filesystem::remove(path, ec);
}

void TestHotkeyParsing() {
    // 基本形态，以及「打出来什么顺序都归一到同一个规范写法」
    const Hotkey ctrlAltT = ParseHotkey("Ctrl+Alt+T");
    CHECK(ctrlAltT.Valid());
    CHECK(ctrlAltT.key == 'T');
    CHECK(ctrlAltT.mods == (Hotkey::kCtrl | Hotkey::kAlt));
    CHECK(FormatHotkey(ctrlAltT) == "Ctrl+Alt+T");

    CHECK(ParseHotkey("alt+ctrl+t") == ctrlAltT);
    CHECK(ParseHotkey("  CTRL + ALT + T  ") == ctrlAltT);
    CHECK(ParseHotkey("Control+Menu+T") == ctrlAltT);
    CHECK(FormatHotkey(ParseHotkey("alt+ctrl+t")) == "Ctrl+Alt+T");

    // Win 键的几种叫法
    CHECK(ParseHotkey("Win+T") == ParseHotkey("Windows+T"));
    CHECK(ParseHotkey("Win+T") == ParseHotkey("Meta+T"));
    CHECK(FormatHotkey(ParseHotkey("Super+Ctrl+T")) == "Ctrl+Win+T");

    // 功能键与具名键
    CHECK(ParseHotkey("Ctrl+F12").key == 0x70u + 11u);
    CHECK(FormatHotkey(ParseHotkey("ctrl+f12")) == "Ctrl+F12");
    CHECK(FormatHotkey(ParseHotkey("Ctrl+Shift+Space")) == "Ctrl+Shift+SPACE");
    CHECK(ParseHotkey("Ctrl+PgUp") == ParseHotkey("Ctrl+PageUp"));
    CHECK(ParseHotkey("Alt+Return") == ParseHotkey("Alt+Enter"));

    // 数字键
    CHECK(ParseHotkey("Ctrl+Alt+1").key == '1');

    // 无效输入一律当成「没设快捷键」，不是启动失败
    CHECK(ParseHotkey("").Empty());
    CHECK(ParseHotkey("T").Empty());              // 没有修饰键，会把 T 从全系统抢走
    CHECK(ParseHotkey("Ctrl").Empty());           // 只有修饰键
    CHECK(ParseHotkey("Ctrl+").Empty());
    CHECK(ParseHotkey("+T").Empty());
    CHECK(ParseHotkey("Ctrl++T").Empty());
    CHECK(ParseHotkey("Ctrl+Ctrl+T").Empty());    // 重复修饰键
    CHECK(ParseHotkey("Ctrl+T+Alt").Empty());     // 键必须在最后
    CHECK(ParseHotkey("Ctrl+F25").Empty());       // 超出 F1..F24
    CHECK(ParseHotkey("Ctrl+F0").Empty());
    CHECK(ParseHotkey("Ctrl+Nonsense").Empty());
    CHECK(FormatHotkey(Hotkey{}) == "");

    // 往返：规范写法再解析回去必须一模一样
    const char* roundTrip[] = {"Ctrl+Alt+T", "Ctrl+Shift+F5", "Alt+Win+DELETE",
                               "Ctrl+Alt+Shift+Win+9", "Shift+HOME"};
    for (const char* text : roundTrip) {
        const Hotkey parsed = ParseHotkey(text);
        CHECK(parsed.Valid());
        CHECK(FormatHotkey(parsed) == text);
        CHECK(ParseHotkey(FormatHotkey(parsed)) == parsed);
    }

    // 位值必须和 Win32 的 MOD_* 对得上，平台层是直接透传给 RegisterHotKey 的
    CHECK(Hotkey::kAlt == 0x0001u);
    CHECK(Hotkey::kCtrl == 0x0002u);
    CHECK(Hotkey::kShift == 0x0004u);
    CHECK(Hotkey::kWin == 0x0008u);
}

void TestBorderClamping() {
    // 典型的单屏：底部一条 60px 的任务栏，所以工作区比监视器矮。
    const Rect monitor{0, 0, 1920, 1080};
    const Rect work{0, 0, 1920, 1020};
    const int reach = 3;

    // 最大化：DWM 扩展边界正好等于工作区，四条边都该夹住。
    //
    // 底边是这里的要害：它贴的是工作区底(1020)，离监视器底(1080)还差整条任务栏。
    // 只跟监视器比的话判据不成立，边框会画到 1023——压在任务栏上面，而且边框窗口是
    // topmost，不会被任务栏遮住。使用者截图里那条穿过任务栏的红线就是它。
    {
        const Rect frame{0, 0, 1920, 1020};
        const Rect outer{-3, -3, 1923, 1023};
        const Rect got = ClampBorderToScreen(frame, outer, monitor, work, reach);
        CHECK(got.left == 0);
        CHECK(got.top == 0);
        CHECK(got.right == 1920);
        CHECK(got.bottom == 1020);
    }

    // 半屏吸附：左上下贴合工作区，右边在屏幕中间，那条边要保持正常外扩。
    {
        const Rect frame{0, 0, 960, 1020};
        const Rect outer{-3, -3, 963, 1023};
        const Rect got = ClampBorderToScreen(frame, outer, monitor, work, reach);
        CHECK(got.left == 0);
        CHECK(got.top == 0);
        CHECK(got.right == 963);
        CHECK(got.bottom == 1020);
    }

    // 用户手动把窗口拖到盖住任务栏：贴的是监视器底(1080)而不是工作区底。
    // 按工作区判断 gap 是 -60，落到监视器这一档才夹得对。
    {
        const Rect frame{400, 900, 1200, 1080};
        const Rect outer{397, 897, 1203, 1083};
        const Rect got = ClampBorderToScreen(frame, outer, monitor, work, reach);
        CHECK(got.bottom == 1080);
        CHECK(got.top == 897);      // 上边离得远，不动
    }

    // 手动横跨两屏：窗口右边落在隔壁屏中间，相对本监视器 gap 为负。
    // 这是下界 0 存在的唯一理由——没有它这条边会被误裁。
    {
        const Rect frame{1500, 100, 2500, 800};
        const Rect outer{1497, 97, 2503, 803};
        const Rect got = ClampBorderToScreen(frame, outer, monitor, work, reach);
        CHECK(got.left == 1497);
        CHECK(got.right == 2503);
    }

    // 普通窗口四边都离边界很远，原样返回。
    {
        const Rect frame{699, 162, 1846, 884};
        const Rect outer{696, 159, 1849, 887};
        const Rect got = ClampBorderToScreen(frame, outer, monitor, work, reach);
        CHECK(got.left == 696);
        CHECK(got.top == 159);
        CHECK(got.right == 1849);
        CHECK(got.bottom == 887);
    }

    // 任务栏在左边时工作区左移，左边的夹取要跟着走而不是认死监视器的 0。
    {
        const Rect leftBar{60, 0, 1920, 1080};
        const Rect frame{60, 0, 1920, 1080};
        const Rect outer{57, -3, 1923, 1083};
        const Rect got = ClampBorderToScreen(frame, outer, monitor, leftBar, reach);
        CHECK(got.left == 60);
        CHECK(got.right == 1920);
    }

    // reach 为 0 时边框不外扩，也就没有可夹的东西。
    {
        const Rect frame{0, 0, 1920, 1080};
        const Rect outer{0, 0, 1920, 1080};
        const Rect got = ClampBorderToScreen(frame, outer, monitor, work, 0);
        CHECK(got.left == 0);
        CHECK(got.right == 1920);
    }
}

void TestConfigLocationPriority() {
    ConfigLocationInputs in;
    in.portable = "D:/portable/settings.conf";
    in.configured = "E:/custom/settings.conf";
    in.fallback = "C:/local/settings.conf";

    // 三个都没命中时用默认位置
    {
        in.portableExists = false;
        in.configuredUsable = false;
        in.configured.clear();
        const ConfigLocation got = ResolveConfigLocation(in);
        CHECK(got.source == ConfigSource::Fallback);
        CHECK(got.path == in.fallback);
    }

    // 只有注册表指定了且可用
    {
        in.configured = "E:/custom/settings.conf";
        in.portableExists = false;
        in.configuredUsable = true;
        const ConfigLocation got = ResolveConfigLocation(in);
        CHECK(got.source == ConfigSource::Configured);
        CHECK(got.path == in.configured);
    }

    // 绿色版：exe 同目录有 portable.on 标记，settings.conf 还不存在也走便携——
    // 解压即用的包里本来就没有配置文件，第一次保存才生成在那儿。
    {
        in.portableExists = false;
        in.portableRequested = true;
        in.configuredUsable = true;
        const ConfigLocation got = ResolveConfigLocation(in);
        CHECK(got.source == ConfigSource::Portable);
        CHECK(got.path == in.portable);
        in.portableRequested = false;
    }

    // 便携优先于注册表指定。注册表跟着机器走，exe 旁边的 conf 跟着程序走；
    // U 盘插到别人电脑上不该去读那台机器的本地路径。
    {
        in.portableExists = true;
        in.configuredUsable = true;
        const ConfigLocation got = ResolveConfigLocation(in);
        CHECK(got.source == ConfigSource::Portable);
        CHECK(got.path == in.portable);
    }

    // 注册表里有值但那个位置已经用不了（U 盘拔了、目录被删）时回落默认，
    // 并且要能把「发生了回落」这件事报出去——静默回落等于骗用户。
    {
        in.portableExists = false;
        in.configuredUsable = false;
        in.configured = "E:/gone/settings.conf";
        const ConfigLocation got = ResolveConfigLocation(in);
        CHECK(got.source == ConfigSource::Fallback);
        CHECK(got.configuredUnavailable);
    }

    // 便携赢了不算「回落」，不该报警——用户没指望注册表那份生效。
    {
        in.portableExists = true;
        in.configuredUsable = false;
        in.configured = "E:/gone/settings.conf";
        const ConfigLocation got = ResolveConfigLocation(in);
        CHECK(got.source == ConfigSource::Portable);
        CHECK(!got.configuredUnavailable);
    }

    // 压根没指定过，也不该报警
    {
        ConfigLocationInputs plain;
        plain.fallback = "C:/local/settings.conf";
        const ConfigLocation got = ResolveConfigLocation(plain);
        CHECK(got.source == ConfigSource::Fallback);
        CHECK(!got.configuredUnavailable);
    }

    // 防御：标记说存在但路径是空的，不能因此选中一个空路径
    {
        ConfigLocationInputs empty;
        empty.portableExists = true;
        empty.configuredUsable = true;
        empty.fallback = "C:/local/settings.conf";
        const ConfigLocation got = ResolveConfigLocation(empty);
        CHECK(got.source == ConfigSource::Fallback);
        CHECK(got.path == empty.fallback);
    }
}

} // namespace

void TestPassesMouseThrough() {
    using windowmark::PassesMouseThrough;
    using windowmark::ProbeHit;
    const auto S = ProbeHit::Self;
    const auto A = ProbeHit::Above;
    const auto B = ProbeHit::Below;

    // 不是分层窗口：跨进程穿不过去，探测点怎么说都算遮挡。
    // WS_EX_TRANSPARENT 单独用只影响绘制顺序和同一线程的命中测试。
    CHECK(!PassesMouseThrough(false, false, true, false, {B, B, B}));
    CHECK(!PassesMouseThrough(false, true, true, false, {}));

    // 分层 + WS_EX_TRANSPARENT：标准的穿透覆盖层（WGestures），不用探测
    CHECK(PassesMouseThrough(true, true, true, false, {}));
    // 被禁用也照样穿透——穿透是样式决定的，和能不能用无关
    CHECK(PassesMouseThrough(true, true, false, false, {}));

    // 用户点名「视为置顶」：明说了边框要给它让路，哪怕它样式上是穿透的
    CHECK(!PassesMouseThrough(true, true, true, true, {}));
    CHECK(!PassesMouseThrough(true, false, true, true, {B, B, B}));

    // 只有分层、靠透明像素穿透：探测点全穿过去
    CHECK(PassesMouseThrough(true, false, true, false, {B, B, B, B, B}));

    // 任何一处接得住鼠标就算遮挡——中间透明、四周一圈框的选区窗口
    CHECK(!PassesMouseThrough(true, false, true, false, {B, S, B, B, B}));
    CHECK(!PassesMouseThrough(true, false, true, false, {S, S, S, S, S}));

    // 部分被上面的窗口挡住：没挡住的地方穿过去了，照样算穿透
    CHECK(PassesMouseThrough(true, false, true, false, {A, A, B, A, A}));

    // 全被挡住、或者一个点都没测：说明不了，保守算遮挡
    CHECK(!PassesMouseThrough(true, false, true, false, {A, A, A, A, A}));
    CHECK(!PassesMouseThrough(true, false, true, false, {}));

    // 命中点的分类：不在快照里的窗口是系统弹出层或自家书签条，不能当成「穿过去了」。
    // 点任务栏输入法按钮时铺满全屏的 Shell_InputSwitchDismissOverlay 就是这种。
    using windowmark::ClassifyProbe;
    CHECK(ClassifyProbe(false, true, 3, 3) == S);
    CHECK(ClassifyProbe(true, false, std::nullopt, 3) == B);
    CHECK(ClassifyProbe(false, false, 1, 3) == A);
    CHECK(ClassifyProbe(false, false, 5, 3) == B);
    CHECK(ClassifyProbe(false, false, std::nullopt, 3) == A);
    {
        const std::vector<ProbeHit> underFlyout(5, ClassifyProbe(false, false, std::nullopt, 0));
        CHECK(!PassesMouseThrough(true, false, true, false, underFlyout));
    }

    // 被禁用的分层窗口：命中测试本来就跳过禁用窗口，测出「穿过去」不可信
    CHECK(!PassesMouseThrough(true, false, false, false, {B, B, B, B, B}));
}

void TestBorderOcclusion() {
    // 一、矩形减矩形
    {
        // 完全不重叠：原样返回
        const auto parts = SubtractRect({0, 0, 10, 10}, {20, 20, 30, 30});
        CHECK(parts.size() == 1);
        CHECK(parts[0].left == 0 && parts[0].right == 10);
    }
    {
        // 完全被盖住：什么都不剩
        const auto parts = SubtractRect({10, 10, 20, 20}, {0, 0, 100, 100});
        CHECK(parts.empty());
    }
    {
        // 从左边咬掉一半
        const auto parts = SubtractRect({0, 0, 100, 10}, {0, 0, 50, 10});
        CHECK(parts.size() == 1);
        CHECK(parts[0].left == 50 && parts[0].right == 100);
    }
    {
        // 从正中间挖一个洞，横条被切成左右两段
        const auto parts = SubtractRect({0, 0, 100, 10}, {40, 0, 60, 10});
        CHECK(parts.size() == 2);
        // 切出来的块互不重叠，且合起来正好是原矩形减去洞
        int area = 0;
        for (const auto& p : parts) area += p.width() * p.height();
        CHECK(area == 100 * 10 - 20 * 10);
    }
    {
        // 洞完全在内部：切成上下左右四块
        const auto parts = SubtractRect({0, 0, 100, 100}, {40, 40, 60, 60});
        CHECK(parts.size() == 4);
        int area = 0;
        for (const auto& p : parts) area += p.width() * p.height();
        CHECK(area == 100 * 100 - 20 * 20);
    }

    // 二、边框环拆成四条互不重叠的边
    {
        const auto ring = BorderRingSegments({0, 0, 100, 50}, {4, 4, 96, 46});
        CHECK(ring.size() == 4);
        CHECK(ring[0].left == 0 && ring[0].top == 0);      // 上：整宽
        CHECK(ring[0].right == 100 && ring[0].bottom == 4);
        CHECK(ring[1].top == 46 && ring[1].bottom == 50);  // 下
        CHECK(ring[2].left == 0 && ring[2].right == 4);    // 左：只占中间那段高度
        CHECK(ring[2].top == 4 && ring[2].bottom == 46);
        CHECK(ring[3].left == 96 && ring[3].right == 100); // 右
        // 四条边合起来正好是环的面积，说明没有重叠
        int area = 0;
        for (const auto& r : ring) area += r.width() * r.height();
        CHECK(area == 100 * 50 - 92 * 42);
    }

    // 三、整条链路
    {
        // 右半边被一个窗口盖住：剩下的段全在左半边
        const auto segs = VisibleBorderSegments({0, 0, 100, 50}, {4, 4, 96, 46},
                                                {{50, 0, 200, 200}});
        CHECK(!segs.empty());
        for (const auto& s : segs) CHECK(s.right <= 50);
    }
    {
        // 没有遮挡物：四条边原样
        const auto segs = VisibleBorderSegments({0, 0, 100, 50}, {4, 4, 96, 46}, {});
        CHECK(segs.size() == 4);
    }
    {
        // 被完全盖住：一段都不剩
        const auto segs = VisibleBorderSegments({0, 0, 100, 50}, {4, 4, 96, 46},
                                                {{-10, -10, 200, 200}});
        CHECK(segs.empty());
    }
    {
        // 多个遮挡物叠加：分别咬掉左右两端，中间留下
        const auto segs = VisibleBorderSegments({0, 0, 100, 50}, {4, 4, 96, 46},
                                                {{-10, -10, 20, 200}, {80, -10, 200, 200}});
        CHECK(!segs.empty());
        for (const auto& s : segs) CHECK(s.left >= 20 && s.right <= 80);
    }

    {
        // 圆角矩形的有符号距离：100x60，圆角半径 10，坐标相对中心。
        constexpr float kHalfW = 50.0F;
        constexpr float kHalfH = 30.0F;
        constexpr float kRadius = 10.0F;
        const auto d = [](float x, float y) {
            return RoundedRectDistance(x, y, kHalfW, kHalfH, kRadius);
        };
        const auto close = [](float value, float want) {
            return std::fabs(value - want) < 0.001F;
        };

        // 四条边的中点都正好落在轮廓上。
        //
        // 上下这两格是有来历的：曾经把「x 落在直边范围内」那一支直接返回 0，丢掉了 y
        // 方向的分量，于是整条上下边的距离算成 -radius，覆盖率为负，一个像素都不画，
        // 而左右边（另一支）完好。现象是边框只画了一半。
        CHECK(close(d(kHalfW, 0.0F), 0.0F));
        CHECK(close(d(-kHalfW, 0.0F), 0.0F));
        CHECK(close(d(0.0F, kHalfH), 0.0F));
        CHECK(close(d(0.0F, -kHalfH), 0.0F));

        // 边外面 5 个单位，距离就是 5——四个方向都得对。
        CHECK(close(d(kHalfW + 5.0F, 0.0F), 5.0F));
        CHECK(close(d(0.0F, kHalfH + 5.0F), 5.0F));
        CHECK(close(d(-kHalfW - 5.0F, 0.0F), 5.0F));
        CHECK(close(d(0.0F, -kHalfH - 5.0F), 5.0F));

        // 边里面 5 个单位是负的。
        CHECK(close(d(kHalfW - 5.0F, 0.0F), -5.0F));
        CHECK(close(d(0.0F, kHalfH - 5.0F), -5.0F));

        // 角上：圆心在 (40, 20)，沿 45 度往外量。
        constexpr float kDiag = 0.70710678F;
        CHECK(close(d(40.0F + kRadius * kDiag, 20.0F + kRadius * kDiag), 0.0F));
        CHECK(close(d(40.0F + (kRadius + 3.0F) * kDiag,
                      20.0F + (kRadius + 3.0F) * kDiag), 3.0F));

        // 正中心离轮廓最近的是上下边，所以是 -30 而不是 -50。
        CHECK(close(d(0.0F, 0.0F), -kHalfH));

        // 半径大过半边长时夹住，不让相邻两个角互相吃穿。
        CHECK(close(RoundedRectDistance(kHalfW, 0.0F, kHalfW, kHalfH, 60.0F), 0.0F));

        // 半径为零就是普通矩形，角点在轮廓上。
        CHECK(close(RoundedRectDistance(kHalfW, kHalfH, kHalfW, kHalfH, 0.0F), 0.0F));
    }

    {
        // 挖洞：洞的角必须严实地落在环内侧，不能顶进环带。
        //
        // 曾经按「半个线宽 + 1」往里收，对直边成立、对角不成立：洞是直角的，环的内沿
        // 在角上是圆弧，于是洞的角顶进环带，把圆角内侧削掉一块——屏幕上是紧挨着的那
        // 一行相对凸出一个小直角。半径 11、半线宽 3 那组就是当时踩到的实际数值。
        const float cases[][2] = {
            {11.0F, 3.0F}, {12.0F, 3.0F}, {8.0F, 2.0F}, {20.0F, 1.0F},
            {5.0F, 4.0F},  {3.0F, 3.0F},  {0.0F, 3.0F}, {30.0F, 5.0F},
        };
        for (const auto& one : cases) {
            const float radius = one[0];
            const float half = one[1];
            const float inset = RingHoleInset(radius, half);
            // 洞的角点，相对矩形中心。矩形取得足够大，角之间互不干扰。
            constexpr float kHalfW = 200.0F;
            constexpr float kHalfH = 120.0F;
            const float d = RoundedRectDistance(kHalfW - inset, kHalfH - inset,
                                                kHalfW, kHalfH, radius);
            // 严格小于 -half：洞的角要在环的内沿再往里，碰都不能碰到。
            CHECK(d < -half);
        }
    }
    std::cout << "BorderOcclusion tests passed.\n";
}

// 看门狗：事件流断掉之后，程序自己发现并恢复。
//
// 考的是三件事，每一件单独坏过都会让用户看到同一个症状（窗口变了、程序没反应、重启才好）：
//   1. 没有不一致的时候绝不动手——误触发等于每 5 秒把整份模型重算一遍；
//   2. 一次不一致不算，连续两次才算（事件可能只是还在队列里）；
//   3. 动手时先重新订阅事件、再重新播种，而且播种之后记着的那份要和系统对上。
void TestWatchdog() {
    Settings settings;
    MockWindowBackend windows;
    MockOverlayBackend overlays;
    MockPreviewBackend previews;
    MockBorderBackend borders;
    windows.windows = {
        Make(1, "code.exe", "Grace", 100, true),
        Make(2, "code.exe", "PCIe", 850),
    };

    Coordinator coordinator(settings, windows, overlays, previews, &borders);
    CHECK(coordinator.Start());
    CHECK(coordinator.WatchdogRecoveries() == 0);

    // 一切正常：对得上，什么都不做。边框的自查每次都要调——「挂起出不来」只有它自己知道。
    coordinator.WatchdogTick();
    coordinator.WatchdogTick();
    CHECK(windows.resyncs == 0);
    CHECK(coordinator.WatchdogRecoveries() == 0);
    CHECK(borders.healthTicks == 2);

    // 来了个新窗口，但事件一条都没发出来（钩子已经被摘了）。
    windows.windows.push_back(Make(3, "notes.exe", "Ghost", 1200));

    // 第一次只记嫌疑，不动手：真有可能是事件还在路上。
    coordinator.WatchdogTick();
    CHECK(windows.resyncs == 0);
    CHECK(coordinator.WatchdogRecoveries() == 0);
    CHECK(!coordinator.IsTracked(3));

    // 第二次还是对不上（两次之间隔着好几秒），这就不是时序问题了。
    coordinator.WatchdogTick();
    CHECK(windows.resyncs == 1);
    CHECK(coordinator.WatchdogRecoveries() == 1);
    CHECK(coordinator.IsTracked(3));

    // 恢复之后又对上了，不会每次都重来一遍。
    coordinator.WatchdogTick();
    coordinator.WatchdogTick();
    CHECK(windows.resyncs == 1);
    CHECK(coordinator.WatchdogRecoveries() == 1);

    // 反方向：窗口关掉了而 DESTROY 没收到。同样是两次才动手。
    windows.windows.erase(windows.windows.begin() + 2);
    coordinator.WatchdogTick();
    CHECK(windows.resyncs == 1);
    coordinator.WatchdogTick();
    CHECK(windows.resyncs == 2);
    CHECK(!coordinator.IsTracked(3));

    // 只挪了一两个像素不算：几何走的是另一条路，取整差异不该惊动看门狗。
    const int before = windows.resyncs;
    windows.windows[0].frame.left += 2;
    windows.windows[0].frame.right += 2;
    coordinator.WatchdogTick();
    coordinator.WatchdogTick();
    CHECK(windows.resyncs == before);

    // 挪得多就算：窗口早就不在记着的位置上了。
    windows.windows[0].frame.left += 60;
    windows.windows[0].frame.right += 60;
    coordinator.WatchdogTick();
    coordinator.WatchdogTick();
    CHECK(windows.resyncs == before + 1);
}

// 点任务栏 / 托盘 / 打开 WindowMark 自己的面板之后，活动边框还在不在。
//
// 2026-10-02 用户截图实测：那一刻屏幕上 7609 个非活动色像素、活动色 0 个——前台一落到
// Shell_TrayWnd 身上，activeWindow_ 就跟着变成了它，而它不在跟踪列表里，于是没有任何一个
// 窗口匹配得上「活动」。书签条也一起消失（drawer.active_window_only 看的是同一个值）。
void TestActiveSurvivesUntrackedForeground() {
    Settings settings;
    settings.border.enabled = true;
    settings.drawer.activeWindowOnly = true;

    MockWindowBackend windows;
    MockOverlayBackend overlays;
    MockPreviewBackend previews;
    MockBorderBackend borders;
    windows.windows = {
        Make(1, "code.exe", "Grace", 100, true),
        Make(2, "code.exe", "PCIe", 850),
    };

    Coordinator coordinator(settings, windows, overlays, previews, &borders);
    CHECK(coordinator.Start());
    CHECK(coordinator.ActiveWindow() == 1);

    const auto activeCount = [&borders]() {
        int n = 0;
        for (const auto& m : borders.last) {
            if (m.active) ++n;
        }
        return n;
    };
    CHECK(activeCount() == 1);

    // 换到另一个真窗口：跟着走。
    windows.Emit({WindowEventKind::ActiveChanged, 2});
    CHECK(coordinator.ActiveWindow() == 2);
    CHECK(activeCount() == 1);

    // 前台落到一个根本没被跟踪的窗口上（任务栏就是这样进来的）：活动窗口不动。
    windows.Emit({WindowEventKind::ActiveChanged, 999});
    CHECK(coordinator.ActiveWindow() == 2);
    CHECK(activeCount() == 1);
    for (const auto& m : borders.last) {
        CHECK(m.active == (m.windowId == 2));
    }

    // 这期间来一次整份重取（看门狗、或者任何结构事件）：快照里没人是 active，也不能把它清掉。
    for (auto& w : windows.windows) w.active = false;
    windows.Emit({WindowEventKind::StructureChanged, 0});
    CHECK(coordinator.ActiveWindow() == 2);
    CHECK(activeCount() == 1);

    // 那个窗口真的没了，才允许没有活动窗口。
    windows.windows.erase(windows.windows.begin() + 1);
    windows.Emit({WindowEventKind::StructureChanged, 0});
    CHECK(coordinator.ActiveWindow() == 0);
    CHECK(activeCount() == 0);
}

// 书签条上的「跳到第 N 个」和「回到上一个」。
//
// 第 N 个必须和**书签条上看到的**第 N 个是同一个：两处的挑选和排序一旦分家，用户按出来的
// 结果就对不上眼睛。所以这条测试盯的不只是「切过去了」，还有「切到的是不是该切的那个」。
void TestGroupSwitching() {
    Settings settings;
    MockWindowBackend windows;
    MockOverlayBackend overlays;
    MockPreviewBackend previews;
    MockBorderBackend borders;
    windows.windows = {
        Make(1, "code.exe", "Grace", 100, true),
        Make(2, "code.exe", "PCIe", 850),
        Make(3, "code.exe", "Tail", 1600),
        Make(9, "solo.exe", "Alone", 300),
    };

    Coordinator coordinator(settings, windows, overlays, previews, &borders);
    CHECK(coordinator.Start());
    CHECK(coordinator.ActiveWindow() == 1);
    CHECK(coordinator.ActiveGroupSize() == 3);   // 同一个应用的三个，solo.exe 不算

    windows.activated = 0;
    CHECK(coordinator.ActivateGroupMember(2));
    CHECK(windows.activated == 2);
    CHECK(coordinator.ActivateGroupMember(3));
    CHECK(windows.activated == 3);

    // 已经在第 1 个上，再按第 1 个：算成功，但不必真去激活一次。
    windows.activated = 0;
    CHECK(coordinator.ActivateGroupMember(1));
    CHECK(windows.activated == 0);

    // 组里没有第 4 个。
    CHECK(!coordinator.ActivateGroupMember(4));
    CHECK(!coordinator.ActivateGroupMember(0));

    // 回到上一个：先切到 2，上一个就是 1。
    windows.Emit({WindowEventKind::ActiveChanged, 2});
    windows.activated = 0;
    CHECK(coordinator.ActivatePreviousWindow());
    CHECK(windows.activated == 1);

    // 落单的应用没有组，按什么都不动。
    windows.Emit({WindowEventKind::ActiveChanged, 9});
    CHECK(coordinator.ActiveGroupSize() == 1);
    windows.activated = 0;
    CHECK(!coordinator.ActivateGroupMember(2));
    CHECK(windows.activated == 0);
}

// 手动分组：把任意窗口（可以来自不同应用）并成一组，右键「加入分组 / 移出分组 / 解散」。
//
// 分组只是在 groupKey 上盖一层用户的说法，窗口本身谁也不碰——不 SetParent、不注入，这正是
// 它在游戏窗口上还能用而 Groupy 那类工具不行的原因。所以这里盯的就是「书签条怎么分」。
void TestManualGrouping() {
    Settings settings;
    MockWindowBackend windows;
    MockOverlayBackend overlays;
    MockPreviewBackend previews;
    MockBorderBackend borders;
    // 三个不同的应用，各自落单：自动分组一条书签条都给不出来。
    windows.windows = {
        Make(1, "game.exe", "一号", 100, true),
        Make(2, "chrome.exe", "二号", 900),
        Make(3, "notes.exe", "三号", 1700),
    };

    Coordinator coordinator(settings, windows, overlays, previews, &borders);
    CHECK(coordinator.Start());
    CHECK(overlays.last.empty());

    // 新建一个组，这会儿组里只有一个窗口：**不生效**。否则用户刚点完「加入分组」，就会先
    // 看到一条只有自己的书签条冒出来，再在拉第二个窗口进来时跳一下。
    const int group = coordinator.JoinManualGroup(1, 0);
    CHECK(group != 0);
    CHECK(coordinator.ManualGroupOf(1) == group);
    CHECK(overlays.last.empty());
    CHECK(coordinator.ManualGroups().size() == 1);
    CHECK(coordinator.ManualGroups()[0].count == 1);

    // 第二个窗口进来，这才有书签条：两个宿主各一条，每条上两个标签。
    coordinator.JoinManualGroup(2, group);
    CHECK(overlays.last.size() == 2);
    CHECK(overlays.last[0].items.size() == 2);
    CHECK(coordinator.ManualGroups()[0].count == 2);

    // 加入另一个组＝从原来那个组出来：一个窗口只能在一个组里，否则「这个窗口该显示哪条
    // 书签条」没有答案。
    const int other = coordinator.JoinManualGroup(2, 0);
    CHECK(other != group);
    CHECK(coordinator.ManualGroupOf(2) == other);
    CHECK(coordinator.ManualGroups().size() == 2);
    CHECK(overlays.last.empty());   // 两个组各剩一个成员，都不生效

    // 移出：组空了，名字也要收掉，菜单里不留空壳。
    coordinator.LeaveManualGroup(2);
    CHECK(coordinator.ManualGroupOf(2) == 0);
    CHECK(coordinator.ManualGroups().size() == 1);

    // 三个一组。
    coordinator.JoinManualGroup(2, group);
    coordinator.JoinManualGroup(3, group);
    CHECK(overlays.last.size() == 3);
    CHECK(overlays.last[0].items.size() == 3);

    // 解散：手上是组里哪个窗口都行——用户右键的就是其中一个。
    coordinator.DisbandManualGroup(3);
    CHECK(coordinator.ManualGroups().empty());
    CHECK(coordinator.ManualGroupOf(1) == 0);
    CHECK(coordinator.ManualGroupOf(2) == 0);
    CHECK(overlays.last.empty());

    // 窗口关掉就从组里拿走：留着的话，菜单上的「N 个窗口」会一直算着一个已经不存在的窗口。
    const int again = coordinator.JoinManualGroup(1, 0);
    coordinator.JoinManualGroup(2, again);
    CHECK(overlays.last.size() == 2);
    windows.windows.erase(windows.windows.begin() + 1);
    windows.Emit({WindowEventKind::StructureChanged, 0});
    CHECK(coordinator.ManualGroupOf(2) == 0);
    CHECK(coordinator.ManualGroups()[0].count == 1);
    CHECK(overlays.last.empty());

    // 不在任何组里的窗口，移出和解散都该是安全的空操作。
    coordinator.LeaveManualGroup(3);
    coordinator.DisbandManualGroup(3);
    CHECK(coordinator.ManualGroups().size() == 1);
    // 不存在的窗口也一样。
    CHECK(coordinator.JoinManualGroup(999, 0) == 0);
    CHECK(coordinator.ManualGroups().size() == 1);
}

// 「这个应用不要书签」那份名单管的是自动分组。用户亲手把窗口拉进一个组，是更明确的意思，
// 该压过名单——不然他会在排除名单里的应用上点「加入分组」，然后什么也不发生。
void TestManualGroupBeatsDisabledApp() {
    Settings settings;
    settings.selection.disabledAppKeys = {"game.exe", "chrome.exe"};
    MockWindowBackend windows;
    MockOverlayBackend overlays;
    MockPreviewBackend previews;
    MockBorderBackend borders;
    windows.windows = {
        Make(1, "game.exe", "一号", 100, true),
        Make(2, "game.exe", "二号", 900),
        Make(3, "chrome.exe", "三号", 1700),
    };

    Coordinator coordinator(settings, windows, overlays, previews, &borders);
    CHECK(coordinator.Start());
    // 两个 game.exe 本来会自动成一组，但 game.exe 在排除名单上。
    CHECK(overlays.last.empty());

    const int group = coordinator.JoinManualGroup(1, 0);
    coordinator.JoinManualGroup(3, group);
    CHECK(overlays.last.size() == 2);
    CHECK(overlays.last[0].items.size() == 2);

    // 快捷键那条路（ActiveGroupMembers）也得认这一组，不然按出来的和看到的对不上。
    CHECK(coordinator.ActiveGroupSize() == 2);
    windows.activated = 0;
    CHECK(coordinator.ActivateGroupMember(2));
    CHECK(windows.activated == 3);   // 组里第 2 个是窗口 3
}

// 把书签拖到另一个窗口上：被拖的那个到落点那一组去。落点不在任何组里就新建一个，两个
// 都进去。
//
// 「一个窗口只能在一个组里」在这里会体现成「拖走等于从原来那个组出来」——这正是拖拽该有的
// 意思，所以这条测试把那个副作用也钉住。
void TestMergeIntoGroupOf() {
    Settings settings;
    MockWindowBackend windows;
    MockOverlayBackend overlays;
    MockPreviewBackend previews;
    MockBorderBackend borders;
    windows.windows = {
        Make(1, "game.exe", "一号", 100, true),
        Make(2, "chrome.exe", "二号", 900),
        Make(3, "notes.exe", "三号", 1700),
        Make(4, "music.exe", "四号", 2200),
    };

    Coordinator coordinator(settings, windows, overlays, previews, &borders);
    CHECK(coordinator.Start());
    CHECK(overlays.last.empty());

    // 两个都不在组里：新建一个，两个都进去，于是立刻生效。
    coordinator.MergeIntoGroupOf(1, 2);
    CHECK(coordinator.ManualGroups().size() == 1);
    const int group = coordinator.ManualGroupOf(1);
    CHECK(group != 0);
    CHECK(coordinator.ManualGroupOf(2) == group);
    CHECK(overlays.last.size() == 2);
    CHECK(overlays.last[0].items.size() == 2);

    // 落点已经在组里：被拖的那个加进去就行，不另开组。
    coordinator.MergeIntoGroupOf(3, 1);
    CHECK(coordinator.ManualGroups().size() == 1);
    CHECK(coordinator.ManualGroupOf(3) == group);
    CHECK(overlays.last.size() == 3);

    // 拖到同组的另一个成员身上：已经在一起了，什么都不做。
    coordinator.MergeIntoGroupOf(3, 2);
    CHECK(coordinator.ManualGroups().size() == 1);
    CHECK(coordinator.ManualGroupOf(3) == group);
    CHECK(overlays.last.size() == 3);

    // 拖到一个不在任何组里的窗口上：新建一个组，被拖的那个**从原来那个组出来**。
    coordinator.MergeIntoGroupOf(3, 4);
    CHECK(coordinator.ManualGroups().size() == 2);
    const int fresh = coordinator.ManualGroupOf(3);
    CHECK(fresh != 0 && fresh != group);
    CHECK(coordinator.ManualGroupOf(4) == fresh);
    CHECK(coordinator.ManualGroupOf(1) == group);
    // 两组各两个人，四条书签条。
    CHECK(overlays.last.size() == 4);

    // 拖到自己身上、拖一个不存在的窗口：都不该动。
    const std::size_t before = overlays.last.size();
    coordinator.MergeIntoGroupOf(1, 1);
    coordinator.MergeIntoGroupOf(999, 1);
    coordinator.MergeIntoGroupOf(1, 999);
    CHECK(coordinator.ManualGroups().size() == 2);
    CHECK(overlays.last.size() == before);
}

// 尾线：移动时出现并以指针为头，停下后消失，大幅跳跃（远程桌面切换、多屏传送）不拉长线。
void TestPointerTrail() {
    PointerTrail trail(1.0F);
    double now = 1000;
    CHECK(trail.Step({100, 100}, now).width() == 0);   // 第一帧只有一个点
    Rect rect;
    for (int i = 1; i <= 20; ++i) {
        now += 8;
        rect = trail.Step({100.0F + static_cast<float>(i) * 12.0F, 100.0F}, now);
    }
    CHECK(rect.width() > 40);
    CHECK(rect.width() <= trail.Side() && rect.height() <= trail.Side());
    CHECK(rect.left <= 340 && rect.right > 340 && rect.top < 100 && rect.bottom > 100);

    const auto& pixels = trail.Render(0x1554E8);
    CHECK(pixels.size() == static_cast<std::size_t>(rect.width()) *
                               static_cast<std::size_t>(rect.height()));
    const auto alphaAt = [&](int x, int y) {
        return pixels[static_cast<std::size_t>(y - rect.top) *
                          static_cast<std::size_t>(rect.width()) +
                      static_cast<std::size_t>(x - rect.left)] >> 24;
    };
    CHECK(alphaAt(334, 100) > 200);                         // 头部接近实色
    CHECK(alphaAt(334, 100) > alphaAt(rect.left + 12, 100)); // 往尾部变淡
    CHECK(alphaAt(334, rect.top) == 0);
    for (const std::uint32_t p : pixels) {                  // 预乘：任何分量都不超过 alpha
        const std::uint32_t a = p >> 24;
        CHECK(((p >> 16) & 0xFFU) <= a && ((p >> 8) & 0xFFU) <= a && (p & 0xFFU) <= a);
    }

    // 停住：四分之一秒左右就该收干净，之后一直是空的。
    int visible = 0;
    for (int i = 0; i < 60; ++i) {
        now += 8;
        if (trail.Step({340, 100}, now).width() > 0) ++visible;
    }
    CHECK(visible > 5 && visible < 35);
    CHECK(trail.Step({340, 100}, now + 8).width() == 0);
    CHECK(trail.Render(0x1554E8).empty());

    // 传送：不画线。
    CHECK(trail.Step({3000, 1500}, now + 16).width() == 0);

    // 急转弯、画圈、原地抖动都不能超出画布或算出坏坐标。
    now += 1000;
    for (int i = 0; i < 2000; ++i) {
        now += 8;
        const double turn = i * 0.21;
        const double radius = 5.0 + (i % 300);
        const PointF at{static_cast<float>(std::lround(900 + radius * std::cos(turn))),
                        static_cast<float>(std::lround(600 + radius * std::sin(turn * 1.7)))};
        const Rect box = trail.Step(at, now);
        CHECK(box.width() >= 0 && box.width() <= trail.Side() && box.height() <= trail.Side());
        if (box.width() > 0) CHECK(!trail.Render(0xFFFFFF).empty());
    }
}

void TestTrailArrow() {
    for (const ArrowShape shape : {ArrowShape::Diagonal, ArrowShape::Vertical, ArrowShape::Sharp45,
                                   ArrowShape::Pointed, ArrowShape::ClassicVertical}) {
        CHECK(ParseArrowShape(ToString(shape)) == shape);
        for (const int n : {32, 64, 160, 256}) {
            const auto pixels = RasterArrow(0x1554E8, n, 100, shape, {}, 0);
            CHECK(pixels.size() == static_cast<std::size_t>(n) * static_cast<std::size_t>(n));
            const auto side = static_cast<std::size_t>(n);
            const auto pin = static_cast<std::size_t>(ArrowPin(n));
            // 热点落在箭尖上，画布右下角是空的，里面有实心的主色。
            CHECK((pixels[pin * side + pin] >> 24) > 0);
            CHECK((pixels[side * side - 1] >> 24) == 0);
            CHECK(std::count(pixels.begin(), pixels.end(), 0xFF1554E8U) > n / 4);
        }
    }

    // 生成的 .cur：各图层首尾相接，正好填满文件；自己写的自己读得回来。
    const auto file = BuildCursorFile({0x1554E8, false}, {32, 64, 256}, 50, ArrowShape::Sharp45, {}, 0);
    const auto images = ParseNativeArrow(file);
    CHECK(images.size() == 3);
    CHECK(images[0].side == 32 && images[1].side == 64 && images[2].side == 256);
    CHECK(images[1].hotX == ArrowPin(64) && images[1].hotY == ArrowPin(64));
    CHECK(images[1].pixels == RasterArrow(0x1554E8, 64, 50, ArrowShape::Sharp45, {}, 0));
    // 直边款优先用系统图形；换色后边缘覆盖率还在，主色变成新的。
    const auto recolored = RasterArrow(0xE62D42, 64, 50, ArrowShape::Vertical, images, 0x1554E8);
    CHECK(std::any_of(recolored.begin(), recolored.end(),
                      [](std::uint32_t p) { return p == 0xFFE62D42U; }));
    // 坏文件不能读越界。
    for (std::size_t cut = 0; cut < file.size(); cut += 97) {
        const auto part = ParseNativeArrow({file.begin(), file.begin() + static_cast<std::ptrdiff_t>(cut)});
        CHECK(part.size() < 3);
    }
    const auto invert = BuildCursorFile({0, true}, {32}, 50, ArrowShape::Vertical, {}, 0);
    CHECK(invert.size() == 6U + 16U + 48U + 2U * 32U * 4U);

    CHECK(ParseTrailInk("system", 0x123456).color == 0x123456);
    CHECK(ParseTrailInk("#aBcDeF", 0).color == 0xABCDEF);
    CHECK(ParseTrailInk("invert", 0).invert);
    CHECK(IsTrailColor("purple") && IsTrailColor("#001122"));
    CHECK(!IsTrailColor("#00112") && !IsTrailColor("#00112G") && !IsTrailColor("pink"));
}

void TestTrailSettings() {
    const auto path = std::filesystem::temp_directory_path() / "windowmark-trail-test.conf";
    Settings settings;
    CHECK(!settings.mouse.trail.enabled);   // 和滚轮、指针一样默认关闭
    settings.mouse.trail = {true, false, "#1A2B3C", "sharp45", 125};
    CHECK(Settings::Save(path, settings));
    CHECK(Settings::LoadOrCreate(path).mouse.trail == settings.mouse.trail);
    {
        std::ofstream out(path);
        out << "mouse.trail_color=pink\nmouse.trail_arrow_shape=star\nmouse.trail_arrow_size=9000\n";
    }
    const auto bad = Settings::LoadOrCreate(path).mouse.trail;
    CHECK(bad.color == "system" && bad.arrowShape == "vertical" && bad.arrowPercent == 150);
    std::filesystem::remove(path);
}

void TestShadowMeasure() {
    // 照 Chatterfly 设置页的实测数据造一张图：964x764，阴影 32,28,32,36，合成到黑底后
    // 最亮 3/255，界面边缘第一个像素 0xDCDDDF。
    constexpr int kW = 964, kH = 764;
    const auto paint = [](ShadowMargins m, std::uint32_t shadow, std::uint32_t body) {
        std::vector<std::uint32_t> px(static_cast<std::size_t>(kW) * kH, 0xFF000000U);
        for (int y = 0; y < kH; ++y) {
            for (int x = 0; x < kW; ++x) {
                const bool inside = x >= m.left && x < kW - m.right && y >= m.top && y < kH - m.bottom;
                const bool nearby = x >= m.left - 8 && x < kW - m.right + 8 && y >= m.top - 4 &&
                                    y < kH - m.bottom + 12;
                if (inside) px[static_cast<std::size_t>(y) * kW + x] = body;
                else if (nearby) px[static_cast<std::size_t>(y) * kW + x] = shadow;
            }
        }
        return px;
    };
    const auto read = [](const std::vector<std::uint32_t>& px) {
        return MeasureShadowOnBlack(px.data(), kW, kH, kW, 64);
    };
    const ShadowMargins real{32, 28, 32, 36};
    auto light = read(paint(real, 0xFF030303U, 0xFFE8E9EBU));
    CHECK(light.verdict == ShadowVerdict::Found && light.margins == real);
    // 深色主题的界面照样比阴影亮。
    auto dark = read(paint(real, 0xFF030303U, 0xFF202020U));
    CHECK(dark.verdict == ShadowVerdict::Found && dark.margins == real);
    // 没有阴影，内容画到边。
    CHECK(read(paint({0, 0, 0, 0}, 0xFF000000U, 0xFFE8E9EBU)).verdict == ShadowVerdict::None);
    // 还没画出来，或者界面本身是黑的。
    CHECK(read(paint(real, 0xFF000000U, 0xFF000000U)).verdict == ShadowVerdict::Unknown);
    // 比最深的查找范围还厚；只有一侧是黑的；左右不对称——都不能收。
    CHECK(read(paint({100, 100, 100, 100}, 0xFF000000U, 0xFFFFFFFFU)).verdict == ShadowVerdict::Unknown);
    CHECK(read(paint({40, 0, 0, 0}, 0xFF000000U, 0xFFFFFFFFU)).verdict == ShadowVerdict::Unknown);
    CHECK(read(paint({40, 20, 20, 20}, 0xFF000000U, 0xFFFFFFFFU)).verdict == ShadowVerdict::Unknown);
    // 边缘是慢慢变亮的，不是界面的边。
    auto ramp = paint({0, 0, 0, 0}, 0, 0xFFFFFFFFU);
    for (int y = 0; y < kH; ++y) {
        for (int x = 0; x < kW; ++x) {
            const int d = std::min({x, y, kW - 1 - x, kH - 1 - y});
            const auto v = static_cast<std::uint32_t>(std::min(255, d * 2));
            ramp[static_cast<std::size_t>(y) * kW + x] = 0xFF000000U | (v << 16) | (v << 8) | v;
        }
    }
    CHECK(read(ramp).verdict == ShadowVerdict::Unknown);
    // 有一处正好压着深色图标，其余四处一致就采用多数。
    auto icon = paint(real, 0xFF030303U, 0xFFE8E9EBU);
    for (int y = kH / 2 - 10; y < kH / 2 + 10; ++y) {
        for (int x = 32; x < 60; ++x) icon[static_cast<std::size_t>(y) * kW + x] = 0xFF000000U;
    }
    CHECK(read(icon).margins == real);
    CHECK(MeasureShadowOnBlack(nullptr, kW, kH, kW, 64).verdict == ShadowVerdict::Unknown);
}

void TestSquareWindowSetting() {
    const auto path = std::filesystem::temp_directory_path() / "windowmark-square-window.conf";
    CHECK(Settings{}.border.followSquareWindows);
    Settings off;
    off.border.followSquareWindows = false;
    CHECK(Settings::Save(path, off));
    CHECK(!Settings::LoadOrCreate(path).border.followSquareWindows);
    std::filesystem::remove(path);
}

void TestThemeSchedule() {
    using namespace windowmark;
    CHECK(DayNumber(1970, 1, 1) == 0 && DayNumber(2000, 3, 1) == 11017 && DayNumber(1969, 12, 31) == -1);
    CHECK(ParseClock("7:05") == 425 && ParseClock(" 23:59 ") == 1439 && ParseClock("00:00") == 0);
    for (const char* bad : {"", "24:00", "7:60", "7:5", "7", ":30", "123:00", "a:00", "07:0x", "-1:00"})
        CHECK(!ParseClock(bad));
    CHECK(FormatClock(425) == "07:05" && FormatClock(1440) == "00:00" && FormatClock(-1) == "23:59");

    // 对照公开的日出日落时刻，允许差 3 分钟。
    const auto near3 = [](long long minute, long long day, int clock) {
        return std::llabs(minute - day * 1440 - clock) <= 3;
    };
    const long long winter = DayNumber(2026, 12, 28);
    auto sun = SunTimesFor(winter, {39.90, 116.41}, 480);            // 北京 07:35 / 16:57
    CHECK(near3(sun.sunrise, winter, 7 * 60 + 35) && near3(sun.sunset, winter, 16 * 60 + 57));
    sun = SunTimesFor(winter, {35.68, 139.69}, 540);                 // 东京 06:49 / 16:34
    CHECK(near3(sun.sunrise, winter, 6 * 60 + 49) && near3(sun.sunset, winter, 16 * 60 + 34));
    const long long summer = DayNumber(2026, 6, 21);
    sun = SunTimesFor(summer, {51.51, -0.13}, 60);                   // 伦敦 04:43 / 21:21
    CHECK(near3(sun.sunrise, summer, 4 * 60 + 43) && near3(sun.sunset, summer, 21 * 60 + 21));
    CHECK(SunTimesFor(summer, {78.2, 15.6}, 120).kind == SunDay::AlwaysUp);
    CHECK(SunTimesFor(winter, {78.2, 15.6}, 60).kind == SunDay::AlwaysDown);

    ThemeSettings fixed;
    fixed.mode = ThemeMode::Fixed;
    const long long day = winter * 1440;
    auto plan = PlanTheme(fixed, day + 6 * 60 + 59, {}, 0);
    CHECK(plan.current && !plan.current->light && plan.current->id == (winter - 1) * 2);
    CHECK(plan.next && plan.next->light && plan.next->minute == day + 7 * 60);
    plan = PlanTheme(fixed, day + 7 * 60, {}, 0);
    CHECK(plan.current && plan.current->light && plan.current->id == winter * 2 + 1);
    CHECK(plan.next && !plan.next->light && plan.next->minute == day + 19 * 60);
    plan = PlanTheme(fixed, day + 23 * 60, {}, 0);
    CHECK(!plan.current->light && plan.next->minute == day + 1440 + 7 * 60);
    fixed.lightMinute = 22 * 60;                                      // 上夜班：晚上浅、白天深
    fixed.darkMinute = 6 * 60;
    CHECK(PlanTheme(fixed, day + 60, {}, 0).current->light);
    CHECK(!PlanTheme(fixed, day + 12 * 60, {}, 0).current->light);
    CHECK(PlanTheme(fixed, day + 23 * 60, {}, 0).current->light);

    ThemeSettings sunny;
    const GeoPoint beijing = ThemeLocation(sunny, "China Standard Time", 480);
    CHECK(beijing.latitude == 39.90);
    plan = PlanTheme(sunny, day + 12 * 60, beijing, 480);
    CHECK(plan.current->light && !plan.next->light);
    const long long sunset = plan.next->minute;
    CHECK(!PlanTheme(sunny, sunset, beijing, 480).current->light);
    CHECK(PlanTheme(sunny, sunset - 1, beijing, 480).current->light);
    sunny.sunsetOffset = -30;
    CHECK(PlanTheme(sunny, day + 12 * 60, beijing, 480).next->minute == sunset - 30);
    sunny.sunsetOffset = 0;
    // 城市和本机时区差很远：纽约的白天在东京是夜里，照样按纽约的太阳走。
    const GeoPoint newYork = FindThemeCity("newyork")->where;
    CHECK(!PlanTheme(sunny, day + 12 * 60, newYork, 540).current->light);
    CHECK(PlanTheme(sunny, day + 60, newYork, 540).current->light);
    // 极昼极夜没有日出日落，也没有下一次切换。
    CHECK(!PlanTheme(sunny, day + 12 * 60, {78.2, 15.6}, 60).current->light);
    CHECK(!PlanTheme(sunny, day + 12 * 60, {78.2, 15.6}, 60).next);
    CHECK(PlanTheme(sunny, summer * 1440 + 5, {78.2, 15.6}, 120).current->light);
    // 每一分钟都必须有结论，而且一天正好变两次。
    int changes = 0;
    bool before = PlanTheme(sunny, day, beijing, 480).current->light;
    for (int minute = 1; minute <= 1440; ++minute) {
        const auto one = PlanTheme(sunny, day + minute, beijing, 480);
        CHECK(one.current && one.next && one.next->minute > day + minute);
        if (one.current->light != before) { before = !before; ++changes; }
    }
    CHECK(changes == 2);

    fixed.mode = ThemeMode::Manual;
    CHECK(!PlanTheme(fixed, day, {}, 0).current && !PlanTheme(fixed, day, {}, 0).next);

    sunny.city = "tokyo";
    CHECK(ThemeLocation(sunny, "China Standard Time", 480).longitude == 139.69);
    sunny.city = "custom"; sunny.latitude = 1.5; sunny.longitude = 2.5;
    CHECK(ThemeLocation(sunny, "China Standard Time", 480).latitude == 1.5);
    sunny.city = "auto";
    CHECK(ThemeLocation(sunny, "Nowhere Standard Time", 330).longitude == 82.5);
    for (const auto& one : kThemeCities) CHECK(FindThemeCity(one.key) == &one);   // 没有重名
}

void TestThemeSettings() {
    using namespace windowmark;
    const auto path = std::filesystem::temp_directory_path() / "windowmark-theme-settings.conf";
    std::filesystem::remove(path);
    const Settings fresh = Settings::LoadOrCreate(path);
    CHECK(!fresh.theme.enabled && fresh.theme.mode == ThemeMode::Sun && fresh.theme.city == "auto");
    Settings one;
    auto& theme = one.theme;
    theme.enabled = true; theme.mode = ThemeMode::Fixed; theme.lightMinute = 395; theme.darkMinute = 1111;
    theme.city = "custom"; theme.latitude = -33.87; theme.longitude = 151.21;
    theme.sunriseOffset = 15; theme.sunsetOffset = -40; theme.system = false; theme.hotkey.clear();
    CHECK(Settings::Save(path, one));
    const auto back = Settings::LoadOrCreate(path).theme;
    CHECK(back.enabled && back.mode == ThemeMode::Fixed && back.lightMinute == 395 && back.darkMinute == 1111);
    CHECK(back.city == "custom" && back.latitude == -33.87 && back.longitude == 151.21);
    CHECK(back.sunriseOffset == 15 && back.sunsetOffset == -40 && back.apps && !back.system && back.hotkey.empty());
    { std::ofstream bad(path); bad << "theme.light_at=99:99\ntheme.city=atlantis\ntheme.latitude=500\ntheme.longitude=x\n"; }
    const auto kept = Settings::LoadOrCreate(path).theme;
    CHECK(kept.lightMinute == 420 && kept.city == "auto" && kept.latitude == 39.90 && kept.longitude == 116.41);
    std::filesystem::remove(path);
}

void TestLogRetention() {
    namespace fs = std::filesystem;
    const auto root = fs::temp_directory_path() /
                      ("windowmark-log-retention-" + std::to_string(std::random_device{}()));
    fs::create_directories(root / "runtime" / "1-2.jsonl");
    const auto now = fs::file_time_type::clock::now();
    const auto put = [&](const std::string& name, std::size_t bytes, int ageMinutes) {
        std::ofstream(root / name, std::ios::binary) << std::string(bytes, 'x');
        fs::last_write_time(root / name, now - std::chrono::minutes(ageMinutes));
    };
    for (int i = 0; i < 50; ++i) put("100-" + std::to_string(i) + ".jsonl", 10, i);
    // 名字不是自己起的，再旧也不动。
    for (const auto* name : {"active-session.lock", "width-cache.conf", "notes.jsonl", "1-2-3.jsonl",
                             "12-.jsonl", "-12.jsonl", "1-2.jsonl.bak"}) put(name, 10, 9999);
    auto result = TrimSessionLogs(root, 20, 1000000);
    CHECK(result.kept == 20 && result.removed == 30);
    CHECK(fs::exists(root / "100-0.jsonl") && fs::exists(root / "100-19.jsonl"));
    CHECK(!fs::exists(root / "100-20.jsonl") && !fs::exists(root / "100-49.jsonl"));
    for (const auto* name : {"active-session.lock", "width-cache.conf", "notes.jsonl", "1-2-3.jsonl",
                             "12-.jsonl", "-12.jsonl", "1-2.jsonl.bak"}) CHECK(fs::exists(root / name));
    CHECK(fs::is_directory(root / "runtime" / "1-2.jsonl"));
    // 总大小也有上限，但最新的一份再大也留着。
    result = TrimSessionLogs(root, 20, 55);
    CHECK(result.kept == 5 && fs::exists(root / "100-4.jsonl") && !fs::exists(root / "100-5.jsonl"));
    put("200-1.jsonl", 500, -1);
    result = TrimSessionLogs(root, 20, 55);
    CHECK(result.kept == 1 && fs::exists(root / "200-1.jsonl"));
    CHECK(TrimSessionLogs(root / "missing", 20, 55).kept == 0);
    fs::remove_all(root);
}

int main() {
    TestGroupingAndSelfState();
    TestActiveWindowOnlyVisibility();
    TestCustomLabels();
    TestTitleSanitising();
    TestMoveDoesNotRequery();
    TestSettingsHotUpdate();
    TestClipToBounds();
    TestBorderDefaults();
    TestBorders();
    TestPinRegistry();
    TestSelectionFiltering();
    TestSelectionSettingsPersistence();
    TestRowPlacementMetrics();
    TestLayout();
    TestDockGeometry();
    TestMagnetSettingsRoundTrip();
    TestHotkeyParsing();
    TestBorderClamping();
    TestConfigLocationPriority();
    TestPassesMouseThrough();
    TestBorderOcclusion();
    TestDragModifiers();
    TestRoundedRing();
    TestDragGeometry();
    TestContinuousPush();
    TestMagneticDock();
    TestPreviewStack();
    TestImeGuardSettings();
    TestDragSettingsRoundTrip();
    TestWatchdog();
    TestActiveSurvivesUntrackedForeground();
    TestGroupSwitching();
    TestManualGrouping();
    TestManualGroupBeatsDisabledApp();
    TestMergeIntoGroupOf();
    TestPointerTrail();
    TestTrailArrow();
    TestTrailSettings();
    TestShadowMeasure();
    TestLogRetention();
    TestThemeSchedule();
    TestThemeSettings();
    TestSquareWindowSetting();
    std::cout << "WindowMark core tests passed.\n";
    return 0;
}
