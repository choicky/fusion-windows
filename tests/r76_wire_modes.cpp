// R76 wire protocol 14 tests: mode codes beside the legacy activity Boolean, BindResponse
// acceptance + mode bytes, codec bounds and exact layout, full-bound frames, 13<->14 refusal
// in both directions for TIP and Settings, incarnation/generation changes, and real pinned
// engine per-context mode samples on the engine loop before repeat suppression.
//
// Every pipe name is a private test endpoint created by this process. In-process Fcitx
// instances use FcitxBackendOptions::user_path = false (SKIP_FCITX_USER_PATH=1), so no real
// user profile is read or written. Runs unconditionally (never skips) under CTest.

#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

#include "fusion/backend.hpp"
#include "fusion/ipc_protocol.hpp"
#include "fusion/settings_protocol.hpp"
#include "host/host_server.hpp"
#include "ipc/ipc_backend.hpp"
#include "ipc/pipe_client.hpp"
#include "ipc/pipe_server.hpp"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstring>
#include <iostream>
#include <map>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <string>
#include <thread>
#include <utility>
#include <vector>

namespace {

using namespace fusion;
using namespace fusion::ipc;
using namespace std::chrono_literals;
using Disposition = BackendBatch::Disposition;

constexpr std::uint64_t kIncA = 0x11AA22BB33CC0001ULL;
constexpr std::uint64_t kIncB = 0x44DD55EE66FF0002ULL;
constexpr std::uint64_t kForeignInc = 0x9999888877770003ULL;

void require(bool ok, const char *message) {
  if (!ok)
    throw std::runtime_error(message);
}

std::uint32_t read_u32_at(const std::vector<std::uint8_t> &buf, std::size_t offset) {
  detail::Reader r(buf.data() + offset, buf.size() - offset);
  auto value = r.read_u32();
  require(value.has_value(), "expected u32 at offset");
  return *value;
}

// HostServer creates its PipeServer instance inside accept_loop() on the run thread, so an
// immediate connect can see ERROR_FILE_NOT_FOUND before the pipe object exists. Retry the
// bounded establishment until the deadline; IpcBackend drops each failed attempt itself.
bool ensure_client_link(IpcBackend &client, std::chrono::milliseconds timeout = 8000ms) {
  const auto deadline = std::chrono::steady_clock::now() + timeout;
  while (true) {
    if (client.ensure_link(2000ms))
      return true;
    if (std::chrono::steady_clock::now() >= deadline)
      return false;
    std::this_thread::sleep_for(20ms);
  }
}

bool connect_raw_pipe(PipeClient &raw, std::chrono::milliseconds timeout = 8000ms) {
  const auto deadline = std::chrono::steady_clock::now() + timeout;
  while (true) {
    if (raw.connect(2000ms))
      return true;
    if (std::chrono::steady_clock::now() >= deadline)
      return false;
    std::this_thread::sleep_for(20ms);
  }
}

std::wstring test_pipe_name(const char *tag) {
  static std::atomic<unsigned> counter{0};
  const auto n = counter.fetch_add(1);
  std::string narrow = std::string("FusionHost-r76wire-") + std::to_string(GetCurrentProcessId()) +
                       "-" + std::to_string(n) + "-" + tag;
  return L"\\\\.\\pipe\\" + std::wstring(narrow.begin(), narrow.end());
}

BackendStimulus character_stimulus(Binding binding, std::uint64_t id, char ch) {
  BackendStimulus stimulus;
  stimulus.binding = binding;
  stimulus.stimulus_id = id;
  stimulus.type = BackendStimulus::Type::Character;
  stimulus.character = ch;
  stimulus.keysym = static_cast<std::uint32_t>(static_cast<unsigned char>(ch));
  return stimulus;
}

#ifndef FUSION_CLIENT_TESTS_ONLY
BackendStimulus shift_stimulus(Binding binding, std::uint64_t id, bool release) {
  BackendStimulus stimulus;
  stimulus.binding = binding;
  stimulus.stimulus_id = id;
  stimulus.type = release ? BackendStimulus::Type::KeyRelease : BackendStimulus::Type::Return;
  stimulus.keysym = 0xffe1; // X11 KeySym Shift_L (pinned engine identity)
  stimulus.modifiers = 0;
  return stimulus;
}
#endif

class ModeFakeBackend final : public Backend {
public:
  explicit ModeFakeBackend(std::uint64_t sid = 777) : sid_(sid) {}

  bool bind(Binding binding) override { return bind_with_mode(binding, mode_sink_); }

  bool bind_with_mode(Binding binding, std::uint8_t &mode) override {
    std::lock_guard lock(mutex_);
    ++bind_calls_;
    mode = 0;
    if (refuse_bind_ || contexts_.count(binding.context) != 0)
      return false;
    mode = next_bind_mode_;
    Entry entry;
    entry.binding = binding;
    entry.mode = mode;
    contexts_[binding.context] = entry;
    return true;
  }

  std::optional<EntryState> enter(Binding, EntryFacts facts) override {
    return EntryState{facts.folder, static_cast<std::uint8_t>(facts.pending ? 1 : 3)};
  }

  bool reset(Binding binding) override {
    std::lock_guard lock(mutex_);
    auto it = contexts_.find(binding.context);
    if (it == contexts_.end())
      return false;
    it->second.last_stimulus = 0;
    return true;
  }

  void unbind(Binding binding) override {
    std::lock_guard lock(mutex_);
    contexts_.erase(binding.context);
  }

  bool healthy() const override { return true; }
  std::uint64_t session_id() const override { return sid_; }

  BackendBatch send(const BackendStimulus &stimulus) override {
    std::lock_guard lock(mutex_);
    ++send_calls_;
    BackendBatch batch;
    batch.backend_session_id = sid_;
    batch.binding = stimulus.binding;
    batch.stimulus_id = stimulus.stimulus_id;
    batch.disposition = Disposition::Reject;
    batch.mode = 0;
    auto it = contexts_.find(stimulus.binding.context);
    if (it == contexts_.end() || stimulus.stimulus_id <= it->second.last_stimulus)
      return batch;
    if (use_custom_ops_) {
      it->second.last_stimulus = stimulus.stimulus_id;
      batch.disposition = custom_disposition_;
      batch.context_was_active = custom_was_active_;
      batch.mode = custom_mode_;
      batch.operations = custom_ops_;
      return batch;
    }
    if (reject_next_send_) {
      reject_next_send_ = false;
      return batch;
    }
    it->second.last_stimulus = stimulus.stimulus_id;
    batch.disposition = send_disposition_;
    batch.context_was_active = send_was_active_;
    batch.mode = send_mode_;
    batch.operations = send_ops_;
    return batch;
  }

  SettingsStatus settings_get_selection(SettingsSelection &selection,
                                        std::string &error) override {
    std::lock_guard lock(mutex_);
    ++settings_get_selection_calls_;
    selection.selected = "pinyin";
    selection.available = {"pinyin", "shuangpin"};
    error.clear();
    return SettingsStatus::Ok;
  }

