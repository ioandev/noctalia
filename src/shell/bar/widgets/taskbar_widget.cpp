#include "shell/bar/widgets/taskbar_widget.h"

#include "compositors/compositor_detect.h"
#include "compositors/hyprland/hyprland_window_id.h"
#include "compositors/workspace_backend.h"
#include "config/config_service.h"
#include "core/deferred_call.h"
#include "i18n/i18n.h"
#include "render/core/color.h"
#include "render/core/renderer.h"
#include "render/core/texture_manager.h"
#include "render/scene/input_area.h"
#include "shell/app_icon_colorization_settings.h"
#include "shell/dialogs/name_edit_popup.h"
#include "shell/dock/pinned_apps.h"
#include "shell/panel/panel_manager.h"
#include "shell/tooltip/tooltip_manager.h"
#include "shell/wayland/layer_shell.h"
#include "shell/wayland/wayland_toplevels.h"
#include "system/app_identity.h"
#include "system/desktop_entry.h"
#include "system/desktop_entry_launch.h"
#include "system/internal_app_metadata.h"
#include "system/process.h"
#include "ui/builders.h"
#include "ui/controls/context_menu.h"
#include "ui/controls/context_menu_popup.h"
#include "ui/controls/glyph.h"
#include "ui/controls/image.h"
#include "ui/palette.h"
#include "ui/style.h"
#include "util/string_utils.h"
#include "wayland/wayland_seat.h"
#include "xdg-shell-client-protocol.h"

#include <algorithm>
#include <cassert>
#include <cctype>
#include <chrono>
#include <cmath>
#include <functional>
#include <linux/input-event-codes.h>
#include <memory>
#include <optional>
#include <unordered_map>
#include <unordered_set>
#include <wayland-client-protocol.h>

namespace {

  constexpr auto kDragHoldDelay = std::chrono::milliseconds(300);
  // Lifts the dragged tile above the rest of the strip while it follows the pointer.
  constexpr std::int32_t kDragTileZIndex = 200;
  constexpr float kLiftedScale = 1.15F;
  constexpr auto kNewWorkspaceHold = std::chrono::milliseconds(1000);
  constexpr auto kMoveSettles = std::chrono::milliseconds(500);

  // Integer centering; optional odd spare pixel on the end side (right/bottom).
  float centeredOffset(float extent, float content, float inset = 0.0F, bool oddSpareOnEnd = true) {
    const float inner = std::max(0.0F, extent - inset * 2.0F);
    const int innerPx = static_cast<int>(std::lround(inner));
    const int contentPx = static_cast<int>(std::lround(content));
    const int spare = std::max(0, innerPx - contentPx);
    const int start = oddSpareOnEnd ? (spare / 2) : (spare / 2 + (spare % 2));
    return inset + static_cast<float>(start);
  }

  struct ExternalBadgePosition {
    float left = 0.0F;
    float top = 0.0F;
  };

  float externalBadgeMainStartInset(WorkspaceLabelPlacement placement, float badgeMain) {
    if (placement == WorkspaceLabelPlacement::Corner) {
      return badgeMain * 0.2F;
    }
    if (placement == WorkspaceLabelPlacement::Centered) {
      return badgeMain * 0.4F;
    }
    return 0.0F;
  }

  ExternalBadgePosition externalBadgePosition(
      WorkspaceLabelPlacement placement, bool vertical, float groupWidth, float groupHeight, float badgeWidth,
      float badgeHeight, float outlineInset
  ) {
    if (placement == WorkspaceLabelPlacement::Corner) {
      if (vertical) {
        return {centeredOffset(groupWidth, badgeWidth, outlineInset, false), std::round(outlineInset)};
      }
      return {std::round(badgeWidth * -0.2F), 0.0F};
    }
    if (vertical) {
      return {centeredOffset(groupWidth, badgeWidth, outlineInset, false), std::round(outlineInset)};
    }
    return {std::round(-badgeWidth * 0.4F), centeredOffset(groupHeight, badgeHeight, outlineInset, false)};
  }

  float fitBadgeFontSize(
      Renderer& renderer, std::string_view label, float maxWidth, float maxHeight, float baseFontSize, float scale,
      const TextFont& font
  ) {
    float fontSize = baseFontSize;
    // Never floor above the requested base: a custom size below 8px must still render at that
    // size, otherwise the text comes out larger than the disc measured for it and overflows.
    const float minFontSize = std::min(baseFontSize, std::round(8.0F * scale));
    const float maxTextWidth = maxWidth * 0.82F;
    const float maxTextHeight = maxHeight * 0.82F;
    while (fontSize >= minFontSize) {
      const auto metrics = renderer.measureText(label, fontSize, font);
      const float textWidth = std::max(0.0F, metrics.right - metrics.left);
      const float textHeight = std::max(0.0F, metrics.bottom - metrics.top);
      if (textWidth <= maxTextWidth && textHeight <= maxTextHeight) {
        return fontSize;
      }
      fontSize -= 1.0F;
    }
    return minFontSize;
  }

  struct WorkspaceDiscSize {
    float width = 0.0F;
    float height = 0.0F;
  };

  WorkspaceDiscSize measureWorkspaceDiscSize(
      Renderer& renderer, std::string_view label, float fontSize, float minHeight, float scale, const TextFont& font
  ) {
    const auto metrics = renderer.measureText(label, fontSize, font);
    const float textW = std::max(0.0F, metrics.right - metrics.left);
    const float pad = Style::spaceXs * scale;
    WorkspaceDiscSize size{};
    size.height = minHeight;
    size.width = std::round(std::max(minHeight, textW + pad * 2.0F));
    return size;
  }

  // Sizes a workspace badge disc for an explicit font size: the disc grows with the text so the
  // label actually renders at (close to) that size instead of being shrunk back to a fixed height.
  // Height is floored at minHeight and capped at capHeight (the space the bar can give the badge);
  // when the request exceeds the cap, fitBadgeFontSize later trims the text to what fits. The 1/0.82
  // factors mirror that fit margin so the full size is returned whenever it fits.
  WorkspaceDiscSize customBadgeDiscSize(
      Renderer& renderer, std::string_view label, float fontSize, float minHeight, float capHeight, float scale,
      const TextFont& font
  ) {
    const auto metrics = renderer.measureText(label, fontSize, font);
    const float textW = std::max(0.0F, metrics.right - metrics.left);
    const float textH = std::max(0.0F, metrics.bottom - metrics.top);
    const float pad = Style::spaceXs * scale;
    const float wantedHeight = textH / 0.82F + pad;
    const float cap = capHeight > 0.0F ? capHeight : wantedHeight;
    WorkspaceDiscSize size{};
    size.height = std::round(std::min(cap, std::max(minHeight, wantedHeight)));
    size.width = std::round(std::max(size.height, textW / 0.82F + pad));
    return size;
  }

  WorkspaceDiscSize clampWorkspaceDiscToCrossLimit(WorkspaceDiscSize disc, float maxCross) {
    if (maxCross <= 0.0F) {
      return disc;
    }
    const float limit = std::floor(maxCross);
    disc.width = std::min(disc.width, limit);
    disc.height = std::min(disc.height, limit);
    return disc;
  }

  std::uintptr_t taskHandleKey(const ToplevelInfo& window) {
    if (window.handle != nullptr) {
      return reinterpret_cast<std::uintptr_t>(window.handle);
    }
    if (window.extHandle != nullptr) {
      return reinterpret_cast<std::uintptr_t>(window.extHandle);
    }
    if (!window.identifier.empty()) {
      const std::uintptr_t key = static_cast<std::uintptr_t>(std::hash<std::string>{}(window.identifier));
      return key == 0 ? 1 : key;
    }
    if (!window.appId.empty() || !window.title.empty()) {
      const std::uintptr_t key =
          static_cast<std::uintptr_t>(std::hash<std::string>{}(window.appId + "\n" + window.title));
      return key == 0 ? 1 : key;
    }
    return 0;
  }

  bool isOrphanAppIdentity(
      const std::string& appId, const std::string& appIdLower, const std::string& idLower,
      const std::string& startupWmClassLower, const std::string& nameLower
  ) {
    return appId.empty() && appIdLower.empty() && idLower.empty() && startupWmClassLower.empty() && nameLower.empty();
  }

  std::uintptr_t syntheticAssignmentHandleKey(const WorkspaceWindowAssignment& assignment, std::size_t index) {
    const std::string seed = assignment.windowId.empty()
        ? assignment.workspaceKey + "\n" + assignment.appId + "\n" + assignment.title + "\n" + std::to_string(index)
        : assignment.windowId;
    std::uintptr_t value = static_cast<std::uintptr_t>(std::hash<std::string>{}(seed));
    if (value == 0) {
      value = static_cast<std::uintptr_t>(index + 1);
    }
    return value;
  }

  float barCapsuleThicknessFor(const ConfigService& config, std::string_view barName) {
    for (const auto& bar : config.config().bars) {
      if (bar.name == barName) {
        return bar.capsuleThickness;
      }
    }
    return 0.76F;
  }

  float taskbarShellCross(float barCross, bool barCapsuleEnabled, float capsuleThickness) {
    if (!barCapsuleEnabled || barCross <= 0.0F) {
      return barCross;
    }
    return std::max(1.0F, std::round(barCross * capsuleThickness));
  }

  // Inner cross budget for workspace group capsules nested inside a bar widget capsule.
  float taskbarGroupedCrossBudget(
      float shellCross, bool barCapsuleEnabled, bool workspaceGroupCapsule, float barCapsuleBorderWidth, float scale
  ) {
    if (!barCapsuleEnabled || !workspaceGroupCapsule || shellCross <= 0.0F) {
      return shellCross;
    }
    const float outerBorder = barCapsuleBorderWidth * scale;
    const float innerBorder = Style::borderWidth * scale;
    const float nestGap = std::round(std::max(1.0F, Style::spaceXs * 0.25F * scale));
    return std::max(0.0F, shellCross - 2.0F * (outerBorder + innerBorder + nestGap));
  }

  constexpr std::int32_t kForceCloseEntry = -6;

  // The ones there are now, for windows dragged from one to another.
  std::vector<TaskbarWidget*>& taskbars() {
    static std::vector<TaskbarWidget*> all;
    return all;
  }

  // Windows that were asked to close, per program. Kept outside the widget: it is rebuilt often,
  // and every bar has one.
  struct CloseAttempt {
    std::vector<std::string> windowIds;
    std::chrono::steady_clock::time_point at;
  };
  std::unordered_map<std::string, CloseAttempt>& closeAttempts() {
    static std::unordered_map<std::string, CloseAttempt> attempts;
    return attempts;
  }
  // Sooner than this, a program may still be closing; later, the earlier try was about something else.
  constexpr std::chrono::milliseconds kCloseNoticed{1000};
  constexpr std::chrono::minutes kCloseForgotten{5};

  // Context menu entry that renames a tile; the other ids are listed in openTaskContextMenu().
  constexpr std::int32_t kRenameEntry = -5;

} // namespace

TaskbarWidget::TaskbarWidget(
    CompositorPlatform& platform, ConfigService& config, wl_output* output, TaskbarWidgetOptions options,
    TaskbarWidgetContext context
)
    : m_platform(platform), m_configService(config), m_output(output), m_configOptions(std::move(options)),
      m_showAllOutputs(m_configOptions.showAllOutputs),
      m_workspaceGroupActiveBorder(m_configOptions.workspaceGroupActiveBorderColor),
      m_workspaceGroupInactiveBorder(m_configOptions.workspaceGroupInactiveBorderColor),
      m_focusedOutputOnly(m_configOptions.focusedOutputOnly), m_minimal(m_configOptions.minimal),
      m_showActiveIndicator(m_configOptions.showActiveIndicator),
      m_activeIndicatorColor(m_configOptions.activeIndicatorColor), m_activeOpacity(m_configOptions.activeOpacity),
      m_inactiveOpacity(m_configOptions.inactiveOpacity), m_pinnedOpacity(m_configOptions.pinnedOpacity),
      m_focusedColor(m_configOptions.focusedColor), m_occupiedColor(m_configOptions.occupiedColor),
      m_emptyColor(m_configOptions.emptyColor), m_urgentColor(m_configOptions.urgentColor),
      m_windowTitleMaxWidth(static_cast<float>(m_configOptions.windowTitleMaxWidth)),
      m_taskbarMaxWidth(static_cast<float>(m_configOptions.taskbarMaxWidth)),
      m_barPosition(std::move(context.barPosition)), m_barName(std::move(context.barName)),
      m_widgetName(std::move(context.widgetName)) {
  for (const BarConfig& bar : m_configService.config().bars) {
    if (bar.name == m_barName) {
      m_ink = bar.ink();
      if (bar.background.role != ColorRole::Surface
          && m_configOptions.workspaceGroupStyle == WorkspaceGroupStyle::Tile) {
        // A shade of the bar's own colour; the theme's greys look like dirt on it.
        m_workspaceGroupActiveBorder =
            m_ink.has_value() ? fixedColorSpec(*m_ink) : colorSpecFromRole(ColorRole::OnSurface);
        m_workspaceGroupActiveBorder.alpha = 0.16F;
      }
    }
  }
  if (m_ink.has_value()) {
    const ColorSpec ink = fixedColorSpec(*m_ink);
    const auto soft = [&ink](float alpha) {
      ColorSpec spec = ink;
      spec.alpha = alpha;
      return spec;
    };
    m_activeIndicatorColor = ink;
    if (m_minimal) { // labels without a disc of their own behind them
      m_focusedColor = ink;
      m_occupiedColor = soft(0.72F);
      m_emptyColor = soft(0.72F);
    }
  }
  if (!m_configOptions.titlePattern.empty()) {
    try {
      m_titlePattern.emplace(m_configOptions.titlePattern, std::regex::ECMAScript | std::regex::optimize);
    } catch (const std::regex_error&) {
      m_titlePattern.reset(); // not a valid expression: titles are shown as they are
    }
  }
  syncWorkspaceGroupingCapability();
  buildDesktopIconIndex();
}

void TaskbarWidget::syncWorkspaceGroupingCapability() {
  const bool supported = m_platform.supportsTaskbarWorkspaceGrouping();
  const bool groupByWorkspace = supported && m_configOptions.groupByWorkspace;
  const bool onlyActiveWorkspace = supported && m_configOptions.onlyActiveWorkspace;
  const bool showWorkspaceLabel = !supported || m_configOptions.showWorkspaceLabel;
  const bool hideEmptyWorkspaces = supported && m_configOptions.hideEmptyWorkspaces;
  const bool workspaceGroupCapsule = !supported || m_configOptions.workspaceGroupCapsule;
  const bool groupSingleIconPerApp = supported && m_configOptions.groupSingleIconPerApp;
  const auto workspaceGroupContent = supported ? m_configOptions.workspaceGroupContent : WorkspaceGroupContent::Icons;
  const auto inactiveGroupContent = supported ? m_configOptions.inactiveGroupContent : WorkspaceGroupContent::Icons;
  const bool showWindowTitle =
      m_configOptions.showWindowTitle && m_barPosition != "left" && m_barPosition != "right" && !groupByWorkspace;

  const bool changed = groupByWorkspace != m_groupByWorkspace
      || onlyActiveWorkspace != m_onlyActiveWorkspace
      || showWorkspaceLabel != m_showWorkspaceLabel
      || m_workspaceLabelPlacement != m_configOptions.workspaceLabelPlacement
      || hideEmptyWorkspaces != m_hideEmptyWorkspaces
      || workspaceGroupCapsule != m_workspaceGroupCapsule
      || groupSingleIconPerApp != m_groupSingleIconPerApp
      || workspaceGroupContent != m_workspaceGroupContent
      || inactiveGroupContent != m_inactiveGroupContent
      || showWindowTitle != m_showWindowTitle;

  m_groupByWorkspace = groupByWorkspace;
  m_onlyActiveWorkspace = onlyActiveWorkspace;
  m_showWorkspaceLabel = showWorkspaceLabel;
  m_workspaceLabelPlacement = supported ? m_configOptions.workspaceLabelPlacement : WorkspaceLabelPlacement::Corner;
  m_hideEmptyWorkspaces = hideEmptyWorkspaces;
  m_workspaceGroupCapsule = workspaceGroupCapsule;
  m_groupSingleIconPerApp = groupSingleIconPerApp;
  m_workspaceGroupContent = workspaceGroupContent;
  m_inactiveGroupContent = inactiveGroupContent;
  m_showWindowTitle = showWindowTitle;

  if (changed) {
    m_rebuildPending = true;
    if (root() != nullptr) {
      root()->markLayoutDirty();
    }
  }
}

TaskbarWidget::~TaskbarWidget() {
  m_aliveGuard.reset();
  std::erase(taskbars(), this);
  if (m_windowDrag.host != nullptr) {
    m_windowDrag.host->leaveAsGuest();
  }
  for (TaskbarWidget* other : taskbars()) {
    if (other->m_windowDrag.host == this) {
      other->m_windowDrag.host = nullptr;
    }
  }
}

bool TaskbarWidget::taskInWorkspaceGroup(const TaskModel& task, const WorkspaceModel& ws) {
  if (task.workspaceKey.empty()) {
    return false;
  }
  if (task.workspaceKey == ws.key) {
    return true;
  }
  if (!ws.workspace.id.empty() && task.workspaceKey == ws.workspace.id) {
    return true;
  }
  return !ws.workspace.name.empty() && task.workspaceKey == ws.workspace.name;
}

const TaskbarWidget::TaskModel*
TaskbarWidget::resolveTask(const std::vector<TaskModel>& tasks, TaskRef ref, std::uint64_t currentGeneration) {
  if (ref.generation != currentGeneration || ref.index >= tasks.size()) {
    return nullptr;
  }
  return &tasks[ref.index];
}

std::string_view TaskbarWidget::workspaceBindingWindowId(const TaskModel& task) {
  return !task.exactWindowId.empty() ? std::string_view(task.exactWindowId) : std::string_view(task.workspaceWindowId);
}

ToplevelInfo TaskbarWidget::toplevelInfoForTask(const TaskModel& task) {
  return ToplevelInfo{
      .title = task.title,
      .appId = task.appId,
      .identifier = !task.exactWindowId.empty() ? task.exactWindowId : task.workspaceWindowId,
      .handle = !task.exactWindowId.empty() ? nullptr : task.firstHandle,
      .exactIdentity = !task.exactWindowId.empty(),
      .minimizeState = task.minimizeState,
  };
}

bool TaskbarWidget::allWindowsMinimized(const TaskModel& task) {
  return task.running && task.instanceCount > 0 && task.minimizedCount == task.instanceCount;
}

std::string TaskbarWidget::taskTooltip(const TaskModel& task, std::size_t minimizedCount, std::size_t windowCount) {
  std::string text = displayTitle(task);
  if (minimizedCount > 0) {
    if (!text.empty()) {
      text += '\n';
    }
    text +=
        windowCount == 1 ? i18n::tr("common.minimized") : i18n::tr("common.minimized-count", "count", minimizedCount);
  }
  return text;
}

void TaskbarWidget::activateTaskModel(const TaskModel& task, bool primaryClick) {
  if (task.firstHandle != nullptr
      || !task.workspaceWindowId.empty()
      || (compositors::isKde() && (!task.title.empty() || !task.appId.empty()))) {
    const auto window = toplevelInfoForTask(task);
    if (primaryClick) {
      m_platform.activateOrMinimizeToplevelInfo(window);
    } else {
      m_platform.activateToplevelInfo(window);
    }
    return;
  }
  if (!task.workspaceKey.empty()) {
    for (const auto& workspace : m_workspaces) {
      if (taskInWorkspaceGroup(task, workspace)) {
        m_platform.activateWorkspace(workspaceHostOutput(workspace), workspace.workspace);
        return;
      }
    }
  }
}

void TaskbarWidget::closeTaskModel(const TaskModel& task) {
  if (task.firstHandle != nullptr || !task.exactWindowId.empty()) {
    m_platform.closeToplevelInfo(
        ToplevelInfo{
            .identifier = !task.exactWindowId.empty() ? task.exactWindowId : task.workspaceWindowId,
            .handle = !task.exactWindowId.empty() ? nullptr : task.firstHandle,
            .exactIdentity = !task.exactWindowId.empty(),
        }
    );
    return;
  }
  if (compositors::isKde() && (!task.title.empty() || !task.appId.empty() || !task.workspaceWindowId.empty())) {
    ToplevelInfo info{};
    info.title = task.title;
    info.appId = task.appId;
    info.identifier = task.workspaceWindowId;
    m_platform.closeToplevelInfo(info);
  }
}

const std::vector<std::string>& TaskbarWidget::pinnedConfigIds() const noexcept { return m_configOptions.pinned; }

bool TaskbarWidget::reorderEnabled() const {
  if (m_groupByWorkspace || m_widgetName.empty()) {
    return false;
  }
  return pinnedConfigIds().size() >= 2;
}

float TaskbarWidget::pointerMainOnStrip(const InputArea& area, float localX, float localY) const {
  return m_vertical ? area.y() + localY : area.x() + localX;
}

std::size_t TaskbarWidget::computeDragTargetIndex() const {
  // Snapshotted at drag start so the target keeps referring to the list the drag began against,
  // even if the pin list changes underneath.
  const std::size_t pinnedCount = m_drag.pinnedCount;
  if (m_tilePitchMain <= 0.0F || pinnedCount == 0) {
    return m_drag.sourceIndex;
  }
  const float slots = (m_drag.currentMain - m_drag.startMain) / m_tilePitchMain;
  const auto shifted =
      static_cast<std::ptrdiff_t>(m_drag.sourceIndex) + static_cast<std::ptrdiff_t>(std::lround(slots));
  return static_cast<std::size_t>(std::clamp<std::ptrdiff_t>(shifted, 0, static_cast<std::ptrdiff_t>(pinnedCount) - 1));
}

bool TaskbarWidget::commitDragReorder() {
  if (m_widgetName.empty() || m_drag.sourceIndex == m_drag.targetIndex) {
    return false;
  }
  std::vector<std::string> pinned = pinnedConfigIds();
  if (m_drag.sourceIndex >= pinned.size() || m_drag.targetIndex >= pinned.size()) {
    return false;
  }

  std::string moved = std::move(pinned[m_drag.sourceIndex]);
  pinned.erase(pinned.begin() + static_cast<std::ptrdiff_t>(m_drag.sourceIndex));
  pinned.insert(pinned.begin() + static_cast<std::ptrdiff_t>(m_drag.targetIndex), std::move(moved));

  // Writing config rebuilds the taskbar, which can destroy the InputArea whose handler we are
  // inside; defer so the write happens after this event finishes dispatching.
  ConfigService* config = &m_configService;
  DeferredCall::callLater([config, widgetName = m_widgetName, pinned = std::move(pinned)] mutable {
    config->setOverride({"widget", widgetName, "pinned"}, std::move(pinned));
  });
  return true;
}

void TaskbarWidget::requestDragLayout() {
  if (Node* container = root(); container != nullptr) {
    container->markLayoutDirty();
  }
  // Only requestUpdate() marks the surface as needing a layout pass; requestRedraw() would paint
  // the scene again without ever running doLayout(), leaving the drag visuals stale.
  requestUpdate();
}

void TaskbarWidget::beginDrag() {
  if (m_drag.area == nullptr) {
    return;
  }
  m_drag.active = true;
  // Capture the resting position before leaving the flow: afterwards Flex closes the gap and the
  // neighbours move, but this node keeps whatever position we give it.
  m_drag.restMain = m_vertical ? m_drag.area->y() : m_drag.area->x();
  m_drag.restCross = m_vertical ? m_drag.area->x() : m_drag.area->y();
  m_drag.pinnedCount = pinnedConfigIds().size();
  // The press that started this gesture has already shown the tile's tooltip; it would hang over
  // the strip for the whole drag.
  TooltipManager::instance().onHoverChange(nullptr, static_cast<zwlr_layer_surface_v1*>(nullptr), nullptr);
  requestDragLayout();
}

void TaskbarWidget::updateDragTarget() {
  const std::size_t targetIndex = computeDragTargetIndex();
  if (targetIndex != m_drag.targetIndex) {
    m_drag.targetIndex = targetIndex;
    requestDragLayout();
  }
}

void TaskbarWidget::moveDragTile() {
  if (m_drag.area == nullptr || !m_drag.active) {
    return;
  }
  // Slot i sits at restMain + (i - sourceIndex) * pitch, so clamping travel to the first and last
  // slots keeps the tile from wandering somewhere it could never be dropped.
  const auto source = static_cast<std::ptrdiff_t>(m_drag.sourceIndex);
  const auto last = static_cast<std::ptrdiff_t>(m_drag.pinnedCount) - 1;
  const float minMain = m_drag.restMain - static_cast<float>(source) * m_tilePitchMain;
  const float maxMain = m_drag.restMain + static_cast<float>(last - source) * m_tilePitchMain;
  const float travelled = m_drag.restMain + (m_drag.currentMain - m_drag.startMain);
  const float main = (last > 0) ? std::clamp(travelled, minMain, maxMain) : travelled;
  if (m_vertical) {
    m_drag.area->setPosition(m_drag.restCross, main);
  } else {
    m_drag.area->setPosition(main, m_drag.restCross);
  }
  requestRedraw();
}

void TaskbarWidget::endDrag(bool commit) {
  m_drag.holdTimer.stop();
  const bool wasActive = m_drag.active;
  if (wasActive || m_drag.armed) {
    // A consumed gesture must not also activate or launch the app on release.
    m_suppressTileClick = true;
  }
  const bool reordered = wasActive && commit && commitDragReorder();
  if (reordered && m_drag.area != nullptr && m_dragSpacer != nullptr) {
    // Park the tile in the gap so the strip looks settled while the deferred write lands.
    m_drag.area->setPosition(m_dragSpacer->x(), m_dragSpacer->y());
  }
  // m_dragFloatTile and m_dragSpacer deliberately survive this reset: applyDragLayout() restores
  // the tile and drops the spacer on the next layout pass, whichever path ended the gesture.
  m_drag = {};
  if (!wasActive) {
    return;
  }
  if (!reordered) {
    requestDragLayout();
    return;
  }
  // Restoring now would put the tile back in the pre-write order for a frame, so it visibly jumps
  // to an edge before the reordered strip appears. Deferred calls run FIFO, so this lands after
  // the write (which normally destroys this widget outright, because a `widget.*` config change
  // reloads the bar). It therefore only runs when the write failed or changed nothing.
  m_dragParked = true;
  DeferredCall::callLater([this, alive = std::weak_ptr<void>(m_aliveGuard)] {
    if (alive.expired()) {
      return;
    }
    m_dragParked = false;
    requestDragLayout();
  });
}

