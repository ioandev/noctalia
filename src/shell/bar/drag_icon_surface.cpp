#include "shell/bar/drag_icon_surface.h"

#include "core/ui_phase.h"
#include "render/render_context.h"
#include "render/scene/node.h"
#include "shell/wayland/layer_surface.h"
#include "ui/builders.h"
#include "ui/controls/image.h"

#include <cmath>
#include <utility>

DragIconSurface::DragIconSurface(WaylandConnection& wayland, RenderContext& renderContext, float size, Loader loader)
    : m_wayland(wayland), m_renderContext(renderContext), m_size(std::ceil(size)), m_loader(std::move(loader)) {}

DragIconSurface::~DragIconSurface() { hide(); }

void DragIconSurface::moveTo(wl_output* output, float x, float y) {
  const auto left = static_cast<std::int32_t>(std::lround(x - (m_size * 0.5F)));
  const auto top = static_cast<std::int32_t>(std::lround(y - (m_size * 0.5F)));
  if (m_surface == nullptr || output != m_output) {
    hide();
    create(output, left, top);
    return;
  }
  if (left != m_left || top != m_top) {
    m_left = left;
    m_top = top;
    m_surface->setMargins(top, 0, 0, left);
  }
}

void DragIconSurface::hide() {
  if (m_surface != nullptr) {
    m_surface->setSceneRoot(nullptr);
  }
  m_scene.reset();
  m_surface.reset();
  m_output = nullptr;
}

void DragIconSurface::create(wl_output* output, std::int32_t left, std::int32_t top) {
  const auto size = static_cast<std::uint32_t>(m_size);
  m_left = left;
  m_top = top;
  m_surface = std::make_unique<LayerSurface>(
      m_wayland,
      LayerSurfaceConfig{
          .nameSpace = "noctalia-drag-icon",
          .layer = LayerShellLayer::Overlay,
          .anchor = LayerShellAnchor::Top | LayerShellAnchor::Left,
          .width = size,
          .height = size,
          .exclusiveZone = -1, // placed on the output, not beside its bars
          .marginTop = top,
          .marginLeft = left,
          .keyboard = LayerShellKeyboard::None,
          .defaultWidth = size,
          .defaultHeight = size,
      }
  );
  m_surface->setRenderContext(&m_renderContext);
  m_surface->setConfigureCallback([this](std::uint32_t, std::uint32_t) { m_surface->requestLayout(); });
  m_surface->setPrepareFrameCallback([this](bool, bool) { prepareFrame(); });
  if (!m_surface->initialize(output)) {
    m_surface.reset();
    return;
  }
  m_surface->setInputRegion({});
  m_output = output;
}

void DragIconSurface::prepareFrame() {
  if (m_surface == nullptr || m_scene != nullptr || m_surface->width() == 0) {
    return;
  }
  m_renderContext.makeCurrent(m_surface->renderTarget());
  UiPhaseScope layoutPhase(UiPhase::Layout);
  m_scene = std::make_unique<Node>();
  m_scene->setSize(m_size, m_size);
  auto image = ui::image({.fit = ImageFit::Contain, .width = m_size, .height = m_size});
  m_loader(m_surface->renderTarget().renderer(), *image, m_size);
  image->setAsyncReadyCallback([this] {
    if (m_surface != nullptr) {
      m_surface->requestRedraw();
    }
  });
  m_scene->addChild(std::move(image));
  m_surface->setSceneRoot(m_scene.get());
}
