#pragma once

#include <cstddef>
#include <limits>
#include <optional>
#include <vector>

// Where a window dragged along the taskbar would land, and how the workspaces make room for it.
// Only numbers: positions run along the bar, in pixels from the start of the strip.
namespace taskbar_window_drag {

  struct Tile {
    float main = 0.0F; // from the start of its group
    float size = 0.0F;
  };

  // A workspace: its label, then its windows.
  struct Group {
    float main = 0.0F;
    float size = 0.0F;
    float labelMiddle = 0.0F; // from the start of the group, like `end`
    float end = 0.0F;         // where its content ends and the padding begins
    std::vector<Tile> tiles;
  };

  // No group: the source of a window that comes from another bar, or the drop of one that went there.
  inline constexpr std::size_t kNowhere = std::numeric_limits<std::size_t>::max();

  struct Strip {
    std::vector<Group> groups;
    std::size_t sourceGroup = 0;
    std::size_t sourceTile = 0;
    float tileSize = 0.0F;
    float tileGap = 0.0F;
    float groupGap = 0.0F;
    float newGroupSize = 0.0F; // a workspace with just the dragged window in it
    float edgeReach = 0.0F;    // how far in front of a group still counts as "just before" it
  };

  struct Drop {
    std::size_t group = 0;
    std::size_t index = 0; // among the other windows of the group
    bool newGroup = false; // a new workspace in front of `group`
    bool operator==(const Drop&) const = default;
  };

  struct Layout {
    std::vector<float> groupMain;
    std::vector<float> groupSize;
    std::vector<std::vector<float>> tileMain; // from the start of the group; the dragged tile keeps its place
    float slotMain = 0.0F;                    // the room kept for the dragged window
    float slotSize = 0.0F;
    bool operator==(const Layout&) const = default;
  };

  struct Aim {
    Drop drop;
    // The pointer is just before this group: held there, it asks for a new workspace.
    std::optional<std::size_t> edge;
  };

  [[nodiscard]] Drop home(const Strip& strip);
  [[nodiscard]] Layout arrange(const Strip& strip, const Drop& drop);
  [[nodiscard]] Layout mix(const Layout& from, const Layout& to, float t);
  // A whole workspace on the move: `index` is its place among the others.
  [[nodiscard]] Layout arrangeGroup(const Strip& strip, std::size_t index);
  // `middle` is that of the dragged workspace. It changes places with a neighbour once its edge is
  // over the neighbour's middle.
  [[nodiscard]] std::size_t aimGroup(const Strip& strip, const Layout& shown, std::size_t current, float middle);
  // `shown` is the layout of `current`, which the pointer moves over.
  [[nodiscard]] Aim aim(const Strip& strip, const Layout& shown, const Drop& current, float pointer);

} // namespace taskbar_window_drag
