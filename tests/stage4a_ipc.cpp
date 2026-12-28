// Stage 4A IPC tests: protocol serialization, loopback pipe, HostServer, and the
// end-to-end FusionHost.exe integration.
//
// Usage: stage4a <mode>, one of: protocol | pipeendpoint | loopback | hostserver |
// wp3singleton | wp3shutdown | wp4stopevent | wp4sessionend | integration
//
// - protocol: serialization round-trip, bounds, malformed input, trailing byte rejection
// - pipeendpoint: the settings client's endpoint name — the default startup path
//   keeps the product identity and round-trips to compute_pipe_name(), an explicit
//   isolated endpoint keeps its complete name, and empty/malformed endpoints are
//   rejected instead of being rewritten into another endpoint.
// - loopback: real Named Pipe with a CallbackBackend server thread (no Fcitx)
// - hostserver: real HostServer with a fake Backend that mimics FcitxBackend
//   admission (duplicate bind rejected, every call fails on admission contention):
//   concurrent multi-client bind/send with context remapping, disconnect
//   isolation, transport-failure separation (definitely-not-written vs
//   uncertain-write vs post-write), healthy() performs no IPC, completed
//   connection reaping, and stop()/join shutdown.
// - wp3singleton / wp3shutdown: the Host singleton claim and the single-owner
//   ordered shutdown (Stage 6 WP3).
// - wp4stopevent: the named stop event an elevated install/uninstall signals
//   instead of terminating the Host; the watcher only requests the stop and the
//   owning thread still drains before the backend is destroyed (Stage 6 WP4).
// - wp4sessionend: the session-end decision — a cancelled logoff (query only, or
//   WM_ENDSESSION(FALSE)) stops nothing, only WM_ENDSESSION(TRUE) requests the stop
//   and waits, bounded; an external WM_CLOSE before the exit requests the same stop
//   and keeps the window (Stage 6 WP4; R34 clarifies that surviving a cancelled end is
//   the task's event trigger, not this decision).
// - hostdiag: the R30 opt-in Host diagnostic log — off by default, file and line
//   format when enabled, privacy-marker redaction, the size cap and retention.
// - integration: full FusionHost.exe + Fcitx backend over IPC (only in the
//   FUSION_TIP_IPC build). It types into the Host it connects to, so it
//   requires an explicit isolated endpoint in FUSION_STAGE4A_INTEGRATION_PIPE;
//   with none set it prints SKIP and connects to nothing, and an endpoint equal to
//   this user's production pipe is refused before the first request.
//   Set FUSION_STAGE4A_SKIP_INTEGRATION=1 to skip explicitly.
//
// protocol/loopback/hostserver build and run in the Mock-only build too: the
// transport, the IpcBackend client and the HostServer do not depend on Fcitx.

#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

#include <aclapi.h>
#include <sddl.h>

#include "fusion/backend.hpp"
#include "fusion/ipc_protocol.hpp"
#include "fusion/settings_protocol.hpp"
#include "host/host_diag.hpp"
#include "fcitx/learned_snapshot.hpp"
#include "host/host_server.hpp"
#include "ipc/ipc_backend.hpp"
#include "ipc/pipe_security.hpp"
#include "ipc/pipe_server.hpp"
#include "tsf/semantic.hpp"
#include "r53_transport.hpp"
#ifdef FUSION_WITH_FCITX5
#include "stage4a_libime_prefix.h"
#endif

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <cwchar>
#include <fstream>
#include <functional>
#include <iostream>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

using namespace fusion;
using namespace fusion::tsf;
using namespace fusion::ipc;

void require(bool ok, const char *message) {
  if (!ok)
    throw std::runtime_error(message);
}

// ---------------------------------------------------------------------------
// Server fixtures
//
// A failing assertion must report its message. A joinable std::thread on the
// unwinding stack would call std::terminate instead, so every server thread is
// owned by a fixture that disconnects, stops and joins on scope exit.
// ---------------------------------------------------------------------------

constexpr std::chrono::milliseconds kWait{10000};

// Stage 4B response envelope: a test server that hand-writes Hello responses
// must stamp the responding Host incarnation.
constexpr std::uint64_t kTestIncarnation = 0x4B00000000000001ull;

std::wstring test_pipe_name(const wchar_t *suffix) {
  return std::wstring(L"\\\\.\\pipe\\FusionHost-ipc-test-") + suffix;
}

// The isolated endpoint arrives as an environment variable, so it is UTF-8 text
// on the way in. An endpoint that is not valid UTF-8 cannot name the pipe the
// caller meant, so it is rejected rather than converted into a similar name.
std::wstring wide_from_utf8(const char *text) {
  if (text == nullptr || *text == '\0')
    return {};
  const int count = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, text, -1, nullptr, 0);
  if (count <= 0)
    return {};
  std::wstring wide(static_cast<std::size_t>(count - 1), L'\0');
  if (MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, text, -1, wide.data(), count) <= 0)
    return {};
  return wide;
}

