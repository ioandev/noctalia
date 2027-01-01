#pragma once

#include <cstdint>
#include <functional>
#include <memory>

class Image;
class LayerSurface;
class Node;
class RenderContext;
class Renderer;
class WaylandConnection;
struct wl_output;

// The icon of something dragged off its bar. A small surface above everything else that goes where
// the pointer goes, on whichever output that is. Clicks pass through it.
class DragIconSurface {
public:
  // Gives the image its picture once there is a renderer for it.
  using Loader = std::function<void(Renderer&, Image&, float size)>;

  DragIconSurface(WaylandConnection& wayland, RenderContext& renderContext, float size, Loader loader);
  ~DragIconSurface();

  DragIconSurface(const DragIconSurface&) = delete;
  DragIconSurface& operator=(const DragIconSurface&) = delete;

  // Puts its middle at a point of an output.
  void moveTo(wl_output* output, float x, float y);
  void hide();

private:
  void create(wl_output* output, std::int32_t left, std::int32_t top);
  void prepareFrame();

  WaylandConnection& m_wayland;
  RenderContext& m_renderContext;
  float m_size = 0.0F;
  Loader m_loader;
  wl_output* m_output = nullptr;
  std::int32_t m_left = 0;
  std::int32_t m_top = 0;
  // The surface uses the scene, so it goes first.
  std::unique_ptr<Node> m_scene;
  std::unique_ptr<LayerSurface> m_surface;
};
