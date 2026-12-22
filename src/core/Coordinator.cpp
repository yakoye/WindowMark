#include "windowmark/core/Coordinator.h"

#include "windowmark/core/LayoutEngine.h"

#include <algorithm>
#include <cstdlib>
#include <array>
#include <cctype>
#include <unordered_map>
#include <unordered_set>
#include <utility>

namespace windowmark {
namespace {

constexpr std::array<Color, 12> kPastelRainbow{{
    {0.96F, 0.42F, 0.46F, 1.0F}, // coral
    {0.98F, 0.62F, 0.36F, 1.0F}, // orange
    {0.95F, 0.78F, 0.36F, 1.0F}, // amber
    {0.73F, 0.82F, 0.38F, 1.0F}, // lime
    {0.40F, 0.76F, 0.48F, 1.0F}, // green
    {0.33F, 0.78F, 0.68F, 1.0F}, // teal
    {0.35F, 0.72F, 0.86F, 1.0F}, // cyan
    {0.38F, 0.57F, 0.88F, 1.0F}, // blue
    {0.52F, 0.48F, 0.88F, 1.0F}, // indigo
    {0.70F, 0.46F, 0.86F, 1.0F}, // violet
    {0.88F, 0.46F, 0.72F, 1.0F}, // pink
    {0.66F, 0.68F, 0.74F, 1.0F}, // neutral
}};

std::string LowerAscii(std::string value) {
    std::transform(value.begin(), value.end(), value.begin(), [](unsigned char c) {
        return static_cast<char>(std::tolower(c));
    });
    return value;
}

} // namespace

Coordinator::Coordinator(
    Settings settings,
    IWindowBackend& windowBackend,
    IOverlayBackend& overlayBackend,
    IPreviewBackend& previewBackend,
    IBorderBackend* borderBackend,
    IPinBackend* pinBackend)
    : settings_(std::move(settings)),
      windowsBackend_(windowBackend),
      overlaysBackend_(overlayBackend),
      previewBackend_(previewBackend),
      borderBackend_(borderBackend),
      pinBackend_(pinBackend) {}

bool Coordinator::Start() {
    if (started_) {
        return true;
    }

    OverlayCallbacks callbacks;
    callbacks.onActivate = [this](WindowId id) {
        previewBackend_.Hide();
        windowsBackend_.ActivateWindow(id);
    };
    // preview.enabled 只管缩略图，由预览端自己看：浮动标题总是要显示的，标签里只放得下
    // 几个字，完整名字只有它能给。
    callbacks.onPreview = [this](const PreviewRequest& request) { previewBackend_.Show(request); };
    callbacks.onPreviewHide = [this]() { previewBackend_.Hide(); };
    callbacks.onRename = onRename_;
    callbacks.onOpenSettings = onOpenSettings_;
    callbacks.manualGroups = [this]() { return ManualGroups(); };
    callbacks.manualGroupOf = [this](WindowId id) { return ManualGroupOf(id); };
    callbacks.onJoinGroup = [this](WindowId id, int group) { JoinManualGroup(id, group); };
    callbacks.onLeaveGroup = [this](WindowId id) { LeaveManualGroup(id); };
    callbacks.onDisbandGroup = [this](WindowId id) { DisbandManualGroup(id); };
    callbacks.onDropHighlight = [this](WindowId id) { SetPinPreview(id); };
    callbacks.canDrop = [this](WindowId id) { return windows_.contains(id); };
    callbacks.onDropToGroup = [this](WindowId dragged, WindowId target) {
        MergeIntoGroupOf(dragged, target);
    };

    if (!previewBackend_.Start(settings_.preview)) {
        return false;
    }
    if (!overlaysBackend_.Start(settings_, std::move(callbacks))) {
        previewBackend_.Stop();
        return false;
    }
    if (borderBackend_ && !borderBackend_->Start(settings_)) {
        overlaysBackend_.Stop();
        previewBackend_.Stop();
        return false;
    }

    if (pinBackend_) {
        PinCallbacks pinCallbacks;
        pinCallbacks.onTogglePin = [this](WindowId id) { TogglePin(id); };
        pinCallbacks.onUnpinAll = [this]() { UnpinAll(); };
        if (!pinBackend_->Start(settings_, std::move(pinCallbacks))) {
            if (borderBackend_) borderBackend_->Stop();
    if (pinBackend_) pinBackend_->Stop();
            overlaysBackend_.Stop();
            previewBackend_.Stop();
            return false;
        }
    }

    windowsBackend_.SetExcludedClasses(settings_.tracking.excludeClasses);
    windowsBackend_.SetShadowInsets(settings_.tracking.shadowInsets);
    windowsBackend_.SetForceIncludeClasses(settings_.tracking.forceIncludeClasses);
    windowsBackend_.SetForceIncludeClasses(settings_.tracking.forceIncludeClasses);
    if (!windowsBackend_.Start([this](const WindowEvent& event) { OnWindowEvent(event); })) {
        if (borderBackend_) borderBackend_->Stop();
    if (pinBackend_) pinBackend_->Stop();
        overlaysBackend_.Stop();
        previewBackend_.Stop();
        return false;
    }

    // 边框贴着窗口边缘，慢一帧就看得出来，所以几何事件走这条不节流的路——每个
    // LOCATIONCHANGE 都立刻重画一次，拖动时约 120 次每秒，跟得上鼠标的报告率。
    //
    // 这条路要求重画本身足够便宜。它一度不便宜：overlay 改版后这里从「移动一个窗口」
    // 变成了「整幅重画」，而当时圆角走 D2D、脏区取所有边框的包围盒、每帧还整取一次
    // 桌面快照，一秒 30 帧就把一个核占满了，边框反而落后十几个像素。三处都改掉之后
    // 才配得上这条不节流的路。
    //
    // 书签条曾经**故意**不走这里：当时它挂在窗口外面，试过也量过，每个位置事件多一次
    // SetWindowPos（一次 80 步的拖动里 274 次），节流那边的活一点没少，CPU 上去了而
    // 拖动的顺滑度没变化，30fps 看着就够。
    //
    // v0.5.4 起书签条贴在窗口**内侧**，前提变了：它和窗口自己的内容并排，慢一拍是直接
    // 错开一截，用户第一眼就看见（「拖动窗口的时候，书签跟的特别慢」）。所以它现在也走
    // 这条路。代价仍然只是一次 SetWindowPos：纯平移不改变排布，MoveOverlay 不重建模型、
    // 不重画，尺寸变了、跨屏了这些情况由随后节流的那遍完整刷新兜住。
    windowsBackend_.SetGeometrySink([this](WindowId id, const Rect& frame) {
        if (!started_) return;
        if (borderBackend_ && settings_.border.enabled) borderBackend_->MoveBorder(id, frame);
        if (settings_.drawer.enabled) overlaysBackend_.MoveOverlay(id, frame);
    });

    started_ = true;
    RefreshAll();
    return true;
}

void Coordinator::Stop() noexcept {
    if (!started_) {
        return;
    }
    // Restore before anything else shuts down. Leaving windows pinned after the app
    // exits strands them in front of everything with no way left to release them -
    // the only tool that could has just gone away.
    UnpinAll();
    previewBackend_.Hide();
    overlaysBackend_.Apply({});
    if (borderBackend_) borderBackend_->Apply({});
    windowsBackend_.SetGeometrySink({});
    windowsBackend_.Stop();
    overlaysBackend_.Stop();
    previewBackend_.Stop();
    if (borderBackend_) borderBackend_->Stop();
    if (pinBackend_) pinBackend_->Stop();
    windows_.clear();
    disabledWindowIds_.clear();
    customLabels_.clear();
    started_ = false;
}

void Coordinator::SetOverlayEnabled(bool enabled) {
    settings_.drawer.enabled = enabled;
    if (!enabled) {
        previewBackend_.Hide();
        overlaysBackend_.Apply({});
        return;
    }
    ApplyModels();
}

std::vector<AppSelectionModel> Coordinator::SelectionSnapshot() const {
    std::unordered_map<std::string, std::vector<const WindowInfo*>> groups;
    for (const auto& [_, window] : windows_) {
        if (!window.groupKey.empty()) {
            groups[window.groupKey].push_back(&window);
        }
    }

    std::vector<AppSelectionModel> result;
    result.reserve(groups.size());
    for (auto& [groupKey, members] : groups) {
        // A single-window app cannot show a same-app bookmark strip, so keep the
        // native selector focused on groups where the feature is meaningful.
        if (members.size() < 2) continue;

        std::sort(members.begin(), members.end(), [this](const WindowInfo* a, const WindowInfo* b) {
            const auto ao = stableOrder_.find(a->id);
            const auto bo = stableOrder_.find(b->id);
            const std::size_t av = ao == stableOrder_.end() ? 0 : ao->second;
            const std::size_t bv = bo == stableOrder_.end() ? 0 : bo->second;
            return av < bv;
        });

        AppSelectionModel app;
        app.groupKey = groupKey;
        app.appName = members.empty() ? groupKey : members.front()->appName;
        app.enabled = IsAppEnabled(groupKey);
        app.windows.reserve(members.size());
        for (const WindowInfo* window : members) {
            app.windows.push_back(WindowSelectionModel{
                window->id,
                window->title.empty() ? window->appName : window->title,
                IsWindowEnabled(window->id),
            });
        }
        result.push_back(std::move(app));
    }

    std::sort(result.begin(), result.end(), [](const AppSelectionModel& a, const AppSelectionModel& b) {
        const std::string an = LowerAscii(a.appName);
        const std::string bn = LowerAscii(b.appName);
        if (an != bn) return an < bn;
        return a.groupKey < b.groupKey;
    });
    return result;
}

void Coordinator::ApplySelection(const std::vector<AppSelectionModel>& selection) {
    for (const auto& app : selection) {
        auto disabledIt = std::find(
            settings_.selection.disabledAppKeys.begin(),
            settings_.selection.disabledAppKeys.end(),
            app.groupKey);

        if (app.enabled) {
            if (disabledIt != settings_.selection.disabledAppKeys.end()) {
                settings_.selection.disabledAppKeys.erase(disabledIt);
            }
        } else if (disabledIt == settings_.selection.disabledAppKeys.end()) {
            settings_.selection.disabledAppKeys.push_back(app.groupKey);
        }

        for (const auto& window : app.windows) {
            if (window.enabled) {
                disabledWindowIds_.erase(window.windowId);
            } else if (windows_.contains(window.windowId)) {
                disabledWindowIds_.insert(window.windowId);
            }
        }
    }

    std::sort(settings_.selection.disabledAppKeys.begin(), settings_.selection.disabledAppKeys.end());
    settings_.selection.disabledAppKeys.erase(
        std::unique(settings_.selection.disabledAppKeys.begin(), settings_.selection.disabledAppKeys.end()),
        settings_.selection.disabledAppKeys.end());

    previewBackend_.Hide();
    ApplyModels();
}

std::vector<AppSelectionModel> Coordinator::BorderSelectionSnapshot() const {
    std::unordered_map<std::string, std::vector<const WindowInfo*>> groups;
    for (const auto& [_, window] : windows_) {
        if (!window.groupKey.empty()) {
            groups[window.groupKey].push_back(&window);
        }
    }

    std::vector<AppSelectionModel> result;
    result.reserve(groups.size());
    for (auto& [groupKey, members] : groups) {
        // No `members.size() < 2` filter here, unlike the bookmark snapshot. A same-app
        // bookmark strip is meaningless for a lone window, but an outline is not: 墨鱼阅读
        // runs exactly one window and is precisely the app this list exists to silence.
        std::sort(members.begin(), members.end(), [this](const WindowInfo* a, const WindowInfo* b) {
            const auto ao = stableOrder_.find(a->id);
            const auto bo = stableOrder_.find(b->id);
            const std::size_t av = ao == stableOrder_.end() ? 0 : ao->second;
            const std::size_t bv = bo == stableOrder_.end() ? 0 : bo->second;
            return av < bv;
        });

        AppSelectionModel app;
        app.groupKey = groupKey;
        app.appName = members.empty() ? groupKey : members.front()->appName;
        app.enabled = IsBorderAppEnabled(groupKey);
        app.windows.reserve(members.size());
        for (const WindowInfo* window : members) {
            app.windows.push_back(WindowSelectionModel{
                window->id,
                window->title.empty() ? window->appName : window->title,
                IsBorderWindowEnabled(window->id),
            });
        }
        result.push_back(std::move(app));
    }

    std::sort(result.begin(), result.end(), [](const AppSelectionModel& a, const AppSelectionModel& b) {
        const std::string an = LowerAscii(a.appName);
        const std::string bn = LowerAscii(b.appName);
        if (an != bn) return an < bn;
        return a.groupKey < b.groupKey;
    });
    return result;
}

std::vector<AppSelectionModel> Coordinator::DragSelectionSnapshot() const {
    // 结构和 BorderSelectionSnapshot 一样，只是「勾没勾上」读的是拖动那份名单。
    std::unordered_map<std::string, std::vector<const WindowInfo*>> groups;
    for (const auto& [_, window] : windows_) {
        if (!window.groupKey.empty()) {
            groups[window.groupKey].push_back(&window);
        }
    }

    std::vector<AppSelectionModel> result;
    result.reserve(groups.size());
    for (auto& [groupKey, members] : groups) {
        std::sort(members.begin(), members.end(),
                  [this](const WindowInfo* a, const WindowInfo* b) {
                      const auto ao = stableOrder_.find(a->id);
                      const auto bo = stableOrder_.find(b->id);
                      const std::size_t av = ao == stableOrder_.end() ? 0 : ao->second;
                      const std::size_t bv = bo == stableOrder_.end() ? 0 : bo->second;
                      return av < bv;
                  });

        const bool enabled =
            std::find(settings_.drag.excludedAppKeys.begin(),
                      settings_.drag.excludedAppKeys.end(),
                      groupKey) == settings_.drag.excludedAppKeys.end();

        AppSelectionModel app;
        app.groupKey = groupKey;
        app.appName = members.empty() ? groupKey : members.front()->appName;
        app.enabled = enabled;
        app.windows.reserve(members.size());
        for (const WindowInfo* window : members) {
            // 窗口那一层跟着 app 走，见头文件里的说明。
            app.windows.push_back(WindowSelectionModel{
                window->id,
                window->title.empty() ? window->appName : window->title,
                enabled,
            });
        }
        result.push_back(std::move(app));
    }

    std::sort(result.begin(), result.end(),
              [](const AppSelectionModel& a, const AppSelectionModel& b) {
                  const std::string an = LowerAscii(a.appName);
                  const std::string bn = LowerAscii(b.appName);
                  if (an != bn) return an < bn;
                  return a.groupKey < b.groupKey;
              });
    return result;
}

void Coordinator::ApplyDragSelection(const std::vector<AppSelectionModel>& selection) {
    for (const auto& app : selection) {
        auto it = std::find(settings_.drag.excludedAppKeys.begin(),
                            settings_.drag.excludedAppKeys.end(), app.groupKey);
        if (app.enabled) {
            if (it != settings_.drag.excludedAppKeys.end()) {
                settings_.drag.excludedAppKeys.erase(it);
            }
        } else if (it == settings_.drag.excludedAppKeys.end()) {
            settings_.drag.excludedAppKeys.push_back(app.groupKey);
        }
    }

    std::sort(settings_.drag.excludedAppKeys.begin(), settings_.drag.excludedAppKeys.end());
    settings_.drag.excludedAppKeys.erase(
        std::unique(settings_.drag.excludedAppKeys.begin(),
                    settings_.drag.excludedAppKeys.end()),
        settings_.drag.excludedAppKeys.end());
}

void Coordinator::ApplyBorderSelection(const std::vector<AppSelectionModel>& selection) {
    for (const auto& app : selection) {
        auto disabledIt = std::find(
            settings_.border.excludedAppKeys.begin(),
            settings_.border.excludedAppKeys.end(),
            app.groupKey);

        if (app.enabled) {
            if (disabledIt != settings_.border.excludedAppKeys.end()) {
                settings_.border.excludedAppKeys.erase(disabledIt);
            }
        } else if (disabledIt == settings_.border.excludedAppKeys.end()) {
            settings_.border.excludedAppKeys.push_back(app.groupKey);
        }

        for (const auto& window : app.windows) {
            if (window.enabled) {
                borderDisabledWindowIds_.erase(window.windowId);
            } else if (windows_.contains(window.windowId)) {
                borderDisabledWindowIds_.insert(window.windowId);
            }
        }
    }

    std::sort(settings_.border.excludedAppKeys.begin(), settings_.border.excludedAppKeys.end());
    settings_.border.excludedAppKeys.erase(
        std::unique(settings_.border.excludedAppKeys.begin(), settings_.border.excludedAppKeys.end()),
        settings_.border.excludedAppKeys.end());

    ApplyModels();
}

void Coordinator::UpdateSettings(Settings settings) {
    // Read before the assignment: turning pinning off has to release the windows it is
    // holding. Otherwise the switch that could let them go is the one that just went away,
    // and the user is left with windows stuck in front of everything.
    const bool pinningWasOn = settings_.pin.enabled;
    settings_ = std::move(settings);
    if (!started_) return;

    if (pinningWasOn && !settings_.pin.enabled) UnpinAll();

    dockGrowth_.clear();
    previewBackend_.Hide();
    previewBackend_.UpdateSettings(settings_.preview);
    overlaysBackend_.UpdateSettings(settings_);
    if (borderBackend_) borderBackend_->UpdateSettings(settings_);
    if (pinBackend_) pinBackend_->UpdateSettings(settings_);
    // A newly excluded class has to disappear from the tracked set, not just stop being
    // added, so re-enumerate rather than repaint what is already there.
    windowsBackend_.SetExcludedClasses(settings_.tracking.excludeClasses);
    windowsBackend_.SetShadowInsets(settings_.tracking.shadowInsets);
    RefreshAll();
}

void Coordinator::SetCustomLabel(WindowId id, std::string label) {
    // An empty name is how the caller asks to fall back to the window title again.
    if (label.empty()) {
        customLabels_.erase(id);
    } else {
        customLabels_[id] = std::move(label);
    }
    ApplyModels();
}

std::string Coordinator::CustomLabel(WindowId id) const {
    const auto it = customLabels_.find(id);
    return it == customLabels_.end() ? std::string{} : it->second;
}

std::string Coordinator::DefaultLabel(WindowId id) const {
    const auto it = windows_.find(id);
    if (it == windows_.end()) return {};
    return it->second.title.empty() ? it->second.appName : it->second.title;
}

void Coordinator::SetMenuHandlers(
    std::function<void(WindowId)> onRename, std::function<void()> onOpenSettings) {
    onRename_ = std::move(onRename);
    onOpenSettings_ = std::move(onOpenSettings);
}

void Coordinator::OnWindowEvent(const WindowEvent& event) {
    switch (event.kind) {
    case WindowEventKind::StructureChanged:
        RefreshAll();
        break;
    case WindowEventKind::GeometryChanged:
        RefreshGeometry(event.windowId);
        break;
    case WindowEventKind::TitleChanged:
    case WindowEventKind::VisibilityChanged:
        RefreshOne(event.windowId);
        break;
    case WindowEventKind::ActiveChanged:
        // 任务栏、托盘、开始菜单、还有 WindowMark 自己的面板和设置窗口拿到前台时都会走到
        // 这里（实测点托盘图标报的就是 Shell_TrayWnd）。前台确实变了，但「用户在用的那个
        // 窗口」没变——跟着改的话，这些时候没有任何窗口匹配得上活动，屏幕上一个活动边框
        // 都没有，书签条也一起消失。所以不认，连重画都省了。
        if (!windows_.contains(event.windowId)) break;
        if (event.windowId != activeWindow_) previousActive_ = activeWindow_;
        activeWindow_ = event.windowId;
        // 边框先画，理由同 RefreshAll 里那处。
        ApplyBorders();
        ApplyModels();
        break;
    }
}

// 和 BuildModels 用同一套口径挑成员、同一套顺序排——快捷键跳到的「第 3 个」必须就是书签条
// 上看到的第 3 个，两处的规则一旦分家，用户按出来的结果就对不上眼睛。
std::string Coordinator::GroupKeyOf(const WindowInfo& window) const {
    const auto it = manualGroupOf_.find(window.id);
    if (it != manualGroupOf_.end()) {
        // 成员不足两个的手动组不生效：新建分组时只有一个成员，那一刻不该让这个窗口的书签条
        // 先消失一次。
        std::size_t count = 0;
        for (const auto& [id, group] : manualGroupOf_) {
            (void)id;
            if (group == it->second) ++count;
        }
        if (count >= 2) return "manual:" + std::to_string(it->second);
    }
    return window.groupKey;
}

std::vector<ManualGroupInfo> Coordinator::ManualGroups() const {
    std::vector<ManualGroupInfo> out;
    out.reserve(manualGroupNames_.size());
    for (const auto& [id, name] : manualGroupNames_) {
        std::size_t count = 0;
        for (const auto& [window, group] : manualGroupOf_) {
            (void)window;
            if (group == id) ++count;
        }
        out.push_back(ManualGroupInfo{id, name, count});
    }
    return out;
}

int Coordinator::JoinManualGroup(WindowId id, int groupId) {
    if (!windows_.contains(id)) return 0;
    if (groupId == 0 || !manualGroupNames_.contains(groupId)) {
        groupId = nextManualGroup_++;
        manualGroupNames_[groupId] = "分组 " + std::to_string(groupId);
    }
    manualGroupOf_[id] = groupId;
    ApplyModels();
    return groupId;
}

void Coordinator::LeaveManualGroup(WindowId id) {
    const auto it = manualGroupOf_.find(id);
    if (it == manualGroupOf_.end()) return;
    const int group = it->second;
    manualGroupOf_.erase(it);
    // 组空了就把名字也收掉，免得菜单里堆一串空组。只剩一个成员的组留着：用户可能正要
    // 往里加第二个，而它本来就不生效。
    bool anyLeft = false;
    for (const auto& [window, owner] : manualGroupOf_) {
        (void)window;
        if (owner == group) { anyLeft = true; break; }
    }
    if (!anyLeft) manualGroupNames_.erase(group);
    ApplyModels();
}

void Coordinator::DisbandManualGroup(WindowId anyMember) {
    const auto it = manualGroupOf_.find(anyMember);
    if (it == manualGroupOf_.end()) return;
    const int group = it->second;
    std::erase_if(manualGroupOf_, [group](const auto& entry) { return entry.second == group; });
    manualGroupNames_.erase(group);
    ApplyModels();
}

void Coordinator::MergeIntoGroupOf(WindowId dragged, WindowId target) {
    if (dragged == target) return;
    if (!windows_.contains(dragged) || !windows_.contains(target)) return;

    const int targetGroup = ManualGroupOf(target);
    if (targetGroup != 0) {
        // 已经在一起了就什么都不做：拖到同组的另一个成员身上没有别的意思。
        if (ManualGroupOf(dragged) == targetGroup) return;
        JoinManualGroup(dragged, targetGroup);
        return;
    }

    // 目标还不在任何组里：新建一个，两个都进去。先放目标再放被拖的那个，组里的稳定顺序
    // 于是和「拖到谁身上」读起来一致。
    const int group = JoinManualGroup(target, 0);
    if (group != 0) JoinManualGroup(dragged, group);
}

void Coordinator::DisbandAllManualGroups() {
    if (manualGroupOf_.empty() && manualGroupNames_.empty()) return;
    manualGroupOf_.clear();
    manualGroupNames_.clear();
    ApplyModels();
}

int Coordinator::ManualGroupOf(WindowId id) const {
    const auto it = manualGroupOf_.find(id);
    return it == manualGroupOf_.end() ? 0 : it->second;
}

std::vector<WindowId> Coordinator::ActiveGroupMembers() const {
    std::vector<WindowId> members;
    const auto active = windows_.find(activeWindow_);
    if (active == windows_.end()) return members;
    const std::string key = GroupKeyOf(active->second);
    if (key.empty()) return members;
    // 手动组是用户明说的，不受「这个应用不要书签」的影响；自动组才看那个名单。
    const bool manual = manualGroupOf_.contains(activeWindow_);
    if (!manual && !IsAppEnabled(key)) return members;

    for (const auto& [id, window] : windows_) {
        if (GroupKeyOf(window) != key) continue;
        if (!IsWindowEnabled(id)) continue;
        members.push_back(id);
    }
    std::sort(members.begin(), members.end(), [this](WindowId a, WindowId b) {
        const auto ita = stableOrder_.find(a);
        const auto itb = stableOrder_.find(b);
        const std::size_t oa = ita == stableOrder_.end() ? 0 : ita->second;
        const std::size_t ob = itb == stableOrder_.end() ? 0 : itb->second;
        return oa < ob;
    });
    return members;
}

bool Coordinator::ActivateGroupMember(int oneBasedIndex) {
    if (!started_ || oneBasedIndex < 1) return false;
    const std::vector<WindowId> members = ActiveGroupMembers();
    if (static_cast<std::size_t>(oneBasedIndex) > members.size()) return false;
    const WindowId target = members[static_cast<std::size_t>(oneBasedIndex - 1)];
    if (target == activeWindow_) return true;   // 已经在那儿了
    return windowsBackend_.ActivateWindow(target);
}

bool Coordinator::ActivatePreviousWindow() {
    if (!started_ || previousActive_ == 0) return false;
    if (!windows_.contains(previousActive_)) return false;
    return windowsBackend_.ActivateWindow(previousActive_);
}

void Coordinator::WatchdogTick() {
    if (!started_) return;

    // 边框那边先自查：「挂起」是只有它知道的状态（会话锁定时挂起，靠之后任意一条会话事件
    // 解除；那条事件没收到就永久挂着）。
    if (borderBackend_) borderBackend_->HealthTick();

    // 对账：系统上此刻真实存在、该我们管的窗口，和自己记着的那份。
    //
    // 不查钩子是否还活着——WinEvent 钩子没有这种查法。漏事件的后果一定会体现在这份差异上：
    // 新窗口没进来、关掉的还在、显示/最小化状态不对、位置早就不是记着的那个。
    const std::vector<WindowInfo> live = windowsBackend_.EnumerateWindows();
    std::unordered_set<WindowId> liveIds;
    std::unordered_set<WindowId> mismatched;
    liveIds.reserve(live.size());
    for (const auto& window : live) {
        liveIds.insert(window.id);
        const auto known = windows_.find(window.id);
        if (known == windows_.end()) {
            mismatched.insert(window.id);
            continue;
        }
        // 前台是受管窗口却不是记着的活动窗口：漏了一次前台事件，活动颜色是错的。
        if ((window.active && window.id != activeWindow_) ||
            known->second.visible != window.visible ||
            known->second.minimized != window.minimized ||
            known->second.maximized != window.maximized) {
            mismatched.insert(window.id);
            continue;
        }
        // 位置给 2px 容差：几何走的是另一条（不节流的）路，差一两个像素是取整，不是漏事件；
        // 而真漏了的话，两次对账之间隔着好几秒，偏差不会只有两个像素。
        constexpr int kTolerance = 2;
        const Rect& a = known->second.frame;
        const Rect& b = window.frame;
        if (std::abs(a.left - b.left) > kTolerance || std::abs(a.top - b.top) > kTolerance ||
            std::abs(a.right - b.right) > kTolerance ||
            std::abs(a.bottom - b.bottom) > kTolerance) {
            mismatched.insert(window.id);
        }
    }
    for (const auto& [id, window] : windows_) {
        (void)window;
        if (!liveIds.contains(id)) mismatched.insert(id);
    }

    // 连续两次都对不上的才算真漏。只出现一次的可能是事件还在队列里、或者刚好撞上一次动画，
    // 留到下一次再看——两次之间隔着好几秒，时序原因不可能撑过去。
    bool confirmed = false;
    for (const WindowId id : mismatched) {
        if (watchdogSuspects_.contains(id)) {
            confirmed = true;
            break;
        }
    }
    watchdogSuspects_ = std::move(mismatched);
    if (!confirmed) return;

    ++watchdogRecoveries_;
    // 先重新订阅，再重新播种。顺序反了的话，两步之间发生的变化又会漏掉。
    windowsBackend_.Resync();
    RefreshAll();
    watchdogSuspects_.clear();
}

void Coordinator::RefreshAll() {
    auto snapshot = windowsBackend_.EnumerateWindows();
    // 整份重取时前台可能正落在任务栏或我们自己的窗口上，那时快照里没有任何一个窗口是
    // active。那不代表用户换了窗口，所以先记下来，下面谁都没认领的话还给它。
    const WindowId previousActive = activeWindow_;
    windows_.clear();
    activeWindow_ = 0;

    for (auto& window : snapshot) {
        if (!stableOrder_.contains(window.id)) {
            stableOrder_[window.id] = nextStableOrder_++;
        }
        if (!colorSlots_.contains(window.id)) {
            colorSlots_[window.id] = nextColorSlot_++;
        }
        if (window.active) {
            activeWindow_ = window.id;
        }
        // Once, here, rather than every time a label is built: titles change far less
        // often than models are rebuilt.
        window.title = SanitizeTitle(window.title);
        windows_.emplace(window.id, std::move(window));
    }

    // 快照里没人是活动的（前台在任务栏 / 托盘 / 我们自己的窗口上），上一个还在就还给它。
    if (activeWindow_ == 0 && windows_.contains(previousActive)) activeWindow_ = previousActive;

    PruneTransientState();
    ApplyPins();
    // 边框先画：它贴着窗口边缘，是焦点切换时眼睛最先看的地方。书签条在窗口外面，
    // 它那一遍分组和绘制排在后面，晚几十毫秒不会被注意到。
    ApplyBorders();
    ApplyModels();
}

// A window moved. That is the only thing a location event can mean, and it is by far the
// most common event there is - one 80-step drag of an Excel window delivers 274 of them.
// Going through RefreshOne for each cost about 0.7ms of cross-process calls to re-derive
// a class name, a process path, a title and a work area that a move cannot have changed.
void Coordinator::RefreshGeometry(WindowId id) {
    const auto it = windows_.find(id);
    if (it == windows_.end()) {
        // Not tracked yet - it may have just become eligible, so take the slow path once.
        RefreshOne(id);
        return;
    }
    const auto frame = windowsBackend_.QueryFrame(id);
    if (!frame.has_value()) {
        // Gone or hidden; that is a structural change, not a move.
        RefreshAll();
        return;
    }
    if (it->second.frame.left == frame->left && it->second.frame.top == frame->top &&
        it->second.frame.right == frame->right && it->second.frame.bottom == frame->bottom) {
        return;
    }

    const bool sizeChanged = it->second.frame.width() != frame->width() ||
                             it->second.frame.height() != frame->height();
    it->second.frame = *frame;
    // A resize can cross a monitor edge or flip the maximized state, both of which change
    // the layout rather than just its position, so that case still needs the full query.
    if (sizeChanged) {
        RefreshOne(id);
        return;
    }
    // 边框先画：它贴着窗口边缘，是焦点切换时眼睛最先看的地方。书签条在窗口外面，
    // 它那一遍分组和绘制排在后面，晚几十毫秒不会被注意到。
    ApplyBorders();
    ApplyModels();
}

void Coordinator::RefreshOne(WindowId id) {
    auto updated = windowsBackend_.QueryWindow(id);
    if (!updated.has_value()) {
        // 本来就不归我们管的窗口（菜单、提示框、输入法候选窗）：受管窗口的集合没变，只有
        // 遮挡可能变了。整份重取会为它们反复查询所有窗口，真正的事件就在后面排队。
        if (windows_.contains(id)) RefreshAll();
        else ApplyBorders();
        return;
    }

    if (!stableOrder_.contains(id)) {
        stableOrder_[id] = nextStableOrder_++;
    }
    if (!colorSlots_.contains(id)) {
        colorSlots_[id] = nextColorSlot_++;
    }
    if (updated->active) {
        activeWindow_ = id;
    }
    updated->title = SanitizeTitle(updated->title);
    windows_[id] = std::move(*updated);
    // 边框先画：它贴着窗口边缘，是焦点切换时眼睛最先看的地方。书签条在窗口外面，
    // 它那一遍分组和绘制排在后面，晚几十毫秒不会被注意到。
    ApplyBorders();
    ApplyModels();
}

void Coordinator::ApplyModels() {
    if (!started_) return;
    if (!settings_.drawer.enabled) {
        // Clear rather than return: the switch may have just been turned off from the
        // settings dialog, and the strips are still on screen.
        overlaysBackend_.Apply({});
        return;
    }
    overlaysBackend_.Apply(BuildModels());
}

// Borders have their own switch: turning bookmarks off must not take them with it.

void Coordinator::TogglePin(WindowId id) {
    if (!started_ || !pinBackend_ || !settings_.pin.enabled) return;
    // Only tracked windows. An excluded one has no border to show for it, so pinning it
    // would set the style with no sign that anything happened - and no entry in the tray
    // list to undo it with.
    if (!windows_.contains(id) && !pins_.Contains(id)) return;

    if (const auto was = pins_.Remove(id); was.has_value()) {
        // Restore what the window had before, which is not always "not topmost": Task
        // Manager and a lot of media players ship their own always-on-top switch, and
        // clearing it here would silently undo the user's own setting.
        pinBackend_->SetTopmost(id, *was);
        ApplyPins();
        ApplyBorders();
        return;
    }

    const auto wasTopmost = pinBackend_->SetTopmost(id, true);
    if (!wasTopmost.has_value()) return;   // window went away between menu and click
    pins_.Add(id, *wasTopmost);
    ApplyPins();
    ApplyBorders();
}

void Coordinator::SetPinPreview(WindowId id) {
    if (pinPreview_ == id) return;
    pinPreview_ = id;
    ApplyBorders();
}

void Coordinator::UnpinAll() {
    if (!pinBackend_) return;
    for (const auto& record : pins_.Drain()) {
        pinBackend_->SetTopmost(record.windowId, record.wasTopmostBefore);
    }
    ApplyPins();
    ApplyBorders();
}

std::string Coordinator::PinnedTitle(WindowId id) const {
    const auto it = windows_.find(id);
    if (it == windows_.end()) return {};
    if (const auto custom = customLabels_.find(id); custom != customLabels_.end()) {
        return custom->second;
    }
    return it->second.title.empty() ? it->second.appName : it->second.title;
}

void Coordinator::ApplyPins() {
    if (!started_ || !pinBackend_) return;
    pinBackend_->Apply(pins_.Snapshot());
}

void Coordinator::PrunePins() {
    if (pins_.Empty()) return;
    for (const auto& record : pins_.Snapshot()) {
        if (windows_.contains(record.windowId)) continue;
        // Gone for good. No restore: the window took its own style with it, and calling
        // SetWindowPos on a dead handle would just fail.
        pins_.Remove(record.windowId);
    }
}

void Coordinator::ApplyBorders() {
    if (!started_ || !borderBackend_) return;
    // A pinned window that has since closed must not keep a slot in the registry, and this
    // runs on every structural change, which is exactly when that becomes true.
    PrunePins();
    borderBackend_->Apply(BuildBorderModels());
}

std::vector<BorderModel> Coordinator::BuildBorderModels() const {
    std::vector<BorderModel> models;
    // Note what is *not* checked here: settings_.border.enabled. A pinned window is
    // outlined whichever way that switch is set, because the outline is the only feedback
    // that the pin worked. With borders off, this list is exactly the pinned windows.
    const bool bordersOn = settings_.border.enabled;
    if (!bordersOn && pins_.Empty() && pinPreview_ == 0) return models;

    models.reserve(windows_.size());
    for (const auto& [id, window] : windows_) {
        // Skip hidden and minimized windows outright rather than emitting an invisible
        // model: every border costs a window plus a bitmap, and a desktop full of
        // minimized windows would pay for outlines nobody can see.
        if (!window.visible || window.minimized) continue;
        const bool pinned = pins_.Contains(id) || id == pinPreview_;
        if (!bordersOn && !pinned) continue;

        // 最大化的窗口不画边框。
        //
        // 边框画在窗口边界外 3px，而最大化窗口正好贴着工作区边缘——外面根本没有那
        // 3px。夹回屏幕内之后边框和窗口边界完全重合，实测四条边一个像素都露不出来。
        // 也就是说这个边框从来没起过作用，却是一连串问题的源头：溢出到任务栏上、
        // 跨屏时跑到另一块屏幕、动画期间标定出错误的内缩量并缓存下来，v0.4.5 到
        // v0.4.8 修的三轮全是这个场景。
        //
        // 产品上也说得通：占满整个屏幕的窗口不需要一圈线来标出它在哪。
        //
        // 置顶窗口例外。置顶是显式操作，边框是它生效的唯一视觉反馈；而普通边框是
        // 自动加的，最大化时省掉不丢任何信息。
        if (window.maximized && !pinned) continue;
        // Excluded apps still get an outline while pinned. The pin highlight is the only
        // feedback that the pin worked, so silencing it would make the pin look broken -
        // the same reason border.enabled is not consulted for pinned windows above.
        if (!pinned && (!IsBorderAppEnabled(window.groupKey) || !IsBorderWindowEnabled(id))) {
            continue;
        }

        BorderModel model;
        model.windowId = id;
        model.frame = window.frame;
        model.active = id == activeWindow_;
        model.pinned = pinned;
        model.visible = true;
        models.push_back(model);
    }
    return models;
}

std::vector<OverlayModel> Coordinator::BuildModels() {
    std::unordered_map<std::string, std::vector<const WindowInfo*>> groups;
    groups.reserve(windows_.size());

    for (const auto& [id, window] : windows_) {
        const std::string key = GroupKeyOf(window);
        if (key.empty() || !IsWindowEnabled(id)) continue;
        // 手动分组是用户明说的，压过「这个应用不要书签」那份名单——他把窗口拉进来，就是
        // 要在这里看见它。
        if (!manualGroupOf_.contains(id) && !IsAppEnabled(key)) continue;
        groups[key].push_back(&window);
    }

    std::vector<OverlayModel> models;
    for (auto& [groupKey, members] : groups) {
        (void)groupKey;
        if (members.size() < 2) {
            continue;
        }

        std::sort(members.begin(), members.end(), [this](const WindowInfo* a, const WindowInfo* b) {
            return stableOrder_[a->id] < stableOrder_[b->id];
        });

        int activeIndex = -1;
        for (std::size_t i = 0; i < members.size(); ++i) {
            if (members[i]->id == activeWindow_) activeIndex = static_cast<int>(i);
        }

        for (const WindowInfo* host : members) {
            OverlayModel model;
            model.hostWindowId = host->id;
            model.hostFrame = host->frame;
            model.workArea = host->workArea;
            model.visible = host->visible && !host->minimized;
            if (settings_.drawer.activeWindowOnly) {
                model.visible = model.visible && host->id == activeWindow_;
            }
            model.placement = LayoutEngine::ResolvePlacement(*host, settings_.drawer);
            const DockSpec spec = LayoutEngine::DockSpecFor(
                model.placement, members.size(), activeIndex, settings_.drawer);
            const bool side =
                model.placement == Placement::Left || model.placement == Placement::Right;
            const DockBounds bounds = LayoutEngine::ComputeOverlayBounds(
                *host, spec, DockGrowthFor(side, members.size(), activeIndex), model.placement,
                settings_.drawer);
            model.screenBounds = bounds.bounds;
            model.dockOrigin = bounds.baseOrigin;

            model.items.reserve(members.size());
            for (const WindowInfo* member : members) {
                BookmarkItemModel item;
                item.targetWindowId = member->id;
                if (const auto custom = customLabels_.find(member->id); custom != customLabels_.end()) {
                    item.label = custom->second;
                } else {
                    item.label = member->title.empty() ? member->appName : member->title;
                }
                item.color = ColorFor(member->id);
                item.isSelf = member->id == host->id;
                item.isActive = member->id == activeWindow_;
                model.items.push_back(std::move(item));
            }
            models.push_back(std::move(model));
        }
    }

    return models;
}

float Coordinator::DockGrowthFor(bool side, std::size_t count, int activeIndex) {
    const auto key = std::make_tuple(side, count, activeIndex);
    if (const auto it = dockGrowth_.find(key); it != dockGrowth_.end()) return it->second;
    const DockSpec spec = LayoutEngine::DockSpecFor(
        side ? Placement::Left : Placement::Bottom, count, activeIndex, settings_.drawer);
    const float growth = DockMaxGrowth(spec.items, spec.params);
    dockGrowth_.emplace(key, growth);
    return growth;
}

Color Coordinator::ColorFor(WindowId id) {
    if (!colorSlots_.contains(id)) {
        colorSlots_[id] = nextColorSlot_++;
    }
    return kPastelRainbow[colorSlots_[id] % kPastelRainbow.size()];
}

bool Coordinator::IsAppEnabled(const std::string& groupKey) const {
    return std::find(
        settings_.selection.disabledAppKeys.begin(),
        settings_.selection.disabledAppKeys.end(),
        groupKey) == settings_.selection.disabledAppKeys.end();
}

bool Coordinator::IsWindowEnabled(WindowId id) const {
    return !disabledWindowIds_.contains(id);
}

bool Coordinator::IsBorderAppEnabled(const std::string& groupKey) const {
    return std::find(
        settings_.border.excludedAppKeys.begin(),
        settings_.border.excludedAppKeys.end(),
        groupKey) == settings_.border.excludedAppKeys.end();
}

bool Coordinator::IsBorderWindowEnabled(WindowId id) const {
    return !borderDisabledWindowIds_.contains(id);
}

void Coordinator::PruneTransientState() {
    // 窗口没了就从手动组里拿掉，组空了把名字也收掉。
    std::erase_if(manualGroupOf_, [this](const auto& entry) {
        return !windows_.contains(entry.first);
    });
    std::erase_if(manualGroupNames_, [this](const auto& entry) {
        for (const auto& [window, group] : manualGroupOf_) {
            (void)window;
            if (group == entry.first) return false;
        }
        return true;
    });
    std::unordered_set<WindowId> alive;
    alive.reserve(windows_.size());
    for (const auto& [id, _] : windows_) {
        alive.insert(id);
    }

    for (auto it = stableOrder_.begin(); it != stableOrder_.end();) {
        if (!alive.contains(it->first)) {
            it = stableOrder_.erase(it);
        } else {
            ++it;
        }
    }
    for (auto it = colorSlots_.begin(); it != colorSlots_.end();) {
        if (!alive.contains(it->first)) {
            it = colorSlots_.erase(it);
        } else {
            ++it;
        }
    }
    for (auto it = disabledWindowIds_.begin(); it != disabledWindowIds_.end();) {
        if (!alive.contains(*it)) {
            it = disabledWindowIds_.erase(it);
        } else {
            ++it;
        }
    }
    for (auto it = customLabels_.begin(); it != customLabels_.end();) {
        it = alive.contains(it->first) ? std::next(it) : customLabels_.erase(it);
    }
}

} // namespace windowmark
