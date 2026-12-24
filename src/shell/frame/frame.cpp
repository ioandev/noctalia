#include "shell/frame/frame.h"

#include "config/config_service.h"
#include "core/ui_phase.h"
#include "render/core/render_styles.h"
#include "shell/frame/frame_geometry.h"
#include "shell/render/shell_render_styles.h"
#include "shell/screen_corners/screen_corner.h"
#include "ui/controls/box.h"
#include "ui/palette.h"
#include "wayland/wayland_connection.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <vector>

namespace {

  // Superellipse exponent for the hole's corner wedges; matches ScreenCornerStyle's default.
  constexpr float kCornerExponent = 4.0F;

  // One letter per workspace: what its mark on the rail looks like.
  std::string railStateOf(const std::vector<Workspace>& workspaces) {
    std::string state;
    state.reserve(workspaces.size());
    for (const Workspace& ws : workspaces) {
      state.push_back(ws.urgent ? 'u' : ws.active ? 'a' : ws.occupied ? 'o' : 'e');
    }
    return state;
  }

  // Reservation strips, in the order the anchors below are indexed.
  enum Edge : int { EdgeTop = 0, EdgeBottom = 1, EdgeLeft = 2, EdgeRight = 3 };

  constexpr std::uint32_t kEdgeAnchors[4] = {
      LayerShellAnchor::Top | LayerShellAnchor::Left | LayerShellAnchor::Right,
      LayerShellAnchor::Bottom | LayerShellAnchor::Left | LayerShellAnchor::Right,
      LayerShellAnchor::Left | LayerShellAnchor::Top | LayerShellAnchor::Bottom,
      LayerShellAnchor::Right | LayerShellAnchor::Top | LayerShellAnchor::Bottom,
  };

  [[nodiscard]] int edgeForPosition(std::string_view position) {
    if (position == "bottom") {
      return EdgeBottom;
    }
    if (position == "left") {
      return EdgeLeft;
    }
    if (position == "right") {
      return EdgeRight;
    }
    return EdgeTop;
  }

  bool outputEligible(const WaylandOutput& output) noexcept {
    return output.done && output.output != nullptr && output.hasUsableGeometry();
  }

  std::size_t eligibleOutputCount(const WaylandConnection& wayland) {
    return static_cast<std::size_t>(std::ranges::count_if(wayland.outputs(), outputEligible));
  }

  // The bar the frame defers to, for fill and for its edge alike. Deliberately independent of
  // `reserveSpace`: a bar occupies its edge whether or not it displaces windows, so the frame
  // must neither paint nor reserve there either way. Reservation only decides who owns the band
  // while the bar is hidden, which is what the bar-owns-band provider answers.
  [[nodiscard]] const BarConfig* styleBar(const Config& config) {
    for (const auto& bar : config.bars) {
      if (bar.enabled) {
        return &bar;
      }
    }
    return nullptr;
  }

} // namespace

void Frame::initialize(WaylandConnection& wayland, ConfigService* config, RenderContext* renderContext) {
  m_wayland = &wayland;
  m_config = config;
  m_renderContext = renderContext;
}

const ShellConfig::FrameConfig& Frame::frameConfig() const { return m_config->config().shell.frame; }

Frame::Insets Frame::holeInsets() const {
  return frame_geometry::holeInsets(
      frameConfig(), frame_geometry::styleBar(m_config->config()), barVisible(), barReserves()
  );
}

float Frame::fillOpacity() const {
  return frame_geometry::fillOpacity(frameConfig(), frame_geometry::styleBar(m_config->config()));
}

