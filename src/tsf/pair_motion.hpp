#pragma once

#include "fusion/backend.hpp"

#include <cstdint>
#include <optional>
#include <string_view>
#include <vector>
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

// Closing marks and character counts only. A nested pair contributes both
// marks and its contents to the parent once its closing mark is passed.
class OpenPairs {
  struct Level {
    wchar_t close;
    std::size_t inside;
  };
  std::vector<Level> stack_;
  void *entry_ = nullptr;
  std::uint64_t generation_ = 0;
  HWND focus_ = nullptr;
  HWND foreground_ = nullptr;
  Binding binding_{};

public:
  void clear() { stack_.clear(); }
  bool active() const { return !stack_.empty(); }
  bool next(wchar_t mark) const { return active() && stack_.back().close == mark; }
  void check(void *entry, std::uint64_t generation, Binding binding, HWND focus, HWND foreground) {
    if (entry_ != entry || generation_ != generation || binding_ != binding || focus_ != focus ||
        foreground_ != foreground)
      clear();
  }
  void push(void *entry, std::uint64_t generation, Binding binding, HWND focus, HWND foreground,
            wchar_t mark) {
    check(entry, generation, binding, focus, foreground);
    entry_ = entry;
    generation_ = generation;
    binding_ = binding;
    focus_ = focus;
    foreground_ = foreground;
    if (stack_.size() == 64)
      clear(); // Stop relying on older pairs at extreme nesting depth.
    stack_.push_back({mark, 0});
  }
  void pass() {
    if (!active())
      return;
    const auto width = stack_.back().inside + 2;
    stack_.pop_back();
    if (active())
      stack_.back().inside += width;
  }
  void backspace() {
    if (!active())
      return;
    if (!stack_.back().inside)
      clear();
    else
      --stack_.back().inside;
  }
  void add(std::wstring_view text) {
    if (!active())
      return;
    // Restrict tracking to single-unit characters with simple deletion.
    // In particular, never count surrogates, ZWJ sequences or combining marks.
    for (const auto ch : text) {
      if (!((ch >= 0x20 && ch <= 0x7e) || (ch >= 0x3400 && ch <= 0x9fff) ||
            (ch >= 0x3000 && ch <= 0x3029) || (ch >= 0x3030 && ch <= 0x303f) ||
            (ch >= 0xff01 && ch <= 0xff5e) || ch == 0x00b7 || (ch >= 0x2010 && ch <= 0x2027) ||
            (ch >= 0xffe0 && ch <= 0xffe6))) {
        clear();
        return;
      }
    }
    stack_.back().inside += text.size();
  }
};

// One optional motion attached to an existing effect. It owns no document work.
// Each new press/focus event invalidates even a reply still on the call stack.
class PairMotion {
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
    wchar_t closing = 0;
    bool right = false;
    LinkStatus source{LinkState::Established, 0, 0};
    bool same_link(LinkStatus current) const {
      return current.state == LinkState::Established && source.state == LinkState::Established &&
             current.host_incarnation == source.host_incarnation &&
             current.connection_generation == source.connection_generation;
    }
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

  // Some applications strip dwExtraInfo. Recognize only the first extended
  // press after an accepted send, including repeated tests of that message.
  template <class SameContext>
  bool own(WPARAM key, LPARAM flags, bool release, SameContext same_context) {
    const bool arrow = (key == VK_LEFT || key == VK_RIGHT) && (flags & (1L << 24));
    const bool marked = arrow && static_cast<ULONG_PTR>(GetMessageExtraInfo()) == marker;
    if (!expected_)
      return marked;
    auto &echo = *expected_;
    if (GetTickCount64() - echo.sent >= limit_ms || !same_context(echo.target)) {
      expected_.reset();
      return marked;
    }
    const WPARAM expected_key = echo.target.right ? VK_RIGHT : VK_LEFT;
    if (!arrow || key != expected_key) {
      if (!release || key == expected_key)
        expected_.reset();
      return marked;
    }
    // GetMessageTime wraps at 32 bits. Subtract in the same width.
    // A message removed from the queue before SendInput is not our press.
    const auto time = static_cast<DWORD>(GetMessageTime());
    if (time - static_cast<DWORD>(echo.sent) >= limit_ms ||
        (!release && ((flags & (1L << 30)) || echo.up || (echo.down && *echo.down != time))) ||
        (release && !echo.down)) {
      expected_.reset();
      return marked;
    }
    // Retain only the answer for duplicate callbacks of this release.
    if (release) {
      if (!echo.up)
        echo.up = time;
      return marked || *echo.up == time;
    }
    echo.down = time;
    return true;
  }