void TaskbarWidget::applyDragLayout() {
  if (m_taskStrip == nullptr) {
    return;
  }
  if (m_dragParked) {
    // A committed drop is holding its tile in the target gap until the write lands.
    return;
  }
  InputArea* const floatTile = (m_drag.active && m_drag.area != nullptr) ? m_drag.area : nullptr;
  if (m_dragFloatTile != nullptr && m_dragFloatTile != floatTile) {
    m_dragFloatTile->setZIndex(0);
    m_dragFloatTile->setParticipatesInLayout(true);
    m_dragFloatTile = nullptr;
  }
  if (floatTile == nullptr) {
    if (m_dragSpacer != nullptr) {
      m_taskStrip->removeChild(m_dragSpacer);
      m_dragSpacer = nullptr;
    }
    return;
  }

  m_dragFloatTile = floatTile;
  floatTile->setParticipatesInLayout(false);
  floatTile->setZIndex(kDragTileZIndex);
  // The dragged tile is still a child at sourceIndex, just outside the flow, so a target past the
  // source needs the gap one slot further along.
  const std::size_t insertAt = m_drag.targetIndex > m_drag.sourceIndex ? m_drag.targetIndex + 1 : m_drag.targetIndex;
  if (m_dragSpacer == nullptr) {
    // The fill is not redundant: a Box copies RectNode's default style, whose fill is opaque black,
    // and only resolves a ColorSpec once one is set. Setting it also resolves the zero-width border.
    m_taskStrip->insertChildAt(
        insertAt,
        ui::box({
            .out = &m_dragSpacer,
            .fill = clearColorSpec(),
            .width = floatTile->width(),
            .height = floatTile->height(),
            .configure = [](Box& box) { box.setHitTestVisible(false); },
        })
    );
    return;
  }
  // Re-seating the spacer dirties the strip, so only move it when the slot actually changed.
  const auto& children = m_taskStrip->children();
  const auto it = std::ranges::find_if(children, [this](const auto& child) { return child.get() == m_dragSpacer; });
  if (it != children.end() && static_cast<std::size_t>(std::distance(children.begin(), it)) != insertAt) {
    m_taskStrip->insertChildAt(insertAt, m_taskStrip->removeChild(m_dragSpacer));
  }
}

void TaskbarWidget::pressWindowDrag(InputArea& area, std::string windowId) {
  if (windowDragLive()) {
    return;
  }
  m_windowDrag = {};
  m_windowDrag.phase = WindowDrag::Phase::Pressed;
  m_windowDrag.area = &area;
  m_windowDrag.windowId = std::move(windowId);
  m_windowDrag.press = pointerOnBar();
}

// On the surface, not on the tile: the tile moves along, and so would everything measured from it.
TaskbarWidget::BarPoint TaskbarWidget::pointerOnBar() const noexcept {
  const auto x = static_cast<float>(m_platform.lastPointerX());
  const auto y = static_cast<float>(m_platform.lastPointerY());
  return m_vertical ? BarPoint{.main = y, .cross = x} : BarPoint{.main = x, .cross = y};
}

void TaskbarWidget::moveWindowDrag(InputArea& area) {
  if (m_windowDrag.area != &area
      || (m_windowDrag.phase != WindowDrag::Phase::Pressed && m_windowDrag.phase != WindowDrag::Phase::Moving)) {
    return;
  }
  const BarPoint pointer = pointerOnBar();
  const float travelled = pointer.main - m_windowDrag.press.main;
  const float strayed = std::abs(pointer.cross - m_windowDrag.press.cross);
  if (m_windowDrag.phase == WindowDrag::Phase::Pressed
      && (std::max(std::abs(travelled), strayed) < Style::dragStartThreshold * m_contentScale || !beginWindowDrag())) {
    return;
  }
  // The middle of the tile counts, wherever it was grabbed.
  // It stays within the strip: past its ends there is nowhere to go, and nothing to see it on.
  const taskbar_window_drag::Strip& strip = m_windowDrag.strip;
  const float half = (movesWorkspace() ? strip.groups[strip.sourceGroup].size : strip.tileSize) * 0.5F;
  const float start = strip.groups.front().main + half;
  const float end = strip.groups.back().main + strip.groups.back().size - half;
  m_windowDrag.pointer = std::clamp(m_windowDrag.restMiddle + travelled, start, std::max(start, end));
  m_windowDrag.away = strayed > 2.5F * (m_vertical ? area.width() : area.height());
  if (!movesWorkspace()) {
    visitOtherTaskbars();
  }
  aimWindowDrag();
  showWindowDrag();
  requestRedraw();
}

std::optional<TaskbarWidget::ScreenPoint> TaskbarWidget::pointerOnScreens() const {
  const auto origin = m_surfaceOriginCallback ? m_surfaceOriginCallback() : std::nullopt;
  if (!origin.has_value()) {
    return std::nullopt;
  }
  // While a button is held the pointer stays with this surface, also beyond its edges and on
  // other outputs.
  return ScreenPoint{
      .x = origin->first + static_cast<float>(m_platform.lastPointerX()),
      .y = origin->second + static_cast<float>(m_platform.lastPointerY())
  };
}

bool TaskbarWidget::takesGuestAt(ScreenPoint point) const {
  const auto origin = m_surfaceOriginCallback ? m_surfaceOriginCallback() : std::nullopt;
  const auto* output = m_platform.findOutputByWl(m_output);
  if (!m_groupByWorkspace
      || m_windowDragGroups.empty()
      || root() == nullptr
      || !origin.has_value()
      || output == nullptr
      || m_windowDrag.phase == WindowDrag::Phase::Landing) {
    return false;
  }
  const float outputX = point.x - static_cast<float>(output->logicalX);
  const float outputY = point.y - static_cast<float>(output->logicalY);
  if (outputX < 0.0F
      || outputY < 0.0F
      || outputX >= static_cast<float>(output->effectiveLogicalWidth())
      || outputY >= static_cast<float>(output->effectiveLogicalHeight())) {
    return false;
  }
  float x = 0.0F;
  float y = 0.0F;
  Node::absolutePosition(m_taskStrip, x, y);
  const float middle = m_vertical ? origin->first + x + (m_taskStrip->width() * 0.5F)
                                  : origin->second + y + (m_taskStrip->height() * 0.5F);
  return std::abs((m_vertical ? point.x : point.y) - middle) <= 2.5F * m_tileSize;
}

void TaskbarWidget::visitOtherTaskbars() {
  const auto point = pointerOnScreens();
  TaskbarWidget* host = nullptr;
  if (m_windowDrag.away && point.has_value()) {
    const auto found = std::ranges::find_if(taskbars(), [&](const TaskbarWidget* other) {
      return other != this && other->takesGuestAt(*point);
    });
    host = found != taskbars().end() ? *found : nullptr;
  }
  if (host != m_windowDrag.host) {
    if (m_windowDrag.host != nullptr) {
      m_windowDrag.host->leaveAsGuest();
    }
    m_windowDrag.host = host;
    if (host != nullptr) {
      host->enterAsGuest(m_windowDrag.windowId);
    }
  }
  if (host != nullptr) {
    host->moveGuest(*point);
  }
  // Off its bar the icon is a surface of its own; the tile waits, unseen.
  m_windowDrag.area->setOpacity(m_windowDrag.away ? 0.0F : 1.0F);
  if (m_windowDrag.away && point.has_value()) {
    showDragIcon(*point);
  } else if (m_dragIcon != nullptr) {
    m_dragIcon->hide();
  }
}

void TaskbarWidget::showDragIcon(ScreenPoint point) {
  if (m_dragIcon == nullptr) {
    RenderContext* renderContext = PanelManager::instance().renderContext();
    const auto tile = std::ranges::find(m_taskTiles, m_windowDrag.area, &TaskTile::area);
    if (renderContext == nullptr || tile == m_taskTiles.end() || tile->taskIndex >= m_tasks.size()) {
      return;
    }
    const TaskModel& task = m_tasks[tile->taskIndex];
    m_dragIcon = std::make_unique<DragIconSurface>(
        m_platform.wayland(), *renderContext, m_tileSize * kLiftedScale,
        [this, icon = task.icon, pixels = task.iconPixels](Renderer& renderer, Image& image, float size) {
          setIconSource(renderer, image, icon, pixels, size);
        }
    );
  }
  for (const WaylandOutput& output : m_platform.outputs()) {
    const float x = point.x - static_cast<float>(output.logicalX);
    const float y = point.y - static_cast<float>(output.logicalY);
    if (x >= 0.0F
        && y >= 0.0F
        && x < static_cast<float>(output.effectiveLogicalWidth())
        && y < static_cast<float>(output.effectiveLogicalHeight())) {
      m_dragIcon->moveTo(output.output, x, y);
      return;
    }
  }
}

void TaskbarWidget::enterAsGuest(const std::string& windowId) {
  m_windowDrag = {};
  m_windowDrag.guest = true;
  m_windowDrag.windowId = windowId;
  (void)beginWindowDrag();
}

void TaskbarWidget::moveGuest(ScreenPoint point) {
  const auto origin = m_surfaceOriginCallback ? m_surfaceOriginCallback() : std::nullopt;
  if (m_windowDrag.phase != WindowDrag::Phase::Moving || !origin.has_value()) {
    return;
  }
  float x = 0.0F;
  float y = 0.0F;
  Node::absolutePosition(m_taskStrip, x, y);
  m_windowDrag.pointer = m_vertical ? point.y - origin->second - y : point.x - origin->first - x;
  aimWindowDrag();
  showWindowDrag();
  requestRedraw();
}

void TaskbarWidget::leaveAsGuest() {
  if (!m_windowDrag.guest || m_windowDrag.phase != WindowDrag::Phase::Moving) {
    return;
  }
  holdWindowDragEdge(std::nullopt);
  setWindowDrop(windowDragHome());
  m_windowDrag.phase = WindowDrag::Phase::Landing;
  finishWindowDragSoon();
}

void TaskbarWidget::dropGuest() {
  if (!m_windowDrag.guest || m_windowDrag.phase != WindowDrag::Phase::Moving) {
    return;
  }
  holdWindowDragEdge(std::nullopt);
  m_windowDrag.phase = WindowDrag::Phase::Landing;
  commitWindowMove(m_windowDrag.drop);
  finishWindowDragSoon();
}

void TaskbarWidget::finishWindowDragSoon() {
  if (m_animations == nullptr) {
    finishWindowDrag();
    return;
  }
  m_animations->cancelForOwner(m_activeTile);
  m_animations->animate(
      0.0F, 1.0F, Style::animFast, Easing::Linear, [this](float) { requestRedraw(); }, [this] { finishWindowDrag(); },
      m_activeTile
  );
  requestFrameTick();
}

std::optional<TaskbarWidget::ScreenPoint> TaskbarWidget::slotOnScreens() const {
  const auto origin = m_surfaceOriginCallback ? m_surfaceOriginCallback() : std::nullopt;
  if (!origin.has_value() || m_windowDrag.target.slotSize <= 0.0F) {
    return std::nullopt;
  }
  float x = 0.0F;
  float y = 0.0F;
  Node::absolutePosition(m_taskStrip, x, y);
  const float main = m_windowDrag.target.slotMain + (m_windowDrag.target.slotSize * 0.5F);
  return m_vertical
      ? ScreenPoint{.x = origin->first + x + (m_taskStrip->width() * 0.5F), .y = origin->second + y + main}
      : ScreenPoint{.x = origin->first + x + main, .y = origin->second + y + (m_taskStrip->height() * 0.5F)};
}

bool TaskbarWidget::beginWindowDrag() {
  namespace drag = taskbar_window_drag;
  drag::Strip strip;
  bool found = false;
  for (const WindowDragGroup& group : m_windowDragGroups) {
    const float size = mainSizeOf(*group.node);
    drag::Group item{
        .main = mainOf(*group.node),
        .size = size,
        .labelMiddle =
            group.label != nullptr ? mainOf(*group.label) + (mainSizeOf(*group.label) * 0.5F) : group.endPadding,
        .end = size - group.endPadding,
        .tiles = {},
    };
    for (const auto& [tile, windowId] : group.tiles) {
      if (tile == m_windowDrag.area) {
        strip.sourceGroup = strip.groups.size();
        strip.sourceTile = item.tiles.size();
        found = true;
      }
      item.tiles.push_back({.main = mainOf(*tile), .size = mainSizeOf(*tile)});
    }
    strip.groups.push_back(std::move(item));
  }
  if (movesWorkspace()) {
    for (std::size_t g = 0; g < m_windowDragGroups.size(); ++g) {
      const WindowDragGroup& group = m_windowDragGroups[g];
      if (m_windowDrag.area->parent() != nullptr && m_windowDrag.area->parent() == group.label) {
        strip.sourceGroup = g;
        found = workspaceRange(g, m_windowDrag.first, m_windowDrag.last);
      }
    }
  }
  if (m_windowDrag.guest) {
    strip.sourceGroup = drag::kNowhere;
    found = !m_windowDragGroups.empty();
  }
  if (!found) {
    return false;
  }
  strip.tileSize = m_windowDrag.guest ? m_tileSize : mainSizeOf(*m_windowDrag.area);
  strip.tileGap = Style::spaceXs * m_contentScale;
  strip.groupGap = m_taskStrip->gap();
  const float padding = m_windowDragGroups[m_windowDrag.guest ? 0 : strip.sourceGroup].endPadding;
  strip.newGroupSize = strip.tileSize + (padding * 2.0F);
  strip.edgeReach = padding + (strip.tileSize * 0.2F);
  m_windowDrag.strip = std::move(strip);
  if (!m_windowDrag.guest) {
    const drag::Group& source = m_windowDrag.strip.groups[m_windowDrag.strip.sourceGroup];
    m_windowDrag.restMiddle = movesWorkspace()
        ? source.main + (source.size * 0.5F)
        : source.main + source.tiles[m_windowDrag.strip.sourceTile].main + (m_windowDrag.strip.tileSize * 0.5F);
  }
  m_windowDrag.drop = windowDragHome();
  m_windowDrag.target = movesWorkspace() ? drag::arrangeGroup(m_windowDrag.strip, m_windowDrag.drop.group)
                                         : drag::arrange(m_windowDrag.strip, m_windowDrag.drop);
  m_windowDrag.from = m_windowDrag.target;
  m_windowDrag.shown = m_windowDrag.target;
  m_windowDrag.phase = WindowDrag::Phase::Moving;

  // From here on the drag places these itself; a layout pass of the bar must leave them alone.
  m_taskStrip->setSize(m_taskStrip->width(), m_taskStrip->height());
  for (const WindowDragGroup& group : m_windowDragGroups) {
    for (const auto& child : group.node->children()) {
      child->setParticipatesInLayout(false);
    }
    group.node->setParticipatesInLayout(false);
  }
  if (!m_windowDrag.guest) {
    Flex* const sourceNode = m_windowDragGroups[m_windowDrag.strip.sourceGroup].node;
    sourceNode->setZIndex(1);
    sourceNode->setOpacity(1.0F);
    if (movesWorkspace()) {
      // It passes over the others, so it needs a ground of its own.
      sourceNode->setFill(m_workspaceGroupActiveBorder);
    } else {
      m_windowDrag.area->setZIndex(kDragTileZIndex);
      m_windowDrag.area->setScale(kLiftedScale);
    }
  }
  TooltipManager::instance().onHoverChange(nullptr, static_cast<zwlr_layer_surface_v1*>(nullptr), nullptr);
  return true;
}

taskbar_window_drag::Drop TaskbarWidget::windowDragHome() const {
  if (movesWorkspace()) {
    return {.group = m_windowDrag.strip.sourceGroup, .index = 0, .newGroup = false};
  }
  return taskbar_window_drag::home(m_windowDrag.strip);
}

bool TaskbarWidget::workspaceRange(std::size_t group, std::size_t& first, std::size_t& last) const {
  const auto modelOf = [this](std::size_t g) -> const WorkspaceModel& {
    return m_workspaces[m_windowDragGroups[g].workspaceIndex];
  };
  wl_output* const output = workspaceHostOutput(modelOf(group));
  first = group;
  while (first > 0 && workspaceHostOutput(modelOf(first - 1)) == output) {
    --first;
  }
  std::size_t end = group;
  while (end + 1 < m_windowDragGroups.size() && workspaceHostOutput(modelOf(end + 1)) == output) {
    ++end;
  }
  // The last one is the empty one the compositor keeps there.
  last = end > 0 ? end - 1 : 0;
  return group != end && last > first;
}

void TaskbarWidget::commitWorkspaceMove(std::size_t position) {
  const std::size_t source = m_windowDrag.strip.sourceGroup;
  const std::size_t next = position < source ? position : position + 1;
  if (next >= m_windowDragGroups.size()) {
    return;
  }
  const WorkspaceModel& moved = m_workspaces[m_windowDragGroups[source].workspaceIndex];
  const WorkspaceModel& before = m_workspaces[m_windowDragGroups[next].workspaceIndex];
  m_movesExpectedUntil = std::chrono::steady_clock::now() + kMoveSettles;
  (void)m_platform.moveWorkspace(workspaceHostOutput(moved), moved.workspace, before.workspace);
}

void TaskbarWidget::aimWindowDrag() {
  namespace drag = taskbar_window_drag;
  if (m_windowDrag.away) {
    holdWindowDragEdge(std::nullopt);
    setWindowDrop(
        m_windowDrag.host != nullptr ? drag::Drop{.group = drag::kNowhere, .index = 0, .newGroup = false}
                                     : windowDragHome()
    );
    return;
  }
  if (movesWorkspace()) {
    const std::size_t position =
        drag::aimGroup(m_windowDrag.strip, m_windowDrag.target, m_windowDrag.drop.group, m_windowDrag.pointer);
    setWindowDrop(
        {.group = std::clamp(position, m_windowDrag.first, m_windowDrag.last), .index = 0, .newGroup = false}
    );
    return;
  }
  const drag::Aim aim = drag::aim(m_windowDrag.strip, m_windowDrag.target, m_windowDrag.drop, m_windowDrag.pointer);
  setWindowDrop(aim.drop);
  holdWindowDragEdge(aim.drop.newGroup ? std::nullopt : aim.edge);
}

void TaskbarWidget::setWindowDrop(const taskbar_window_drag::Drop& drop) {
  if (drop == m_windowDrag.drop) {
    return;
  }
  m_windowDrag.drop = drop;
  m_windowDrag.from = m_windowDrag.shown;
  m_windowDrag.target = movesWorkspace() ? taskbar_window_drag::arrangeGroup(m_windowDrag.strip, drop.group)
                                         : taskbar_window_drag::arrange(m_windowDrag.strip, drop);
  // Where there was no room yet, or will be none, it opens and closes in place.
  if (m_windowDrag.from.slotSize <= 0.0F) {
    m_windowDrag.from.slotMain = m_windowDrag.target.slotMain + (m_windowDrag.target.slotSize * 0.5F);
  } else if (m_windowDrag.target.slotSize <= 0.0F) {
    m_windowDrag.target.slotMain = m_windowDrag.from.slotMain + (m_windowDrag.from.slotSize * 0.5F);
  }
  if (m_animations == nullptr) {
    m_windowDrag.shown = m_windowDrag.target;
    return;
  }
  m_animations->cancelForOwner(m_dragSlot);
  m_animations->animate(
      0.0F, 1.0F, Style::animFast, Easing::EaseOutCubic,
      [this](float t) {
        m_windowDrag.shown = taskbar_window_drag::mix(m_windowDrag.from, m_windowDrag.target, t);
        showWindowDrag();
        requestRedraw();
      },
      {}, m_dragSlot
  );
  requestFrameTick();
}

// Held just before a workspace for a while, a window gets a workspace of its own there. Until then
// a line grows in the gap to show that something is coming.
void TaskbarWidget::holdWindowDragEdge(std::optional<std::size_t> edge) {
  if (edge == m_windowDrag.edge) {
    return;
  }
  m_windowDrag.edge = edge;
  m_windowDrag.edgeProgress = 0.0F;
  m_windowDrag.edgeTimer.stop();
  if (m_animations != nullptr) {
    m_animations->cancelForOwner(m_activeTile);
  }
  if (!edge.has_value()) {
    return;
  }
  m_windowDrag.edgeTimer.start(kNewWorkspaceHold, [this, group = *edge] {
    if (m_windowDrag.phase != WindowDrag::Phase::Moving) {
      return;
    }
    holdWindowDragEdge(std::nullopt);
    setWindowDrop({.group = group, .index = 0, .newGroup = true});
  });
  if (m_animations != nullptr) {
    m_animations->animateTimer(
        0.0F, 1.0F, static_cast<float>(kNewWorkspaceHold.count()), Easing::EaseOutCubic,
        [this](float t) {
          m_windowDrag.edgeProgress = t;
          showWindowDrag();
          requestRedraw();
        },
        {}, m_activeTile
    );
    requestFrameTick();
  }
}

void TaskbarWidget::showWindowDrag() {
  if (!windowDragLive() || m_windowDrag.shown.groupMain.size() != m_windowDragGroups.size()) {
    return;
  }
  const auto place = [this](Node& node, float main) {
    if (m_vertical) {
      node.setPosition(node.x(), main);
    } else {
      node.setPosition(main, node.y());
    }
  };
  taskbar_window_drag::Layout shown = m_windowDrag.shown;
  if (movesWorkspace()) {
    const std::size_t source = m_windowDrag.strip.sourceGroup;
    shown.groupMain[source] = m_windowDrag.pointer - (shown.groupSize[source] * 0.5F);
  }
  for (std::size_t g = 0; g < m_windowDragGroups.size(); ++g) {
    const WindowDragGroup& group = m_windowDragGroups[g];
    place(*group.node, shown.groupMain[g]);
    group.node->setFrameSize(
        m_vertical ? group.node->width() : shown.groupSize[g], m_vertical ? shown.groupSize[g] : group.node->height()
    );
    for (std::size_t t = 0; t < group.tiles.size(); ++t) {
      InputArea& tile = *group.tiles[t].first;
      if (&tile == m_windowDrag.area) {
        place(tile, m_windowDrag.pointer - (mainSizeOf(tile) * 0.5F) - shown.groupMain[g]);
      } else {
        place(tile, shown.tileMain[g][t]);
      }
    }
  }

  float rootX = 0.0F;
  float rootY = 0.0F;
  float stripX = 0.0F;
  float stripY = 0.0F;
  Node::absolutePosition(root(), rootX, rootY);
  Node::absolutePosition(m_taskStrip, stripX, stripY);
  const float offset = m_vertical ? stripY - rootY : stripX - rootX;
  if (tileStyle() && m_activeGroup != nullptr && m_activeTile->visible()) {
    const auto active = std::ranges::find(m_windowDragGroups, m_activeGroup, &WindowDragGroup::node);
    if (active != m_windowDragGroups.end()) {
      const auto g = static_cast<std::size_t>(active - m_windowDragGroups.begin());
      TileRect rect = m_tileTarget;
      (m_vertical ? rect.y : rect.x) = offset + shown.groupMain[g];
      (m_vertical ? rect.height : rect.width) = shown.groupSize[g];
      showTileAt(rect);
    }
  }

  // The slot: a soft shape where the window will land, or the line that announces a new workspace.
  const Flex& reference = *m_windowDragGroups[m_windowDrag.guest ? 0 : m_windowDrag.strip.sourceGroup].node;
  const float groupCross = m_vertical ? reference.width() : reference.height();
  const float tileCross = movesWorkspace() ? groupCross : m_tileSize;
  const bool line = m_windowDrag.edge.has_value() && !m_windowDrag.drop.newGroup;
  float main = shown.slotMain;
  float size = shown.slotSize;
  float cross = m_windowDrag.drop.newGroup ? groupCross : tileCross;
  if (line) {
    size = std::max(2.0F, std::round(3.0F * m_contentScale));
    main = shown.groupMain[*m_windowDrag.edge] - ((m_windowDrag.strip.groupGap + size) * 0.5F);
    cross = groupCross * m_windowDrag.edgeProgress;
  }
  const float crossMiddle =
      (m_vertical ? stripX - rootX + reference.x() : stripY - rootY + reference.y()) + (groupCross * 0.5F);
  m_dragSlot->setFill(colorSpecFromRole(
      ColorRole::Primary, line ? m_windowDrag.edgeProgress : (m_windowDrag.drop.newGroup ? 0.28F : 0.16F)
  ));
  const float crossStart = crossMiddle - (cross * 0.5F);
  m_dragSlot->setPosition(m_vertical ? crossStart : offset + main, m_vertical ? offset + main : crossStart);
  m_dragSlot->setSize(m_vertical ? cross : size, m_vertical ? size : cross);
  m_dragSlot->setRadius(resolvedBarCapsuleRadius(std::max(1.0F, std::min(size, cross)), std::max(1.0F, cross)));
  m_dragSlot->setVisible(!(m_windowDrag.away && movesWorkspace()) && size >= 1.0F);
}

