#include "shell/bar/widgets/card_break_widget.h"

#include "render/scene/node.h"
#include "ui/builders.h"

void CardBreakWidget::create() {
  auto node = ui::node({});
  node->setHitTestVisible(false);
  setRoot(std::move(node));
}

void CardBreakWidget::setBreak(float length, bool vertical) {
  m_length = length;
  if (root() != nullptr) {
    root()->setVisible(length > 0.0F);
    root()->setParticipatesInLayout(length > 0.0F);
    root()->setSize(vertical ? 0.0F : length, vertical ? length : 0.0F);
  }
}
