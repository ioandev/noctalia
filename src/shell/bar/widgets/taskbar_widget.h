#pragma once

#include "compositors/compositor_platform.h"
#include "core/timer_manager.h"
#include "shell/bar/drag_icon_surface.h"
#include "shell/bar/widget.h"
#include "shell/bar/widgets/taskbar_window_drag.h"
#include "system/desktop_entry.h"
#include "system/icon_resolver.h"
#include "system/virtual_machines.h"
#include "system/window_state.h"
#include "ui/controls/context_menu_popup.h"
#include "ui/palette.h"
#include "ui/signal.h"

#include <chrono>
#include <cstdint>
#include <limits>
#include <memory>
#include <optional>
#include <regex>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

class Glyph;
class Image;
class ContextMenuPopup;
class ConfigService;
class Box;
class Flex;
class InputArea;
class Label;
class TaskbarWidgetTestAccess;
struct wl_output;
struct zwlr_foreign_toplevel_handle_v1;

enum class TaskbarLabelSource {
  Id,
  Name,
};

enum class WorkspaceLabelPlacement {
  Corner,
  Centered,
  Inside,
};

enum class WorkspaceGroupContent {
  Icons,
  Count,
  Dots,
};

// How a workspace group is set off from the others.
enum class WorkspaceGroupStyle {
  Outline, // every group in an outlined capsule
  Tile,    // only the active one stands on a filled tile, which slides when you switch
};

struct TaskbarWidgetOptions {
  bool groupByWorkspace = false;
  bool showAllOutputs = false;
  bool onlyActiveWorkspace = false;
  bool showWorkspaceLabel = true;
  TaskbarLabelSource labelSource = TaskbarLabelSource::Name;
  float workspaceLabelSize = 0.0F; // 0 = auto (fit to disc); >0 overrides the badge text size in px
  float workspaceLabelOpacity = 1.0F;
  WorkspaceLabelPlacement workspaceLabelPlacement = WorkspaceLabelPlacement::Corner;
  WorkspaceGroupContent workspaceGroupContent = WorkspaceGroupContent::Icons;
  // What the groups of the workspaces you are not on show while the active one shows icons.
  WorkspaceGroupContent inactiveGroupContent = WorkspaceGroupContent::Icons;
  ColorSpec workspaceGroupActiveBorderColor = colorSpecFromRole(ColorRole::Primary);
  ColorSpec workspaceGroupInactiveBorderColor = colorSpecFromRole(ColorRole::OutlineVariant);
  bool hideEmptyWorkspaces = false;
  std::vector<std::string> hiddenWorkspaces;
  bool workspaceGroupCapsule = true;
  WorkspaceGroupStyle workspaceGroupStyle = WorkspaceGroupStyle::Outline;
  float inactiveGroupOpacity = 1.0F;
  bool focusedOutputOnly = false;
  bool minimal = false;
  bool groupSingleIconPerApp = false;
  bool showActiveIndicator = true;
  ColorSpec activeIndicatorColor = colorSpecFromRole(ColorRole::Primary);
  float activeOpacity = 1.0F;
  float inactiveOpacity = 1.0F;
  float iconScale = 1.0F;
  bool preferSymbolicIcons = false;
  bool colorizeIcons = false;
  int itemSpacing = 4;
  std::vector<std::string> pinned;
  float pinnedOpacity = 0.5F;
  ColorSpec focusedColor = colorSpecFromRole(ColorRole::Primary);
  ColorSpec occupiedColor = colorSpecFromRole(ColorRole::Secondary);
  ColorSpec emptyColor = colorSpecFromRole(ColorRole::Secondary);
  ColorSpec urgentColor = colorSpecFromRole(ColorRole::Error);
  bool showRunning = true;
  bool showWindowTitle = false;
  int windowTitleMaxWidth = 100;
  int taskbarMaxWidth = 8192;
  // Which windows this taskbar shows. An entry is an app id, or `app id~text` for only those of
  // its windows whose title contains the text.
  std::vector<std::string> onlyWindows;
  std::vector<std::string> excludeWindows;
  // Regular expression; the shown title is its first group. Titles then take only the room they need.
  std::string titlePattern;
  // Names given by hand, as `title=name`; `title` is what the tile would show otherwise.
  std::vector<std::string> titleNames;
  // A program that opens the window of the virtual machine it is given. With it, a button at the
  // end lists the machines that have none. Nothing is shown where there is no such program.
  std::string vmOpener;
};

