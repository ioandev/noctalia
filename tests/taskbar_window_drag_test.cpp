// Making room for a window dragged along the taskbar.

#include "shell/bar/widgets/taskbar_window_drag.h"
#include "tests/test_check.h"

#include <algorithm>
#include <cmath>
#include <cstddef>

using namespace taskbar_window_drag;

namespace {

  // Workspaces with 2, 2, 1 and 0 windows: label 8..18, 20 px tiles, 4 px between things.
  Strip strip(std::size_t sourceGroup, std::size_t sourceTile) {
    Strip s{
        .groups = {},
        .sourceGroup = sourceGroup,
        .sourceTile = sourceTile,
        .tileSize = 20.0F,
        .tileGap = 4.0F,
        .groupGap = 4.0F,
        .newGroupSize = 36.0F,
        .edgeReach = 12.0F,
    };
    float main = 0.0F;
    for (const std::size_t windows : {2U, 2U, 1U, 0U}) {
      Group g{.main = main, .size = 0.0F, .labelMiddle = 13.0F, .end = 18.0F, .tiles = {}};
      for (std::size_t i = 0; i < windows; ++i) {
        g.tiles.push_back({.main = g.end + 4.0F, .size = 20.0F});
        g.end += 24.0F;
      }
      g.size = g.end + 8.0F;
      main += g.size + 4.0F;
      s.groups.push_back(g);
    }
    return s;
  }

  bool near(float a, float b) { return std::abs(a - b) < 0.01F; }

  float right(const Strip& s, const Layout& l) { return l.groupMain.back() + l.groupSize[s.groups.size() - 1]; }

} // namespace

