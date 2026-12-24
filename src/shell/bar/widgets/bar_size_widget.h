#pragma once

#include "core/timer_manager.h"
#include "shell/bar/widget.h"

#include <string>

class ConfigService;
class Slider;

// A slider on the bar that makes the whole bar bigger or smaller ([bar.*] size).
class BarSizeWidget : public Widget {
public:
  struct Options {
    int length = 64;
  };

  BarSizeWidget(ConfigService& config, std::string barName, Options options);

  void create() override;
  bool wantsBarHoverHighlight() const noexcept override { return false; }

private:
  void doLayout(Renderer& renderer, float containerWidth, float containerHeight) override;
  void commit();

  ConfigService& m_config;
  std::string m_barName;
  float m_length;
  Slider* m_slider = nullptr;
  Timer m_commitTimer;
};