// True when the endpoint names the pipe the installed product Host listens on for
// this user and session. Both spellings have to be recognised — the full Win32
// path and the bare logical name — because both reach the same pipe, and the
// integration assertions type into whichever Host they connect to.
bool is_production_endpoint(const std::wstring &endpoint) {
  const std::wstring logical = logical_pipe_name(endpoint);
  if (logical.empty())
    return false;
  const std::wstring production = logical_pipe_name(compute_pipe_name());
  return !production.empty() && _wcsicmp(logical.c_str(), production.c_str()) == 0;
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

BackendStimulus character_stimulus(const Binding &binding, std::uint64_t stimulus_id,
                                   char character) {
  BackendStimulus stimulus;
  stimulus.binding = binding;
  stimulus.stimulus_id = stimulus_id;
  stimulus.type = BackendStimulus::Type::Character;
  stimulus.character = character;
  stimulus.keysym = static_cast<std::uint32_t>(static_cast<unsigned char>(character));
  return stimulus;
}

// HostServer::run() creates the first pipe instance asynchronously, so connect
// with retries instead of sleeping for a fixed time.
std::unique_ptr<IpcBackend> connect_client(const std::wstring &pipe_name) {
  const auto deadline = std::chrono::steady_clock::now() + kWait;
  while (std::chrono::steady_clock::now() < deadline) {
    auto client = std::make_unique<IpcBackend>(pipe_name);
    if (client->connect(std::chrono::milliseconds(200)))
      return client;
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
  }
  return nullptr;
}

bool connect_settings_client(PipeClient &client, std::uint32_t protocol,
                             std::uint32_t api, std::uint64_t &incarnation,
                             SettingsStatus &status) {
  if (!client.connect(std::chrono::milliseconds(500))) {
    return false;
  }
  if (client.send_request(MessageType::SettingsHelloRequest,
                          serialize_settings_hello(protocol, api)) != WriteOutcome::Written) {
    return false;
  }
  auto response = client.recv_response(std::chrono::seconds(5));
  if (!response || response->type != MessageType::SettingsHelloResponse) {
    return false;
  }
  detail::Reader reader{response->payload.data(), response->payload.size()};
  auto host = reader.read_u64();
  auto hostProtocol = reader.read_u32();
  auto session = reader.read_u64();
  auto hostApi = reader.read_u32();
  auto prefix = deserialize_settings_status(reader);
  (void)session;
  (void)hostApi;
  if (!host || !hostProtocol || !prefix) {
    return false;
  }
  incarnation = *host;
  status = prefix->status;
  return reader.at_end();
}

std::optional<WireFrame> settings_request(PipeClient &client, MessageType type,
                                          const std::vector<std::uint8_t> &payload,
                                          std::uint64_t incarnation) {
  if (client.send_request(type, payload) != WriteOutcome::Written) {
    return std::nullopt;
  }
  auto response = client.recv_response(std::chrono::seconds(5));
  if (!response) {
    return std::nullopt;
  }
  detail::Reader reader{response->payload.data(), response->payload.size()};
  auto host = reader.read_u64();
  if (!host || *host != incarnation) {
    return std::nullopt;
  }
  response->payload.erase(response->payload.begin(), response->payload.begin() + 8);
  return response;
}

// Raw PipeServer plus its serving thread.
class RawPipeServer {
public:
  explicit RawPipeServer(std::wstring pipe_name)
      : server_(std::make_unique<PipeServer>(std::move(pipe_name))) {}

  bool create() { return server_->create(); }
  PipeServer &server() { return *server_; }
  // Closes the server end (used to force a client-side write failure).
  void close() { server_.reset(); }

  template <typename Body> void serve(Body body) {
    thread_ = std::thread([this, body] { body(*this); });
  }

  ~RawPipeServer() {
    if (server_)
      server_->disconnect_client();
    if (thread_.joinable())
      thread_.join();
  }

private:
  std::unique_ptr<PipeServer> server_;
  std::thread thread_;
};

// ---------------------------------------------------------------------------
// Tiny-buffer raw pipe server.
//
// One request frame is far larger than this server's inbound buffer, so the
// client's frame is accepted only partially: that is the state in which a write
// failure can no longer prove that zero bytes reached the transport. Deliberately
// minimal — a test seam for the write-certainty classification, not a transport
// fixture.
// ---------------------------------------------------------------------------

constexpr DWORD kTinyInBuffer = 8;

class TinyBufferPipeServer {
public:
  explicit TinyBufferPipeServer(std::wstring pipe_name) : pipe_name_(std::move(pipe_name)) {}

  bool create() {
    handle_ = CreateNamedPipeW(pipe_name_.c_str(), PIPE_ACCESS_DUPLEX,
                               PIPE_TYPE_BYTE | PIPE_READMODE_BYTE | PIPE_WAIT, 1, 4096,
                               kTinyInBuffer, 0, nullptr);
    return handle_ != INVALID_HANDLE_VALUE;
  }

  template <typename Body> void serve(Body body) {
    thread_ = std::thread([this, body] { body(*this); });
  }

  // Reads the Hello frame and answers it, so the client's connect() succeeds.
  bool answer_hello(std::uint64_t session_id) {
    std::uint8_t header[header_size];
    if (!read_exact(header, header_size))
      return false;
    std::uint32_t length = 0;
    std::memcpy(&length, header, sizeof(length));
    if (length == 0 || length > max_message_payload ||
        header[4] != static_cast<std::uint8_t>(MessageType::HelloRequest))
      return false;
    std::vector<std::uint8_t> hello(length);
    if (!read_exact(hello.data(), length))
      return false;
    WireFrame response;
    response.type = MessageType::HelloResponse;
    detail::write_u64(response.payload, kTestIncarnation);
    detail::write_u32(response.payload, protocol_version);
    detail::write_u64(response.payload, session_id);
    const std::vector<std::uint8_t> wire = frame_message(response.type, response.payload);
    return write_all(wire.data(), wire.size());
  }

  // Reads the Hello frame and answers with a deliberately truncated one, then drops
  // the connection: the client is inside its reply read when the pipe goes away,
  // which is the mid-frame failure the diagnostic has to name.
  bool answer_hello_then_close_mid_reply(std::size_t bytes) {
    std::uint8_t header[header_size];
    if (!read_exact(header, header_size))
      return false;
    std::uint32_t length = 0;
    std::memcpy(&length, header, sizeof(length));
    if (length > max_message_payload)
      return false;
    std::vector<std::uint8_t> hello(length);
    if (length > 0 && !read_exact(hello.data(), length))
      return false;
    const std::uint8_t partial[2] = {0x10, 0x00};
    write_all(partial, bytes > sizeof(partial) ? sizeof(partial) : bytes);
    abort_connection();
    return true;
  }

  // Bytes the client pushed that this server never consumed: a non-zero value
  // proves that part of a frame was accepted by the transport.
  DWORD peek_available() {
    DWORD available = 0;
    if (handle_ == INVALID_HANDLE_VALUE)
      return 0;
    if (!PeekNamedPipe(handle_, nullptr, 0, nullptr, &available, nullptr))
      return 0;
    return available;
  }

  // Drops the connection while the client may still have bytes in flight.
  void abort_connection() {
    if (handle_ != INVALID_HANDLE_VALUE) {
      DisconnectNamedPipe(handle_);
      CloseHandle(handle_);
      handle_ = INVALID_HANDLE_VALUE;
    }
  }

  ~TinyBufferPipeServer() {
    abort_connection();
    if (thread_.joinable())
      thread_.join();
  }

private:
  bool read_exact(void *data, std::size_t size) {
    auto *ptr = static_cast<std::uint8_t *>(data);
    std::size_t total = 0;
    while (total < size) {
      DWORD read = 0;
      if (!ReadFile(handle_, ptr + total, static_cast<DWORD>(size - total), &read, nullptr) ||
          read == 0)
        return false;
      total += read;
    }
    return true;
  }

  bool write_all(const void *data, std::size_t size) {
    const auto *ptr = static_cast<const std::uint8_t *>(data);
    std::size_t total = 0;
    while (total < size) {
      DWORD written = 0;
      if (!WriteFile(handle_, ptr + total, static_cast<DWORD>(size - total), &written, nullptr) ||
          written == 0)
        return false;
      total += written;
    }
    return true;
  }

  std::wstring pipe_name_;
  HANDLE handle_ = INVALID_HANDLE_VALUE;
  std::thread thread_;
};

// HostServer plus its accept-loop thread.
class RunningHost {
public:
  RunningHost(std::unique_ptr<Backend> backend, std::wstring pipe_name)
      : server_(std::move(backend), std::move(pipe_name)) {}

  bool start() {
    if (!server_.start())
      return false;
    thread_ = std::thread([this] { server_.run(); });
    return true;
  }

  HostServer &server() { return server_; }

  void stop_and_join() {
    server_.stop();
    if (thread_.joinable())
      thread_.join();
  }

  ~RunningHost() { stop_and_join(); }

private:
  HostServer server_;
  std::thread thread_;
};

// ---------------------------------------------------------------------------
// Layer 1: Protocol unit tests
// ---------------------------------------------------------------------------

void test_protocol() {
  // Binding round-trip
  {
    Binding b{100, 2, 3};
    std::vector<std::uint8_t> buf;
    serialize(buf, b);
    auto decoded = deserialize_binding(buf.data(), buf.size());
    require(decoded && *decoded == b, "binding round-trip");
  }

  // Binding trailing byte rejection
  {
    Binding b{100, 2, 3};
    std::vector<std::uint8_t> buf;
    serialize(buf, b);
    buf.push_back(0xFF); // trailing byte
    auto decoded = deserialize_binding(buf.data(), buf.size());
    require(!decoded, "binding trailing byte rejected");
  }

  // BackendStimulus round-trip
  {
    BackendStimulus s;
    s.binding = {42, 1, 1};
    s.stimulus_id = 7;
    s.type = BackendStimulus::Type::Character;
    s.character = 'a';
    s.keysym = 0x61;
    s.modifiers = 0;
    std::vector<std::uint8_t> buf;
    serialize(buf, s);
    auto decoded = deserialize_stimulus(buf.data(), buf.size());
    require(decoded && decoded->binding == s.binding && decoded->stimulus_id == s.stimulus_id &&
                decoded->type == s.type && decoded->character == s.character &&
                decoded->keysym == s.keysym && decoded->modifiers == s.modifiers,
            "stimulus round-trip");
    for (auto fact : {ApplicationInput::None, ApplicationInput::Digit, ApplicationInput::Other}) {
      s.preceding = fact;
      buf.clear();
      serialize(buf, s);
      auto parsed = deserialize_stimulus(buf.data(), buf.size());
      require(parsed && parsed->preceding == fact, "application input round-trip");
      buf.back() = 3;
      require(!deserialize_stimulus(buf.data(), buf.size()), "unknown application input");
      buf.pop_back();
      require(!deserialize_stimulus(buf.data(), buf.size()), "missing application input");
    }
  }

  // Stimulus trailing byte rejection
  {
    BackendStimulus s;
    s.binding = {1, 1, 1};
    s.stimulus_id = 1;
    s.type = BackendStimulus::Type::Character;
    s.character = 'a';
    s.keysym = 0x61;
    s.modifiers = 0;
    std::vector<std::uint8_t> buf;
    serialize(buf, s);
    buf.push_back(0xFF);
    auto decoded = deserialize_stimulus(buf.data(), buf.size());
    require(!decoded, "stimulus trailing byte rejected");
  }

  // BackendBatch round-trip with multiple operations
  {
    BackendBatch batch;
    batch.backend_session_id = 99;
    batch.binding = {10, 1, 1};
    batch.stimulus_id = 5;
    batch.disposition = BackendBatch::Disposition::Consumed;
    batch.context_was_active = true;
    batch.mode = static_cast<std::uint8_t>(InputModeCode::Pinyin);
    batch.operations.push_back({BackendOperation::Type::CommitText, "hello", {}, false});
    batch.operations.push_back({BackendOperation::Type::SetPreedit, "pre", {}, false});
    batch.operations.push_back({BackendOperation::Type::ForwardKey, "Tab", {}, true});
    std::vector<std::uint8_t> buf;
    serialize(buf, batch);
    auto decoded = deserialize_batch(buf.data(), buf.size());
    require(decoded && decoded->backend_session_id == batch.backend_session_id &&
                decoded->binding == batch.binding && decoded->stimulus_id == batch.stimulus_id &&
                decoded->disposition == batch.disposition &&
                decoded->context_was_active == batch.context_was_active &&
                decoded->mode == batch.mode && decoded->operations.size() == 3 &&
                decoded->operations[0].type == BackendOperation::Type::CommitText &&
                decoded->operations[0].text == "hello" &&
                decoded->operations[1].type == BackendOperation::Type::SetPreedit &&
                decoded->operations[1].text == "pre" &&
                decoded->operations[2].type == BackendOperation::Type::ForwardKey &&
                decoded->operations[2].original_key == true,
            "batch round-trip");
  }

  // Batch trailing byte rejection
  {
    BackendBatch batch;
    batch.backend_session_id = 1;
    batch.binding = {1, 1, 1};
    batch.stimulus_id = 1;
    batch.disposition = BackendBatch::Disposition::Forward;
    std::vector<std::uint8_t> buf;
    serialize(buf, batch);
    buf.push_back(0xFF);
    auto decoded = deserialize_batch(buf.data(), buf.size());
    require(!decoded, "batch trailing byte rejected");
  }

  // Batch with a candidate page snapshot
  {
    BackendBatch batch;
    batch.backend_session_id = 1;
    batch.binding = {1, 1, 1};
    batch.stimulus_id = 1;
    batch.disposition = BackendBatch::Disposition::Consumed;
    BackendOperation op;
    op.type = BackendOperation::Type::CandidateSnapshot;
    CandidatePage page;
    page.cursor_index = 1;
    page.layout = CandidateLayout::Horizontal;
    page.has_next = true;
    CandidateEntry a;
    a.label = "1";
    a.text = "a";
    CandidateEntry b;
    b.label = "2";
    b.text = "b";
    b.comment = "cmt";
    b.placeholder = true;
    page.entries = {a, b};
    op.page = page;
    batch.operations.push_back(op);
    std::vector<std::uint8_t> buf;
    serialize(buf, batch);
    auto decoded = deserialize_batch(buf.data(), buf.size());
    require(decoded && decoded->operations.size() == 1 && decoded->operations[0].page &&
                decoded->operations[0].page->entries.size() == 2 &&
                decoded->operations[0].page->entries[0].text == "a" &&
                decoded->operations[0].page->entries[1].placeholder &&
                decoded->operations[0].page->entries[1].comment == "cmt" &&
                decoded->operations[0].page->cursor_index == 1 &&
                decoded->operations[0].page->layout == CandidateLayout::Horizontal &&
                decoded->operations[0].page->has_next,
            "batch with candidate page round-trip");
  }

  // Malformed candidate page: cursor beyond the entry count is fail-closed.
  {
    auto build_with_cursor = [](std::int32_t cursor) {
      CandidatePage page;
      CandidateEntry entry;
      entry.label = "1";
      entry.text = "x";
      page.entries = {entry};
      page.cursor_index = cursor;
      BackendOperation op;
      op.type = BackendOperation::Type::CandidateSnapshot;
      op.page = page;
      BackendBatch batch;
      batch.backend_session_id = 1;
      batch.binding = {1, 1, 1};
      batch.stimulus_id = 1;
      batch.disposition = BackendBatch::Disposition::Consumed;
      batch.context_was_active = false;
      batch.mode = 0; // current v11 activity/mode byte supplied by serialize()
      batch.operations.push_back(op);
      std::vector<std::uint8_t> buf;
      serialize(buf, batch);
      return buf;
    };
    const auto bad = build_with_cursor(5);
    auto decoded = deserialize_batch(bad.data(), bad.size());
    require(!decoded, "candidate page cursor-out-of-range fail-closed");
    const auto control = build_with_cursor(0);
    auto control_decoded = deserialize_batch(control.data(), control.size());
    require(control_decoded && control_decoded->operations.size() == 1 &&
                control_decoded->operations[0].page &&
                control_decoded->operations[0].page->cursor_index == 0,
            "passing control: identical page with valid cursor decodes");
  }

  // Stage 5 closure: the displayed preedit's fcitx::Text contract and the panel
  // rows round-trip exactly; an absent projection stays absent.
  {
    BackendBatch batch;
    batch.backend_session_id = 1;
    batch.binding = {1, 1, 1};
    batch.stimulus_id = 1;
    batch.disposition = BackendBatch::Disposition::Consumed;
    BackendOperation styled{BackendOperation::Type::SetPreedit, "\xE4\xBD\xA0hao"};
    styled.preedit = FormattedPreedit{
        {{3, text_format::highlight | text_format::underline}, {3, text_format::underline}}, 3};
    batch.operations.push_back(styled);
    batch.operations.push_back({BackendOperation::Type::SetPreedit, "plain", {}, false});
    BackendOperation panel;
    panel.type = BackendOperation::Type::CandidateSnapshot;
    CandidatePage page;
    page.aux_up = "[Stroke Filtering]h";
    page.panel_preedit = "ni hao";
    page.aux_down = "down";
    panel.page = page;
    batch.operations.push_back(panel);
    std::vector<std::uint8_t> buf;
    serialize(buf, batch);
    auto decoded = deserialize_batch(buf.data(), buf.size());
    require(decoded && decoded->operations.size() == 3, "preedit/panel batch decoded");
    const auto &p0 = decoded->operations[0];
    require(p0.preedit && p0.preedit->cursor == 3 && p0.preedit->segments.size() == 2 &&
                p0.preedit->segments[0].bytes == 3 &&
                p0.preedit->segments[0].format ==
                    (text_format::highlight | text_format::underline) &&
                p0.preedit->segments[1].bytes == 3 &&
                p0.preedit->segments[1].format == text_format::underline,
            "preedit segments/format/cursor round-trip");
    require(!decoded->operations[1].preedit, "absent preedit projection stays absent");
    const auto &p2 = decoded->operations[2];
    require(p2.page && p2.page->aux_up == "[Stroke Filtering]h" &&
                p2.page->panel_preedit == "ni hao" && p2.page->aux_down == "down" &&
                p2.page->entries.empty(),
            "panel rows round-trip");
  }

  // Preedit projection that does not tile its text, or whose cursor is past
  // it, or that carries unknown format bits, is fail-closed.
  {
    const auto encode = [](const FormattedPreedit &format, const std::string &text) {
      BackendBatch batch;
      batch.backend_session_id = 1;
      batch.binding = {1, 1, 1};
      batch.stimulus_id = 1;
      batch.disposition = BackendBatch::Disposition::Consumed;
      BackendOperation op{BackendOperation::Type::SetPreedit, text};
      op.preedit = format;
      batch.operations.push_back(op);
      std::vector<std::uint8_t> buf;
      serialize(buf, batch);
      return buf;
    };
    auto short_tiling = encode(FormattedPreedit{{{2, 0}}, -1}, "abc");
    require(!deserialize_batch(short_tiling.data(), short_tiling.size()),
            "preedit segments not tiling the text fail-closed");
    auto past_end = encode(FormattedPreedit{{{3, 0}}, 4}, "abc");
    require(!deserialize_batch(past_end.data(), past_end.size()),
            "preedit cursor past the text fail-closed");
    auto bad_flags = encode(FormattedPreedit{{{3, 1u << 12}}, -1}, "abc");
    require(!deserialize_batch(bad_flags.data(), bad_flags.size()),
            "preedit unknown format bits fail-closed");
  }

  // Key stimulus carrying a candidate index is fail-closed.
  {
    BackendStimulus s;
    s.binding = {1, 1, 1};
    s.stimulus_id = 1;
    s.type = BackendStimulus::Type::Character;
    s.character = 'a';
    s.keysym = 0x61;
    s.candidate_index = 3; // illegal for a key stimulus
    std::vector<std::uint8_t> buf;
    serialize(buf, s);
    auto decoded = deserialize_stimulus(buf.data(), buf.size());
    require(!decoded, "key stimulus with candidate index fail-closed");
  }

  // Bool round-trip
  {
    std::vector<std::uint8_t> buf_true, buf_false;
    serialize(buf_true, true);
    serialize(buf_false, false);
    auto t = deserialize_bool(buf_true.data(), buf_true.size());
    auto f = deserialize_bool(buf_false.data(), buf_false.size());
    require(t && *t == true && f && *f == false, "bool round-trip");
  }

  // Bool trailing byte rejection
  {
    std::vector<std::uint8_t> buf;
    serialize(buf, true);
    buf.push_back(0xFF);
    auto decoded = deserialize_bool(buf.data(), buf.size());
    require(!decoded, "bool trailing byte rejected");
  }

  // u64 round-trip
  {
    std::vector<std::uint8_t> buf;
    serialize(buf, std::uint64_t{0xDEADBEEFCAFE1234ULL});
    auto v = deserialize_u64(buf.data(), buf.size());
    require(v && *v == 0xDEADBEEFCAFE1234ULL, "u64 round-trip");
  }

  // u64 trailing byte rejection
  {
    std::vector<std::uint8_t> buf;
    serialize(buf, std::uint64_t{42});
    buf.push_back(0xFF);
    auto decoded = deserialize_u64(buf.data(), buf.size());
    require(!decoded, "u64 trailing byte rejected");
  }

  // Framing round-trip
  {
    std::vector<std::uint8_t> payload = {1, 2, 3, 4, 5};
    auto frame = frame_message(MessageType::SendRequest, payload);
    require(frame.size() == header_size + payload.size(), "frame size");
    auto parsed = parse_header(frame.data(), frame.size());
    require(parsed && parsed->type == MessageType::SendRequest && parsed->payload == payload,
            "frame parse");
  }

  // Bound enforcement: oversized payload in header
  {
    std::vector<std::uint8_t> frame(header_size);
    std::uint32_t huge = static_cast<std::uint32_t>(max_message_payload + 1);
    std::memcpy(frame.data(), &huge, 4);
    frame[4] = static_cast<std::uint8_t>(MessageType::SendRequest);
    auto parsed = parse_header(frame.data(), frame.size());
    require(!parsed, "oversized payload rejected");
  }

  // Bound enforcement: invalid message type
  {
    std::vector<std::uint8_t> frame(header_size);
    std::uint32_t zero = 0;
    std::memcpy(frame.data(), &zero, 4);
    frame[4] = 0xFF;
    auto parsed = parse_header(frame.data(), frame.size());
    require(!parsed, "invalid message type rejected");
  }

  // Bound enforcement: incomplete frame (header says more payload than available)
  {
    std::vector<std::uint8_t> frame(header_size + 2);
    std::uint32_t len = 100;
    std::memcpy(frame.data(), &len, 4);
    frame[4] = static_cast<std::uint8_t>(MessageType::SendRequest);
    auto parsed = parse_header(frame.data(), frame.size());
    require(!parsed, "incomplete frame rejected");
  }

  // Type-specific frame bound: the QuickPhrase messages that carry a whole set are
  // admitted past the general bound up to max_quick_phrase_frame_payload; every other
  // message, including the TIP keystroke path, keeps max_message_payload. Acceptance
  // needs the complete frame, rejection is decided from the 5-byte header alone.
  {
    const auto parses = [](MessageType type, std::size_t length) {
      std::vector<std::uint8_t> frame(header_size + length, 0);
      const auto wire_length = static_cast<std::uint32_t>(length);
      std::memcpy(frame.data(), &wire_length, 4);
      frame[4] = static_cast<std::uint8_t>(type);
      return parse_header(frame.data(), frame.size()).has_value();
    };
    require(parses(MessageType::SendRequest, max_message_payload),
            "a full-bound TIP frame parses");
    require(!parses(MessageType::SendRequest, max_message_payload + 1),
            "a TIP frame over the general bound is rejected");
    require(!parses(MessageType::SettingsListQuickPhraseSetsResponse,
                    max_message_payload + 1),
            "the set-list reply keeps the general bound");
    require(parses(MessageType::SettingsSaveQuickPhraseSetRequest,
                   max_message_payload + 1),
            "a whole-set save request past the general bound parses");
    require(parses(MessageType::SettingsReadQuickPhraseSetResponse,
                   max_quick_phrase_frame_payload),
            "a whole-set read reply at its type-specific bound parses");
    require(parses(MessageType::SettingsSaveQuickPhraseSetResponse,
                   max_quick_phrase_frame_payload),
            "a whole-set save reply at its type-specific bound parses");
    require(parses(MessageType::SettingsRestoreQuickPhraseSetResponse,
                   max_quick_phrase_frame_payload),
            "a whole-set restore reply at its type-specific bound parses");
    require(!parses(MessageType::SettingsReadQuickPhraseSetResponse,
                    max_quick_phrase_frame_payload + 1),
            "a whole-set read reply over its type-specific bound is rejected");
    require(!parses(MessageType::SettingsSaveQuickPhraseSetRequest,
                    max_quick_phrase_frame_payload + 1),
            "a whole-set save request over its type-specific bound is rejected");
    require(!parses(MessageType::SettingsSaveQuickPhraseSetResponse,
                    max_quick_phrase_frame_payload + 1),
            "a whole-set save reply over its type-specific bound is rejected");
    require(!parses(MessageType::SettingsRestoreQuickPhraseSetResponse,
                    max_quick_phrase_frame_payload + 1),
            "a whole-set restore reply over its type-specific bound is rejected");
  }

  // Truncated message
  {
    auto decoded = deserialize_binding(nullptr, 0);
    require(!decoded, "empty binding rejected");
  }
  {
    std::vector<std::uint8_t> buf(10, 0);
    auto decoded = deserialize_stimulus(buf.data(), buf.size());
    require(!decoded, "truncated stimulus rejected");
  }

  // Oversized string in deserialization
  {
    std::vector<std::uint8_t> buf;
    detail::write_u32(buf, static_cast<std::uint32_t>(max_string_length + 1));
    buf.insert(buf.end(), 100, 'x');
    detail::Reader r{buf.data(), buf.size()};
    auto s = r.read_string();
    require(!s, "oversized string rejected");
  }

  // Invalid enum value in stimulus: rebuild the payload with an out-of-range
  // type byte. Constructed field by field with the same writers as the
  // serializer, because the wire format is UNFROZEN and a hard-coded byte
  // offset silently stops testing the type field when a field is added.
  {
    std::vector<std::uint8_t> buf;
    detail::write_binding(buf, Binding{1, 1, 1});
    detail::write_u64(buf, 1);
    detail::write_u8(buf, 0xFF); // invalid BackendStimulus::Type
    detail::write_u8(buf, static_cast<std::uint8_t>('a'));
    detail::write_u32(buf, 0x61);
    detail::write_u32(buf, 0);
    auto decoded = deserialize_stimulus(buf.data(), buf.size());
    require(!decoded, "invalid stimulus type rejected");
  }

  // Settings schema/value trees are opaque transport data derived at runtime
  // from Fcitx; nested values and property maps round-trip without a second schema.
  {
    SettingsSnapshot snapshot;
    snapshot.values.entries.emplace("PageSize", SettingsValue::string("7"));
    auto nested = SettingsValue::object();
    nested.entries.emplace("Fuzzy", SettingsValue::string("True"));
    snapshot.values.entries.emplace("Nested", std::move(nested));
    SettingsConfigType type;
    type.name = "PinyinEngineConfig";
    SettingsOptionDescription option;
    option.name = "PageSize";
    option.type = "Integer";
    option.description = "Candidates per page";
    option.default_value = SettingsValue::string("5");
    option.properties.entries.emplace("Min", SettingsValue::string("3"));
    type.options.push_back(std::move(option));
    snapshot.types.push_back(std::move(type));
    std::vector<std::uint8_t> payload;
    require(settings_detail::write_snapshot(payload, snapshot), "settings snapshot serializes");
    detail::Reader reader{payload.data(), payload.size()};
    SettingsSnapshot decoded;
    require(settings_detail::read_snapshot(reader, decoded) && reader.at_end() &&
                decoded.values == snapshot.values && decoded.types.size() == 1 &&
                decoded.types[0].name == "PinyinEngineConfig" &&
                decoded.types[0].options.size() == 1 &&
                decoded.types[0].options[0].properties.entries.at("Min").scalar == "3",
            "settings snapshot values/schema/properties round-trip");
  }

  // Duplicate map keys are malformed, not last-writer-wins.
  {
    std::vector<std::uint8_t> payload;
    detail::write_u8(payload, 1); // map
    detail::write_u32(payload, 2);
    detail::write_string(payload, "PageSize");
    detail::write_u8(payload, 0);
    detail::write_string(payload, "7");
    detail::write_string(payload, "PageSize");
    detail::write_u8(payload, 0);
    detail::write_string(payload, "9");
    detail::Reader reader{payload.data(), payload.size()};
    std::size_t nodes = 0;
    require(!settings_detail::read_value(reader, 0, nodes),
            "duplicate settings keys fail-closed");
  }

  // Additive settings message types are framed under the current version without changing
  // the TIP handshake, and they carry their own version so a settings client can move
  // independently of a TIP client.
  {
    const auto frame = frame_message(MessageType::SettingsHelloRequest,
                                     serialize_settings_hello(protocol_version,
                                                              settings_api_version));
    auto parsed = parse_header(frame.data(), frame.size());
    require(parsed && parsed->type == MessageType::SettingsHelloRequest,
            "settings capability frame is accepted by the current parser");
    require(settings_api_version >= 1 && settings_api_version != protocol_version,
            "settings messages carry their own version, not the TIP protocol's");
  }

  {
    const std::string revision(custom_phrase_revision_length, 'a');
    const std::vector<CustomPhraseRow> rows{
        {"ni", 2147483647, "Line 1\n\"line 2\"", false},
        {"ni", 2147483647, "Line 1\n\"line 2\"", false},
        {"ni", 101, "same key", true},
    };
    std::vector<std::uint8_t> payload;
    require(settings_detail::write_string(payload, revision), "phrase request writes revision");
    require(settings_detail::write_custom_phrase_rows(payload, rows), "phrase request fits payload");
    const auto request = deserialize_custom_phrase_save(payload.data(), payload.size());
    require(request && request->revision == revision && request->rows == rows,
            "structured rows, disabled state, high order and duplicates round-trip");
    const auto frame = frame_message(MessageType::SettingsSaveCustomPhrasesResponse, payload);
    const auto decoded_frame = parse_header(frame.data(), frame.size());
    require(decoded_frame && decoded_frame->type == MessageType::SettingsSaveCustomPhrasesResponse,
            "final phrase message is accepted by frame parser");

    payload.back() = 2;
    require(!deserialize_custom_phrase_save(payload.data(), payload.size()), "invalid enabled flag rejected");
    payload.back() = 1;
    payload.push_back(0);
    require(!deserialize_custom_phrase_save(payload.data(), payload.size()), "trailing payload rejected");

    std::vector<std::uint8_t> oversized(max_settings_payload + 1);
    require(!deserialize_custom_phrase_save(oversized.data(), oversized.size()), "over-bound payload rejected");
    auto reply = serialize_settings_status(SettingsStatus::Ok, {});
    require(!write_custom_phrase_snapshot(reply, {revision, std::vector<CustomPhraseRow>(max_custom_phrase_rows + 1), false}),
            "too many reply rows rejected");

    auto conflict = serialize_settings_status(SettingsStatus::Conflict, "Changed");
    detail::Reader phrase_reader{conflict.data(), conflict.size()};
    detail::Reader settings_reader{conflict.data(), conflict.size()};
    const auto prefix = deserialize_settings_status(phrase_reader, true);
    require(prefix && prefix->status == SettingsStatus::Conflict, "phrase decoder accepts Conflict");
    require(!deserialize_settings_status(settings_reader), "old settings replies still reject Conflict");
    std::cout << "Custom phrase protocol: 10 checks passed\n";
  }

  // The page's presentation half (the popup font) round-trips with the page it is drawn
  // on, and a size outside any usable range is rejected rather than clamped.
  {
    CandidatePage page;
    page.layout = CandidateLayout::Horizontal;
    page.font.family = "Microsoft YaHei UI";
    page.font.size_pt = 11;
    page.entries.push_back(CandidateEntry{"1", "\u4f60", "(ni)", false});
    std::vector<std::uint8_t> payload;
    serialize(payload, page);
    detail::Reader reader{payload.data(), payload.size()};
    const auto decoded = deserialize_page(reader);
    require(decoded && reader.at_end(), "the page with a font parses back");
    require(decoded->font.family == page.font.family && decoded->font.size_pt == 11,
            "the popup font survives the wire unchanged");

    std::vector<std::uint8_t> broken;
    serialize(broken, page);
    // Rewrite the size field. It is not the last field on the wire any more, so the offset
    // is derived from the fields that follow it (arrangement + four page numbers) instead of
    // being "the last four bytes" — which would now corrupt a page number and quietly stop
    // testing the size at all.
    const std::size_t trailing = 1 + 4 * sizeof(std::uint32_t);
    const std::size_t size_offset = broken.size() - trailing - sizeof(std::uint32_t);
    const std::uint32_t absurd = 401;
    for (std::size_t i = 0; i < 4; ++i)
      broken[size_offset + i] = static_cast<std::uint8_t>(absurd >> (i * 8));
    detail::Reader bad{broken.data(), broken.size()};
    require(!deserialize_page(bad), "an implausible font size fails closed");

    // A page that carries no font — the shape Mock and every pre-existing test use —
    // still parses, and the popup is what supplies the default.
    CandidatePage plain{};
    plain.entries.push_back(CandidateEntry{"1", "\u4f60", "", false});
    std::vector<std::uint8_t> plain_payload;
    serialize(plain_payload, plain);
    detail::Reader plain_reader{plain_payload.data(), plain_payload.size()};
    const auto plain_decoded = deserialize_page(plain_reader);
    require(plain_decoded && plain_decoded->font.family.empty() &&
                plain_decoded->font.size_pt == 0,
            "a page without a font keeps the empty projection");
  }

  // A scroll window carries the engine's paging facts, and the reader refuses a window that
  // does not describe its own entries: a mis-addressed page would select a candidate the
  // user never saw.
  {
    CandidatePage page;
    page.layout = CandidateLayout::Horizontal;
    page.arrangement = CandidateArrangement::Scroll;
    page.page_size = 5;
    page.window_first_page = 1;
    page.current_page = 2;
    page.total_pages = 9;
    page.has_prev = true;
    page.has_next = true;
    for (int index = 0; index < 15; ++index)
      page.entries.push_back(
          CandidateEntry{std::to_string(index + 1), "\u4f60", "", false});
    std::vector<std::uint8_t> payload;
    serialize(payload, page);
    detail::Reader reader{payload.data(), payload.size()};
    const auto decoded = deserialize_page(reader);
    require(decoded && reader.at_end(), "the scroll window parses back");
    require(decoded->arrangement == CandidateArrangement::Scroll &&
                decoded->page_size == 5 && decoded->current_page == 2 &&
                decoded->window_first_page == 1 && decoded->total_pages == 9,
            "the paging facts survive the wire unchanged");
    require(decoded->global_index_of(0) == 5 && decoded->current_row() == 1,
            "the window addresses its entries by the engine's global index");

    const auto rejected = [&](const std::function<void(CandidatePage &)> &mutate,
                              const char *reason) {
      CandidatePage copy = page;
      mutate(copy);
      std::vector<std::uint8_t> bytes;
      serialize(bytes, copy);
      detail::Reader r{bytes.data(), bytes.size()};
      require(!deserialize_page(r), reason);
    };
    // Each case breaks exactly one relation, and nothing else, so a failure names the rule it
    // is testing rather than a neighbour it disturbed on the way.
    rejected([](CandidatePage &p) { p.page_size = 0; },
             "a scroll window without a page size is rejected");
    rejected([](CandidatePage &p) { p.current_page = p.total_pages; },
             "a current page at the end of the list is rejected");
    rejected([](CandidatePage &p) { p.current_page = 40; },
             "a current page far past the end is rejected");
    rejected([](CandidatePage &p) { p.window_first_page = 5; },
             "a window that starts after the current page is rejected");
    rejected(
        [](CandidatePage &p) {
          p.entries.resize(3); // page 1 only: the payload stops before the engine's page
        },
        "a window whose entries stop before the current page is rejected");
    rejected(
        [](CandidatePage &p) {
          p.window_first_page = 7;
          p.current_page = 8; // two pages left, so ten entries at most
          p.entries.resize(15);
        },
        "a window with more entries than its pages can address is rejected");
    rejected(
        [](CandidatePage &p) {
          // The page shape with one scrolling field and nothing else changed: page_size stays
          // 0, so the only rule this can break is "the ordinary page carries none of these".
          p.arrangement = CandidateArrangement::Page;
          p.page_size = 0;
          p.current_page = 0;
          p.window_first_page = 0;
          p.total_pages = 3;
        },
        "a plain page that carries paging facts is rejected");
    rejected(
        [](CandidatePage &p) {
          p.arrangement = CandidateArrangement::Page;
          p.page_size = 0;
          p.current_page = 0;
          p.window_first_page = 0;
          p.total_pages = 0;
          p.page_size = 5; // the page shape may not carry a page size either
        },
        "a plain page that carries a page size is rejected");

    // A short last page is legal: the window ends where the candidates do, and the current
    // page is still inside what the payload covers.
    {
      CandidatePage last = page;
      last.total_pages = 3;
      last.window_first_page = 2;
      last.current_page = 2;
      last.entries.resize(2);
      std::vector<std::uint8_t> bytes;
      serialize(bytes, last);
      detail::Reader r{bytes.data(), bytes.size()};
      const auto decoded_last = deserialize_page(r);
      require(decoded_last && r.at_end(), "a short last page parses back");
      require(decoded_last->current_row() == 0 && decoded_last->entries.size() == 2,
              "the short last page is the window's only row");
      require(decoded_last->global_index_of(1) == 11,
              "its entries are still addressed from the engine's first page of the window");
    }
  }

  // A cursor step is a candidate action too: it carries no index of its own (the engine owns
  // the cursor), and the type byte is accepted up to the last type this build defines — an
  // unknown one still has to fail rather than be guessed at.
  {
    BackendStimulus stimulus;
    stimulus.binding = Binding{7, 8, 9};
    stimulus.stimulus_id = 11;
    stimulus.type = BackendStimulus::Type::CursorNext;
    std::vector<std::uint8_t> payload;
    serialize(payload, stimulus);
    const auto decoded = deserialize_stimulus(payload.data(), payload.size());
    require(decoded && decoded->type == BackendStimulus::Type::CursorNext,
            "a cursor step round-trips");

    stimulus.type = BackendStimulus::Type::CursorPrev;
    payload.clear();
    serialize(payload, stimulus);
    const auto decoded_prev = deserialize_stimulus(payload.data(), payload.size());
    require(decoded_prev && decoded_prev->type == BackendStimulus::Type::CursorPrev,
            "and so does the other direction");

    // One past the last defined type is still refused, so the version bump did not widen the
    // surface to anything a newer build might add.
    auto unknown = stimulus;
    unknown.type = static_cast<BackendStimulus::Type>(
        static_cast<std::uint8_t>(BackendStimulus::Type::CursorNext) + 1);
    payload.clear();
    serialize(payload, unknown);
    require(!deserialize_stimulus(payload.data(), payload.size()),
            "a type this build does not define is rejected");
  }

  // The global selection stimulus: it is a candidate action like any other on the wire,
  // and its index is bounded as a list index rather than a page slot.
  {
    BackendStimulus stimulus;
    stimulus.binding = Binding{7, 8, 9};
    stimulus.stimulus_id = 12;
    stimulus.type = BackendStimulus::Type::SelectCandidateGlobal;
    stimulus.candidate_index = 137;
    std::vector<std::uint8_t> payload;
    serialize(payload, stimulus);
    const auto decoded = deserialize_stimulus(payload.data(), payload.size());
    require(decoded && decoded->type == BackendStimulus::Type::SelectCandidateGlobal &&
                decoded->candidate_index == 137,
            "a global selection round-trips");

    for (const std::int32_t bad : {-1, 100001}) {
      auto broken = stimulus;
      broken.candidate_index = bad;
      std::vector<std::uint8_t> bytes;
      serialize(bytes, broken);
      require(!deserialize_stimulus(bytes.data(), bytes.size()),
              "an out-of-range global index is rejected");
    }
    // The presentation's row capacity rides the same stimulus, and only inside its own
    // range: it is a count of rows the popup can draw, never a command to the engine.
    {
      auto with_rows = stimulus;
      with_rows.window_rows = 3;
      std::vector<std::uint8_t> bytes;
      serialize(bytes, with_rows);
      const auto decoded_rows = deserialize_stimulus(bytes.data(), bytes.size());
      require(decoded_rows && decoded_rows->window_rows == 3,
              "the row capacity round-trips with the stimulus");
      for (const std::int32_t bad : {-1, 6}) {
        auto broken = stimulus;
        broken.window_rows = bad;
        std::vector<std::uint8_t> bad_bytes;
        serialize(bad_bytes, broken);
        require(!deserialize_stimulus(bad_bytes.data(), bad_bytes.size()),
                "a row capacity outside 0..5 is rejected");
      }
    }

    // A key stimulus still carries no index at all.
    auto key = stimulus;
    key.type = BackendStimulus::Type::Character;
    key.candidate_index = 5;
    std::vector<std::uint8_t> bytes;
    serialize(bytes, key);
    require(!deserialize_stimulus(bytes.data(), bytes.size()),
            "a character stimulus that names a candidate is rejected");
  }

  std::cout << "PASS protocol serialization, bounds, trailing bytes, and malformed input\n";
}

// ---------------------------------------------------------------------------
// Layer 2: Loopback pipe test with CallbackBackend
// ---------------------------------------------------------------------------

class CallbackBackend final : public Backend {
public:
  BackendBatch next;
  std::uint64_t sid = 42;
  std::atomic<int> bind_count{0};
  std::atomic<int> unbind_count{0};

  bool bind(Binding) override {
    bind_count++;
    return true;
  }
  bool reset(Binding) override { return true; }
  void unbind(Binding) override { unbind_count++; }
  bool healthy() const override { return true; }
  std::uint64_t session_id() const override { return sid; }
  BackendBatch send(const BackendStimulus &input) override {
    auto batch = next;
    batch.backend_session_id = sid;
    batch.binding = input.binding;
    batch.stimulus_id = input.stimulus_id;
    return batch;
  }
};

void run_loopback_server(PipeServer &server, CallbackBackend &backend, std::atomic<bool> &done) {
  // Accept one client, then wait for Hello.
  if (!server.wait_for_client(std::chrono::milliseconds(10000))) {
    done = true;
    return;
  }
  auto hello = server.recv_frame(std::chrono::milliseconds(10000));
  if (!hello || hello->type != MessageType::HelloRequest) {
    done = true;
    return;
  }
  // Respond with Hello.
  WireFrame hello_resp;
  hello_resp.type = MessageType::HelloResponse;
  detail::write_u64(hello_resp.payload, kTestIncarnation);
  detail::write_u32(hello_resp.payload, protocol_version);
  detail::write_u64(hello_resp.payload, backend.session_id());
  if (!server.send_frame(hello_resp)) {
    done = true;
    return;
  }

  while (done.load() == false && server.client_connected()) {
    auto frame = server.recv_frame(std::chrono::milliseconds(0)); // block indefinitely
    if (!frame)
      break;
    WireFrame response;
    switch (frame->type) {
    case MessageType::BindRequest: {
      auto binding = deserialize_binding(frame->payload.data(), frame->payload.size());
      response.type = MessageType::BindResponse;
      std::uint8_t mode = 0;
      const bool accepted = binding && backend.bind_with_mode(*binding, mode);
      serialize(response.payload, BindReply{accepted, mode});
      break;
    }
    case MessageType::ResetRequest: {
      auto binding = deserialize_binding(frame->payload.data(), frame->payload.size());
      response.type = MessageType::ResetResponse;
      serialize(response.payload, binding ? backend.reset(*binding) : false);
      break;
    }
    case MessageType::UnbindRequest: {
      auto binding = deserialize_binding(frame->payload.data(), frame->payload.size());
      if (binding)
        backend.unbind(*binding);
      response.type = MessageType::UnbindResponse;
      break;
    }
    case MessageType::SendRequest: {
      auto stimulus = deserialize_stimulus(frame->payload.data(), frame->payload.size());
      response.type = MessageType::SendResponse;
      if (stimulus) {
        auto batch = backend.send(*stimulus);
        serialize(response.payload, batch);
      } else {
        BackendBatch rejected;
        rejected.disposition = BackendBatch::Disposition::Reject;
        serialize(response.payload, rejected);
      }
      break;
    }
    default:
      done = true;
      return;
    }
    // Stage 4B: every response payload carries the responding incarnation.
    response.payload = envelop_response(kTestIncarnation, response.payload);
    if (!server.send_frame(response))
      break;
  }
  done = true;
}

KeyAction physical(char character) {
  return translate_key(static_cast<unsigned char>(character), false, false, false, character);
}

// ---------------------------------------------------------------------------
// Layer 1b: the settings endpoint name
// ---------------------------------------------------------------------------
//
// Exercise the product's conversion between a logical pipe name and its
// Win32 device path, including preservation of the Host identity.
void test_pipe_endpoint() {
  const std::wstring device(fusion::ipc::pipe_device_path_prefix);
  require(device == L"\\\\.\\pipe\\", "device path prefix is the Win32 pipe path");

  // 1. Default startup keeps the product identity and round-trips exactly to the
  //    endpoint compute_pipe_name() creates for the Host.
  {
    const std::wstring production = fusion::ipc::compute_pipe_name();
    require(!production.empty(), "compute_pipe_name() yields an endpoint");
    require(production.rfind(device, 0) == 0, "compute_pipe_name() returns a device path");
    const std::wstring logical = fusion::ipc::logical_pipe_name(production);
    require(!logical.empty(), "the production endpoint converts to a logical name");
    require(logical == production.substr(device.size()),
            "the default conversion removes the device path only");
    require(logical.rfind(L"FusionHost-v1-", 0) == 0,
            "the default conversion retains the product pipe identity");
    require(device + logical == production,
            "re-adding the device path reaches the Host endpoint exactly");
  }

  // 2. An explicit endpoint keeps its complete name, whichever accepted form the
  //    caller used (the isolated runner passes the device path).
  {
    const std::wstring isolated = L"fusion-selftest-8f2c";
    require(fusion::ipc::logical_pipe_name(device + isolated) == isolated,
            "an explicit device-path endpoint keeps its complete name");
    require(fusion::ipc::logical_pipe_name(isolated) == isolated,
            "an explicit logical endpoint keeps its complete name");
    const std::wstring production_shaped = L"FusionHost-v1-S-1-5-21-1-1";
    require(fusion::ipc::logical_pipe_name(device + production_shaped) == production_shaped,
            "an explicit production-shaped endpoint keeps the product identity");
  }

  // 3. Empty and malformed endpoints are rejected, never rewritten into another
  //    endpoint. The caller fails closed on the empty result.
  {
    require(fusion::ipc::logical_pipe_name(L"").empty(), "an empty endpoint is rejected");
    require(fusion::ipc::logical_pipe_name(device).empty(),
            "a bare device path with no name is rejected");
    require(fusion::ipc::logical_pipe_name(L"   ").empty(), "a whitespace endpoint is rejected");
    require(fusion::ipc::logical_pipe_name(device + L"   ").empty(),
            "a whitespace-only name after the device path is rejected");
    require(fusion::ipc::logical_pipe_name(L"fusion\\nested").empty(),
            "a nested path is rejected");
    require(fusion::ipc::logical_pipe_name(L"fusion:bad").empty(),
            "a name Win32 rejects is rejected");
    require(fusion::ipc::logical_pipe_name(L"fusion\nbad").empty(),
            "a control character is rejected");
    require(fusion::ipc::logical_pipe_name(L"\\\\?\\pipe\\fusion").empty(),
            "an unsupported device path form is rejected");
  }

  // 4. The integration mode's production-endpoint guard, checked here without a
  //    Host so the guard itself can never be the thing that reaches the live pipe.
  //    Both spellings of the live endpoint are recognised; a production-*shaped*
  //    name that is not this user's endpoint is not mistaken for it.
  {
    const std::wstring production = fusion::ipc::compute_pipe_name();
    const std::wstring logical = fusion::ipc::logical_pipe_name(production);
    require(!logical.empty(), "the production endpoint has a logical name");
    require(is_production_endpoint(production),
            "the full-path production endpoint is recognised");
    require(is_production_endpoint(logical), "the logical production endpoint is recognised");
    require(is_production_endpoint(L"\\\\.\\pipe\\" + logical),
            "the full path of the logical production name is recognised");
    require(!is_production_endpoint(L"fusion-selftest-8f2c"),
            "an isolated endpoint is not the production endpoint");
    require(!is_production_endpoint(L"FusionHost-v1-S-1-5-21-1-1"),
            "a production-shaped name for another user is not this endpoint");
    require(!is_production_endpoint(L""), "an empty endpoint is not the production endpoint");
    require(wide_from_utf8("fusion-selftest-8f2c") == L"fusion-selftest-8f2c",
            "a UTF-8 endpoint converts to the same logical name");
    require(wide_from_utf8("\xff\xfe").empty(), "invalid UTF-8 is rejected");
  }
}

// What the diagnostic reports when establishment fails after the transport is up.
//
// Both cases below used to be indistinguishable: the read path cancels the pending
// I/O and closes its event before returning, so a caller that asked GetLastError()
// reported the cleanup's ERROR_OPERATION_ABORTED (995) instead of the deadline or the
// broken pipe. These assert the code the failing call actually produced.
void test_connect_failure_codes() {
  // 1. A server that accepts, reads the Hello and never answers: the reply read hits
  //    its deadline, and the deadline has one documented code.
  {
    const std::wstring pipe_name = L"\\\\.\\pipe\\FusionHost-ipc-test-hello-timeout";
    PipeServer server(pipe_name);
    require(server.create(), "the unanswered-handshake server could not be created");

    std::atomic<bool> release{false};
    std::thread serving([&] {
      if (server.wait_for_client(std::chrono::milliseconds(5000))) {
        server.recv_frame(std::chrono::milliseconds(2000));
      }
      while (!release.load())
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
      server.disconnect_client();
    });

    IpcBackend client(pipe_name);
    const auto started = std::chrono::steady_clock::now();
    const bool connected = client.connect(std::chrono::milliseconds(300));
    const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now() - started);
    const auto failure = client.last_connect_failure();
    std::printf("[hello timeout] connected=%d stage=%s win32=%lu identity=%s elapsed=%lldms\n",
                connected ? 1 : 0, connect_stage_name(failure.stage), failure.win32_error,
                identity_failure_name(failure.identity), static_cast<long long>(elapsed.count()));

    require(!connected, "a handshake the server never answers was reported as connected");
    require(failure.stage == ConnectStage::HelloRead,
            "the unanswered handshake did not stop at the reply read");
    require(failure.identity == IdentityFailure::None,
            "the unanswered handshake reported an identity failure");
    require(failure.win32_error == transport_timeout_error,
            "the deadline was not reported as the documented transport timeout code");
    require(failure.win32_error != ERROR_OPERATION_ABORTED,
            "the deadline was reported as the cancellation code (995)");
    require(elapsed >= std::chrono::milliseconds(250),
            "the reply read returned before its deadline");

    release = true;
    serving.join();
  }

  // 2. A server that answers with two bytes of a five-byte header and closes: the
  //    client is mid-read, and the code is the broken pipe the read produced.
  {
    const std::wstring pipe_name = L"\\\\.\\pipe\\FusionHost-ipc-test-hello-truncated";
    TinyBufferPipeServer server(pipe_name);
    require(server.create(), "the truncated-reply server could not be created");
    server.serve([&](TinyBufferPipeServer &s) { s.answer_hello_then_close_mid_reply(2); });

    IpcBackend client(pipe_name);
    const bool connected = client.connect(std::chrono::milliseconds(3000));
    const auto failure = client.last_connect_failure();
    std::printf("[truncated reply] connected=%d stage=%s win32=%lu\n", connected ? 1 : 0,
                connect_stage_name(failure.stage), failure.win32_error);

    require(!connected, "a truncated reply was accepted as a handshake");
    require(failure.stage == ConnectStage::HelloRead,
            "the truncated reply did not stop at the reply read");
    // Observed on this machine, not assumed: the server drops the connection with
    // DisconnectNamedPipe, so the client's pending read completes with
    // ERROR_PIPE_NOT_CONNECTED (233). A client-side close surfaces as
    // ERROR_BROKEN_PIPE (109) instead; what matters is that the code is the read's,
    // not the cancellation's.
    require(failure.win32_error == ERROR_PIPE_NOT_CONNECTED,
            "the mid-read close was not reported with the read's own code");
  }
}

