#pragma once

// Pure geometry for the screen frame, split out so it can be tested without a compositor,
// a renderer or a live bar. Frame::buildFrameScene is a thin translation of these results
// into scene nodes; everything that decides *where* the frame paints lives here.

#include "config/config_types.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <string_view>
#include <vector>

namespace frame_geometry {

  enum class Edge : int { None = -1, Top = 0, Bottom = 1, Left = 2, Right = 3 };

  struct Insets {
    float left = 0.0F;
    float top = 0.0F;
    float right = 0.0F;
    float bottom = 0.0F;

    bool operator==(const Insets&) const = default;
  };

  struct Rect {
    float x = 0.0F;
    float y = 0.0F;
    float width = 0.0F;
    float height = 0.0F;

    [[nodiscard]] bool empty() const noexcept { return width <= 0.0F || height <= 0.0F; }
    bool operator==(const Rect&) const = default;
  };

  [[nodiscard]] inline Edge edgeForPosition(std::string_view position) noexcept {
    if (position == "bottom") {
      return Edge::Bottom;
    }
    if (position == "left") {
      return Edge::Left;
    }
    if (position == "right") {
      return Edge::Right;
    }
    return Edge::Top;
  }

  // The bar the frame defers to, for fill and for its edge alike. Deliberately independent of
  // `reserveSpace`: a bar occupies its edge whether or not it displaces windows.
  [[nodiscard]] inline const BarConfig* styleBar(const Config& config) noexcept {
    for (const auto& bar : config.bars) {
      if (bar.enabled) {
        return &bar;
      }
    }
    return nullptr;
  }

  // A bar tab has to rise at least this far above its rail to read as a tab.
  inline constexpr float kMinIslandRise = 6.0F;

  // With bar islands the bar's edge is a rail like the other three and the bar paints only its
  // tabs on top of it. This is how deep that rail is painted: the frame's thickness, held below
  // the bar's so the tabs keep some height, and never less than the bleed, which is painted
  // inward on every edge anyway.
  [[nodiscard]] inline float islandRailDepth(const ShellConfig::FrameConfig& cfg, const BarConfig& bar) noexcept {
    const auto thickness = static_cast<float>(std::max(0, cfg.thickness));
    const auto barThickness = static_cast<float>(std::max(0, bar.thickness));
    const auto bleed = static_cast<float>(std::max(0, cfg.bleed));
    return std::max(std::min(thickness, std::max(0.0F, barThickness - kMinIslandRise)), bleed);
  }

  // Reserved insets of the hole from each output edge. The bar's edge takes the bar's own
  // thickness — never thickness + frame thickness — but only while the band is still the
  // bar's. Once the bar has gone AND released the band, windows own it and the frame falls
  // back to its own thickness so the border still closes.
  [[nodiscard]] inline Insets
  holeInsets(const ShellConfig::FrameConfig& cfg, const BarConfig* bar, bool barVisible, bool barReserves) noexcept {
    const auto thickness = static_cast<float>(std::max(0, cfg.thickness));
    Insets insets{thickness, thickness, thickness, thickness};
    if (bar == nullptr || (!barVisible && !barReserves)) {
      return insets;
    }
    // Islands: the bar's edge is a thin rail. Windows stop at the bar, far above that rail, so
    // there is no compositor gap for the bleed to cover there; taking it off here is what keeps
    // the painted rail at islandRailDepth().
    const auto barThickness = cfg.barIslands
        ? std::max(0.0F, islandRailDepth(cfg, *bar) - static_cast<float>(std::max(0, cfg.bleed)))
        : static_cast<float>(std::max(0, bar->thickness));
    switch (edgeForPosition(bar->position)) {
    case Edge::Bottom:
      insets.bottom = barThickness;
      break;
    case Edge::Left:
      insets.left = barThickness;
      break;
    case Edge::Right:
      insets.right = barThickness;
      break;
    default:
      insets.top = barThickness;
      break;
    }
    return insets;
  }