void TaskbarWidget::endWindowDrag(bool commit) {
  if (m_windowDrag.phase != WindowDrag::Phase::Moving) {
    if (m_windowDrag.phase == WindowDrag::Phase::Pressed) {
      m_windowDrag = {};
    }
    return;
  }
  m_suppressTileClick = true;
  holdWindowDragEdge(std::nullopt);
  const taskbar_window_drag::Drop home = windowDragHome();
  TaskbarWidget* const host = std::exchange(m_windowDrag.host, nullptr);
  if (host != nullptr && !commit) {
    host->leaveAsGuest();
  }
  if (host != nullptr && commit) {
    m_movesExpectedUntil = std::chrono::steady_clock::now() + kMoveSettles;
    host->dropGuest();
  } else if (!commit || m_windowDrag.away) {
    setWindowDrop(home);
  }
  m_windowDrag.phase = WindowDrag::Phase::Landing;

  const taskbar_window_drag::Drop drop = m_windowDrag.drop;
  if (drop != home && movesWorkspace()) {
    commitWorkspaceMove(drop.group);
  } else if (drop != home) {
    commitWindowMove(drop);
  }

  if (m_windowDrag.away && !movesWorkspace()) {
    // It flies to its place, as long as that is on the output it is on.
    const auto from = pointerOnScreens();
    const auto to = host != nullptr ? host->slotOnScreens() : slotOnScreens();
    const auto* output = m_platform.findOutputByWl(host != nullptr ? host->m_output : m_output);
    const bool same = from.has_value()
        && to.has_value()
        && output != nullptr
        && from->x >= static_cast<float>(output->logicalX)
        && from->y >= static_cast<float>(output->logicalY)
        && from->x < static_cast<float>(output->logicalX + output->effectiveLogicalWidth())
        && from->y < static_cast<float>(output->logicalY + output->effectiveLogicalHeight());
    if (m_animations == nullptr || !same) {
      finishWindowDragSoon();
      return;
    }
    m_animations->cancelForOwner(m_activeTile);
    m_animations->animate(
        0.0F, 1.0F, Style::animFast, Easing::EaseOutCubic,
        [this, start = *from, end = *to](float t) {
          showDragIcon({.x = std::lerp(start.x, end.x, t), .y = std::lerp(start.y, end.y, t)});
          requestRedraw();
        },
        [this] { finishWindowDrag(); }, m_activeTile
    );
    requestFrameTick();
    return;
  }

  if (m_animations == nullptr) {
    finishWindowDrag();
    return;
  }
  const float landing = m_windowDrag.target.slotMain + (m_windowDrag.target.slotSize * 0.5F);
  m_animations->cancelForOwner(m_activeTile);
  m_animations->animate(
      0.0F, 1.0F, Style::animFast, Easing::EaseOutCubic,
      [this, start = m_windowDrag.pointer, landing](float t) {
        m_windowDrag.pointer = std::lerp(start, landing, t);
        if (!movesWorkspace()) {
          m_windowDrag.area->setScale(std::lerp(kLiftedScale, 1.0F, t));
        }
        showWindowDrag();
        requestRedraw();
      },
      [this] { finishWindowDrag(); }, m_activeTile
  );
  requestFrameTick();
}

void TaskbarWidget::commitWindowMove(const taskbar_window_drag::Drop& drop) {
  if (drop.group >= m_windowDragGroups.size()) {
    return;
  }
  const WorkspaceModel& workspace = m_workspaces[m_windowDragGroups[drop.group].workspaceIndex];
  WindowMove move{
      .windowId = m_windowDrag.windowId,
      .workspace = workspace.workspace,
      .newWorkspace = drop.newGroup,
      .previousWindowId = {},
      .nextWindowId = {},
  };
  if (!drop.newGroup) {
    std::vector<std::string> others;
    for (const auto& [tile, windowId] : m_windowDragGroups[drop.group].tiles) {
      if (tile != m_windowDrag.area) {
        others.push_back(windowId);
      }
    }
    if (drop.index > 0 && drop.index <= others.size()) {
      move.previousWindowId = others[drop.index - 1];
    }
    if (drop.index < others.size()) {
      move.nextWindowId = others[drop.index];
    }
  }
  m_movesExpectedUntil = std::chrono::steady_clock::now() + kMoveSettles;
  (void)m_platform.moveWindow(workspaceHostOutput(workspace), move);
}

// Back to what the compositor says: by now it has answered, so nothing jumps.
void TaskbarWidget::finishWindowDrag() {
  m_windowDrag = {};
  m_dragIcon.reset();
  m_taskStrip->setSize(0.0F, 0.0F); // its own size again
  // The drag moved the tile along with its group. Where it was headed before says nothing now, or
  // it would count as at rest and stay beside a group that is back in its old place.
  m_tileTarget = {};
  m_dragSlot->setVisible(false);
  if (m_animations != nullptr) {
    m_animations->cancelForOwner(m_dragSlot);
  }
  m_rebuildPending = true;
  requestDragLayout();
}

bool TaskbarWidget::taskMatchesDesktopEntry(const TaskModel& task, const DesktopEntry& entry) {
  const std::string entryIdLower = StringUtils::toLower(entry.id);
  if (!entryIdLower.empty()
      && (task.idLower == entryIdLower || task.appIdLower == entryIdLower || task.desktopEntryId == entry.id)) {
    return true;
  }

  if (!entry.startupWmClassLower.empty()
      && (task.startupWmClassLower == entry.startupWmClassLower || task.appIdLower == entry.startupWmClassLower)) {
    return true;
  }
  if (!entry.nameLower.empty() && task.nameLower == entry.nameLower) {
    return true;
  }
  if (!task.appId.empty() && shell::dock::pinned_apps::matchesEntry(entry, task.appId)) {
    return true;
  }
  if (!task.idLower.empty() && shell::dock::pinned_apps::matchesEntry(entry, task.idLower)) {
    return true;
  }
  return !task.appIdLower.empty() && app_identity::desktopEntryMatchesLower(entry, task.appIdLower);
}

std::optional<DesktopEntry> TaskbarWidget::desktopEntryForTask(const TaskModel& task) const {
  if (!task.desktopEntryId.empty()) {
    for (const auto& entry : desktopEntries()) {
      if (entry.id == task.desktopEntryId || entry.idLower == StringUtils::toLower(task.desktopEntryId)) {
        return entry;
      }
    }
    for (const auto& entry : shell::dock::pinned_apps::resolveEntries(pinnedConfigIds())) {
      if (entry.id == task.desktopEntryId || entry.idLower == StringUtils::toLower(task.desktopEntryId)) {
        return entry;
      }
    }
  }
  for (const auto& entry : desktopEntries()) {
    if (taskMatchesDesktopEntry(task, entry)) {
      return entry;
    }
  }
  return std::nullopt;
}

void TaskbarWidget::setEntryPinned(const DesktopEntry& entry, bool pinned) {
  if (m_widgetName.empty() || entry.id.empty()) {
    return;
  }
  std::vector<std::string> pinnedList = pinnedConfigIds();
  if (pinned) {
    if (shell::dock::pinned_apps::containsEntry(pinnedList, entry)) {
      return;
    }
    pinnedList.push_back(entry.id);
  } else {
    shell::dock::pinned_apps::removeEntry(pinnedList, entry);
  }

  ConfigService* config = &m_configService;
  DeferredCall::callLater([config, widgetName = m_widgetName, pinnedList = std::move(pinnedList)] mutable {
    config->setOverride({"widget", widgetName, "pinned"}, std::move(pinnedList));
  });
}

void TaskbarWidget::launchDesktopEntry(const TaskModel& task) {
  auto entry = desktopEntryForTask(task);
  if (!entry.has_value() || entry->exec.empty()) {
    return;
  }
  auto& platform = m_platform;
  auto& configService = m_configService;
  wl_output* const launchOutput = m_output;
  DeferredCall::callLater([&platform, &configService, entry = std::move(*entry), launchOutput] mutable {
    std::string token;
    if (platform.hasXdgActivation()) {
      token = platform.requestActivationToken(nullptr);
    }
    platform.prepareAppLaunchOnOutput(launchOutput);
    (void)desktop_entry_launch::launchEntry(
        entry,
        desktop_entry_launch::LaunchOptions{
            .activationToken = std::move(token),
            .runAsSystemdService = configService.config().shell.launchAppsAsSystemdServices,
            .customCommand = configService.config().shell.launchAppsCustomCommand,
            .dbusActivatable = entry.dbusActivatable,
            .dbusAppId = entry.id,
        }
    );
  });
}

void TaskbarWidget::activateOrLaunchPinned(const TaskModel& task, bool primaryClick) {
  auto windows = m_platform.enrichedWindowsForApp(task.idLower, task.startupWmClassLower, toplevelOutputFilter());
  if (windows.empty() && !task.appIdLower.empty() && task.appIdLower != task.idLower) {
    windows = m_platform.enrichedWindowsForApp(task.appIdLower, task.startupWmClassLower, toplevelOutputFilter());
  }
  if (windows.empty()) {
    launchDesktopEntry(task);
    return;
  }
  if (windows.size() == 1) {
    if (primaryClick) {
      m_platform.activateOrMinimizeToplevelInfo(windows[0]);
    } else {
      m_platform.activateToplevelInfo(windows[0]);
    }
    return;
  }

  const std::string cycleKey = !task.desktopEntryId.empty() ? task.desktopEntryId : task.idLower;
  std::size_t& cursor = m_groupedAppCycleCursor[cycleKey];
  if (cursor >= windows.size()) {
    cursor = 0;
  }
  m_platform.activateToplevelInfo(windows[cursor]);
  cursor = (cursor + 1) % windows.size();
}

void TaskbarWidget::applyPinnedMerge(std::vector<TaskModel>& tasks) {
  const auto& pinnedIds = pinnedConfigIds();
  if (pinnedIds.empty()) {
    return;
  }

  const auto pinnedEntries = shell::dock::pinned_apps::resolveEntries(pinnedIds);
  if (pinnedEntries.empty()) {
    return;
  }

  std::vector<bool> consumed(tasks.size(), false);
  std::vector<TaskModel> merged;
  merged.reserve(pinnedEntries.size() + tasks.size());

  for (const auto& entry : pinnedEntries) {
    std::vector<std::size_t> matching;
    matching.reserve(tasks.size());
    for (std::size_t i = 0; i < tasks.size(); ++i) {
      if (!consumed[i] && taskMatchesDesktopEntry(tasks[i], entry)) {
        matching.push_back(i);
      }
    }

    TaskModel tile{};
    tile.pinned = true;
    tile.desktopEntryId = entry.id;
    tile.idLower = !entry.idLower.empty() ? entry.idLower : StringUtils::toLower(entry.id);
    tile.startupWmClassLower = entry.startupWmClassLower;
    tile.nameLower = entry.nameLower;
    tile.appId = entry.id;
    tile.appIdLower = tile.idLower;
    tile.icon = resolveIcon(entry.id, entry.icon);
    tile.title = entry.name;

    if (matching.empty()) {
      tile.running = false;
      tile.active = false;
      tile.firstHandle = nullptr;
      tile.handleKey = 0;
      tile.instanceCount = 0;
      merged.push_back(std::move(tile));
      continue;
    }

    std::size_t rep = matching.front();
    for (const std::size_t index : matching) {
      if (tasks[index].active) {
        rep = index;
        break;
      }
    }

    tile = tasks[rep];
    tile.pinned = true;
    tile.running = true;
    tile.desktopEntryId = entry.id;
    tile.instanceCount = matching.size();
    tile.minimizedCount = 0;
    for (const std::size_t index : matching) {
      tile.minimizedCount += tasks[index].minimizedCount;
    }
    if (tile.idLower.empty()) {
      tile.idLower = entry.idLower;
    }
    if (tile.startupWmClassLower.empty()) {
      tile.startupWmClassLower = entry.startupWmClassLower;
    }
    if (m_configService.config().shell.appIconSource == AppIconSource::DESKTOP) {
      if (auto icon = resolveIconName(entry.icon); !icon.path.empty()) {
        tile.icon = std::move(icon);
        tile.iconPixels.reset();
      }
    }
    if (tile.icon.path.empty()) {
      tile.icon = resolveIcon(entry.id, entry.icon);
    }
    merged.push_back(std::move(tile));
    for (const std::size_t index : matching) {
      consumed[index] = true;
    }
  }

  for (std::size_t i = 0; i < tasks.size(); ++i) {
    if (!consumed[i]) {
      merged.push_back(std::move(tasks[i]));
    }
  }
  tasks = std::move(merged);
}

void TaskbarWidget::dropUnpinnedTasks(std::vector<TaskModel>& tasks, bool showRunning) {
  if (!showRunning) {
    std::erase_if(tasks, [](const TaskModel& task) { return !task.pinned; });
  }
}

void TaskbarWidget::create() {
  taskbars().push_back(this);
  auto container = ui::inputArea({});

  auto root = ui::row({
      .out = &m_root,
      .align = FlexAlign::Center,
      .gap = Style::spaceSm,
  });

  root->addChild(
      ui::row({
          .out = &m_taskStrip,
          .align = FlexAlign::Center,
          .gap = Style::spaceSm,
      })
  );

  container->addChild(
      ui::box({
          .out = &m_activeTile,
          .configure = [](Box& box) {
            box.setZIndex(-2); // under the icons and their hover highlight
            box.setHitTestVisible(false);
            box.setParticipatesInLayout(false);
            box.setVisible(false);
          },
      })
  );
  container->addChild(
      ui::box({
          .out = &m_dragSlot,
          .configure = [](Box& box) {
            box.setZIndex(-1);
            box.setHitTestVisible(false);
            box.setParticipatesInLayout(false);
            box.setVisible(false);
          },
      })
  );
  container->addChild(std::move(root));
  setRoot(std::move(container));

  if (!m_configOptions.vmOpener.empty() && process::commandExists(m_configOptions.vmOpener.c_str())) {
    auto button = ui::inputArea({});
    button->setOnClick([this](const InputArea::PointerData&) { listMachines(true); });
    button->addChild(ui::glyph({.out = &m_machineGlyph, .glyph = "plus"}));
    m_machineButton = static_cast<InputArea*>(m_root->addChild(std::move(button)));
    styleMachineButton();
    listMachines(false);
  }

  m_appIconColorizeConn = shellAppIconColorizationChanged().connect([this] {
    m_rebuildPending = true;
    requestUpdate();
  });
}

void TaskbarWidget::doLayout(Renderer& renderer, float containerWidth, float containerHeight) {
  if (m_root == nullptr || m_taskStrip == nullptr) {
    return;
  }

  const bool wasVertical = m_vertical;
  m_vertical = containerHeight > containerWidth;
  if (m_vertical != wasVertical) {
    m_rebuildPending = true;
  }
  m_containerWidth = containerWidth;
  m_containerHeight = containerHeight;
  const std::uint64_t textMetricsGeneration = renderer.textMetricsGeneration();
  if (m_textMetricsGeneration != textMetricsGeneration) {
    m_textMetricsGeneration = textMetricsGeneration;
    m_rebuildPending = true;
  }

  m_root->setDirection(m_vertical ? FlexDirection::Vertical : FlexDirection::Horizontal);
  m_root->setAlign(FlexAlign::Center);
  m_root->setGap(Style::spaceSm * m_contentScale);

  m_taskStrip->setDirection(m_vertical ? FlexDirection::Vertical : FlexDirection::Horizontal);
  m_taskStrip->setAlign(FlexAlign::Center);
  if (!m_groupByWorkspace) {
    m_taskStrip->setGap(static_cast<float>(m_configOptions.itemSpacing) * m_contentScale);
  }

  if (windowDragLive()) {
    // The windows stay as they were when the drag began; what changed meanwhile comes after it.
    m_root->layout(renderer);
    showWindowDrag();
    return;
  }
  if (m_rebuildPending) {
    rebuild(renderer);
    m_rebuildPending = false;
  }

  applyDragLayout();
  if (m_machineButton != nullptr) {
    m_machineGlyph->setGlyphSize(Style::baseGlyphSize * m_contentScale);
    m_machineGlyph->setColor(widgetIconColorOr(colorSpecFromRole(ColorRole::OnSurface)));
    m_machineGlyph->measure(renderer);
    m_machineButton->setFrameSize(m_machineGlyph->width(), m_machineGlyph->height());
    m_taskStrip->setVisible(!m_tasks.empty());
    m_taskStrip->setParticipatesInLayout(!m_tasks.empty());
    styleMachineButton();
  }
  m_root->layout(renderer);
  if (Node* container = root(); container != nullptr && container != m_root) {
    container->setFrameSize(m_root->width(), m_root->height());
  }
  if (!m_configOptions.onlyWindows.empty() && root() != nullptr) {
    // A taskbar for certain windows is not there at all while none of them is open.
    const bool shown = !m_tasks.empty() || m_machineButton != nullptr;
    root()->setVisible(shown);
    root()->setParticipatesInLayout(shown);
  }
  placeActiveTile();
}

void TaskbarWidget::showTileAt(const TileRect& rect) {
  m_tileCurrent = rect;
  m_activeTile->setPosition(rect.x, rect.y);
  m_activeTile->setSize(rect.width, rect.height);
}

void TaskbarWidget::placeActiveTile() {
  if (m_activeTile == nullptr) {
    return;
  }
  if (!tileStyle() || m_activeGroup == nullptr || root() == nullptr) {
    m_activeTile->setVisible(false);
    m_tileWorkspace.clear();
    return;
  }
  float rootX = 0.0F;
  float rootY = 0.0F;
  float x = 0.0F;
  float y = 0.0F;
  Node::absolutePosition(root(), rootX, rootY);
  Node::absolutePosition(m_activeGroup, x, y);
  const TileRect target{x - rootX, y - rootY, m_activeGroup->width(), m_activeGroup->height()};
  m_activeTile->setFill(m_workspaceGroupActiveBorder);
  const float cross = m_vertical ? target.width : target.height;
  m_activeTile->setRadius(resolvedBarCapsuleRadius(cross, cross));

  const bool sameWorkspace = m_tileWorkspace == m_activeGroupWorkspace;
  const bool slide = m_activeTile->visible() && !sameWorkspace && m_animations != nullptr;
  m_activeTile->setVisible(true);
  if (target == m_tileTarget && sameWorkspace) {
    return; // at rest, or already on its way there
  }
  m_tileTarget = target;
  m_tileWorkspace = m_activeGroupWorkspace;
  if (m_animations != nullptr) {
    m_animations->cancelForOwner(m_activeTile);
  }
  if (!slide) {
    showTileAt(target);
    return;
  }
  m_animations->animate(
      0.0F, 1.0F, Style::animNormal, Easing::EaseOutCubic,
      [this, from = m_tileCurrent, target](float t) {
        showTileAt({
            .x = std::lerp(from.x, target.x, t),
            .y = std::lerp(from.y, target.y, t),
            .width = std::lerp(from.width, target.width, t),
            .height = std::lerp(from.height, target.height, t),
        });
        requestRedraw();
      },
      {}, m_activeTile
  );
  requestFrameTick();
}

void TaskbarWidget::doUpdate(Renderer& /*renderer*/) {
  if (windowDragLive()) {
    return;
  }
  updateModels();
  if (m_focusedOutputOnly) {
    // Focus moving between two other outputs changes which workspace is styled as focused.
    wl_output* focusedOutput = m_platform.preferredInteractiveOutput();
    if (focusedOutput != m_lastFocusedOutput) {
      m_lastFocusedOutput = focusedOutput;
      m_rebuildPending = true;
      if (root() != nullptr) {
        root()->markLayoutDirty();
      }
    }
  }
}

void TaskbarWidget::rebuild(Renderer& renderer) {
  if (m_taskStrip == nullptr) {
    return;
  }
  m_taskTiles.clear();
  m_taskTiles.reserve(m_tasks.size());
  // The strip's children are about to be destroyed; drop the gesture and its visuals so nothing
  // outlives the nodes they point at.
  m_drag = {};
  m_dragFloatTile = nullptr;
  m_dragSpacer = nullptr;
  m_dragParked = false;
  m_windowDrag = {};
  m_windowDragGroups.clear();
  m_activeGroup = nullptr;
  clearChildren(m_taskStrip);
  buildTaskButtons(renderer);
}

void TaskbarWidget::setIconSource(
    Renderer& renderer, Image& image, const ResolvedIcon& icon, const std::shared_ptr<const ToplevelIconPixels>& pixels,
    float size
) const {
  const bool raw = pixels != nullptr && pixels->width > 0 && pixels->height > 0 && !pixels->rgba.empty();
  if (!raw && icon.symbolic) {
    image.setForegroundTint(widgetIconColorOr(colorSpecFromRole(ColorRole::OnSurface)));
  } else {
    image.setAppIconColorization(
        effectiveShellAppIconColorizationTint(m_configService.config().shell, m_configOptions.colorizeIcons)
    );
  }
  if (raw) {
    image.setSourceRaw(
        renderer, pixels->rgba.data(), pixels->rgba.size(), pixels->width, pixels->height, 0, PixmapFormat::RGBA, true
    );
  } else {
    image.setSourceFile(renderer, icon.path, {.targetSize = static_cast<int>(std::round(size)), .mipmap = true});
  }
}

void TaskbarWidget::clearChildren(Flex* flex) const {
  while (flex != nullptr && !flex->children().empty()) {
    flex->removeChild(flex->children().back().get());
  }
}

