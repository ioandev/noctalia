#include "shell/bar/widgets/taskbar_window_drag.h"

#include <algorithm>
#include <cmath>

namespace taskbar_window_drag {

  namespace {
    bool lifted(const Strip& strip, std::size_t group, std::size_t tile) {
      return group == strip.sourceGroup && tile == strip.sourceTile;
    }

    std::size_t otherTiles(const Strip& strip, std::size_t group) {
      return strip.groups[group].tiles.size() - (group == strip.sourceGroup ? 1U : 0U);
    }

    // A workspace of its own for a window that already has one, in the same place, changes nothing.
    bool pointlessEdge(const Strip& strip, std::size_t group) {
      return strip.sourceGroup != kNowhere
          && otherTiles(strip, strip.sourceGroup) == 0
          && (group == strip.sourceGroup || group == strip.sourceGroup + 1);
    }
  } // namespace

  Drop home(const Strip& strip) { return {.group = strip.sourceGroup, .index = strip.sourceTile, .newGroup = false}; }

  Layout arrange(const Strip& strip, const Drop& drop) {
    Layout out;
    const std::size_t count = strip.groups.size();
    out.groupMain.reserve(count);
    out.groupSize.reserve(count);
    out.tileMain.reserve(count);
    if (count == 0) {
      return out;
    }
    const float pitch = strip.tileSize + strip.tileGap;
    float cursor = strip.groups.front().main;
    for (std::size_t g = 0; g < count; ++g) {
      const Group& group = strip.groups[g];
      if (drop.newGroup && drop.group == g) {
        out.slotMain = cursor;
        out.slotSize = strip.newGroupSize;
        cursor += strip.newGroupSize + strip.groupGap;
      }
      const bool target = !drop.newGroup && drop.group == g;
      float next = group.tiles.empty() ? group.end + strip.tileGap : group.tiles.front().main;
      std::vector<float> tiles;
      tiles.reserve(group.tiles.size());
      std::size_t index = 0;
      const auto makeRoom = [&] {
        if (target && index == drop.index) {
          out.slotMain = cursor + next;
          out.slotSize = strip.tileSize;
          next += pitch;
        }
      };
      for (std::size_t t = 0; t < group.tiles.size(); ++t) {
        if (lifted(strip, g, t)) {
          tiles.push_back(group.tiles[t].main);
          continue;
        }
        makeRoom();
        tiles.push_back(next);
        next += group.tiles[t].size + strip.tileGap;
        ++index;
      }
      makeRoom();
      const float size = group.size + (target ? pitch : 0.0F) - (g == strip.sourceGroup ? pitch : 0.0F);
      out.groupMain.push_back(cursor);
      out.groupSize.push_back(size);
      out.tileMain.push_back(std::move(tiles));
      cursor += size + strip.groupGap;
    }
    // A new workspace takes more than the window leaves behind, and a window from another bar
    // leaves nothing: share the difference on both sides.
    const float over = cursor - strip.groupGap - (strip.groups.back().main + strip.groups.back().size);
    if (std::abs(over) > 0.5F) {
      const float shift = std::round(over * 0.5F);
      out.slotMain -= shift;
      for (float& main : out.groupMain) {
        main -= shift;
      }
    }
    return out;
  }

  Layout arrangeGroup(const Strip& strip, std::size_t index) {
    Layout out;
    const std::size_t count = strip.groups.size();
    out.groupMain.resize(count);
    out.groupSize.reserve(count);
    out.tileMain.reserve(count);
    for (const Group& group : strip.groups) {
      out.groupSize.push_back(group.size);
      std::vector<float>& tiles = out.tileMain.emplace_back();
      for (const Tile& tile : group.tiles) {
        tiles.push_back(tile.main);
      }
    }
    if (count == 0) {
      return out;
    }
    float cursor = strip.groups.front().main;
    const auto place = [&](std::size_t g) {
      out.groupMain[g] = cursor;
      cursor += strip.groups[g].size + strip.groupGap;
    };
    std::size_t position = 0;
    for (std::size_t g = 0; g < count; ++g) {
      if (g == strip.sourceGroup) {
        continue;
      }
      if (position == index) {
        place(strip.sourceGroup);
      }
      place(g);
      ++position;
    }
    if (index >= position) {
      place(strip.sourceGroup);
    }
    out.slotMain = out.groupMain[strip.sourceGroup];
    out.slotSize = strip.groups[strip.sourceGroup].size;
    return out;
  }

