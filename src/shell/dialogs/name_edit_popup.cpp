#include "shell/dialogs/name_edit_popup.h"

#include "core/deferred_call.h"
#include "render/scene/node.h"
#include "ui/builders.h"
#include "ui/controls/button.h"
#include "ui/controls/input.h"
#include "ui/controls/label.h"
#include "ui/style.h"
#include "wayland/wayland_connection.h"
#include "xdg-shell-client-protocol.h"

#include <algorithm>
#include <cmath>
#include <utility>

namespace {
  constexpr float kFieldWidth = 200.0F;
  constexpr float kFieldHeight = 34.0F;
  constexpr float kButtonGap = 6.0F;
  constexpr float kMessageHeight = 22.0F;
  constexpr std::int32_t kGap = 6; // between the field and what it renames

  NameEditPopup* s_popup = nullptr;
} // namespace

NameEditPopup::~NameEditPopup() {
  destroyPopup();
  if (s_popup == this) {
    s_popup = nullptr;
  }
}

void NameEditPopup::initialize(
    WaylandConnection& wayland, DialogPopupSettingsProvider settings, RenderContext& renderContext,
    LayerPopupHostRegistry& popupHosts
) {
  initializeBase(wayland, std::move(settings), renderContext, popupHosts);
  s_popup = this;
}

bool NameEditPopup::open(NameEditRequest request) { return s_popup != nullptr && s_popup->openFor(std::move(request)); }

bool NameEditPopup::openFor(NameEditRequest request) {
  destroyPopup();
  m_request = std::move(request);
  // A bar refuses keyboard focus; it has to accept it before the popup maps, or typing goes nowhere.
  if (m_request.keyboardGrab) {
    m_releaseKeyboard = m_request.keyboardGrab();
  }
  m_problem.clear();
  const auto [width, height] = popupSize();
  const bool opened = openPopup(width, height);
  if (!opened && m_releaseKeyboard) {
    std::exchange(m_releaseKeyboard, nullptr)();
  }
  return opened;
}

std::pair<std::uint32_t, std::uint32_t> NameEditPopup::popupSize() const {
  const float scale = uiScale();
  const float padding = computePadding(scale) * 2.0F;
  const float width = kFieldWidth + (m_request.onRemove ? kFieldHeight + kButtonGap : 0.0F);
  const float height = kFieldHeight + (m_problem.empty() ? 0.0F : kMessageHeight);
  return {
      static_cast<std::uint32_t>(std::ceil((width * scale) + padding)),
      static_cast<std::uint32_t>(std::ceil((height * scale) + padding))
  };
}

popup_chrome::Attachment
NameEditPopup::placePopup(PopupSurfaceConfig& config, const LayerPopupParentContext& /*parent*/) const {
  config.anchorX = m_request.x;
  config.anchorY = m_request.y;
  config.anchorWidth = m_request.width;
  config.anchorHeight = m_request.height;
  config.offsetX = 0;
  config.offsetY = 0;
  config.grab = true; // takes the keyboard, and a click elsewhere closes it
  if (m_request.barPosition == "left") {
    config.anchor = XDG_POSITIONER_ANCHOR_RIGHT;
    config.gravity = XDG_POSITIONER_GRAVITY_RIGHT;
    config.offsetX = kGap;
    return {popup_chrome::HorizontalAttachment::Left, popup_chrome::VerticalAttachment::Center};
  }
  if (m_request.barPosition == "right") {
    config.anchor = XDG_POSITIONER_ANCHOR_LEFT;
    config.gravity = XDG_POSITIONER_GRAVITY_LEFT;
    config.offsetX = -kGap;
    return {popup_chrome::HorizontalAttachment::Right, popup_chrome::VerticalAttachment::Center};
  }
  if (m_request.barPosition == "bottom") {
    config.anchor = XDG_POSITIONER_ANCHOR_TOP;
    config.gravity = XDG_POSITIONER_GRAVITY_TOP;
    config.offsetY = -kGap;
    return {popup_chrome::HorizontalAttachment::Center, popup_chrome::VerticalAttachment::Bottom};
  }
  config.anchor = XDG_POSITIONER_ANCHOR_BOTTOM;
  config.gravity = XDG_POSITIONER_GRAVITY_BOTTOM;
  config.offsetY = kGap;
  return {popup_chrome::HorizontalAttachment::Center, popup_chrome::VerticalAttachment::Top};
}

