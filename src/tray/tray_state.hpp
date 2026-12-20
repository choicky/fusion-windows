#pragma once

// Process observations are distinct from the capped restart and notification
// policy. Both take explicit inputs, including monotonic milliseconds, for tests.
namespace fusion::tray {

// How long a restart marker stays meaningful. A restart that takes longer than
// this is no longer "in progress", so a marker left behind by a crash cannot
// silence a real exit for the rest of the session.
constexpr unsigned long long restart_marker_fresh_ms = 5ull * 60ull * 1000ull;

// True when a marker written `age_ms` ago still describes an in-progress
// restart. Pure so the boundary is testable without touching the file system.
constexpr bool marker_is_fresh(unsigned long long age_ms) {
  return age_ms <= restart_marker_fresh_ms;
}

enum class HostState { Unknown, Running, Absent };

struct Observation {
  // The observed state differs from the previous one.
  bool changed = false;
  // A running -> absent transition eligible for recovery.
  bool exited = false;
  // Still running, but a different process: the identity the user sees must be
  // refreshed. A replacement Host is not an observed absence, so this never
  // raises a balloon and never counts as a transition.
  bool identity_changed = false;
  HostState state = HostState::Unknown;
};

class Watch {
 public:
  // `running` is the verified observation; `suppressed` means an intentional
  // lifecycle event is in progress (manual restart, session end).
  Observation observe(bool running, unsigned long pid, bool suppressed) {
    const HostState next = running ? HostState::Running : HostState::Absent;
    Observation result;
    result.state = next;
    result.changed = next != state_;
    if (state_ == HostState::Running && next == HostState::Running && pid != 0 && pid != pid_) {
      result.identity_changed = true;
    }
    if (state_ == HostState::Running && next == HostState::Absent) {
      result.exited = !suppressed;
    }
    state_ = next;
    pid_ = running ? pid : 0;
    return result;
  }

  // Drops the baseline without reporting anything: the next observation only
  // establishes the state again. Used after a cancelled session end, so an exit
  // that happened during the attempt is not replayed as a fresh failure.
  void reset() {
    state_ = HostState::Unknown;
    pid_ = 0;
  }

  HostState state() const { return state_; }

 private:
  HostState state_ = HostState::Unknown;
  unsigned long pid_ = 0;
};

enum class Action { None, Exited, Unhealthy, CapReached, Suppressed, InProgress };

// One per tray session. Reset after a quiet interval, not on a successful
// restart. A failed launch also spends an attempt. Only a capped exit is latched.
class Recovery {
 public:
  static constexpr unsigned long long quiet_ms = 30ull * 60 * 1000;

  void intentional_stop() { pending_pid_ = 0; }

  Action poll(unsigned long long now, unsigned long previous_pid, bool running,
              bool unhealthy, bool suppressed, bool in_progress) {
    if (running || suppressed)
      intentional_stop();
    const bool lost = previous_pid && !running;
    if (!lost && !unhealthy && !pending_pid_)
      return Action::None;
    if (suppressed)
      return Action::Suppressed;
    if (in_progress)
      return Action::InProgress;
    if (attempts_ && now - last_ >= quiet_ms) {
      attempts_ = 0;
      warned_ = false;
    }
    if (attempts_ >= 3) {
      if (lost)
        pending_pid_ = previous_pid;
      if (warned_)
        return Action::None;
      warned_ = true;
      return Action::CapReached;
    }
    ++attempts_;
    last_ = now;
    exited_pid_ = pending_pid_ ? pending_pid_ : previous_pid;
    pending_pid_ = 0;
    return unhealthy ? Action::Unhealthy : Action::Exited;
  }

  unsigned long exited_pid() const { return exited_pid_; }

 private:
  unsigned attempts_ = 0;
  unsigned long long last_ = 0;
  unsigned long pending_pid_ = 0;
  unsigned long exited_pid_ = 0;
  bool warned_ = false;
};

} // namespace fusion::tray