// The data pipe's grant, read back from the object the Host would create, and the
// AppContainer decision that depends on it.
//
// The DACL is asserted from the created object rather than from the descriptor that was
// passed in: what Windows stored is what the access check uses.
namespace {

PSID sid_from_text(const wchar_t *text) {
  PSID sid = nullptr;
  require(ConvertStringSidToSidW(text, &sid) != FALSE, "the test SID could not be created");
  return sid;
}

std::wstring own_user_sid_text() {
  HANDLE token = nullptr;
  require(OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token) != FALSE,
          "this process's token could not be opened");
  DWORD length = 0;
  GetTokenInformation(token, TokenUser, nullptr, 0, &length);
  require(length > 0, "this process's token user could not be measured");
  std::vector<std::uint8_t> buffer(length);
  require(GetTokenInformation(token, TokenUser, buffer.data(), length, &length) != FALSE,
          "this process's token user could not be read");
  CloseHandle(token);
  LPWSTR text = nullptr;
  require(ConvertSidToStringSidW(reinterpret_cast<TOKEN_USER *>(buffer.data())->User.Sid, &text) !=
              FALSE,
          "this process's token user could not be formatted");
  std::wstring result(text);
  LocalFree(text);
  return result;
}

// One ACE's SID and mask, for the two forms the descriptor can produce.
struct AceFacts {
  std::wstring sid;
  DWORD mask = 0;
  bool allowed = false;
};

AceFacts ace_facts(PACL dacl, DWORD index) {
  LPVOID raw = nullptr;
  require(GetAce(dacl, index, &raw) != FALSE, "the DACL entry could not be read");
  auto *header = static_cast<ACE_HEADER *>(raw);
  AceFacts facts;
  facts.allowed = header->AceType == ACCESS_ALLOWED_ACE_TYPE;
  require(facts.allowed, "the data-pipe DACL carries an ACE that is not an allow");
  auto *ace = static_cast<ACCESS_ALLOWED_ACE *>(raw);
  PSID sid = reinterpret_cast<PSID>(&ace->SidStart);
  LPWSTR text = nullptr;
  require(ConvertSidToStringSidW(sid, &text) != FALSE, "an ACE SID could not be formatted");
  facts.sid = text;
  LocalFree(text);
  facts.mask = ace->Mask;
  return facts;
}

} // namespace

void test_pipe_security() {
  const std::wstring own_user = own_user_sid_text();
  std::wprintf(L"[dacl] own user=%s\n", own_user.c_str());

  // 1. The production descriptor: the user's own ACE unchanged, exactly one package ACE
  //    carrying exactly the client rights, and an owner that is this process's user.
  {
    SECURITY_ATTRIBUTES sa = make_data_pipe_security(true);
    require(sa.lpSecurityDescriptor != nullptr, "the data-pipe descriptor could not be built");
    const std::wstring pipe_name = L"\\\\.\\pipe\\FusionHost-ipc-test-dacl";
    HANDLE pipe = CreateNamedPipeW(pipe_name.c_str(), PIPE_ACCESS_DUPLEX | FILE_FLAG_OVERLAPPED,
                                   PIPE_TYPE_BYTE | PIPE_READMODE_BYTE | PIPE_WAIT, 1, 4096, 4096,
                                   0, &sa);
    free_pipe_security(sa);
    require(pipe != INVALID_HANDLE_VALUE,
            "a pipe with the production descriptor could not be created");

    PSID owner = nullptr;
    PACL dacl = nullptr;
    PSECURITY_DESCRIPTOR descriptor = nullptr;
    require(GetSecurityInfo(pipe, SE_KERNEL_OBJECT,
                            OWNER_SECURITY_INFORMATION | DACL_SECURITY_INFORMATION, &owner, nullptr,
                            &dacl, nullptr, &descriptor) == ERROR_SUCCESS,
            "the created pipe's security could not be read back");
    require(owner != nullptr && dacl != nullptr, "the created pipe reports no owner or no DACL");

    LPWSTR owner_text = nullptr;
    require(ConvertSidToStringSidW(owner, &owner_text) != FALSE,
            "the owner could not be formatted");
    std::wprintf(L"[dacl] owner=%s\n", owner_text);
    require(own_user == owner_text, "the pipe owner is not this process's user SID");
    LocalFree(owner_text);

    ACL_SIZE_INFORMATION size{};
    require(GetAclInformation(dacl, &size, sizeof(size), AclSizeInformation) != FALSE,
            "the DACL size could not be read");
    std::printf("[dacl] aceCount=%lu\n", static_cast<unsigned long>(size.AceCount));
    require(size.AceCount == 2, "the data-pipe DACL does not carry exactly two ACEs");

    const AceFacts user_ace = ace_facts(dacl, 0);
    const AceFacts package_ace = ace_facts(dacl, 1);
    std::wprintf(L"[dacl] ace0=%s mask=0x%08lx\n", user_ace.sid.c_str(),
                 static_cast<unsigned long>(user_ace.mask));
    std::wprintf(L"[dacl] ace1=%s mask=0x%08lx\n", package_ace.sid.c_str(),
                 static_cast<unsigned long>(package_ace.mask));

    require(user_ace.sid == own_user, "the first ACE is not the user's own");
    require(user_ace.mask == (FILE_GENERIC_READ | FILE_GENERIC_WRITE),
            "the user's ACE no longer carries the rights it had");

    require(package_ace.sid == search_package_sid,
            "the second ACE is not the taskbar search package's AppContainer SID");
    require(package_ace.mask == kDataPipeClientAccess,
            "the package ACE is not exactly the client rights");
    require((package_ace.mask & FILE_CREATE_PIPE_INSTANCE) == 0,
            "the package ACE allows creating another instance of the pipe name");
    require((package_ace.mask & (WRITE_DAC | WRITE_OWNER | DELETE)) == 0,
            "the package ACE carries an administrative right");
    require((package_ace.mask & (FILE_WRITE_EA | FILE_READ_EA)) == 0,
            "the package ACE carries an extended-attribute right");
    require((package_ace.mask &
             (GENERIC_READ | GENERIC_WRITE | GENERIC_EXECUTE | GENERIC_ALL)) == 0,
            "the package ACE carries a generic right");

    LocalFree(descriptor);
    CloseHandle(pipe);
  }

  // 2. The descriptor the claim and stop events are created with: one ACE, the user's,
  //    and nothing for the package. They are events rather than pipes, so the same
  //    descriptor is inspected through a pipe — the DACL is the thing under test.
  {
    SECURITY_ATTRIBUTES sa = make_pipe_security();
    require(sa.lpSecurityDescriptor != nullptr, "the user-only descriptor could not be built");
    const std::wstring pipe_name = L"\\\\.\\pipe\\FusionHost-ipc-test-dacl-useronly";
    HANDLE pipe = CreateNamedPipeW(pipe_name.c_str(), PIPE_ACCESS_DUPLEX | FILE_FLAG_OVERLAPPED,
                                   PIPE_TYPE_BYTE | PIPE_READMODE_BYTE | PIPE_WAIT, 1, 4096, 4096,
                                   0, &sa);
    free_pipe_security(sa);
    require(pipe != INVALID_HANDLE_VALUE,
            "a pipe with the user-only descriptor could not be created");

    PACL dacl = nullptr;
    PSECURITY_DESCRIPTOR descriptor = nullptr;
    require(GetSecurityInfo(pipe, SE_KERNEL_OBJECT, DACL_SECURITY_INFORMATION, nullptr, nullptr,
                            &dacl, nullptr, &descriptor) == ERROR_SUCCESS,
            "the user-only pipe's DACL could not be read back");
    ACL_SIZE_INFORMATION size{};
    require(GetAclInformation(dacl, &size, sizeof(size), AclSizeInformation) != FALSE,
            "the user-only DACL size could not be read");
    std::printf("[dacl] user-only aceCount=%lu\n", static_cast<unsigned long>(size.AceCount));
    require(size.AceCount == 1, "the user-only DACL carries more than the user's ACE");
    const AceFacts only = ace_facts(dacl, 0);
    require(only.sid == own_user, "the user-only DACL's ACE is not the user's own");

    LocalFree(descriptor);
    CloseHandle(pipe);
  }

  // 3. The decision the AppContainer client makes, every branch, from synthetic inputs.
  {
    PSID own = sid_from_text(own_user.c_str());
    PSID other = sid_from_text(L"S-1-5-21-1-2-3-1001");

    AppContainerPipeFacts facts;
    facts.own_user = own;
    facts.pipe_owner = own;
    facts.have_own_session = true;
    facts.have_server_session = true;
    facts.own_session = 3;
    facts.server_session = 3;

    const auto judge = [](const AppContainerPipeFacts &input) {
      const auto why = judge_appcontainer_pipe(input);
      std::printf("[identity] %s\n", identity_failure_name(why));
      return why;
    };

    require(judge(facts) == IdentityFailure::None, "a matching pipe was refused");
    facts.have_label = true;
    facts.label_rid = SECURITY_MANDATORY_MEDIUM_RID;
    require(judge(facts) == IdentityFailure::None, "a Medium-label pipe was refused");
    facts.label_rid = SECURITY_MANDATORY_HIGH_RID;
    require(judge(facts) == IdentityFailure::None, "a High-label pipe was refused");
    facts.label_rid = SECURITY_MANDATORY_LOW_RID;
    require(judge(facts) == IdentityFailure::PipeIntegrityLow, "a Low-label pipe was accepted");
    facts.label_rid = SECURITY_MANDATORY_UNTRUSTED_RID;
    require(judge(facts) == IdentityFailure::PipeIntegrityLow,
            "an Untrusted-label pipe was accepted");
    facts.have_label = false;

    facts.pipe_owner = other;
    require(judge(facts) == IdentityFailure::PipeOwnerMismatch,
            "a pipe owned by another SID was accepted");
    facts.pipe_owner = own;
    facts.server_session = 4;
    require(judge(facts) == IdentityFailure::SessionMismatch,
            "a pipe from another session was accepted");
    facts.pipe_owner = other;
    require(judge(facts) == IdentityFailure::SessionMismatch,
            "the session check does not come before the owner check");

    facts.pipe_owner = own;
    facts.server_session = 3;
    facts.have_own_session = false;
    require(judge(facts) == IdentityFailure::TokenSession, "a missing own session was accepted");
    facts.have_own_session = true;
    facts.have_server_session = false;
    require(judge(facts) == IdentityFailure::PipeServerSession,
            "a missing server session was accepted");
    facts.have_server_session = true;
    facts.pipe_owner = nullptr;
    require(judge(facts) == IdentityFailure::PipeOwner, "a missing pipe owner was accepted");
    facts.pipe_owner = own;
    facts.own_user = nullptr;
    require(judge(facts) == IdentityFailure::PipeOwner, "a missing own user was accepted");

    LocalFree(own);
    LocalFree(other);
  }
}

void test_loopback() {
  // Basic send/recv with Hello handshake
  {
    std::wstring pipe_name = L"\\\\.\\pipe\\FusionHost-ipc-test-loopback-basic";
    RawPipeServer server(pipe_name);
    require(server.create(), "loopback server create");

    CallbackBackend backend;
    backend.next.disposition = BackendBatch::Disposition::Consumed;
    backend.next.operations = {{BackendOperation::Type::SetPreedit, "ni", {}, false}};

    std::atomic<bool> done{false};
    server.serve([&](RawPipeServer &s) { run_loopback_server(s.server(), backend, done); });

    IpcBackend client(pipe_name);
    require(client.connect(std::chrono::milliseconds(5000)), "loopback client connect");
    require(client.session_id() == 42, "loopback session_id");
    require(client.healthy(), "loopback healthy");

    Binding binding{1, 1, 1};
    require(client.bind(binding), "loopback bind");

    BackendStimulus stimulus;
    stimulus.binding = binding;
    stimulus.stimulus_id = 1;
    stimulus.type = BackendStimulus::Type::Character;
    stimulus.character = 'n';
    stimulus.keysym = 'n';
    auto batch = client.send(stimulus);
    require(batch.backend_session_id == 42, "loopback batch session_id");
    require(batch.binding == binding, "loopback batch binding");
    require(batch.stimulus_id == 1, "loopback batch stimulus_id");
    require(batch.disposition == BackendBatch::Disposition::Consumed, "loopback batch disposition");
    require(batch.operations.size() == 1, "loopback batch ops count");
    require(batch.operations[0].type == BackendOperation::Type::SetPreedit, "loopback op type");
    require(batch.operations[0].text == "ni", "loopback op text");

    client.unbind(binding);
    done = true; // the fixture disconnects and joins on scope exit
  }

  // healthy() is local state only — no IPC
  {
    std::wstring pipe_name = L"\\\\.\\pipe\\FusionHost-ipc-test-healthy";
    RawPipeServer server(pipe_name);
    require(server.create(), "healthy server create");

    CallbackBackend backend;
    std::atomic<bool> done{false};
    server.serve([&](RawPipeServer &s) { run_loopback_server(s.server(), backend, done); });

    IpcBackend client(pipe_name);
    require(client.connect(std::chrono::milliseconds(5000)), "healthy client connect");

    // healthy() should return true without sending any IPC.
    require(client.healthy(), "healthy after connect");
    // Call it again — still no IPC.
    require(client.healthy(), "healthy repeated");

    done = true;
  }

  // 6s idle success — server should not disconnect on idle
  {
    std::wstring pipe_name = L"\\\\.\\pipe\\FusionHost-ipc-test-idle";
    RawPipeServer server(pipe_name);
    require(server.create(), "idle server create");

    CallbackBackend backend;
    std::atomic<bool> done{false};
    server.serve([&](RawPipeServer &s) { run_loopback_server(s.server(), backend, done); });

    IpcBackend client(pipe_name);
    require(client.connect(std::chrono::milliseconds(5000)), "idle client connect");

    // Wait 6 seconds — the server should not disconnect us.
    std::this_thread::sleep_for(std::chrono::seconds(6));

    // We should still be connected and healthy.
    require(client.healthy(), "healthy after 6s idle");

    // Send a request to verify the connection is still working.
    Binding binding{1, 1, 1};
    require(client.bind(binding), "bind after 6s idle");

    done = true;
  }

  // Two concurrent clients, each on its own pipe instance and backend
  {
    std::wstring pipe_name = L"\\\\.\\pipe\\FusionHost-ipc-test-concurrent";

    CallbackBackend backend1, backend2;
    backend1.sid = 100;
    backend2.sid = 200;
    backend1.next.disposition = BackendBatch::Disposition::Consumed;
    backend1.next.operations = {{BackendOperation::Type::SetPreedit, "one", {}, false}};
    backend2.next.disposition = BackendBatch::Disposition::Consumed;
    backend2.next.operations = {{BackendOperation::Type::SetPreedit, "two", {}, false}};
    std::atomic<bool> done1{false}, done2{false};

    RawPipeServer server1(pipe_name); // first instance
    require(server1.create(), "concurrent server1 create");
    RawPipeServer server2(pipe_name); // second instance
    require(server2.create(), "concurrent server2 create");

    server1.serve([&](RawPipeServer &s) { run_loopback_server(s.server(), backend1, done1); });
    server2.serve([&](RawPipeServer &s) { run_loopback_server(s.server(), backend2, done2); });

    IpcBackend client1(pipe_name);
    require(client1.connect(std::chrono::milliseconds(5000)), "concurrent client1 connect");
    IpcBackend client2(pipe_name);
    require(client2.connect(std::chrono::milliseconds(5000)), "concurrent client2 connect");

    // Which instance a client lands on is not ordered by Windows, so the
    // invariant is that both instances are used and neither client shares
    // another client's backend state.
    const auto session1 = client1.session_id();
    const auto session2 = client2.session_id();
    require((session1 == 100 || session1 == 200) && (session2 == 100 || session2 == 200) &&
                session1 != session2,
            "each concurrent client is served by its own server instance");
    require(client1.healthy() && client2.healthy(), "concurrent clients healthy");

    const auto batch1 = client1.send(character_stimulus({1, 1, 1}, 1, 'a'));
    const auto batch2 = client2.send(character_stimulus({1, 1, 1}, 1, 'a'));
    require(batch1.backend_session_id == session1 && batch2.backend_session_id == session2,
            "concurrent clients keep their own session id");
    require(batch1.operations.size() == 1 && batch2.operations.size() == 1,
            "concurrent clients receive a response each");
    require(batch1.operations[0].text != batch2.operations[0].text,
            "concurrent clients are backed by independent backends");

    done1 = true;
    done2 = true;
  }

  // Pre-write failure → Forward with session_id, binding, stimulus_id, no ops
  {
    // Pre-write: client not connected.
    {
      IpcBackend client(L"\\\\.\\pipe\\FusionHost-ipc-test-nonexistent");
      // Don't connect — send should return Forward with fields populated.
      BackendStimulus stimulus;
      stimulus.binding = {42, 7, 3};
      stimulus.stimulus_id = 99;
      stimulus.type = BackendStimulus::Type::Character;
      stimulus.character = 'a';
      auto batch = client.send(stimulus);
      require(batch.disposition == BackendBatch::Disposition::Forward,
              "pre-write failure → Forward");
      require(batch.operations.empty(), "pre-write failure → no ops");
      require(batch.binding == stimulus.binding, "pre-write failure → binding preserved");
      require(batch.stimulus_id == stimulus.stimulus_id,
              "pre-write failure → stimulus_id preserved");
      // session_id is 0 because connect was never performed (cached_session_id_ = 0).
      require(batch.backend_session_id == 0,
              "pre-write failure → session_id is 0 (never connected)");
    }
  }

  // Version mismatch
  {
    std::wstring pipe_name = L"\\\\.\\pipe\\FusionHost-ipc-test-version";
    RawPipeServer server(pipe_name);
    require(server.create(), "version server create");

    server.serve([&](RawPipeServer &s) {
      if (!s.server().wait_for_client(kWait))
        return;
      auto hello = s.server().recv_frame(std::chrono::milliseconds(5000));
      if (!hello || hello->type != MessageType::HelloRequest)
        return;
      detail::Reader r(hello->payload.data(), hello->payload.size());
      auto client_version = r.read_u32();
      (void)client_version;
      // Respond with version=0 (mismatch), still under the Stage 4B envelope.
      WireFrame resp;
      resp.type = MessageType::HelloResponse;
      detail::write_u64(resp.payload, kTestIncarnation);
      detail::write_u32(resp.payload, 0);
      detail::write_u64(resp.payload, 0);
      s.server().send_frame(resp);
    });

    // Send a Hello with wrong version.
    PipeClient raw_client(pipe_name);
    require(raw_client.connect(std::chrono::milliseconds(5000)), "version client connect");
    std::vector<std::uint8_t> hello_payload;
    detail::write_u32(hello_payload, 999); // wrong version
    require(raw_client.send_request(MessageType::HelloRequest, hello_payload) ==
                WriteOutcome::Written,
            "version hello send");
    auto resp = raw_client.recv_response(std::chrono::milliseconds(5000));
    require(resp && resp->type == MessageType::HelloResponse, "version response received");
    detail::Reader r2(resp->payload.data(), resp->payload.size());
    auto envelope_incarnation = r2.read_u64();
    auto server_version = r2.read_u32();
    require(envelope_incarnation && *envelope_incarnation == kTestIncarnation,
            "every response carries the Host incarnation envelope");
    require(server_version && *server_version == 0, "version mismatch → version=0");
  }

  // Frame bounds on the transport. Both pipe ends read the 5-byte header and check
  // the type before the length, so a non-QuickPhrase frame over the general bound is
  // rejected on either end while a whole-set QuickPhrase frame up to its type-specific
  // bound streams through the existing read loop.
  {
    // Server end: a TIP SendRequest frame past the general bound is rejected.
    {
      const auto pipe_name = test_pipe_name(L"frame-bound-server-tip");
      RawPipeServer server(pipe_name);
      require(server.create(), "frame-bound server create");
      std::atomic<bool> rejected{false};
      std::atomic<std::uint32_t> error_code{0};
      server.serve([&](RawPipeServer &s) {
        if (!s.server().wait_for_client(kWait))
          return;
        const auto frame = s.server().recv_frame(kWait);
        rejected = !frame;
        error_code = s.server().last_error();
        s.server().disconnect_client();
      });

      PipeClient raw(pipe_name);
      require(raw.connect(kWait), "frame-bound TIP client connect");
      WireFrame oversized;
      oversized.type = MessageType::SendRequest;
      oversized.payload.assign(max_message_payload + 1, 0);
      raw.send_frame(oversized); // the outcome is the server's to decide; not asserted
      require(wait_until([&] { return rejected.load(); }, kWait),
              "the server rejects a TIP frame over the general bound");
      require(error_code.load() == ERROR_INVALID_DATA,
              "the rejection reports ERROR_INVALID_DATA");
    }

    // Server end: a whole-set QuickPhrase save request streams through intact, and
    // the same type one byte past its type-specific bound is rejected.
    {
      const auto pipe_name = test_pipe_name(L"frame-bound-server-qp");
      RawPipeServer server(pipe_name);
      require(server.create(), "frame-bound quickphrase server create");
      std::atomic<bool> accepted{false};
      std::atomic<bool> rejected{false};
      std::atomic<std::size_t> payload_size{0};
      server.serve([&](RawPipeServer &s) {
        if (!s.server().wait_for_client(kWait))
          return;
        const auto frame = s.server().recv_frame(kWait);
        if (frame && frame->type == MessageType::SettingsSaveQuickPhraseSetRequest) {
          accepted = true;
          payload_size = frame->payload.size();
          const auto over = s.server().recv_frame(kWait);
          rejected = !over && s.server().last_error() == ERROR_INVALID_DATA;
        }
        s.server().disconnect_client();
      });

      PipeClient raw(pipe_name);
      require(raw.connect(kWait), "frame-bound quickphrase client connect");
      WireFrame big;
      big.type = MessageType::SettingsSaveQuickPhraseSetRequest;
      big.payload.assign(max_quickphrase_payload, 0);
      require(raw.send_frame(big) == WriteOutcome::Written,
              "a whole-set save request within its bound is accepted");
      require(wait_until([&] { return accepted.load(); }, kWait),
              "the server accepted the whole-set frame");
      require(payload_size.load() == max_quickphrase_payload, "the payload arrives intact");
      WireFrame over;
      over.type = MessageType::SettingsSaveQuickPhraseSetRequest;
      over.payload.assign(max_quick_phrase_frame_payload + 1, 0);
      raw.send_frame(over); // the rejection may also fail the write; not asserted
      require(wait_until([&] { return rejected.load(); }, kWait),
              "the server rejects a whole-set frame over its type-specific bound");
    }

    // Server end: a non-set QuickPhrase frame (the set list) over the general bound is
    // rejected even though its sibling types are wide.
    {
      const auto pipe_name = test_pipe_name(L"frame-bound-server-qp-list");
      RawPipeServer server(pipe_name);
      require(server.create(), "frame-bound list server create");
      std::atomic<bool> rejected{false};
      std::atomic<std::uint32_t> error_code{0};
      server.serve([&](RawPipeServer &s) {
        if (!s.server().wait_for_client(kWait))
          return;
        const auto frame = s.server().recv_frame(kWait);
        rejected = !frame;
        error_code = s.server().last_error();
        s.server().disconnect_client();
      });

      PipeClient raw(pipe_name);
      require(raw.connect(kWait), "frame-bound list client connect");
      WireFrame oversized;
      oversized.type = MessageType::SettingsListQuickPhraseSetsResponse;
      oversized.payload.assign(max_message_payload + 1, 0);
      raw.send_frame(oversized); // the outcome is the server's to decide; not asserted
      require(wait_until([&] { return rejected.load(); }, kWait),
              "the server rejects a set-list frame over the general bound");
      require(error_code.load() == ERROR_INVALID_DATA,
              "the set-list rejection reports ERROR_INVALID_DATA");
    }

    // Client end: the same non-set type over the general bound is rejected by the client.
    {
      const auto pipe_name = test_pipe_name(L"frame-bound-client-qp-list");
      RawPipeServer server(pipe_name);
      require(server.create(), "frame-bound list reply server create");
      std::atomic<bool> sent{false};
      server.serve([&](RawPipeServer &s) {
        if (!s.server().wait_for_client(kWait))
          return;
        WireFrame oversized;
        oversized.type = MessageType::SettingsListQuickPhraseSetsResponse;
        oversized.payload.assign(max_message_payload + 1, 0);
        sent = s.server().send_frame(oversized);
        s.server().disconnect_client();
      });

      PipeClient raw(pipe_name);
      require(raw.connect(kWait), "frame-bound list reply client connect");
      const auto frame = raw.recv_frame(kWait);
      require(!frame, "the client rejects a set-list frame over the general bound");
      require(!raw.connected(), "the set-list rejection disconnects the client");
      require(wait_until([&] { return sent.load(); }, kWait),
              "the list reply server finished its write");
    }

    // Client end: a TIP SendResponse frame past the general bound is rejected and
    // disconnects the client.
    {
      const auto pipe_name = test_pipe_name(L"frame-bound-client-tip");
      RawPipeServer server(pipe_name);
      require(server.create(), "frame-bound reply server create");
      std::atomic<bool> sent{false};
      server.serve([&](RawPipeServer &s) {
        if (!s.server().wait_for_client(kWait))
          return;
        WireFrame oversized;
        oversized.type = MessageType::SendResponse;
        oversized.payload.assign(max_message_payload + 1, 0);
        sent = s.server().send_frame(oversized);
        s.server().disconnect_client();
      });

      PipeClient raw(pipe_name);
      require(raw.connect(kWait), "frame-bound reply client connect");
      const auto frame = raw.recv_frame(kWait);
      require(!frame, "the client rejects a TIP frame over the general bound");
      require(!raw.connected(), "the rejection disconnects the client");
      require(wait_until([&] { return sent.load(); }, kWait),
              "the server finished its write");
    }

    // Client end: a whole-set read reply at its type-specific bound streams through.
    {
      const auto pipe_name = test_pipe_name(L"frame-bound-client-qp");
      RawPipeServer server(pipe_name);
      require(server.create(), "frame-bound quickphrase reply server create");
      std::atomic<bool> sent{false};
      server.serve([&](RawPipeServer &s) {
        if (!s.server().wait_for_client(kWait))
          return;
        WireFrame big;
        big.type = MessageType::SettingsReadQuickPhraseSetResponse;
        big.payload.assign(max_quick_phrase_frame_payload, 0);
        sent = s.server().send_frame(big);
        s.server().disconnect_client();
      });

      PipeClient raw(pipe_name);
      require(raw.connect(kWait), "frame-bound quickphrase reply client connect");
      const auto frame = raw.recv_frame(kWait);
      require(frame && frame->type == MessageType::SettingsReadQuickPhraseSetResponse &&
                  frame->payload.size() == max_quick_phrase_frame_payload,
              "the client accepts a whole-set reply within its bound");
      require(wait_until([&] { return sent.load(); }, kWait),
              "the server finished its write");
    }
  }

  // SemanticController over IPC loopback
  {
    RawPipeServer server(L"\\\\.\\pipe\\FusionHost-ipc-test-semantic");
    require(server.create(), "semantic server create");

    CallbackBackend backend;
    backend.next.disposition = BackendBatch::Disposition::Consumed;
    backend.next.operations = {{BackendOperation::Type::SetPreedit, "nihao", {}, false}};

    std::atomic<bool> done{false};
    server.serve([&](RawPipeServer &s) { run_loopback_server(s.server(), backend, done); });

    IpcBackend client(L"\\\\.\\pipe\\FusionHost-ipc-test-semantic");
    require(client.connect(std::chrono::milliseconds(5000)), "semantic client connect");

    SemanticController controller(900, 64, static_cast<Backend &>(client));
    auto d = controller.begin_key(physical('n'), true);
    require(d.eaten, "semantic loopback eaten");
    require(d.route == SemanticDecision::Route::State, "semantic loopback route");
    require(d.text == "nihao", "semantic loopback text");

    controller.destroy();
    done = true;
  }

  std::cout << "PASS loopback pipe with Hello, idle, concurrent clients, transport failure, "
               "version mismatch\n";
}