struct TaskbarWidgetContext {
  std::string barPosition;
  std::string barName;
  // Config key for [widget.<name>] overrides.
  std::string widgetName;
};

class TaskbarWidget : public Widget {
public:
  TaskbarWidget(
      CompositorPlatform& platform, ConfigService& config, wl_output* output, TaskbarWidgetOptions options,
      TaskbarWidgetContext context
  );
  ~TaskbarWidget() override;

  void create() override;
  bool onPointerEvent(const PointerEvent& event) override;
  bool wantsBarHoverHighlight() const noexcept override { return false; }
  // Steps through whatever this taskbar shows: workspace groups when grouping, else tasks.
  void cycleAdjacent(int direction);

private:
  friend class TaskbarWidgetTestAccess;

  struct TaskModel {
    std::uintptr_t handleKey = 0;
    std::uint64_t order = 0;
    std::string appId;
    std::string idLower;
    std::string startupWmClassLower;
    std::string nameLower;
    std::string appIdLower;
    std::string title;
    // Desktop entry name, shown while the title is blank. Display only; window and workspace
    // matching stay on title.
    std::string displayName;
    ResolvedIcon icon;
    std::shared_ptr<const ToplevelIconPixels> iconPixels;
    std::string workspaceKey;
    std::string workspaceWindowId;
    // Authoritative compositor window identity for focus/close actions.
    // Unlike workspaceWindowId, never rewritten by workspace-placement
    // reconciliation. Empty on compositors without exact identity.
    std::string exactWindowId;
    // Desktop entry id used for pin persistence / launch (empty for unmatched windows).
    std::string desktopEntryId;
    std::uint64_t workspaceOrder = std::numeric_limits<std::uint64_t>::max();
    std::size_t instanceCount = 1;
    bool active = false;
    // Pinned flat-strip slot (empty when not running). Ignored while group_by_workspace is on.
    bool pinned = false;
    bool running = true;
    zwlr_foreign_toplevel_handle_v1* firstHandle = nullptr;
    std::optional<WindowMinimizeState> minimizeState;
    std::size_t minimizedCount = 0;
  };

  struct WorkspaceModel {
    Workspace workspace;
    std::string key;
    std::string label;
    wl_output* hostOutput = nullptr;
  };

  struct PendingWorkspaceTransition {
    std::string targetWorkspaceKey;
    std::uint8_t votes = 0;
  };

  struct ModelComparison {
    bool layoutEqual = false;
    // Meaningful only when layoutEqual is true and the existing task tiles will be retained.
    bool titlesChanged = false;
    bool activesChanged = false;
    bool minimizeStatesChanged = false;
  };

  struct TaskRef {
    std::size_t index = 0;
    std::uint64_t generation = 0;
  };

  struct TaskTile {
    std::size_t taskIndex = 0;
    InputArea* area = nullptr;
    // Flat mode with visible titles; null otherwise.
    Label* titleLabel = nullptr;
    // Present when m_showActiveIndicator; visibility tracks task.active.
    Box* activeIndicator = nullptr;
    Box* minimizeIndicator = nullptr;
  };

  // Gesture state for drag-to-reorder of pinned tiles in the flat strip. Holds no obligation to
  // restore the scene: that lives in m_dragFloatTile / m_dragSpacer, so resetting a gesture can
  // never leave a tile stranded outside the layout flow.
  struct DragState {
    bool active = false;
    bool armed = false; // hold fired; goes active on the next motion
    std::size_t sourceIndex = 0;
    std::size_t targetIndex = 0;
    // m_taskGeneration when the drag began; a rebuild invalidates the indices above.
    std::uint64_t generation = 0;
    // Pointer position along the strip's layout axis: x when horizontal, y when vertical.
    float startMain = 0.0F;
    float currentMain = 0.0F;
    // The held tile; also the "this tile owns the gesture" marker for motion and cancel.
    InputArea* area = nullptr;
    // Resting position of the held tile, captured before it left the layout flow.
    float restMain = 0.0F;
    float restCross = 0.0F;
    std::size_t pinnedCount = 0; // pin count when the drag began; bounds the travel range
    Timer holdTimer;
  };