void TaskbarWidget::buildTaskButtons(Renderer& renderer) {
  if (m_taskStrip == nullptr) {
    return;
  }
  const float effectiveIconScale =
      m_groupByWorkspace && m_workspaceGroupContent != WorkspaceGroupContent::Icons ? 1.0F : m_configOptions.iconScale;
  float iconSize = std::round(Style::baseGlyphSize * effectiveIconScale * m_contentScale);
  float tilePadding = Style::spaceXs * 0.35F * m_contentScale;
  float tileSize = std::round(iconSize + tilePadding * 2.0F);
  const float barCross = m_vertical ? m_containerWidth : m_containerHeight;
  const float capsuleThickness = barCapsuleThicknessFor(m_configService, m_barName);
  const bool barCapsule = barCapsuleSpec().enabled;
  const float shellCross = taskbarShellCross(barCross, barCapsule, capsuleThickness);
  const float crossExtent = taskbarGroupedCrossBudget(
      shellCross, barCapsule, m_groupByWorkspace && m_workspaceGroupCapsule,
      barCapsuleSpec().border.has_value() ? barCapsuleSpec().borderWidth : 0.0F, m_contentScale
  );
  const float groupBorderInset = Style::borderWidth * m_contentScale;
  const float groupOutlineInset = m_workspaceGroupCapsule ? groupBorderInset : 0.0F;
  const float groupedCrossInner = crossExtent > 0.0F && m_groupByWorkspace && m_workspaceGroupCapsule
      ? std::max(0.0F, crossExtent - groupBorderInset * 2.0F)
      : crossExtent;
  const float groupedMinPad = std::round(std::max(1.0F, Style::spaceXs * 0.35F * m_contentScale));
  const float tileCrossLimit = m_groupByWorkspace && m_workspaceGroupCapsule
      ? std::max(0.0F, groupedCrossInner - groupedMinPad * 2.0F)
      : crossExtent;
  if (crossExtent > 0.0F && tileSize > tileCrossLimit + 0.5F) {
    const float maxTile = std::max(0.0F, tileCrossLimit);
    const float padCap = std::floor(std::max(0.0F, (maxTile - iconSize) * 0.5F));
    tilePadding = std::min(tilePadding, padCap);
    tileSize = std::round(iconSize + tilePadding * 2.0F);
    if (tileSize > maxTile + 0.5F) {
      iconSize = std::floor(std::max(0.0F, maxTile - tilePadding * 2.0F));
      tileSize = std::round(iconSize + tilePadding * 2.0F);
    }
  }
  m_tileSize = tileSize;
  const float tileGap = static_cast<float>(m_configOptions.itemSpacing) * m_contentScale;

  const FontWeight fontWeight = labelFontWeight();
  const std::string fontFamily = labelFontFamily();
  const TextFont labelFont{fontWeight, fontFamily};

  const float maxTileWidth = m_tasks.empty()
      ? m_taskbarMaxWidth * m_contentScale
      : std::floor(
            (m_taskbarMaxWidth * m_contentScale - tileGap * static_cast<float>(m_tasks.size() - 1))
            / static_cast<float>(m_tasks.size())
        );
  // If the title text is too narrow, all it shows is "..." which isn't useful, so we hide it instead.
  const auto metric = renderer.measureText("...", Style::fontSizeCaption * fontScale(), labelFont);
  const float minWindowTitleWidth = (metric.right - metric.left) * 2;
  const float windowTitleGap = Style::spaceXs * m_contentScale;
  const float windowTitleWidth =
      std::min(m_windowTitleMaxWidth * m_contentScale, std::max(0.0F, maxTileWidth - tileSize - windowTitleGap));
  const bool showWindowTitle = m_showWindowTitle && windowTitleWidth > minWindowTitleWidth;
  const float tileWidthWithTitle = tileSize + (showWindowTitle ? windowTitleWidth + windowTitleGap : 0.0F);

  auto attachHover = [this](InputArea& area, float width, float height) {
    auto hoverBox = ui::box({
        .radius = resolvedBarCapsuleRadius(width, height),
        .width = width,
        .height = height,
        .configure = [](Box& box) { box.setZIndex(-1); },
    });
    hoverBox->setHitTestVisible(false);
    hoverBox->setVisible(false);
    auto* hoverBoxPtr = static_cast<Box*>(area.addChild(std::move(hoverBox)));

    auto progress = std::make_shared<float>(0.0F);
    area.setOnEnter([this, hoverBoxPtr, progress](const InputArea::PointerData&) {
      if (m_animations == nullptr) {
        return;
      }
      m_animations->cancelForOwner(hoverBoxPtr);
      const ColorSpec fill = widgetForegroundOr(colorSpecFromRole(ColorRole::OnSurface));
      m_animations->animate(
          *progress, 1.0F, Style::animFast, Easing::EaseOutCubic,
          [this, hoverBoxPtr, fill, progress](float p) {
            *progress = p;
            hoverBoxPtr->setVisible(p > 0.001F);
            ColorSpec c = fill;
            c.alpha = 0.1F * p;
            hoverBoxPtr->setFill(c);
            requestRedraw();
          },
          {}, hoverBoxPtr
      );
      requestFrameTick();
    });
    area.setOnLeave([this, hoverBoxPtr, progress] {
      if (m_animations == nullptr) {
        return;
      }
      m_animations->cancelForOwner(hoverBoxPtr);
      const ColorSpec fill = widgetForegroundOr(colorSpecFromRole(ColorRole::OnSurface));
      m_animations->animate(
          *progress, 0.0F, Style::animFast, Easing::EaseOutCubic,
          [this, hoverBoxPtr, fill, progress](float p) {
            *progress = p;
            hoverBoxPtr->setVisible(p > 0.001F);
            ColorSpec c = fill;
            c.alpha = 0.1F * p;
            hoverBoxPtr->setFill(c);
            requestRedraw();
          },
          {}, hoverBoxPtr
      );
      requestFrameTick();
    });
  };

  // Only elements of m_tasks have a meaningful position; any other TaskModel would yield a
  // garbage index that the generation check cannot catch.
  const auto taskRefFor = [this](const TaskModel& task) {
    assert(&task >= m_tasks.data() && &task < m_tasks.data() + m_tasks.size());
    return TaskRef{
        .index = static_cast<std::size_t>(&task - m_tasks.data()),
        .generation = m_taskGeneration,
    };
  };

  const std::size_t draggableTileCount = reorderEnabled() ? pinnedConfigIds().size() : 0;
  auto createTaskTile = [&](TaskRef taskRef, std::vector<TaskRef> cycleCandidates = {}, std::string cycleKey = {},
                            std::size_t badgeCount = 1) {
    // Unreachable at build time: every ref is built from a live m_tasks element at the current
    // generation. Kept as a release-safe guard so a stale ref cannot deref null.
    const TaskModel* taskModel = resolveTask(m_tasks, taskRef, m_taskGeneration);
    assert(taskModel != nullptr);
    if (taskModel == nullptr) {
      return ui::inputArea({});
    }
    const TaskModel& task = *taskModel;
    const auto tooltipCandidates = cycleCandidates;
    std::size_t minimizedCount = task.minimizedCount;
    if (!cycleCandidates.empty()) {
      minimizedCount = 0;
      for (const TaskRef candidate : cycleCandidates) {
        const TaskModel* member = resolveTask(m_tasks, candidate, m_taskGeneration);
        if (member != nullptr) {
          minimizedCount += member->minimizedCount;
        }
      }
    }
    const std::size_t windowCount = cycleCandidates.empty() ? task.instanceCount : cycleCandidates.size();
    auto area = ui::inputArea({});
    // With a title pattern the titles are short names: give each tile only the width of its own.
    float tileWidth = tileWidthWithTitle;
    if (showWindowTitle && m_titlePattern.has_value()) {
      const auto text = renderer.measureText(tileTitle(task), Style::fontSizeCaption * fontScale(), labelFont);
      const float textWidth = std::ceil(text.right - text.left) + (2.0F * m_contentScale);
      tileWidth = tileSize + windowTitleGap + std::min(windowTitleWidth, textWidth);
    }
    area->setFrameSize(tileWidth, tileSize);
    float tileOpacity = task.active ? m_activeOpacity : m_inactiveOpacity;
    // Pinned-but-not-running tiles are launchers, dim them so they don't read as open apps.
    if (task.pinned && !task.running) {
      tileOpacity *= m_pinnedOpacity;
    }
    area->setOpacity(tileOpacity);
    area->setAcceptedButtons(InputArea::buttonMask({BTN_LEFT, BTN_RIGHT, BTN_MIDDLE}));
    auto* dragArea = area.get();
    const bool tileDraggable = taskRef.index < draggableTileCount;
    const bool windowMovable =
        m_groupByWorkspace && cycleCandidates.empty() && !task.exactWindowId.empty() && m_platform.canMoveWindows();
    area->setOnPress([this, dragArea, taskRef, tileDraggable,
                      movableId =
                          windowMovable ? task.exactWindowId : std::string()](const InputArea::PointerData& data) {
      if (!movableId.empty() && data.button == BTN_LEFT) {
        if (data.pressed) {
          m_suppressTileClick = false;
          pressWindowDrag(*dragArea, movableId);
        } else {
          endWindowDrag(true);
        }
        return;
      }
      // m_drag.area is set on press and cleared when the gesture ends, so pointer identity alone
      // says whether this tile owns the live gesture.
      const bool ownsGesture = m_drag.area == dragArea;
      if (!data.pressed) {
        if (data.button != BTN_LEFT || !ownsGesture) {
          return;
        }
        // Only commit against the pin list the drag was measured on.
        endDrag(m_drag.generation == m_taskGeneration);
        return;
      }
      if (data.button != BTN_LEFT) {
        // A second button during a live gesture must not clear its click suppression, otherwise the
        // release opens a context menu on top of the drag.
        if (!m_drag.active && !m_drag.armed) {
          m_suppressTileClick = false;
        }
        return;
      }
      // A left press always starts fresh: abandon a tile still held from a lost release or grab,
      // then drop suppression left over from a gesture that ended outside its tile.
      endDrag(false);
      m_suppressTileClick = false;
      if (!tileDraggable) {
        return;
      }
      m_drag.generation = m_taskGeneration;
      m_drag.sourceIndex = taskRef.index;
      m_drag.targetIndex = taskRef.index;
      m_drag.startMain = pointerMainOnStrip(*dragArea, data.localX, data.localY);
      m_drag.currentMain = m_drag.startMain;
      m_drag.area = dragArea;
      m_drag.holdTimer.start(kDragHoldDelay, [this, dragArea] {
        if (m_drag.area == dragArea && !m_drag.active) {
          m_drag.armed = true;
        }
      });
    });
    if (windowMovable) {
      area->setOnMotion([this, dragArea](const InputArea::PointerData&) { moveWindowDrag(*dragArea); });
      area->setOnCancel([this, dragArea] {
        if (m_windowDrag.area == dragArea) {
          endWindowDrag(false);
        }
      });
    }
    if (tileDraggable) {
      area->setOnMotion([this, dragArea](const InputArea::PointerData& data) {
        // Without the ownership check a plain hover would satisfy the distance check below and
        // start a drag on a tile nobody is holding.
        if (m_drag.area != dragArea) {
          return;
        }
        if (m_drag.generation != m_taskGeneration) {
          endDrag(false);
          return;
        }
        const float main = pointerMainOnStrip(*dragArea, data.localX, data.localY);
        if (!m_drag.active) {
          const bool travelled = std::abs(main - m_drag.startMain) >= Style::dragStartThreshold * m_contentScale;
          if (!m_drag.armed && !travelled) {
            return;
          }
          m_drag.holdTimer.stop();
          m_drag.armed = true;
          beginDrag();
        }
        m_drag.currentMain = main;
        updateDragTarget();
        moveDragTile();
      });
      area->setOnCancel([this, dragArea] {
        if (m_drag.area != dragArea) {
          return;
        }
        // Pointer capture is gone (leave or compositor grab), so no release will arrive: tear the
        // whole gesture down, hold timer included.
        endDrag(false);
      });
    }

    const WorkspaceModel* taskWorkspace = nullptr;
    if (m_groupByWorkspace && !task.workspaceKey.empty()) {
      for (const auto& workspace : m_workspaces) {
        if (taskInWorkspaceGroup(task, workspace)) {
          taskWorkspace = &workspace;
          break;
        }
      }
    }
    if (task.firstHandle != nullptr
        || !task.workspaceWindowId.empty()
        || (compositors::isKde() && (!task.title.empty() || !task.appId.empty()))
        || taskWorkspace != nullptr
        || !cycleCandidates.empty()
        || task.pinned) {
      auto* areaPtr = area.get();
      area->setOnClick([this, taskRef, areaPtr, cycleCandidates = std::move(cycleCandidates),
                        cycleKey = std::move(cycleKey)](const InputArea::PointerData& data) {
        if (m_drag.active || m_drag.armed || windowDragLive()) {
          // A click arriving mid-gesture is a second button pressed during a drag: it must neither
          // activate the app nor open a context menu over the moving tile.
          return;
        }
        if (m_suppressTileClick) {
          m_suppressTileClick = false;
          return;
        }
        const TaskModel* current = resolveTask(m_tasks, taskRef, m_taskGeneration);
        if (current == nullptr) {
          return;
        }

        if (current->pinned) {
          if (data.button == BTN_MIDDLE) {
            if (current->running) {
              closeTaskModel(*current);
            }
            return;
          }
          if (data.button == BTN_LEFT) {
            activateOrLaunchPinned(*current);
            return;
          }
          if (data.button == BTN_RIGHT && areaPtr != nullptr) {
            openTaskContextMenu(*current, *areaPtr);
          }
          return;
        }
        if (data.button == BTN_MIDDLE) {
          if (!cycleCandidates.empty()) {
            for (const TaskRef candidate : cycleCandidates) {
              const TaskModel* currentCandidate = resolveTask(m_tasks, candidate, m_taskGeneration);
              if (currentCandidate != nullptr && currentCandidate->active) {
                closeTaskModel(*currentCandidate);
                return;
              }
            }
          }
          closeTaskModel(*current);
          return;
        }
        if (data.button == BTN_LEFT) {
          if (!cycleCandidates.empty()) {
            std::size_t& cursor = m_groupedAppCycleCursor[cycleKey];
            if (cursor >= cycleCandidates.size()) {
              cursor = 0;
            }
            const TaskModel* target = resolveTask(m_tasks, cycleCandidates[cursor], m_taskGeneration);
            cursor = (cursor + 1) % cycleCandidates.size();
            if (target != nullptr) {
              activateTaskModel(*target);
            }
            return;
          }
          activateTaskModel(*current, true);
          return;
        }
        if (data.button == BTN_RIGHT
            && areaPtr != nullptr
            && (current->firstHandle != nullptr || !current->exactWindowId.empty() || compositors::isKde())) {
          openTaskContextMenu(*current, *areaPtr, cycleCandidates);
        }
      });
    } else {
      area->setEnabled(false);
    }

    auto content = ui::flex(
        m_vertical ? FlexDirection::Vertical : FlexDirection::Horizontal,
        {
            .align = FlexAlign::Center,
            .justify = showWindowTitle ? FlexJustify::Start : FlexJustify::Center,
            .gap = showWindowTitle ? windowTitleGap : tilePadding,
            .width = tileWidth,
            .height = tileSize,
        }
    );

    auto iconHost = ui::box({.fill = clearColorSpec(), .width = iconSize, .height = iconSize});
    const bool hasRawPixels = task.iconPixels != nullptr
        && task.iconPixels->width > 0
        && task.iconPixels->height > 0
        && !task.iconPixels->rgba.empty();
    if (hasRawPixels || !task.icon.path.empty()) {
      auto image = ui::image({
          .fit = ImageFit::Contain,
          .width = iconSize,
          .height = iconSize,
      });
      setIconSource(renderer, *image, task.icon, task.iconPixels, iconSize);
      const ImageLoadState iconState = image->loadState();
      if (iconState != ImageLoadState::Failed) {
        Image* imagePtr = image.get();
        iconHost->addChild(std::move(image));
        if (iconState == ImageLoadState::Loading) {
          auto glyph = ui::glyph({
              .glyph = "app-window",
              .glyphSize = iconSize,
              .visible = false,
          });
          glyph->measure(renderer);
          Node* glyphPtr = iconHost->addChild(std::move(glyph));
          imagePtr->setAsyncReadyCallback([this, imagePtr, glyphPtr] {
            if (imagePtr->loadState() == ImageLoadState::Failed) {
              imagePtr->setVisible(false);
              glyphPtr->setVisible(true);
            }
            requestRedraw();
          });
        }
      } else {
        auto glyph = ui::glyph({
            .glyph = "app-window",
            .glyphSize = iconSize,
        });
        glyph->measure(renderer);
        iconHost->addChild(std::move(glyph));
      }
    } else {
      auto glyph = ui::glyph({
          .glyph = "apps",
          .glyphSize = iconSize,
      });
      glyph->measure(renderer);
      iconHost->addChild(std::move(glyph));
    }

    const float markerWidth =
        std::min(iconSize, std::round(std::clamp(iconSize * 0.6F, 10.0F * m_contentScale, 14.0F * m_contentScale)));
    const float markerHeight = std::min(iconSize, std::round(7.0F * m_contentScale));
    const float minusWidth = std::max(0.0F, markerWidth - 4.0F * m_contentScale);
    const float minusHeight = std::min(markerHeight, std::round(2.0F * m_contentScale));
    auto minimizeIndicator = ui::box({
        .fill = colorSpecFromRole(ColorRole::Surface),
        .border = colorSpecFromRole(ColorRole::Tertiary),
        .borderWidth = m_contentScale,
        .radius = markerHeight * 0.5F,
        .width = markerWidth,
        .height = markerHeight,
        .visible = windowCount > 0 && minimizedCount == windowCount,
        .participatesInLayout = false,
    });
    Box* minimizeIndicatorPtr = minimizeIndicator.get();
    minimizeIndicator->setPosition(0.0F, std::round(iconSize - markerHeight));
    minimizeIndicator->setHitTestVisible(false);
    auto minus = ui::box({
        .fill = colorSpecFromRole(ColorRole::OnSurface),
        .radius = minusHeight * 0.5F,
        .width = minusWidth,
        .height = minusHeight,
        .participatesInLayout = false,
    });
    minus->setPosition(std::round((markerWidth - minusWidth) * 0.5F), std::round((markerHeight - minusHeight) * 0.5F));
    minimizeIndicator->addChild(std::move(minus));
    iconHost->addChild(std::move(minimizeIndicator));
    content->addChild(std::move(iconHost));

    Label* titleLabelPtr = nullptr;
    if (showWindowTitle) {
      auto label = ui::label({
          .text = tileTitle(task),
          .fontSize = Style::fontSizeCaption * fontScale(),
          .fontWeight = fontWeight,
          .fontFamily = fontFamily,
          .color = m_ink.has_value() ? fixedColorSpec(*m_ink) : colorSpecFromRole(ColorRole::OnSurface),
          .maxWidth = windowTitleWidth,
          .maxLines = 1,
      });
      titleLabelPtr = label.get();
      label->measure(renderer);
      content->addChild(std::move(label));
    }

    area->addChild(std::move(content));

    if (badgeCount > 1) {
      const std::size_t dotCount = badgeCount >= 4 ? 3U : (badgeCount == 3 ? 2U : 1U);
      const float dotSize = std::round(std::max(2.0F, Style::baseGlyphSize * 0.16F * m_contentScale));
      const float dotGap = std::round(std::max(1.0F, dotSize * 0.55F));
      const float runHeight =
          dotSize * static_cast<float>(dotCount) + dotGap * static_cast<float>(dotCount > 0 ? dotCount - 1 : 0);
      const float iconRightInset = std::round(std::max(1.0F, iconSize * 0.08F));
      const float dotX = std::round(centeredOffset(tileSize, iconSize) + iconSize - dotSize - iconRightInset);
      const float startY = std::round(centeredOffset(tileSize, iconSize) + (iconSize - runHeight) * 0.5F);
      const ColorSpec dotColor = colorSpecFromRole(ColorRole::Primary, 0.9F);

      for (std::size_t i = 0; i < dotCount; ++i) {
        auto dot = ui::box({
            .fill = dotColor,
            .radius = resolvedBarCapsuleRadius(dotSize, dotSize),
            .width = dotSize,
            .height = dotSize,
        });
        dot->setPosition(dotX, std::round(startY + static_cast<float>(i) * (dotSize + dotGap)));
        area->addChild(std::move(dot));
      }
    }

    Box* indicatorPtr = nullptr;
    if (m_showActiveIndicator) {
      const float d = std::max(4.0F, std::round(Style::baseGlyphSize * 0.32F * m_contentScale));
      const float groupedCapsuleInset =
          (m_groupByWorkspace && m_workspaceGroupCapsule ? Style::borderWidth : 0.0F) * m_contentScale;
      const float bottomInset = 0.25F * m_contentScale + groupedCapsuleInset;
      if (showWindowTitle) {
        const float lineThickness = d * 0.5F;
        auto indicator = ui::box({
            .fill = m_activeIndicatorColor,
            .radius = lineThickness * 0.5F,
            .width = tileWidth - tilePadding * 2,
            .height = lineThickness,
        });
        indicatorPtr = indicator.get();
        indicator->setVisible(task.active);
        indicator->setPosition(tilePadding, std::round(tileSize));
        area->addChild(std::move(indicator));
      } else {
        auto indicator = ui::box({
            .fill = m_activeIndicatorColor,
            .radius = resolvedBarCapsuleRadius(d, d),
            .width = d,
            .height = d,
        });
        indicatorPtr = indicator.get();
        indicator->setVisible(task.active);
        indicator->setPosition(std::round((tileSize - d) * 0.5F), std::round(tileSize - d - bottomInset));
        if (tileStyle() && !m_vertical) {
          // On a tile there is room under the icon: a short line there instead of a dot on top of it.
          const float line = std::max(2.0F, std::round(2.0F * m_contentScale));
          const float length = std::round(iconSize * 0.5F);
          indicator->setSize(length, line);
          indicator->setRadius(line * 0.5F);
          indicator->setPosition(std::round((tileSize - length) * 0.5F), std::round(tileSize - (line * 0.5F)));
        }
        area->addChild(std::move(indicator));
      }
    }
    // Installed even for a currently empty title: a title arriving later must surface without a
    // rebuild. Empty content measures to nothing, so the popup never shows.
    area->setTooltipProvider([this, taskRef, tooltipCandidates] -> TooltipContent {
      const TaskModel* current = resolveTask(m_tasks, taskRef, m_taskGeneration);
      if (current == nullptr) {
        return TooltipContent{std::monostate{}};
      }
      std::size_t minimized = current->minimizedCount;
      if (!tooltipCandidates.empty()) {
        minimized = 0;
        for (const TaskRef candidate : tooltipCandidates) {
          const TaskModel* member = resolveTask(m_tasks, candidate, m_taskGeneration);
          if (member != nullptr) {
            minimized += member->minimizedCount;
          }
        }
      }
      const std::size_t count = tooltipCandidates.empty() ? current->instanceCount : tooltipCandidates.size();
      const std::string text = taskTooltip(*current, minimized, count);
      return !text.empty() ? TooltipContent{text} : TooltipContent{std::monostate{}};
    });
    m_taskTiles.push_back({
        .taskIndex = taskRef.index,
        .area = area.get(),
        .titleLabel = titleLabelPtr,
        .activeIndicator = indicatorPtr,
        .minimizeIndicator = minimizeIndicatorPtr,
    });
    attachHover(*area, tileWidth, tileSize);
    return area;
  };

  if (m_groupByWorkspace && !m_workspaces.empty()) {
    const float groupGap = Style::spaceXs * m_contentScale;
    const float groupPad = Style::spaceXs * m_contentScale;

    const bool inlineBadge = m_showWorkspaceLabel && m_workspaceLabelPlacement == WorkspaceLabelPlacement::Inside;
    const bool externalBadge = m_showWorkspaceLabel && !inlineBadge;
    const float badgeBase = std::round(std::max(11.0F, Style::baseGlyphSize * 0.72F) * m_contentScale);
    const float workspaceLabelSize = m_configOptions.workspaceLabelSize;
    const float externalBadgeFontSize = workspaceLabelSize > 0.0F
        ? std::round(workspaceLabelSize * m_contentScale)
        : std::round(Style::fontSizeCaption * 0.72F * fontScale());

    const float externalBadgeCrossLimit = m_vertical && crossExtent > 0.0F
        ? std::max(0.0F, (m_workspaceGroupCapsule ? groupedCrossInner : crossExtent) - 2.0F * groupOutlineInset)
        : 0.0F;

    float stripGap = groupGap;
    float stripPaddingMainStart = 0.0F;
    float stripPaddingCrossStart = 0.0F;
    if (externalBadge) {
      const float badgeGap = std::round(std::max(1.0F, Style::spaceXs * 0.5F * m_contentScale));
      float maxMainStart = 0.0F;
      for (const auto& wsm : m_workspaces) {
        auto measuredDisc =
            measureWorkspaceDiscSize(renderer, wsm.label, externalBadgeFontSize, badgeBase, m_contentScale, labelFont);
        if (m_vertical) {
          measuredDisc = clampWorkspaceDiscToCrossLimit(measuredDisc, externalBadgeCrossLimit);
        }
        const float badgeMain = m_vertical ? measuredDisc.height : measuredDisc.width;
        maxMainStart = std::max(maxMainStart, externalBadgeMainStartInset(m_workspaceLabelPlacement, badgeMain));
      }
      stripPaddingMainStart = std::round(maxMainStart);
      if (m_vertical) {
        stripPaddingMainStart = 0.0F;
        stripPaddingCrossStart = 0.0F;
        stripGap = groupGap;
      } else {
        stripGap = std::max(stripGap, stripPaddingMainStart + badgeGap);
      }
    }
    m_taskStrip->setGap(stripGap);
    if (m_vertical) {
      m_taskStrip->setPadding(stripPaddingMainStart, 0.0F, 0.0F, stripPaddingCrossStart);
    } else {
      m_taskStrip->setPadding(stripPaddingCrossStart, 0.0F, 0.0F, stripPaddingMainStart);
    }

    auto createWorkspaceBadge = [&](const WorkspaceModel& ws, const WorkspaceDiscSize& disc, bool hover) {
      Button::ButtonPalette badgePalette{};
      const ColorSpec fill = m_minimal ? clearColorSpec() : workspaceFillColor(ws);
      const ColorSpec text = workspaceTextColor(ws);
      badgePalette.normal = Button::ButtonStateColors{fill, clearColorSpec(), text};
      badgePalette.hover = badgePalette.normal;
      badgePalette.pressed = badgePalette.normal;
      badgePalette.disabled = badgePalette.normal;
      badgePalette.borderWidth = 0.0F;

      // A custom label size overrides the default fit start (fontSizeMini); otherwise the text
      // shrinks from fontSizeMini to fit the disc as before.
      const float fitBase = workspaceLabelSize > 0.0F ? std::round(workspaceLabelSize * m_contentScale)
                                                      : std::round(Style::fontSizeMini * fontScale());
      const float badgeFontSize =
          fitBadgeFontSize(renderer, ws.label, disc.width, disc.height, fitBase, fontScale(), labelFont);

      auto badge = ui::button({
          .text = ws.label,
          .fontSize = badgeFontSize,
          .customPalette = badgePalette,
          .minWidth = disc.width,
          .minHeight = disc.height,
          .maxWidth = disc.width,
          .maxHeight = disc.height,
          .padding = 0.0F,
          .radius = resolvedBarCapsuleRadius(disc.width, disc.height),
          .width = disc.width,
          .height = disc.height,
          .configure = [fontWeight, fontFamily](Button& b) {
            if (b.label() != nullptr) {
              b.label()->setFontWeight(fontWeight);
              b.label()->setFontFamily(fontFamily);
              b.label()->setTextAlign(TextAlign::Center);
            }
          },
      });

      auto wsCopy = ws.workspace;
      wl_output* const wsHost = workspaceHostOutput(ws);
      badge->setOnClick([this, wsCopy, wsHost] {
        if (windowDragLive() || std::exchange(m_suppressTileClick, false)) {
          return; // it was a drag
        }
        m_platform.activateWorkspace(wsHost, wsCopy);
      });
      if (hover && m_platform.canMoveWindows()) {
        InputArea* const area = badge->inputArea();
        badge->setOnPress([this, area](float, float, bool pressed) {
          if (pressed) {
            m_suppressTileClick = false;
            pressWindowDrag(*area, {});
          } else {
            endWindowDrag(true);
          }
        });
        badge->setOnMotion([this, area] { moveWindowDrag(*area); });
        area->setOnCancel([this, area] {
          if (m_windowDrag.area == area) {
            endWindowDrag(false);
          }
        });
      }
      if (m_platform.canRenameWorkspaces()) {
        Button* const badgePtr = badge.get();
        badge->setOnRightClick([this, model = ws, badgePtr] { renameWorkspace(model, *badgePtr); });
      }

      if (hover) {
        attachHover(*badge->inputArea(), disc.width, disc.height);
      }
      badge->setOpacity(m_configOptions.workspaceLabelOpacity);
      return badge;
    };

    auto createWorkspaceWindowSummary = [&](const WorkspaceModel& ws, const std::vector<const TaskModel*>& tasks) {
      const bool anyActive =
          std::ranges::any_of(tasks, [](const TaskModel* task) { return task != nullptr && task->active; });
      const float summaryOpacity = anyActive ? m_activeOpacity : m_inactiveOpacity;

      auto area = ui::inputArea({});
      area->setOpacity(summaryOpacity);
      area->setAcceptedButtons(InputArea::buttonMask(BTN_LEFT));
      auto wsCopy = ws.workspace;
      wl_output* const wsHost = workspaceHostOutput(ws);
      area->setOnClick([this, wsCopy, wsHost](const InputArea::PointerData& data) {
        if (data.button == BTN_LEFT) {
          m_platform.activateWorkspace(wsHost, wsCopy);
        }
      });
      std::size_t minimizedCount = 0;
      for (const TaskModel* task : tasks) {
        if (task != nullptr) {
          minimizedCount += task->minimizedCount;
        }
      }
      if (minimizedCount > 0) {
        area->setTooltip(ws.label + "\n" + i18n::tr("common.minimized-count", "count", minimizedCount));
      }

      if (groupContentFor(ws.workspace.active) == WorkspaceGroupContent::Count) {
        const std::string countText = std::to_string(tasks.size());
        const float countFontSize = std::round(Style::fontSizeCaption * fontScale());
        auto content = ui::flex(
            FlexDirection::Horizontal,
            {
                .align = FlexAlign::Center,
                .justify = FlexJustify::Center,
                .width = tileSize,
                .height = tileSize,
            }
        );
        auto label = ui::label({
            .text = countText,
            .fontSize = countFontSize,
            .fontWeight = fontWeight,
            .fontFamily = fontFamily,
            .color = colorSpecFromRole(ColorRole::OnSurface),
        });
        label->measure(renderer);
        content->addChild(std::move(label));
        area->setFrameSize(tileSize, tileSize);
        area->addChild(std::move(content));
        attachHover(*area, tileSize, tileSize);
        return area;
      }

      // Dots: one per window along the bar main axis. Cap visible dots and show +N for the rest.
      constexpr std::size_t kMaxVisibleDots = 5;
      std::vector<const TaskModel*> visibleDots;
      visibleDots.reserve(std::min(tasks.size(), kMaxVisibleDots));
      const std::size_t overflow = tasks.size() > kMaxVisibleDots ? tasks.size() - kMaxVisibleDots : 0;
      if (overflow == 0) {
        visibleDots = tasks;
      } else {
        const TaskModel* activeTask = nullptr;
        for (const TaskModel* task : tasks) {
          if (task != nullptr && task->active) {
            activeTask = task;
            break;
          }
        }
        if (activeTask != nullptr) {
          visibleDots.push_back(activeTask);
        }
        for (const TaskModel* task : tasks) {
          if (visibleDots.size() >= kMaxVisibleDots) {
            break;
          }
          if (task == activeTask) {
            continue;
          }
          visibleDots.push_back(task);
        }
      }

      const float dotSize = std::round(std::max(4.0F, Style::baseGlyphSize * 0.28F * m_contentScale));
      const float dotGap = std::round(std::max(2.0F, Style::spaceXs * 0.5F * m_contentScale));
      const float overflowFontSize = std::round(Style::fontSizeCaption * 0.85F * fontScale());
      float overflowLabelWidth = 0.0F;
      float overflowLabelHeight = 0.0F;
      std::string overflowText;
      if (overflow > 0) {
        overflowText = "+" + std::to_string(overflow);
        const TextMetrics tm = renderer.measureText(overflowText, overflowFontSize, labelFont);
        overflowLabelWidth = std::max(tm.right - tm.left, tm.inkRight - tm.inkLeft);
        overflowLabelHeight = tm.bottom - tm.top;
      }

      const std::size_t visibleCount = visibleDots.size();
      const float dotsRun = visibleCount == 0
          ? 0.0F
          : (dotSize * static_cast<float>(visibleCount)
             + dotGap * static_cast<float>(visibleCount > 1 ? visibleCount - 1 : 0));
      const float overflowRun = overflow > 0 ? (dotGap + overflowLabelWidth) : 0.0F;
      const float run = dotsRun + overflowRun;
      const float mainExtent = std::max(tileSize, run + Style::spaceXs * m_contentScale);
      area->setFrameSize(m_vertical ? tileSize : mainExtent, m_vertical ? mainExtent : tileSize);

      auto content = ui::flex(
          m_vertical ? FlexDirection::Vertical : FlexDirection::Horizontal,
          {
              .align = FlexAlign::Center,
              .justify = FlexJustify::Center,
              .gap = dotGap,
              .width = m_vertical ? tileSize : mainExtent,
              .height = m_vertical ? mainExtent : tileSize,
          }
      );
      ColorSpec activeDotFill = m_activeIndicatorColor;
      activeDotFill.alpha = 0.95F;
      for (const TaskModel* task : visibleDots) {
        const bool highlight = task != nullptr && task->active && m_showActiveIndicator;
        const ColorSpec fill =
            highlight ? activeDotFill : colorSpecFromRole(ColorRole::OnSurface, anyActive ? 0.55F : 0.35F);
        const bool minimized = task != nullptr && allWindowsMinimized(*task);
        auto dot = ui::box({
            .fill = minimized ? clearColorSpec() : fill,
            .radius = resolvedBarCapsuleRadius(dotSize, dotSize),
            .width = dotSize,
            .height = dotSize,
        });
        if (minimized) {
          dot->setBorder(fill, std::max(1.0F, m_contentScale));
        }
        content->addChild(std::move(dot));
      }
      if (overflow > 0) {
        auto overflowLabel = ui::label({
            .text = overflowText,
            .fontSize = overflowFontSize,
            .fontWeight = fontWeight,
            .fontFamily = fontFamily,
            .color = colorSpecFromRole(ColorRole::OnSurface, anyActive ? 0.7F : 0.5F),
            .width = overflowLabelWidth,
            .height = std::max(dotSize, overflowLabelHeight),
        });
        overflowLabel->measure(renderer);
        content->addChild(std::move(overflowLabel));
      }
      area->addChild(std::move(content));
      attachHover(*area, m_vertical ? tileSize : mainExtent, m_vertical ? mainExtent : tileSize);
      return area;
    };

    std::unordered_set<std::string> cycleKeysThisFrame;
    for (const auto& ws : m_workspaces) {
      std::vector<const TaskModel*> tasks;
      for (const auto& task : m_tasks) {
        if (taskInWorkspaceGroup(task, ws)) {
          tasks.push_back(&task);
        }
      }
      std::ranges::stable_sort(tasks, [](const TaskModel* lhs, const TaskModel* rhs) {
        if (lhs->workspaceOrder != rhs->workspaceOrder) {
          return lhs->workspaceOrder < rhs->workspaceOrder;
        }
        if (lhs->order != rhs->order) {
          return lhs->order < rhs->order;
        }
        return lhs->handleKey < rhs->handleKey;
      });

      std::vector<const TaskModel*> renderedTasks = tasks;
      std::unordered_map<std::uintptr_t, std::vector<TaskRef>> cycleCandidatesByHandle;
      std::unordered_map<std::uintptr_t, std::string> cycleKeyByHandle;
      std::unordered_map<std::uintptr_t, std::size_t> badgeCountByHandle;
      const WorkspaceGroupContent groupContent = groupContentFor(ws.workspace.active);
      if (groupContent == WorkspaceGroupContent::Icons && m_groupSingleIconPerApp && !tasks.empty()) {
        struct GroupedTaskItem {
          const TaskModel* representative = nullptr;
          std::string cycleKey;
          std::vector<TaskRef> candidates;
        };
        std::vector<GroupedTaskItem> groupedItems;
        std::unordered_map<std::string, std::size_t> groupedIndexByKey;
        groupedItems.reserve(tasks.size());
        groupedIndexByKey.reserve(tasks.size());

        const std::string cyclePrefix = ws.key + '\n';
        for (const TaskModel* task : tasks) {
          std::string appKey =
              !task->appIdLower.empty() ? task->appIdLower : (!task->idLower.empty() ? task->idLower : task->nameLower);
          if (appKey.empty()) {
            appKey = std::to_string(task->handleKey);
          }
          const std::string groupedKey = cyclePrefix + appKey;
          const auto [it, inserted] = groupedIndexByKey.emplace(groupedKey, groupedItems.size());
          if (inserted) {
            groupedItems.push_back(
                GroupedTaskItem{
                    .representative = task,
                    .cycleKey = groupedKey,
                    .candidates = {taskRefFor(*task)},
                }
            );
          } else {
            auto& grouped = groupedItems[it->second];
            grouped.candidates.push_back(taskRefFor(*task));
            if (!grouped.representative->active && task->active) {
              grouped.representative = task;
            }
          }
        }

        renderedTasks.clear();
        renderedTasks.reserve(groupedItems.size());
        for (auto& grouped : groupedItems) {
          if (grouped.representative == nullptr) {
            continue;
          }
          renderedTasks.push_back(grouped.representative);
          badgeCountByHandle[grouped.representative->handleKey] = grouped.candidates.size();
          if (grouped.candidates.size() > 1) {
            cycleCandidatesByHandle[grouped.representative->handleKey] = std::move(grouped.candidates);
            cycleKeyByHandle[grouped.representative->handleKey] = grouped.cycleKey;
            cycleKeysThisFrame.insert(grouped.cycleKey);
          }
        }
      }

      const bool emptyWorkspace = tasks.empty();
      const bool focusedWorkspace = workspaceUsesFocusedStyle(ws);

      const auto surfaceFill = colorSpecFromRole(ColorRole::SurfaceContainer, focusedWorkspace ? 0.52F : 0.18F);

      const auto borderColor = focusedWorkspace ? m_workspaceGroupActiveBorder : m_workspaceGroupInactiveBorder;

      const float crossSize = std::round(tileSize + groupPad * 2.0F);

      float groupPadTop = groupPad;
      float groupPadRight = groupPad;
      float groupPadBottom = groupPad;
      float groupPadLeft = groupPad;
      if (tileStyle()) {
        const float mainPad = std::round(Style::spaceSm * m_contentScale);
        (m_vertical ? groupPadTop : groupPadLeft) = mainPad;
        (m_vertical ? groupPadBottom : groupPadRight) = mainPad;
      }
      std::optional<WorkspaceDiscSize> externalBadgeDisc;
      if (externalBadge) {
        if (workspaceLabelSize > 0.0F && !m_vertical) {
          // Custom size on a horizontal bar: grow the disc so the text renders at the requested
          // size, capped at the group height so the badge stays inside the bar.
          externalBadgeDisc = customBadgeDiscSize(
              renderer, ws.label, externalBadgeFontSize, badgeBase, crossSize, m_contentScale, labelFont
          );
        } else {
          externalBadgeDisc =
              measureWorkspaceDiscSize(renderer, ws.label, externalBadgeFontSize, badgeBase, m_contentScale, labelFont);
          if (m_vertical) {
            *externalBadgeDisc = clampWorkspaceDiscToCrossLimit(*externalBadgeDisc, externalBadgeCrossLimit);
          }
        }
        if (!tasks.empty() || m_vertical) {
          // The external badge floats over the group's leading edge. Reserve exactly how far it
          // reaches *into* the group so it never covers the first icon. Horizontally it sticks
          // out to the left by mainStartInset and reaches (badgeWidth - mainStartInset) inward;
          // vertically it starts at the outline inset and reaches its full height down.
          if (m_vertical) {
            groupPadTop += std::round(externalBadgeDisc->height + groupOutlineInset);
          } else {
            const float stickOut = externalBadgeMainStartInset(m_workspaceLabelPlacement, externalBadgeDisc->width);
            groupPadLeft += std::round(std::max(0.0F, externalBadgeDisc->width - stickOut));
          }
        }
      }
      if (groupedCrossInner > 0.0F) {
        if (m_vertical) {
          const float maxCrossPad = std::max(0.0F, (groupedCrossInner - tileWidthWithTitle) * 0.5F);
          groupPadLeft = std::min(groupPadLeft, maxCrossPad);
          groupPadRight = std::min(groupPadRight, maxCrossPad);
        } else {
          const float maxCrossPad = std::max(0.0F, (groupedCrossInner - tileSize) * 0.5F);
          groupPadTop = std::min(groupPadTop, maxCrossPad);
          groupPadBottom = std::min(groupPadBottom, maxCrossPad);
        }
      }

      auto group = ui::flex(
          m_vertical ? FlexDirection::Vertical : FlexDirection::Horizontal,
          {
              .align = FlexAlign::Center,
              .justify = FlexJustify::Center,
              .gap = groupGap,
              .fill = m_workspaceGroupCapsule && !tileStyle() ? surfaceFill : clearColorSpec(),
              .radius = m_workspaceGroupCapsule ? resolvedBarCapsuleRadius(crossSize, crossSize) : 0.0F,
              .border = m_workspaceGroupCapsule && !tileStyle() ? borderColor : clearColorSpec(),
              .borderWidth = m_workspaceGroupCapsule && !tileStyle() ? Style::borderWidth * m_contentScale : 0.0F,
          }
      );
      group->setPadding(groupPadTop, groupPadRight, groupPadBottom, groupPadLeft);
      WindowDragGroup dragGroup{
          .node = group.get(),
          .label = nullptr,
          .workspaceIndex = static_cast<std::size_t>(&ws - m_workspaces.data()),
          .endPadding = m_vertical ? groupPadBottom : groupPadRight,
          .tiles = {},
      };
      if (focusedWorkspace && m_activeGroup == nullptr) {
        m_activeGroup = group.get();
        m_activeGroupWorkspace = ws.label + "/" + ws.workspace.id;
      } else if (!focusedWorkspace && !ws.workspace.urgent) {
        group->setOpacity(m_configOptions.inactiveGroupOpacity);
      }

      if (inlineBadge && m_showWorkspaceLabel) {
        const float inlineBadgeFontSize = workspaceLabelSize > 0.0F
            ? std::round(workspaceLabelSize * m_contentScale)
            : std::round(Style::fontSizeCaption * 0.85F * fontScale());
        const float inlineBadgeHeight = std::round(std::max(10.0F, iconSize - (Style::spaceXs * m_contentScale)));
        WorkspaceDiscSize disc;
        if (workspaceLabelSize > 0.0F) {
          // Custom size: grow the inline badge with the text, capped at the tile cross budget so it
          // still fits the capsule alongside the icons.
          disc = customBadgeDiscSize(
              renderer, ws.label, inlineBadgeFontSize, inlineBadgeHeight, tileCrossLimit, m_contentScale, labelFont
          );
        } else {
          disc = measureWorkspaceDiscSize(
              renderer, ws.label, inlineBadgeFontSize, inlineBadgeHeight, m_contentScale, labelFont
          );
          disc.height = inlineBadgeHeight;
          disc.width = std::round(std::max(inlineBadgeHeight, disc.width));
        }
        if (m_vertical) {
          disc = clampWorkspaceDiscToCrossLimit(disc, externalBadgeCrossLimit);
        }
        dragGroup.label = group->addChild(createWorkspaceBadge(ws, disc, true));
      }

      if (emptyWorkspace) {
        if (!inlineBadge || !m_showWorkspaceLabel) {
          auto switcher = ui::inputArea({});
          switcher->setFrameSize(tileSize, tileSize);
          switcher->setAcceptedButtons(InputArea::buttonMask(BTN_LEFT));
          auto wsCopy = ws.workspace;
          wl_output* const wsHost = workspaceHostOutput(ws);
          switcher->setOnClick([this, wsCopy, wsHost](const InputArea::PointerData& data) {
            if (data.button == BTN_LEFT) {
              m_platform.activateWorkspace(wsHost, wsCopy);
            }
          });
          group->addChild(std::move(switcher));
        } else {
          // Inline badge is clickable; reserve tile cross extent so empty groups match occupied ones.
          if (m_vertical) {
            group->setMinWidth(groupPadLeft + tileSize + groupPadRight);
          } else {
            group->setMinHeight(groupPadTop + tileSize + groupPadBottom);
          }
        }
      } else if (groupContent == WorkspaceGroupContent::Icons) {
        for (const auto* task : renderedTasks) {
          const auto cycleIt = cycleCandidatesByHandle.find(task->handleKey);
          const auto cycleKeyIt = cycleKeyByHandle.find(task->handleKey);
          const std::size_t badgeCount =
              badgeCountByHandle.contains(task->handleKey) ? badgeCountByHandle[task->handleKey] : 1;
          auto tile = createTaskTile(
              taskRefFor(*task), cycleIt != cycleCandidatesByHandle.end() ? cycleIt->second : std::vector<TaskRef>{},
              cycleKeyIt != cycleKeyByHandle.end() ? cycleKeyIt->second : std::string{}, badgeCount
          );
          dragGroup.tiles.emplace_back(tile.get(), task->exactWindowId);
          group->addChild(std::move(tile));
        }
      } else {
        group->addChild(createWorkspaceWindowSummary(ws, tasks));
      }

      if (externalBadge) {
        // The group already has its content laid out; measure its real box (which
        // includes groupPad padding and the capsule border) so the badge is
        // centered against the actual group extent, not the tileSize approximation.
        const auto groupSize = group->measure(renderer, {});
        const WorkspaceDiscSize disc = *externalBadgeDisc;
        const auto badgePos = externalBadgePosition(
            m_workspaceLabelPlacement, m_vertical, groupSize.width, groupSize.height, disc.width, disc.height,
            groupOutlineInset
        );
        // The external badge floats over the group as an overlay. Make it click-through
        // (hit-test invisible, no hover) so pointer events reach the app icons beneath it;
        // hence hover=false. Workspace switching is still available via scroll and the
        // Workspaces widget. The inline (Inside) placement keeps its own clickable badge.
        auto badge = createWorkspaceBadge(ws, disc, false);
        badge->setParticipatesInLayout(false);
        badge->setHitTestVisible(false);
        badge->setPosition(badgePos.left, badgePos.top);
        badge->layout(renderer);
        dragGroup.label = group->addChild(std::move(badge));
      }

      m_windowDragGroups.push_back(std::move(dragGroup));
      m_taskStrip->addChild(std::move(group));
    }
    std::erase_if(m_groupedAppCycleCursor, [&](const auto& item) { return !cycleKeysThisFrame.contains(item.first); });
    return;
  }
  m_taskStrip->setPadding(0.0F, 0.0F, 0.0F, 0.0F);
  m_taskStrip->setGap(tileGap);
  m_tilePitchMain = (m_vertical ? tileSize : tileWidthWithTitle) + tileGap;
  std::unordered_set<std::string> pinnedCycleKeysThisFrame;
  for (std::size_t i = 0; i < m_tasks.size(); ++i) {
    const auto& task = m_tasks[i];
    if (task.pinned && task.running && task.instanceCount > 1) {
      pinnedCycleKeysThisFrame.insert(!task.desktopEntryId.empty() ? task.desktopEntryId : task.idLower);
    }
    const std::size_t badgeCount = task.pinned ? std::max<std::size_t>(1, task.instanceCount) : 1;
    m_taskStrip->addChild(createTaskTile(TaskRef{.index = i, .generation = m_taskGeneration}, {}, {}, badgeCount));
  }
  std::erase_if(m_groupedAppCycleCursor, [&](const auto& item) {
    return !pinnedCycleKeysThisFrame.contains(item.first);
  });
}

