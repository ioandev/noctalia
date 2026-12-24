#pragma once

// Geometry of the bar's islands. With `[shell.frame] bar_islands` the bar is not one band
// across the screen but a tab per section (start, centre, end) that grows out of the frame's
// rail. Pure, so it can be tested without a compositor, a renderer or a live bar; the bar
// turns these results into scene nodes and the frame paints the rail the tabs stand on.

#include "config/config_types.h"
#include "shell/frame/frame_geometry.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <vector>

namespace bar_islands {

  // Flat rail left between the frame's inner corner and the foot of the first tab.
  inline constexpr float kCornerClearance = 4.0F;
  // Two tabs whose feet would come closer than this are drawn as one.
  inline constexpr float kMinGap = 6.0F;

  struct Metrics {
    float rail = 0.0F;     // depth of the frame's rail under the tabs
    float rise = 0.0F;     // how far a tab stands above the rail
    float radius = 0.0F;   // convex radius of a tab's two free corners
    float foot = 0.0F;     // concave radius where a tab meets the rail
    float lead = 0.0F;     // distance a tab keeps from each end of the bar
    bool floating = false; // cards ([bar.*] cards): free-standing, nothing to grow out of
    bool gathered = false; // cards sit side by side in the middle of the bar
    float gap = kMinGap;   // closest two tabs may come before they are drawn as one

    bool operator==(const Metrics&) const = default;
  };

  // Only the bar the frame defers to is drawn as islands: it is the one whose edge the frame
  // knows about.
  [[nodiscard]] inline bool active(const Config& config, const BarConfig& bar) noexcept {
    const auto& frame = config.shell.frame;
    const BarConfig* styling = frame_geometry::styleBar(config);
    return frame.enabled && frame.barIslands && styling != nullptr && styling->position == bar.position;
  }

  [[nodiscard]] inline Metrics metrics(const ShellConfig::FrameConfig& frame, const BarConfig& bar) noexcept {
    Metrics m;
    m.rail = frame_geometry::islandRailDepth(frame, bar);
    m.rise = std::max(0.0F, static_cast<float>(std::max(0, bar.thickness)) - m.rail);
    // The two curves of a tab's side share its rise: most of it to the round shoulder, the
    // rest to the foot, so neither can run into the other.
    const auto wanted = static_cast<float>(std::max(0, frame.radius));
    m.radius = std::min(wanted, std::floor(m.rise * 0.6F));
    m.foot = std::min(wanted, m.rise - m.radius);
    // The frame paints its inner corner `bleed` in from the end of the bar and `radius` wide.
    // A foot that reached into it would blend twice where the two overlap, so the first tab
    // starts past the corner and its own foot. A square frame has no corner to clear: there a
    // tab may start right where the frame's side ends, and the two meet in a plain angle
    // instead of leaving a slot a few pixels wide.
    m.lead = static_cast<float>(std::max(0, frame.bleed));
    if (wanted > 0.0F) {
      m.lead += wanted + kCornerClearance + m.foot;
    }
    return m;
  }

  // Cards: each lane is a rounded box of its own, as deep as the bar.
  [[nodiscard]] inline Metrics cardMetrics(const BarConfig& bar) noexcept {
    Metrics m;
    m.rise = static_cast<float>(std::max(0, bar.thickness));
    m.radius = std::min(static_cast<float>(std::max(0, bar.radius)), m.rise * 0.5F);
    m.floating = true;
    m.gathered = bar.cards == BarCards::Gathered;
    m.gap = static_cast<float>(std::max(0, bar.cardGap));
    return m;
  }

  // An extent along the bar.
  struct Span {
    float start = 0.0F;
    float end = 0.0F;

    [[nodiscard]] bool empty() const noexcept { return end - start < 1.0F; }
    // Grown by `by` at both ends; an empty span stays empty.
    [[nodiscard]] Span grown(float by) const noexcept { return empty() ? Span{} : Span{start - by, end + by}; }
    bool operator==(const Span&) const = default;
  };

  // The tabs along the bar, feet not included. `wanted` is what needs a tab under it, in any
  // order: the sections that hold something (already padded) and an open attached panel. Each
  // is kept `lead` away from both ends of the bar, and two that are too close for both their
  // feet are drawn as one.
  [[nodiscard]] inline std::vector<Span> tabs(std::vector<Span> wanted, const Metrics& m, float barLength) {
    std::erase_if(wanted, [](const Span& span) { return span.empty(); });
    std::ranges::sort(wanted, {}, &Span::start);
    std::vector<Span> out;
    const float lo = m.lead;
    const float hi = std::max(lo, barLength - m.lead);
    for (const Span& span : wanted) {
      const Span tab{std::clamp(span.start, lo, hi), std::clamp(span.end, lo, hi)};
      if (tab.empty()) {
        continue;
      }
      if (!out.empty() && tab.start - out.back().end < (2.0F * m.foot) + (m.floating ? 0.0F : m.gap)) {
        out.back().end = std::max(out.back().end, tab.end);
        continue;
      }
      out.push_back(tab);
    }
    return out;
  }

  // Where the content of the two outer lanes goes when the cards are gathered: right next to the
  // centre lane, leaving room for the padding of both cards and the gap between them. The centre
  // lane is where the bar put it, so a longer song title or one more tray icon only ever pushes
  // its own card outwards. Only when one side runs out of bar does everything move over, as far as
  // the other side has room to give; what does not fit even then is cut off at the end of the bar.
  struct GatheredLanes {
    Span start;
    Span centre;
    Span end;
  };

  [[nodiscard]] inline GatheredLanes
  gather(Span centre, float startLength, float endLength, float pad, float gap, float barStart, float barEnd) noexcept {
    // With nothing in the centre the two outer cards meet around the middle.
    const float reach = centre.empty() ? gap * 0.5F + pad : (2.0F * pad) + gap;
    const float freeBefore = centre.start - reach - startLength - barStart;
    const float freeAfter = barEnd - (centre.end + reach + endLength);
    const float shift = freeBefore < 0.0F ? std::min(-freeBefore, std::max(0.0F, freeAfter))
        : freeAfter < 0.0F                ? -std::min(-freeAfter, freeBefore)
                                          : 0.0F;
    centre = Span{centre.start + shift, centre.end + shift};
    const float startEdge = std::max(barStart, centre.start - reach);
    const float endEdge = std::min(barEnd, centre.end + reach);
    return {
        .start = {std::max(barStart, startEdge - startLength), startEdge},
        .centre = centre,
        .end = {endEdge, std::min(barEnd, endEdge + endLength)},
    };
  }

} // namespace bar_islands
