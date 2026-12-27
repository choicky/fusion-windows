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

  template<class Contexts>
  void change_rules(const Rules &next, Contexts &contexts) {
    const auto changed = [&](const auto &key) {
      return policy.rules.lookup(key) != next.lookup(key);
    };
    // A previously unlisted visit can have no binding or saved state.
    const auto remember = [&](const auto &key) {
      if (auto target = next.lookup(key); target && changed(key))
        application_[key] = *target;
    };
    for (const auto &[key, rule] : next.overrides)
      remember(key);
    for (const auto &terminal : terminals)
      remember(identity(terminal.executable));
    for (auto &[id, context] : contexts) {
      const auto &client = context->client;
      auto target = next.lookup(client.key);
      if (target && client.participating && changed(client.key)) {
        if (!context->unfinished()) {
          context->apply_active(*target);
          context->prepare_switch();
        }
      }
    }
    policy.rules = next;
  }

  void changed_sharing() {
    std::erase_if(application_, [&](const auto &item) { return !policy.rules.lookup(item.first); });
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

  std::optional<bool> observe(Client &client, const fcitx::GlobalConfig &global, EntryFacts facts) {
    bool changed = false;
    client.participating = history_.observe(client.key, facts.folder, changed);
    if (!client.participating)
      return {};
    const bool first = !seen_.contains(client.pid) || seen_.at(client.pid) != client.birth;
    seen_[client.pid] = client.birth;
    const auto scope = sharing(global);
    auto previous = application_.find(client.key);
    auto target = decide({policy.rules.lookup(client.key), policy.rules.first_only, first,
                          changed, !client.initialized, facts.pending, scope,
                          global.resetStateWhenFocusIn() == fcitx::PropertyPropagatePolicy::No
                              ? Reset::No : Reset::Program,
                          global.activeByDefault(),
                          previous == application_.end() ? std::optional<bool>{} : previous->second,
                          shared_});
    client.initialized = true;
    return target;
  }

  // A focus-only visit consumes no engine slot. Keep a listed decision
  // for the first real bind even when this was the first process visit.
  template<class Contexts>
  bool preview(Client &client, Contexts &contexts, const fcitx::GlobalConfig &global,
               EntryFacts facts) {
    const auto target = observe(client, global, facts);
    if (target && (policy.rules.lookup(client.key) || sharing(global) == Sharing::Program)) {
      application_[client.key] = *target;
      for (auto &[id, context] : contexts) {
        if (context->client.participating && context->client.key == client.key &&
            !context->unfinished()) {
          context->apply_active(*target);
          context->prepare_switch();
        }
      }
    }
    return target.value_or(global.activeByDefault());
  }

  template<class Context, class Contexts>
  void enter(Context &context, Contexts &contexts, const fcitx::GlobalConfig &global,
             EntryFacts facts) {
    auto &client = context.client;
    facts.pending |= context.unfinished();
    const auto target = observe(client, global, facts);
    if (!client.participating)
      return;
    if (target) {
      context.apply_active(*target);
      publish(context, contexts, sharing(global));
    } else if (facts.pending && policy.rules.lookup(client.key)) {
      application_[client.key] = context.active();
    }
  }
};
} // namespace fusion::entry