  // A window on its way to another place or workspace. The strip is not laid out again for it: the
  // nodes are moved where taskbar_window_drag says, and the strip is rebuilt once it is over.
  struct BarPoint {
    float main = 0.0F;
    float cross = 0.0F;
  };
  struct WindowDrag {
    enum class Phase : std::uint8_t { Idle, Pressed, Moving, Landing };
    Phase phase = Phase::Idle;
    InputArea* area = nullptr;
    std::string windowId;          // empty when it is the whole workspace that moves
    bool guest = false;            // the window comes from another taskbar, which has the pointer
    TaskbarWidget* host = nullptr; // the other taskbar it is over, and is a guest of
    BarPoint press;
    float restMiddle = 0.0F; // of the tile before it was lifted
    float pointer = 0.0F;    // where its middle is now
    bool away = false;       // pulled off the bar, which calls it off
    taskbar_window_drag::Strip strip;
    // For a whole workspace `group` is its place among the others, from `first` to `last`.
    taskbar_window_drag::Drop drop;
    std::size_t first = 0;
    std::size_t last = 0;
    taskbar_window_drag::Layout from;
    taskbar_window_drag::Layout shown;
    taskbar_window_drag::Layout target;
    std::optional<std::size_t> edge;
    float edgeProgress = 0.0F;
    Timer edgeTimer;
  };
  struct WindowDragGroup {
    Flex* node = nullptr;
    Node* label = nullptr;
    std::size_t workspaceIndex = 0;
    float endPadding = 0.0F;
    std::vector<std::pair<InputArea*, std::string>> tiles; // with the window each stands for
  };
  [[nodiscard]] bool windowDragLive() const noexcept {
    return m_windowDrag.phase == WindowDrag::Phase::Moving || m_windowDrag.phase == WindowDrag::Phase::Landing;
  }
  [[nodiscard]] float mainOf(const Node& node) const noexcept { return m_vertical ? node.y() : node.x(); }
  [[nodiscard]] float mainSizeOf(const Node& node) const noexcept { return m_vertical ? node.height() : node.width(); }
  [[nodiscard]] BarPoint pointerOnBar() const noexcept;
  // Between taskbars. Points are in the layout of all outputs.
  struct ScreenPoint {
    float x = 0.0F;
    float y = 0.0F;
  };
  [[nodiscard]] std::optional<ScreenPoint> pointerOnScreens() const;
  [[nodiscard]] bool takesGuestAt(ScreenPoint point) const;
  void visitOtherTaskbars();
  void enterAsGuest(const std::string& windowId);
  void moveGuest(ScreenPoint point);
  void leaveAsGuest();
  void dropGuest();
  // Lets the layout settle, then goes back to what the compositor says.
  void finishWindowDragSoon();
  [[nodiscard]] std::optional<ScreenPoint> slotOnScreens() const;
  void showDragIcon(ScreenPoint point);
  void commitWindowMove(const taskbar_window_drag::Drop& drop);
  void pressWindowDrag(InputArea& area, std::string windowId);
  void moveWindowDrag(InputArea& area);
  void endWindowDrag(bool commit);
  [[nodiscard]] bool beginWindowDrag();
  [[nodiscard]] bool movesWorkspace() const noexcept { return m_windowDrag.windowId.empty(); }
  // Whether the workspace of a group can change places, and the range it can go to.
  [[nodiscard]] bool workspaceRange(std::size_t group, std::size_t& first, std::size_t& last) const;
  [[nodiscard]] taskbar_window_drag::Drop windowDragHome() const;
  void commitWorkspaceMove(std::size_t position);
  void aimWindowDrag();
  void setWindowDrop(const taskbar_window_drag::Drop& drop);
  void holdWindowDragEdge(std::optional<std::size_t> edge);
  void showWindowDrag();
  void finishWindowDrag();

  void doLayout(Renderer& renderer, float containerWidth, float containerHeight) override;
  void doUpdate(Renderer& renderer) override;