  void set_bind_mode(std::uint8_t mode) {
    std::lock_guard lock(mutex_);
    next_bind_mode_ = mode;
  }
  void refuse_next_bind(bool refuse) {
    std::lock_guard lock(mutex_);
    refuse_bind_ = refuse;
  }
  void set_send_script(Disposition disposition, bool was_active, std::uint8_t mode,
                       std::vector<BackendOperation> ops = {}) {
    std::lock_guard lock(mutex_);
    send_disposition_ = disposition;
    send_was_active_ = was_active;
    send_mode_ = mode;
    send_ops_ = std::move(ops);
  }
  void set_custom_ops(std::vector<BackendOperation> ops, Disposition disposition, bool was_active,
                      std::uint8_t mode) {
    std::lock_guard lock(mutex_);
    use_custom_ops_ = true;
    custom_ops_ = std::move(ops);
    custom_disposition_ = disposition;
    custom_was_active_ = was_active;
    custom_mode_ = mode;
  }
  void reject_once() {
    std::lock_guard lock(mutex_);
    reject_next_send_ = true;
  }
  int settings_get_selection_calls() const {
    std::lock_guard lock(mutex_);
    return settings_get_selection_calls_;
  }

private:
  struct Entry {
    Binding binding;
    std::uint8_t mode = 0;
    std::uint64_t last_stimulus = 0;
  };
  mutable std::mutex mutex_;
  std::uint64_t sid_;
  std::map<std::uint64_t, Entry> contexts_;
  std::uint8_t mode_sink_ = 0;
  std::uint8_t next_bind_mode_ = 3;
  bool refuse_bind_ = false;
  bool reject_next_send_ = false;
  Disposition send_disposition_ = Disposition::Consumed;
  bool send_was_active_ = true;
  std::uint8_t send_mode_ = 3;
  std::vector<BackendOperation> send_ops_;
  bool use_custom_ops_ = false;
  std::vector<BackendOperation> custom_ops_;
  Disposition custom_disposition_ = Disposition::Consumed;
  bool custom_was_active_ = false;
  std::uint8_t custom_mode_ = 0;
  int bind_calls_ = 0;
  int send_calls_ = 0;
  int settings_get_selection_calls_ = 0;
};

class RunningHost {
public:
  RunningHost(std::unique_ptr<Backend> backend, std::wstring pipe_name,
              std::uint64_t incarnation = 0)
      : server_(std::move(backend), std::move(pipe_name), incarnation) {}

  bool start() {
    if (!server_.start())
      return false;
    thread_ = std::thread([this] { server_.run(); });
    return true;
  }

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

class RawServerFixture {
public:
  explicit RawServerFixture(std::wstring pipe_name) : pipe_(std::move(pipe_name)) {
    if (!pipe_.create())
      throw std::runtime_error("raw test pipe create failed");
  }

  template <typename Body> void start(Body body) {
    thread_ = std::thread([this, body = std::move(body)] { body(pipe_); });
  }