void TaskbarWidget::updateModels() {

  syncWorkspaceGroupingCapability();

  const auto desktopVersion = desktopEntriesVersion();
  if (desktopVersion != m_desktopEntriesVersion) {
    buildDesktopIconIndex();
  }

  const auto active = m_platform.activeToplevel();
  const auto* activeHandle = active.has_value() ? active->handle : nullptr;
  const auto focusedCompositorWindowId = m_platform.focusedCompositorWindowId();

  wl_output* const topFilter = toplevelOutputFilter();
  const auto assignmentMode = m_platform.taskbarAssignmentMode();
  std::vector<WorkspaceModel> nextWorkspaces;
  std::unordered_map<std::string, std::vector<std::string>> runningByWorkspace;
  std::vector<WorkspaceWindowAssignment> workspaceAssignments;

  {
    // Always load compositor workspace layout so flat-strip tile order can track window moves.
    nextWorkspaces.reserve(32);
    std::unordered_map<wl_output*, int> monitorOrdinal;
    int nextOrdinal = 1;
    for (const auto& wo : m_platform.outputs()) {
      if (wo.output == nullptr) {
        continue;
      }
      if (!m_showAllOutputs && wo.output != m_output) {
        continue;
      }
      monitorOrdinal.emplace(wo.output, nextOrdinal++);
    }

    for (const auto& wo : m_platform.outputs()) {
      if (wo.output == nullptr) {
        continue;
      }
      if (!m_showAllOutputs && wo.output != m_output) {
        continue;
      }
      const auto workspaces = m_platform.workspaces(wo.output);
      const auto displayKeys = m_platform.workspaceDisplayKeys(wo.output);
      const std::string keyPrefix = workspaceKeyPrefixForOutput(wo.output);
      nextWorkspaces.reserve(nextWorkspaces.size() + workspaces.size());
      for (std::size_t i = 0; i < workspaces.size(); ++i) {
        WorkspaceModel item{};
        item.workspace = workspaces[i];
        item.hostOutput = wo.output;
        const std::string fallbackLabel = workspaceLabel(item.workspace, i);
        const std::string_view displayKey = i < displayKeys.size() ? displayKeys[i] : std::string_view{};
        const std::string label = workspaceGroupLabel(item.workspace, i, displayKey, m_configOptions.labelSource);
        const std::string baseKey = compositors::isKde() && !item.workspace.id.empty()
            ? item.workspace.id
            : (i < displayKeys.size() && !displayKeys[i].empty() ? displayKeys[i] : fallbackLabel);
        item.key = keyPrefix + baseKey;
        if (useMultiOutputWorkspaceKeys()) {
          const auto ordIt = monitorOrdinal.find(wo.output);
          if (ordIt != monitorOrdinal.end()) {
            item.label = label + "\u00B7" + std::to_string(ordIt->second);
          } else {
            item.label = label;
          }
        } else {
          item.label = label;
        }
        nextWorkspaces.push_back(std::move(item));
      }
    }

    if (m_showAllOutputs) {
      for (const auto& wo : m_platform.outputs()) {
        if (wo.output == nullptr) {
          continue;
        }
        const std::string prefix = workspaceKeyPrefixForOutput(wo.output);
        const auto perApps = m_platform.appIdsByWorkspace(wo.output);
        for (const auto& [wsKey, apps] : perApps) {
          auto& bucket = runningByWorkspace[prefix + wsKey];
          bucket.insert(bucket.end(), apps.begin(), apps.end());
        }
        auto perAssign = m_platform.workspaceWindowAssignments(wo.output);
        for (auto& row : perAssign) {
          row.workspaceKey = prefix + row.workspaceKey;
          workspaceAssignments.push_back(std::move(row));
        }
      }
    } else {
      runningByWorkspace = m_platform.appIdsByWorkspace(m_output);
      workspaceAssignments = m_platform.workspaceWindowAssignments(m_output);
    }

    std::unordered_map<std::string, std::size_t> workspaceKeyToOrder;
    for (std::size_t i = 0; i < nextWorkspaces.size(); ++i) {
      workspaceKeyToOrder[nextWorkspaces[i].key] = i;
    }

    std::ranges::stable_sort(workspaceAssignments, [&](const auto& a, const auto& b) {
      if (a.workspaceKey != b.workspaceKey) {
        const auto itA = workspaceKeyToOrder.find(a.workspaceKey);
        const auto itB = workspaceKeyToOrder.find(b.workspaceKey);
        if (itA != workspaceKeyToOrder.end() && itB != workspaceKeyToOrder.end()) {
          return itA->second < itB->second;
        }
        return a.workspaceKey < b.workspaceKey;
      }
      if (a.x != b.x) {
        return a.x < b.x;
      }
      if (a.y != b.y) {
        return a.y < b.y;
      }
      return a.windowId < b.windowId;
    });
  }

  std::vector<std::string> running = m_platform.runningAppIds(topFilter);
  if (compositors::isHyprland() || compositors::isKde()) {
    std::unordered_set<std::string> seenApps(running.begin(), running.end());
    for (const auto& row : workspaceAssignments) {
      if (!row.appId.empty() && seenApps.insert(row.appId).second) {
        running.push_back(row.appId);
      }
    }
  }
  const auto resolvedRunning = app_identity::resolveRunningApps(running, desktopEntries());

  std::vector<TaskModel> nextTasks;
  std::unordered_set<std::uintptr_t> processedHandles;
  for (const auto& run : resolvedRunning) {
    const std::string idLower = run.runningLower;
    const std::string startupLower =
        !run.entry.startupWmClass.empty() ? StringUtils::toLower(run.entry.startupWmClass) : run.runningLower;
    const std::string nameLower = !run.entry.nameLower.empty() ? run.entry.nameLower : run.runningLower;

    const auto windows = m_platform.enrichedWindowsForApp(idLower, startupLower, topFilter);
    for (const auto& window : windows) {
      const auto handleKey = taskHandleKey(window);
      if (handleKey == 0 || !processedHandles.insert(handleKey).second) {
        continue;
      }

      TaskModel task{};
      task.handleKey = handleKey;
      task.order = window.order;
      task.appId = !window.appId.empty() ? window.appId : run.runningAppId;
      task.idLower = idLower;
      task.startupWmClassLower = startupLower;
      task.nameLower = nameLower;
      task.appIdLower = StringUtils::toLower(task.appId);
      task.title = window.title;
      task.displayName = run.entry.name;
      task.active = activeHandle != nullptr && activeHandle == window.handle;
      task.firstHandle = window.handle;
      if (window.exactIdentity && !window.identifier.empty()) {
        task.workspaceWindowId = window.identifier;
        task.exactWindowId = window.identifier;
      } else if (!window.exactIdentity && !window.identifier.empty()) {
        task.workspaceWindowId = window.identifier;
      }
      resolveTaskIcon(task, run.runningAppId, run.entry.icon, window.iconName, window.iconPixels);
      task.workspaceKey = {};
      nextTasks.push_back(std::move(task));
    }
  }

  // Windows with no app id still get a task keyed by toplevel handle / window id.
  for (const auto& window : m_platform.enrichedWindowsWithoutAppId(topFilter)) {
    // Skip anonymous XWayland menu popups (no app id and no title to show).
    if (window.title.empty()) {
      continue;
    }
    const auto handleKey = taskHandleKey(window);
    if (handleKey == 0 || !processedHandles.insert(handleKey).second) {
      continue;
    }

    TaskModel task{};
    task.handleKey = handleKey;
    task.order = window.order;
    task.title = window.title;
    task.active = activeHandle != nullptr && activeHandle == window.handle;
    task.firstHandle = window.handle;
    if (window.exactIdentity && !window.identifier.empty()) {
      task.workspaceWindowId = window.identifier;
      task.exactWindowId = window.identifier;
    }
    resolveTaskIcon(task, {}, {}, window.iconName, window.iconPixels);
    nextTasks.push_back(std::move(task));
  }

  if (compositors::isKde() && nextTasks.empty()) {
    for (const auto& assignment : workspaceAssignments) {
      if (assignment.appId.empty() && assignment.windowId.empty() && assignment.title.empty()) {
        continue;
      }
      const std::string idLower = StringUtils::toLower(assignment.appId);
      std::uintptr_t handleKey = 0;
      if (!assignment.windowId.empty()) {
        handleKey = static_cast<std::uintptr_t>(std::hash<std::string>{}(assignment.windowId));
        if (handleKey == 0) {
          handleKey = 1;
        }
      }
      if (handleKey == 0) {
        handleKey = static_cast<std::uintptr_t>(
            std::hash<std::string>{}(assignment.appId + "\n" + assignment.title + "\n" + assignment.workspaceKey)
        );
        if (handleKey == 0) {
          handleKey = 1;
        }
      }
      if (!processedHandles.insert(handleKey).second) {
        continue;
      }

      TaskModel task{};
      task.handleKey = handleKey;
      task.appId = assignment.appId;
      task.idLower = idLower;
      task.startupWmClassLower = idLower;
      task.nameLower = idLower;
      task.appIdLower = idLower;
      task.title = assignment.title;
      task.workspaceWindowId = assignment.windowId;
      task.workspaceKey = assignment.workspaceKey;
      resolveTaskIcon(task, assignment.appId, {}, assignment.iconName, assignment.iconPixels);
      if (const auto entry = app_identity::findDesktopEntry(assignment.appId, desktopEntries()); entry.has_value()) {
        task.displayName = entry->name;
      }
      nextTasks.push_back(std::move(task));
    }
  }

  std::ranges::stable_sort(nextTasks, [](const TaskModel& a, const TaskModel& b) {
    if (a.order != b.order) {
      return a.order < b.order;
    }
    return a.handleKey < b.handleKey;
  });

  if (compositors::isHyprland()) {
    for (auto& task : nextTasks) {
      ToplevelInfo toplevelInfo{};
      toplevelInfo.handle = task.firstHandle;
      if (task.firstHandle == nullptr) {
        toplevelInfo.extHandle = reinterpret_cast<ext_foreign_toplevel_handle_v1*>(task.handleKey);
      }
      if (const auto mappedId = m_platform.compositorWindowIdForToplevelInfo(toplevelInfo); mappedId.has_value()) {
        task.workspaceWindowId = *mappedId;
      } else if (toplevelInfo.extHandle != nullptr) {
        task.workspaceWindowId.clear();
      }
      if (!task.active
          && focusedCompositorWindowId.has_value()
          && !task.workspaceWindowId.empty()
          && task.workspaceWindowId == *focusedCompositorWindowId) {
        task.active = true;
      }
    }
  }

  if (compositors::isKde()) {
    const auto activeToplevel = m_platform.activeToplevel();
    for (auto& task : nextTasks) {
      if (!task.workspaceWindowId.empty()) {
        for (const auto& row : workspaceAssignments) {
          if (row.windowId == task.workspaceWindowId) {
            task.workspaceKey = row.workspaceKey;
            break;
          }
        }
      }
      if (task.workspaceWindowId.empty()) {
        for (const auto& row : workspaceAssignments) {
          if (row.title == task.title && StringUtils::toLower(row.appId) == StringUtils::toLower(task.appId)) {
            task.workspaceWindowId = row.windowId;
            task.workspaceKey = row.workspaceKey;
            break;
          }
        }
      }
      if (!task.active && activeToplevel.has_value()) {
        const bool titleMatch = !activeToplevel->title.empty() && task.title == activeToplevel->title;
        const bool appMatch = !activeToplevel->appId.empty()
            && StringUtils::toLower(task.appId) == StringUtils::toLower(activeToplevel->appId);
        const bool idMatch = !activeToplevel->identifier.empty()
            && !task.workspaceWindowId.empty()
            && task.workspaceWindowId == activeToplevel->identifier;
        if (idMatch || (appMatch && titleMatch)) {
          task.active = true;
        }
      }
    }
  }

  if (!workspaceAssignments.empty()) {
    if (assignmentMode == TaskbarAssignmentMode::WorkspaceOccurrenceTitle) {
      std::vector<TaskbarWindowCandidate> candidates;
      candidates.reserve(nextTasks.size());
      for (const auto& task : nextTasks) {
        TaskbarWindowCandidate candidate{};
        candidate.handleKey = task.handleKey;
        candidate.title = task.title;
        auto append = [&](const std::string& value) {
          if (value.empty()) {
            return;
          }
          if (!std::ranges::contains(candidate.appIds, value)) {
            candidate.appIds.push_back(value);
          }
        };
        append(task.appIdLower);
        append(task.idLower);
        append(task.startupWmClassLower);
        append(task.nameLower);
        candidates.push_back(std::move(candidate));
      }

      std::unordered_map<std::uintptr_t, WorkspaceWindow> assignedByHandle;
      if (m_showAllOutputs) {
        for (const auto& wo : m_platform.outputs()) {
          if (wo.output == nullptr) {
            continue;
          }
          const auto part = m_platform.assignTaskbarWindows(candidates, wo.output);
          const std::string prefix = workspaceKeyPrefixForOutput(wo.output);
          for (const auto& [handleKey, assigned] : part) {
            WorkspaceWindow copy = assigned;
            if (!prefix.empty()) {
              copy.workspaceKey = prefix + copy.workspaceKey;
            }
            assignedByHandle[handleKey] = std::move(copy);
          }
        }
      } else {
        assignedByHandle = m_platform.assignTaskbarWindows(candidates, m_output);
      }
      std::vector<bool> representedAssignments(workspaceAssignments.size(), false);

      for (auto& task : nextTasks) {
        const auto assignedIt = assignedByHandle.find(task.handleKey);
        if (assignedIt == assignedByHandle.end()) {
          continue;
        }

        const auto& assigned = assignedIt->second;
        task.workspaceKey = assigned.workspaceKey;
        task.workspaceWindowId = assigned.windowId;

        for (std::size_t assignmentIndex = 0; assignmentIndex < workspaceAssignments.size(); ++assignmentIndex) {
          if (representedAssignments[assignmentIndex]) {
            continue;
          }
          const auto& assignment = workspaceAssignments[assignmentIndex];
          if (assignment.workspaceKey != assigned.workspaceKey) {
            continue;
          }
          if (!assigned.windowId.empty() && assignment.windowId != assigned.windowId) {
            continue;
          }
          if (StringUtils::toLower(assignment.appId) != task.appIdLower
              && StringUtils::toLower(assignment.appId) != task.idLower
              && StringUtils::toLower(assignment.appId) != task.startupWmClassLower
              && StringUtils::toLower(assignment.appId) != task.nameLower
              && (!assignment.appId.empty()
                  || !isOrphanAppIdentity(
                      task.appId, task.appIdLower, task.idLower, task.startupWmClassLower, task.nameLower
                  ))) {
            continue;
          }

          if (!assigned.title.empty() && !assignment.title.empty() && assignment.title != assigned.title) {
            continue;
          }
          if (assignment.appId.empty()
              && !assignment.title.empty()
              && !task.title.empty()
              && assignment.title != task.title) {
            continue;
          }
          task.workspaceOrder = assignmentIndex;
          representedAssignments[assignmentIndex] = true;
          break;
        }
      }

      auto syntheticTaskKey = [](const WorkspaceWindowAssignment& assignment, std::size_t index) {
        return syntheticAssignmentHandleKey(assignment, index);
      };

      if (m_groupByWorkspace) {
        for (std::size_t i = 0; i < workspaceAssignments.size(); ++i) {
          if (representedAssignments[i]) {
            continue;
          }

          const auto& assignment = workspaceAssignments[i];
          if (assignment.workspaceKey.empty()) {
            continue;
          }
          if (assignment.appId.empty() && assignment.windowId.empty()) {
            continue;
          }

          TaskModel task{};
          task.handleKey = syntheticTaskKey(assignment, i);
          task.order = static_cast<std::uint64_t>(std::numeric_limits<std::int32_t>::max()) + i;
          task.appId = assignment.appId;
          task.idLower = StringUtils::toLower(task.appId);
          task.startupWmClassLower = task.idLower;
          task.nameLower = task.idLower;
          task.appIdLower = task.idLower;
          task.title = assignment.title;
          resolveTaskIcon(task, task.appId, {}, assignment.iconName, assignment.iconPixels);
          task.workspaceKey = assignment.workspaceKey;
          task.workspaceWindowId = assignment.windowId;
          task.workspaceOrder = i;
          nextTasks.push_back(std::move(task));
        }
      }
    } else {
      std::unordered_map<std::uintptr_t, std::string> previousWorkspaceByHandle;
      std::unordered_map<std::uintptr_t, std::string> previousWorkspaceWindowByHandle;
      previousWorkspaceByHandle.reserve(m_tasks.size());
      previousWorkspaceWindowByHandle.reserve(m_tasks.size());
      for (const auto& task : m_tasks) {
        if (!task.workspaceKey.empty()) {
          previousWorkspaceByHandle[task.handleKey] = task.workspaceKey;
        }
        if (!task.workspaceWindowId.empty()) {
          previousWorkspaceWindowByHandle[task.handleKey] = task.workspaceWindowId;
        }
      }
      for (auto& task : nextTasks) {
        if (task.workspaceWindowId.empty()) {
          const auto previousWindow = previousWorkspaceWindowByHandle.find(task.handleKey);
          if (previousWindow != previousWorkspaceWindowByHandle.end()) {
            task.workspaceWindowId = previousWindow->second;
          }
        }
      }
      std::unordered_map<std::string, const WorkspaceModel*> workspaceByAnyKey;
      workspaceByAnyKey.reserve(std::max<std::size_t>(m_workspaces.size(), nextWorkspaces.size()) * 3);
      for (const auto& ws : nextWorkspaces) {
        workspaceByAnyKey.emplace(ws.key, &ws);
        if (!ws.workspace.id.empty()) {
          workspaceByAnyKey.emplace(ws.workspace.id, &ws);
        }
        if (!ws.workspace.name.empty()) {
          workspaceByAnyKey.emplace(ws.workspace.name, &ws);
        }
      }
      auto isTransientWorkspace = [&](const std::string& workspaceKey) {
        const auto it = workspaceByAnyKey.find(workspaceKey);
        if (it == workspaceByAnyKey.end() || it->second == nullptr) {
          return false;
        }
        const auto& workspace = it->second->workspace;
        return !workspace.active && !workspace.occupied;
      };

      std::vector<bool> used(workspaceAssignments.size(), false);
      auto windowIdsMatch = [](std::string_view lhs, std::string_view rhs) {
        if (lhs.empty() || rhs.empty()) {
          return false;
        }
        if (lhs == rhs) {
          return true;
        }
        return compositors::isHyprland() && compositors::hyprland::windowIdsEqual(lhs, rhs);
      };
      auto assignmentIndexForWindowId = [&](std::string_view windowId) -> std::optional<std::size_t> {
        if (windowId.empty()) {
          return std::nullopt;
        }
        for (std::size_t i = 0; i < workspaceAssignments.size(); ++i) {
          if (windowIdsMatch(workspaceAssignments[i].windowId, windowId)) {
            return i;
          }
        }
        return std::nullopt;
      };
      auto matchesApp = [&](const TaskModel& task, const WorkspaceWindowAssignment& assignment) {
        if (assignment.appId.empty()) {
          return isOrphanAppIdentity(
              task.appId, task.appIdLower, task.idLower, task.startupWmClassLower, task.nameLower
          );
        }
        if (isOrphanAppIdentity(task.appId, task.appIdLower, task.idLower, task.startupWmClassLower, task.nameLower)) {
          return false;
        }
        const std::string assignmentAppLower = StringUtils::toLower(assignment.appId);
        return assignmentAppLower == task.appIdLower
            || assignmentAppLower == task.idLower
            || assignmentAppLower == task.startupWmClassLower
            || assignmentAppLower == task.nameLower;
      };

      // Prefer compositor window ids that actually appear in the assignment list
      // (Hyprland address mapping). Unrelated identifiers (e.g. ext-toplevel tokens)
      // must not block later title matching or icons disappear from workspace groups.
      for (auto& task : nextTasks) {
        const std::string_view bindingWindowId = workspaceBindingWindowId(task);
        if (bindingWindowId.empty() || !task.workspaceKey.empty()) {
          continue;
        }
        const auto index = assignmentIndexForWindowId(bindingWindowId);
        if (!index.has_value() || used[*index]) {
          continue;
        }
        const auto& assignment = workspaceAssignments[*index];
        task.workspaceKey = assignment.workspaceKey;
        task.workspaceWindowId = assignment.windowId;
        task.workspaceOrder = *index;
        used[*index] = true;
      }

      // Bind focused compositor window id to the active toplevel before title match.
      if (focusedCompositorWindowId.has_value()) {
        if (const auto index = assignmentIndexForWindowId(*focusedCompositorWindowId);
            index.has_value() && !used[*index]) {
          TaskModel* activeTask = nullptr;
          for (auto& task : nextTasks) {
            if (task.active) {
              activeTask = &task;
              break;
            }
          }
          if (activeTask != nullptr && matchesApp(*activeTask, workspaceAssignments[*index])) {
            const auto& assignment = workspaceAssignments[*index];
            activeTask->workspaceKey = assignment.workspaceKey;
            activeTask->workspaceWindowId = assignment.windowId;
            activeTask->workspaceOrder = *index;
            used[*index] = true;
          }
        }
      }

      auto assignMatch = [&](TaskModel& task, bool requireTitle,
                             const std::function<bool(const WorkspaceWindowAssignment&)>& extraPredicate) -> bool {
        if (!task.exactWindowId.empty()) {
          return false;
        }
        if (const auto existing = assignmentIndexForWindowId(task.workspaceWindowId); existing.has_value()) {
          if (!used[*existing] && extraPredicate(workspaceAssignments[*existing])) {
            const auto& assignment = workspaceAssignments[*existing];
            task.workspaceKey = assignment.workspaceKey;
            task.workspaceWindowId = assignment.windowId;
            task.workspaceOrder = *existing;
            used[*existing] = true;
            return true;
          }
          // This id is a real compositor window; do not rebind via title to another one.
          return false;
        }
        for (std::size_t i = 0; i < workspaceAssignments.size(); ++i) {
          if (used[i]) {
            continue;
          }
          const auto& assignment = workspaceAssignments[i];
          if (!matchesApp(task, assignment)) {
            continue;
          }
          if (requireTitle && assignment.title.empty()) {
            continue;
          }
          if (requireTitle && assignment.title != task.title) {
            continue;
          }
          const auto previous = previousWorkspaceByHandle.find(task.handleKey);
          if (previous != previousWorkspaceByHandle.end()
              && assignment.workspaceKey != previous->second
              && isTransientWorkspace(assignment.workspaceKey)) {
            continue;
          }
          if (!extraPredicate(assignment)) {
            continue;
          }
          task.workspaceKey = assignment.workspaceKey;
          task.workspaceWindowId = assignment.windowId;
          task.workspaceOrder = i;
          used[i] = true;
          return true;
        }
        return false;
      };

      for (auto& task : nextTasks) {
        if (!task.workspaceKey.empty() || !task.exactWindowId.empty()) {
          continue;
        }
        const auto previous = previousWorkspaceWindowByHandle.find(task.handleKey);
        if (previous == previousWorkspaceWindowByHandle.end()) {
          continue;
        }
        for (std::size_t i = 0; i < workspaceAssignments.size(); ++i) {
          if (used[i]) {
            continue;
          }
          const auto& assignment = workspaceAssignments[i];
          if (!windowIdsMatch(assignment.windowId, previous->second) || !matchesApp(task, assignment)) {
            continue;
          }
          task.workspaceKey = assignment.workspaceKey;
          task.workspaceWindowId = assignment.windowId;
          task.workspaceOrder = i;
          used[i] = true;
          break;
        }
      }

      for (auto& task : nextTasks) {
        if (!task.workspaceKey.empty() || !task.exactWindowId.empty()) {
          continue;
        }
        const auto previous = previousWorkspaceByHandle.find(task.handleKey);
        if (previous == previousWorkspaceByHandle.end()) {
          continue;
        }
        assignMatch(task, true, [&](const WorkspaceWindowAssignment& assignment) {
          return assignment.workspaceKey == previous->second;
        });
      }

      for (auto& task : nextTasks) {
        if (!task.workspaceKey.empty() || !task.exactWindowId.empty()) {
          continue;
        }
        const auto previous = previousWorkspaceByHandle.find(task.handleKey);
        if (previous == previousWorkspaceByHandle.end()) {
          continue;
        }
        assignMatch(task, false, [&](const WorkspaceWindowAssignment& assignment) {
          return assignment.workspaceKey == previous->second;
        });
      }

      for (auto& task : nextTasks) {
        if (!task.workspaceKey.empty()) {
          continue;
        }
        assignMatch(task, true, [](const WorkspaceWindowAssignment&) { return true; });
      }

      for (auto& task : nextTasks) {
        if (!task.workspaceKey.empty() || !task.exactWindowId.empty()) {
          continue;
        }
        // Real compositor window id already present in assignments; leave it alone.
        if (assignmentIndexForWindowId(task.workspaceWindowId).has_value()) {
          continue;
        }

        std::optional<std::size_t> matchIndex;
        for (std::size_t i = 0; i < workspaceAssignments.size(); ++i) {
          if (used[i]) {
            continue;
          }
          const auto& assignment = workspaceAssignments[i];
          if (!matchesApp(task, assignment)) {
            continue;
          }
          const auto previous = previousWorkspaceByHandle.find(task.handleKey);
          if (previous != previousWorkspaceByHandle.end()
              && assignment.workspaceKey != previous->second
              && isTransientWorkspace(assignment.workspaceKey)) {
            continue;
          }
          if (matchIndex.has_value()) {
            matchIndex = std::nullopt;
            break;
          }
          matchIndex = i;
        }

        if (matchIndex.has_value()) {
          task.workspaceKey = workspaceAssignments[*matchIndex].workspaceKey;
          task.workspaceWindowId = workspaceAssignments[*matchIndex].windowId;
          task.workspaceOrder = *matchIndex;
          used[*matchIndex] = true;
        }
      }

      for (auto& task : nextTasks) {
        if (!task.exactWindowId.empty()
            || task.workspaceKey.empty()
            || task.workspaceOrder != std::numeric_limits<std::uint64_t>::max()) {
          continue;
        }

        for (std::size_t i = 0; i < workspaceAssignments.size(); ++i) {
          if (used[i]) {
            continue;
          }
          const auto& assignment = workspaceAssignments[i];
          const std::string assignmentAppLower = StringUtils::toLower(assignment.appId);
          if (assignment.appId.empty()) {
            if (!isOrphanAppIdentity(
                    task.appId, task.appIdLower, task.idLower, task.startupWmClassLower, task.nameLower
                )) {
              continue;
            }
          } else if (
              assignmentAppLower != task.appIdLower
              && assignmentAppLower != task.idLower
              && assignmentAppLower != task.startupWmClassLower
              && assignmentAppLower != task.nameLower
          ) {
            continue;
          }
          if (assignment.workspaceKey != task.workspaceKey) {
            continue;
          }

          task.workspaceOrder = i;
          task.workspaceWindowId = assignment.windowId;
          used[i] = true;
          break;
        }
      }

      // Active indicator follows the focused compositor window id when bound.
      if (focusedCompositorWindowId.has_value()) {
        TaskModel* focusedTask = nullptr;
        for (auto& task : nextTasks) {
          const std::string_view activationWindowId = !task.exactWindowId.empty()
              ? std::string_view(task.exactWindowId)
              : std::string_view(task.workspaceWindowId);
          if (!activationWindowId.empty() && windowIdsMatch(activationWindowId, *focusedCompositorWindowId)) {
            focusedTask = &task;
            break;
          }
        }
        if (focusedTask != nullptr) {
          for (auto& task : nextTasks) {
            task.active = (&task == focusedTask);
          }
        }
      }

      // Rebuild workspaceOrder from assignment stream order every frame so
      // left/right reorders are reflected even when toplevel `order` is static.
      std::unordered_set<std::string> currentAssignmentWindowIds;
      currentAssignmentWindowIds.reserve(workspaceAssignments.size());
      for (const auto& assignment : workspaceAssignments) {
        if (!assignment.windowId.empty()) {
          currentAssignmentWindowIds.insert(assignment.windowId);
        }
      }
      for (auto& task : nextTasks) {
        task.workspaceOrder = std::numeric_limits<std::uint64_t>::max();
      }
      std::vector<bool> orderClaimed(nextTasks.size(), false);
      std::unordered_set<std::string> claimedWindowIds;
      for (std::size_t taskIndex = 0; taskIndex < nextTasks.size(); ++taskIndex) {
        auto& task = nextTasks[taskIndex];
        const std::string_view bindingWindowId = workspaceBindingWindowId(task);
        if (bindingWindowId.empty()) {
          continue;
        }
        for (std::size_t assignmentIndex = 0; assignmentIndex < workspaceAssignments.size(); ++assignmentIndex) {
          const auto& assignment = workspaceAssignments[assignmentIndex];
          if (assignment.windowId != bindingWindowId || (task.exactWindowId.empty() && !matchesApp(task, assignment))) {
            continue;
          }
          task.workspaceKey = assignment.workspaceKey;
          task.workspaceOrder = assignmentIndex;
          orderClaimed[taskIndex] = true;
          claimedWindowIds.insert(assignment.windowId);
          break;
        }
      }
      for (std::size_t assignmentIndex = 0; assignmentIndex < workspaceAssignments.size(); ++assignmentIndex) {
        const auto& assignment = workspaceAssignments[assignmentIndex];
        if (!assignment.windowId.empty() && claimedWindowIds.contains(assignment.windowId)) {
          continue;
        }
        const std::string assignmentAppLower = StringUtils::toLower(assignment.appId);

        auto appMatches = [&](const TaskModel& task) {
          if (assignment.appId.empty()) {
            return isOrphanAppIdentity(
                task.appId, task.appIdLower, task.idLower, task.startupWmClassLower, task.nameLower
            );
          }
          if (isOrphanAppIdentity(
                  task.appId, task.appIdLower, task.idLower, task.startupWmClassLower, task.nameLower
              )) {
            return false;
          }
          return assignmentAppLower == task.appIdLower
              || assignmentAppLower == task.idLower
              || assignmentAppLower == task.startupWmClassLower
              || assignmentAppLower == task.nameLower;
        };

        auto tryClaim = [&](bool requireWorkspace, bool requireTitle) -> bool {
          for (std::size_t i = 0; i < nextTasks.size(); ++i) {
            auto& task = nextTasks[i];
            if (orderClaimed[i] || !task.exactWindowId.empty() || !appMatches(task)) {
              continue;
            }
            if (!task.workspaceWindowId.empty() && !currentAssignmentWindowIds.contains(task.workspaceWindowId)) {
              continue;
            }
            if (requireWorkspace && task.workspaceKey != assignment.workspaceKey) {
              continue;
            }
            if (requireTitle && !assignment.title.empty() && assignment.title != task.title) {
              continue;
            }
            if (task.workspaceKey.empty()) {
              task.workspaceKey = assignment.workspaceKey;
            }
            task.workspaceWindowId = assignment.windowId;
            task.workspaceOrder = assignmentIndex;
            orderClaimed[i] = true;
            if (!assignment.windowId.empty()) {
              claimedWindowIds.insert(assignment.windowId);
            }
            return true;
          }
          return false;
        };

        if (tryClaim(true, true)) {
          continue;
        }
        if (tryClaim(true, false)) {
          continue;
        }
        if (tryClaim(false, true)) {
          continue;
        }
        tryClaim(false, false);
      }
    }

    if (compositors::isHyprland()) {
      std::unordered_set<std::string> representedWindowIds;
      representedWindowIds.reserve(nextTasks.size());
      for (const auto& task : nextTasks) {
        if (!task.workspaceWindowId.empty()) {
          representedWindowIds.insert(task.workspaceWindowId);
        }
      }

      for (std::size_t i = 0; i < workspaceAssignments.size(); ++i) {
        const auto& assignment = workspaceAssignments[i];
        if (assignment.appId.empty()) {
          continue;
        }
        if (!assignment.windowId.empty()) {
          if (representedWindowIds.contains(assignment.windowId)) {
            continue;
          }
          if (m_platform.isCompositorWindowIdKnown(assignment.windowId)) {
            continue;
          }
        }

        TaskModel task{};
        task.handleKey = syntheticAssignmentHandleKey(assignment, i);
        task.order = static_cast<std::uint64_t>(std::numeric_limits<std::int32_t>::max()) + i;
        task.appId = assignment.appId;
        task.idLower = StringUtils::toLower(task.appId);
        task.startupWmClassLower = task.idLower;
        task.nameLower = task.idLower;
        task.appIdLower = task.idLower;
        task.title = assignment.title;
        resolveTaskIcon(task, task.appId, {}, assignment.iconName, assignment.iconPixels);
        task.workspaceKey = assignment.workspaceKey;
        task.workspaceWindowId = assignment.windowId;
        task.workspaceOrder = i;
        nextTasks.push_back(std::move(task));
        if (!assignment.windowId.empty()) {
          representedWindowIds.insert(assignment.windowId);
        }
      }
    }

    // Compositor-agnostic: workspace windows with no app id become their own tasks.
    {
      std::unordered_set<std::string> representedWindowIds;
      representedWindowIds.reserve(nextTasks.size());
      std::unordered_set<std::uintptr_t> representedHandles;
      representedHandles.reserve(nextTasks.size());
      for (const auto& task : nextTasks) {
        if (!task.workspaceWindowId.empty()) {
          representedWindowIds.insert(task.workspaceWindowId);
        }
        representedHandles.insert(task.handleKey);
      }

      for (std::size_t i = 0; i < workspaceAssignments.size(); ++i) {
        const auto& assignment = workspaceAssignments[i];
        if (!assignment.appId.empty() || assignment.windowId.empty()) {
          continue;
        }
        // Same empty-title skip as the foreign-toplevel orphan path above.
        if (assignment.title.empty()) {
          continue;
        }
        if (representedWindowIds.contains(assignment.windowId)) {
          continue;
        }

        const std::uintptr_t handleKey = syntheticAssignmentHandleKey(assignment, i);
        if (!representedHandles.insert(handleKey).second) {
          continue;
        }

        TaskModel task{};
        task.handleKey = handleKey;
        task.order = static_cast<std::uint64_t>(std::numeric_limits<std::int32_t>::max()) + i;
        task.title = assignment.title;
        resolveTaskIcon(task, {}, {}, assignment.iconName, assignment.iconPixels);
        task.workspaceKey = assignment.workspaceKey;
        task.workspaceWindowId = assignment.windowId;
        if (m_platform.hasExactWindowIdentity()) {
          task.exactWindowId = assignment.windowId;
          task.active = focusedCompositorWindowId.has_value() && assignment.windowId == *focusedCompositorWindowId;
        }
        task.workspaceOrder = i;
        nextTasks.push_back(std::move(task));
        representedWindowIds.insert(assignment.windowId);
      }
    }
  }

  if (workspaceAssignments.empty() && !runningByWorkspace.empty()) {
    std::unordered_map<std::uintptr_t, std::string> workspaceByHandle;
    std::unordered_map<std::string, std::size_t> appOccurrence;
    for (const auto& ws : nextWorkspaces) {
      const auto byKey = runningByWorkspace.find(ws.key);
      const auto byName = runningByWorkspace.find(ws.workspace.name);
      const auto byId = runningByWorkspace.find(ws.workspace.id);
      const auto* list = byKey != runningByWorkspace.end()
          ? &byKey->second
          : (byName != runningByWorkspace.end() ? &byName->second
                                                : (byId != runningByWorkspace.end() ? &byId->second : nullptr));
      if (list == nullptr) {
        continue;
      }
      for (const auto& appId : *list) {
        const std::string appLower = StringUtils::toLower(appId);
        const std::string startupWmClassLower = StringUtils::toLower(appId);
        const auto windows = m_platform.enrichedWindowsForApp(appLower, startupWmClassLower, topFilter);
        if (windows.empty()) {
          continue;
        }
        const std::size_t index = appOccurrence[appLower]++;
        if (index < windows.size()) {
          workspaceByHandle[reinterpret_cast<std::uintptr_t>(windows[index].handle)] = ws.key;
        }
      }
    }
    for (auto& task : nextTasks) {
      if (const auto it = workspaceByHandle.find(task.handleKey);
          task.workspaceKey.empty() && it != workspaceByHandle.end()) {
        task.workspaceKey = it->second;
      }
    }
  }

  std::unordered_map<std::uintptr_t, std::string> previousWorkspaceByHandle;
  previousWorkspaceByHandle.reserve(m_tasks.size());
  for (const auto& task : m_tasks) {
    if (!task.workspaceKey.empty()) {
      previousWorkspaceByHandle[task.handleKey] = task.workspaceKey;
    }
  }
  const bool hasStableWorkspaceWindowAssignments =
      std::ranges::any_of(workspaceAssignments, [](const WorkspaceWindowAssignment& assignment) {
        return !assignment.windowId.empty();
      });
  if (assignmentMode != TaskbarAssignmentMode::WorkspaceOccurrenceTitle && !hasStableWorkspaceWindowAssignments) {
    std::unordered_set<std::uintptr_t> seenHandles;
    seenHandles.reserve(nextTasks.size());
    for (auto& task : nextTasks) {
      seenHandles.insert(task.handleKey);
      const auto previous = previousWorkspaceByHandle.find(task.handleKey);
      if (previous == previousWorkspaceByHandle.end() || previous->second.empty() || task.workspaceKey.empty()) {
        m_pendingWorkspaceTransitions.erase(task.handleKey);
        continue;
      }
      if (task.workspaceKey == previous->second || std::chrono::steady_clock::now() < m_movesExpectedUntil) {
        m_pendingWorkspaceTransitions.erase(task.handleKey);
        continue;
      }

      auto& pending = m_pendingWorkspaceTransitions[task.handleKey];
      if (pending.targetWorkspaceKey != task.workspaceKey) {
        pending.targetWorkspaceKey = task.workspaceKey;
        pending.votes = 1;
      } else if (pending.votes < 255) {
        ++pending.votes;
      }

      if (pending.votes < 2) {
        task.workspaceKey = previous->second;
      } else {
        m_pendingWorkspaceTransitions.erase(task.handleKey);
      }
    }

    for (auto it = m_pendingWorkspaceTransitions.begin(); it != m_pendingWorkspaceTransitions.end();) {
      if (!seenHandles.contains(it->first)) {
        it = m_pendingWorkspaceTransitions.erase(it);
      } else {
        ++it;
      }
    }
  } else {
    m_pendingWorkspaceTransitions.clear();
    for (auto& task : nextTasks) {
      if (!task.workspaceKey.empty()) {
        continue;
      }
      const auto previous = previousWorkspaceByHandle.find(task.handleKey);
      if (previous != previousWorkspaceByHandle.end() && !previous->second.empty()) {
        task.workspaceKey = previous->second;
      }
    }
  }

  if (!m_configOptions.hiddenWorkspaces.empty() && !nextWorkspaces.empty()) {
    const auto& hiddenNames = m_configOptions.hiddenWorkspaces;
    // Hidden workspaces still show while active, so switching to one keeps its windows visible.
    const auto isHidden = [&hiddenNames](const WorkspaceModel& wsm) {
      return !wsm.workspace.active
          && !wsm.workspace.name.empty()
          && std::ranges::find(hiddenNames, wsm.workspace.name) != hiddenNames.end();
    };
    std::erase_if(nextTasks, [&](const TaskModel& t) {
      return std::ranges::any_of(nextWorkspaces, [&](const WorkspaceModel& wsm) {
        return isHidden(wsm) && taskInWorkspaceGroup(t, wsm);
      });
    });
    std::erase_if(nextWorkspaces, isHidden);
  }

  if (m_onlyActiveWorkspace && !nextWorkspaces.empty()) {
    std::unordered_set<std::string> activeKeys;
    activeKeys.reserve(nextWorkspaces.size() * 3);
    for (const auto& wsm : nextWorkspaces) {
      if (wsm.workspace.active) {
        activeKeys.insert(wsm.key);
        if (!wsm.workspace.id.empty()) {
          activeKeys.insert(wsm.workspace.id);
        }
        if (!wsm.workspace.name.empty()) {
          activeKeys.insert(wsm.workspace.name);
        }
      }
    }
    if (!activeKeys.empty()) {
      std::erase_if(nextTasks, [&activeKeys](const TaskModel& t) {
        return !t.workspaceKey.empty() && !activeKeys.contains(t.workspaceKey);
      });
      if (m_groupByWorkspace) {
        std::erase_if(nextWorkspaces, [](const WorkspaceModel& wsm) { return !wsm.workspace.active; });
      }
    }
  }

  if (m_groupByWorkspace && m_hideEmptyWorkspaces && !nextWorkspaces.empty()) {
    m_allWorkspaces = nextWorkspaces;
    const auto workspaceHasTask = [](const WorkspaceModel& wsm, const std::vector<TaskModel>& tasks) {
      return std::ranges::any_of(tasks, [&](const auto& t) { return taskInWorkspaceGroup(t, wsm); });
    };
    std::erase_if(nextWorkspaces, [&](const WorkspaceModel& wsm) {
      return !wsm.workspace.active && !workspaceHasTask(wsm, nextTasks);
    });
  } else {
    m_allWorkspaces.clear();
  }

  for (auto& task : nextTasks) {
    task.minimizeState = m_platform.windowMinimizeState(toplevelInfoForTask(task));
    task.minimizedCount = task.minimizeState.has_value() && task.minimizeState->minimized ? 1U : 0U;
    if (task.minimizedCount > 0) {
      task.active = false;
    }
  }

  if (!m_groupByWorkspace) {
    nextWorkspaces.clear();
    m_allWorkspaces.clear();
    std::ranges::stable_sort(nextTasks, [](const TaskModel& a, const TaskModel& b) {
      if (a.workspaceOrder != b.workspaceOrder) {
        return a.workspaceOrder < b.workspaceOrder;
      }
      if (a.order != b.order) {
        return a.order < b.order;
      }
      return a.handleKey < b.handleKey;
    });
    applyPinnedMerge(nextTasks);
    dropUnpinnedTasks(nextTasks, m_configOptions.showRunning);
  }
  std::erase_if(nextTasks, [this](const TaskModel& task) { return !showsWindow(task); });

  const ModelComparison comparison =
      compareModels(m_groupByWorkspace, m_tasks, m_workspaces, nextTasks, nextWorkspaces);
  if (comparison.layoutEqual) {
    m_tasks = std::move(nextTasks);
    m_workspaces = std::move(nextWorkspaces);
    if (comparison.titlesChanged || comparison.activesChanged || comparison.minimizeStatesChanged) {
      if (comparison.titlesChanged && m_titlePattern.has_value() && root() != nullptr) {
        m_rebuildPending = true; // tiles are as wide as their titles
        root()->markLayoutDirty();
      }
      bool textChanged = false;
      for (const TaskTile& tile : m_taskTiles) {
        if (tile.taskIndex >= m_tasks.size()) {
          continue;
        }
        const TaskModel& task = m_tasks[tile.taskIndex];
        if (comparison.titlesChanged) {
          if (tile.titleLabel != nullptr && tile.titleLabel->setText(tileTitle(task))) {
            textChanged = true;
          }
        }
        if ((comparison.titlesChanged || comparison.minimizeStatesChanged) && tile.area != nullptr) {
          tile.area->requestTooltipRefresh();
        }
        if (comparison.minimizeStatesChanged && tile.minimizeIndicator != nullptr) {
          tile.minimizeIndicator->setVisible(allWindowsMinimized(task));
        }
        if (comparison.activesChanged) {
          if (tile.area != nullptr) {
            float opacity = task.active ? m_activeOpacity : m_inactiveOpacity;
            if (task.pinned && !task.running) {
              opacity *= m_pinnedOpacity;
            }
            tile.area->setOpacity(opacity);
          }
          if (tile.activeIndicator != nullptr) {
            tile.activeIndicator->setVisible(task.active);
          }
        }
      }
      if (textChanged && root() != nullptr) {
        root()->markLayoutDirty();
      }
      if (comparison.activesChanged || comparison.minimizeStatesChanged) {
        requestRedraw();
      }
    }
    return;
  }
  ++m_taskGeneration;
  m_tasks = std::move(nextTasks);
  m_workspaces = std::move(nextWorkspaces);
  m_rebuildPending = true;
  if (root() != nullptr) {
    root()->markLayoutDirty();
  }
}

