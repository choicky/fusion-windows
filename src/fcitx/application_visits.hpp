#pragma once

#include "application_policy.hpp"
#include "busy_holder.hpp"

namespace fusion::entry {
struct Client {
  std::string name;
  std::wstring key;
  bool initialized = false;
  bool participating = false;
  std::uint32_t pid = 0;
  std::uint64_t birth = 0;

  void identify(std::uint32_t process) {
    pid = process;
    name = client_process_name(pid);
    key = identity(name);
    if (key.empty())
      return;
    if (HANDLE handle = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid)) {
      FILETIME created{}, exit_time{}, kernel{}, user{};
      if (GetProcessTimes(handle, &created, &exit_time, &kernel, &user))
        birth = (static_cast<std::uint64_t>(created.dwHighDateTime) << 32) | created.dwLowDateTime;
      CloseHandle(handle);
    }
  }
};

inline Sharing sharing(const fcitx::GlobalConfig &global) {
  switch (global.shareInputState()) {
  case fcitx::PropertyPropagatePolicy::All: return Sharing::All;
  case fcitx::PropertyPropagatePolicy::Program: return Sharing::Program;
  default: return Sharing::Window;
  }
}

// Host-loop only. Keep the last observed switch for windows that have not
// been created yet. Live state always comes from the context itself.
class Visits {
  FocusHistory history_;
  std::map<std::uint32_t, std::uint64_t> seen_;
  std::map<std::wstring, bool> application_;
  std::optional<bool> shared_;

public:
  Policy policy;

  void changed_settings() {
    application_.clear();
    shared_.reset();
  }

  template<class Context, class Contexts>
  void publish(Context &source, Contexts &contexts, Sharing scope) {
    const auto &client = source.client;
    if (!client.participating)
      return;
    const bool active = source.active();
    const bool listed = policy.rules.lookup(client.key).has_value();
    if (!listed && scope == Sharing::Window)
      return;
    application_[client.key] = active;
    if (!listed && scope == Sharing::All)
      shared_ = active;
    for (auto &[id, other] : contexts) {
      const auto &peer = other->client;
      if (other.get() == &source || !peer.participating || other->unfinished())
        continue;
      if (client.key == peer.key ||
          (!listed && scope == Sharing::All && !policy.rules.lookup(peer.key))) {
        other->apply_active(active);
        application_[peer.key] = active;
      }
    }
  }

  template<class Context, class Contexts>
  void enter(Context &context, Contexts &contexts, const fcitx::GlobalConfig &global,
             EntryFacts facts) {
    auto &client = context.client;
    bool changed = false;
    client.participating = history_.observe(client.key, facts.folder, changed);
    if (!client.participating)
      return;
    const bool first = !seen_.contains(client.pid) || seen_.at(client.pid) != client.birth;
    seen_[client.pid] = client.birth;
    const auto scope = sharing(global);
    auto previous = application_.find(client.key);
    const bool unfinished = facts.pending || context.unfinished();
    auto target = decide({policy.rules.lookup(client.key), policy.rules.first_only, first,
                          changed, !client.initialized, unfinished, scope,
                          global.resetStateWhenFocusIn() == fcitx::PropertyPropagatePolicy::No
                              ? Reset::No : Reset::Program,
                          global.activeByDefault(),
                          previous == application_.end() ? std::optional<bool>{} : previous->second,
                          shared_});
    client.initialized = true;
    if (target) {
      context.apply_active(*target);
      publish(context, contexts, scope);
    } else if (unfinished && policy.rules.lookup(client.key)) {
      application_[client.key] = context.active();
    }
  }
};
} // namespace fusion::entry
