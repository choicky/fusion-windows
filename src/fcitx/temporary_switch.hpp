#pragma once

#include <fcitx/event.h>
#include <fcitx/inputcontext.h>
#include <fcitx/inputpanel.h>
#include <fcitx/instance.h>

namespace fusion::entry {

// Mirror only the public switch reason. Fcitx still owns the state, the
// shortcut list, press/release pairing and modifier timeout.
class TemporarySwitch {
  bool available_ = false;
  bool supplied_ = false;
  std::unique_ptr<fcitx::HandlerTableEntry<fcitx::EventHandler>> observer_;

public:
  bool supplied() const { return supplied_; }

  void observe(fcitx::Instance &instance, fcitx::InputContext &context) {
    observer_ = instance.watchEvent<fcitx::EventType::InputContextSwitchInputMethod>(
        fcitx::EventWatcherPhase::PostInputMethod, [this, &context](auto &event) {
          if (event.inputContext() == &context && context.hasFocus())
            available_ = event.reason() == fcitx::InputMethodSwitchedReason::AltTrigger;
        });
  }

  void enable(fcitx::Instance &instance, fcitx::InputContext &context) {
    if (available_ || !context.hasFocus() || !context.inputPanel().empty() ||
        context.hasPendingEventsStrictOrder())
      return;
    const auto &items = instance.inputMethodManager().currentGroup().inputMethodList();
    const auto current = instance.inputMethod(&context);
    if (items.empty() || current.empty() || current != items.front().name())
      return;
    // Rule 9: the old and new method are the same off slot. This event
    // gives canAltTrigger its way back without dispatching any key.
    instance.postEvent(fcitx::InputContextSwitchInputMethodEvent(
        fcitx::InputMethodSwitchedReason::AltTrigger, current, &context));
    supplied_ = true;
    // The engine can set an IM-name overlay on a switch. No overlay from
    // this notification may reach the next candidate projection.
    context.inputPanel().setOverlayMessage({});
  }
};
} // namespace fusion::entry