bool TaskbarWidget::onPointerEvent(const PointerEvent& event) {
  if (m_contextMenuPopup == nullptr || !m_contextMenuPopup->isOpen()) {
    return false;
  }
  const bool consumed = m_contextMenuPopup->onPointerEvent(event);
  if (!consumed && event.type == PointerEvent::Type::Button && event.pressed) {
    m_contextMenuPopup->close();
    return true;
  }
  return consumed;
}

void TaskbarWidget::openTaskContextMenu(const TaskModel& task, InputArea& area, const std::vector<TaskRef>& members) {
  auto* renderContext = PanelManager::instance().renderContext();
  if (renderContext == nullptr) {
    return;
  }

  wl_surface* pointerSurface = m_platform.lastPointerSurface();
  auto* layerSurface = m_platform.layerSurfaceFor(pointerSurface);
  if (layerSurface == nullptr) {
    return;
  }

  const auto windows = m_platform.enrichedWindowsForApp(task.idLower, task.startupWmClassLower, toplevelOutputFilter());
  m_contextMenuHandles.clear();
  m_contextMenuInfoWindows.clear();
  m_contextMenuPrimaryHandle = task.firstHandle;
  m_contextMenuInfoPrimary = {};

  const bool kde = compositors::isKde();
  const bool infoClose = kde || !task.exactWindowId.empty();
  if (infoClose) {
    m_contextMenuInfoWindows = windows;
    m_contextMenuInfoPrimary = ToplevelInfo{
        .title = task.title,
        .appId = task.appId,
        .identifier = !task.exactWindowId.empty() ? task.exactWindowId : task.workspaceWindowId,
        .handle = !task.exactWindowId.empty() ? nullptr : task.firstHandle,
        .exactIdentity = !task.exactWindowId.empty(),
    };
    for (const auto& window : m_contextMenuInfoWindows) {
      if (!m_contextMenuInfoPrimary.identifier.empty() && window.identifier == m_contextMenuInfoPrimary.identifier) {
        m_contextMenuInfoPrimary = window;
        break;
      }
      if (task.firstHandle != nullptr && window.handle == task.firstHandle) {
        m_contextMenuInfoPrimary = window;
        break;
      }
    }
  } else {
    m_contextMenuHandles.reserve(windows.size());
    for (const auto& window : windows) {
      if (window.handle != nullptr) {
        m_contextMenuHandles.push_back(window.handle);
      }
    }
  }

  std::vector<DesktopAction> entryActions;
  std::string entryAppName = task.idLower.empty() ? task.appId : task.idLower;
  std::string entryWorkingDir;
  bool entryTerminal = false;
  std::optional<DesktopEntry> menuEntry = desktopEntryForTask(task);
  if (menuEntry.has_value()) {
    entryActions = menuEntry->actions;
    entryAppName = menuEntry->id.empty() ? menuEntry->name : menuEntry->id;
    entryWorkingDir = menuEntry->workingDir;
    entryTerminal = menuEntry->terminal;
  } else {
    const auto& entriesIndex = desktopEntries();
    for (const auto& entry : entriesIndex) {
      if (entry.idLower == task.idLower
          || entry.idLower == task.appIdLower
          || entry.startupWmClassLower == task.idLower
          || entry.startupWmClassLower == task.startupWmClassLower
          || entry.nameLower == task.nameLower) {
        entryActions = entry.actions;
        entryAppName = entry.id.empty() ? entry.name : entry.id;
        entryWorkingDir = entry.workingDir;
        entryTerminal = entry.terminal;
        menuEntry = entry;
        break;
      }
    }
  }

  const auto infoCanClose = [](const ToplevelInfo& window) {
    return !window.identifier.empty() || !window.title.empty() || !window.appId.empty();
  };
  const bool showClose = task.running
      && (infoClose ? (infoCanClose(m_contextMenuInfoPrimary) || !m_contextMenuInfoWindows.empty())
                    : !m_contextMenuHandles.empty());
  const bool closePrimaryEnabled =
      infoClose ? infoCanClose(m_contextMenuInfoPrimary) : m_contextMenuPrimaryHandle != nullptr;
  const std::size_t closeAllCount = infoClose
      ? (m_contextMenuInfoWindows.empty() ? (closePrimaryEnabled ? 1U : 0U) : m_contextMenuInfoWindows.size())
      : m_contextMenuHandles.size();

  const bool pinAvailable = !m_groupByWorkspace && menuEntry.has_value() && !menuEntry->id.empty();
  const bool isPinned = pinAvailable && shell::dock::pinned_apps::containsEntry(pinnedConfigIds(), *menuEntry);

  std::vector<ToplevelInfo> minimizeTargets;
  if (task.pinned) {
    minimizeTargets = windows;
  } else if (!members.empty()) {
    minimizeTargets.reserve(members.size());
    for (const TaskRef member : members) {
      if (const TaskModel* candidate = resolveTask(m_tasks, member, m_taskGeneration); candidate != nullptr) {
        minimizeTargets.push_back(toplevelInfoForTask(*candidate));
      }
    }
  } else if (task.running) {
    minimizeTargets.push_back(toplevelInfoForTask(task));
  }
  struct MinimizeMenuAction {
    ToplevelInfo window;
    bool minimized = false;
  };
  std::unordered_map<std::int32_t, MinimizeMenuAction> minimizeActions;

  // IDs 0..N-1 => desktop actions, -1 => close single, -2 => close all, -4 => pin toggle.
  std::vector<ContextMenuControlEntry> entries;
  entries.reserve(entryActions.size() + 5);
  if (pinAvailable) {
    entries.push_back(
        ContextMenuControlEntry{
            .id = -4,
            .label = i18n::tr(isPinned ? "tray.menu.unpin" : "tray.menu.pin"),
            .enabled = true,
            .separator = false,
            .hasSubmenu = false,
        }
    );
  }
  if (m_titlePattern.has_value()) {
    entries.push_back(ContextMenuControlEntry{.id = kRenameEntry, .label = i18n::tr("bar.widgets.taskbar.rename")});
  }
  for (std::int32_t i = 0; i < static_cast<std::int32_t>(entryActions.size()); ++i) {
    entries.push_back(
        ContextMenuControlEntry{
            .id = i,
            .label = entryActions[static_cast<std::size_t>(i)].name,
            .enabled = true,
            .separator = false,
            .hasSubmenu = false,
        }
    );
  }
  std::int32_t minimizeId = -100;
  for (const auto& window : minimizeTargets) {
    const auto state = m_platform.windowMinimizeState(window);
    if (!state.has_value() || (!state->minimized && !state->minimizable)) {
      continue;
    }
    std::string label = i18n::tr(state->minimized ? "common.restore" : "common.minimize");
    if (minimizeTargets.size() > 1) {
      label += ": " + (window.title.empty() ? window.appId : window.title);
    }
    entries.push_back(ContextMenuControlEntry{.id = minimizeId, .label = std::move(label)});
    minimizeActions.emplace(minimizeId, MinimizeMenuAction{.window = window, .minimized = state->minimized});
    --minimizeId;
  }
  if (showClose) {
    if (!entries.empty()) {
      entries.push_back(
          ContextMenuControlEntry{.id = -3, .label = {}, .enabled = false, .separator = true, .hasSubmenu = false}
      );
    }
    entries.push_back(
        ContextMenuControlEntry{
            .id = -1,
            .label = i18n::tr("dock.actions.close"),
            .enabled = closePrimaryEnabled,
            .separator = false,
            .hasSubmenu = false,
        }
    );
    if (closeAllCount > 1) {
      entries.push_back(
          ContextMenuControlEntry{
              .id = -2,
              .label = i18n::tr("dock.actions.close-all"),
              .enabled = true,
              .separator = false,
              .hasSubmenu = false,
          }
      );
    }
  }

  if (entries.empty()) {
    return;
  }

  if (m_contextMenuPopup == nullptr) {
    m_contextMenuPopup = std::make_unique<ContextMenuPopup>(m_platform.wayland(), *renderContext);
  }
  m_contextMenuPopup->setShadowConfig(m_configService.config().shell.shadow);
  m_contextMenuPopup->setOnActivate([this, entryActions, entryAppName, entryWorkingDir, entryTerminal, menuEntry,
                                     isPinned, infoClose, minimizeActions, title = patternTitle(task),
                                     closeName = menuEntry.has_value() && !menuEntry->name.empty() ? menuEntry->name
                                                                                                   : task.appId,
                                     areaPtr = &area, pointerSurface](const ContextMenuControlEntry& entry) {
    if (entry.id == kRenameEntry) {
      // The menu is closed by now, so the pointer is on no surface yet: use the bar it opened from.
      const bool there = std::ranges::contains(m_taskTiles, areaPtr, &TaskTile::area);
      renameTitle(pointerSurface, title, there ? static_cast<const Node&>(*areaPtr) : *root());
      return;
    }
    if (const auto action = minimizeActions.find(entry.id); action != minimizeActions.end()) {
      const auto state = m_platform.windowMinimizeState(action->second.window);
      if (state.has_value()) {
        if (action->second.minimized) {
          m_platform.activateToplevelInfo(action->second.window);
        } else if (!state->minimized && state->minimizable) {
          (void)m_platform.minimizeToplevelInfo(action->second.window);
        }
      }
      return;
    }
    if (entry.id == -4) {
      if (menuEntry.has_value()) {
        setEntryPinned(*menuEntry, !isPinned);
      }
      return;
    }
    if (entry.id >= 0) {
      const auto idx = static_cast<std::size_t>(entry.id);
      if (idx < entryActions.size()) {
        const auto& action = entryActions[idx];
        auto& platform = m_platform;
        auto& configService = m_configService;
        const bool dbusActivatable = menuEntry.has_value() && menuEntry->dbusActivatable;
        DeferredCall::callLater([action, appName = entryAppName, workingDir = entryWorkingDir, terminal = entryTerminal,
                                 dbusActivatable, &platform, &configService] {
          std::string token;
          if (platform.hasXdgActivation()) {
            token = platform.requestActivationToken(nullptr);
          }
          (void)desktop_entry_launch::launchAction(
              action, appName, workingDir, terminal,
              desktop_entry_launch::LaunchOptions{
                  .activationToken = std::move(token),
                  .runAsSystemdService = configService.config().shell.launchAppsAsSystemdServices,
                  .customCommand = configService.config().shell.launchAppsCustomCommand,
                  .dbusActivatable = dbusActivatable,
                  .dbusAppId = appName,
              }
          );
        });
      }
      return;
    }
    if ((entry.id == -1 || entry.id == -2) && infoClose) {
      std::vector<std::string> windowIds;
      if (entry.id == -2) {
        for (const auto& window : m_contextMenuInfoWindows) {
          windowIds.push_back(window.identifier);
        }
      }
      if (windowIds.empty()) {
        windowIds.push_back(m_contextMenuInfoPrimary.identifier);
      }
      if (offerForceClose(closeName, windowIds)) {
        return;
      }
    }
    if (entry.id == -1) {
      if (infoClose) {
        m_platform.closeToplevelInfo(m_contextMenuInfoPrimary);
      } else if (m_contextMenuPrimaryHandle != nullptr) {
        m_platform.closeToplevel(m_contextMenuPrimaryHandle);
      }
      return;
    }
    if (entry.id == -2) {
      if (infoClose) {
        if (!m_contextMenuInfoWindows.empty()) {
          for (const auto& window : m_contextMenuInfoWindows) {
            m_platform.closeToplevelInfo(window);
          }
        } else {
          m_platform.closeToplevelInfo(m_contextMenuInfoPrimary);
        }
      } else {
        for (auto* handle : m_contextMenuHandles) {
          if (handle != nullptr) {
            m_platform.closeToplevel(handle);
          }
        }
      }
    }
  });

  m_contextMenuRequest = contextMenuRequest(area, pointerSurface);
  ContextMenuPopupRequest request = m_contextMenuRequest;
  request.entries = std::move(entries);
  m_contextMenuPopup->open(std::move(request));
}

