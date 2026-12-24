#include "shell/bar/widgets/card_break_widget_definition.h"

const noctalia::bar::WidgetDefinition<CardBreakWidget::Options>& cardBreakWidgetDefinition() {
  static const noctalia::bar::WidgetDefinition<CardBreakWidget::Options> definition{
      .type = "card_break",
      .fields = {},
      .commonOverrides = {
          {
              .key = "interactive",
              .defaultValue = false,
          },
      },
  };
  return definition;
}
