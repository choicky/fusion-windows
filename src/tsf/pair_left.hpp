#pragma once

#include "fusion/core.hpp"

#include <cstdint>
#include <optional>
#include <string_view>
#include <windows.h>

namespace fusion::tsf {

// GetFocus is local to the calling input queue. Exclude attached threads.
inline bool pair_class_matches(std::string_view expected) {
  const HWND focus = GetFocus();
  if (!focus || GetWindowThreadProcessId(focus, nullptr) != GetCurrentThreadId())
    return false;
  wchar_t name[128]{};
  const int size = GetClassNameW(focus, name, 128);
  if (!size || size == 127 || static_cast<std::size_t>(size) != expected.size())
    return false;
  for (std::size_t i = 0; i < expected.size(); ++i)
    if (name[i] != static_cast<unsigned char>(expected[i]))
      return false;
  return true;
}

// One optional motion attached to an existing effect. It owns no document work.
// Each new press/focus event invalidates even a reply still on the call stack.
class PairLeft {
public:
  static constexpr ULONG_PTR marker = 0x46554c54;
  static constexpr ULONGLONG limit_ms = 250;
  struct Origin {
    std::uint64_t epoch;
    HWND focus;
    HWND foreground;
  };
  struct Target {
    Origin origin;
    void *entry;
    std::uint64_t generation;
    Key key;
  };
  struct Conditions {
    bool same_context = false;
    bool queue_empty = false;
    bool idle = false;
    bool class_matches = false;
    bool modifiers = false;
    HWND focus = nullptr;
    HWND foreground = nullptr;
  };
  template <class Down> static bool modifiers_held(Down down) {
    return down(VK_SHIFT) || down(VK_CONTROL) || down(VK_MENU) || down(VK_LWIN) || down(VK_RWIN);
  }
  static bool own(WPARAM key, LPARAM flags) {
    return key == VK_LEFT && (flags & (1L << 24)) &&
           static_cast<ULONG_PTR>(GetMessageExtraInfo()) == marker;
  }

  void cancel() {
    ++epoch_;
    target_.reset();
    applied_.reset();
  }
  Origin begin() {
    cancel();
    return {epoch_, GetFocus(), GetForegroundWindow()};
  }
  void watch(Target target) {
    if (target.origin.epoch == epoch_ && target.origin.focus && target.origin.foreground)
      target_ = target;
  }
  bool settle(void *entry, std::uint64_t generation, Key key, bool success, ULONGLONG now) {
    if (!target_ || target_->entry != entry || target_->generation != generation ||
        target_->key != key || applied_)
      return false;
    if (!success) {
      cancel();
      return false;
    }
    applied_ = now;
    return true;
  }

  enum class Result { Done, Wait, Failed };
  template <class Clock, class Read, class Send> Result pump(Clock clock, Read read, Send send) {
    if (!target_ || !applied_)
      return Result::Done;
    // TSF lookups may re-enter the service. Detach before them, and recheck
    // the epoch afterwards. Never replay a failed or partial send.
    const auto target = *target_;
    const auto start = *applied_;
    target_.reset();
    applied_.reset();
    INPUT events[2]{};
    for (auto &event : events) {
      event.type = INPUT_KEYBOARD;
      event.ki.wVk = VK_LEFT;
      event.ki.dwFlags = KEYEVENTF_EXTENDEDKEY;
      event.ki.dwExtraInfo = marker;
    }
    events[1].ki.dwFlags |= KEYEVENTF_KEYUP;
    const auto facts = read(target);
    if (epoch_ != target.origin.epoch || !facts.same_context || !facts.queue_empty || !facts.idle ||
        !facts.class_matches || facts.focus != target.origin.focus ||
        facts.foreground != target.origin.foreground || clock() - start >= limit_ms)
      return Result::Done;
    if (facts.modifiers) {
      target_ = target;
      applied_ = start;
      return Result::Wait;
    }
    return send(events) == 2 ? Result::Done : Result::Failed;
  }

private:
  std::uint64_t epoch_ = 1;
  std::optional<Target> target_;
  std::optional<ULONGLONG> applied_;
};
} // namespace fusion::tsf