void Frame::onConfigReload() {
  if (m_config == nullptr) {
    return;
  }

  const auto& cfg = frameConfig();
  if (!cfg.enabled) {
    if (m_lastEnabled) {
      destroySurfaces();
      m_lastEnabled = false;
      // A bar that was drawn as islands has to become a band again.
      m_barRebuildRequested = m_barRebuildRequested || m_lastConfig.barIslands;
    }
    return;
  }

  // The frame belongs *under* the bar, and the bar belongs *between* the frame's side
  // reservations. wlr-layer-shell decides both by creation order within a layer: a younger
  // surface is stacked above an older one and arranged after it. The screen corners want to
  // be on top, so they recreate themselves whenever the bar may have been rebuilt. The frame
  // wants the opposite: recreating it on a reload makes it younger than the bar, its rails
  // then paint over the bar's ends and the bar is no longer laid out between them, until
  // the bar next rebuilds or the shell restarts. So once the frame is on screen it is only
  // ever updated in place.
  const bool switchedOn = !m_lastEnabled;
  const bool outputsChanged = m_instances.size() != eligibleOutputCount(*m_wayland);
  // The bar draws its islands from these: when they change it has to lay itself out again.
  const bool islandsChanged = cfg.barIslands != m_lastConfig.barIslands
      || (cfg.barIslands
          && (cfg.thickness != m_lastConfig.thickness
              || cfg.radius != m_lastConfig.radius
              || cfg.bleed != m_lastConfig.bleed));
  m_lastEnabled = cfg.enabled;
  m_lastConfig = cfg;
  m_lastInsets = holeInsets();

  if (switchedOn || outputsChanged) {
    // Nothing to update in place. The new surfaces are younger than the bar's, so ask for
    // the bar to be rebuilt after them.
    destroySurfaces();
    ensureSurfaces();
    m_barRebuildRequested = !m_instances.empty();
    return;
  }

  // Done on every reload rather than only when [shell.frame] changed: the strips are left
  // alone unless their depth changed, the scene is a handful of nodes, and this also picks up
  // what the frame merely borrows, such as the bar's thickness and its opacity under
  // match_bar.
  updateSurfacesInPlace();
  m_barRebuildRequested = m_barRebuildRequested || islandsChanged;
}

void Frame::onOutputChange() {
  if (m_config == nullptr) {
    return;
  }
  const auto& cfg = frameConfig();
  m_lastEnabled = cfg.enabled;
  m_lastConfig = cfg;
  m_lastInsets = holeInsets();

  destroySurfaces();
  if (!cfg.enabled) {
    return;
  }
  ensureSurfaces();
}

void Frame::setBarStateProviders(std::function<bool()> visible, std::function<bool()> reserves) {
  m_barVisibleProvider = std::move(visible);
  m_barReservesProvider = std::move(reserves);
}

bool Frame::barVisible() const { return m_barVisibleProvider == nullptr || m_barVisibleProvider(); }

bool Frame::barReserves() const { return m_barReservesProvider == nullptr || m_barReservesProvider(); }

void Frame::onBarVisibilityChanged() {
  // Scene-only rebuild: the surfaces themselves are unchanged, and recreating them here would
  // reshuffle the layer-shell stacking on every hide and reveal.
  for (auto& inst : m_instances) {
    if (inst->visual == nullptr || inst->builtWidth == 0 || inst->builtHeight == 0) {
      continue;
    }
    UiPhaseScope layoutPhase(UiPhase::Layout);
    buildFrameScene(*inst, inst->builtWidth, inst->builtHeight);
    inst->visual->requestRedraw();
  }
}

void Frame::setWorkspaceProvider(std::function<std::vector<Workspace>(wl_output*)> provider) {
  m_workspaceProvider = std::move(provider);
}

frame_geometry::Edge Frame::railEdge() const {
  if (!m_workspaceProvider) {
    return frame_geometry::Edge::None;
  }
  switch (frameConfig().workspaceRail) {
  case FrameRail::Left:
    return frame_geometry::Edge::Left;
  case FrameRail::Right:
    return frame_geometry::Edge::Right;
  case FrameRail::Top:
    return frame_geometry::Edge::Top;
  case FrameRail::Bottom:
    return frame_geometry::Edge::Bottom;
  default:
    return frame_geometry::Edge::None;
  }
}

std::vector<Workspace> Frame::railWorkspaces(const OutputInstance& instance) const {
  return m_workspaceProvider ? m_workspaceProvider(instance.output) : std::vector<Workspace>{};
}

void Frame::onWorkspaceChanged() {
  if (railEdge() == frame_geometry::Edge::None) {
    return;
  }
  // Workspace events arrive far more often than the rail's picture changes (every window
  // title, every focus move): only an output whose marks would differ is rebuilt.
  for (auto& inst : m_instances) {
    if (inst->visual == nullptr || inst->builtWidth == 0 || inst->builtHeight == 0) {
      continue;
    }
    if (railStateOf(railWorkspaces(*inst)) == inst->railState) {
      continue;
    }
    UiPhaseScope layoutPhase(UiPhase::Layout);
    buildFrameScene(*inst, inst->builtWidth, inst->builtHeight);
    inst->visual->requestRedraw();
  }
}