  void rebuild(Renderer& renderer);
  void setIconSource(
      Renderer& renderer, Image& image, const ResolvedIcon& icon,
      const std::shared_ptr<const ToplevelIconPixels>& pixels, float size
  ) const;
  void clearChildren(Flex* flex) const;
  void buildTaskButtons(Renderer& renderer);
  void updateModels();
  void syncWorkspaceGroupingCapability();
  static const std::string& displayTitle(const TaskModel& task) noexcept;
  // The title as drawn on a tile: displayTitle() after `title_pattern`.
  [[nodiscard]] std::string patternTitle(const TaskModel& task) const;
  [[nodiscard]] std::string patternTitle(const std::string& title) const;
  [[nodiscard]] std::string givenName(std::string title) const;
  [[nodiscard]] ContextMenuPopupRequest contextMenuRequest(const InputArea& area, wl_surface* pointerSurface) const;
  [[nodiscard]] std::vector<virtual_machines::Machine> machinesWithoutWindow() const;
  // Asks for the machines there are, and then opens the menu if it was a click that wanted to know.
  void listMachines(bool openMenu);
  void openMachineMenu(wl_surface* pointerSurface);
  void styleMachineButton();
  // True when this is the second try at closing these windows and they can be ended by force: then
  // it has asked, in place of the menu that was just used.
  bool offerForceClose(const std::string& app, const std::vector<std::string>& windowIds);
  void openNameEditor(
      wl_surface* surface, const Node& target, std::string value, std::string placeholder,
      std::function<void(const std::string&)> onAccept, std::function<void()> onRemove = {},
      std::function<std::string(const std::string&)> check = {}
  );
  void renameWorkspace(const WorkspaceModel& model, const Node& target);
  void renameTitle(wl_surface* surface, const std::string& title, const Node& target);
  [[nodiscard]] std::string tileTitle(const TaskModel& task) const;
  [[nodiscard]] bool showsWindow(const TaskModel& task) const;
  static std::string workspaceLabel(const Workspace& workspace, std::size_t index);
  static std::string workspaceGroupLabel(
      const Workspace& workspace, std::size_t index, std::string_view displayKey, TaskbarLabelSource source
  );
  static ModelComparison compareModels(
      bool groupByWorkspace, const std::vector<TaskModel>& previousTasks,
      const std::vector<WorkspaceModel>& previousWorkspaces, const std::vector<TaskModel>& nextTasks,
      const std::vector<WorkspaceModel>& nextWorkspaces
  );
  void buildDesktopIconIndex();
  ResolvedIcon resolveIconName(const std::string& name);
  ResolvedIcon
  resolveIcon(const std::string& appId, const std::string& iconNameOrPath, const std::string& customIconName = {});
  void resolveTaskIcon(
      TaskModel& task, const std::string& appId, const std::string& desktopIconName, const std::string& windowIconName,
      const std::shared_ptr<const ToplevelIconPixels>& windowIconPixels
  );
  void openTaskContextMenu(const TaskModel& task, InputArea& area, const std::vector<TaskRef>& members = {});
  void activateAdjacentWorkspace(int direction);
  void activateAdjacentTask(int direction);
  bool activeWorkspaceIndex(std::size_t& index) const;
  const std::vector<WorkspaceModel>& navigationWorkspaces() const noexcept;
  wl_output* toplevelOutputFilter() const noexcept;
  bool useMultiOutputWorkspaceKeys() const noexcept;
  std::string workspaceKeyPrefixForOutput(wl_output* out) const;
  wl_output* workspaceHostOutput(const WorkspaceModel& model) const noexcept;
  bool workspaceUsesFocusedStyle(const WorkspaceModel& model) const noexcept;
  ColorSpec workspaceFillColor(const WorkspaceModel& model) const;
  ColorSpec workspaceTextColor(const WorkspaceModel& model) const;
  static ColorSpec readableColorForFill(const ColorSpec& fill);
  static ColorRole onRoleForFill(ColorRole fill);
  static bool taskInWorkspaceGroup(const TaskModel& task, const WorkspaceModel& ws);
  static const TaskModel*
  resolveTask(const std::vector<TaskModel>& tasks, TaskRef ref, std::uint64_t currentGeneration);
  static std::string_view workspaceBindingWindowId(const TaskModel& task);
  static ToplevelInfo toplevelInfoForTask(const TaskModel& task);
  static bool allWindowsMinimized(const TaskModel& task);
  static std::string taskTooltip(const TaskModel& task, std::size_t minimizedCount, std::size_t windowCount);
  void activateTaskModel(const TaskModel& task, bool primaryClick = false);
  void closeTaskModel(const TaskModel& task);
  void applyPinnedMerge(std::vector<TaskModel>& tasks);
  static void dropUnpinnedTasks(std::vector<TaskModel>& tasks, bool showRunning);
  void activateOrLaunchPinned(const TaskModel& task, bool primaryClick = true);
  void launchDesktopEntry(const TaskModel& task);
  const std::vector<std::string>& pinnedConfigIds() const noexcept;
  bool reorderEnabled() const;
  float pointerMainOnStrip(const InputArea& area, float localX, float localY) const;
  std::size_t computeDragTargetIndex() const;
  [[nodiscard]] bool commitDragReorder();
  void beginDrag();
  void updateDragTarget();
  void moveDragTile();
  void endDrag(bool commit);
  void applyDragLayout();
  void requestDragLayout();
  static bool taskMatchesDesktopEntry(const TaskModel& task, const DesktopEntry& entry);
  void setEntryPinned(const DesktopEntry& entry, bool pinned);
  std::optional<DesktopEntry> desktopEntryForTask(const TaskModel& task) const;

