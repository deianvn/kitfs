#include "kitfs/ui/BrowserView.hpp"

namespace kitfs::ui {
    namespace {
        std::optional<NavCommand> navigation(kit2d::Key key) {
            using Key = kit2d::Key;
            switch (key) {
                case Key::W: case Key::Up: return NavCommand::Up;
                case Key::S: case Key::Down: return NavCommand::Down;
                case Key::A: case Key::Left: return NavCommand::Left;
                case Key::D: case Key::Right: return NavCommand::Right;
                case Key::Space: case Key::Enter: case Key::KeypadEnter: case Key::Select:
                    return NavCommand::Confirm;
                case Key::Back: case Key::Escape: case Key::Backspace: return NavCommand::Back;
                default: return std::nullopt;
            }
        }

        std::optional<NavCommand> navigation(kit2d::ControllerButton button) {
            using Button = kit2d::ControllerButton;
            switch (button) {
                case Button::DPadUp: return NavCommand::Up;
                case Button::DPadDown: return NavCommand::Down;
                case Button::DPadLeft: return NavCommand::Left;
                case Button::DPadRight: return NavCommand::Right;
                case Button::A: return NavCommand::Confirm;
                case Button::B: return NavCommand::Back;
                default: return std::nullopt;
            }
        }
    }

    void BrowserView::update(const kit2d::EventFrame& frame, float deltaTime, const kit2d::Viewport* viewport) {
        if (frame.renderReset) rebuildGraphics();
        bool hasSystemTextInput = false;
        for (const auto& event : frame.controls) {
            if (std::holds_alternative<kit2d::TextInputEvent>(event)) {
                hasSystemTextInput = true;
                break;
            }
        }
        for (const auto& event : frame.controls) {
            if (const auto* textEv = std::get_if<kit2d::TextInputEvent>(&event)) {
                if (ctrl.wantsTextInput()) {
                    kit2d::TextInput text;
                    text.appendUtf8(textEv->text);
                    for (char ch : text.typedChars) ctrl.handleTextInput(ch);
                }
            } else if (const auto* key = std::get_if<kit2d::KeyEvent>(&event)) {
                kit2d::TextInput text;
                const auto code = text.commandKey(*key, ctrl.wantsTextInput());
                if (text.backspacePressed) ctrl.handleTextBackspace();
                if (!hasSystemTextInput) {
                    for (char ch : text.typedChars) ctrl.handleTextInput(ch);
                }
                if (code == kit2d::Key::Tab &&
                    (ctrl.focusPane() == FocusPane::CredentialsModal || ctrl.focusPane() == FocusPane::NewFolderModal))
                    ctrl.handleCommand(NavCommand::Down);
                else if (const auto command = navigation(code))
                    ctrl.handleCommand(*command);
            } else if (const auto* button = std::get_if<kit2d::ButtonEvent>(&event); button && button->pressed) {
                if (const auto command = navigation(button->button)) ctrl.handleCommand(*command);
            }
        }
        for (const auto& event : frame.pointerEvents) handleInput(event, viewport);
        ctrl.setNavigationHeld(frame.verticalNavigation);
        tick(deltaTime);
    }
}
