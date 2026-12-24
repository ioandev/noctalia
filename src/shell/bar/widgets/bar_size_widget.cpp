#include "shell/bar/widgets/bar_size_widget.h"

#include "config/config_service.h"
#include "config/schema/ranges.h"
#include "core/deferred_call.h"
#include "ui/builders.h"
#include "ui/controls/slider.h"
#include "ui/style.h"

#include <algorithm>
#include <chrono>
#include <cmath>

namespace {
  // Every new size rebuilds the bar, this widget included. Wait until the wheel has come to rest.
  constexpr std::chrono::milliseconds kCommitDelay{180};
} // namespace

BarSizeWidget::BarSizeWidget(ConfigService& config, std::string barName, Options options)
    : m_config(config), m_barName(std::move(barName)), m_length(static_cast<float>(options.length)) {}

void BarSizeWidget::create() {
  constexpr auto range = noctalia::config::schema::kBarSizeRange;
  double size = 1.0;
  for (const BarConfig& bar : m_config.config().bars) {
    if (bar.name == m_barName) {
      size = static_cast<double>(bar.size);
    }
  }
  setRoot(
      ui::slider({
          .out = &m_slider,
          .minValue = static_cast<double>(*range.min),
          .maxValue = static_cast<double>(*range.max),
          .step = static_cast<double>(*range.step),
          .value = size,
          // Only on release: a bar that resized while you drag would pull the thumb from under the pointer.
          .onDragEnd = [this] { m_commitTimer.start(kCommitDelay, [this] { commit(); }); },
      })
  );
}

void BarSizeWidget::commit() {
  if (m_slider == nullptr || m_slider->dragging()) {
    return;
  }
  // Writing the setting destroys this widget, so not from inside its own timer.
  ConfigService* config = &m_config;
  DeferredCall::callLater([config, barName = m_barName, size = std::round(m_slider->value() * 100.0) / 100.0] {
    config->setOverride({"bar", barName, "size"}, size);
  });
}

void BarSizeWidget::doLayout(Renderer& renderer, float containerWidth, float containerHeight) {
  if (m_slider == nullptr) {
    return;
  }
  // The slider is horizontal; a side bar has no room for it.
  const bool horizontal = containerWidth >= containerHeight;
  m_slider->setVisible(horizontal);
  m_slider->setParticipatesInLayout(horizontal);
  if (!horizontal) {
    return;
  }
  m_slider->setTrackHeight(std::round(4.0F * m_contentScale));
  m_slider->setThumbSize(std::round(12.0F * m_contentScale));
  m_slider->setControlHeight(std::min(containerHeight, std::round(28.0F * m_contentScale)));
  m_slider->setSize(
      std::round(m_length * m_contentScale), std::min(containerHeight, std::round(28.0F * m_contentScale))
  );
  m_slider->layout(renderer);
}