  // Opacity of the frame fill. Matching the bar does NOT depend on reservation: a bar that
  // reserves nothing still sits on screen and still has to match.
  [[nodiscard]] inline float fillOpacity(const ShellConfig::FrameConfig& cfg, const BarConfig* bar) noexcept {
    if (cfg.matchBar && bar != nullptr) {
      return std::clamp(bar->backgroundOpacity, 0.0F, 1.0F);
    }
    return std::clamp(cfg.opacity, 0.0F, 1.0F);
  }

  // The edge the frame must not paint over, i.e. the one the bar is currently occupying.
  [[nodiscard]] inline Edge cededEdge(const BarConfig* bar, bool barVisible) noexcept {
    return (bar != nullptr && barVisible) ? edgeForPosition(bar->position) : Edge::None;
  }

  // With bar islands nothing is ceded: the frame paints its rail under the bar's tabs.
  [[nodiscard]] inline Edge
  cededEdge(const ShellConfig::FrameConfig& cfg, const BarConfig* bar, bool barVisible) noexcept {
    return cfg.barIslands ? Edge::None : cededEdge(bar, barVisible);
  }

  // The hole actually painted around: the reserved hole pulled inward by the bleed, so the
  // frame covers the gap the compositor leaves between the reserved area and the window.
  [[nodiscard]] inline Rect paintedHole(float w, float h, const Insets& reserved, int bleed) noexcept {
    const auto b = static_cast<float>(std::max(0, bleed));
    const float x = std::clamp(reserved.left + b, 0.0F, w);
    const float y = std::clamp(reserved.top + b, 0.0F, h);
    return Rect{
        x, y, std::max(0.0F, w - reserved.left - reserved.right - (2.0F * b)),
        std::max(0.0F, h - reserved.top - reserved.bottom - (2.0F * b))
    };
  }

  // A radius past half the hole would make the corner arcs self-intersect.
  [[nodiscard]] inline float clampRadius(int radius, const Rect& hole) noexcept {
    return std::max(0.0F, std::min({static_cast<float>(radius), hole.width * 0.5F, hole.height * 0.5F}));
  }

  // The four frame rails: the output minus the bar's reserved band, minus the painted hole.
  // Disjoint by construction so nothing double-blends at fractional opacity.
  [[nodiscard]] inline std::array<Rect, 4>
  rails(float w, float h, const Insets& reserved, const Rect& hole, Edge barEdge) noexcept {
    float left = 0.0F;
    float top = 0.0F;
    float right = w;
    float bottom = h;
    switch (barEdge) {
    case Edge::Bottom:
      bottom = std::clamp(h - reserved.bottom, 0.0F, h);
      break;
    case Edge::Top:
      top = std::clamp(reserved.top, 0.0F, h);
      break;
    case Edge::Left:
      left = std::clamp(reserved.left, 0.0F, w);
      break;
    case Edge::Right:
      right = std::clamp(w - reserved.right, 0.0F, w);
      break;
    default:
      break;
    }
    const float width = std::max(0.0F, right - left);
    const float holeRight = hole.x + hole.width;
    const float holeBottom = hole.y + hole.height;
    return {
        Rect{left, top, width, hole.y - top},                            // top
        Rect{left, holeBottom, width, bottom - holeBottom},              // bottom
        Rect{left, hole.y, hole.x - left, holeBottom - hole.y},          // left
        Rect{holeRight, hole.y, right - holeRight, holeBottom - hole.y}, // right
    };
  }