// ---------------------------------------------------------------------------
// Layer 2B: HostServer tests with the real HostServer + fake Backend
// ---------------------------------------------------------------------------

namespace {

// Fake backend that mimics the real FcitxBackend's admission constraints:
//  * a context can be bound only once (a duplicate bind is rejected);
//  * every call must take the admission lock with try_lock, so a contended call
//    FAILS instead of queueing.
// HostServer must serialize backend calls and remap client contexts, so no call
// ever contends, and each connection keeps its own Host context.
class FcitxLikeBackend final : public Backend {
public:
  std::uint64_t sid = 555;
  std::atomic<int> call_count{0};
  std::atomic<int> contention_count{0};
  std::atomic<bool> composition_active{false};
  std::atomic<int> settings_set_count{0};
  SettingsSnapshot settings_snapshot;
  SettingsSelection selection_state{"pinyin", {"pinyin", "shuangpin"}};

  FcitxLikeBackend() {
    settings_snapshot.values = SettingsValue::object();
    settings_snapshot.values.entries.emplace("PageSize", SettingsValue::string("7"));
    settings_snapshot.values.entries.emplace("ShuangpinProfile", SettingsValue::string("Ziranma"));
    settings_snapshot.values.entries.emplace("SpellEnabled", SettingsValue::string("true"));
    settings_snapshot.values.entries.emplace("FutureOption", SettingsValue::string("keep-me"));
    SettingsConfigType type;
    type.name = "PinyinEngineConfig";
    for (const auto &[name, defaultValue] :
         {std::pair{"PageSize", "5"}, std::pair{"ShuangpinProfile", "Ziranma"},
          std::pair{"SpellEnabled", "true"}}) {
      SettingsOptionDescription option;
      option.name = name;
      option.type = name == std::string("PageSize") ? "Integer" : "Enum";
      option.description = name;
      option.default_value = SettingsValue::string(defaultValue);
      type.options.push_back(std::move(option));
    }
    settings_snapshot.types.push_back(std::move(type));
  }

  bool bind(Binding binding) override {
    call_count++;
    std::unique_lock<std::mutex> admission(admission_, std::try_to_lock);
    if (!admission) {
      contention_count++;
      return false;
    }
    std::lock_guard lock(state_);
    const bool live = contexts_.count(binding.context) != 0;
    if (live || contexts_.size() >= max_contexts) {
      // The product refuses a bind past its context bound and forgets the owner note it was
      // handed first (R51); the fake refuses and forgets the same way, so the Host's own
      // sequencing is what the check below observes. A context that is already bound keeps
      // the owner it was bound with — that is a second claim, not a refused context.
      if (!live)
        owners_.erase(binding.context);
      return false;
    }
    contexts_.insert(binding.context);
    return true;
  }

  bool reset(Binding binding) override {
    call_count++;
    std::unique_lock<std::mutex> admission(admission_, std::try_to_lock);
    if (!admission) {
      contention_count++;
      return false;
    }
    std::lock_guard lock(state_);
    return contexts_.count(binding.context) != 0;
  }

  void unbind(Binding binding) override {
    call_count++;
    std::unique_lock<std::mutex> admission(admission_, std::try_to_lock);
    if (!admission) {
      contention_count++;
      return;
    }
    std::lock_guard lock(state_);
    contexts_.erase(binding.context);
    unbound_.push_back(binding.context);
  }

  bool healthy() const override { return true; }
  std::uint64_t session_id() const override { return sid; }

  BackendBatch send(const BackendStimulus &stimulus) override {
    call_count++;
    BackendBatch batch;
    std::unique_lock<std::mutex> admission(admission_, std::try_to_lock);
    if (!admission) {
      contention_count++;
      batch.disposition = BackendBatch::Disposition::Reject;
      return batch;
    }
    std::lock_guard lock(state_);
    if (!contexts_.count(stimulus.binding.context)) {
      batch.disposition = BackendBatch::Disposition::Reject;
      return batch;
    }
    batch.backend_session_id = sid;
    batch.binding = stimulus.binding;
    batch.stimulus_id = stimulus.stimulus_id;
    batch.disposition = BackendBatch::Disposition::Consumed;
    // The Host context that served the call travels back to the client, so the
    // test can verify per-connection identity without HostServer internals.
    batch.operations.push_back(
        {BackendOperation::Type::SetPreedit, std::to_string(stimulus.binding.context), {}, false});
    return batch;
  }

  SettingsStatus settings_get_config(const std::string &uri, SettingsSnapshot &snapshot,
                                    std::string &error) override {
    if (uri != "fcitx://config/inputmethod/pinyin" &&
        uri != "fcitx://config/inputmethod/shuangpin") {
      error = "unsupported URI";
      return SettingsStatus::Invalid;
    }
    std::lock_guard lock(settings_mutex_);
    snapshot = settings_snapshot;
    return SettingsStatus::Ok;
  }

  SettingsStatus settings_set_config(const std::string &uri, const SettingsValue &values,
                                     SettingsSnapshot &snapshot, std::string &error) override {
    if (uri != "fcitx://config/inputmethod/pinyin" &&
        uri != "fcitx://config/inputmethod/shuangpin") {
      error = "unsupported URI";
      return SettingsStatus::Invalid;
    }
    if (composition_active.load()) {
      error = "finish composition first";
      return SettingsStatus::Busy;
    }
    std::lock_guard lock(settings_mutex_);
    for (const auto &[key, value] : values.entries) {
      settings_snapshot.values.entries[key] = value;
    }
    snapshot = settings_snapshot;
    settings_set_count++;
    return SettingsStatus::Ok;
  }

  SettingsStatus settings_get_selection(SettingsSelection &selection,
                                        std::string &) override {
    std::lock_guard lock(settings_mutex_);
    selection = selection_state;
    return SettingsStatus::Ok;
  }

  SettingsStatus settings_select_input_method(const std::string &method,
                                              SettingsSelection &selection,
                                              std::string &error) override {
    if (composition_active.load()) {
      error = "finish composition first";
      return SettingsStatus::Busy;
    }
    std::lock_guard lock(settings_mutex_);
    if (std::find(selection_state.available.begin(), selection_state.available.end(), method) ==
        selection_state.available.end()) {
      error = "method unavailable";
      return SettingsStatus::Invalid;
    }
    selection_state.selected = method;
    selection = selection_state;
    return SettingsStatus::Ok;
  }

  // R51: the Host hands over the process its pipe saw before it binds a context, because the
  // refusal that later waits for that context arrives on another connection entirely — the
  // settings window's own — which cannot see this one.
  // R52: it hands over the id that client bound the context with too, which is the only id
  // the TIP's own log can match an engine-state line against.
  void note_context_owner(std::uint64_t context, std::uint64_t client_context,
                          std::uint32_t client_pid) override {
    std::lock_guard lock(state_);
    owners_[context] = OwnerNote{client_context, client_pid};
  }

  std::uint32_t owner_of(std::uint64_t context) {
    std::lock_guard lock(state_);
    const auto owner = owners_.find(context);
    return owner == owners_.end() ? 0 : owner->second.pid;
  }

  std::uint64_t client_context_of(std::uint64_t context) {
    std::lock_guard lock(state_);
    const auto owner = owners_.find(context);
    return owner == owners_.end() ? 0 : owner->second.client_context;
  }

  std::size_t bound_count() {
    std::lock_guard lock(state_);
    return contexts_.size();
  }

  // The product's context bound, for the check that needs a bind to be refused.
  void limit_contexts(std::size_t count) {
    std::lock_guard lock(state_);
    max_contexts = count;
  }

  // R51: how many contexts the backend is holding a process for. A refused bind must not
  // add one, and an unbound context must not keep one.
  std::size_t owner_count() {
    std::lock_guard lock(state_);
    return owners_.size();
  }

