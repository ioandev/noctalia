#include "shell/bar/widgets/bar_color_widget.h"

#include "config/color_spec.h"
#include "config/config_service.h"
#include "core/deferred_call.h"
#include "i18n/i18n.h"
#include "render/scene/input_area.h"
#include "shell/dialogs/color_picker_dialog.h"
#include "ui/builders.h"
#include "ui/controls/glyph.h"
#include "ui/style.h"

#include <linux/input-event-codes.h>

BarColorWidget::BarColorWidget(ConfigService& config, std::string barName, Options options)
    : m_config(config), m_barName(std::move(barName)), m_glyphName(std::move(options.glyph)) {}

void BarColorWidget::create() {
  auto area = ui::inputArea({});
  area->setAcceptedButtons(InputArea::buttonMask({BTN_LEFT, BTN_RIGHT}));
  area->setTooltip(i18n::tr("bar.widgets.bar-color.tooltip"));
  area->setOnClick([this](const InputArea::PointerData& data) {
    if (data.button == BTN_RIGHT) {
      reset();
    } else if (data.button == BTN_LEFT) {
      pick();
    }
  });
  area->addChild(
      ui::glyph({
          .out = &m_glyph,
          .glyph = m_glyphName,
          .glyphSize = Style::baseGlyphSize * m_contentScale,
          .color = widgetIconColorOr(colorSpecFromRole(ColorRole::OnSurface)),
      })
  );
  setRoot(std::move(area));
}

void BarColorWidget::pick() {
  ColorPickerDialogOptions options;
  options.title = i18n::tr("bar.widgets.bar-color.title");
  for (const BarConfig& bar : m_config.config().bars) {
    if (bar.name == m_barName) {
      options.initialColor = resolveColorSpec(bar.background);
    }
  }
  // The dialog outlives this widget: any setting written meanwhile rebuilds the bar.
  ConfigService* config = &m_config;
  (void)ColorPickerDialog::open(std::move(options), [config, barName = m_barName](std::optional<Color> picked) {
    if (!picked.has_value()) {
      return;
    }
    Color color = *picked;
    color.a = 1.0F; // how much shows through is `background_opacity`
    config->setOverride({"bar", barName, "background"}, colorSpecToConfigString(fixedColorSpec(color)));
  });
}

void BarColorWidget::reset() {
  // Writing the setting destroys this widget, so not from inside its own click.
  ConfigService* config = &m_config;
  DeferredCall::callLater([config, barName = m_barName] {
    config->setOverride({"bar", barName, "background"}, std::string("surface"));
  });
}

void BarColorWidget::doLayout(Renderer& renderer, float /*containerWidth*/, float /*containerHeight*/) {
  if (m_glyph == nullptr || root() == nullptr) {
    return;
  }
  m_glyph->setGlyphSize(Style::baseGlyphSize * m_contentScale);
  m_glyph->setColor(widgetIconColorOr(colorSpecFromRole(ColorRole::OnSurface)));
  m_glyph->measure(renderer);
  root()->setSize(m_glyph->width(), m_glyph->height());
}