void Frame::requestRedraw() {
  for (auto& inst : m_instances) {
    if (inst->visual != nullptr) {
      inst->visual->requestRedraw();
    }
  }
}

std::array<std::uint32_t, 4> Frame::reservationDepths() const {
  const Insets insets = holeInsets();
  const BarConfig* bar = styleBar(m_config->config());
  const int barEdge = bar != nullptr ? edgeForPosition(bar->position) : -1;
  const std::array<float, 4> edgeInsets{insets.top, insets.bottom, insets.left, insets.right};
  std::array<std::uint32_t, 4> depths{};
  for (int edge = 0; edge < 4; ++edge) {
    const auto index = static_cast<std::size_t>(edge);
    // The bar already reserves its own edge.
    depths[index] = edge == barEdge ? 0 : static_cast<std::uint32_t>(std::max(0.0F, edgeInsets[index]));
  }
  return depths;
}

std::unique_ptr<LayerSurface> Frame::makeReservation(int edge, std::uint32_t depth, wl_output* output) {
  const bool vertical = edge == EdgeLeft || edge == EdgeRight;
  auto reservationConfig = LayerSurfaceConfig{
      .nameSpace = "noctalia-frame-reserve",
      .layer = LayerShellLayer::Top,
      .anchor = kEdgeAnchors[edge],
      .width = vertical ? depth : 0,
      .height = vertical ? 0 : depth,
      .exclusiveZone = static_cast<std::int32_t>(depth),
      .keyboard = LayerShellKeyboard::None,
      .defaultWidth = vertical ? depth : 0,
      .defaultHeight = vertical ? 0 : depth,
  };

  auto reservation = std::make_unique<LayerSurface>(*m_wayland, std::move(reservationConfig));
  reservation->setRenderContext(m_renderContext);
  if (!reservation->initialize(output)) {
    return nullptr;
  }
  reservation->setInputRegion({});
  return reservation;
}

void Frame::updateSurfacesInPlace() {
  const auto depths = reservationDepths();
  for (auto& inst : m_instances) {
    for (int edge = 0; edge < 4; ++edge) {
      const std::uint32_t depth = depths[static_cast<std::size_t>(edge)];
      auto& reservation = inst->reservations[edge];
      if (depth == 0) {
        reservation.reset(); // a bar has moved onto this edge and reserves it itself
        continue;
      }
      if (reservation == nullptr) {
        // An edge a bar has just left. The new strip is younger than the bar, which would
        // then not be laid out inside it: ask for the bar to be rebuilt after us.
        reservation = makeReservation(edge, depth, inst->output);
        m_barRebuildRequested = m_barRebuildRequested || reservation != nullptr;
        continue;
      }
      const bool vertical = edge == EdgeLeft || edge == EdgeRight;
      reservation->setAnchorAndSize(kEdgeAnchors[edge], vertical ? depth : 0, vertical ? 0 : depth);
      reservation->setExclusiveZone(static_cast<std::int32_t>(depth));
    }

    if (inst->visual == nullptr || inst->builtWidth == 0 || inst->builtHeight == 0) {
      continue; // not configured yet: its first frame builds the scene from the current config
    }
    UiPhaseScope layoutPhase(UiPhase::Layout);
    buildFrameScene(*inst, inst->builtWidth, inst->builtHeight);
    inst->visual->requestRedraw();
  }
}

