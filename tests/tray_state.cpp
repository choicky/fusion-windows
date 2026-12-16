// Watch detects exits. Only Recovery may request a cap balloon.

#include "tray/tray_state.hpp"

#include <cstdio>
#include <string_view>

namespace {

int failures = 0;

void expect(bool condition, const char *what) {
  if (!condition) {
    std::printf("FAIL %s\n", what);
    ++failures;
  }
}

} // namespace

int main(int argc, char **argv) {
  using namespace fusion::tray;
  if (argc == 2) {
    Recovery r;
    const std::string_view test(argv[1]);
    const bool live = test == "cap_unhealthy";
    auto tick = [&](unsigned long long t, unsigned long pid, bool running, bool suppressed = false) {
      return r.poll(t, pid, running, running && live, suppressed, false);
    };
    if (test == "startup")
      return tick(0, 0, false) != Action::None || tick(Recovery::quiet_ms, 0, false) != Action::None;
    if (test == "busy")
      return r.poll(0, 1, false, false, false, true) != Action::InProgress;
    for (int i = 0; i < 3; ++i)
      expect(tick(i, 42, live) == (live ? Action::Unhealthy : Action::Exited), "silent restart");
    expect(tick(3, 42, live) == Action::CapReached, "one balloon");
    if (test == "manual")
      r.intentional_stop();
    else if (test == "running")
      tick(4, 0, true);
    else if (test != "cap_exit" && !live)
      expect(tick(4, 42, false, true) == Action::Suppressed, "intentional stop");
    expect(tick(Recovery::quiet_ms + 1, 0, live) == Action::None, "cap holds");
    const Action expected = live ? Action::Unhealthy :
        test == "cap_exit" ? Action::Exited : Action::None;
    expect(tick(Recovery::quiet_ms + 2, 0, live) == expected, "quiet interval");
    if (expected == Action::Exited)
      expect(r.exited_pid() == 42, "retained exit identity");
    expect(tick(Recovery::quiet_ms + 3, 0, false) == Action::None, "no duplicate exit");
    return failures;
  }
  using fusion::tray::HostState;
  using fusion::tray::Observation;
  using fusion::tray::Watch;

  {
    Watch watch;
    const Observation step = watch.observe(false, 0, false);
    expect(step.changed, "a first absent observation establishes the baseline");
    expect(!step.exited, "a first absent observation does not notify");
    expect(step.state == HostState::Absent, "a first absent observation is absent");
  }
  {
    Watch watch;
    const Observation step = watch.observe(true, 100, false);
    expect(step.changed, "a first running observation establishes the baseline");
    expect(!step.exited, "a first running observation does not notify");
    expect(!step.identity_changed, "a first running observation is not an identity change");
    expect(step.state == HostState::Running, "a first running observation is running");
  }
  {
    Watch watch;
    (void)watch.observe(true, 100, false);
    const Observation step = watch.observe(false, 0, false);
    expect(step.changed, "running -> absent changes the state");
    expect(step.exited, "running -> absent is eligible for silent restart");
    expect(step.state == HostState::Absent, "running -> absent is absent");
  }
  {
    Watch watch;
    (void)watch.observe(true, 100, false);
    (void)watch.observe(false, 0, false);
    const Observation step = watch.observe(false, 0, false);
    expect(!step.changed, "a repeated absent observation does not change the state");
    expect(!step.exited, "a repeated absent observation does not notify again");
  }
  {
    Watch watch;
    (void)watch.observe(true, 100, false);
    (void)watch.observe(false, 0, false);
    const Observation recovered = watch.observe(true, 200, false);
    expect(recovered.changed, "absent -> running changes the state");
    expect(!recovered.exited, "recovery is silent");
    expect(!recovered.identity_changed, "recovery is a transition, not an identity change");
    const Observation again = watch.observe(false, 0, false);
    expect(again.exited, "a later running -> absent transition is eligible again");
  }
  {
    Watch watch;
    (void)watch.observe(true, 100, false);
    const Observation step = watch.observe(false, 0, true); // manual restart in progress
    expect(step.changed, "a suppressed transition still changes the state");
    expect(!step.exited, "a suppressed transition does not notify");
    expect(step.state == HostState::Absent, "a suppressed transition is absent");
    const Observation after = watch.observe(false, 0, false);
    expect(!after.exited, "the suppressed balloon is dropped, not deferred");
  }
  {
    Watch watch;
    (void)watch.observe(true, 100, false);
    (void)watch.observe(false, 0, true);
    (void)watch.observe(true, 300, false);
    const Observation step = watch.observe(false, 0, false);
    expect(step.exited, "suppression does not disable later transitions");
  }
  {
    // A tray started during a restart has no baseline to lose, so it stays quiet.
    Watch watch;
    const Observation step = watch.observe(false, 0, true);
    expect(!step.exited, "a suppressed first observation does not notify");
    expect(watch.state() == HostState::Absent, "a suppressed first observation is absent");
  }
  {
    // The marker bound: fresh at the boundary, stale one millisecond later, so a
    // marker left behind by a crash cannot silence a later real exit.
    expect(fusion::tray::marker_is_fresh(0), "a marker written now is fresh");
    expect(fusion::tray::marker_is_fresh(fusion::tray::restart_marker_fresh_ms),
           "a marker at the freshness bound is still fresh");
    expect(!fusion::tray::marker_is_fresh(fusion::tray::restart_marker_fresh_ms + 1),
           "a marker past the freshness bound is stale");
  }
  {
    // A replacement Host between two polls: same state, new identity. The tooltip
    // must refresh, and the policy must not invent an absence for it.
    Watch watch;
    (void)watch.observe(true, 100, false);
    const Observation replaced = watch.observe(true, 200, false);
    expect(!replaced.changed, "a new Host pid is not a state change");
    expect(replaced.identity_changed, "a new Host pid refreshes the identity");
    expect(!replaced.exited, "a new Host pid does not fabricate an absence");
    const Observation same = watch.observe(true, 200, false);
    expect(!same.identity_changed, "the same pid is not an identity change");
  }
  {
    // A pid that could not be read (0) is not evidence of a new process.
    Watch watch;
    (void)watch.observe(true, 100, false);
    const Observation step = watch.observe(true, 0, false);
    expect(!step.identity_changed, "an unreadable pid is not an identity change");
  }
  {
    // A cancelled session end: the baseline is dropped, so an exit that happened
    // during the attempt is not replayed as a fresh failure, and the next real
    // exit still notifies.
    Watch watch;
    (void)watch.observe(true, 100, false);
    watch.reset();
    const Observation afterCancel = watch.observe(false, 0, false);
    expect(afterCancel.changed, "a re-baseline after cancellation establishes the state");
    expect(!afterCancel.exited, "a cancelled session end does not replay an exit");
    (void)watch.observe(true, 300, false);
    const Observation real = watch.observe(false, 0, false);
    expect(real.exited, "a real exit after cancellation is eligible");
  }

  if (failures != 0) {
    std::printf("tray_state: %d check(s) failed\n", failures);
    return 1;
  }
  std::puts("tray_state: all transition checks passed");
  return 0;
}
