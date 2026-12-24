#pragma once

#include "compositors/workspace_backend.h"
#include "config/config_types.h"
#include "shell/frame/frame_geometry.h"
#include "shell/wayland/layer_surface.h"
#include "ui/palette.h"

#include <array>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

class Box;
class ConfigService;
class IpcService;
class RenderContext;
class WaylandConnection;

// Draws a solid inset border around each output with a rounded hole in the middle that the
// desktop shows through.
//
// The visual is a single full-output click-through surface rather than one strip per edge:
// the rounded inner corners straddle two edges, so per-edge surfaces each rounding their own
// corners meet at a hard angle instead of a continuous arc. Space is reserved by separate
// zero-visual strips, since a layer surface can only reserve the one edge it is anchored to.
//
// The edge carrying a space-reserving bar is inset by the bar's own thickness, not by
// `thickness` plus it — the bar *is* the frame on that edge, and the hole supplies its inner
// corners so the two read as one shape.
class Frame {
public:
  Frame() = default;
  ~Frame() = default;

  Frame(const Frame&) = delete;
  Frame& operator=(const Frame&) = delete;

  void initialize(WaylandConnection& wayland, ConfigService* config, RenderContext* renderContext);
  void onOutputChange();
  void onConfigReload();
  void requestRedraw();
  // Auto-hide slides the bar out of a band it still reserves, leaving it empty. Repaint so the
  // frame covers that band instead of exposing the wallpaper behind it.
  void onBarVisibilityChanged();
  // Bar runtime state. Visibility and reservation answer different questions and must stay
  // separate: the frame cedes the bar's edge while the bar is on screen, and what it paints
  // once the bar leaves depends on whether the band stayed reserved.
  void setBarStateProviders(std::function<bool()> visible, std::function<bool()> reserves);
  // True once after a reload in which the frame had to create a surface while the shell was
  // already running: switched on in the settings, or a bar left an edge that now needs a
  // reservation of its own. Such a surface is younger than the bar's, so it is stacked above
  // the bar and arranged after it. The caller rebuilds the bar, which makes the bar the
  // younger one again.
  [[nodiscard]] bool takeBarRebuildRequest() noexcept { return std::exchange(m_barRebuildRequested, false); }

  // The workspace rail asks for an output's workspaces, in the order they should be drawn.
  void setWorkspaceProvider(std::function<std::vector<Workspace>(wl_output*)> provider);
  // Redraws the workspace rail of every output whose workspaces look different now.
  void onWorkspaceChanged();

  // Signals. A light runs once round the frame of every output, starting and ending in the
  // middle of the bottom edge.
  void pulse(const Color& color);
  // A line on the rail opposite the bar, filled to `fraction` (0..1); nullopt takes it away.
  void setProgress(std::optional<float> fraction);
  // A notification has arrived: pulses when [shell.frame] notification_pulse is on.
  void onNotification(bool critical);
  // frame-pulse and frame-progress.
  void registerIpc(IpcService& ipc);

private:
  // Reserved insets of the hole from each output edge, in logical px.
  using Insets = frame_geometry::Insets;

  struct OutputInstance {
    wl_output* output = nullptr;
    std::unique_ptr<LayerSurface> visual;
    std::unique_ptr<Node> sceneRoot;
    // One per edge, in ScreenEdge order; null on the edge a bar already reserves.
    std::unique_ptr<LayerSurface> reservations[4];
    // Output size to build against before the compositor's first configure lands, which is
    // when the render target still reports 0×0.
    std::uint32_t fallbackWidth = 0;
    std::uint32_t fallbackHeight = 0;
    std::uint32_t builtWidth = 0;
    std::uint32_t builtHeight = 0;
    // What the workspace rail drew last, one letter per workspace; empty without a rail.
    std::string railState;
    // The running light. Its boxes belong to sceneRoot and are reused every tick; the list is
    // empty until a pulse needs them and after every scene rebuild.
    std::vector<Box*> pulseBoxes;
    Color pulseColor;
    float pulseElapsedMs = -1.0F; // < 0: no pulse running
  };

  [[nodiscard]] const ShellConfig::FrameConfig& frameConfig() const;
  // Hole insets for an output: the bar's thickness on the bar's edge, `thickness` elsewhere.
  [[nodiscard]] Insets holeInsets() const;
  [[nodiscard]] bool barVisible() const;
  [[nodiscard]] bool barReserves() const;
  [[nodiscard]] float fillOpacity() const;

  // Depth to reserve on each edge, in Edge order. 0 on the edge a bar already reserves.
  [[nodiscard]] std::array<std::uint32_t, 4> reservationDepths() const;
  // The zero-visual strip that reserves `depth` px on one edge. Null if it could not be created.
  [[nodiscard]] std::unique_ptr<LayerSurface> makeReservation(int edge, std::uint32_t depth, wl_output* output);

  void ensureSurfaces();
  void destroySurfaces();
  // Applies the current config to the surfaces that are already on screen, without
  // recreating the visual surface or any strip that only changes depth.
  void updateSurfacesInPlace();
  void buildFrameScene(OutputInstance& instance, std::uint32_t width, std::uint32_t height);
  // Builds every configured output's scene again; the surfaces themselves are left alone.
  void rebuildScenes();
  void tickPulse(OutputInstance& instance, float deltaMs);
  void layoutPulse(OutputInstance& instance);
  // The workspaces the rail shows on this output, and the edge it shows them on (None: no rail).
  [[nodiscard]] frame_geometry::Edge railEdge() const;
  [[nodiscard]] std::vector<Workspace> railWorkspaces(const OutputInstance& instance) const;

  std::function<bool()> m_barVisibleProvider;
  std::function<bool()> m_barReservesProvider;
  std::function<std::vector<Workspace>(wl_output*)> m_workspaceProvider;
  std::optional<float> m_progress;
  WaylandConnection* m_wayland = nullptr;
  ConfigService* m_config = nullptr;
  RenderContext* m_renderContext = nullptr;
  bool m_lastEnabled = false;
  bool m_barRebuildRequested = false;
  ShellConfig::FrameConfig m_lastConfig;
  Insets m_lastInsets;
  std::vector<std::unique_ptr<OutputInstance>> m_instances;
};