  // End caps inside the bar's band. Our reservation strips inset the bar on the two edges
  // perpendicular to it, so it cannot reach the corners; these fill them, in the bar's fill.
  // Sized by the RESERVED inset, never the painted one — bleeding them further would reach
  // past the bar's edge and clip its outermost widget.
  [[nodiscard]] inline std::array<Rect, 2> endCaps(float w, float h, const Insets& reserved, Edge barEdge) noexcept {
    const float bandTop = std::clamp(reserved.top, 0.0F, h);
    const float bandBottom = std::clamp(h - reserved.bottom, 0.0F, h);
    const float bandLeft = std::clamp(reserved.left, 0.0F, w);
    const float bandRight = std::clamp(w - reserved.right, 0.0F, w);
    switch (barEdge) {
    case Edge::Bottom:
      return {
          Rect{0.0F, bandBottom, bandLeft, h - bandBottom},
          Rect{bandRight, bandBottom, w - bandRight, h - bandBottom},
      };
    case Edge::Top:
      return {
          Rect{0.0F, 0.0F, bandLeft, bandTop},
          Rect{bandRight, 0.0F, w - bandRight, bandTop},
      };
    case Edge::Left:
      return {
          Rect{0.0F, 0.0F, bandLeft, bandTop},
          Rect{0.0F, bandBottom, bandLeft, h - bandBottom},
      };
    case Edge::Right:
      return {
          Rect{bandRight, 0.0F, w - bandRight, bandTop},
          Rect{bandRight, bandBottom, w - bandRight, h - bandBottom},
      };
    default:
      return {Rect{}, Rect{}};
    }
  }

  // The workspace rail: `count` equal marks in a row, centred on one rail of the frame and
  // centred across its depth. Half the rail's length at most, so it reads as an indicator and
  // not as a second border.
  [[nodiscard]] inline std::vector<Rect>
  workspaceMarks(Edge edge, float w, float h, const Rect& hole, std::size_t count) {
    std::vector<Rect> marks;
    if (count == 0 || edge == Edge::None || hole.empty()) {
      return marks;
    }
    const bool vertical = edge == Edge::Left || edge == Edge::Right;
    const float holeRight = hole.x + hole.width;
    const float holeBottom = hole.y + hole.height;
    float railStart = 0.0F; // where the rail begins across its depth
    float railDepth = 0.0F;
    switch (edge) {
    case Edge::Left:
      railDepth = hole.x;
      break;
    case Edge::Right:
      railStart = holeRight;
      railDepth = w - holeRight;
      break;
    case Edge::Top:
      railDepth = hole.y;
      break;
    default:
      railStart = holeBottom;
      railDepth = h - holeBottom;
      break;
    }
    if (railDepth < 2.0F) {
      return marks;
    }
    constexpr float kGap = 4.0F;
    constexpr float kLongestMark = 48.0F;
    const auto n = static_cast<float>(count);
    const float along = vertical ? hole.height : hole.width;
    const float gaps = (n - 1.0F) * kGap;
    const float length = std::floor(std::min(kLongestMark, ((along * 0.5F) - gaps) / n));
    if (length < 2.0F) {
      return marks;
    }
    const float markDepth = std::clamp(std::round(railDepth * 0.5F), 2.0F, 6.0F);
    const float across = railStart + std::round((railDepth - markDepth) * 0.5F);
    float cursor = (vertical ? hole.y : hole.x) + std::round((along - ((n * length) + gaps)) * 0.5F);
    marks.reserve(count);
    for (std::size_t i = 0; i < count; ++i) {
      marks.push_back(vertical ? Rect{across, cursor, markDepth, length} : Rect{cursor, across, length, markDepth});
      cursor += length + kGap;
    }
    return marks;
  }

