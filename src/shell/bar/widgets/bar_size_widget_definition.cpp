#include "shell/bar/widgets/bar_size_widget_definition.h"

const noctalia::bar::WidgetDefinition<BarSizeWidget::Options>& barSizeWidgetDefinition() {
  using noctalia::bar::field;
  using Options = BarSizeWidget::Options;

  static const noctalia::bar::WidgetDefinition<Options> definition{
      .type = "bar_size",
      .fields = {
          field<&Options::length>({
              .key = "length",
              .minValue = 40.0,
              .maxValue = 400.0,
              .step = 1.0,
          }),
      },
  };
  return definition;
}
