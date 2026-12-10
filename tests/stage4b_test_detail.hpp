#pragma once

#include "fusion/backend.hpp"
#include "ipc/ipc_backend.hpp"
#include "tsf/semantic.hpp"

#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

#include <cctype>
#include <chrono>
#include <stdexcept>
#include <string>
#include <thread>

namespace stage4b::detail {

using namespace fusion;
using namespace fusion::ipc;
using namespace fusion::tsf;

inline constexpr std::chrono::milliseconds kWait{10000};

inline void require(bool ok, const char *message) {
  if (!ok)
    throw std::runtime_error(message);
}

inline std::wstring pipe_name(const wchar_t *suffix) {
  return std::wstring(L"\\\\.\\pipe\\FusionHost-stage4b-") + suffix;
}

template <typename Predicate>
bool wait_until(Predicate predicate, std::chrono::milliseconds limit) {
  const auto deadline = std::chrono::steady_clock::now() + limit;
  while (std::chrono::steady_clock::now() < deadline) {
    if (predicate())
      return true;
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
  }
  return predicate();
}

inline BackendStimulus character_stimulus(const Binding &binding, std::uint64_t stimulus_id,
                                   char character) {
  BackendStimulus stimulus;
  stimulus.binding = binding;
  stimulus.stimulus_id = stimulus_id;
  stimulus.type = BackendStimulus::Type::Character;
  stimulus.character = character;
  stimulus.keysym = static_cast<std::uint32_t>(static_cast<unsigned char>(character));
  return stimulus;
}

inline KeyAction physical(char character) {
  // Windows virtual keys are upper-case; the character is the translated input.
  const auto upper =
      static_cast<unsigned char>(std::toupper(static_cast<unsigned char>(character)));
  return translate_key(upper, false, false, false, character);
}

inline KeyAction space_key() { return translate_key(kVkSpace, false, false, false); }

// A key outside the development vocabulary with no keysym: a genuine PASS
// candidate that the real frontend does not route to the engine. A bare Shift is no
// longer such a key — it is relayed for Fcitx's own modifier-only binding
// (Hotkey/AltTriggerKeys, stage3c) — so this uses another modifier that stays
// unrouted.
inline KeyAction unrouted_pass_key() { return translate_key(0x11 /*VK_CONTROL*/, false, false, false); }

// HostServer creates its first pipe instance asynchronously, so a restarted Host
// is not listening the instant start() returns. Poll the instance without
// consuming it: a missing Host is exactly what the product path fails open on,
// so the library itself must not retry.
inline bool wait_for_host_pipe(const std::wstring &name, std::chrono::milliseconds limit) {
  const auto deadline = std::chrono::steady_clock::now() + limit;
  while (std::chrono::steady_clock::now() < deadline) {
    if (WaitNamedPipeW(name.c_str(), 1))
      return true;
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
  }
  return WaitNamedPipeW(name.c_str(), 1) != FALSE;
}

// The same retry, expressed through the product reconnect entry point.
inline bool connect_with_retry(IpcBackend &client, std::chrono::milliseconds limit) {
  const auto deadline = std::chrono::steady_clock::now() + limit;
  while (std::chrono::steady_clock::now() < deadline) {
    if (client.ensure_link(std::chrono::milliseconds(200)))
      return true;
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
  }
  return client.ensure_link(std::chrono::milliseconds(200));
}

// A Host that dies while the connection is idle is not observable locally: the
// first request is what discovers it, and Stage 4A requires that request to stay
// definitely-not-written (Forward, caller-owned). This drives exactly that
// request so the loss becomes an explicit, observable link state.
inline void observe_transport_loss(IpcBackend &client, const Binding &binding) {
  const BackendBatch batch = client.send(character_stimulus(binding, 999, 'x'));
  require(batch.disposition == BackendBatch::Disposition::Forward,
          "a request with no Host is definitely-not-written (Forward)");
  require(client.link_status().state == LinkState::Disconnected,
          "the Host loss becomes an observable disconnected link");
}

#ifdef FUSION_WITH_FCITX5
// Each scenario owns its Host process and IPC connection. An unmet assertion throws.
void test_host_process();
void test_silent_death_sequence();
void test_stale_cache_across_host_change();
#endif

} // namespace stage4b::detail
