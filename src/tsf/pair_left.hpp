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
  static constexpr ULONGLONG limit_ms = 1000;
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

  enum class Result {
    None, Wait, Sent, Failed, Context, Queue, Composition, Class, Focus, Foreground,
    Timeout, Cancelled, Write
  };
  using Report = void (*)(Result);
  explicit PairLeft(Report report = nullptr) : report_(report) {}

  void cancel(Result reason = Result::Cancelled) {
    const bool pending = target_.has_value();
    ++epoch_;
    target_.reset();
    applied_.reset();
    if (pending)
      finish(reason);
  }
  Origin begin() {
    cancel();
    return {epoch_, GetFocus(), GetForegroundWindow()};
  }
  void watch(Target target) {
    if (target.origin.epoch != epoch_)
      finish(Result::Cancelled);
    else if (!target.origin.focus)
      finish(Result::Focus);
    else if (!target.origin.foreground)
      finish(Result::Foreground);
    else
      target_ = target;
  }
  bool settle(void *entry, std::uint64_t generation, Key key, bool success, ULONGLONG now) {
    if (!target_ || target_->entry != entry || target_->generation != generation ||
        target_->key != key || applied_)
      return false;
    if (!success) {
      cancel(Result::Write);
      return false;
    }
    applied_ = now;
    return true;
  }

  // Retire only an unwritten effect removed by recovery or external termination.
  template <class Queue>
  void after_queue_change(void *entry, std::uint64_t generation, const Queue &remaining,
                          Result reason) {
    if (!target_ || applied_ || target_->entry != entry || target_->generation != generation)
      return;
    for (const auto &work : remaining)
      if (work.key == target_->key)
        return;
    cancel(reason);
  }

  template <class Clock, class Read, class Send> Result pump(Clock clock, Read read, Send send) {
    if (!target_ || !applied_)
      return Result::None;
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
    if (epoch_ != target.origin.epoch)
      return finish(Result::Cancelled);
    if (!facts.same_context)
      return finish(Result::Context);
    if (!facts.queue_empty)
      return finish(Result::Queue);
    if (!facts.idle)
      return finish(Result::Composition);
    if (!facts.class_matches)
      return finish(Result::Class);
    if (facts.focus != target.origin.focus)
      return finish(Result::Focus);
    if (facts.foreground != target.origin.foreground)
      return finish(Result::Foreground);
    if (clock() - start >= limit_ms)
      return finish(Result::Timeout);
    if (facts.modifiers) {
      target_ = target;
      applied_ = start;
      return Result::Wait;
    }
    return finish(send(events) == 2 ? Result::Sent : Result::Failed);
  }

private:
  Result finish(Result result) const {
    if (report_)
      report_(result);
    return result;
  }

  Report report_;
  std::uint64_t epoch_ = 1;
  std::optional<Target> target_;
  std::optional<ULONGLONG> applied_;
};
} // namespace fusion::tsf
