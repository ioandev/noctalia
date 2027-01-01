#pragma once

#include "shell/dialogs/dialog_popup_host.h"
#include "ui/popup_parent.h"

#include <cstdint>
#include <functional>
#include <string>
#include <utility>

class Button;
class Input;
class Label;

// A single text field that opens right next to what it renames, for something on a bar. Enter
// confirms; Escape or a click elsewhere leaves the name as it was.
struct NameEditRequest {
  // The bar, and what is being renamed in its coordinates.
  wl_surface* surface = nullptr;
  std::int32_t x = 0;
  std::int32_t y = 0;
  std::int32_t width = 1;
  std::int32_t height = 1;
  // Edge the bar is on ("top", "bottom", "left", "right"): the field opens away from it.
  std::string barPosition;
  std::string value;
  std::string placeholder;
  PopupKeyboardGrab keyboardGrab;
  std::function<void(const std::string&)> onAccept;
  // What is wrong with a name, to show instead of accepting it; empty when it is fine.
  std::function<std::string(const std::string&)> check;
  // With it, a button beside the field removes the thing altogether.
  std::function<void()> onRemove;
  std::string removeTooltip;
};

class NameEditPopup final : public DialogPopupHost {
public:
  ~NameEditPopup() override;

  void initialize(
      WaylandConnection& wayland, DialogPopupSettingsProvider settings, RenderContext& renderContext,
      LayerPopupHostRegistry& popupHosts
  );

  // Opens the application's one popup. False when it cannot open.
  static bool open(NameEditRequest request);

protected:
  void populateContent(Node* contentParent, std::uint32_t width, std::uint32_t height) override;
  void layoutSheet(float contentWidth, float contentHeight) override;
  void cancelToFacade() override {}
  InputArea* initialFocusArea() override;
  float computePadding(float scale) const override { return scale * 6.0F; }
  void onSheetClose() override;
  wl_surface* requestedParent() const override { return m_request.surface; }
  popup_chrome::Attachment placePopup(PopupSurfaceConfig& config, const LayerPopupParentContext& parent) const override;

private:
  bool openFor(NameEditRequest request);
  void accept(const std::string& value);
  void remove();
  [[nodiscard]] std::pair<std::uint32_t, std::uint32_t> popupSize() const;

  NameEditRequest m_request;
  Input* m_input = nullptr;
  Button* m_remove = nullptr;
  Label* m_message = nullptr;
  std::string m_problem;
  std::function<void()> m_releaseKeyboard;
};