  std::size_t aimGroup(const Strip& strip, const Layout& shown, std::size_t current, float middle) {
    const float half = strip.groups[strip.sourceGroup].size * 0.5F;
    std::size_t index = 0;
    std::size_t position = 0;
    for (std::size_t g = 0; g < strip.groups.size(); ++g) {
      if (g == strip.sourceGroup) {
        continue;
      }
      const float other = shown.groupMain[g] + (strip.groups[g].size * 0.5F);
      const bool behind = position < current ? middle - half >= other : middle + half > other;
      index += behind ? 1U : 0U;
      ++position;
    }
    return index;
  }

  Layout mix(const Layout& from, const Layout& to, float t) {
    Layout out = to;
    for (std::size_t g = 0; g < to.groupMain.size(); ++g) {
      out.groupMain[g] = std::lerp(from.groupMain[g], to.groupMain[g], t);
      out.groupSize[g] = std::lerp(from.groupSize[g], to.groupSize[g], t);
      for (std::size_t i = 0; i < to.tileMain[g].size(); ++i) {
        out.tileMain[g][i] = std::lerp(from.tileMain[g][i], to.tileMain[g][i], t);
      }
    }
    out.slotMain = std::lerp(from.slotMain, to.slotMain, t);
    out.slotSize = std::lerp(from.slotSize, to.slotSize, t);
    return out;
  }

  Aim aim(const Strip& strip, const Layout& shown, const Drop& current, float pointer) {
    const std::size_t count = strip.groups.size();
    if (count == 0) {
      return {.drop = current, .edge = std::nullopt};
    }
    if (current.newGroup
        && pointer >= shown.slotMain - strip.groupGap - strip.edgeReach
        && pointer < shown.groupMain[current.group] + strip.groups[current.group].labelMiddle) {
      return {.drop = current, .edge = current.group};
    }

    // The first group whose label is still ahead of the pointer.
    std::size_t ahead = 0;
    while (ahead < count && pointer >= shown.groupMain[ahead] + strip.groups[ahead].labelMiddle) {
      ++ahead;
    }
    const Drop front{.group = 0, .index = 0, .newGroup = false};
    const Drop endOfPrevious =
        ahead == 0 ? front : Drop{.group = ahead - 1, .index = otherTiles(strip, ahead - 1), .newGroup = false};

    const bool atEdge =
        ahead < count && (ahead == 0 || pointer >= shown.groupMain[ahead] - strip.groupGap - strip.edgeReach);
    if (atEdge && !pointlessEdge(strip, ahead)) {
      // Moving the room now would push the label away from under the pointer, so it stays when it
      // is already next to this edge.
      const bool adjacent = current == endOfPrevious || current == Drop{.group = ahead, .index = 0, .newGroup = false};
      return {.drop = adjacent ? current : endOfPrevious, .edge = ahead};
    }
    if (ahead == 0) {
      return {.drop = front, .edge = std::nullopt};
    }

    const std::size_t g = ahead - 1;
    std::size_t index = 0;
    for (std::size_t t = 0; t < strip.groups[g].tiles.size(); ++t) {
      if (!lifted(strip, g, t)
          && pointer > shown.groupMain[g] + shown.tileMain[g][t] + (strip.groups[g].tiles[t].size * 0.5F)) {
        ++index;
      }
    }
    return {.drop = {.group = g, .index = index, .newGroup = false}, .edge = std::nullopt};
  }

} // namespace taskbar_window_drag