  enum class Result {
    None,
    Wait,
    Sent,
    Failed,
    Context,
    Queue,
    Composition,
    Class,
    Focus,
    Foreground,
    Timeout,
    Cancelled,
    Write,
    Input,
    Released,
    ReleaseFailed
  };
  using Report = void (*)(Result);
  explicit PairMotion(Report report = nullptr) : report_(report) {}

  const std::optional<Target> &target() const { return target_; }
  bool waiting_right() const { return target_ && target_->right && armed_at_; }
  bool current(Origin origin) const { return epoch_ == origin.epoch; }
  static bool delivered(Result result) {
    return result == Result::Sent || result == Result::Released || result == Result::ReleaseFailed;
  }

  void cancel(Result reason = Result::Cancelled) {
    const bool pending = target_.has_value();
    ++epoch_;
    expected_.reset();
    target_.reset();
    armed_at_.reset();
    if (pending)
      finish(reason);
  }
  Origin begin() {
    cancel();
    return {epoch_, GetFocus(), GetForegroundWindow()};
  }
  void watch(Target target) {
    expected_.reset();
    if (target.origin.epoch != epoch_)
      finish(Result::Cancelled);
    else if (!target.origin.focus)
      finish(Result::Focus);
    else if (!target.origin.foreground)
      finish(Result::Foreground);
    else
      target_ = target;
  }
  // A same-key quote is still an opening pair when a readable document
  // contradicts the predicted close. Keep its original focus and epoch.
  void use_opening() {
    if (target_ && target_->right) {
      target_->right = false;
      armed_at_.reset();
    }
  }
  bool settle(void *entry, std::uint64_t generation, Key key, bool success, ULONGLONG now) {
    if (!target_ || target_->entry != entry || target_->generation != generation ||
        target_->key != key || armed_at_)
      return false;
    if (!success) {
      cancel(Result::Write);
      return false;
    }
    armed_at_ = now;
    return true;
  }

  // An armed Right still depends on the unsettled head. A settled Left no
  // longer has a queue entry and is governed by its origin checks instead.
  template <class Queue>
  void after_queue_change(void *entry, std::uint64_t generation, const Queue &remaining,
                          Result reason) {
    if (!target_ || (armed_at_ && !target_->right) || target_->entry != entry ||
        target_->generation != generation)
      return;
    for (const auto &work : remaining)
      if (work.key == target_->key)
        return;
    cancel(reason);
  }

  template <class Clock, class Read, class Send, class Waiting>
  Result pump(Clock clock, Read read, Send send, Waiting waiting) {
    if (!target_ || !armed_at_)
      return Result::None;
    // TSF lookups may re-enter the service. Detach before them, and recheck
    // the epoch afterwards. Never repeat a press, even after a partial send.
    const auto target = *target_;
    const auto start = *armed_at_;
    target_.reset();
    armed_at_.reset();
    INPUT events[2]{};
    for (auto &event : events) {
      event.type = INPUT_KEYBOARD;
      event.ki.wVk = target.right ? VK_RIGHT : VK_LEFT;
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
      armed_at_ = start;
      return Result::Wait;
    }
    if (waiting())
      return finish(Result::Input);
    const auto sent = clock();
    const auto count = send(events, 2);
    if (count && current(target.origin))
      expected_ = Expected{target, sent, {}, {}};
    if (count == 1)
      return finish(send(events + 1, 1) == 1 ? Result::Released : Result::ReleaseFailed);
    return finish(count == 2 ? Result::Sent : Result::Failed);
  }

private:
  Result finish(Result result) const {
    if (report_)
      report_(result);
    return result;
  }

  struct Expected {
    Target target;
    ULONGLONG sent;
    std::optional<DWORD> down;
    std::optional<DWORD> up;
  };
  std::optional<Expected> expected_;
  Report report_;
  std::uint64_t epoch_ = 1;
  std::optional<Target> target_;
  std::optional<ULONGLONG> armed_at_;
};
} // namespace fusion::tsf