ContextMenuPopupRequest TaskbarWidget::contextMenuRequest(const InputArea& area, wl_surface* pointerSurface) const {
  float absX = 0.0F;
  float absY = 0.0F;
  Node::absolutePosition(&area, absX, absY);
  const float anchorInset = std::round(std::max(6.0F, Style::spaceSm * m_contentScale));
  float anchorX = absX + anchorInset;
  float anchorY = absY + anchorInset;
  float anchorW = std::max(1.0F, area.width() - (anchorInset * 2.0F));
  float anchorH = std::max(1.0F, area.height() - (anchorInset * 2.0F));

  constexpr float kTaskMenuWidth = 240.0F;
  const std::int32_t gap = std::max(2, static_cast<std::int32_t>(std::lround(Style::spaceMd * m_contentScale)));

  std::optional<ContextMenuPopupPlacement> placement;
  if (m_barPosition == "top") {
    anchorY = absY + area.height() + static_cast<float>(gap);
    anchorH = 1.0F;
  } else if (m_barPosition == "bottom") {
    // Mirror top: gap from the task tile edge, not the pointer (tray still uses pointer-centered icons).
    anchorX = absX;
    anchorY = absY;
    anchorW = area.width();
    anchorH = 1.0F;
    placement = ContextMenuPopupPlacement{
        .anchor = XDG_POSITIONER_ANCHOR_TOP,
        .gravity = XDG_POSITIONER_GRAVITY_TOP,
        .offsetX = 0,
        .offsetY = -gap,
        .chromeAttachment = popup_chrome::Attachment{
            .horizontal = popup_chrome::HorizontalAttachment::Center,
            .vertical = popup_chrome::VerticalAttachment::Bottom
        },
    };
  } else if (m_barPosition == "left") {
    // Gravity-based placement instead of a width-derived anchor offset, so the menu can auto-size.
    placement = ContextMenuPopupPlacement{
        .anchor = XDG_POSITIONER_ANCHOR_RIGHT,
        .gravity = XDG_POSITIONER_GRAVITY_RIGHT,
        .offsetX = gap,
        .offsetY = 0,
        .chromeAttachment = popup_chrome::Attachment{
            .horizontal = popup_chrome::HorizontalAttachment::Left,
            .vertical = popup_chrome::VerticalAttachment::Center,
        },
    };
  } else if (m_barPosition == "right") {
    placement = ContextMenuPopupPlacement{
        .anchor = XDG_POSITIONER_ANCHOR_LEFT,
        .gravity = XDG_POSITIONER_GRAVITY_LEFT,
        .offsetX = -gap,
        .offsetY = 0,
        .chromeAttachment = popup_chrome::Attachment{
            .horizontal = popup_chrome::HorizontalAttachment::Right,
            .vertical = popup_chrome::VerticalAttachment::Center,
        },
    };
  }

  return ContextMenuPopupRequest{
      .minMenuWidth = kTaskMenuWidth * m_contentScale,
      .maxMenuWidth = Style::menuAutoMaxWidth * m_contentScale,
      .maxVisible = 12,
      .anchor =
          PopupAnchorRect{
              .x = static_cast<std::int32_t>(std::round(anchorX)),
              .y = static_cast<std::int32_t>(std::round(anchorY)),
              .width = static_cast<std::int32_t>(std::round(anchorW)),
              .height = static_cast<std::int32_t>(std::round(anchorH)),
          },
      .parent =
          PopupSurfaceParent{
              .attach = LayerShell::popupAttach(m_platform.layerSurfaceFor(pointerSurface)),
              .output = m_output,
              .keyboardGrab = m_platform.layerShell().popupKeyboardGrab(pointerSurface),
          },
      .pointerParentSurface = pointerSurface,
      .placement = placement,
  };
}

std::vector<virtual_machines::Machine> TaskbarWidget::machinesWithoutWindow() const {
  std::vector<virtual_machines::Machine> closed;
  for (const auto& machine : m_machines) {
    if (std::ranges::none_of(m_tasks, [&](const TaskModel& task) {
          return virtual_machines::isWindowOf(machine, task.title);
        })) {
      closed.push_back(machine);
    }
  }
  return closed;
}

