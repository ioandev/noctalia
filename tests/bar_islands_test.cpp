// Geometry rules for the bar's islands and for the workspace rail.
//
// Both draw on the screen frame: the islands are the bar's sections as tabs on the frame's
// rail, the workspace rail is a row of marks on one of its edges. The cases below are the
// ones where two translucent shapes could overlap (and blend twice), or where something
// would be drawn off its rail.

#include "shell/bar/bar_islands.h"
#include "shell/frame/frame_geometry.h"

#include <array>
#include <cstddef>
#include <print>
#include <string>
#include <vector>

namespace {

  int g_failures = 0;

  void expect(bool condition, const std::string& message) {
    if (!condition) {
      std::println(stderr, "bar_islands: FAIL: {}", message);
      ++g_failures;
    }
  }

  BarConfig barAt(const char* position, int thickness) {
    BarConfig bar;
    bar.position = position;
    bar.thickness = thickness;
    bar.enabled = true;
    return bar;
  }

  ShellConfig::FrameConfig islandFrame(int thickness, int radius, int bleed) {
    ShellConfig::FrameConfig cfg;
    cfg.enabled = true;
    cfg.barIslands = true;
    cfg.thickness = thickness;
    cfg.radius = radius;
    cfg.bleed = bleed;
    return cfg;
  }

  // The bar's edge becomes a rail of the frame's own thickness, and stays the bar's band
  // when islands are off.
  void checkRailUnderTheTabs() {
    const BarConfig bar = barAt("bottom", 28);
    auto cfg = islandFrame(8, 12, 0);

    const auto insets = frame_geometry::holeInsets(cfg, &bar, true, true);
    expect(insets.bottom == 8.0F, "islands: the bar's edge is inset by the frame's thickness, not the bar's");
    expect(insets.top == 8.0F && insets.left == 8.0F && insets.right == 8.0F, "islands: other edges unchanged");
    expect(
        frame_geometry::cededEdge(cfg, &bar, true) == frame_geometry::Edge::None,
        "islands: the frame paints the rail under the bar instead of ceding the edge"
    );

    cfg.barIslands = false;
    expect(
        frame_geometry::holeInsets(cfg, &bar, true, true).bottom == 28.0F, "no islands: the bar's band is the bar's"
    );
    expect(frame_geometry::cededEdge(cfg, &bar, true) == frame_geometry::Edge::Bottom, "no islands: the edge is ceded");
  }

  // The bleed is painted inward on every edge. On the bar's edge the rail must still end up
  // exactly as deep as the tabs assume, or tab and rail overlap and blend twice.
  void checkBleedDoesNotThickenTheRail() {
    const BarConfig bar = barAt("bottom", 28);
    for (const int bleed : {0, 4, 8, 16}) {
      const auto cfg = islandFrame(8, 12, bleed);
      const auto insets = frame_geometry::holeInsets(cfg, &bar, true, true);
      const auto hole = frame_geometry::paintedHole(1920.0F, 1080.0F, insets, cfg.bleed);
      const float painted = 1080.0F - (hole.y + hole.height);
      const auto m = bar_islands::metrics(cfg, bar);
      expect(painted == m.rail, "bleed " + std::to_string(bleed) + ": painted rail equals the rail the tabs stand on");
      expect(m.rail + m.rise == 28.0F, "bleed " + std::to_string(bleed) + ": rail and rise make up the bar");
    }
  }

  // A frame as thick as the bar would leave no tab: the rail is held below the bar.
  void checkTabsKeepSomeHeight() {
    const BarConfig bar = barAt("bottom", 28);
    const auto m = bar_islands::metrics(islandFrame(40, 12, 0), bar);
    expect(m.rise >= frame_geometry::kMinIslandRise, "thick frame: a tab still rises above the rail");
    expect(m.radius + m.foot <= m.rise, "shoulder and foot share the rise without crossing");

    const auto square = bar_islands::metrics(islandFrame(8, 0, 0), bar);
    expect(square.radius == 0.0F && square.foot == 0.0F, "radius 0: square tabs, no feet");
    expect(square.lead == 0.0F, "radius 0: the first tab starts where the frame's side ends, no slot between");
    expect(
        bar_islands::metrics(islandFrame(8, 0, 6), bar).lead == 6.0F, "radius 0: with a bleed, where the bleed ends"
    );
  }

  // The first tab's foot must not reach into the frame's inner corner.
  void checkTabsClearTheCorners() {
    const BarConfig bar = barAt("bottom", 28);
    const auto cfg = islandFrame(8, 12, 6);
    const auto m = bar_islands::metrics(cfg, bar);
    const float cornerEnd = 6.0F + 12.0F; // bleed + radius, from the bar's end
    expect(m.lead - m.foot >= cornerEnd, "the foot starts after the frame's corner");

    const float length = 1000.0F;
    const auto tabs = bar_islands::tabs(
        {bar_islands::Span{0.0F, 200.0F}.grown(10.0F), bar_islands::Span{}.grown(10.0F),
         bar_islands::Span{850.0F, 1000.0F}.grown(10.0F)},
        m, length
    );
    expect(tabs.size() == 2, "an empty section draws no tab");
    if (tabs.size() == 2) {
      expect(tabs[0].start >= m.lead, "first tab keeps its lead from the start of the bar");
      expect(tabs[1].end <= length - m.lead, "last tab keeps its lead from the end of the bar");
    }
  }