void Frame::ensureSurfaces() {
  if (m_wayland == nullptr || m_renderContext == nullptr || m_config == nullptr) {
    return;
  }

  const auto& cfg = frameConfig();
  if (!cfg.enabled || !m_instances.empty()) {
    return;
  }

  const auto depths = reservationDepths();

  for (const auto& output : m_wayland->outputs()) {
    if (!outputEligible(output)) {
      continue;
    }

    auto inst = std::make_unique<OutputInstance>();
    inst->output = output.output;
    inst->fallbackWidth = static_cast<std::uint32_t>(std::max(0, output.effectiveLogicalWidth()));
    inst->fallbackHeight = static_cast<std::uint32_t>(std::max(0, output.effectiveLogicalHeight()));

    // Reservation strips first, so the visual surface is created last and stays on top of
    // them. They paint nothing; they exist only to carry an exclusive zone.
    bool ok = true;
    for (int edge = 0; edge < 4 && ok; ++edge) {
      const std::uint32_t depth = depths[static_cast<std::size_t>(edge)];
      if (depth == 0) {
        continue; // the bar already reserves this edge, or the frame has no depth here
      }
      inst->reservations[edge] = makeReservation(edge, depth, output.output);
      ok = inst->reservations[edge] != nullptr;
    }

    if (!ok) {
      continue;
    }

    // The visual spans the whole output and ignores every exclusive zone, including the
    // strips above and the bar's, so the rails can paint the space they reserved.
    auto visualConfig = LayerSurfaceConfig{
        .nameSpace = "noctalia-frame",
        .layer = LayerShellLayer::Top,
        .anchor = LayerShellAnchor::Top | LayerShellAnchor::Bottom | LayerShellAnchor::Left | LayerShellAnchor::Right,
        .exclusiveZone = -1,
        .keyboard = LayerShellKeyboard::None,
    };

    inst->visual = std::make_unique<LayerSurface>(*m_wayland, std::move(visualConfig));
    inst->visual->setRenderContext(m_renderContext);

    auto* instPtr = inst.get();
    inst->visual->setConfigureCallback([instPtr](std::uint32_t, std::uint32_t) { instPtr->visual->requestLayout(); });
    inst->visual->setPrepareFrameCallback([this, instPtr](bool, bool) {
      auto& target = instPtr->visual->renderTarget();
      const auto width = target.logicalWidth() == 0 ? instPtr->fallbackWidth : target.logicalWidth();
      const auto height = target.logicalHeight() == 0 ? instPtr->fallbackHeight : target.logicalHeight();
      if (width == 0 || height == 0) {
        return;
      }
      if (instPtr->sceneRoot == nullptr || instPtr->builtWidth != width || instPtr->builtHeight != height) {
        UiPhaseScope layoutPhase(UiPhase::Layout);
        buildFrameScene(*instPtr, width, height);
      }
    });

    if (!inst->visual->initialize(output.output)) {
      continue;
    }
    // Fully click-through: the rails are decoration, and the hole must not swallow clicks
    // destined for the desktop underneath.
    inst->visual->setInputRegion({});

    m_instances.push_back(std::move(inst));
  }
}

void Frame::destroySurfaces() { m_instances.clear(); }