void NameEditPopup::populateContent(Node* contentParent, std::uint32_t /*width*/, std::uint32_t /*height*/) {
  const float scale = uiScale();
  contentParent->addChild(
      ui::input({
          .out = &m_input,
          .value = m_request.value,
          .placeholder = m_request.placeholder,
          .fontSize = Style::fontSizeBody * scale,
          .controlHeight = kFieldHeight * scale,
          .onSubmit = [this](const std::string& value) { DeferredCall::callLater([this, value] { accept(value); }); },
      })
  );
  m_input->selectAll();
  m_message = nullptr;
  m_remove = nullptr;
  if (!m_problem.empty()) {
    m_input->setInvalid(true);
    contentParent->addChild(
        ui::label({
            .out = &m_message,
            .text = m_problem,
            .fontSize = Style::fontSizeCaption * scale,
            .color = colorSpecFromRole(ColorRole::Error),
            .maxLines = 1,
        })
    );
    m_input->setOnChange([this](const std::string&) {
      m_input->setInvalid(false);
      m_message->setVisible(false);
    });
  }
  if (m_request.onRemove) {
    contentParent->addChild(
        ui::button({
            .out = &m_remove,
            .glyph = "trash",
            .glyphSize = Style::fontSizeBody * scale,
            .variant = ButtonVariant::Ghost,
            .tooltip = m_request.removeTooltip,
            .onClick = [this] { DeferredCall::callLater([this] { remove(); }); },
        })
    );
  }
}

void NameEditPopup::layoutSheet(float contentWidth, float contentHeight) {
  if (m_message != nullptr) {
    const float messageHeight = kMessageHeight * uiScale();
    contentHeight -= messageHeight;
    m_message->setMaxWidth(contentWidth);
    m_message->measure(renderer());
    m_message->setPosition(
        Style::spaceXs * uiScale(), contentHeight + std::max(0.0F, messageHeight - m_message->height())
    );
  }
  if (m_input != nullptr) {
    const float button = m_remove != nullptr ? contentHeight + (kButtonGap * uiScale()) : 0.0F;
    m_input->setSize(contentWidth - button, contentHeight);
    m_input->layout(renderer());
    if (m_remove != nullptr) {
      m_remove->setSize(contentHeight, contentHeight);
      m_remove->setPosition(contentWidth - contentHeight, 0.0F);
      m_remove->layout(renderer());
    }
  }
}

InputArea* NameEditPopup::initialFocusArea() { return m_input != nullptr ? m_input->inputArea() : nullptr; }

void NameEditPopup::onSheetClose() {
  m_input = nullptr;
  m_remove = nullptr;
  m_message = nullptr;
  if (m_releaseKeyboard) {
    std::exchange(m_releaseKeyboard, nullptr)();
  }
}

void NameEditPopup::remove() {
  auto onRemove = std::move(m_request.onRemove);
  m_request = {};
  closeAfterAccept();
  if (onRemove) {
    onRemove();
  }
}

void NameEditPopup::accept(const std::string& value) {
  if (std::string problem = m_request.check ? m_request.check(value) : std::string(); !problem.empty()) {
    m_problem = std::move(problem);
    m_request.value = value;
    m_input = nullptr;
    const auto [width, height] = popupSize();
    resizeContent(width, height);
    return;
  }
  auto onAccept = std::move(m_request.onAccept);
  m_request = {};
  closeAfterAccept();
  if (onAccept) {
    onAccept(value);
  }
}
