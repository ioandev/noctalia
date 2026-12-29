#include "shell/bar/widgets/bar_color_widget_definition.h"

const noctalia::bar::WidgetDefinition<BarColorWidget::Options>& barColorWidgetDefinition() {
  using noctalia::bar::field;
  using Options = BarColorWidget::Options;

  static const noctalia::bar::WidgetDefinition<Options> definition{
      .type = "bar_color",
      .fields = {
          field<&Options::glyph>({
              .key = "glyph",
          }),
      },
  };
  return definition;
}