  bool saw_unbind(std::uint64_t context) {
    std::lock_guard lock(state_);
    return std::find(unbound_.begin(), unbound_.end(), context) != unbound_.end();
  }

private:
  // FcitxBackend refuses a bind past its own context bound; the fake models the same refusal
  // so the owner bookkeeping can be checked for a refused context. Large enough that the
  // other checks never reach it.
  std::size_t max_contexts = 64;
  std::mutex admission_; // FcitxBackend admission lock: try_lock, never wait
  std::mutex state_;
  std::mutex settings_mutex_;
  std::set<std::uint64_t> contexts_;
  std::vector<std::uint64_t> unbound_;
  struct OwnerNote {
    std::uint64_t client_context = 0;
    std::uint32_t pid = 0;
  };
  std::map<std::uint64_t, OwnerNote> owners_;
};

// Two IpcBackend clients using the SAME client context id, binding and sending
// concurrently. The Host must give them distinct host contexts, serialize every
// backend call, and return each client its own binding.
void test_hostserver_multi_client() {
  const auto pipe_name = test_pipe_name(L"hostserver-multi");
  auto backend = std::make_unique<FcitxLikeBackend>();
  FcitxLikeBackend *fake = backend.get();
  RunningHost host(std::move(backend), pipe_name);
  require(host.start(), "hostserver start");

  auto client1 = connect_client(pipe_name);
  require(client1 != nullptr, "hostserver client1 connect");
  auto client2 = connect_client(pipe_name);
  require(client2 != nullptr, "hostserver client2 connect");
  require(client1->session_id() == fake->sid && client2->session_id() == fake->sid,
          "hostserver session id comes from the Hello handshake");

  const Binding client_binding{1, 1, 1}; // identical client-side context for both clients
  require(client1->bind(client_binding), "client1 bind");
  require(client2->bind(client_binding), "client2 bind");
  require(fake->bound_count() == 2, "each client got its own host context");

  constexpr int kIterations = 16;
  std::string host_context1;
  std::string host_context2;
  std::string error1;
  std::string error2;
  auto drive = [&](IpcBackend &client, std::string &host_context, std::string &error) {
    try {
      for (int i = 1; i <= kIterations; ++i) {
        const auto stimulus =
            character_stimulus(client_binding, static_cast<std::uint64_t>(i), 'a');
        const BackendBatch batch = client.send(stimulus);
        if (i == 1)
          require(fusion::test::measured_send_matches(batch, true), "Written RPC accounting");
        if (batch.disposition != BackendBatch::Disposition::Consumed ||
            batch.binding != client_binding || batch.stimulus_id != stimulus.stimulus_id ||
            batch.backend_session_id != fake->sid || batch.operations.size() != 1) {
          error = "concurrent send result mismatch";
          return;
        }
        host_context = batch.operations[0].text;
      }
    } catch (const std::exception &e) {
      error = e.what();
    }
  };
  std::thread t1(drive, std::ref(*client1), std::ref(host_context1), std::ref(error1));
  std::thread t2(drive, std::ref(*client2), std::ref(host_context2), std::ref(error2));
  t1.join();
  t2.join();
  require(error1.empty() && error2.empty(), "concurrent clients: every call succeeded");
  require(!host_context1.empty() && !host_context2.empty() && host_context1 != host_context2,
          "each client was served by its own host context");
  require(fake->contention_count == 0,
          "Host serialized every backend call (the fake fails on admission contention)");

  // Disconnecting one client must unbind exactly that client's host context.
  const auto host_context_a = static_cast<std::uint64_t>(std::stoull(host_context1));
  const auto host_context_b = static_cast<std::uint64_t>(std::stoull(host_context2));
  // R51: both connections come from this test process, and the Host read that from its own
  // pipe before binding each context. It is the only way the refusal that later waits for one
  // of these inputs — which arrives on the settings window's connection, not this one — can
  // say whose input it is waiting for.
  require(fake->owner_of(host_context_a) == GetCurrentProcessId(),
          "the Host named the process behind the pipe for the first client's context");
  require(fake->owner_of(host_context_b) == GetCurrentProcessId(),
          "and for the second client's context");
  // R52: the same note carries the id the client itself used. Both of these clients bound
  // context 1, so each host context must remember that number — it is the only identifier a
  // TIP log has, and an engine-state line written from the Host is worthless without it.
  require(fake->client_context_of(host_context_a) == client_binding.context &&
              fake->client_context_of(host_context_b) == client_binding.context,
          "the Host named the client's own context id for each host context");
  client1.reset(); // closing the pipe is what the Host observes as a disconnect
  require(wait_until([fake, host_context_a] { return fake->saw_unbind(host_context_a); }, kWait),
          "disconnected client's host context was unbound");
  require(!fake->saw_unbind(host_context_b), "the other client's host context was untouched");
  require(fake->bound_count() == 1, "exactly one host context remains bound");
  client2.reset();
  require(wait_until([fake] { return fake->bound_count() == 0; }, kWait),
          "second client's host context was unbound");

  host.stop_and_join();
  require(fake->contention_count == 0, "no admission contention during shutdown");

  // R51: the Host hands the backend the process behind the pipe *before* it binds, so a bind
  // that is refused must not leave that note behind — the Host would be holding a process for
  // a context that never became live, and a later refusal could name a window that has
  // nothing to do with the input. The fake refuses past its context bound where FcitxBackend
  // refuses past `context_bound`; what this drives is the Host's own note-then-bind sequence.
  {
    const auto refused_pipe = test_pipe_name(L"hostserver-refused-bind");
    auto refused_backend = std::make_unique<FcitxLikeBackend>();
    FcitxLikeBackend *limited = refused_backend.get();
    limited->limit_contexts(1);
    RunningHost limited_host(std::move(refused_backend), refused_pipe);
    require(limited_host.start(), "refused-bind host start");

    auto accepted = connect_client(refused_pipe);
    require(accepted != nullptr, "refused-bind: the accepted client connects");
    const Binding accepted_binding{21, 1, 1};
    require(accepted->bind(accepted_binding), "refused-bind: the first bind is accepted");
    const BackendBatch served = accepted->send(character_stimulus(accepted_binding, 1, 'a'));
    require(served.disposition == BackendBatch::Disposition::Consumed &&
                served.operations.size() == 1,
            "refused-bind: the accepted context serves a key");
    const auto live_context = static_cast<std::uint64_t>(std::stoull(served.operations[0].text));
    require(limited->owner_of(live_context) == GetCurrentProcessId(),
            "refused-bind: the live context names the process behind its pipe");

    auto refused = connect_client(refused_pipe);
    require(refused != nullptr, "refused-bind: the second client connects");
    require(!refused->bind(Binding{22, 1, 1}), "refused-bind: the second bind is refused");
    require(limited->bound_count() == 1, "refused-bind: the refused context was not added");
    require(limited->owner_count() == 1,
            "refused-bind: a refused bind leaves no owner note behind");
    require(limited->owner_of(live_context) == GetCurrentProcessId(),
            "refused-bind: the refusal did not touch the live context's owner");

    refused.reset();
    accepted.reset();
    limited_host.stop_and_join();
  }
}

// Transport failure classification: a definitely-not-written request (never
// connected, or a write that provably accepted no byte) → Forward with identity
// preserved; an uncertain write (some bytes accepted, outcome unknown) → Reject;
// a completed write whose response is lost → Reject.
void test_hostserver_transport_failure() {
  // (a) Not connected at all.
  {
    IpcBackend client(test_pipe_name(L"never-connected"));
    const auto stimulus = character_stimulus({42, 7, 3}, 99, 'a');
    const BackendBatch batch = client.send(stimulus);
    require(fusion::test::measured_send_matches(batch, false), "link down accounting");
    require(batch.disposition == BackendBatch::Disposition::Forward, "never connected -> Forward");
    require(batch.operations.empty(), "never connected -> no operations");
    require(batch.binding == stimulus.binding, "never connected -> binding preserved");
    require(batch.stimulus_id == stimulus.stimulus_id, "never connected -> stimulus_id preserved");
    require(batch.backend_session_id == 0, "never connected -> no session id cached");
    require(!client.healthy(), "never connected -> not healthy");
  }

  // (b) The server closed the pipe after the Hello handshake, so the request
  //     cannot be written at all. The server waits for the client's read of the
  //     Hello response before closing, because closing a pipe discards data the
  //     peer has not consumed yet.
  {
    const auto pipe_name = test_pipe_name(L"write-failure");
    RawPipeServer server(pipe_name);
    require(server.create(), "write-failure server create");
    std::atomic<bool> hello_read{false};
    std::atomic<bool> closed{false};
    server.serve([&](RawPipeServer &s) {
      if (!s.server().wait_for_client(kWait))
        return;
      auto hello = s.server().recv_frame(kWait);
      if (!hello || hello->type != MessageType::HelloRequest)
        return;
      WireFrame response;
      response.type = MessageType::HelloResponse;
      detail::write_u64(response.payload, kTestIncarnation);
      detail::write_u32(response.payload, protocol_version);
      detail::write_u64(response.payload, 4242);
      s.server().send_frame(response);
      const auto deadline = std::chrono::steady_clock::now() + kWait;
      while (!hello_read.load() && std::chrono::steady_clock::now() < deadline)
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
      s.close(); // close the server end: the client's write must now fail
      closed = true;
    });

    IpcBackend client(pipe_name);
    require(client.connect(std::chrono::seconds(5)), "write-failure client connect");
    require(client.session_id() == 4242, "write-failure session id cached from Hello");
    hello_read = true; // the Hello response is consumed; the server may close
    require(wait_until([&closed] { return closed.load(); }, kWait), "write-failure server closed");

    const auto stimulus = character_stimulus({5, 1, 2}, 7, 'a');
    const BackendBatch batch = client.send(stimulus);
    require(fusion::test::measured_send_matches(batch, false), "NotWritten accounting");
    require(batch.disposition == BackendBatch::Disposition::Forward, "write failure -> Forward");
    require(batch.operations.empty(), "write failure -> no operations");
    require(batch.binding == stimulus.binding, "write failure -> binding preserved");
    require(batch.stimulus_id == stimulus.stimulus_id, "write failure -> stimulus_id preserved");
    require(batch.backend_session_id == 4242, "write failure -> cached session id preserved");
    require(!client.healthy(), "write failure marks the client unhealthy");
  }

  // (c) The server read the request and closed without replying: the Host may
  //     have consumed the stimulus, so this must never be reported as Forward.
  {
    const auto pipe_name = test_pipe_name(L"post-write");
    RawPipeServer server(pipe_name);
    require(server.create(), "post-write server create");
    std::atomic<bool> request_seen{false};
    server.serve([&](RawPipeServer &s) {
      if (!s.server().wait_for_client(kWait))
        return;
      auto hello = s.server().recv_frame(kWait);
      if (!hello || hello->type != MessageType::HelloRequest)
        return;
      WireFrame response;
      response.type = MessageType::HelloResponse;
      detail::write_u64(response.payload, kTestIncarnation);
      detail::write_u32(response.payload, protocol_version);
      detail::write_u64(response.payload, 555);
      s.server().send_frame(response);
      auto request = s.server().recv_frame(kWait);
      request_seen = request && request->type == MessageType::SendRequest;
      s.server().disconnect_client(); // close without replying
    });

    IpcBackend client(pipe_name);
    require(client.connect(std::chrono::seconds(5)), "post-write client connect");
    const auto stimulus = character_stimulus({9, 1, 1}, 3, 'b');
    const BackendBatch batch = client.send(stimulus);
    require(request_seen.load(), "post-write: server received the SendRequest");
    require(batch.disposition == BackendBatch::Disposition::Reject, "post-write failure -> Reject");
    require(batch.operations.empty(), "post-write failure -> no operations");
    require(!client.healthy(), "post-write failure marks the client unhealthy");
  }

  // (d) The transport accepted part of the request frame and only then died. Some
  //     bytes of this frame are on the pipe, so zero-byte status cannot be
  //     proven: the stimulus is no longer provably caller-owned and must never
  //     become an ordinary Forward. Nothing is replayed and no key is injected.
  {
    const auto pipe_name = test_pipe_name(L"uncertain-write");
    TinyBufferPipeServer server(pipe_name);
    require(server.create(), "uncertain-write server create");
    std::atomic<bool> hello_answered{false};
    std::atomic<bool> partial_seen{false};
    std::atomic<DWORD> partial_bytes{0};
    server.serve([&](TinyBufferPipeServer &s) {
      hello_answered = s.answer_hello(9090);
      if (!hello_answered.load())
        return;
      // Stop reading: the next frame only fills part of the tiny inbound buffer.
      const auto deadline = std::chrono::steady_clock::now() + kWait;
      while (std::chrono::steady_clock::now() < deadline && !partial_seen.load()) {
        const DWORD available = s.peek_available();
        if (available > 0) {
          partial_bytes = available;
          partial_seen = true;
          break;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
      }
      s.abort_connection(); // the client still has bytes in flight
    });

    IpcBackend client(pipe_name);
    require(client.connect(std::chrono::seconds(5)), "uncertain-write client connect");
    require(wait_until([&hello_answered] { return hello_answered.load(); }, kWait),
            "uncertain-write hello answered");
    require(client.session_id() == 9090, "uncertain-write session id cached");

    const auto stimulus = character_stimulus({11, 1, 1}, 21, 'c');
    const BackendBatch batch = client.send(stimulus);
    require(fusion::test::measured_send_matches(batch, true), "Uncertain accounting");
    require(partial_seen.load() && partial_bytes.load() > 0,
            "uncertain-write: server accepted part of the request frame");
    require(batch.disposition != BackendBatch::Disposition::Forward,
            "uncertain write must never Forward");
    require(batch.disposition == BackendBatch::Disposition::Reject,
            "uncertain write -> Reject (non-PASS terminal)");
    require(batch.operations.empty(), "uncertain write -> no operations");
    require(batch.binding == stimulus.binding, "uncertain write -> binding preserved");
    require(batch.stimulus_id == stimulus.stimulus_id, "uncertain write -> stimulus_id preserved");
    require(batch.backend_session_id == 9090, "uncertain write -> session id preserved");
    // The transport drops the connection and the backend stays unhealthy, so the
    // uncertain request is never retried or replayed.
    require(!client.healthy(), "uncertain write marks the client unhealthy");
  }
}

// healthy() is local state only: it must not write a single frame, counted on
// the server side, and must not reach the backend through HostServer.
void test_hostserver_healthy_no_ipc() {
  // Server-side received-frame count on a raw pipe server.
  {
    const auto pipe_name = test_pipe_name(L"healthy-frames");
    RawPipeServer server(pipe_name);
    require(server.create(), "healthy server create");
    std::atomic<int> frames_received{0};
    std::atomic<bool> hello_handled{false};
    server.serve([&](RawPipeServer &s) {
      if (!s.server().wait_for_client(kWait))
        return;
      auto hello = s.server().recv_frame(kWait);
      if (!hello || hello->type != MessageType::HelloRequest)
        return;
      ++frames_received;
      WireFrame response;
      response.type = MessageType::HelloResponse;
      detail::write_u64(response.payload, kTestIncarnation);
      detail::write_u32(response.payload, protocol_version);
      detail::write_u64(response.payload, 7);
      s.server().send_frame(response);
      hello_handled = true;
      while (s.server().client_connected()) {
        auto frame = s.server().recv_frame(std::chrono::milliseconds(0));
        if (!frame)
          break;
        ++frames_received; // any further frame is exactly what must not happen
      }
    });

    {
      IpcBackend client(pipe_name);
      require(client.connect(std::chrono::seconds(5)), "healthy client connect");
      require(wait_until([&hello_handled] { return hello_handled.load(); }, kWait),
              "healthy hello handled");
      const int frames_after_connect = frames_received.load();
      for (int i = 0; i < 5; ++i)
        require(client.healthy(), "healthy() reports local transport state");
      std::this_thread::sleep_for(std::chrono::milliseconds(200));
      require(frames_received.load() == frames_after_connect,
              "healthy() sent no frame (server-side received-frame count unchanged)");
    }
  }

  // HostServer-level: healthy() must not reach the backend either.
  {
    const auto pipe_name = test_pipe_name(L"healthy-hostserver");
    auto backend = std::make_unique<FcitxLikeBackend>();
    FcitxLikeBackend *fake = backend.get();
    RunningHost host(std::move(backend), pipe_name);
    require(host.start(), "healthy hostserver start");
    {
      auto client = connect_client(pipe_name);
      require(client != nullptr, "healthy hostserver connect");
      for (int i = 0; i < 5; ++i)
        require(client->healthy(), "healthy() over a Host connection");
      std::this_thread::sleep_for(std::chrono::milliseconds(100));
      require(fake->call_count == 0, "healthy() performed no backend call");
    }
    host.stop_and_join();
  }
}

// stop() must wake the accept loop, disconnect live clients and join every
// connection thread: no hang, and no thread left that could touch the backend.
void test_hostserver_shutdown() {
  // No client at all.
  {
    const auto pipe_name = test_pipe_name(L"shutdown-idle");
    auto backend = std::make_unique<FcitxLikeBackend>();
    RunningHost host(std::move(backend), pipe_name);
    require(host.start(), "shutdown idle start");
    std::this_thread::sleep_for(std::chrono::milliseconds(100)); // let it block on the pipe
    const auto begin = std::chrono::steady_clock::now();
    host.stop_and_join();
    require(std::chrono::steady_clock::now() - begin < std::chrono::seconds(5),
            "stop() unblocked the idle accept loop without hanging");
  }

  // Connected but idle client: the connection thread is blocked in a receive.
  {
    const auto pipe_name = test_pipe_name(L"shutdown-connected");
    auto backend = std::make_unique<FcitxLikeBackend>();
    FcitxLikeBackend *fake = backend.get();
    RunningHost host(std::move(backend), pipe_name);
    require(host.start(), "shutdown connected start");
    {
      auto client = connect_client(pipe_name);
      require(client != nullptr, "shutdown connected client");
      require(client->bind(Binding{1, 1, 1}), "shutdown connected bind");
      const auto begin = std::chrono::steady_clock::now();
      host.stop_and_join();
      require(std::chrono::steady_clock::now() - begin < std::chrono::seconds(5),
              "stop() with a live client did not hang");
      require(wait_until([fake] { return fake->bound_count() == 0; }, std::chrono::seconds(5)),
              "stop() unbound the live client's contexts");
      require(fake->contention_count == 0, "stop() caused no backend contention");
    }
  }

  // Repeated stop() (also the destructor path) stays safe.
  {
    const auto pipe_name = test_pipe_name(L"shutdown-twice");
    auto backend = std::make_unique<FcitxLikeBackend>();
    RunningHost host(std::move(backend), pipe_name);
    require(host.start(), "shutdown twice start");
    host.server().stop();
    host.server().stop();
    host.stop_and_join();
  }
}

// Completed connections must be released during normal operation instead of
// accumulating until Host shutdown: the retained tracked-connection count stays
// bounded by the live connections (plus at most the one that finished last),
// however many connect/disconnect cycles the Host has served.
void test_hostserver_connection_reaping() {
  const auto pipe_name = test_pipe_name(L"reaping");
  auto backend = std::make_unique<FcitxLikeBackend>();
  FcitxLikeBackend *fake = backend.get();
  RunningHost host(std::move(backend), pipe_name);
  require(host.start(), "reaping start");

  constexpr int kBatch = 6;
  const auto run_cycles = [&](int first) {
    for (int i = first; i < first + kBatch; ++i) {
      auto client = connect_client(pipe_name);
      require(client != nullptr, "reaping client connect");
      // A live connection is tracked and must not be reaped.
      require(wait_until([&host] { return host.server().tracked_connection_count() == 1; }, kWait),
              "live connection is the only tracked connection");
      const Binding binding{static_cast<std::uint64_t>(100 + i), 1, 1};
      require(client->bind(binding), "reaping bind");
      const BackendBatch batch = client->send(character_stimulus(binding, 5 + i, 'a'));
      require(batch.disposition == BackendBatch::Disposition::Consumed,
              "live connection is still served");
      client.reset(); // disconnect: the connection thread finishes on its own
      require(wait_until([fake] { return fake->bound_count() == 0; }, kWait),
              "disconnected connection unbound its context");
      // live 0 + at most the connection that just completed: the count must not
      // grow with the number of historical connections.
      require(host.server().tracked_connection_count() <= 2,
              "completed connections do not accumulate");
    }
  };

  DWORD handles_before = 0;
  DWORD handles_middle = 0;
  DWORD handles_after = 0;
  GetProcessHandleCount(GetCurrentProcess(), &handles_before);
  run_cycles(0);
  GetProcessHandleCount(GetCurrentProcess(), &handles_middle);
  run_cycles(kBatch);
  GetProcessHandleCount(GetCurrentProcess(), &handles_after);
  std::printf("  reaping: %d cycles in %d batches, tracked=%zu handles %lu -> %lu -> %lu\n",
              2 * kBatch, 2, host.server().tracked_connection_count(), handles_before,
              handles_middle, handles_after);
  // A second batch of the same size must not consume more resources than the
  // first: that is what distinguishes reaping from retaining every connection.
  require(handles_after <= handles_middle + 3,
          "connection resources do not grow with further connect/disconnect cycles");
  require(fake->bound_count() == 0, "no context left bound after the cycles");
  require(fake->contention_count == 0, "no admission contention during reaping");

  // A live connection at stop() time is still disconnected and joined, and the
  // reaping path leaves nothing behind.
  {
    auto client = connect_client(pipe_name);
    require(client != nullptr, "reaping stop client");
    require(client->bind(Binding{777, 1, 1}), "reaping stop bind");
    host.stop_and_join();
    require(wait_until([fake] { return fake->bound_count() == 0; }, kWait),
            "stop() unbound the live connection");
    require(host.server().tracked_connection_count() == 0,
            "stop() released every tracked connection");
    host.server().stop(); // repeated stop stays safe
  }
}

void test_settings_host() {
  const auto pipe_name = test_pipe_name(L"settings-control");
  auto backend = std::make_unique<FcitxLikeBackend>();
  FcitxLikeBackend *fake = backend.get();
  RunningHost host(std::move(backend), pipe_name);
  require(host.start(), "settings Host start");

  auto send_one = [&](MessageType type, const std::vector<std::uint8_t> &payload) {
    PipeClient client(pipe_name);
    std::uint64_t incarnation = 0;
    SettingsStatus hello_status = SettingsStatus::Error;
    const auto deadline = std::chrono::steady_clock::now() + kWait;
    bool connected = false;
    while (!connected && std::chrono::steady_clock::now() < deadline) {
      connected = connect_settings_client(client, protocol_version, settings_api_version,
                                          incarnation, hello_status);
      if (!connected)
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }
    require(connected && hello_status == SettingsStatus::Ok && incarnation != 0,
            "settings API capability handshake succeeds");
    auto reply = settings_request(client, type, payload, incarnation);
    require(reply.has_value(), "settings request receives an incarnation-fenced reply");
    return std::move(*reply);
  };

  // The settings extension coexists with a same-version TIP client that
  // sends only the original Hello/Bind/Send messages.
  auto old_tip = connect_client(pipe_name);
  require(old_tip != nullptr, "same-version TIP client connects alongside settings");
  const Binding binding{73, 1, 1};
  require(old_tip->bind(binding), "same-version TIP Bind still succeeds");
  auto batch = old_tip->send(character_stimulus(binding, 1, 'a'));
  require(batch.disposition == BackendBatch::Disposition::Consumed,
          "same-version TIP Send still succeeds after the settings extension");

  // The settings handshake reports protocol/API incompatibility distinctly.
  {
    PipeClient client(pipe_name);
    std::uint64_t incarnation = 0;
    SettingsStatus status = SettingsStatus::Ok;
    require(connect_settings_client(client, protocol_version + 1, settings_api_version,
                                    incarnation, status),
            "settings protocol mismatch receives a bounded response");
    require(status == SettingsStatus::VersionMismatch,
            "settings protocol mismatch is explicit");
  }
  {
    PipeClient client(pipe_name);
    std::uint64_t incarnation = 0;
    SettingsStatus status = SettingsStatus::Ok;
    require(connect_settings_client(client, protocol_version, settings_api_version + 1,
                                    incarnation, status),
            "settings API mismatch receives a bounded response");
    require(status == SettingsStatus::VersionMismatch,
            "settings API mismatch is explicit");
  }

  auto get_payload = serialize_settings_get_request("fcitx://config/inputmethod/pinyin");
  auto get_reply = send_one(MessageType::SettingsGetConfigRequest, get_payload);
  detail::Reader get_reader{get_reply.payload.data(), get_reply.payload.size()};
  auto get_status = deserialize_settings_status(get_reader);
  SettingsSnapshot snapshot;
  require(get_status && get_status->status == SettingsStatus::Ok &&
              settings_detail::read_snapshot(get_reader, snapshot) && get_reader.at_end() &&
              snapshot.values.entries.at("PageSize").scalar == "7" &&
              snapshot.values.entries.at("FutureOption").scalar == "keep-me" &&
              snapshot.types.size() == 1 && snapshot.types[0].options.size() == 3,
          "GetConfig delivers dynamic values and official-schema-shaped metadata");

  SettingsValue requested = SettingsValue::object();
  requested.entries.emplace("PageSize", SettingsValue::string("9"));
  std::vector<std::uint8_t> set_payload;
  require(serialize_settings_set_request(set_payload,
                                         "fcitx://config/inputmethod/pinyin", requested),
          "SetConfig request serialization");
  auto set_reply = send_one(MessageType::SettingsSetConfigRequest, set_payload);
  detail::Reader set_reader{set_reply.payload.data(), set_reply.payload.size()};
  auto set_status = deserialize_settings_status(set_reader);
  SettingsSnapshot applied;
  require(set_status && set_status->status == SettingsStatus::Ok &&
              settings_detail::read_snapshot(set_reader, applied) && set_reader.at_end() &&
              applied.values.entries.at("PageSize").scalar == "9" &&
              applied.values.entries.at("FutureOption").scalar == "keep-me" &&
              fake->settings_set_count == 1,
          "SetConfig is acknowledged only after the backend returns the resulting state");

  // The two settings pages share options but are applied independently. A page that
  // submits only what it changed must not restore a shared value the other page has
  // just written, in either direction.
  const auto apply_delta = [&](const char *uri, const char *key, const char *value) {
    SettingsValue delta = SettingsValue::object();
    delta.entries.emplace(key, SettingsValue::string(value));
    std::vector<std::uint8_t> payload;
    require(serialize_settings_set_request(payload, uri, delta),
            "partial SetConfig request serialization");
    auto reply = send_one(MessageType::SettingsSetConfigRequest, payload);
    detail::Reader reader{reply.payload.data(), reply.payload.size()};
    auto status = deserialize_settings_status(reader);
    SettingsSnapshot snapshot_after;
    require(status && status->status == SettingsStatus::Ok &&
                settings_detail::read_snapshot(reader, snapshot_after) && reader.at_end(),
            "partial SetConfig is acknowledged");
    return snapshot_after;
  };
  const auto shuangpin_delta =
      apply_delta("fcitx://config/inputmethod/shuangpin", "ShuangpinProfile", "MS");
  require(shuangpin_delta.values.entries.at("PageSize").scalar == "9" &&
              shuangpin_delta.values.entries.at("ShuangpinProfile").scalar == "MS" &&
              shuangpin_delta.values.entries.at("FutureOption").scalar == "keep-me" &&
              fake->settings_set_count == 2,
          "a partial apply from the other page preserves the shared value it did not submit");
  require(apply_delta("fcitx://config/inputmethod/shuangpin", "PageSize", "8")
                  .values.entries.at("PageSize")
                  .scalar == "8",
          "the other page can change the shared value");
  const auto pinyin_delta =
      apply_delta("fcitx://config/inputmethod/pinyin", "SpellEnabled", "false");
  require(pinyin_delta.values.entries.at("PageSize").scalar == "8" &&
              pinyin_delta.values.entries.at("SpellEnabled").scalar == "false" &&
              pinyin_delta.values.entries.at("ShuangpinProfile").scalar == "MS" &&
              fake->settings_set_count == 4,
          "the reverse page direction preserves the shared value it did not submit");

  auto selection_reply = send_one(MessageType::SettingsGetSelectionRequest, {});
  detail::Reader selection_reader{selection_reply.payload.data(), selection_reply.payload.size()};
  auto selection_status = deserialize_settings_status(selection_reader);
  SettingsSelection selection;
  require(selection_status && selection_status->status == SettingsStatus::Ok &&
              settings_detail::read_selection(selection_reader, selection) &&
              selection_reader.at_end() && selection.selected == "pinyin" &&
              selection.available.size() == 2,
          "selection reads the Fcitx group state");

  std::vector<std::uint8_t> select_payload;
  detail::write_string(select_payload, "shuangpin");
  auto select_reply = send_one(MessageType::SettingsSelectInputMethodRequest, select_payload);
  detail::Reader select_reader{select_reply.payload.data(), select_reply.payload.size()};
  auto select_status = deserialize_settings_status(select_reader);
  SettingsSelection selected;
  require(select_status && select_status->status == SettingsStatus::Ok &&
              settings_detail::read_selection(select_reader, selected) && select_reader.at_end() &&
              selected.selected == "shuangpin",
          "selection apply returns the Host-accepted current method");

  fake->composition_active = true;
  std::vector<std::uint8_t> busy_select_payload;
  detail::write_string(busy_select_payload, "pinyin");
  auto busy_reply = send_one(MessageType::SettingsSelectInputMethodRequest, busy_select_payload);
  detail::Reader busy_reader{busy_reply.payload.data(), busy_reply.payload.size()};
  auto busy_status = deserialize_settings_status(busy_reader);
  require(busy_status && busy_status->status == SettingsStatus::Busy && busy_reader.at_end(),
          "active composition returns a visible retry condition without switching");
  auto unchanged_reply = send_one(MessageType::SettingsGetSelectionRequest, {});
  detail::Reader unchanged_reader{unchanged_reply.payload.data(), unchanged_reply.payload.size()};
  auto unchanged_status = deserialize_settings_status(unchanged_reader);
  SettingsSelection unchanged;
  require(unchanged_status && unchanged_status->status == SettingsStatus::Ok &&
              settings_detail::read_selection(unchanged_reader, unchanged) &&
              unchanged.selected == "shuangpin",
          "active-composition refusal preserves the selected method");
  fake->composition_active = false;

  // Malformed settings payloads fail closed and never reach the backend.
  {
    PipeClient client(pipe_name);
    std::uint64_t incarnation = 0;
    SettingsStatus status = SettingsStatus::Error;
    require(connect_settings_client(client, protocol_version, settings_api_version,
                                    incarnation, status) && status == SettingsStatus::Ok,
            "malformed-request test handshake");
    const std::vector<std::uint8_t> malformed{0xFF};
    require(client.send_request(MessageType::SettingsSetConfigRequest, malformed) ==
                WriteOutcome::Written,
            "malformed request reached the Host parser");
    require(!client.recv_response(std::chrono::seconds(2)),
            "malformed settings request is disconnected without an apply");
    require(fake->settings_set_count == 4, "malformed request never reached backend apply");
  }
  old_tip.reset();
}

void test_hostserver() {
  test_settings_host();
  test_hostserver_multi_client();
  test_hostserver_transport_failure();
  test_hostserver_healthy_no_ipc();
  test_hostserver_connection_reaping();
  test_hostserver_shutdown();
  std::cout << "PASS HostServer: multi-client remapping, disconnect isolation, transport "
               "failure separation, healthy() no IPC, connection reaping, clean stop/join\n";
}

// Stage 6 WP3 A5: the singleton is claimed before a backend exists, so a Host that
// loses the claim never constructs the engine (and so never loads or saves
// per-user data). The claim is released when the holder goes away.
void test_singleton_claim() {
  const auto pipe_name = test_pipe_name(L"wp3-singleton");
  {
    HostClaim first;
    require(first.acquire(pipe_name), "first claim owns the host name");
    require(first.held(), "claim reports held");
    HostClaim second;
    require(!second.acquire(pipe_name), "a second claim is refused");
    require(!second.held(), "refused claim is not held");
  }
  HostClaim again;
  require(again.acquire(pipe_name), "the claim is released with its holder");
  again.release();
  require(!again.held(), "release drops the claim");

  // The claimed name still serves a real Host (the pipe is created by the accept
  // loop, after the backend is ready).
  const auto host_pipe = test_pipe_name(L"wp3-singleton-host");
  HostClaim claim;
  require(claim.acquire(host_pipe), "host claim");
  auto backend = std::make_unique<FcitxLikeBackend>();
  RunningHost host(std::move(backend), host_pipe);
  require(host.start(), "host starts under the claim");
  auto client = connect_client(host_pipe);
  require(client != nullptr, "client connects");
  require(client->bind(Binding{1, 1, 1}), "bind");
  std::cout << "PASS WP3 singleton: claimed before the backend, second claim refused\n";
}

// Stage 6 WP3: the console control handler may only request the stop; exactly one
// thread (main) performs the ordered shutdown — stop() (end accept loop, disconnect
// and join every connection thread), then shutdown_backend() (destroy the backend),
// then destruction. This drives that sequence with a client connected and watches
// the backend: destroyed exactly once, after every connection thread ended, never
// during a call.
class ShutdownWatchBackend final : public Backend {
public:
  static void reset() {
    destroyed_.store(0);
    destroyed_during_call_.store(false);
    in_call_.store(0);
  }
  static int destroyed() { return destroyed_.load(); }
  static bool destroyed_during_call() { return destroyed_during_call_.load(); }
  static int in_call() { return in_call_.load(); }

  ~ShutdownWatchBackend() override {
    if (in_call_.load() > 0)
      destroyed_during_call_.store(true);
    destroyed_.fetch_add(1);
  }

  bool bind(Binding) override {
    CallGuard guard;
    return true;
  }
  bool reset(Binding) override {
    CallGuard guard;
    return true;
  }
  void unbind(Binding) override { CallGuard guard; }
  bool healthy() const override { return true; }
  std::uint64_t session_id() const override { return 777; }
  BackendBatch send(const BackendStimulus &stimulus) override {
    CallGuard guard;
    return BackendBatch{session_id(), stimulus.binding, stimulus.stimulus_id};
  }

private:
  struct CallGuard {
    CallGuard() { in_call_.fetch_add(1); }
    ~CallGuard() { in_call_.fetch_sub(1); }
  };
  inline static std::atomic<int> in_call_{0};
  inline static std::atomic<int> destroyed_{0};
  inline static std::atomic<bool> destroyed_during_call_{false};
};

void test_shutdown_order() {
  const auto pipe_name = test_pipe_name(L"wp3-shutdown");
  ShutdownWatchBackend::reset();
  {
    auto backend = std::make_unique<ShutdownWatchBackend>();
    HostServer server(std::move(backend), pipe_name);
    require(server.start(), "shutdown start");
    std::thread runner([&server] { server.run(); });
    auto client = connect_client(pipe_name);
    require(client != nullptr, "shutdown client connected");
    require(client->bind(Binding{1, 1, 1}), "shutdown bind");

    // What the console handler does: request the stop from another thread and return
    // without draining, joining or touching the backend.
    const auto begin = std::chrono::steady_clock::now();
    std::thread handler([&server] { server.request_stop(); });
    handler.join();
    require(std::chrono::steady_clock::now() - begin < std::chrono::seconds(2),
            "request_stop returns promptly and does not drain");

    // What main() does, in order, on one thread.
    if (runner.joinable())
      runner.join();
    server.stop();
    require(server.tracked_connection_count() == 0, "no connection thread survives the drain");
    require(ShutdownWatchBackend::in_call() == 0, "no backend call is in flight after the drain");
    require(ShutdownWatchBackend::destroyed() == 0,
            "the backend is still alive before its shutdown");
    server.shutdown_backend();
    require(ShutdownWatchBackend::destroyed() == 1, "the backend is destroyed exactly once");
    require(!ShutdownWatchBackend::destroyed_during_call(),
            "the backend is never destroyed during a call");
  }
  require(ShutdownWatchBackend::destroyed() == 1,
          "leaving the scope does not destroy the backend a second time");
  std::cout << "PASS WP3 shutdown: handler requests the stop, one thread drains then destroys the "
               "backend, no connection thread survives\n";
}

// Stage 6 WP4 A2/A6: the named stop event is the non-console way an elevated
// install/upgrade/uninstall asks a running Host for an *orderly* stop. This drives
// the product sequence with a client connected: an outside caller (here the test,
// opening the event by name exactly as the scripts do) signals it, the Host's
// watcher only requests the stop, and the single owning thread still drains before
// the backend is destroyed.
void test_stop_event() {
  const auto pipe_name = test_pipe_name(L"wp4-stop-event");
  const std::wstring scope = L"wp4-stop-event-test";
  ShutdownWatchBackend::reset();

  HostStopEvent stop_event;
  require(stop_event.create(scope), "stop event created");
  require(stop_event.valid(), "stop event is held");
  require(stop_event.name() == std::wstring(L"Local\\FusionHost-stop-") + scope,
          "the stop event is named in Local\\ for the user x session scope");

  // A second Host for the same principal cannot claim the same stop path.
  HostStopEvent second;
  require(!second.create(scope), "a second stop event for the same scope is refused");

  HANDLE exit_complete = CreateEventW(nullptr, TRUE, FALSE, nullptr);
  require(exit_complete != nullptr, "exit signal created");

  {
    auto backend = std::make_unique<ShutdownWatchBackend>();
    HostServer server(std::move(backend), pipe_name);
    require(server.start(), "stop-event start");
    std::thread runner([&server] { server.run(); });
    auto client = connect_client(pipe_name);
    require(client != nullptr, "stop-event client connected");
    require(client->bind(Binding{1, 1, 1}), "stop-event bind");

    // What the Host does: one watcher thread that may only request the stop.
    std::thread watcher([&server, &stop_event, exit_complete] {
      if (wait_for_stop_request(stop_event.handle(), exit_complete))
        server.request_stop();
    });

    // What install.ps1 / uninstall.ps1 do: open the event by name and signal it.
    HANDLE outside = OpenEventW(EVENT_MODIFY_STATE, FALSE, stop_event.name().c_str());
    require(outside != nullptr, "an outside caller opens the stop event by name");
    require(SetEvent(outside) != FALSE, "the outside caller signals the stop event");
    CloseHandle(outside);

    // The signal itself shuts nothing down: the connection is still owned and the
    // backend is untouched until the owning thread performs the ordered shutdown.
    require(wait_until([&server] { return server.tracked_connection_count() == 1; },
                       std::chrono::milliseconds(100)),
            "the connection is still owned after the stop was requested");
    require(ShutdownWatchBackend::destroyed() == 0, "signalling the stop event destroys nothing");

    if (runner.joinable())
      runner.join();
    server.stop();
    require(server.tracked_connection_count() == 0, "no connection thread survives the drain");
    require(ShutdownWatchBackend::destroyed() == 0,
            "the backend is still alive before its shutdown");
    server.shutdown_backend();
    require(ShutdownWatchBackend::destroyed() == 1, "the backend is destroyed exactly once");
    require(!ShutdownWatchBackend::destroyed_during_call(),
            "the backend is never destroyed during a call");

    SetEvent(exit_complete);
    watcher.join();
  }
  CloseHandle(exit_complete);
  require(ShutdownWatchBackend::destroyed() == 1,
          "leaving the scope does not destroy the backend a second time");
  std::cout << "PASS WP4 stop event: an outside caller signals it by name, the watcher only "
               "requests the stop, one thread drains then destroys the backend\n";
}

// Stage 6 WP4: a logoff/shutdown can still be cancelled *after* WM_QUERYENDSESSION
// (an application asks to save and the user cancels), so that message must not stop
// the Host — a Host that stopped there would stay gone until the next logon. Only
// WM_ENDSESSION with wParam TRUE means the session is really ending; it requests the
// stop and waits, bounded, for the ordered shutdown.
//
// R34: this decision does not make the Host survive a *cancelled* end — Windows delivers
// ENDSESSION(TRUE) before the Cancel takes effect, and restarting afterwards is the
// scheduled task's event trigger. What is tested here is only the decision itself, plus
// the external WM_CLOSE case: before the exit it must request the stop and keep the
// window, after the exit it must close it.
void test_session_end() {
  HANDLE exit_complete = CreateEventW(nullptr, TRUE, FALSE, nullptr);
  require(exit_complete != nullptr, "session-end exit signal created");
  int requests = 0;
  constexpr unsigned long timeout_ms = 300;
  fusion::ipc::SessionEndHandler handler([&requests](const char *) { requests++; }, exit_complete,
                                         timeout_ms);

  require(fusion::ipc::SessionEndHandler::handles(WM_QUERYENDSESSION), "query-end is handled");
  require(fusion::ipc::SessionEndHandler::handles(WM_ENDSESSION), "end-session is handled");
  require(!fusion::ipc::SessionEndHandler::handles(WM_CLOSE), "window close is not a session end");

  // A logoff that may still be cancelled: the query is answered TRUE, nothing stops.
  require(handler.handle(WM_QUERYENDSESSION, 0) == TRUE, "WM_QUERYENDSESSION answers TRUE");
  require(requests == 0, "WM_QUERYENDSESSION does not stop the Host");

  // WM_ENDSESSION(FALSE): the session end was cancelled after the query.
  require(handler.handle(WM_ENDSESSION, FALSE) == 0, "WM_ENDSESSION(FALSE) returns 0");
  require(requests == 0, "a cancelled session end does not stop the Host");

  // WM_ENDSESSION(TRUE): the session is ending. One request, then a bounded wait.
  const auto begin = std::chrono::steady_clock::now();
  require(handler.handle(WM_ENDSESSION, TRUE) == 0, "WM_ENDSESSION(TRUE) returns 0");
  const auto waited = std::chrono::steady_clock::now() - begin;
  require(requests == 1, "WM_ENDSESSION(TRUE) requests the stop exactly once");
  require(waited >= std::chrono::milliseconds(timeout_ms - 100),
          "WM_ENDSESSION(TRUE) waits for the ordered exit, bounded");

  // With the exit already signalled the same call returns at once.
  SetEvent(exit_complete);
  const auto again = std::chrono::steady_clock::now();
  require(handler.handle(WM_ENDSESSION, TRUE) == 0, "WM_ENDSESSION(TRUE) again returns 0");
  require(std::chrono::steady_clock::now() - again < std::chrono::milliseconds(timeout_ms - 100),
          "a finished exit releases the wait immediately");
  require(requests == 2, "each WM_ENDSESSION(TRUE) requests the stop once");

  // R34: a WM_CLOSE from outside (taskkill without /f) must not remove the Host's only
  // logoff/shutdown path. Before main() has finished it requests the same orderly stop
  // and the window is kept; after the exit it is main()'s own close and the window goes.
  {
    HANDLE close_exit = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    require(close_exit != nullptr, "close-test exit signal created");
    int close_requests = 0;
    fusion::ipc::SessionEndHandler close_handler(
        [&close_requests](const char *) { close_requests++; }, close_exit, timeout_ms);
    require(close_handler.close_keeps_window(),
            "an external WM_CLOSE keeps the window before the exit");
    require(close_requests == 1, "an external WM_CLOSE requests the orderly stop");
    SetEvent(close_exit);
    require(!close_handler.close_keeps_window(), "after the exit, WM_CLOSE closes the window");
    require(close_requests == 1, "the close after the exit requests nothing more");
    CloseHandle(close_exit);
  }

  CloseHandle(exit_complete);
  std::cout << "PASS WP4 session end: a query or a cancelled end stops nothing, only "
               "WM_ENDSESSION(TRUE) requests the stop and waits, bounded; an external "
               "WM_CLOSE before the exit requests the same stop instead of removing the "
               "window\n";
}

// ---------------------------------------------------------------------------
// R30: the opt-in Host diagnostic log
// ---------------------------------------------------------------------------
//
// The module keeps process-wide state, so the paths run in order in this one
// process: off, opt-in, redaction, size cap, retention. %LOCALAPPDATA% is
// redirected to a private root, so the real profile is never touched.

namespace host_diag_test {

bool exists(const std::string &path) {
  return GetFileAttributesA(path.c_str()) != INVALID_FILE_ATTRIBUTES;
}

std::string read_all(const std::string &path) {
  std::ifstream input(path, std::ios::binary);
  return std::string((std::istreambuf_iterator<char>(input)), {});
}

unsigned long long size_of(const std::string &path) {
  WIN32_FILE_ATTRIBUTE_DATA data{};
  if (!GetFileAttributesExA(path.c_str(), GetFileExInfoStandard, &data))
    return 0;
  ULARGE_INTEGER value{};
  value.LowPart = data.nFileSizeLow;
  value.HighPart = data.nFileSizeHigh;
  return value.QuadPart;
}

void write_text(const std::string &path, const std::string &text) {
  std::ofstream output(path, std::ios::binary | std::ios::trunc);
  output << text;
}

// Gives a fixture an age so retention has a defined order.
void set_age_hours(const std::string &path, int hours) {
  HANDLE file = CreateFileA(path.c_str(), FILE_WRITE_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_WRITE,
                            nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
  require(file != INVALID_HANDLE_VALUE, "open a retention fixture");
  FILETIME now{};
  GetSystemTimeAsFileTime(&now);
  ULARGE_INTEGER value{};
  value.LowPart = now.dwLowDateTime;
  value.HighPart = now.dwHighDateTime;
  value.QuadPart -= static_cast<unsigned long long>(hours) * 3600ull * 10000000ull;
  FILETIME stamp{};
  stamp.dwLowDateTime = value.LowPart;
  stamp.dwHighDateTime = value.HighPart;
  SetFileTime(file, nullptr, nullptr, &stamp);
  CloseHandle(file);
}

int count_logs(const std::string &directory) {
  WIN32_FIND_DATAA data{};
  HANDLE find = FindFirstFileA((directory + "\\fusion-host-*.log").c_str(), &data);
  if (find == INVALID_HANDLE_VALUE)
    return 0;
  int count = 0;
  do {
    if ((data.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) == 0)
      ++count;
  } while (FindNextFileA(find, &data) != 0);
  FindClose(find);
  return count;
}

void remove_tree(const std::string &directory) {
  WIN32_FIND_DATAA data{};
  HANDLE find = FindFirstFileA((directory + "\\*").c_str(), &data);
  if (find != INVALID_HANDLE_VALUE) {
    do {
      if (std::strcmp(data.cFileName, ".") == 0 || std::strcmp(data.cFileName, "..") == 0)
        continue;
      const std::string child = directory + "\\" + data.cFileName;
      if ((data.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0)
        remove_tree(child);
      else
        DeleteFileA(child.c_str());
    } while (FindNextFileA(find, &data) != 0);
    FindClose(find);
  }
  RemoveDirectoryA(directory.c_str());
}

} // namespace host_diag_test

void test_host_diag() {
  namespace diag = fusion::host::diag;
  using namespace host_diag_test;

  char temp[MAX_PATH]{};
  require(GetTempPathA(MAX_PATH, temp) != 0, "GetTempPath failed");
  const std::string root =
      std::string(temp) + "fusion-host-diag-" + std::to_string(GetCurrentProcessId());
  const std::string retention_root = root + "-retention";
  remove_tree(root);
  remove_tree(retention_root);
  require(CreateDirectoryA(root.c_str(), nullptr) != 0, "create the diagnostic test root");
  require(SetEnvironmentVariableA("LOCALAPPDATA", root.c_str()) != 0, "redirect LOCALAPPDATA");
  const std::string directory = root + "\\fusion-host";
  const std::string file =
      directory + "\\fusion-host-" + std::to_string(GetCurrentProcessId()) + ".log";

  // 1. Off by default: no directory, no file, no work.
  diag::reset_for_tests();
  SetEnvironmentVariableA("FUSION_HOST_DIAGNOSTICS", nullptr);
  diag::initialize();
  require(!diag::enabled(), "the Host log is on without the opt-in");
  diag::event("off_probe", "x=1");
  require(!exists(directory), "a directory was created while the log was off");
  std::cout << "PASS R30 host diag: off by default (no directory, no file)\n";

  // 2. Opt-in (case-insensitive), file created at startup.
  diag::reset_for_tests();
  SetEnvironmentVariableA("FUSION_HOST_DIAGNOSTICS", "On");
  diag::initialize();
  require(diag::enabled(), "the opt-in did not enable the Host log");
  require(exists(file), "the log file was not created at startup");
  diag::event("startup_probe", "x=1");
  std::string contents = read_all(file);
  require(contents.find("startup_probe x=1") != std::string::npos, "the startup event is missing");
  require(contents.rfind("ts=", 0) == 0, "the line format does not start with ts=");
  require(contents.find("pid=" + std::to_string(GetCurrentProcessId())) != std::string::npos,
          "the line format does not carry the pid");
  std::cout << "PASS R30 host diag: opt-in creates the file with the expected startup line\n";

  // 3. Privacy markers are redacted.
  diag::event("policy_probe", "vk=0x41 text=secret");
  contents = read_all(file);
  require(contents.find("policy_probe privacy=redacted") != std::string::npos,
          "a marker-bearing detail was not redacted");
  require(contents.find("vk=") == std::string::npos, "key data reached the Host log");
  std::cout << "PASS R30 host diag: privacy markers are redacted\n";

  // R52: the engine-state line the Host adds for a context has to survive that same policy. It
  // names an input method (configuration) and a context id, never what was typed, so writing it
  // verbatim is what this check settles — and the line the TIP cannot produce is here, not in
  // the TIP's own privacy test.
  diag::event("ENGINE_STATE", "active=1 im=pinyin cid=7 owner=4000 after=mod-release");
  contents = read_all(file);
  require(contents.find("ENGINE_STATE active=1 im=pinyin cid=7 owner=4000 after=mod-release") !=
              std::string::npos,
          "the engine-state line was redacted or missing");
  std::cout << "PASS R52 host diag: the engine-state line is written content-free\n";

  // 4. Size cap: the file is recreated empty once it reaches the bound.
  diag::event("before_cap", "x=1");
  const std::string filler(900, 'a');
  for (int i = 0; i < 3000; ++i)
    diag::event("cap_probe", ("pad=" + filler).c_str());
  const unsigned long long capped = size_of(file);
  require(capped > 0 && capped <= diag::kMaxFileBytes, "the Host log exceeded its bound");
  contents = read_all(file);
  require(contents.find("before_cap") == std::string::npos, "the log was not truncated at the cap");
  require(contents.find("cap_probe") != std::string::npos, "the log stopped writing after the cap");
  std::cout << "PASS R30 host diag: the size cap truncates and keeps writing (" << capped
            << " bytes)\n";

  // 5. Retention: the newest four old files stay, older ones go, nothing else is touched.
  require(CreateDirectoryA(retention_root.c_str(), nullptr) != 0, "create the retention root");
  require(SetEnvironmentVariableA("LOCALAPPDATA", retention_root.c_str()) != 0,
          "redirect LOCALAPPDATA");
  const std::string retention_directory = retention_root + "\\fusion-host";
  require(CreateDirectoryA(retention_directory.c_str(), nullptr) != 0,
          "create the retention log directory");
  for (int i = 0; i < 7; ++i) {
    const std::string path = retention_directory + "\\fusion-host-90" + std::to_string(i) + ".log";
    write_text(path, "old\n");
    set_age_hours(path, 7 - i); // ...-900 is the oldest, ...-906 the newest
  }
  const std::string other = retention_directory + "\\keepme.txt";
  write_text(other, "not a log\n");
  diag::reset_for_tests();
  diag::initialize();
  require(diag::enabled(), "the opt-in was lost across the reset");
  require(count_logs(retention_directory) == diag::kRetentionFiles,
          "retention did not keep five files");
  require(!exists(retention_directory + "\\fusion-host-900.log") &&
              !exists(retention_directory + "\\fusion-host-901.log") &&
              !exists(retention_directory + "\\fusion-host-902.log"),
          "retention did not delete the oldest files");
  require(exists(retention_directory + "\\fusion-host-906.log"), "retention deleted a newest file");
  require(exists(other), "retention touched a file that is not a Host log");
  std::cout << "PASS R30 host diag: retention keeps the newest five and nothing else\n";

  diag::reset_for_tests();
  SetEnvironmentVariableA("FUSION_HOST_DIAGNOSTICS", nullptr);
  remove_tree(root);
  remove_tree(retention_root);
}

} // namespace

// ---------------------------------------------------------------------------
// Layer 3: Full integration test (FUSION_TIP_IPC build only)
// ---------------------------------------------------------------------------

#ifdef FUSION_TIP_IPC
void test_integration() {
  // Check if we should skip.
  if (std::getenv("FUSION_STAGE4A_SKIP_INTEGRATION")) {
    std::cout << "SKIP integration (FUSION_STAGE4A_SKIP_INTEGRATION set)\n";
    return;
  }

  // These assertions type into whichever Host owns the endpoint they connect to,
  // so this mode must never fall back to the default endpoint: that one belongs to
  // the installed product Host and to the user's live configuration and learning
  // data. A CTest process cannot isolate a Host it did not start — an environment
  // variable set here would not reach one — so an explicit isolated endpoint is
  // required, and its absence skips instead of connecting.
  const char *configured = std::getenv("FUSION_STAGE4A_INTEGRATION_PIPE");
  if (configured == nullptr || *configured == '\0') {
    std::cout << "SKIP integration (FUSION_STAGE4A_INTEGRATION_PIPE not set; the production "
                 "endpoint is never used)\n";
    return;
  }
  const std::wstring endpoint = wide_from_utf8(configured);
  const std::wstring isolated = logical_pipe_name(endpoint);
  if (isolated.empty()) {
    throw std::runtime_error(
        "integration: FUSION_STAGE4A_INTEGRATION_PIPE is not a single pipe name");
  }
  // Refused before the first request: the caller asked for an isolated run and got
  // the live endpoint, which is the one case where connecting would corrupt state
  // outside this test.
  if (is_production_endpoint(endpoint)) {
    throw std::runtime_error(
        "integration: refusing the production endpoint; set FUSION_STAGE4A_INTEGRATION_PIPE "
        "to the isolated Host's pipe");
  }

  // IpcBackend hands the name straight to CreateFileW, so it needs the Win32 device
  // path. Add it to the validated logical name.
  const std::wstring device_path = std::wstring(pipe_device_path_prefix) + isolated;
  auto backend = make_ipc_backend(device_path, std::chrono::milliseconds(2000));
  if (!backend) {
    std::fprintf(stderr, "FAIL integration: no FusionHost is listening on the isolated endpoint\n");
    std::fprintf(stderr, "  Start an isolated Host on %ls, or set "
                         "FUSION_STAGE4A_SKIP_INTEGRATION=1 to skip.\n",
                 isolated.c_str());
    throw std::runtime_error("integration: isolated FusionHost not reachable");
  }
  require(backend->healthy(), "integration healthy");

  SemanticController controller(901, 64, *backend);
  Binding binding{901, 1, 1};

  // Type "nihao" and verify preedit
  std::string expected_preedit;
  for (char c : std::string("nihao")) {
    auto d = controller.begin_key(physical(c), true);
    require(d.eaten && d.backend_session_id &&
                d.route != SemanticDecision::Route::CancelledRecovery,
            "integration Pinyin key did not reach Fcitx");
    for (const auto &work : d.frontend) {
      if (work.operation.type == BackendOperation::Type::SetPreedit) {
        expected_preedit = work.operation.text;
        controller.settle_state(work.key, EditResult::AppliedReadback);
      } else if (work.operation.type == BackendOperation::Type::CommitText) {
        auto ticket = controller.open_effect(work.key);
        require(ticket.has_value(), "integration EFFECT ticket");
        controller.settle_effect(*ticket, EditResult::AppliedReadback);
      }
    }
  }
  require(!expected_preedit.empty(), "integration nihao preedit");

  // Space to commit
  auto space_action = translate_key(0x20, false, false, false);
  auto d = controller.begin_key(space_action, true);
  require(d.eaten && d.backend_session_id, "integration space");
  std::string committed;
  for (const auto &work : d.frontend) {
    if (work.operation.type == BackendOperation::Type::CommitText) {
      committed += work.operation.text;
      auto ticket = controller.open_effect(work.key);
      require(ticket.has_value(), "integration commit ticket");
      controller.settle_effect(*ticket, EditResult::AppliedReadback);
    } else if (work.operation.type == BackendOperation::Type::SetPreedit) {
      controller.settle_state(work.key, EditResult::AppliedReadback);
    }
  }
  require(committed == "你好", "integration nihao+space commit");

  // Stage 5 discriminating real-engine evidence: start a fresh composition and
  // select a projected candidate. The commit must be the candidate page's OWN
  // text, proving selection goes through Backend::select() rather than a synthetic
  // numeric candidate key, and that the real pinyin page survives the v3 IPC wire.
  for (char c : std::string("nihao")) {
    auto k = controller.begin_key(physical(c), true);
    require(k.route != SemanticDecision::Route::CancelledRecovery,
            "integration second-round pinyin key reached Fcitx");
    for (const auto &work : k.frontend) {
      if (work.operation.type == BackendOperation::Type::CommitText) {
        auto ticket = controller.open_effect(work.key);
        if (ticket)
          controller.settle_effect(*ticket, EditResult::AppliedReadback);
      } else if (work.operation.type == BackendOperation::Type::SetPreedit) {
        controller.settle_state(work.key, EditResult::AppliedReadback);
      }
    }
  }
  const auto projected = controller.displayed_page();
  require(projected.has_value() && !projected->entries.empty(),
          "integration real engine projected a non-empty candidate page over IPC");
  std::int32_t pick = -1;
  std::string pick_text;
  for (std::size_t i = 0; i < projected->entries.size(); ++i) {
    if (projected->entries[i].placeholder || projected->entries[i].text.empty())
      continue;
    pick = static_cast<std::int32_t>(i);
    pick_text = projected->entries[i].text;
    break;
  }
  require(pick >= 0, "integration candidate page had a selectable entry");
  auto sel = controller.begin_candidate_action(CandidateAction::Select, pick);
  require(sel.route == SemanticDecision::Route::Effect,
          "integration candidate select routed to an EFFECT");
  std::string selected_commit;
  for (const auto &work : sel.frontend) {
    if (work.operation.type == BackendOperation::Type::CommitText) {
      selected_commit += work.operation.text;
      auto ticket = controller.open_effect(work.key);
      require(ticket.has_value(), "integration candidate select EFFECT ticket");
      controller.settle_effect(*ticket, EditResult::AppliedReadback);
    } else if (work.operation.type == BackendOperation::Type::SetPreedit) {
      controller.settle_state(work.key, EditResult::AppliedReadback);
    }
  }
  require(!selected_commit.empty() && selected_commit == pick_text,
          "integration candidate select committed the projected entry's own text");
  std::cout << "PASS integration candidate select committed the projected candidate\n";

  controller.destroy();
  std::cout << "PASS integration with real Fcitx over IPC\n";
}

// R58: a Host extracted from the package, started with FUSION_FCITX_SKIP_USER_PATH=1,
// must rank with the package's own language model. The first-run group is Pinyin, so
// this selects Shuangpin through the existing settings protocol, then checks the
// first candidate for two Ziranma words. The package and the Host log are prepared
// and checked by the driver; this mode asserts the engine result over IPC.
const char *writable_test_pipe() {
  return std::getenv("FUSION_STAGE4A_INTEGRATION_PIPE");
}

void test_custom_phrase_typing() {
  const char *configured = writable_test_pipe();
  if (configured == nullptr || !std::string_view(configured).starts_with("phrase-r66-") ||
      is_production_endpoint(wide_from_utf8(configured))) {
    throw std::runtime_error("custom phrase typing requires a writable isolated test endpoint");
  }
  const std::wstring device = std::wstring(pipe_device_path_prefix) + wide_from_utf8(configured);
  auto backend = make_ipc_backend(device, std::chrono::milliseconds(2000));
  require(backend && backend->healthy(), "custom phrase typing uses the packaged Host");
  const auto before = backend->link_status().host_incarnation;

  const auto request = [&](MessageType type, MessageType response,
                           const std::vector<std::uint8_t> &payload, SettingsStatus expected) {
    PipeClient client(device);
    std::uint64_t incarnation = 0;
    SettingsStatus handshake = SettingsStatus::Error;
    require(connect_settings_client(client, protocol_version, settings_api_version, incarnation, handshake) &&
                handshake == SettingsStatus::Ok && incarnation == before,
            "custom phrase settings handshake uses the same Host as typing");
    auto reply = settings_request(client, type, payload, incarnation);
    require(reply && reply->type == response, "Host returned the custom phrase response");
    detail::Reader reader{reply->payload.data(), reply->payload.size()};
    const auto status = deserialize_settings_status(reader, true);
    require(status && status->status == expected,
            status ? status->error.c_str() : "custom phrase response has no status");
    CustomPhraseSnapshot snapshot;
    if (expected == SettingsStatus::Ok) {
      const auto revision = reader.read_string();
      const auto noncanonical = reader.read_u8();
      require(revision && noncanonical && settings_detail::read_custom_phrase_rows(reader, snapshot.rows),
              "Host returned a structured phrase snapshot");
      snapshot.revision = *revision;
    }
    return snapshot;
  };

  const auto load = [&] {
    return request(MessageType::SettingsReadCustomPhrasesRequest, MessageType::SettingsReadCustomPhrasesResponse,
                   {}, SettingsStatus::Ok);
  };
  const auto save = [&](const std::string &revision, const CustomPhraseRow &row,
                        SettingsStatus expected = SettingsStatus::Ok) {
    std::vector<std::uint8_t> payload;
    require(settings_detail::write_string(payload, revision) &&
                settings_detail::write_custom_phrase_rows(payload, {row}),
            "fixture request fits the phrase bounds");
    return request(MessageType::SettingsSaveCustomPhrasesRequest, MessageType::SettingsSaveCustomPhrasesResponse,
                   payload, expected);
  };
  const auto initial = load();
  require(initial.rows.empty(), "typing fixture starts with no phrases");
  CustomPhraseRow phrase{"nihao", 1, "云舟短语验收", true};
  const auto saved = save(initial.revision, phrase);

  SemanticController controller(906, 64, *backend);
  const auto dispatch = [&](const KeyAction &key) {
    const auto result = controller.begin_key(key, true);
    require(result.eaten && result.backend_session_id, "typing fixture reached the backend");
    std::string committed;
    for (const auto &work : result.frontend) {
      if (work.operation.type == BackendOperation::Type::SetPreedit) {
        controller.settle_state(work.key, EditResult::AppliedReadback);
      } else if (work.operation.type == BackendOperation::Type::CommitText) {
        committed += work.operation.text;
        if (const auto ticket = controller.open_effect(work.key))
          controller.settle_effect(*ticket, EditResult::AppliedReadback);
      }
    }
    return committed;
  };
  const auto type = [&] {
    for (const auto character : std::string_view("nihao"))
      dispatch(physical(character));
  };
  const auto space = translate_key(0x20, false, false, false);
  type();
  auto page = controller.displayed_page();
  require(page && !page->entries.empty() && page->entries.front().text == phrase.value,
          "an enabled custom phrase appears as the first candidate");
  const auto committed = dispatch(space);
  require(committed == phrase.value, "the first candidate commits the exact saved phrase");

  type();
  phrase.enabled = false;
  (void)save(saved.revision, phrase, SettingsStatus::Busy);
  require(load().revision == saved.revision, "Busy keeps the committed file revision");
  dispatch(translate_key(0x1b, false, false, false));
  require(save(saved.revision, phrase).rows == std::vector<CustomPhraseRow>{phrase},
          "the same draft succeeds after the composition ends");

  type();
  page = controller.displayed_page();
  require(page && !page->entries.empty(), "ordinary Pinyin still produces candidates");
  require(std::ranges::none_of(page->entries, [&](const auto &entry) { return entry.text == phrase.value; }),
          "disabled custom phrase disappears from the candidate page");
  const auto disabled_commit = dispatch(space);
  require(disabled_commit != phrase.value, "a disabled phrase is not committed");
  const auto after = backend->link_status().host_incarnation;
  require(before != 0 && before == after, "the packaged Host incarnation did not change");
  controller.destroy();

  std::cout << "Custom phrase typing: 9 behavior checks passed\n"
            << "host incarnation before=" << before << " after=" << after
            << "\nenabled candidate and commit=" << committed
            << "\ndisabled absent; ordinary commit=" << disabled_commit << "\n";
}

void test_relocated() {
  if (std::getenv("FUSION_STAGE4A_SKIP_INTEGRATION")) {
    std::cout << "SKIP relocated (FUSION_STAGE4A_SKIP_INTEGRATION set)\n";
    return;
  }
  const char *configured = std::getenv("FUSION_STAGE4A_INTEGRATION_PIPE");
  if (configured == nullptr || *configured == '\0') {
    std::cout << "SKIP relocated (FUSION_STAGE4A_INTEGRATION_PIPE not set)\n";
    return;
  }
  const std::wstring endpoint = wide_from_utf8(configured);
  const std::wstring isolated = logical_pipe_name(endpoint);
  if (isolated.empty() || is_production_endpoint(endpoint)) {
    throw std::runtime_error("relocated: refusing an invalid or production endpoint");
  }
  const std::wstring device_path = std::wstring(pipe_device_path_prefix) + isolated;

  // Choose Shuangpin through the settings protocol. The package's owner profile is
  // Shuangpin, but FUSION_FCITX_SKIP_USER_PATH=1 has no profile, so the Host's
  // first-run group is Pinyin. The list API makes the first enabled method the one
  // in use, which is the public in-memory way to choose a scheme without writing a
  // profile; the single-select API leaves the marked off slot untouched when its
  // name already matches, so it cannot switch this group.
  PipeClient settings_client(device_path);
  std::uint64_t incarnation = 0;
  SettingsStatus handshake = SettingsStatus::Error;
  require(connect_settings_client(settings_client, protocol_version, settings_api_version,
                                  incarnation, handshake) &&
              handshake == SettingsStatus::Ok,
          "relocated settings handshake");
  std::vector<std::uint8_t> list_payload =
      serialize_settings_set_im_list_request({"shuangpin", "pinyin"});
  require(!list_payload.empty(), "relocated list request serializes");
  auto list_reply = settings_request(settings_client, MessageType::SettingsSetImListRequest,
                                     list_payload, incarnation);
  require(list_reply.has_value(), "relocated list request returned a reply");
  detail::Reader list_reader{list_reply->payload.data(), list_reply->payload.size()};
  auto list_status = deserialize_settings_status(list_reader);
  ImList applied;
  require(list_status && list_status->status == SettingsStatus::Ok &&
              settings_detail::read_im_list(list_reader, applied) && list_reader.at_end(),
          "relocated settings accepted the Shuangpin list");
  require(!applied.enabled.empty() && applied.enabled.front() == "shuangpin",
          "relocated Shuangpin is first in the enabled list");

  auto backend = make_ipc_backend(device_path, std::chrono::milliseconds(2000));
  require(backend != nullptr && backend->healthy(), "relocated semantic link");
  SemanticController controller(902, 64, *backend);
  Binding binding{902, 1, 1};

  const auto type = [&](const std::string &keys) {
    for (char c : keys) {
      auto d = controller.begin_key(physical(c), true);
      require(d.eaten && d.backend_session_id,
              "relocated key did not reach Fcitx");
      for (const auto &work : d.frontend) {
        if (work.operation.type == BackendOperation::Type::SetPreedit) {
          controller.settle_state(work.key, EditResult::AppliedReadback);
        } else if (work.operation.type == BackendOperation::Type::CommitText) {
          auto ticket = controller.open_effect(work.key);
          if (ticket)
            controller.settle_effect(*ticket, EditResult::AppliedReadback);
        }
      }
    }
  };
  const auto page_texts = [&]() {
    std::vector<std::string> texts;
    if (const auto page = controller.displayed_page()) {
      for (const auto &entry : page->entries) {
        if (!entry.placeholder && !entry.text.empty())
          texts.push_back(entry.text);
      }
    }
    return texts;
  };
  const auto text_has_latin_letter = [](const std::string &text) {
    for (const unsigned char c : text) {
      if ((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z'))
        return true;
    }
    return false;
  };
  const auto page_has = [&](const std::string &needle) {
    for (const auto &text : page_texts()) {
      if (text.find(needle) != std::string::npos)
        return true;
    }
    return false;
  };
  const auto page_has_latin_letter = [&]() {
    for (const auto &text : page_texts()) {
      if (text_has_latin_letter(text))
        return true;
    }
    return false;
  };
  const auto first_candidate = [&]() {
    const auto page = controller.displayed_page();
    if (!page)
      return std::string();
    for (const auto &entry : page->entries) {
      if (!entry.placeholder && !entry.text.empty())
        return entry.text;
    }
    return std::string();
  };
  const auto commit_first = [&]() {
    auto space = controller.begin_key(translate_key(0x20, false, false, false), true);
    require(space.eaten && space.backend_session_id, "relocated Space");
    std::string committed;
    for (const auto &work : space.frontend) {
      if (work.operation.type == BackendOperation::Type::CommitText) {
        committed += work.operation.text;
        auto ticket = controller.open_effect(work.key);
        if (ticket)
          controller.settle_effect(*ticket, EditResult::AppliedReadback);
      } else if (work.operation.type == BackendOperation::Type::SetPreedit) {
        controller.settle_state(work.key, EditResult::AppliedReadback);
      }
    }
    return committed;
  };

  type("le");
  const std::string le = first_candidate();
  std::cout << "relocated le first candidate: " << le << "\n";
  require(le == "\u4E86", "relocated le first candidate is 了");
  require(commit_first() == le, "relocated le commit is the first candidate");

  type("djui");
  const std::string djui = first_candidate();
  std::cout << "relocated djui first candidate: " << djui << "\n";
  require(djui == "\u4F46\u662F", "relocated djui first candidate is 但是");
  // R59: a lowercase two-letter English segment inside a longer input never
  // forms a fused candidate, curated or not.
  require(!page_has_latin_letter(), "R59 no fused candidate for djui");
  require(commit_first() == djui, "relocated djui commit is the first candidate");

  // A half-width punctuation candidate carries the engine's comment for the
  // typed ASCII character. The comment is translated through the addon's
  // gettext domain, so the driver can read it to check that the catalog was
  // found where the package installs it. The comment itself is not asserted
  // here: whether gettext selects a locale is the driver's question.
  type("[");
  std::string punctuation_first;
  std::string punctuation_comment;
  if (const auto page = controller.displayed_page()) {
    for (const auto &entry : page->entries) {
      if (entry.placeholder || entry.text.empty())
        continue;
      if (punctuation_first.empty())
        punctuation_first = entry.text;
      if (entry.text == "[") {
        punctuation_comment = entry.comment;
        break;
      }
    }
  }
  std::cout << "relocated punctuation first: " << punctuation_first << "\n";
  std::cout << "relocated punctuation comment: " << punctuation_comment << "\n";


  // R59 admission and inventory cases through the packaged Host.
  for (const char *raw : {"fhdiij", "dsuivh", "pjjtfhxd", "viuiijqr", "fzihhk"}) {
    type(raw);
    const std::string message =
        std::string("R59 no fused candidate for ") + raw;
    require(!page_has_latin_letter(), message.c_str());
    commit_first();
  }
  // Uppercase is authoritative: UI typed uppercase leads.
  type("dsUIvh");
  require(page_has("UI"), "R59 uppercase UI in dsUIvh offers a fused candidate");
  commit_first();
  // Whole-raw English words: offered, first when the raw is not pinyin.
  type("mac");
  for (const auto &text : page_texts())
    std::cout << "  mac page: " << text << std::endl;
  require(page_has("Mac"), "R59 mac offers Mac");
  commit_first();
  type("fob");
  require(page_has("FOB"), "R59 fob offers FOB");
  commit_first();
  type("etf");
  require(page_has("ETF"), "R59 curated finance acronym ETF is offered");
  commit_first();
  // A lowercase four-letter lexicon word behind the Chinese head.
  type("woxdmliphone");
  require(page_has("iPhone"), "R59 woxdmliphone keeps iPhone on the first page");
  commit_first();
  // A general English word outside the narrowed inventory is not offered.
  type("interesting");
  require(!page_has_latin_letter(),
          "R59 interesting offers no English candidate");
  commit_first();
  // A kept system phrase from the cn_en table.
  type("txu");
  require(page_has("T\u6064"), "R59 system phrase T恤 is offered");
  commit_first();

  controller.destroy();
  std::cout << "PASS relocated package language model ranking\n";
}
#endif // FUSION_TIP_IPC

#ifdef FUSION_WITH_FCITX5
// R59 round 2: the packaged Host per input method and Shuangpin profile.
// The profile and the page size go through the settings protocol; the keys
// for a word are derived from LibIME's profile (never hand-written tables).
namespace {

void require(bool ok, const std::string &message) {
  // Only the final profile and package summaries are result records.
  // Per-key assertion descriptions can contain fixture text.
  ::require(ok, message.c_str());
}

std::unique_ptr<libime::ShuangpinProfile> profile_for(const std::string &value) {
  using libime::ShuangpinBuiltinProfile;
  if (value == "Ziranma")
    return std::make_unique<libime::ShuangpinProfile>(ShuangpinBuiltinProfile::Ziranma);
  if (value == "MS")
    return std::make_unique<libime::ShuangpinProfile>(ShuangpinBuiltinProfile::MS);
  if (value == "Ziguang")
    return std::make_unique<libime::ShuangpinProfile>(ShuangpinBuiltinProfile::Ziguang);
  if (value == "ABC")
    return std::make_unique<libime::ShuangpinProfile>(ShuangpinBuiltinProfile::ABC);
  if (value == "Zhongwenzhixing")
    return std::make_unique<libime::ShuangpinProfile>(ShuangpinBuiltinProfile::Zhongwenzhixing);
  if (value == "PinyinJiajia")
    return std::make_unique<libime::ShuangpinProfile>(ShuangpinBuiltinProfile::PinyinJiajia);
  if (value == "Xiaohe")
    return std::make_unique<libime::ShuangpinProfile>(ShuangpinBuiltinProfile::Xiaohe);
  if (value == "GB Standard")
    return std::make_unique<libime::ShuangpinProfile>(ShuangpinBuiltinProfile::GB);
  if (value == "Custom") {
    const char *path = std::getenv("FUSION_STAGE4A_CUSTOM_PROFILE");
    require(path != nullptr, "custom profile path is set");
    std::ifstream input(path);
    require(input.good(), "custom profile opens");
    return std::make_unique<libime::ShuangpinProfile>(input);
  }
  return nullptr;
}

std::string encode_syllables(const std::vector<std::string> &syllables,
                             const libime::ShuangpinProfile *sp) {
  if (sp == nullptr) {
    std::string out;
    for (const auto &s : syllables)
      out += s;
    return out;
  }
  std::map<std::string, std::string> bySyllable;
  for (const auto &[code, mmap] : sp->table()) {
    for (const auto &[syl, flags] : mmap) {
      if (flags == libime::PinyinFuzzyFlag::None)
        bySyllable.emplace(syl.toString(), code);
    }
  }
  std::string out;
  for (const auto &s : syllables) {
    auto it = bySyllable.find(s);
    require(it != bySyllable.end(), "the LibIME profile has no code for a syllable");
    out += it->second;
  }
  return out;
}

SettingsStatus send_setting(const std::wstring &device, const std::string &uri,
                            const SettingsValue &value) {
  PipeClient client(device);
  std::uint64_t incarnation = 0;
  SettingsStatus handshake = SettingsStatus::Error;
  if (!connect_settings_client(client, protocol_version, settings_api_version, incarnation,
                               handshake) ||
      handshake != SettingsStatus::Ok)
    return SettingsStatus::Error;
  std::vector<std::uint8_t> payload;
  if (!serialize_settings_set_request(payload, uri, value))
    return SettingsStatus::Invalid;
  auto reply =
      settings_request(client, MessageType::SettingsSetConfigRequest, payload, incarnation);
  if (!reply)
    return SettingsStatus::Timeout;
  detail::Reader reader{reply->payload.data(), reply->payload.size()};
  auto status = deserialize_settings_status(reader);
  if (status && status->status != SettingsStatus::Ok)
    std::cerr << "relocated-profile settings: " << status->error << "\n";
  return status ? status->status : SettingsStatus::Error;
}

void test_scel_lookup() {
  const char *pipe = writable_test_pipe();
  require(pipe && std::string_view(pipe).starts_with("fusion-r68-core-") &&
              !is_production_endpoint(wide_from_utf8(pipe)), "requires the isolated Core Host");
  auto backend = make_ipc_backend(std::wstring(pipe_device_path_prefix) + wide_from_utf8(pipe),
                                  std::chrono::milliseconds(2000));
  require(backend && backend->healthy(), "SCEL lookup connected");
  SemanticController controller(985, 64, *backend);
  for (char c : std::string_view("babababababa")) {
    auto decision = controller.begin_key(physical(c), true);
    for (const auto &work : decision.frontend) {
      if (work.operation.type == BackendOperation::Type::SetPreedit)
        controller.settle_state(work.key, EditResult::AppliedReadback);
    }
  }
  const auto page = controller.displayed_page();
  require(page && std::ranges::any_of(page->entries, [](const auto &entry) {
            return !entry.placeholder && entry.text == "叭巴叭巴叭巴";
          }), "converted entry missing");
  controller.destroy();
}

void test_live_backup(const std::string &mode) {
  const bool words = mode != "live-backup";
  const char *configured = writable_test_pipe();
  require(configured && std::string(configured).starts_with(words ? "fusion-r68-r87-" : "fusion-r68-backup-"),
          "requires the isolated backup fixture");
  const auto name = wide_from_utf8(configured);
  require(!logical_pipe_name(name).empty() && !is_production_endpoint(name), "private pipe");
  const auto device = std::wstring(pipe_device_path_prefix) + name;
  auto save = [&] {
    PipeClient client(device);
    std::uint64_t id = 0;
    SettingsStatus status = SettingsStatus::Error;
    require(connect_settings_client(client, protocol_version, settings_api_version, id, status) &&
                status == SettingsStatus::Ok, "save handshake");
    auto reply = settings_request(client, MessageType::SettingsSavePersonalDataRequest, {}, id);
    require(reply && reply->type == MessageType::SettingsSavePersonalDataResponse, "save response");
    detail::Reader reader{reply->payload.data(), reply->payload.size()};
    auto saved = deserialize_settings_status(reader);
    require(saved && saved->status == SettingsStatus::Ok, "live save");
  };
  auto backend = make_ipc_backend(device, std::chrono::milliseconds(2000));
  require(backend && backend->healthy(), "private backup backend");
  SemanticController controller(912, 64, *backend);
  auto settle = [&](const SemanticDecision &decision) {
    std::string result;
    for (const auto &work : decision.frontend) {
      if (work.operation.type == BackendOperation::Type::SetPreedit)
        controller.settle_state(work.key, EditResult::AppliedReadback);
      if (work.operation.type == BackendOperation::Type::CommitText) {
        auto ticket = controller.open_effect(work.key);
        require(ticket.has_value(), "commit ticket");
        result += work.operation.text;
        controller.settle_effect(*ticket, EditResult::AppliedReadback);
      }
    }
    return result;
  };
  auto type = [&](const std::string &input) {
    for (char c : input)
      require(settle(controller.begin_key(physical(c), true)).empty(), "no premature commit");
  };
  auto select = [&](const std::string &text) {
    const auto page = controller.displayed_page();
    require(page.has_value(), "expected candidates");
    for (std::size_t i = 0; i < page->entries.size(); ++i) {
      if (page->entries[i].text == text && !page->entries[i].placeholder) {
        require(settle(controller.begin_candidate_action(CandidateAction::Select,
                    static_cast<std::int32_t>(i))) == text, "selection survived save");
        return;
      }
    }
    throw std::runtime_error("expected candidate missing");
  };
  if (words) {
    auto edit = [&](SettingsStatus expected, std::string reading = "lü",
                    std::string replacement = {}) {
      PipeClient client(device);
      std::uint64_t id = 0;
      SettingsStatus status = SettingsStatus::Error;
      require(connect_settings_client(client, protocol_version, settings_api_version, id, status) &&
              status == SettingsStatus::Ok, "edit handshake");
      std::vector<std::uint8_t> request;
      detail::write_u8(request, static_cast<std::uint8_t>(
          replacement.empty() ? WordAction::Add : WordAction::Change));
      detail::write_string(request, reading);
      detail::write_string(request, "绿旅");
      detail::write_string(request, replacement);
      auto reply = settings_request(client, MessageType::SettingsEditWordRequest, request, id);
      require(reply && reply->type == MessageType::SettingsEditWordResponse, "edit response");
      detail::Reader reader{reply->payload.data(), reply->payload.size()};
      auto saved = deserialize_settings_status(reader, true);
      require(saved && saved->status == expected && reader.at_end(), "word edit status");
    };
    if (mode == "word-timing") {
      edit(SettingsStatus::Ok);
      std::vector<double> samples;
      std::string old = "lü", next = "lv'lv";
      for (int i = 0; i < 20; ++i) {
        auto start = std::chrono::steady_clock::now();
        edit(SettingsStatus::Ok, old, next);
        samples.push_back(std::chrono::duration<double, std::milli>(
            std::chrono::steady_clock::now() - start).count());
        std::swap(old, next);
      }
      std::sort(samples.begin(), samples.end());
      std::printf("edit ms n=20 p50=%.3f p95=%.3f max=%.3f\n", samples[9], samples[18], samples[19]);
      return;
    }
    type("ni");
    edit(SettingsStatus::Busy);
    select("你");
    controller.document_changed();
    auto page = controller.displayed_page();
    require(page && !page->entries.empty(), "prediction present");
    SemanticController other(913, 64, *backend);
    auto dispatch = [&](KeyAction action) {
      auto decision = other.begin_key(action, true);
      require(decision.eaten, "other context");
      for (const auto &work : decision.frontend)
        if (work.operation.type == BackendOperation::Type::SetPreedit)
          other.settle_state(work.key, EditResult::AppliedReadback);
    };
    dispatch(physical('n'));
    edit(SettingsStatus::Busy);
    dispatch(translate_key(0x1b, false, false, false));
    edit(SettingsStatus::Ok);
    select(page->entries.front().text);
    return;
  }
  type("han");
  save();
  type("zi");
  select("汉字");
  type("iphone");
  select("iPhone");
  save(); // Enqueued after the English learning callback, before any restart.
  // Windows denies replacement even with FILE_SHARE_DELETE. Hold the file
  // Settings would be reading while another English selection is learned.
  const auto local = _wgetenv(L"LOCALAPPDATA");
  require(local && std::filesystem::path(local).is_absolute(), "private Local");
  const auto copy = std::filesystem::path(local) / learned_snapshot::folder / learned_snapshot::english;
  // Deny the source read at each position in turn. Use the disposable
  // copies, never the engine files, to check cleanup of a partial set.
  namespace fs = std::filesystem;
  const auto scratch = copy.parent_path() / L"copy-test";
  require(fs::create_directory(scratch), "fresh copy fixture");
  for (auto leaf : {learned_snapshot::dictionary, learned_snapshot::history, learned_snapshot::english}) {
    const auto locked = CreateFileW((copy.parent_path() / leaf).c_str(), GENERIC_READ, 0, nullptr,
                                    OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    require(locked != INVALID_HANDLE_VALUE, "lock snapshot fixture");
    bool failed = false;
    try {
      learned_snapshot::copy_files(copy.parent_path(), scratch);
    } catch (const std::runtime_error &) {
      failed = true;
    }
    CloseHandle(locked);
    require(failed && fs::is_empty(scratch), "copy failure leaves no partial snapshot");
  }
  require(fs::remove(scratch), "remove empty copy fixture");
  std::ifstream held(copy, std::ios::binary);
  require(held.good(), "open the English snapshot");
  type("chatgpt");
  select("ChatGPT");
  // A dispatcher round trip makes the queued write finish before releasing
  // the read handle. Leave the first snapshot for Settings to recover.
  PipeClient barrier(device);
  std::uint64_t id = 0;
  SettingsStatus status = SettingsStatus::Error;
  require(connect_settings_client(barrier, protocol_version, settings_api_version, id, status) &&
              status == SettingsStatus::Ok, "barrier handshake");
  const auto response = settings_request(barrier, MessageType::SettingsGetConfigRequest,
      serialize_settings_get_request("fcitx://config/inputmethod/pinyin"), id);
  require(response && response->type == MessageType::SettingsGetConfigResponse, "English write barrier");
}

SettingsStatus send_im_list(const std::wstring &device, const std::vector<std::string> &enabled) {
  PipeClient client(device);
  std::uint64_t incarnation = 0;
  SettingsStatus handshake = SettingsStatus::Error;
  if (!connect_settings_client(client, protocol_version, settings_api_version, incarnation,
                               handshake) ||
      handshake != SettingsStatus::Ok)
    return SettingsStatus::Error;
  auto payload = serialize_settings_set_im_list_request(enabled);
  if (payload.empty())
    return SettingsStatus::Invalid;
  auto reply =
      settings_request(client, MessageType::SettingsSetImListRequest, payload, incarnation);
  if (!reply)
    return SettingsStatus::Timeout;
  detail::Reader reader{reply->payload.data(), reply->payload.size()};
  auto status = deserialize_settings_status(reader);
  return status ? status->status : SettingsStatus::Error;
}

const char *profile_pipe() {
  return std::getenv("FUSION_STAGE4A_INTEGRATION_PIPE");
}

void test_traditional(const std::string &mode, const std::string &profile) {
  const char *pipe = profile_pipe();
  require(pipe && std::string(pipe).starts_with("fusion-r68-"), "private R68 endpoint required");
  const auto name = wide_from_utf8(pipe);
  require(!logical_pipe_name(name).empty() && !is_production_endpoint(name), "test endpoint");
  const auto device = std::wstring(pipe_device_path_prefix) + name;
  auto read = [&] {
    PipeClient client(device);
    std::uint64_t id = 0;
    SettingsStatus status = SettingsStatus::Error;
    require(connect_settings_client(client, protocol_version, settings_api_version, id, status) &&
                status == SettingsStatus::Ok, "output handshake");
    auto frame = settings_request(client, MessageType::SettingsGetConfigRequest,
                                  serialize_settings_get_request(traditional_uri), id);
    require(frame.has_value(), "output response");
    detail::Reader reader{frame->payload.data(), frame->payload.size()};
    auto reply = deserialize_settings_status(reader);
    SettingsSnapshot snapshot;
    require(reply && reply->status == SettingsStatus::Ok &&
                settings_detail::read_snapshot(reader, snapshot), "output snapshot");
    return snapshot.values;
  };
  if (mode.starts_with("bench-")) {
    if (mode == "bench-on") {
      auto baseline = read();
      auto next = SettingsValue::object();
      next.entries["Enabled"] = SettingsValue::string("True");
      next.entries["Profile"] = SettingsValue::string("0");
      require(send_setting(device, traditional_uri, application_update(baseline, next)) ==
                  SettingsStatus::Ok, "enable conversion for timing");
    }
    auto backend = make_ipc_backend(device, std::chrono::milliseconds(2000));
    require(backend && backend->healthy(), "timing link");
    SemanticController controller(912, 64, *backend);
    using Clock = std::chrono::steady_clock;
    std::vector<double> samples;
    auto dispatch = [&](KeyAction action, bool measure) {
      const auto start = Clock::now();
      const auto d = controller.begin_key(action, true);
      const auto elapsed = Clock::now() - start;
      require(d.eaten && d.backend_session_id, "timing key reached engine");
      if (measure)
        samples.push_back(std::chrono::duration<double, std::micro>(elapsed).count());
      for (const auto &work : d.frontend) {
        require(work.operation.type != BackendOperation::Type::CommitText, "no commit in timing");
        if (work.operation.type == BackendOperation::Type::SetPreedit)
          controller.settle_state(work.key, EditResult::AppliedReadback);
      }
    };
    for (int i = 0; i < 220; ++i) {
      for (char c : std::string("hanzi"))
        dispatch(physical(c), i >= 20);
      require(controller.displayed_page().has_value(), "timing candidates");
      dispatch(translate_key(0x1b, false, false, false), false);
    }
    std::sort(samples.begin(), samples.end());
    std::cout << "us n=" << samples.size() << " median=" << samples.at(499)
              << " p95=" << samples.at(949) << "\n";
    return;
  }
  auto before = read();
  auto &fields = before.entries;
  if (mode == "damaged") {
    require(!fields.at("Problem").scalar.empty() && fields.at("Enabled").scalar == "False",
            "invalid conversion must stay disabled");
    return;
  }
  const bool on = mode != "off";
  require(fields.at("Problem").scalar.empty(), "conversion data admitted");
  auto enable = [&] {
    auto next = SettingsValue::object();
    next.entries["Enabled"] = SettingsValue::string("True");
    next.entries["Profile"] = SettingsValue::string(profile);
    require(send_setting(device, traditional_uri, application_update(before, next)) ==
                SettingsStatus::Ok, "change output");
  };
  if (mode == "prepare") {
    enable();
    return;
  }
  require(fields.at("Enabled").scalar == (mode == "restart" ? "True" : "False"),
          "persisted switch");
  if (mode == "restart")
    require(fields.at("Profile").scalar == profile, "persisted standard");
  auto backend = make_ipc_backend(device, std::chrono::milliseconds(2000));
  require(backend && backend->healthy(), "output test backend");
  SemanticController controller(911, 64, *backend);
  auto settle = [&](const SemanticDecision &decision) {
    std::string result;
    for (const auto &work : decision.frontend) {
      if (work.operation.type == BackendOperation::Type::SetPreedit)
        controller.settle_state(work.key, EditResult::AppliedReadback);
      if (work.operation.type == BackendOperation::Type::CommitText) {
        result += work.operation.text;
        auto ticket = controller.open_effect(work.key);
        require(ticket.has_value(), "output commit ticket");
        controller.settle_effect(*ticket, EditResult::AppliedReadback);
      }
    }
    return result;
  };
  auto type = [&](const std::string &keys) {
    for (char c : keys)
      require(settle(controller.begin_key(physical(c), true)).empty(), "no premature commit");
  };
  auto pick = [&](const std::string &expected, const char *label, const std::string &prefix = "",
                  bool punctuation = false) {
    for (int page = 0; page < 8; ++page) {
      auto shown = controller.displayed_page();
      require(shown.has_value(), label);
      for (std::size_t i = 0; i < shown->entries.size(); ++i) {
        const auto &entry = shown->entries[i];
        if (!entry.placeholder && entry.text == expected) {
          const auto chosen = controller.begin_candidate_action(CandidateAction::Select,
                                                                static_cast<std::int32_t>(i));
          if (punctuation)
            require(std::none_of(chosen.frontend.begin(), chosen.frontend.end(),
                                 [](const auto &work) {
                                   return work.operation.commit_cursor ||
                                          work.operation.pair_left ||
                                          !work.operation.pass_over.empty();
                                 }),
                    "unlisted IPC client requests no placement");
          return settle(chosen) == prefix + expected;
        }
      }
      if (!shown->has_next)
        break;
      settle(controller.begin_candidate_action(CandidateAction::PageNext, 0));
    }
    throw std::runtime_error(label);
  };
  type("han");
  if (mode == "on")
    enable();
  type("zi");
  require(pick(on ? "漢字" : "汉字", "ordinary"), "ordinary commit");
  type("woxiangmaiiphone");
  require(pick(on ? "我想買iPhone" : "我想买iPhone", "mixed"), "mixed commit");
  type("cs");
  require(pick(!on ? "软件内存" : profile == "3" ? "軟體記憶體" : "軟件內存", "custom"),
          "custom commit");
  type("[");
  require(pick("【", "symbol", "", true), "symbol commit");
  type("iphone");
  require(pick("iPhone", "English"), "English commit");
  type("mamen");
  require(!pick(on ? "馬" : "马", "prefix"), "prefix must not commit");
  require(pick(on ? "門" : "门", "suffix", on ? "馬" : "马"), "compound commit");
}

void test_relocated_profile(const std::string &im, const std::string &profileValue,
                            const std::string &label) {
  const char *configured = profile_pipe();
  if (configured == nullptr || *configured == '\0')
    throw std::runtime_error("relocated-profile: pipe not set");
  const std::wstring endpoint = wide_from_utf8(configured);
  const std::wstring isolated = logical_pipe_name(endpoint);
  if (isolated.empty() || is_production_endpoint(endpoint))
    throw std::runtime_error("relocated-profile: invalid endpoint");
  const std::wstring device = std::wstring(pipe_device_path_prefix) + isolated;
  const bool shuangpin = im == "shuangpin";
  const auto settings_uri = "fcitx://config/inputmethod/" + im;

  SettingsValue tree = SettingsValue::object();
  tree.entries["PageSize"] = SettingsValue::string("5");
  tree.entries["SpellEnabled"] = SettingsValue::string("True");
  tree.entries["VAsQuickphrase"] = SettingsValue::string("False");
  SettingsValue fuzzy = SettingsValue::object();
  fuzzy.entries["Correction"] = SettingsValue::string("None");
  tree.entries["Fuzzy"] = fuzzy;
  if (shuangpin)
    tree.entries["ShuangpinProfile"] = SettingsValue::string(profileValue);
  require(send_setting(device, settings_uri, tree) == SettingsStatus::Ok,
          std::string("relocated-profile settings accepted for ") + label);
  require(send_im_list(device, shuangpin ? std::vector<std::string>{"shuangpin", "pinyin"}
                                         : std::vector<std::string>{"pinyin", "shuangpin"}) ==
              SettingsStatus::Ok,
          std::string("relocated-profile IM selected for ") + label);

  auto backend = make_ipc_backend(device, std::chrono::milliseconds(2000));
  require(backend != nullptr && backend->healthy(),
          std::string("relocated-profile semantic link for ") + label);
  SemanticController controller(910, 64, *backend);

  std::unique_ptr<libime::ShuangpinProfile> profile;
  if (shuangpin) {
    profile = profile_for(profileValue);
    require(profile != nullptr, std::string("relocated-profile knows the profile ") + profileValue);
  }

  const auto send_keys = [&](const std::string &keys) {
    for (char c : keys) {
      auto d = controller.begin_key(physical(c), true);
      require(d.eaten && d.backend_session_id,
              std::string("relocated-profile key did not reach Fcitx ([") + label + "] " + keys +
                  ")");
      for (const auto &work : d.frontend) {
        if (work.operation.type == BackendOperation::Type::SetPreedit)
          controller.settle_state(work.key, EditResult::AppliedReadback);
        else if (work.operation.type == BackendOperation::Type::CommitText) {
          auto ticket = controller.open_effect(work.key);
          if (ticket)
            controller.settle_effect(*ticket, EditResult::AppliedReadback);
        }
      }
    }
  };
  const auto texts = [&]() {
    std::vector<std::string> out;
    if (const auto page = controller.displayed_page())
      for (const auto &e : page->entries)
        if (!e.placeholder && !e.text.empty())
          out.push_back(e.text);
    return out;
  };
  const auto tag = std::string("[") + label + "] ";
  const auto type = [&](const std::string &keys) {
    send_keys(keys);
  };
  const auto has_latin = [](const std::string &text) {
    return std::any_of(text.begin(), text.end(), [](unsigned char c) {
      return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z');
    });
  };
  const auto has_han = [](const std::string &text) {
    const auto wide = wide_from_utf8(text.c_str());
    return std::any_of(wide.begin(), wide.end(), [](wchar_t c) {
      return (c >= 0x3400 && c <= 0x9fff) || (c >= 0xf900 && c <= 0xfaff) ||
             (c >= 0xd840 && c <= 0xd88f);
    });
  };
  const auto fused = [&](const std::string &text) { return has_latin(text) && has_han(text); };
  const auto has_fused = [&]() {
    const auto page = texts();
    return std::any_of(page.begin(), page.end(), fused);
  };
  const auto all_candidates = [&]() {
    auto out = texts();
    auto page = controller.displayed_page();
    while (page && page->has_next) {
      const auto previous = texts();
      const auto decision = controller.begin_candidate_action(CandidateAction::PageNext, 0);
      ::require(decision.eaten && decision.backend_session_id, "candidate page request failed");
      page = controller.displayed_page();
      const auto entries = texts();
      ::require(page && page->has_prev && entries != previous,
                "candidate pagination failed to advance");
      out.insert(out.end(), entries.begin(), entries.end());
    }
    return out;
  };
  const auto cancel = [&]() {
    const auto esc = controller.begin_key(translate_key(0x1b, false, false, false), true);
    for (const auto &work : esc.frontend)
      if (work.operation.type == BackendOperation::Type::SetPreedit)
        controller.settle_state(work.key, EditResult::AppliedReadback);
    ::require(texts().empty(), "Escape did not clear the candidate list");
  };
  const auto spell = [&](bool enabled) {
    SettingsValue delta = SettingsValue::object();
    delta.entries["SpellEnabled"] = SettingsValue::string(enabled ? "True" : "False");
    require(send_setting(device, settings_uri, delta) == SettingsStatus::Ok,
            tag + "SpellEnabled setting applied");
  };
  const auto compare_spell_lists = [&](const std::string &raw) {
    const auto with_spell = all_candidates();
    cancel();
    spell(false);
    type(raw);
    const auto without_spell = all_candidates();
    cancel();
    spell(true);
    require(with_spell == without_spell, tag + raw + " has identical full lists");
    return with_spell;
  };
  const auto page_has = [&](const std::string &needle) {
    for (const auto &t : texts())
      if (t == needle)
        return true;
    return false;
  };
  const auto commit_first = [&]() {
    auto space = controller.begin_key(translate_key(0x20, false, false, false), true);
    require(space.eaten && space.backend_session_id,
            std::string("relocated-profile Space ([") + label + "])");
    for (const auto &work : space.frontend) {
      if (work.operation.type == BackendOperation::Type::CommitText) {
        auto ticket = controller.open_effect(work.key);
        if (ticket)
          controller.settle_effect(*ticket, EditResult::AppliedReadback);
      } else if (work.operation.type == BackendOperation::Type::SetPreedit) {
        controller.settle_state(work.key, EditResult::AppliedReadback);
      }
    }
  };
  const std::vector<std::pair<std::string, std::vector<std::string>>> words = {
      {"但是", {"dan", "shi"}},
      {"房地产", {"fang", "di", "chan"}},
      {"董事长", {"dong", "shi", "zhang"}},
      {"判决方向", {"pan", "jue", "fang", "xiang"}},
      {"知识产权", {"zhi", "shi", "chan", "quan"}},
      {"非常好", {"fei", "chang", "hao"}},
  };
  for (const auto &[word, syllables] : words) {
    const auto keys = encode_syllables(syllables, profile.get());
    type(keys);
    require(page_has(word), tag + word + " (" + keys + ") is on page 1");
    require(!has_fused(), tag + word + " (" + keys + ") has no fused candidate on page 1");
    commit_first();
  }

  const auto dong = encode_syllables({"dong"}, profile.get());
  const auto zhang = encode_syllables({"zhang"}, profile.get());
  type(dong + "UI" + zhang);
  require(
      has_fused() &&
          [&]() {
            for (const auto &t : texts())
              if (t.find("UI") != std::string::npos)
                return true;
            return false;
          }(),
      tag + "uppercase UI is offered");
  // The paired case probes admission. Do not teach the Host the uppercase
  // candidate before asking it to evaluate the lowercase spelling.
  cancel();
  const auto lower_ui = dong + "ui" + zhang;
  type(lower_ui);
  if (profile && !profile->table().contains("ui")) {
    // Invalid Shuangpin syllables can render ASCII through the classical
    // decoder. Verify that enabling mixed input adds nothing to this spelling.
    compare_spell_lists(lower_ui);
  } else {
    const auto page = texts();
    require(std::none_of(page.begin(), page.end(), [](const auto &text) {
              return text.find("UI") != std::string::npos;
            }), tag + "lowercase ui does not offer uppercase UI");
    cancel();
  }

  type("mac");
  require(page_has("Mac"), tag + "mac -> Mac");
  commit_first();
  type("fob");
  require(page_has("FOB"), tag + "fob -> FOB");
  commit_first();
  type("etf");
  require(page_has("ETF"), tag + "etf -> ETF");
  commit_first();

  // Use the active LibIME mapping for the short readings, including sp.dat.
  for (const std::string raw : {"ip", "ih", "ai", "if", "pb"}) {
    type(raw);
    const auto syllables = profile
                               ? libime::PinyinEncoder::shuangpinToSyllablesWithFuzzyFlags(
                                     raw, *profile, libime::PinyinFuzzyFlag::None)
                               : libime::PinyinEncoder::stringToSyllablesWithFuzzyFlags(
                                     raw, nullptr, libime::PinyinFuzzyFlag::None);
    const bool complete = std::any_of(syllables.begin(), syllables.end(), [](const auto &entry) {
      const auto &finals = entry.second;
      return std::any_of(finals.begin(), finals.end(), [](const auto &final) {
        return final.first != libime::PinyinFinal::Invalid &&
               final.second == libime::PinyinFuzzyFlag::None;
      });
    });
    if (complete) {
      const auto page = texts();
      if (raw == "ai") {
        const std::string head = profileValue == "Ziguang" ? "吃"
                                 : profileValue == "ABC"   ? "之"
                                                           : "爱";
        const size_t second = head == "爱" ? 2 : 1; // attached heart precedes AI
        require(page.size() > second && page.front() == head && (second == 1 || page[1] == "♥️") &&
                    page[second] == "AI" && std::count_if(page.begin(), page.end(), has_latin) == 1,
                tag + "second non-symbol acronym");
      } else {
        require(std::none_of(page.begin(), page.end(), has_latin),
                tag + raw + " has no English candidate on page 1");
      }
    }
    cancel();
    if (raw == "ip" || (complete && raw == "ai")) {
      std::string upper = raw;
      for (auto &letter : upper)
        letter = static_cast<char>(letter - 'a' + 'A');
      type(upper);
      require(page_has(upper), tag + upper + " is offered on page 1");
      cancel();
    }
  }

  const auto require_leading = [&](const std::string &raw, const std::string &canonical,
                                   const std::string &literal) {
    const auto page = texts();
    const auto end = page.begin() + std::min<std::size_t>(2, page.size());
    // The restored exact word can intervene, including with a Han suffix.
    const bool after_chat =
        canonical == "ChatGPT" && page.size() >= 3 && page[2] == canonical && has_han(page[0]) &&
        (raw == "chat" ? page[1] == "chat" : page[1].starts_with("chat") && has_han(page[1]));
    require(std::find(page.begin(), end, canonical) != end || after_chat,
            tag + "canonical completion rank");
    require(!page_has(literal), tag + raw + " has no " + literal + " on page 1");
    cancel();
  };

  type("ipho");
  require_leading("ipho", "iPhone", "iphone");
  type("iph");
  require(!page_has("iphone"), tag + "iph has no lowercase iphone on page 1");
  if (!shuangpin || profileValue == "ABC") {
    const auto page = texts();
    const auto candidates = all_candidates();
    require(candidates == page && !candidates.empty() && candidates.back() == "iPhone" &&
                std::count(candidates.begin(), candidates.end(), "iPhone") == 1,
            tag + "iph shows iPhone after the classical candidates on a single page");
  } else {
    require(!page_has("iPhone"), tag + "iph has no iPhone on page 1");
  }
  cancel();

  for (const std::string raw : {"chat", "chatg", "chatgp"}) {
    type(raw);
    require_leading(raw, "ChatGPT", "chatgpt");
  }
  type("chatgpt");
  require(page_has("ChatGPT") && page_has("chatgpt"),
          tag + "chatgpt offers both ChatGPT and chatgpt on page 1");
  cancel();

  type("goog");
  const auto goog = texts();
  require(std::count_if(goog.begin(), goog.end(), [](const std::string &text) {
            return text.size() > 4 && (text.starts_with("goog") || text.starts_with("Goog")) &&
                   std::all_of(text.begin(), text.end(), [](unsigned char c) { return c < 0x80; });
          }) <= 1,
          tag + "goog has at most one completion on page 1");
  cancel();

  // Match the pinned addons acceptance suite's developer/AI word assertions.
  if (!shuangpin || profileValue == "Ziranma") {
    for (const std::string word : {"merge", "server", "deploy", "commit", "prompt"}) {
      type(word);
      const auto page = texts();
      const auto end = page.begin() + std::min<std::size_t>(3, page.size());
      require(std::find(page.begin(), end, word) != end, tag + word + " is in the top three");
      cancel();
    }
  }
  if (!shuangpin) {
    type("women");
    const auto page = texts();
    require(std::none_of(page.begin(), page.end(), has_latin),
            tag + "women keeps no Latin candidate in its head rows");
    cancel();
  }


  const auto iphone_prefix = encode_syllables({"wo", "xiang", "mai"}, profile.get());
  type(iphone_prefix + "iphone");
  require(page_has("我想买iPhone"), tag + "我想买iPhone is on page 1");
  commit_first();

  type(iphone_prefix + "ipho");
  require_leading(iphone_prefix + "ipho", "我想买iPhone", "我想买iphone");
  type(iphone_prefix + "iph");
  const auto short_completion = texts();
  require(std::none_of(short_completion.begin(), short_completion.end(), [&](const auto &text) {
            return fused(text) && text.find("iPhone") != std::string::npos;
          }), tag + "iph has no fused iPhone on page 1");
  cancel();

  for (const std::string word : {"interesting", "umbrella", "vacation"}) {
    type(word);
    // Match the fork test's full-pinyin handling and use LibIME's parser
    // initial set for Shuangpin, including custom profiles.
    if (!profile || !profile->validInitial().contains(word.front())) {
      const auto with_spell = compare_spell_lists(word);
      if (!shuangpin && word == "interesting")
        require(std::none_of(with_spell.begin(), with_spell.end(), [](const auto &text) {
                  return text.starts_with("Intel");
                }), tag + "interesting has no Intel candidate in the full list");
    } else {
      const auto page = texts();
      require(std::none_of(page.begin(), page.end(), [&](const auto &text) {
                const bool ascii = std::all_of(text.begin(), text.end(),
                                               [](unsigned char c) { return c < 0x80; });
                return fused(text) || (ascii && has_latin(text));
              }), tag + word + " has no fused or ASCII-only English on page 1");
      cancel();
    }
  }

  if (!shuangpin) {
    type("zhishichanquan");
    const auto page = texts();
    require(std::none_of(page.begin(), page.end(), [](const auto &text) {
              return text.find("Quantumult") != std::string::npos;
            }), tag + "zhishichanquan has no Quantumult on page 1");
    cancel();
    for (const std::string raw : {"kalaok", "ka'laok", "ka'la'ok"}) {
      type(raw);
      require(page_has("卡拉OK"), tag + raw + " offers 卡拉OK");
      cancel();
    }
    type("dao'an'jia");
    require(page_has("到岸价"), tag + "dao'an'jia offers 到岸价");
    cancel();
  }

  type("t" + encode_syllables({"xu"}, profile.get()));
  require(page_has("T\u6064"), tag + "T恤 is offered");
  commit_first();

  type(encode_syllables({"hong"}, profile.get()) + "Buff");
  require(!page_has("\u7ea2Buff"), tag + "removed 红Buff is not offered");
  commit_first();

  if (profileValue == "Ziranma") {
    for (const auto &[keys, expected] :
         std::vector<std::pair<std::string, std::string>>{{"le", "了"}, {"djui", "但是"}}) {
      type(keys);
      const auto page = texts();
      require(!page.empty() && page.front() == expected, tag + keys + " first = " + expected);
      commit_first();
    }
  }

  const auto punctuation = [&](char key) {
    const auto decision = controller.begin_key(physical(key), true);
    require(decision.eaten && decision.backend_session_id, tag + "punctuation reaches Fcitx");
    std::string committed;
    for (const auto &work : decision.frontend) {
      if (work.operation.type == BackendOperation::Type::CommitText) {
        const auto ticket = controller.open_effect(work.key);
        ::require(ticket.has_value(), "punctuation commit ticket");
        controller.settle_effect(*ticket, EditResult::AppliedReadback);
        committed += work.operation.text;
      } else if (work.operation.type == BackendOperation::Type::SetPreedit) {
        controller.settle_state(work.key, EditResult::AppliedReadback);
      }
    }
    return committed;
  };
  require(punctuation('[').empty(), tag + "[ opens choices without committing");
  require(texts() == std::vector<std::string>{"【", "「", "『", "❲", "［"},
          tag + "[ shows the five expected first-page choices");
  // The stock table has six results. With five rows per page the half-width
  // entry can be on page 2, so check the whole punctuation list.
  bool half_width = false;
  std::string actual_comment;
  auto bracket_page = controller.displayed_page();
  while (bracket_page) {
    for (const auto &entry : bracket_page->entries)
      if (!entry.placeholder && entry.text == "[") {
        half_width = true;
        actual_comment = entry.comment;
      }
    if (half_width || !bracket_page->has_next)
      break;
    const bool had_previous = bracket_page->has_prev;
    const auto before = texts();
    const auto turn = controller.begin_candidate_action(CandidateAction::PageNext, 0);
    ::require(turn.eaten && turn.backend_session_id && turn.frontend.empty(),
              "punctuation page request must not write text");
    bracket_page = controller.displayed_page();
    ::require(bracket_page && bracket_page->has_prev &&
                  (!had_previous || texts() != before),
              "punctuation page did not advance");
  }
  require(half_width, tag + "[ offers the half-width entry");
  const auto *expected_comment = _wgetenv(L"FUSION_STAGE4A_PUNCTUATION_COMMENT");
  if (expected_comment && *expected_comment)
    require(wide_from_utf8(actual_comment.c_str()) == expected_comment,
            tag + "[ has the requested comment");
  // Backspace is the punctuation mode's explicit cancel key.
  const auto backspace = controller.begin_key(translate_key(0x08, false, false, false), true);
  for (const auto &work : backspace.frontend) {
    ::require(work.operation.type != BackendOperation::Type::CommitText,
              "canceling punctuation must not commit");
    if (work.operation.type == BackendOperation::Type::SetPreedit)
      controller.settle_state(work.key, EditResult::AppliedReadback);
  }
  require(backspace.eaten && !controller.displayed_page(), tag + "Backspace cancels [");
  require(punctuation('.') == "。" && !controller.displayed_page(),
          tag + ". commits 。 directly without a candidate page");

  controller.destroy();
  std::cout << "PASS relocated profile " << label << "\n";
}

} // namespace

#endif // FUSION_WITH_FCITX5

// ---------------------------------------------------------------------------
// Main
// ---------------------------------------------------------------------------

int main(int argc, char *argv[]) {
  // Diagnostics to stderr: an assertion must never open a modal dialog in an
  // automated ctest run (same convention as the other test targets).
  _set_error_mode(_OUT_TO_STDERR);
  _set_abort_behavior(0, _WRITE_ABORT_MSG | _CALL_REPORTFAULT);
#ifdef _DEBUG
  _CrtSetReportMode(_CRT_ASSERT, _CRTDBG_MODE_FILE);
  _CrtSetReportFile(_CRT_ASSERT, _CRTDBG_FILE_STDERR);
#endif
#ifdef FUSION_TIP_IPC
  const char *usage = "Usage: stage4a "
                      "<protocol|pipeendpoint|connectfailure|pipesecurity|loopback|hostserver|"
                      "wp3singleton|wp3shutdown|wp4stopevent|wp4sessionend|hostdiag|integration|"
                      "relocated"
#ifdef FUSION_WITH_FCITX5
                      "|relocated-profile"
#endif
                      ">\n";
#else
  const char *usage = "Usage: stage4a "
                      "<protocol|pipeendpoint|connectfailure|pipesecurity|loopback|hostserver|"
                      "wp3singleton|wp3shutdown|wp4stopevent|wp4sessionend|hostdiag>\n";
#endif
  if (argc < 2) {
    std::fprintf(stderr, "%s", usage);
    return 1;
  }
  std::string mode = argv[1];
  try {
    if (mode == "protocol")
      test_protocol();
    else if (mode == "pipeendpoint")
      test_pipe_endpoint();
    else if (mode == "connectfailure")
      test_connect_failure_codes();
    else if (mode == "pipesecurity")
      test_pipe_security();
    else if (mode == "loopback")
      test_loopback();
    else if (mode == "hostserver")
      test_hostserver();
    else if (mode == "wp3singleton")
      test_singleton_claim();
    else if (mode == "wp3shutdown")
      test_shutdown_order();
    else if (mode == "wp4stopevent")
      test_stop_event();
    else if (mode == "wp4sessionend")
      test_session_end();
    else if (mode == "hostdiag")
      test_host_diag();
    else if (mode == "integration") {
#ifdef FUSION_TIP_IPC
      test_integration();
#else
      std::fprintf(stderr, "integration mode requires the FUSION_TIP_IPC build\n");
      return 1;
#endif
    } else if (mode == "custom-phrase-typing") {
#ifdef FUSION_TIP_IPC
      test_custom_phrase_typing();
#else
      std::fprintf(stderr, "custom-phrase-typing requires the FUSION_TIP_IPC build\n");
      return 1;
#endif
#ifdef FUSION_WITH_FCITX5
    } else if (mode == "scel-lookup") {
      test_scel_lookup();
    } else if (mode == "live-backup" || mode == "word-timing" || mode == "word-prediction") {
      test_live_backup(mode);
#endif
    } else if (mode == "relocated") {
#ifdef FUSION_TIP_IPC
      test_relocated();
#else
      std::fprintf(stderr, "relocated mode requires the FUSION_TIP_IPC build\n");
      return 1;
#endif
#ifdef FUSION_WITH_FCITX5
    } else if (mode == "traditional" && argc == 4) {
      test_traditional(argv[2], argv[3]);
#endif
    } else if (mode == "relocated-profile") {
#ifdef FUSION_WITH_FCITX5
      if (argc < 5) {
        std::fprintf(stderr,
                     "Usage: stage4a relocated-profile <pinyin|shuangpin> <profile> <label>\n");
        return 2;
      }
      test_relocated_profile(argv[2], argv[3], argv[4]);
#else
      std::fprintf(stderr, "relocated-profile mode requires the FUSION_WITH_FCITX5 build\n");
      return 1;
#endif
    } else {
      std::fprintf(stderr, "Unknown mode: %s\n%s", mode.c_str(), usage);
      return 1;
    }
    return 0;
  } catch (const std::exception &e) {
    std::fprintf(stderr, "FAIL %s: %s\n", mode.c_str(), e.what());
    return 1;
  }
}