void TaskbarWidget::listMachines(bool openMenu) {
  if (m_listingMachines) {
    return;
  }
  m_listingMachines = true;
  const process::RunCallbacks callbacks{
      .stdOut = {},
      .stdErr = {},
      .onExit = [this, alive = std::weak_ptr<void>(m_aliveGuard), openMenu,
                 surface = m_platform.lastPointerSurface()](const process::RunResult& result) {
        // On a worker thread: only the main loop may look at this widget.
        DeferredCall::callLater([this, alive, openMenu, surface,
                                 machines = virtual_machines::parse(result.out)] mutable {
          if (alive.expired()) {
            return;
          }
          m_listingMachines = false;
          m_machines = std::move(machines);
          styleMachineButton();
          if (openMenu) {
            openMachineMenu(surface);
          }
        });
      },
  };
  if (!process::runAsync(
          virtual_machines::listCommand(), callbacks, {.timeout = std::chrono::seconds(5), .maxOutputBytes = 65536}
      )) {
    m_listingMachines = false;
  }
}

void TaskbarWidget::openMachineMenu(wl_surface* pointerSurface) {
  const auto closed = machinesWithoutWindow();
  RenderContext* renderContext = PanelManager::instance().renderContext();
  if (closed.empty() || renderContext == nullptr || m_platform.layerSurfaceFor(pointerSurface) == nullptr) {
    return;
  }
  if (m_contextMenuPopup == nullptr) {
    m_contextMenuPopup = std::make_unique<ContextMenuPopup>(m_platform.wayland(), *renderContext);
  }
  m_contextMenuPopup->setShadowConfig(m_configService.config().shell.shadow);
  ContextMenuPopupRequest request = contextMenuRequest(*m_machineButton, pointerSurface);
  for (std::size_t i = 0; i < closed.size(); ++i) {
    request.entries.push_back(
        ContextMenuControlEntry{
            .id = static_cast<std::int32_t>(i),
            // The name its tile will have.
            .label = givenName(patternTitle(virtual_machines::windowTitle(closed[i]))),
        }
    );
  }
  m_contextMenuPopup->setOnActivate([closed, opener = m_configOptions.vmOpener](const ContextMenuControlEntry& entry) {
    if (entry.id >= 0 && static_cast<std::size_t>(entry.id) < closed.size()) {
      (void)process::runAsync(virtual_machines::openCommand(opener, closed[static_cast<std::size_t>(entry.id)].name));
    }
  });
  m_contextMenuPopup->open(std::move(request));
}

void TaskbarWidget::styleMachineButton() {
  if (m_machineButton == nullptr) {
    return;
  }
  // It stays clickable when grey: a click is also how it hears of a machine that is new.
  const bool any = !machinesWithoutWindow().empty();
  m_machineButton->setOpacity(any ? 1.0F : 0.35F);
  m_machineButton->setTooltip(
      i18n::tr(any ? "bar.widgets.taskbar.open-machine" : "bar.widgets.taskbar.no-machine-to-open")
  );
  requestRedraw();
}

bool TaskbarWidget::offerForceClose(const std::string& app, const std::vector<std::string>& windowIds) {
  const auto now = std::chrono::steady_clock::now();
  auto& attempts = closeAttempts();
  std::erase_if(attempts, [now](const auto& entry) { return now - entry.second.at > kCloseForgotten; });
  const auto earlier = attempts.find(app);
  const bool stillOpen = earlier != attempts.end()
      && now - earlier->second.at >= kCloseNoticed
      && std::ranges::any_of(windowIds, [&](const std::string& id) {
                           return std::ranges::contains(earlier->second.windowIds, id);
                         });
  const auto processes = stillOpen ? m_platform.processesOfWindows(windowIds) : std::vector<WindowProcess>{};
  if (processes.empty()) {
    attempts[app] = CloseAttempt{.windowIds = windowIds, .at = now};
    return false;
  }

  std::size_t windowCount = 0;
  for (const WindowProcess& process : processes) {
    windowCount += process.windowCount;
  }
  ContextMenuPopupRequest request = m_contextMenuRequest;
  request.entries = {
      ContextMenuControlEntry{
          .id = -3, .label = i18n::tr("bar.widgets.taskbar.still-open", "app", app), .enabled = false, .header = true
      },
      ContextMenuControlEntry{
          .id = kForceCloseEntry,
          .label = windowCount == 1 ? i18n::tr("bar.widgets.taskbar.force-close-one")
                                    : i18n::tr("bar.widgets.taskbar.force-close", "count", std::to_string(windowCount)),
      },
      ContextMenuControlEntry{.id = -3, .label = i18n::tr("common.actions.cancel")},
  };
  request.initialHighlight = request.entries.size();
  m_contextMenuPopup->setOnActivate([platform = &m_platform, app, processes](const ContextMenuControlEntry& entry) {
    if (entry.id == kForceCloseEntry) {
      closeAttempts().erase(app);
      platform->forceClose(processes);
    }
  });
  m_contextMenuPopup->open(std::move(request));
  return true;
}

void TaskbarWidget::openNameEditor(
    wl_surface* surface, const Node& target, std::string value, std::string placeholder,
    std::function<void(const std::string&)> onAccept, std::function<void()> onRemove,
    std::function<std::string(const std::string&)> check
) {
  float x = 0.0F;
  float y = 0.0F;
  Node::absolutePosition(&target, x, y);
  (void)NameEditPopup::open({
      .surface = surface,
      .x = static_cast<std::int32_t>(std::round(x)),
      .y = static_cast<std::int32_t>(std::round(y)),
      .width = std::max(1, static_cast<std::int32_t>(std::round(target.width()))),
      .height = std::max(1, static_cast<std::int32_t>(std::round(target.height()))),
      .barPosition = m_barPosition,
      .value = std::move(value),
      .placeholder = std::move(placeholder),
      .keyboardGrab = m_platform.layerShell().popupKeyboardGrab(surface),
      .onAccept = std::move(onAccept),
      .check = std::move(check),
      .onRemove = std::move(onRemove),
      .removeTooltip = i18n::tr("bar.widgets.taskbar.remove-workspace"),
  });
}

void TaskbarWidget::renameWorkspace(const WorkspaceModel& model, const Node& target) {
  // A workspace without a name reports its number as one.
  const std::string number = model.workspace.index.has_value() ? std::to_string(*model.workspace.index) : std::string();
  // The platform outlives this widget; the popup may not.
  CompositorPlatform* platform = &m_platform;
  // Without a name it goes by itself once it is empty, so only a named one needs help.
  std::function<void()> onRemove;
  if (!model.workspace.name.empty() && model.workspace.name != number) {
    onRemove = [platform, output = workspaceHostOutput(model), workspace = model.workspace] {
      (void)platform->removeWorkspace(output, workspace);
    };
  }
  openNameEditor(
      m_platform.lastPointerSurface(), target, model.workspace.name == number ? std::string() : model.workspace.name,
      i18n::tr("bar.widgets.taskbar.workspace-name"),
      [platform, number, output = workspaceHostOutput(model), workspace = model.workspace](const std::string& typed) {
        const std::string name = StringUtils::trim(typed);
        (void)platform->renameWorkspace(output, workspace, name == number ? std::string() : name);
      },
      std::move(onRemove),
      [platform, number, output = workspaceHostOutput(model), workspace = model.workspace](const std::string& typed) {
        const std::string name = StringUtils::trim(typed);
        return name == number ? std::string() : platform->workspaceNameProblem(output, workspace, name);
      }
  );
}

void TaskbarWidget::renameTitle(wl_surface* surface, const std::string& title, const Node& target) {
  std::string current = title;
  for (const std::string& entry : m_configOptions.titleNames) {
    if (entry.starts_with(title + "=")) {
      current = entry.substr(title.size() + 1);
    }
  }
  ConfigService* config = &m_configService;
  openNameEditor(
      surface, target, std::move(current), title,
      [config, widget = m_widgetName, title, names = m_configOptions.titleNames](const std::string& typed) mutable {
        std::erase_if(names, [&title](const std::string& entry) { return entry.starts_with(title + "="); });
        const std::string name = StringUtils::trim(typed);
        if (!name.empty() && name != title) {
          names.push_back(title + "=" + name);
        }
        config->setOverride({"widget", widget, "title_names"}, std::move(names));
      }
  );
}

std::string TaskbarWidget::tileTitle(const TaskModel& task) const { return givenName(patternTitle(task)); }

std::string TaskbarWidget::givenName(std::string title) const {
  for (const std::string& entry : m_configOptions.titleNames) {
    if (entry.size() > title.size() + 1 && entry[title.size()] == '=' && entry.starts_with(title)) {
      return entry.substr(title.size() + 1);
    }
  }
  return title;
}

std::string TaskbarWidget::patternTitle(const TaskModel& task) const { return patternTitle(displayTitle(task)); }

std::string TaskbarWidget::patternTitle(const std::string& title) const {
  std::smatch match;
  if (m_titlePattern.has_value()
      && std::regex_search(title, match, *m_titlePattern)
      && match.size() > 1
      && match[1].length() > 0) {
    return match[1].str();
  }
  return title;
}

bool TaskbarWidget::showsWindow(const TaskModel& task) const {
  const auto listed = [&task](const std::vector<std::string>& entries) {
    return std::ranges::any_of(entries, [&task](const std::string& entry) {
      const std::size_t split = entry.find('~');
      return StringUtils::toLower(entry.substr(0, split)) == StringUtils::toLower(task.appId)
          && (split == std::string::npos || task.title.contains(entry.substr(split + 1)));
    });
  };
  return (m_configOptions.onlyWindows.empty() || listed(m_configOptions.onlyWindows))
      && !listed(m_configOptions.excludeWindows);
}

const std::string& TaskbarWidget::displayTitle(const TaskModel& task) noexcept {
  if (!StringUtils::trimLeftView(task.title).empty()) {
    return task.title;
  }
  if (!task.displayName.empty()) {
    return task.displayName;
  }
  return task.appId;
}

std::string TaskbarWidget::workspaceLabel(const Workspace& workspace, std::size_t index) {
  const auto parseLeadingNumber = [](const std::string& value) -> std::optional<std::size_t> {
    if (value.empty() || !std::isdigit(static_cast<unsigned char>(value.front()))) {
      return std::nullopt;
    }
    std::size_t parsed = 0;
    std::size_t i = 0;
    while (i < value.size() && std::isdigit(static_cast<unsigned char>(value[i]))) {
      parsed = parsed * 10 + static_cast<std::size_t>(value[i] - '0');
      ++i;
    }
    return parsed > 0 ? std::optional<std::size_t>(parsed) : std::nullopt;
  };

  if (const auto id = parseLeadingNumber(workspace.id); id.has_value()) {
    return std::to_string(*id);
  }
  if (const auto name = parseLeadingNumber(workspace.name); name.has_value()) {
    return std::to_string(*name);
  }
  if (!workspace.name.empty()) {
    return workspace.name;
  }
  if (!workspace.id.empty()) {
    return workspace.id;
  }
  if (!workspace.coordinates.empty()) {
    return std::to_string(static_cast<std::size_t>(workspace.coordinates.front()) + 1U);
  }
  return std::to_string(index + 1);
}

std::string TaskbarWidget::workspaceGroupLabel(
    const Workspace& workspace, std::size_t index, std::string_view displayKey, TaskbarLabelSource source
) {
  if (source == TaskbarLabelSource::Id) {
    return workspace.index.has_value() ? std::to_string(*workspace.index) : workspaceLabel(workspace, index);
  }
  if (!displayKey.empty()) {
    return std::string(displayKey);
  }
  return !workspace.name.empty() ? workspace.name : workspaceLabel(workspace, index);
}

TaskbarWidget::ModelComparison TaskbarWidget::compareModels(
    bool groupByWorkspace, const std::vector<TaskModel>& previousTasks,
    const std::vector<WorkspaceModel>& previousWorkspaces, const std::vector<TaskModel>& nextTasks,
    const std::vector<WorkspaceModel>& nextWorkspaces
) {
  if (nextTasks.size() != previousTasks.size() || nextWorkspaces.size() != previousWorkspaces.size()) {
    return {};
  }
  bool titlesChanged = false;
  bool activesChanged = false;
  bool minimizeStatesChanged = false;
  const auto iconPixelsEqual = [](const std::shared_ptr<const ToplevelIconPixels>& a,
                                  const std::shared_ptr<const ToplevelIconPixels>& b) {
    if (a == b) {
      return true;
    }
    return a != nullptr && b != nullptr && a->serial == b->serial;
  };
  for (std::size_t i = 0; i < nextTasks.size(); ++i) {
    const bool titleChanged =
        nextTasks[i].title != previousTasks[i].title || nextTasks[i].displayName != previousTasks[i].displayName;
    const bool activeChanged = nextTasks[i].active != previousTasks[i].active;
    const bool minimizeStateChanged = nextTasks[i].minimizeState != previousTasks[i].minimizeState
        || nextTasks[i].minimizedCount != previousTasks[i].minimizedCount;
    titlesChanged = titlesChanged || titleChanged;
    activesChanged = activesChanged || activeChanged;
    minimizeStatesChanged = minimizeStatesChanged || minimizeStateChanged;
    if (nextTasks[i].appId != previousTasks[i].appId
        || nextTasks[i].icon != previousTasks[i].icon
        || !iconPixelsEqual(nextTasks[i].iconPixels, previousTasks[i].iconPixels)
        || nextTasks[i].firstHandle != previousTasks[i].firstHandle
        || (groupByWorkspace
            && (activeChanged
                || minimizeStateChanged
                || nextTasks[i].workspaceKey != previousTasks[i].workspaceKey
                || nextTasks[i].workspaceWindowId != previousTasks[i].workspaceWindowId
                || nextTasks[i].exactWindowId != previousTasks[i].exactWindowId))
        || nextTasks[i].order != previousTasks[i].order
        || nextTasks[i].workspaceOrder != previousTasks[i].workspaceOrder
        || nextTasks[i].handleKey != previousTasks[i].handleKey
        || nextTasks[i].pinned != previousTasks[i].pinned
        || nextTasks[i].running != previousTasks[i].running
        || nextTasks[i].instanceCount != previousTasks[i].instanceCount
        || nextTasks[i].desktopEntryId != previousTasks[i].desktopEntryId) {
      return {};
    }
  }
  for (std::size_t i = 0; i < nextWorkspaces.size(); ++i) {
    const auto& a = nextWorkspaces[i].workspace;
    const auto& b = previousWorkspaces[i].workspace;
    if (a.id != b.id
        || a.name != b.name
        || a.active != b.active
        || a.urgent != b.urgent
        || a.occupied != b.occupied
        || nextWorkspaces[i].key != previousWorkspaces[i].key
        || nextWorkspaces[i].label != previousWorkspaces[i].label
        || nextWorkspaces[i].hostOutput != previousWorkspaces[i].hostOutput) {
      return {};
    }
  }
  return {
      .layoutEqual = true,
      .titlesChanged = titlesChanged,
      .activesChanged = activesChanged,
      .minimizeStatesChanged = minimizeStatesChanged,
  };
}

void TaskbarWidget::buildDesktopIconIndex() {
  m_appIconsByLower.clear();
  const auto& entries = desktopEntries();
  for (const auto& entry : entries) {
    if (entry.icon.empty()) {
      continue;
    }
    if (!entry.id.empty()) {
      m_appIconsByLower[StringUtils::toLower(entry.id)] = entry.icon;
    }
    if (!entry.startupWmClass.empty()) {
      m_appIconsByLower[StringUtils::toLower(entry.startupWmClass)] = entry.icon;
    }
    if (!entry.nameLower.empty()) {
      m_appIconsByLower[entry.nameLower] = entry.icon;
    }
  }
  m_desktopEntriesVersion = desktopEntriesVersion();
}

ResolvedIcon TaskbarWidget::resolveIconName(const std::string& name) {
  if (name.empty()) {
    return {};
  }
  const int iconTargetSize =
      std::max(1, static_cast<int>(std::round(Style::baseGlyphSize * m_configOptions.iconScale * m_contentScale)));
  if (m_configOptions.preferSymbolicIcons) {
    return m_iconResolver.resolveSymbolicPreferred(name, iconTargetSize);
  }
  return ResolvedIcon{.path = m_iconResolver.resolve(name, iconTargetSize)};
}

ResolvedIcon TaskbarWidget::resolveIcon(
    const std::string& appId, const std::string& iconNameOrPath, const std::string& customIconName
) {
  if (!customIconName.empty()) {
    if (ResolvedIcon custom = resolveIconName(customIconName); !custom.path.empty()) {
      return custom;
    }
  }

  if (!iconNameOrPath.empty()) {
    if (ResolvedIcon primary = resolveIconName(iconNameOrPath); !primary.path.empty()) {
      return primary;
    }
  }

  if (appId.starts_with("steam_app_")) {
    if (const auto entry = app_identity::findDesktopEntry(appId, desktopEntries());
        entry.has_value() && !entry->icon.empty()) {
      if (ResolvedIcon steamIcon = resolveIconName(entry->icon); !steamIcon.path.empty()) {
        return steamIcon;
      }
    }
  }

  if (const auto internal = internal_apps::metadataForAppId(appId); internal.has_value()) {
    return ResolvedIcon{.path = internal->iconPath};
  }

  const std::string appIdLower = StringUtils::toLower(appId);
  const auto it = m_appIconsByLower.find(appIdLower);
  if (it != m_appIconsByLower.end()) {
    if (ResolvedIcon desktopIcon = resolveIconName(it->second); !desktopIcon.path.empty()) {
      return desktopIcon;
    }
  }
  if (!appId.empty()) {
    if (ResolvedIcon appIcon = resolveIconName(appId); !appIcon.path.empty()) {
      return appIcon;
    }
  }
  return resolveIconName("application-x-executable");
}

void TaskbarWidget::resolveTaskIcon(
    TaskModel& task, const std::string& appId, const std::string& desktopIconName, const std::string& windowIconName,
    const std::shared_ptr<const ToplevelIconPixels>& windowIconPixels
) {
  if (m_configService.config().shell.appIconSource == AppIconSource::DESKTOP) {
    std::string name = desktopIconName;
    if (name.empty() && !appId.empty()) {
      if (const auto entry = app_identity::findDesktopEntry(appId, desktopEntries())) {
        name = entry->icon;
      }
    }
    if (auto icon = resolveIconName(name); !icon.path.empty()) {
      task.icon = std::move(icon);
      task.iconPixels.reset();
      return;
    }
  }
  task.icon = resolveIcon(appId, desktopIconName, windowIconName);
  task.iconPixels = windowIconPixels;
}

bool TaskbarWidget::activeWorkspaceIndex(std::size_t& index) const {
  const auto& workspaces = navigationWorkspaces();
  if (workspaces.empty()) {
    return false;
  }

  // Try to find the workspace of the globally active task first
  for (const auto& task : m_tasks) {
    if (task.active) {
      for (std::size_t i = 0; i < workspaces.size(); ++i) {
        if (taskInWorkspaceGroup(task, workspaces[i])) {
          index = i;
          return true;
        }
      }
      break; // Found active task, but it doesn't belong to any workspace we have
    }
  }

  // Fallback to the active workspace on the current output
  for (std::size_t i = 0; i < workspaces.size(); ++i) {
    if (workspaces[i].workspace.active && workspaces[i].hostOutput == m_output) {
      index = i;
      return true;
    }
  }

  // Fallback to any active workspace
  for (std::size_t i = 0; i < workspaces.size(); ++i) {
    if (workspaces[i].workspace.active) {
      index = i;
      return true;
    }
  }
  return false;
}

const std::vector<TaskbarWidget::WorkspaceModel>& TaskbarWidget::navigationWorkspaces() const noexcept {
  return (m_hideEmptyWorkspaces && !m_allWorkspaces.empty()) ? m_allWorkspaces : m_workspaces;
}

void TaskbarWidget::activateAdjacentWorkspace(int direction) {
  const auto& workspaces = navigationWorkspaces();
  if (!m_groupByWorkspace || workspaces.empty() || direction == 0) {
    return;
  }

  std::size_t targetIndex = 0;
  std::size_t current = 0;
  if (!activeWorkspaceIndex(current)) {
    targetIndex = direction > 0 ? 0 : (workspaces.size() - 1);
  } else if (direction > 0) {
    if (current + 1 >= workspaces.size()) {
      return;
    }
    targetIndex = current + 1;
  } else {
    if (current == 0) {
      return;
    }
    targetIndex = current - 1;
  }

  const auto& targetWs = workspaces[targetIndex];
  m_platform.activateWorkspace(workspaceHostOutput(targetWs), targetWs.workspace);
}

void TaskbarWidget::cycleAdjacent(int direction) {
  if (m_groupByWorkspace) {
    activateAdjacentWorkspace(direction);
  } else {
    activateAdjacentTask(direction);
  }
}

void TaskbarWidget::activateAdjacentTask(int direction) {
  if (m_tasks.size() < 2 || direction == 0) {
    return;
  }

  const auto activeTaskIndex =
      static_cast<size_t>(std::ranges::find_if(m_tasks, [](const TaskModel& t) { return t.active; }) - m_tasks.begin());
  if (activeTaskIndex >= m_tasks.size()) {
    return;
  }

  size_t newIndex = activeTaskIndex;
  for (size_t tries = 0; tries < m_tasks.size(); ++tries) {
    if (direction > 0) {
      if (newIndex + 1 >= m_tasks.size()) {
        return;
      }
      ++newIndex;
    } else {
      if (newIndex == 0) {
        return;
      }
      --newIndex;
    }
    const auto& candidate = m_tasks[newIndex];
    if (!candidate.running && candidate.pinned) {
      continue;
    }
    if (candidate.pinned) {
      activateOrLaunchPinned(candidate, false);
    } else {
      activateTaskModel(candidate);
    }
    return;
  }
}

wl_output* TaskbarWidget::toplevelOutputFilter() const noexcept { return m_showAllOutputs ? nullptr : m_output; }

bool TaskbarWidget::useMultiOutputWorkspaceKeys() const noexcept {
  if (!m_showAllOutputs) {
    return false;
  }
  std::size_t n = 0;
  for (const auto& wo : m_platform.outputs()) {
    if (wo.output != nullptr) {
      ++n;
    }
  }
  return n > 1;
}

std::string TaskbarWidget::workspaceKeyPrefixForOutput(wl_output* out) const {
  if (!useMultiOutputWorkspaceKeys()) {
    return {};
  }
  std::string connector;
  if (const auto* info = m_platform.findOutputByWl(out); info != nullptr) {
    connector = info->connectorName;
  }
  if (!connector.empty()) {
    return connector + '\x1e';
  }
  return "display\x1e";
}

wl_output* TaskbarWidget::workspaceHostOutput(const WorkspaceModel& model) const noexcept {
  return model.hostOutput != nullptr ? model.hostOutput : m_output;
}

bool TaskbarWidget::workspaceUsesFocusedStyle(const WorkspaceModel& model) const noexcept {
  return model.workspace.active
      && (!m_focusedOutputOnly || m_platform.preferredInteractiveOutput() == workspaceHostOutput(model));
}

ColorSpec TaskbarWidget::workspaceFillColor(const WorkspaceModel& model) const {
  const Workspace& workspace = model.workspace;

  if (workspace.active) {
    return workspaceUsesFocusedStyle(model) ? m_focusedColor : m_occupiedColor;
  }

  if (workspace.urgent) {
    return m_urgentColor;
  }

  if (workspace.occupied) {
    return m_occupiedColor;
  }

  ColorSpec color = m_emptyColor;
  color.alpha *= 0.55F;
  return color;
}

ColorSpec TaskbarWidget::workspaceTextColor(const WorkspaceModel& model) const {
  const Workspace& workspace = model.workspace;

  if (workspace.urgent) {
    return m_minimal ? m_urgentColor : readableColorForFill(m_urgentColor);
  }

  if (!m_minimal) {
    return readableColorForFill(workspaceFillColor(model));
  }

  if (workspace.active) {
    return workspaceUsesFocusedStyle(model) ? m_focusedColor : m_occupiedColor;
  }

  if (workspace.occupied) {
    return m_occupiedColor;
  }

  ColorSpec color = m_emptyColor;
  color.alpha *= 0.55F;
  return color;
}

ColorRole TaskbarWidget::onRoleForFill(ColorRole fill) {
  switch (fill) {
  case ColorRole::Primary:
    return ColorRole::OnPrimary;
  case ColorRole::Secondary:
    return ColorRole::OnSecondary;
  case ColorRole::Tertiary:
    return ColorRole::OnTertiary;
  case ColorRole::Error:
    return ColorRole::OnError;
  case ColorRole::PrimaryContainer:
    return ColorRole::OnPrimaryContainer;
  case ColorRole::SecondaryContainer:
    return ColorRole::OnSecondaryContainer;
  case ColorRole::TertiaryContainer:
    return ColorRole::OnTertiaryContainer;
  case ColorRole::ErrorContainer:
    return ColorRole::OnErrorContainer;
  case ColorRole::Surface:
  case ColorRole::SurfaceContainerLow:
  case ColorRole::SurfaceContainer:
  case ColorRole::SurfaceContainerHigh:
  case ColorRole::SurfaceContainerHighest:
  case ColorRole::OutlineVariant:
  case ColorRole::Shadow:
  case ColorRole::Scrim:
  case ColorRole::Hover:
  case ColorRole::OnPrimary:
  case ColorRole::OnPrimaryContainer:
  case ColorRole::OnSecondary:
  case ColorRole::OnSecondaryContainer:
  case ColorRole::OnTertiary:
  case ColorRole::OnTertiaryContainer:
  case ColorRole::OnError:
  case ColorRole::OnErrorContainer:
  case ColorRole::OnSurface:
  case ColorRole::OnSurfaceVariant:
  case ColorRole::OnHover:
    return ColorRole::OnSurface;
  }
  return ColorRole::OnSurface;
}

ColorSpec TaskbarWidget::readableColorForFill(const ColorSpec& fill) {
  if (fill.role.has_value()) {
    return colorSpecFromRole(onRoleForFill(*fill.role));
  }
  return fixedColorSpec(readableTextColorForBackground(resolveColorSpec(fill)));
}
