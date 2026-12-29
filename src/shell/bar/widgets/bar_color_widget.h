#pragma once

#include "shell/bar/widget.h"

#include <string>

class ConfigService;
class Glyph;

// A button on the bar that picks the bar's background colour ([bar.*] background). Left click
// opens the colour picker, right click goes back to the theme's colour.
class BarColorWidget : public Widget {
public:
  struct Options {
    std::string glyph = "palette";
  };

  BarColorWidget(ConfigService& config, std::string barName, Options options);

  void create() override;

private:
  void doLayout(Renderer& renderer, float containerWidth, float containerHeight) override;
  void pick();
  void reset();

  ConfigService& m_config;
  std::string m_barName;
  std::string m_glyphName;
  Glyph* m_glyph = nullptr;
};
