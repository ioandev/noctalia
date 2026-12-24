#pragma once

#include "shell/bar/widget.h"

// Starts a new card in a lane ([bar.*] cards). The widgets before and after it get a card each.
// The bar decides how wide the break is, and collapses it when one side has nothing to show.
class CardBreakWidget : public Widget {
public:
  struct Options {};

  void create() override;
  // Zero length: no break.
  void setBreak(float length, bool vertical);
  [[nodiscard]] bool breaks() const noexcept { return m_length > 0.0F; }

  bool noGapAroundMe() const noexcept override { return true; }
  bool isBarClickThrough() const noexcept override { return true; }

private:
  void doLayout(Renderer& /*renderer*/, float /*containerWidth*/, float /*containerHeight*/) override {}
  float m_length = 0.0F;
};