  CompositorPlatform& m_platform;
  ConfigService& m_configService;
  wl_output* m_output = nullptr;
  TaskbarWidgetOptions m_configOptions;
  bool m_groupByWorkspace = false;
  bool m_showAllOutputs = false;
  bool m_onlyActiveWorkspace = false;
  bool m_showWorkspaceLabel = true;
  WorkspaceLabelPlacement m_workspaceLabelPlacement = WorkspaceLabelPlacement::Corner;
  WorkspaceGroupContent m_workspaceGroupContent = WorkspaceGroupContent::Icons;
  WorkspaceGroupContent m_inactiveGroupContent = WorkspaceGroupContent::Icons;
  // Icons can give way to a summary on the workspaces you are not on; a summary mode applies to all.
  [[nodiscard]] WorkspaceGroupContent groupContentFor(bool workspaceActive) const noexcept {
    return m_workspaceGroupContent == WorkspaceGroupContent::Icons && !workspaceActive ? m_inactiveGroupContent
                                                                                       : m_workspaceGroupContent;
  }
  ColorSpec m_workspaceGroupActiveBorder = colorSpecFromRole(ColorRole::Primary);
  ColorSpec m_workspaceGroupInactiveBorder = colorSpecFromRole(ColorRole::OutlineVariant);
  bool m_hideEmptyWorkspaces = false;
  bool m_workspaceGroupCapsule = true;
  bool m_focusedOutputOnly = false;
  wl_output* m_lastFocusedOutput = nullptr;
  bool m_minimal = false;
  bool m_groupSingleIconPerApp = false;
  bool m_showActiveIndicator = true;
  ColorSpec m_activeIndicatorColor = colorSpecFromRole(ColorRole::Primary);
  float m_activeOpacity = 1.0F;
  float m_inactiveOpacity = 1.0F;
  float m_pinnedOpacity = 0.5F;
  ColorSpec m_focusedColor = colorSpecFromRole(ColorRole::Primary);
  ColorSpec m_occupiedColor = colorSpecFromRole(ColorRole::Secondary);
  ColorSpec m_emptyColor = colorSpecFromRole(ColorRole::Secondary);
  ColorSpec m_urgentColor = colorSpecFromRole(ColorRole::Error);
  bool m_showWindowTitle = false;
  // Set on a bar whose own background colour the theme's text cannot be read on.
  std::optional<Color> m_ink;
  std::optional<std::regex> m_titlePattern;
  float m_windowTitleMaxWidth = 100.0;
  float m_taskbarMaxWidth = 8192.0;
  std::string m_barPosition;
  std::string m_barName;
  std::string m_widgetName;
  DragState m_drag;
  // Drag visuals, owned by the Layout phase and outliving the gesture: the tile currently lifted
  // out of the flow, and the placeholder holding its drop gap open (the strip owns the node).
  InputArea* m_dragFloatTile = nullptr;
  Box* m_dragSpacer = nullptr;
  // Set by a committed drop: layout must hold the tile parked in its target gap until the deferred
  // pin-list write lands, otherwise it snaps back to the pre-write order for a frame.
  bool m_dragParked = false;
  bool m_suppressTileClick = false;
  // Guards deferred callbacks: writing the pin list reloads the bar, which destroys this widget.
  std::shared_ptr<void> m_aliveGuard = std::make_shared<int>(0);