  // A stretch of the frame's perimeter as rectangles on the rails it runs along. The perimeter
  // is measured in px along the output's outer edge, clockwise from the top-left corner. `from`
  // may be any value (it wraps) and `length` is at most one lap. Where the stretch turns a
  // corner it comes back in two pieces. A rail of no depth gives nothing, and neither does
  // `skip`, the edge a bar has to itself.
  [[nodiscard]] inline std::vector<Rect>
  perimeterStretch(float w, float h, const Rect& hole, float from, float length, Edge skip = Edge::None) {
    std::vector<Rect> out;
    const float lap = 2.0F * (w + h);
    if (lap <= 0.0F || length <= 0.0F) {
      return out;
    }
    length = std::min(length, lap);
    from = std::fmod(from, lap);
    if (from < 0.0F) {
      from += lap;
    }
    const float holeRight = hole.x + hole.width;
    const float holeBottom = hole.y + hole.height;
    struct Side {
      Edge edge;
      float start;
      float end;
    };
    const std::array<Side, 4> sides{{
        {Edge::Top, 0.0F, w},
        {Edge::Right, w, w + h},
        {Edge::Bottom, w + h, (2.0F * w) + h},
        {Edge::Left, (2.0F * w) + h, lap},
    }};
    // A stretch that runs past the end of the lap continues at its start: test it one lap back too.
    for (const float shift : {0.0F, -lap}) {
      const float stretchStart = from + shift;
      const float stretchEnd = stretchStart + length;
      for (const Side& side : sides) {
        if (side.edge == skip) {
          continue;
        }
        const float a = std::max(stretchStart, side.start);
        const float b = std::min(stretchEnd, side.end);
        if (b - a <= 0.0F) {
          continue;
        }
        Rect piece;
        switch (side.edge) {
        case Edge::Top:
          piece = Rect{a, 0.0F, b - a, hole.y};
          break;
        case Edge::Right:
          piece = Rect{holeRight, a - w, w - holeRight, b - a};
          break;
        case Edge::Bottom:
          piece = Rect{w - (b - (w + h)), holeBottom, b - a, h - holeBottom};
          break;
        default:
          piece = Rect{0.0F, h - (b - ((2.0F * w) + h)), hole.x, b - a};
          break;
        }
        if (!piece.empty()) {
          out.push_back(piece);
        }
      }
    }
    return out;
  }

  [[nodiscard]] constexpr Edge oppositeEdge(Edge edge) noexcept {
    switch (edge) {
    case Edge::Top:
      return Edge::Bottom;
    case Edge::Bottom:
      return Edge::Top;
    case Edge::Left:
      return Edge::Right;
    case Edge::Right:
      return Edge::Left;
    default:
      return Edge::None;
    }
  }

  // The progress line: a thin track on the inner side of one rail, along the straight part of
  // the hole's edge, and the part of it that is filled. Empty rects when the rail cannot hold one.
  struct ProgressLine {
    Rect track;
    Rect fill;
  };

  [[nodiscard]] inline ProgressLine
  progressLine(Edge edge, float w, float h, const Rect& hole, float radius, float fraction) noexcept {
    ProgressLine line;
    if (edge == Edge::None || hole.empty()) {
      return line;
    }
    const bool vertical = edge == Edge::Left || edge == Edge::Right;
    const float holeRight = hole.x + hole.width;
    const float holeBottom = hole.y + hole.height;
    float railDepth = 0.0F;
    float across = 0.0F; // set below, once the line's depth is known
    switch (edge) {
    case Edge::Left:
      railDepth = hole.x;
      break;
    case Edge::Right:
      railDepth = w - holeRight;
      break;
    case Edge::Top:
      railDepth = hole.y;
      break;
    default:
      railDepth = h - holeBottom;
      break;
    }
    const float along = (vertical ? hole.height : hole.width) - (2.0F * std::max(0.0F, radius));
    if (railDepth < 2.0F || along < 8.0F) {
      return line;
    }
    const float depth = std::clamp(std::round(railDepth * 0.4F), 2.0F, 4.0F);
    switch (edge) {
    case Edge::Left:
      across = hole.x - depth;
      break;
    case Edge::Right:
      across = holeRight;
      break;
    case Edge::Top:
      across = hole.y - depth;
      break;
    default:
      across = holeBottom;
      break;
    }
    const float start = (vertical ? hole.y : hole.x) + std::max(0.0F, radius);
    const float filled = std::round(along * std::clamp(fraction, 0.0F, 1.0F));
    line.track = vertical ? Rect{across, start, depth, along} : Rect{start, across, along, depth};
    line.fill = vertical ? Rect{across, start, depth, filled} : Rect{start, across, filled, depth};
    return line;
  }

  [[nodiscard]] inline bool overlaps(const Rect& a, const Rect& b) noexcept {
    if (a.empty() || b.empty()) {
      return false;
    }
    return a.x < b.x + b.width && b.x < a.x + a.width && a.y < b.y + b.height && b.y < a.y + a.height;
  }

} // namespace frame_geometry