void Frame::buildFrameScene(OutputInstance& instance, std::uint32_t width, std::uint32_t height) {
  const auto w = static_cast<float>(width);
  const auto h = static_cast<float>(height);
  const Insets insets = holeInsets();

  const auto hole = frame_geometry::paintedHole(w, h, insets, frameConfig().bleed);
  const float holeX = hole.x;
  const float holeY = hole.y;
  const float holeRight = hole.x + hole.width;
  const float holeBottom = hole.y + hole.height;
  const float radius = frame_geometry::clampRadius(frameConfig().radius, hole);

  const Color fill = colorForRole(ColorRole::Surface, fillOpacity());
  const BarConfig* styling = frame_geometry::styleBar(m_config->config());
  const Color barFill =
      styling != nullptr ? colorForRole(ColorRole::Surface, std::clamp(styling->backgroundOpacity, 0.0F, 1.0F)) : fill;
  const auto barEdge = frame_geometry::cededEdge(frameConfig(), styling, barVisible());

  auto root = std::make_unique<Node>();
  root->setSize(w, h);

  // The bar asks the compositor to blur behind it, so its translucent fill lands on a blurred
  // backdrop and stays flat across a patterned wallpaper. Without the same request our fill
  // tracks the wallpaper underneath and drifts from the bar's colour.
  std::vector<InputRect> blurRegion;
  const auto addBlur = [&](float x, float y, float rw, float rh) {
    blurRegion.push_back(
        InputRect{
            .x = static_cast<int>(std::lround(x)),
            .y = static_cast<int>(std::lround(y)),
            .width = static_cast<int>(std::lround(rw)),
            .height = static_cast<int>(std::lround(rh)),
        }
    );
  };

  const auto addRail = [&](const frame_geometry::Rect& r, const Color& color) {
    if (r.empty()) {
      return;
    }
    auto rail = std::make_unique<Box>();
    rail->setFill(color);
    rail->setSize(r.width, r.height);
    rail->setParticipatesInLayout(false);
    rail->setPosition(r.x, r.y);
    root->addChild(std::move(rail));
    addBlur(r.x, r.y, r.width, r.height);
  };

  // Geometry lives in frame_geometry.h so it is unit-testable without a compositor; this is
  // only the translation into scene nodes. Rails and caps are disjoint by construction, so
  // nothing double-blends at fractional opacity.
  for (const auto& rail : frame_geometry::rails(w, h, insets, hole, barEdge)) {
    addRail(rail, fill);
  }
  for (const auto& cap : frame_geometry::endCaps(w, h, insets, barEdge)) {
    addRail(cap, barFill);
  }

  if (radius > 0.0F) {
    // Each wedge fills its square except the rounded quarter facing into the hole, which is
    // what ScreenCorner's shader already draws.
    const auto addCorner = [&](float x, float y, ScreenCornerPosition position) {
      auto corner = std::make_unique<ScreenCorner>();
      corner->setColor(fill);
      corner->setCorner(position);
      corner->setExponent(kCornerExponent);
      corner->setSize(radius, radius);
      corner->setParticipatesInLayout(false);
      corner->setPosition(x, y);
      root->addChild(std::move(corner));

      // Strip-tessellate the wedge rather than blurring its bounding square, which would
      // smear a quarter-disc of desktop at each inner corner. Traces the same superellipse
      // the ScreenCorner shader fills.
      const bool fromTop = position == ScreenCornerPosition::TopLeft || position == ScreenCornerPosition::TopRight;
      const bool fromLeft = position == ScreenCornerPosition::TopLeft || position == ScreenCornerPosition::BottomLeft;
      const int rows = static_cast<int>(std::lround(radius));
      for (int i = 0; i < rows; ++i) {
        const float dy = radius - static_cast<float>(i);
        const float remainder = std::clamp(1.0F - std::pow(dy / radius, kCornerExponent), 0.0F, 1.0F);
        const float span = radius - (radius * std::pow(remainder, 1.0F / kCornerExponent));
        if (span < 1.0F) {
          continue;
        }
        const float rowY = fromTop ? y + static_cast<float>(i) : y + radius - 1.0F - static_cast<float>(i);
        addBlur(fromLeft ? x : x + radius - span, rowY, span, 1.0F);
      }
    };

    addCorner(holeX, holeY, ScreenCornerPosition::TopLeft);
    addCorner(holeRight - radius, holeY, ScreenCornerPosition::TopRight);
    addCorner(holeRight - radius, holeBottom - radius, ScreenCornerPosition::BottomRight);
    addCorner(holeX, holeBottom - radius, ScreenCornerPosition::BottomLeft);
  }

  // Workspace rail: one mark per workspace, drawn on top of its rail. Not on the edge the bar
  // sits on: that band is the bar's, with or without islands.
  instance.railState.clear();
  const auto markEdge = railEdge();
  if (markEdge != frame_geometry::Edge::None && markEdge != frame_geometry::cededEdge(styling, barVisible())) {
    const auto workspaces = railWorkspaces(instance);
    const auto marks = frame_geometry::workspaceMarks(markEdge, w, h, hole, workspaces.size());
    for (std::size_t i = 0; i < marks.size(); ++i) {
      const Workspace& ws = workspaces[i];
      Color color = colorForRole(ColorRole::OnSurface, ws.occupied ? 0.55F : 0.18F);
      if (ws.urgent) {
        color = colorForRole(ColorRole::Error, 1.0F);
      } else if (ws.active) {
        color = colorForRole(ColorRole::Primary, 1.0F);
      }
      auto mark = std::make_unique<Box>();
      mark->setFill(color);
      mark->setRadius(std::min(marks[i].width, marks[i].height) * 0.5F);
      mark->setSize(marks[i].width, marks[i].height);
      mark->setParticipatesInLayout(false);
      mark->setPosition(marks[i].x, marks[i].y);
      root->addChild(std::move(mark));
    }
    instance.railState = railStateOf(workspaces);
  }

  // Only worth asking the compositor for a blur while something is actually translucent.
  // Only worth the compositor's work while something is actually translucent.
  if (fill.a < 0.999F || barFill.a < 0.999F) {
    instance.visual->setBlurRegion(blurRegion);
  } else {
    // An empty region, not releaseBlurEffect(): the shell keeps owning the surface's blur, so
    // a compositor blur rule cannot blur an opaque frame.
    instance.visual->setBlurRegion({});
  }

  instance.sceneRoot = std::move(root);
  instance.builtWidth = width;
  instance.builtHeight = height;
  instance.visual->setSceneRoot(instance.sceneRoot.get());
}