  float m_tilePitchMain = 0.0F; // Main-axis distance between adjacent tiles; set while building the flat strip.
  bool m_rebuildPending = true;
  bool m_vertical = false;
  float m_containerWidth = 0.0F;
  float m_containerHeight = 0.0F;
  std::uint64_t m_textMetricsGeneration = 0;

  Flex* m_root = nullptr;
  Flex* m_taskStrip = nullptr;
  InputArea* m_machineButton = nullptr;
  Glyph* m_machineGlyph = nullptr;
  std::vector<virtual_machines::Machine> m_machines;
  bool m_listingMachines = false;
  // Tile style: the tile lives behind the strip and outlives its rebuilds, so it can slide from
  // the group you leave to the one you enter. m_activeGroup is owned by the strip.
  struct TileRect {
    float x = 0.0F;
    float y = 0.0F;
    float width = 0.0F;
    float height = 0.0F;
    bool operator==(const TileRect&) const = default;
  };
  Box* m_activeTile = nullptr;
  Box* m_dragSlot = nullptr; // the room kept for a dragged window
  WindowDrag m_windowDrag;
  std::unique_ptr<DragIconSurface> m_dragIcon;
  float m_tileSize = 0.0F;
  // Windows that change workspace before this did so because something was dropped here. Numbers
  // are addresses, so one move can change those of many windows.
  std::chrono::steady_clock::time_point m_movesExpectedUntil;
  std::vector<WindowDragGroup> m_windowDragGroups;
  Flex* m_activeGroup = nullptr;
  std::string m_tileWorkspace; // the workspace the tile stands on
  std::string m_activeGroupWorkspace;
  TileRect m_tileCurrent;
  TileRect m_tileTarget;
  [[nodiscard]] bool tileStyle() const noexcept {
    return m_groupByWorkspace
        && m_workspaceGroupCapsule
        && m_configOptions.workspaceGroupStyle == WorkspaceGroupStyle::Tile;
  }
  void placeActiveTile();
  void showTileAt(const TileRect& rect);

  std::vector<TaskModel> m_tasks;
  // Retained controls resolve task indices only while this model generation matches.
  std::uint64_t m_taskGeneration = 0;
  // Non-owning; cleared before task-strip children are destroyed.
  std::vector<TaskTile> m_taskTiles;
  std::vector<WorkspaceModel> m_workspaces;
  // Full workspace list before "hide empty" filtering; used for scroll navigation.
  std::vector<WorkspaceModel> m_allWorkspaces;
  std::unordered_map<std::uintptr_t, PendingWorkspaceTransition> m_pendingWorkspaceTransitions;
  std::unordered_map<std::string, std::size_t> m_groupedAppCycleCursor;
  std::unordered_map<std::string, std::string> m_appIconsByLower;
  std::unique_ptr<ContextMenuPopup> m_contextMenuPopup;
  ContextMenuPopupRequest m_contextMenuRequest; // the one last opened, without its entries
  std::vector<zwlr_foreign_toplevel_handle_v1*> m_contextMenuHandles;
  zwlr_foreign_toplevel_handle_v1* m_contextMenuPrimaryHandle = nullptr;
  // KDE and Niri ext-foreign-toplevel tasks close through ToplevelInfo rather
  // than a wlr foreign-toplevel handle.
  std::vector<ToplevelInfo> m_contextMenuInfoWindows;
  ToplevelInfo m_contextMenuInfoPrimary;
  std::uint64_t m_desktopEntriesVersion = 0;
  IconResolver m_iconResolver;
  Signal<>::ScopedConnection m_appIconColorizeConn;
};