  // Two tabs too close for both feet are one tab; far enough apart they stay two.
  void checkCloseTabsMerge() {
    const BarConfig bar = barAt("bottom", 28);
    const auto m = bar_islands::metrics(islandFrame(8, 12, 0), bar);
    const float pad = 10.0F;
    const float tooClose = (2.0F * pad) + (2.0F * m.foot) + bar_islands::kMinGap - 1.0F;

    const auto merged = bar_islands::tabs(
        {bar_islands::Span{100.0F, 300.0F}.grown(pad), bar_islands::Span{300.0F + tooClose, 600.0F}.grown(pad)}, m,
        2000.0F
    );
    expect(merged.size() == 1, "tabs whose feet would touch are drawn as one");
    if (merged.size() == 1) {
      expect(merged[0].start == 90.0F && merged[0].end == 610.0F, "the merged tab covers both sections");
    }

    const auto apart = bar_islands::tabs(
        {bar_islands::Span{100.0F, 300.0F}.grown(pad), bar_islands::Span{300.0F + tooClose + 1.0F, 600.0F}.grown(pad)},
        m, 2000.0F
    );
    expect(apart.size() == 2, "one pixel more and they are two tabs");

    // An open attached panel is wider than the section under it and arrives last: its tab
    // swallows the section's, wherever it sits in the list.
    const auto underPanel = bar_islands::tabs(
        {bar_islands::Span{100.0F, 300.0F}, bar_islands::Span{900.0F, 1100.0F}, bar_islands::Span{1700.0F, 1900.0F},
         bar_islands::Span{700.0F, 1300.0F}},
        m, 2000.0F
    );
    expect(underPanel.size() == 3, "a panel over the centre section still leaves three tabs");
    if (underPanel.size() == 3) {
      expect(underPanel[1].start == 700.0F && underPanel[1].end == 1300.0F, "the centre tab is as wide as the panel");
    }
  }

  // Islands follow the bar the frame defers to, and need the frame.
  void checkActive() {
    Config config;
    config.bars.clear();
    config.bars.push_back(barAt("bottom", 28));
    config.shell.frame = islandFrame(8, 12, 0);
    expect(bar_islands::active(config, config.bars[0]), "frame on, islands on: active");
    expect(!bar_islands::active(config, barAt("left", 28)), "a second bar on another edge stays a band");
    config.shell.frame.enabled = false;
    expect(!bar_islands::active(config, config.bars[0]), "no frame, no rail to stand on: not active");
  }

  // Workspace marks sit inside their rail, do not overlap, and are centred on it.
  void checkWorkspaceMarks() {
    using frame_geometry::Edge;
    const float w = 1920.0F;
    const float h = 1080.0F;
    const frame_geometry::Insets insets{8.0F, 8.0F, 8.0F, 8.0F};
    const auto hole = frame_geometry::paintedHole(w, h, insets, 0);

    for (const Edge edge : {Edge::Left, Edge::Right, Edge::Top, Edge::Bottom}) {
      const std::string name = "edge " + std::to_string(static_cast<int>(edge));
      const auto marks = frame_geometry::workspaceMarks(edge, w, h, hole, 5);
      expect(marks.size() == 5, name + ": one mark per workspace");
      const bool vertical = edge == Edge::Left || edge == Edge::Right;
      for (std::size_t i = 0; i < marks.size(); ++i) {
        const auto& mark = marks[i];
        expect(!frame_geometry::overlaps(mark, hole), name + ": a mark never reaches into the desktop");
        expect(
            mark.x >= 0.0F && mark.y >= 0.0F && mark.x + mark.width <= w && mark.y + mark.height <= h,
            name + ": a mark stays on the output"
        );
        if (i > 0) {
          expect(!frame_geometry::overlaps(mark, marks[i - 1]), name + ": marks do not overlap");
        }
      }
      if (marks.size() == 5) {
        const float first = vertical ? marks.front().y : marks.front().x;
        const float last = vertical ? marks.back().y + marks.back().height : marks.back().x + marks.back().width;
        const float before = first - (vertical ? hole.y : hole.x);
        const float after = (vertical ? hole.y + hole.height : hole.x + hole.width) - last;
        expect(before - after <= 1.0F && after - before <= 1.0F, name + ": the row is centred on its rail");
      }
    }

    expect(frame_geometry::workspaceMarks(Edge::Left, w, h, hole, 0).empty(), "no workspaces, no marks");
    expect(frame_geometry::workspaceMarks(Edge::None, w, h, hole, 5).empty(), "no edge, no marks");
    const auto crowded = frame_geometry::workspaceMarks(Edge::Left, w, h, hole, 400);
    expect(crowded.empty(), "more workspaces than the rail can show legibly: nothing, not slivers");
    const auto noRail = frame_geometry::paintedHole(w, h, frame_geometry::Insets{}, 0);
    expect(frame_geometry::workspaceMarks(Edge::Left, w, h, noRail, 5).empty(), "no rail to draw on: no marks");
  }

} // namespace

int main() {
  checkRailUnderTheTabs();
  checkBleedDoesNotThickenTheRail();
  checkTabsKeepSomeHeight();
  checkTabsClearTheCorners();
  checkCloseTabsMerge();
  checkActive();
  checkWorkspaceMarks();

  if (g_failures == 0) {
    std::println("bar_islands: all checks passed");
    return 0;
  }
  std::println(stderr, "bar_islands: {} failure(s)", g_failures);
  return 1;
}