int main() {
  // Lifting a window changes nothing until it is somewhere else.
  for (const auto& [g, t] : {std::pair{0U, 0U}, {0U, 1U}, {1U, 0U}, {2U, 0U}}) {
    const Strip s = strip(g, t);
    const Layout l = arrange(s, home(s));
    for (std::size_t i = 0; i < s.groups.size(); ++i) {
      TEST_CHECK(near(l.groupMain[i], s.groups[i].main));
      TEST_CHECK(near(l.groupSize[i], s.groups[i].size));
      for (std::size_t k = 0; k < s.groups[i].tiles.size(); ++k) {
        TEST_CHECK(near(l.tileMain[i][k], s.groups[i].tiles[k].main));
      }
    }
    TEST_CHECK(near(l.slotMain, s.groups[g].main + s.groups[g].tiles[t].main));
  }

  // Room opens where the window goes and closes where it was; the strip keeps its length.
  {
    const Strip s = strip(0, 0);
    const Layout l = arrange(s, {.group = 1, .index = 1, .newGroup = false});
    TEST_CHECK(near(l.groupSize[0], s.groups[0].size - 24.0F));
    TEST_CHECK(near(l.groupSize[1], s.groups[1].size + 24.0F));
    TEST_CHECK(near(l.groupMain[2], s.groups[2].main));
    TEST_CHECK(near(l.tileMain[1][1] - l.tileMain[1][0], 48.0F));
    TEST_CHECK(near(l.slotMain, l.groupMain[1] + l.tileMain[1][0] + 24.0F));
    TEST_CHECK(near(right(s, l), s.groups.back().main + s.groups.back().size));
  }
  // An empty workspace opens up behind its label.
  {
    const Strip s = strip(2, 0);
    const Layout l = arrange(s, {.group = 3, .index = 0, .newGroup = false});
    TEST_CHECK(near(l.slotMain, l.groupMain[3] + 22.0F));
  }

  // Wherever the pointer stands still, the room that opens there stays too.
  for (const auto& [g, t] : {std::pair{0U, 0U}, {0U, 1U}, {1U, 1U}, {2U, 0U}}) {
    const Strip s = strip(g, t);
    for (const float step : {1.0F, -1.0F, 37.0F, -37.0F}) {
      Drop drop = home(s);
      const float length = s.groups.back().main + s.groups.back().size;
      for (float p = step > 0.0F ? -10.0F : length + 10.0F; p > -11.0F && p < length + 11.0F; p += step) {
        for (int settle = 0; settle < 4; ++settle) {
          drop = aim(s, arrange(s, drop), drop, p).drop;
        }
        const Aim again = aim(s, arrange(s, drop), drop, p);
        TEST_CHECK(again.drop == drop);
        TEST_CHECK(!drop.newGroup); // only time makes a new workspace
        TEST_CHECK(drop.index <= s.groups[drop.group].tiles.size());
      }
    }
  }

  // Just before a label: an edge, which becomes a workspace and holds while the pointer is in it.
  {
    const Strip s = strip(0, 0);
    Drop drop = home(s);
    std::size_t edges = 0;
    for (float p = 0.0F; p < 200.0F; p += 1.0F) {
      const Aim a = aim(s, arrange(s, drop), drop, p);
      drop = a.drop;
      if (a.edge == 1U) {
        ++edges;
        const Drop made{.group = 1, .index = 0, .newGroup = true};
        const Aim held = aim(s, arrange(s, made), made, p);
        TEST_CHECK(held.drop == made);
        const Layout l = arrange(s, made);
        TEST_CHECK(l.slotMain >= l.groupMain[0] + l.groupSize[0]);
        TEST_CHECK(l.slotMain + l.slotSize <= l.groupMain[1]);
        TEST_CHECK(aim(s, l, made, l.groupMain[2] + 60.0F).drop.newGroup == false);
      }
    }
    TEST_CHECK(edges >= 15); // wide enough to hold a pointer in
  }
  // The only window of a workspace gains nothing from a new one in the same place.
  {
    const Strip s = strip(2, 0);
    const Layout l = arrange(s, home(s));
    TEST_CHECK(!aim(s, l, home(s), l.groupMain[2] + 2.0F).edge.has_value());
    TEST_CHECK(!aim(s, l, home(s), l.groupMain[3] + 2.0F).edge.has_value());
    TEST_CHECK(aim(s, l, home(s), l.groupMain[1] + 2.0F).edge == 1U);
  }
  // A window from another bar: nothing is missing here, and the room for it comes from both sides.
  {
    Strip s = strip(kNowhere, 0);
    const Layout rest = arrange(s, home(s));
    for (std::size_t g = 0; g < s.groups.size(); ++g) {
      TEST_CHECK(near(rest.groupMain[g], s.groups[g].main));
    }
    TEST_CHECK(rest.slotSize == 0.0F);
    Drop drop = home(s);
    for (float p = 0.0F; p < 220.0F; p += 1.0F) {
      const Aim a = aim(s, arrange(s, drop), drop, p);
      drop = a.drop;
      TEST_CHECK(drop.group < s.groups.size());
      const Layout l = arrange(s, drop);
      TEST_CHECK(near(l.groupMain[0], -12.0F) && near(right(s, l), right(s, rest) + 12.0F));
    }
  }
  // And one that has gone to another bar: the rest closes up around its middle.
  {
    const Strip s = strip(1, 0);
    const Layout l = arrange(s, {.group = kNowhere, .index = 0, .newGroup = false});
    TEST_CHECK(near(l.groupMain[0], 12.0F) && l.slotSize == 0.0F);
  }

  // A whole workspace: the others keep their order and close up, and it settles wherever it stops.
  for (const std::size_t source : {0U, 1U, 2U}) {
    Strip s = strip(source, 0);
    const Layout rest = arrangeGroup(s, source);
    for (std::size_t g = 0; g < s.groups.size(); ++g) {
      TEST_CHECK(near(rest.groupMain[g], s.groups[g].main));
    }
    const float length = s.groups.back().main + s.groups.back().size;
    for (const float step : {1.0F, -1.0F, 61.0F, -61.0F}) {
      std::size_t index = source;
      for (float p = step > 0.0F ? 0.0F : length; p >= 0.0F && p <= length; p += step) {
        for (int settle = 0; settle < 4; ++settle) {
          index = aimGroup(s, arrangeGroup(s, index), index, p);
        }
        TEST_CHECK(aimGroup(s, arrangeGroup(s, index), index, p) == index);
        TEST_CHECK(near(right(s, arrangeGroup(s, index)), length) || index == 3);
      }
      TEST_CHECK(std::abs(step) > 1.0F || index == (step > 0.0F ? 3U : 0U)); // both ends are in reach
    }
  }
  return 0;
}