  ~RawServerFixture() {
    pipe_.disconnect_client();
    if (thread_.joinable())
      thread_.join();
  }

private:
  PipeServer pipe_;
  std::thread thread_;
};

bool send_enveloped(PipeServer &pipe, MessageType type, std::uint64_t incarnation,
                    const std::vector<std::uint8_t> &body) {
  WireFrame frame;
  frame.type = type;
  frame.payload = envelop_response(incarnation, body);
  return pipe.send_frame(frame);
}

bool send_hello(PipeServer &pipe, std::uint64_t incarnation, std::uint32_t version,
                std::uint64_t session) {
  std::vector<std::uint8_t> body;
  detail::write_u32(body, version);
  detail::write_u64(body, session);
  return send_enveloped(pipe, MessageType::HelloResponse, incarnation, body);
}

bool raw_tip_hello(PipeClient &client, std::uint32_t version) {
  std::vector<std::uint8_t> body;
  detail::write_u32(body, version);
  if (client.send_request(MessageType::HelloRequest, body) != WriteOutcome::Written)
    return false;
  auto frame = client.recv_frame(5000ms);
  if (!frame || frame->type != MessageType::HelloResponse ||
      frame->payload.size() != response_envelope_size + 12)
    return false;
  detail::Reader r(frame->payload.data() + response_envelope_size, 12);
  auto reply_version = r.read_u32();
  auto session = r.read_u64();
  return reply_version && session && *reply_version == version && *session != 0;
}

std::atomic<int> g_bind_refused_calls{0};
void count_bind_refused(std::uint64_t) noexcept { ++g_bind_refused_calls; }

// ---------------------------------------------------------------------------
// 1. Protocol codec tests.
// ---------------------------------------------------------------------------

void test_protocol_codecs() {
  std::vector<std::uint8_t> entry;
  serialize_entry(entry, {1, 2, 3}, {true, true});
  require(read_entry(entry).has_value(), "entry round trip");
  entry.back() = 4;
  require(!read_entry(entry), "reserved entry flag");
  entry.back() = 0;
  entry.push_back(0);
  require(!read_entry(entry), "trailing entry byte");
  for (bool active : {false, true}) {
    BackendBatch sample;
    sample.disposition = BackendBatch::Disposition::Forward;
    sample.admission = active;
    std::vector<std::uint8_t> bytes;
    serialize(bytes, sample);
    auto result = deserialize_batch(bytes.data(), bytes.size());
    require(result && result->admission == active, "explicit admission survives Send");
    bytes[40] |= 12;
    require(!deserialize_batch(bytes.data(), bytes.size()), "invalid admission refused");
  }
  {
    BackendOperation pair{BackendOperation::Type::CommitText, "😀（）"};
    pair.commit_cursor = 7;
    std::vector<std::uint8_t> bytes;
    serialize(bytes, pair);
    auto decode = [&] {
      detail::Reader reader(bytes.data(), bytes.size());
      return deserialize_operation(reader);
    };
    auto parsed = decode();
    require(parsed && parsed->text == pair.text && parsed->commit_cursor == 7u,
            "one commit with a caret survives the wire");
    for (auto offset : {1, 6, 11}) {
      bytes[bytes.size() - 4] = static_cast<std::uint8_t>(offset);
      require(!decode(), "split code point or out-of-bounds caret refused");
    }
    bytes[bytes.size() - 4] = 7;
    bytes.front() = static_cast<std::uint8_t>(BackendOperation::Type::ForwardKey);
    require(!decode(), "only commits carry a caret");
    bytes.front() = static_cast<std::uint8_t>(pair.type);
    bytes.pop_back();
    require(!decode(), "truncated caret refused");
    pair.commit_cursor.reset();
    pair.pair_left = true;
    bytes.clear();
    serialize(bytes, pair);
    require(!decode(), "Left requires exactly two scalars");
    pair.text = "（）";
    bytes.clear();
    serialize(bytes, pair);
    parsed = decode();
    require(parsed && parsed->pair_left && !parsed->commit_cursor, "Left placement round trip");
    bytes.front() = static_cast<std::uint8_t>(BackendOperation::Type::ForwardKey);
    require(!decode(), "no key action on non-commit");
    pair.pass_over = "）";
    bytes.clear();
    serialize(bytes, pair);
    parsed = decode();
    require(parsed && parsed->pair_left && parsed->pass_over == pair.pass_over, "motion and mark");
    bytes.pop_back();
    require(!decode(), "truncated mark");
    pair.pass_over = pair.text;
    bytes.clear();
    serialize(bytes, pair);
    require(!decode(), "multi-scalar pass refused");
    pair.pass_over.clear();
    pair.pair_left = false;
    pair.paired_caret = true;
    bytes.clear();
    serialize(bytes, pair);
    require(!decode(), "fresh pair requires a caret");
    pair.commit_cursor = 3;
    bytes.clear();
    serialize(bytes, pair);
    parsed = decode();
    require(parsed && parsed->paired_caret && parsed->commit_cursor == 3u,
            "module-confirmed caret pair");
    pair.commit_cursor = 6;
    bytes.clear();
    serialize(bytes, pair);
    require(!decode(), "fresh pair requires the caret between the marks");
    BackendStimulus stimulus{{1, 2, 3}, 1, BackendStimulus::Type::Character, '('};
    stimulus.preceding = ApplicationInput::Digit;
    stimulus.pair_focus_matches = true;
    bytes.clear();
    serialize(bytes, stimulus);
    const auto restored = deserialize_stimulus(bytes.data(), bytes.size());
    require(restored && restored->pair_focus_matches &&
                restored->preceding == ApplicationInput::Digit, "focus and preceding independent");
  }
  require(protocol_version == 14, "protocol_version is 14");
  require(settings_api_version == 7 && save_personal_data_api_version == 7 && settings_quick_phrase_api_version == 5 && settings_api_min_version == 1,
          "settings API version 7, QuickPhrase 5 with min 1");
  require(max_message_payload == 65536 && max_payload_for(MessageType::SendResponse) == 65536,
          "general frame bound stays 65536");

  require(classify_input_mode(true, true, "shuangpin", "pinyin") == 2, "classify shuangpin");
  require(classify_input_mode(true, true, "pinyin", "shuangpin") == 3, "classify pinyin");
  require(classify_input_mode(true, false, "pinyin", "pinyin") == 1,
          "inactive off slot named pinyin classifies inactive");
  require(classify_input_mode(true, false, "shuangpin", "shuangpin") == 1,
          "inactive off slot named shuangpin classifies inactive");
  require(classify_input_mode(true, true, "keyboard-us", "pinyin") == 4,
          "unsupported active method classifies other active");
  require(classify_input_mode(true, false, "", "pinyin") == 0, "empty inactive method is unknown");
  require(classify_input_mode(true, true, "", "pinyin") == 0, "empty active method is unknown");
  require(classify_input_mode(false, true, "pinyin", "pinyin") == 0,
          "missing observation is unknown");
  require(classify_input_mode(true, true, "pinyin", "") == 0, "empty off slot is unknown");

  // BindReply codec: exact 2 bytes, refused carries mode 0, strict length checks.
  {
    std::vector<std::uint8_t> bytes;
    serialize(bytes, BindReply{true, 2});
    require(bytes.size() == 2 && bytes[0] == 1 && bytes[1] == 2, "accepted bind body bytes");
    auto ok = deserialize_bind_reply(bytes.data(), bytes.size());
    require(ok && ok->accepted && ok->mode == 2, "bind reply accepted round-trip");
    bytes[1] = 0x82;
    auto reserved = deserialize_bind_reply(bytes.data(), bytes.size());
    require(reserved && reserved->mode == 0x82, "reserved bind code cannot alias shuangpin");
    std::vector<std::uint8_t> refused;
    serialize(refused, BindReply{false, 0});
    auto no = deserialize_bind_reply(refused.data(), refused.size());
    require(no && !no->accepted && no->mode == 0, "bind reply refused round-trip");
    for (std::size_t size : {std::size_t(0), std::size_t(1)}) {
      std::uint8_t short_bytes[2] = {1, 3};
      require(!deserialize_bind_reply(short_bytes, size), "short bind reply rejected");
    }
    bytes.push_back(0);
    require(!deserialize_bind_reply(bytes.data(), bytes.size()), "excess bind byte rejected");
  }

  // Every 7-bit mode code (including reserved codes 5..127) x both historical Boolean values.
  for (int code = 0; code <= 127; ++code) {
    for (int was_active = 0; was_active < 2; ++was_active) {
      BackendBatch batch;
      batch.backend_session_id = 99;
      batch.binding = {10, 20, 30};
      batch.stimulus_id = 5;
      batch.disposition = BackendBatch::Disposition::Forward;
      batch.context_was_active = was_active != 0;
      batch.mode = static_cast<std::uint8_t>(code);
      batch.transport_generated = true; // client-local flag never crosses the wire
      batch.operations.push_back({BackendOperation::Type::CommitText, "hi", {}, false});
      batch.operations.push_back({BackendOperation::Type::ForwardKey, "n", {}, true});

      std::vector<std::uint8_t> ops_only;
      for (const auto &op : batch.operations)
        serialize(ops_only, op);

      std::vector<std::uint8_t> buf;
      serialize(buf, batch);
      // Fixed header is 46 bytes and grows by zero bytes relative to v10.
      require(buf.size() == 46 + ops_only.size(), "batch header size unchanged");
      require(buf[40] == static_cast<std::uint8_t>(batch.disposition), "disposition byte at 40");
      const auto expected_byte = static_cast<std::uint8_t>(
          (was_active ? 1 : 0) | ((code & 0x7F) << 1));
      require(buf[41] == expected_byte, "packed activity/mode byte at 41");
      require(read_u32_at(buf, 42) == 2, "op_count u32 at 42-45 unchanged");
      require(std::equal(ops_only.begin(), ops_only.end(), buf.begin() + 46),
              "operation bytes byte-for-byte unchanged");

      auto decoded = deserialize_batch(buf.data(), buf.size());
      require(decoded && decoded->context_was_active == (was_active != 0) &&
                  decoded->mode == static_cast<std::uint8_t>(code) &&
                  decoded->disposition == batch.disposition && !decoded->transport_generated &&
                  decoded->operations.size() == 2 &&
                  decoded->operations[0].text == "hi" &&
                  decoded->operations[1].type == BackendOperation::Type::ForwardKey &&
                  decoded->operations[1].original_key,
              "batch mode and legacy Boolean round-trip independently");

      // Trailing byte, missing trailing byte and truncated fixed header all fail closed.
      auto trailing = buf;
      trailing.push_back(0x5A);
      require(!deserialize_batch(trailing.data(), trailing.size()),
              "batch trailing byte rejected with mode present");
      auto truncated_op = buf;
      truncated_op.pop_back();
      require(!deserialize_batch(truncated_op.data(), truncated_op.size()),
              "truncated batch operation rejected");
      require(!deserialize_batch(buf.data(), 41), "batch missing activity/mode byte rejected");
      require(!deserialize_batch(buf.data(), 45), "batch truncated op_count rejected");
    }
  }
}

// ---------------------------------------------------------------------------
// 2. Real HostServer + IpcBackend wire behavior with deterministic fake engine.
// ---------------------------------------------------------------------------

void test_host_and_client_wire() {
  const std::wstring pipe = test_pipe_name("host-wire");
  auto fake_owner = std::make_unique<ModeFakeBackend>(555);
  ModeFakeBackend *fake = fake_owner.get();
  fake->set_bind_mode(2);
  fake->set_send_script(Disposition::Forward, false, 2,
                        {{BackendOperation::Type::ForwardKey, "Tab", {}, true}});
  RunningHost host(std::move(fake_owner), pipe, kIncA);
  require(host.start(), "wire test Host started");

  {
    IpcBackend client(pipe, &count_bind_refused);
    require(ensure_client_link(client), "IpcBackend connect v14 Host");
    require(client.session_id() == 555, "session id from v14 Hello");
    std::uint8_t mode = 99;
    const Binding b1{41, 1, 1};
    require(client.bind_with_mode(b1, mode) && mode == 2,
            "first bind over wire returns shuangpin mode 2");
    auto state = client.enter(b1, {true, true});
    require(state && state->active && state->mode == 1, "entry admission independent of display");
    require(!client.enter({41, 1, 2}, {}) && client.healthy(), "stale entry refused");
    fake->set_bind_mode(3);
    const Binding b2{42, 1, 1};
    require(client.bind(b2), "plain bind() still consumes 2-byte v14 BindResponse");
    // Plain bind dropped the mode locally; bind_with_mode on another binding sees 3.
    const Binding b3{43, 1, 1};
    require(client.bind_with_mode(b3, mode) && mode == 3,
            "second bind with independent mode 3 over wire");

    // Send carries mode in bits 1..7 and historical Boolean in bit 0, disposition Forward.
    auto batch = client.send(character_stimulus(b1, 1, 'n'));
    require(batch.disposition == Disposition::Forward && batch.mode == 2 &&
                !batch.context_was_active && !batch.transport_generated &&
                batch.operations.size() == 1 &&
                batch.operations[0].type == BackendOperation::Type::ForwardKey &&
                batch.operations[0].text == "Tab" && batch.operations[0].original_key,
            "SendResponse over pipe separates Forward, mode 2 and bool false");
    fake->set_send_script(Disposition::Consumed, true, 1,
                          {{BackendOperation::Type::SetPreedit, "x", {}, false}});
    batch = client.send(character_stimulus(b1, 2, 'n'));
    require(batch.disposition == Disposition::Consumed && batch.mode == 1 &&
                batch.context_was_active && batch.operations.size() == 1 &&
                batch.operations[0].text == "x",
            "SendResponse over pipe separates Consumed, mode 1 and bool true");

    // Refused bind returns false, mode 0, and keeps the refusal callback semantics.
    const int refused_before = g_bind_refused_calls.load();
    fake->refuse_next_bind(true);
    const Binding refused_binding{44, 1, 1};
    mode = 7;
    require(!client.bind_with_mode(refused_binding, mode) && mode == 0,
            "refused bind returns false with mode 0");
    require(g_bind_refused_calls.load() == refused_before + 1,
            "refused bind still invokes on_bind_refused observer");
    require(client.healthy(), "refused bind does not drop a healthy v14 link");
    fake->refuse_next_bind(false);

    // A backend Reject never invents a sample; an unknown context Reject from Host is mode 0.
    fake->reject_once();
    batch = client.send(character_stimulus(b1, 3, 'a'));
    require(batch.disposition == Disposition::Reject && batch.mode == 0,
            "rejected Send returns mode 0");
    batch = client.send(character_stimulus({999, 1, 1}, 1, 'a'));
    require(batch.disposition == Disposition::Reject && batch.mode == 0 &&
                !batch.transport_generated,
            "Host unknown-context Reject carries mode 0");

    // Reset and Unbind replies are unchanged (1-byte Boolean, empty body).
    require(client.reset(b1), "reset Boolean reply unchanged");
    client.unbind(b2);
    batch = client.send(character_stimulus(b2, 1, 'a'));
    require(batch.disposition == Disposition::Reject && batch.mode == 0,
            "unbound context Send after unbind is Reject with mode 0");
  }

  // Raw byte-level checks on a second fresh connection to the same Host.
  {
    PipeClient raw(pipe);
    require(connect_raw_pipe(raw), "raw PipeClient connects");
    require(raw_tip_hello(raw, protocol_version), "raw v14 Hello succeeds");

    std::vector<std::uint8_t> bind_body;
    serialize(bind_body, Binding{77, 2, 3});
    require(raw.send_request(MessageType::BindRequest, bind_body) == WriteOutcome::Written,
            "raw BindRequest written");
    auto bind_resp = raw.recv_frame(5000ms);
    require(bind_resp && bind_resp->type == MessageType::BindResponse &&
                bind_resp->payload.size() == response_envelope_size + 2,
            "raw BindResponse is envelope + exactly 2 bytes");
    detail::Reader envelope(bind_resp->payload.data(), response_envelope_size);
    require(envelope.read_u64().value_or(0) == kIncA, "BindResponse envelope incarnation");
    require(bind_resp->payload[8] == 1 && bind_resp->payload[9] == 3,
            "BindResponse body bytes are acceptance=1 and mode=3");

    // Send on this raw connection with client binding 77.
    BackendStimulus stim = character_stimulus({77, 2, 3}, 1, 'k');
    std::vector<std::uint8_t> send_body;
    serialize(send_body, stim);
    require(raw.send_request(MessageType::SendRequest, send_body) == WriteOutcome::Written,
            "raw SendRequest written");
    auto send_resp = raw.recv_frame(5000ms);
    require(send_resp && send_resp->type == MessageType::SendResponse, "raw SendResponse type");
    auto decoded = deserialize_batch(send_resp->payload.data() + response_envelope_size,
                                     send_resp->payload.size() - response_envelope_size);
    require(decoded && decoded->mode == 1 && decoded->context_was_active,
            "raw SendResponse body decodes packed activity byte");

    require(raw.send_request(MessageType::ResetRequest, bind_body) == WriteOutcome::Written,
            "raw ResetRequest written");
    auto reset_resp = raw.recv_frame(5000ms);
    require(reset_resp && reset_resp->type == MessageType::ResetResponse &&
                reset_resp->payload.size() == response_envelope_size + 1 &&
                reset_resp->payload[8] == 1,
            "ResetResponse remains a single Boolean byte after envelope");

    require(raw.send_request(MessageType::UnbindRequest, bind_body) == WriteOutcome::Written,
            "raw UnbindRequest written");
    auto unbind_resp = raw.recv_frame(5000ms);
    require(unbind_resp && unbind_resp->type == MessageType::UnbindResponse &&
                unbind_resp->payload.size() == response_envelope_size,
            "UnbindResponse keeps its unchanged body shape");
    raw.disconnect();
  }

  host.stop_and_join();
}

// ---------------------------------------------------------------------------
// 3. Full-bound (65,536-byte payload) frames and one-byte-over rejection.
// ---------------------------------------------------------------------------

void test_full_bound_frames() {
  const std::wstring pipe = test_pipe_name("full-bound");
  auto fake_owner = std::make_unique<ModeFakeBackend>(556);
  ModeFakeBackend *fake = fake_owner.get();
  std::vector<BackendOperation> ops;
  for (int i = 0; i < 7; ++i) {
    BackendOperation op;
    op.type = BackendOperation::Type::ForwardKey;
    op.text.assign(8192, static_cast<char>('a' + i));
    op.original_key = true;
    ops.push_back(op);
  }
  BackendOperation last;
  last.type = BackendOperation::Type::ForwardKey;
  last.text.assign(8090, static_cast<char>('h'));
  last.original_key = false;
  ops.push_back(last);
  fake->set_custom_ops(ops, Disposition::Consumed, true, 3);

  RunningHost host(std::move(fake_owner), pipe, kIncA);
  require(host.start(), "full-bound Host started");
  {
    IpcBackend client(pipe);
    require(ensure_client_link(client), "full-bound client connect");
    const Binding binding{61, 1, 1};
    std::uint8_t mode = 0;
    require(client.bind_with_mode(binding, mode) && mode == 3, "full-bound fixture bind");
    auto batch = client.send(character_stimulus(binding, 1, 'n'));
    require(batch.disposition == Disposition::Consumed && batch.mode == 3 &&
                batch.context_was_active && batch.operations.size() == 8,
            "formerly maximum-size reply with nonzero mode decodes intact");
    for (std::size_t i = 0; i < 8; ++i)
      require(batch.operations[i].text == ops[i].text &&
                  batch.operations[i].type == BackendOperation::Type::ForwardKey,
              "every full-bound operation string survives exactly");
    require(client.healthy(), "full-bound reply keeps the link healthy");
  }
  host.stop_and_join();

  // One byte past the frame bound (envelope + body = 65,537) is refused by the client reader.
  const std::wstring over_pipe = test_pipe_name("over-bound");
  {
    RawServerFixture server(over_pipe);
    server.start([&](PipeServer &p) {
      if (!p.wait_for_client(5000ms))
        return;
      auto hello = p.recv_frame(5000ms);
      if (!hello || hello->type != MessageType::HelloRequest)
        return;
      if (!send_hello(p, kIncA, protocol_version, 700))
        return;
      auto send = p.recv_frame(5000ms);
      if (!send || send->type != MessageType::SendRequest)
        return;
      BackendBatch big;
      big.backend_session_id = 700;
      big.disposition = Disposition::Consumed;
      big.mode = 2;
      std::vector<std::uint8_t> body;
      serialize(body, big);
      body.resize(max_message_payload - response_envelope_size + 1, 0xAB); // body 65,529
      WireFrame frame;
      frame.type = MessageType::SendResponse;
      frame.payload = envelop_response(kIncA, body);
      p.send_frame(frame);
      std::this_thread::sleep_for(100ms);
      p.disconnect_client();
    });

    IpcBackend client(over_pipe);
    require(client.connect(5000ms), "over-bound client connect");
    auto batch = client.send(character_stimulus({62, 1, 1}, 1, 'n'));
    require(batch.disposition == Disposition::Reject && batch.mode == 0 &&
                batch.operations.empty(),
            "frame of 65,537 payload bytes is refused with Reject mode 0");
    require(!client.healthy(), "oversized frame drops the link");
  }
}

// ---------------------------------------------------------------------------
// 4. Version refusal (13<->14 TIP and Settings), malformed frames, late/stale replies.
// ---------------------------------------------------------------------------

void test_version_refusals() {
  // TIP -> real v14 Host: Hello(10/11/12/13) and Hello(15) get version=0, session=0, and the Host
  // does NOT necessarily close the pipe on a zero reply (TIP loop checks connection liveness).
  {
    const std::wstring pipe = test_pipe_name("tip-refuse-host");
    RunningHost host(std::make_unique<ModeFakeBackend>(901), pipe, kIncA);
    require(host.start(), "TIP refusal Host started");
    for (const std::uint32_t offered : {std::uint32_t(10), std::uint32_t(11), std::uint32_t(12),
                                        std::uint32_t(13), std::uint32_t(15)}) {
      PipeClient raw(pipe);
      require(connect_raw_pipe(raw), "raw TIP refusal client connected");
      std::vector<std::uint8_t> body;
      detail::write_u32(body, offered);
      require(raw.send_request(MessageType::HelloRequest, body) == WriteOutcome::Written,
              "raw Hello sent");
      auto reply = raw.recv_frame(5000ms);
      require(reply && reply->type == MessageType::HelloResponse, "HelloResponse received");
      detail::Reader r(reply->payload.data(), reply->payload.size());
      auto envelope = r.read_u64();
      auto version = r.read_u32();
      auto session = r.read_u64();
      require(envelope && *envelope == kIncA && version && *version == 0 && session &&
                  *session == 0 && r.at_end(),
              "v14 Host refuses non-14 TIP Hello with version=0 and session=0");
      require(raw.connected(),
              "zero version reply alone does not disconnect the TIP pipe (liveness is separate)");
      raw.disconnect();
      require(!raw.connected(), "client drops its link after refused Hello");
    }
    // Matching 14 succeeds on the same Host.
    {
      PipeClient raw(pipe);
      require(connect_raw_pipe(raw) && raw_tip_hello(raw, 14), "matching TIP 14 Hello succeeds");
    }
    host.stop_and_join();
  }

  // Earlier Hosts -> real v14 IpcBackend: return zero or an older version, client refuses
  // before any Bind/Send, drops its own link and reports protocol refusal.
  for (int variant = 0; variant < 5; ++variant) {
    const std::wstring pipe = test_pipe_name("strict-v10-server");
    RawServerFixture server(pipe);
    std::atomic<int> non_hello_frames{0};
    server.start([&, variant](PipeServer &p) {
      if (!p.wait_for_client(5000ms))
        return;
      auto hello = p.recv_frame(5000ms);
      if (!hello || hello->type != MessageType::HelloRequest)
        return;
      detail::Reader hr(hello->payload.data(), hello->payload.size());
      auto offered = hr.read_u32();
      if (!offered || *offered != 10) {
        // A genuine old Host answers zero. Also reject explicit older versions.
        constexpr std::uint32_t replies[] = {0, 10, 11, 12, 13};
        send_hello(p, kIncA, replies[variant], 77);
      }
      while (p.client_connected()) {
        auto extra = p.recv_frame(1500ms);
        if (!extra)
          break;
        ++non_hello_frames;
      }
    });

    IpcBackend client(pipe);
    require(!client.connect(3000ms), "v14 IpcBackend refuses older Hosts");
    require(!client.healthy() && client.link_status().state == LinkState::Disconnected,
            "refused handshake leaves client Disconnected (liveness check fails)");
    require(client.last_connect_failure().stage == ConnectStage::HelloProtocol,
            "refusal is classified as HelloProtocol, not transport write");
    std::this_thread::sleep_for(200ms);
    require(non_hello_frames.load() == 0, "no request or replay sent after refused Hello");
  }

  // Settings raw Hello against real v14 Host: protocol 10/11/12/13 and 15 get version=0 +
  // VersionMismatch and the settings API is 7; api=1, 5, 6 and 7 on protocol 14 succeed.
  {
    const std::wstring pipe = test_pipe_name("settings-version");
    auto fake_owner = std::make_unique<ModeFakeBackend>(902);
    ModeFakeBackend *fake = fake_owner.get();
    RunningHost host(std::move(fake_owner), pipe, kIncA);
    require(host.start(), "Settings refusal Host started");

    for (const std::uint32_t offered : {std::uint32_t(10), std::uint32_t(11), std::uint32_t(12),
                                        std::uint32_t(13), std::uint32_t(15)}) {
      PipeClient raw(pipe);
      require(connect_raw_pipe(raw), "raw settings client connected");
      const auto hello_body = serialize_settings_hello(offered, settings_api_version);
      require(raw.send_request(MessageType::SettingsHelloRequest, hello_body) ==
                  WriteOutcome::Written,
              "SettingsHelloRequest sent");
      auto reply = raw.recv_frame(5000ms);
      require(reply && reply->type == MessageType::SettingsHelloResponse, "SettingsHello reply");
      detail::Reader r(reply->payload.data(), reply->payload.size());
      auto envelope = r.read_u64();
      auto version = r.read_u32();
      auto session = r.read_u64();
      auto api = r.read_u32();
      auto status = deserialize_settings_status(r);
      require(envelope && *envelope == kIncA && version && *version == 0 && session &&
                  *session == 0 && api && *api == 7 && status &&
                  status->status == SettingsStatus::VersionMismatch && r.at_end(),
              "Settings protocol mismatch returns version=0, VersionMismatch, api=7");
      // A subsequent operation is not dispatched to the backend and the pipe is closed.
      (void)raw.send_request(MessageType::SettingsGetSelectionRequest, {});
      auto after = raw.recv_frame(3000ms);
      require(!after, "no settings operation is served after a refused SettingsHello");
      require(fake->settings_get_selection_calls() == 0,
              "backend settings method never invoked for refused protocol");
      raw.disconnect();
    }

    // API version older than min is refused on protocol 14 with protocol field 14 kept.
    {
      PipeClient raw(pipe);
      require(connect_raw_pipe(raw), "api-mismatch client connected");
      const auto hello_body = serialize_settings_hello(14, settings_api_min_version - 1);
      require(raw.send_request(MessageType::SettingsHelloRequest, hello_body) ==
                  WriteOutcome::Written,
              "api-mismatch hello written");
      auto reply = raw.recv_frame(5000ms);
      require(reply && reply->payload.size() > response_envelope_size + 16,
              "api-mismatch reply carries payload");
      detail::Reader r(reply->payload.data() + response_envelope_size,
                       reply->payload.size() - response_envelope_size);
      auto version = r.read_u32();
      (void)r.read_u64();
      (void)r.read_u32();
      auto status = deserialize_settings_status(r);
      require(version && *version == 14 && status &&
                  status->status == SettingsStatus::VersionMismatch,
              "API version refusal is independent of matching transport 14");
      raw.disconnect();
    }

    // Matching 14 with api 1, 5, 6 and 7 all succeed and execute one settings read.
    for (const std::uint32_t api_offer : {std::uint32_t(1), settings_quick_phrase_api_version, application_api_version, settings_api_version}) {
      PipeClient raw(pipe);
      require(connect_raw_pipe(raw), "matching settings client connected");
      require(raw.send_request(MessageType::SettingsHelloRequest,
                               serialize_settings_hello(14, api_offer)) == WriteOutcome::Written,
              "matching SettingsHello sent");
      auto reply = raw.recv_frame(5000ms);
      require(reply && reply->type == MessageType::SettingsHelloResponse, "matching reply");
      detail::Reader r(reply->payload.data() + response_envelope_size,
                       reply->payload.size() - response_envelope_size);
      auto version = r.read_u32();
      auto session = r.read_u64();
      auto api = r.read_u32();
      auto status = deserialize_settings_status(r);
      require(version && *version == 14 && session && *session == 902 && api && *api == 7 &&
                  status && status->status == SettingsStatus::Ok,
              "matching SettingsHello returns protocol 14, api 7 and Ok");
      require(raw.send_request(MessageType::SettingsGetSelectionRequest, {}) ==
                  WriteOutcome::Written,
              "settings request after matching hello written");
      auto selection_reply = raw.recv_frame(5000ms);
      require(selection_reply &&
                  selection_reply->type == MessageType::SettingsGetSelectionResponse,
              "settings request executed for matching handshake");
      raw.disconnect();
    }
    require(fake->settings_get_selection_calls() == 4, "exactly four allowed settings reads ran");
    host.stop_and_join();
  }
}

void test_malformed_late_and_stale_replies() {
  const auto endpoint = test_pipe_name("entry");
  IpcBackend entering(endpoint);
  require(!entering.enter({5, 1, 1}, {}), "absent Host has no entry result");
  for (int variant = 0; variant < 4; ++variant) {
    RawServerFixture server(endpoint);
    server.start([variant](PipeServer &p) {
      if (!p.wait_for_client(5000ms) || !p.recv_frame(5000ms))
        return;
      send_hello(p, kIncA, protocol_version, 800);
      auto request = p.recv_frame(5000ms);
      if (!request || request->type != MessageType::EntryRequest)
        return;
      if (variant != 0) {
        auto body = entry_reply(EntryState{true, 2, "_WwG"});
        if (variant == 1)
          body.push_back(0);
        send_enveloped(p, MessageType::EntryResponse, variant == 2 ? kForeignInc : kIncA, body);
      }
      if (variant != 3)
        require(!p.recv_frame(3000ms), "entry never retries on its own");
      // The fixture closes the pipe after the client reads the final reply.
    });
    require(entering.connect(5000ms), "connect for entry");
    auto answer = entering.enter({5, 1, 1}, {});
    if (variant == 3) {
      require(answer && answer->active && answer->pair_focus_class == "_WwG",
              "new connection admits Chinese and carries focus rule");
    } else {
      require(!answer && !entering.healthy(), "hung, malformed or replaced Host drops link");
    }
  }
  // Malformed BindResponse bodies (1 or 3 bytes) and wrong envelope -> false, mode 0, drop link.
  for (int variant = 0; variant < 3; ++variant) {
    const std::wstring pipe = test_pipe_name("bad-bind");
    RawServerFixture server(pipe);
    server.start([&, variant](PipeServer &p) {
      if (!p.wait_for_client(5000ms))
        return;
      auto hello = p.recv_frame(5000ms);
      if (!hello || hello->type != MessageType::HelloRequest)
        return;
      send_hello(p, kIncA, protocol_version, 800);
      auto req = p.recv_frame(5000ms);
      if (!req || req->type != MessageType::BindRequest)
        return;
      std::vector<std::uint8_t> body{1}; // 1-byte legacy body
      if (variant == 1)
        body = {1, 3, 0}; // 3 bytes: excess
      if (variant == 2)
        body = {1, 3}; // wrong envelope
      const std::uint64_t env_inc = variant == 2 ? kForeignInc : kIncA;
      send_enveloped(p, MessageType::BindResponse, env_inc, body);
      p.recv_frame(3000ms); // observe whether client drops us without another request
      p.disconnect_client();
    });

    IpcBackend client(pipe);
    require(client.connect(5000ms), "malformed bind client connected");
    std::uint8_t mode = 99;
    require(!client.bind_with_mode({5, 1, 1}, mode) && mode == 0,
            "malformed/wrong-envelope BindResponse returns false and mode 0");
    require(!client.healthy() && client.link_status().state == LinkState::Disconnected,
            "malformed/wrong-envelope BindResponse drops the link");
  }

  // Malformed SendResponse (missing activity/mode byte or trailing byte) -> Reject mode 0 + drop.
  for (int variant = 0; variant < 2; ++variant) {
    const std::wstring pipe = test_pipe_name("bad-send");
    RawServerFixture server(pipe);
    server.start([&, variant](PipeServer &p) {
      if (!p.wait_for_client(5000ms))
        return;
      auto hello = p.recv_frame(5000ms);
      if (!hello || hello->type != MessageType::HelloRequest)
        return;
      send_hello(p, kIncA, protocol_version, 801);
      auto req = p.recv_frame(5000ms);
      if (!req || req->type != MessageType::SendRequest)
        return;
      BackendBatch batch;
      batch.backend_session_id = 801;
      batch.disposition = Disposition::Consumed;
      batch.context_was_active = true;
      batch.mode = 3;
      batch.operations.push_back({BackendOperation::Type::CommitText, "字", {}, false});
      std::vector<std::uint8_t> body;
      serialize(body, batch);
      if (variant == 0) {
        // Remove the activity/mode byte at offset 41 (leaves an invalid op_count/size).
        body.erase(body.begin() + 41);
      } else {
        body.push_back(0x99); // trailing byte
      }
      send_enveloped(p, MessageType::SendResponse, kIncA, body);
      std::this_thread::sleep_for(100ms);
      p.disconnect_client();
    });

    IpcBackend client(pipe);
    require(client.connect(5000ms), "malformed send client connected");
    auto batch = client.send(character_stimulus({6, 1, 1}, 1, 'n'));
    require(batch.disposition == Disposition::Reject && batch.mode == 0 &&
                !batch.context_was_active && batch.operations.empty(),
            "malformed SendResponse yields Reject with mode 0 and no stale sample");
    require(!client.healthy(), "malformed SendResponse drops link");
  }

  // Late response after timeout and foreign-incarnation response with a plausible mode:
  // both rejected with mode 0, never replayed.
  {
    const std::wstring pipe = test_pipe_name("late-reply");
    RawServerFixture server(pipe);
    std::atomic<int> send_count{0};
    server.start([&](PipeServer &p) {
      if (!p.wait_for_client(5000ms))
        return;
      auto hello = p.recv_frame(5000ms);
      if (!hello || hello->type != MessageType::HelloRequest)
        return;
      send_hello(p, kIncA, protocol_version, 802);
      auto req = p.recv_frame(5000ms);
      if (!req || req->type != MessageType::SendRequest)
        return;
      ++send_count;
      std::this_thread::sleep_for(2300ms); // longer than the 2000 ms client request timeout
      BackendBatch late;
      late.backend_session_id = 802;
      late.binding = {7, 1, 1};
      late.stimulus_id = 1;
      late.disposition = Disposition::Consumed;
      late.context_was_active = true;
      late.mode = 3;
      late.operations.push_back({BackendOperation::Type::CommitText, "late", {}, false});
      std::vector<std::uint8_t> body;
      serialize(body, late);
      send_enveloped(p, MessageType::SendResponse, kIncA, body);
      std::this_thread::sleep_for(200ms);
      p.disconnect_client();
    });

    IpcBackend client(pipe);
    require(client.connect(5000ms), "late client connected");
    auto batch = client.send(character_stimulus({7, 1, 1}, 1, 'n'));
    require(batch.disposition == Disposition::Reject && batch.mode == 0 &&
                batch.operations.empty() && !client.healthy(),
            "late reply after timeout is rejected with mode 0 and link dropped");
    auto next = client.send(character_stimulus({7, 1, 1}, 2, 'm'));
    require(next.transport_generated && next.disposition == Disposition::Forward &&
                next.mode == 0 && send_count.load() == 1,
            "after late reply next stimulus is synthetic pre-write Forward with mode 0 and no replay");
  }

  {
    const std::wstring pipe = test_pipe_name("foreign-mode");
    RawServerFixture server(pipe);
    server.start([&](PipeServer &p) {
      if (!p.wait_for_client(5000ms))
        return;
      auto hello = p.recv_frame(5000ms);
      if (!hello || hello->type != MessageType::HelloRequest)
        return;
      send_hello(p, kIncA, protocol_version, 803);
      auto req = p.recv_frame(5000ms);
      if (!req || req->type != MessageType::SendRequest)
        return;
      BackendBatch foreign;
      foreign.backend_session_id = 803;
      foreign.disposition = Disposition::Consumed;
      foreign.context_was_active = true;
      foreign.mode = 2;
      std::vector<std::uint8_t> body;
      serialize(body, foreign);
      send_enveloped(p, MessageType::SendResponse, kForeignInc, body);
      p.recv_frame(3000ms);
      p.disconnect_client();
    });

    IpcBackend client(pipe);
    require(client.connect(5000ms), "foreign client connected");
    auto batch = client.send(character_stimulus({8, 1, 1}, 1, 'n'));
    require(batch.disposition == Disposition::Reject && batch.mode == 0 &&
                !batch.context_was_active && !client.healthy(),
            "foreign-incarnation mode sample is never accepted (mode 0, link dropped)");
  }

  // Refused client pre-write forward has mode 0 and transport_generated = true.
  {
    IpcBackend offline(test_pipe_name("never-started"));
    auto batch = offline.send(character_stimulus({9, 1, 1}, 1, 'n'));
    require(batch.transport_generated && batch.disposition == Disposition::Forward &&
                batch.mode == 0,
            "pre-write forward never carries a mode sample");
  }
}

// ---------------------------------------------------------------------------
// 5. Same-Host reconnect and Host replacement return new bind mode samples.
// ---------------------------------------------------------------------------

void test_reconnect_and_replacement_modes() {
  // One long-lived client across three sequential Host lifetimes on one pipe name:
  // round 0 initial Host (inc A, mode 3), round 1 same Host identity on a new connection
  // generation (inc A, mode 1), round 2 replacement Host (inc B, mode 2).
  const std::wstring pipe = test_pipe_name("reconnect-modes");
  IpcBackend client(pipe);
  std::uint64_t prev_generation = 0;
  for (int round = 0; round < 3; ++round) {
    auto fake = std::make_unique<ModeFakeBackend>(static_cast<std::uint64_t>(920 + round));
    const std::uint8_t expected = static_cast<std::uint8_t>(round == 0 ? 3 : (round == 1 ? 1 : 2));
    fake->set_bind_mode(expected);
    const std::uint64_t inc = round == 2 ? kIncB : kIncA;
    RunningHost host(std::move(fake), pipe, inc);
    require(host.start(), "lifetime Host started");
    require(ensure_client_link(client), "lifetime ensure_link");
    const auto link = client.link_status();
    require(link.state == LinkState::Established && link.host_incarnation == inc &&
                link.connection_generation > prev_generation,
            "link generation advances across reconnect and Host replacement");
    if (round == 2)
      require(inc != kIncA, "Host replacement uses a different incarnation");
    std::uint8_t mode = 0xEE;
    require(client.bind_with_mode({23, 1, 1}, mode) && mode == expected,
            "accepted bind after reconnect/replacement supplies that Host's mode");
    prev_generation = link.connection_generation;
    host.stop_and_join();
    auto dead = client.send(character_stimulus({23, 1, 1}, 100, 'x'));
    require(dead.mode == 0 && !client.healthy(),
            "dead link send yields no mode sample and drops local link");
  }
}

// ---------------------------------------------------------------------------
// 6. Real pinned engine: labels/states confirmed via R52 records, mode before suppression.
// ---------------------------------------------------------------------------

#ifndef FUSION_CLIENT_TESTS_ONLY
std::uint8_t pinyin_or_shuangpin_code(const std::string &method) {
  return method == "shuangpin" ? static_cast<std::uint8_t>(InputModeCode::Shuangpin)
                               : static_cast<std::uint8_t>(InputModeCode::Pinyin);
}

void toggle_shift_direct(Backend &backend, const Binding &binding, std::uint64_t &next_id,
                         std::uint8_t expected_after) {
  auto down = backend.send(shift_stimulus(binding, next_id++, false));
  require(down.disposition != Disposition::Reject,
          "Shift_L down reaches the engine without rejection");
  auto up = backend.send(shift_stimulus(binding, next_id++, true));
  require(up.mode == expected_after,
          "accepted Shift release samples the new engine state on its own result");
}

void test_real_engine_direct() {
  // ---- Instance 1: Pinyin fixture (off slot is shuangpin). ----
  {
    FcitxBackendOptions options;
    options.fixture_input_methods = {"pinyin"};
    options.fixture_default_method = "pinyin";
    auto backend = make_fcitx_backend(options);
    require(backend && backend->healthy(), "in-process pinyin Fcitx backend healthy");

    ImList im_list;
    std::string error;
    require(backend->settings_get_im_list(im_list, error) == SettingsStatus::Ok,
            "settings_get_im_list works on fixture");
    require(im_list.fallback == "pinyin" && !im_list.enabled.empty() &&
                im_list.enabled.front() == "pinyin",
            "pinned labels: DefaultIM and enabled method are pinyin");

    const Binding a{101, 1, 1};
    std::uint8_t mode = 0;
    require(backend->bind_with_mode(a, mode) && mode == 3,
            "first pinyin fixture bind returns active pinyin code 3 before any Send");

    // Test-only drain of R52 queue confirms pinned label/state format (product code never
    // consumes this queue for the indicator).
    auto changes = backend->take_engine_state_changes();
    bool found_focus = false;
    for (const auto &change : changes) {
      if (change.active && change.input_method == "pinyin" &&
          std::string(change.trigger) == "focus")
        found_focus = true;
    }
    require(found_focus, "R52 focus record carries active=true and input_method='pinyin'");

    // Refused duplicate bind: false, mode 0, live context unaffected.
    std::uint8_t dup_mode = 9;
    require(!backend->bind_with_mode(a, dup_mode) && dup_mode == 0,
            "refused duplicate bind yields mode 0");

    std::uint64_t next_id = 1;
    // Shift to English: release samples Inactive (1) even though off slot name is shuangpin.
    toggle_shift_direct(*backend, a, next_id, 1);
    changes = backend->take_engine_state_changes();
    bool found_inactive_shuangpin = false;
    for (const auto &change : changes) {
      if (!change.active && change.input_method == "shuangpin")
        found_inactive_shuangpin = true;
    }
    require(found_inactive_shuangpin,
            "inactive context resolves off slot named 'shuangpin' with active=false");

    // Repeat suppression: clear R52 queue, then three inactive forwarded keys all sample 1
    // while the R52 queue stays empty (proves capture before suppression, no queue use).
    require(backend->take_engine_state_changes().empty(), "queue drained before repeat check");
    for (char ch : {'n', 'm', 'v'}) {
      auto batch = backend->send(character_stimulus(a, next_id++, ch));
      require(batch.disposition == Disposition::Forward && !batch.context_was_active &&
                  batch.mode == 1,
              "inactive ordinary forward reports mode 1 and legacy context_was_active=false");
    }
    require(backend->take_engine_state_changes().empty(),
            "unchanged repeated samples emit zero R52 queue entries while mode stays 1");

    // Shift back to Pinyin: release samples 3.
    toggle_shift_direct(*backend, a, next_id, 3);

    // Candidate action carries mode and preserves default context_was_active=false.
    auto k1 = backend->send(character_stimulus(a, next_id++, 'n'));
    require(k1.disposition != Disposition::Reject && k1.mode == 3, "compose 'n' keeps mode 3");
    auto k2 = backend->send(character_stimulus(a, next_id++, 'i'));
    require(k2.mode == 3, "compose 'i' keeps mode 3");
    BackendStimulus select;
    select.binding = a;
    select.stimulus_id = next_id++;
    select.type = BackendStimulus::Type::SelectCandidate;
    select.candidate_index = 0;
    auto sel = backend->send(select);
    require(sel.disposition != Disposition::Reject && sel.mode == 3 &&
                !sel.context_was_active,
            "successful candidate action samples mode 3 with context_was_active default false");

    // Stale stimulus id is rejected and returns mode 0 (no stale sample reused).
    auto stale = backend->send(character_stimulus(a, 1, 'z'));
    require(stale.disposition == Disposition::Reject && stale.mode == 0,
            "refused stale stimulus returns Reject with mode 0");

    // Two differently toggled contexts: A active pinyin (3), B toggled inactive (1).
    const Binding b{102, 1, 1};
    require(backend->bind_with_mode(b, mode) && mode == 3, "context B initial bind mode 3");
    toggle_shift_direct(*backend, b, next_id, 1);
    auto a_key = backend->send(character_stimulus(a, next_id++, 'a'));
    auto b_key = backend->send(character_stimulus(b, next_id++, 'a'));
    require(a_key.mode == 3 && b_key.mode == 1 && b_key.context_was_active == false,
            "two contexts report independent mode samples");

    // Settings refusals: invalid name and Busy during composition, neither changes mode.
    SettingsSelection selection;
    require(backend->settings_select_input_method("not-a-method", selection, error) ==
                SettingsStatus::Invalid,
            "invalid method name refused with Invalid");
    // Ensure A has a live non-empty preedit for the Busy refusal.
    (void)backend->reset(a);
    auto cn = backend->send(character_stimulus(a, next_id++, 'n'));
    auto ci = backend->send(character_stimulus(a, next_id++, 'i'));
    require(cn.mode == 3 && ci.mode == 3, "live composition on A samples active pinyin 3");
    require(backend->settings_get_selection(selection, error) == SettingsStatus::Ok,
            "settings_get_selection reads current DefaultIM");
    const std::string before_selected = selection.selected;
    require(backend->settings_select_input_method(selection.selected, selection, error) ==
                SettingsStatus::Busy,
            "settings switch to a different group slot during composition returns Busy");
    SettingsSelection after_refusal;
    require(backend->settings_get_selection(after_refusal, error) == SettingsStatus::Ok &&
                after_refusal.selected == before_selected,
            "Busy refusal changed no selection");
    // Clear composition via Escape and check active mode remains 3.
    BackendStimulus esc;
    esc.binding = a;
    esc.stimulus_id = next_id++;
    esc.type = BackendStimulus::Type::Escape;
    esc.keysym = 0xff1b;
    auto esc_batch = backend->send(esc);
    require(esc_batch.mode == 3, "after clearing composition mode still samples 3");

    // Successful Settings change becomes visible on the next bind sample.
    require(backend->settings_select_input_method(before_selected, selection, error) ==
                SettingsStatus::Ok,
            "settings_select_input_method succeeds when nothing composes");
    SettingsSelection current;
    require(backend->settings_get_selection(current, error) == SettingsStatus::Ok &&
                (current.selected == "pinyin" || current.selected == "shuangpin"),
            "post-switch selection has a pinned method label");
    const Binding fresh{103, 1, 1};
    require(backend->bind_with_mode(fresh, mode) &&
                mode == pinyin_or_shuangpin_code(current.selected),
            "fresh bind after successful Settings switch samples the new DefaultIM");

    // Reset and unbind/eviction behavior.
    require(backend->reset(fresh), "reset returns Boolean true for live context");
    auto after_reset = backend->send(character_stimulus(fresh, 1, 'n'));
    require(after_reset.disposition != Disposition::Reject &&
                after_reset.mode == pinyin_or_shuangpin_code(current.selected),
            "first sample after reset carries current mode");
    backend->unbind(b);
    auto after_evict = backend->send(character_stimulus(b, 99, 'n'));
    require(after_evict.disposition == Disposition::Reject && after_evict.mode == 0 &&
                !backend->reset(b),
            "unbound context has neither reset success nor a Send mode sample");
    require(backend->bind_with_mode(b, mode) && mode != 0,
            "rebind after unbind replaces sample with a fresh valid observation");
  }

  // ---- Instance 2: Shuangpin-only fixture (off slot is literally named "pinyin"). ----
  {
    FcitxBackendOptions options;
    options.fixture_input_methods = {"shuangpin"};
    options.fixture_default_method = "shuangpin";
    auto backend = make_fcitx_backend(options);
    require(backend && backend->healthy(), "in-process shuangpin Fcitx backend healthy");

    ImList im_list;
    std::string error;
    require(backend->settings_get_im_list(im_list, error) == SettingsStatus::Ok,
            "shuangpin fixture settings_get_im_list");
    require(im_list.fallback == "shuangpin" && !im_list.enabled.empty() &&
                im_list.enabled.front() == "shuangpin",
            "pinned labels: DefaultIM and enabled method are shuangpin");

    const Binding a{201, 1, 1};
    std::uint8_t mode = 0;
    require(backend->bind_with_mode(a, mode) && mode == 2,
            "first shuangpin fixture bind independently returns code 2 (not 1, not 3)");
    (void)backend->take_engine_state_changes();

    std::uint64_t next_id = 1;
    toggle_shift_direct(*backend, a, next_id, 1);
    auto changes = backend->take_engine_state_changes();
    bool off_slot_is_pinyin = false;
    for (const auto &change : changes) {
      if (!change.active && change.input_method == "pinyin")
        off_slot_is_pinyin = true;
    }
    require(off_slot_is_pinyin,
            "shuangpin fixture inactive observation has label 'pinyin' and active=false, yet wire mode is 1");

    toggle_shift_direct(*backend, a, next_id, 2);
  }
}

void test_real_engine_over_wire() {
  // First bind independently returns 双 (2) and 拼 (3) through real HostServer + IpcBackend
  // backed by the pinned engine, and Shift round trips over the wire.
  for (int which = 0; which < 2; ++which) {
    FcitxBackendOptions options;
    if (which == 1) {
      options.fixture_input_methods = {"shuangpin"};
      options.fixture_default_method = "shuangpin";
    } else {
      options.fixture_input_methods = {"pinyin"};
      options.fixture_default_method = "pinyin";
    }
    const std::wstring pipe = test_pipe_name(which == 0 ? "real-py" : "real-sp");
    RunningHost host(make_fcitx_backend(options), pipe, kIncA);
    require(host.start(), "real engine wire Host started");
    {
      IpcBackend client(pipe);
      require(ensure_client_link(client), "real engine wire client connected");
      const Binding binding{static_cast<std::uint64_t>(301 + which), 1, 1};
      std::uint8_t mode = 0;
      const std::uint8_t expected_initial = which == 0 ? 3 : 2;
      require(client.bind_with_mode(binding, mode) && mode == expected_initial,
              "first wire bind over real engine returns expected mode");
      std::uint64_t id = 1;
      require(client.send(shift_stimulus(binding, id++, false)).disposition != Disposition::Reject,
              "Shift down over wire dispatched");
      auto up = client.send(shift_stimulus(binding, id++, true));
      require(up.mode == 1, "Shift release over real engine wire returns English/inactive 1");
      auto fwd = client.send(character_stimulus(binding, id++, 'n'));
      require(fwd.mode == 1 && fwd.context_was_active == false,
              "inactive forward over real engine wire keeps mode 1 and historical bool false");
      (void)client.send(shift_stimulus(binding, id++, false));
      auto back = client.send(shift_stimulus(binding, id++, true));
      require(back.mode == expected_initial, "Shift back over real engine wire restores scheme");
    }
    host.stop_and_join();
  }
}
#endif

} // namespace

int main() {
  try {
    test_protocol_codecs();
    std::cout << "PASS r76 protocol codecs and 128-mode x Boolean packing\n";
    test_host_and_client_wire();
    std::cout << "PASS r76 Host/client v14 bind and send mode wire\n";
    test_full_bound_frames();
    std::cout << "PASS r76 full-bound 65536 frames and 65537 refusal\n";
    test_version_refusals();
    std::cout << "PASS r76 TIP and Settings 13<->14 version refusal\n";
    test_malformed_late_and_stale_replies();
    std::cout << "PASS r76 malformed, late and foreign replies carry no sample\n";
    test_reconnect_and_replacement_modes();
    std::cout << "PASS r76 reconnect and Host replacement bind samples\n";
#ifndef FUSION_CLIENT_TESTS_ONLY
    test_real_engine_direct();
    std::cout << "PASS r76 real engine direct per-context samples and Settings rules\n";
    test_real_engine_over_wire();
    std::cout << "PASS r76 real engine first-bind 2/3 and Shift over v14 wire\n";
#endif
    return 0;
  } catch (const std::exception &e) {
    std::cerr << "FAIL r76 wire modes: " << e.what() << "\n";
    return 1;
  }
}
