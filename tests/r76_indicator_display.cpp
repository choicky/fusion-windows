// R76 Display tests: per-semantic-binding mode sample capture/invalidation in
// SemanticController and the pure display decision table (design
// windows-input-indicator.md rows 1-8). Always runs (never skips). No TSF
// manager, registry, installed Host or pipe is touched.

#include "tsf/input_indicator_decision.hpp"
#include "tsf/semantic.hpp"

#include <cstdint>
#include <functional>
#include <iostream>
#include <optional>
#include <stdexcept>
#include <string>

using namespace fusion;
using namespace fusion::tsf;

namespace {

void require(bool condition, const std::string &what) {
  if (!condition)
    throw std::runtime_error("FAIL r76 display: " + what);
}

constexpr std::uint8_t kModeUnknown = static_cast<std::uint8_t>(InputModeCode::Unknown);
constexpr std::uint8_t kModeInactive = static_cast<std::uint8_t>(InputModeCode::Inactive);
constexpr std::uint8_t kModeShuangpin = static_cast<std::uint8_t>(InputModeCode::Shuangpin);
constexpr std::uint8_t kModePinyin = static_cast<std::uint8_t>(InputModeCode::Pinyin);
constexpr std::uint8_t kModeOther = static_cast<std::uint8_t>(InputModeCode::OtherActive);

IndicatorDisplayInput base_input() {
  IndicatorDisplayInput in;
  in.fusion_active = true;
  in.keyboard_open = true;
  in.host_link_established = true;
  in.context_present = true;
  in.mode = kModePinyin;
  return in;
}

IndicatorGlyph glyph_of(SemanticController &controller,
                        bool fusion_active = true,
                        std::optional<bool> keyboard_open = true,
                        std::optional<bool> context_present = std::nullopt) {
  const auto view = controller.indicator_mode_view();
  auto in = base_input();
  in.fusion_active = fusion_active;
  in.keyboard_open = keyboard_open;
  in.host_link_established = view.host_link_established;
  in.context_present = context_present.value_or(true);
  in.mode = view.mode;
  return decide_indicator_glyph(in);
}

struct FakeBackend final : Backend {
  std::uint64_t session = 9001;
  LinkStatus link{LinkState::Established, 555, 10};
  bool healthy_flag = true;
  bool bind_ok = true;
  std::uint8_t bind_mode = kModePinyin;
  bool reset_ok = true;
  bool ensure_ok = true;

  int bind_calls = 0;
  int bind_with_mode_calls = 0;
  int send_calls = 0;
  int reset_calls = 0;
  int unbind_calls = 0;
  int ensure_calls = 0;

  struct ReplySpec {
    std::uint8_t mode = kModePinyin;
    bool context_was_active = false;
    BackendBatch::Disposition disposition = BackendBatch::Disposition::Forward;
    bool transport_generated = false;
    std::optional<std::uint64_t> override_session;
    std::optional<Binding> override_binding;
    std::optional<std::uint64_t> override_stimulus;
    bool add_page = false;
  };
  ReplySpec next;
  std::function<void(FakeBackend &, const BackendStimulus &)> on_send;

  int engine_queries() const {
    return bind_calls + send_calls + reset_calls + ensure_calls;
  }

  bool bind(Binding) override {
    ++bind_calls;
    return bind_ok;
  }
  bool bind_with_mode(Binding b, std::uint8_t &mode) override {
    ++bind_with_mode_calls;
    mode = bind_ok ? bind_mode : kModeUnknown;
    return bind(b);
  }
  bool reset(Binding) override {
    ++reset_calls;
    return reset_ok;
  }
  void unbind(Binding) override { ++unbind_calls; }
  bool healthy() const override { return healthy_flag; }
  std::uint64_t session_id() const override { return session; }
  LinkStatus link_status() const override { return link; }
  bool ensure_link(std::chrono::milliseconds) override {
    ++ensure_calls;
    return ensure_ok && link.state == LinkState::Established;
  }

  BackendBatch send(const BackendStimulus &stimulus) override {
    ++send_calls;
    BackendBatch b;
    b.backend_session_id = session;
    b.binding = stimulus.binding;
    b.stimulus_id = stimulus.stimulus_id;
    b.disposition = next.disposition;
    b.context_was_active = next.context_was_active;
    b.mode = next.mode;
    b.transport_generated = next.transport_generated;
    if (next.override_session)
      b.backend_session_id = *next.override_session;
    if (next.override_binding)
      b.binding = *next.override_binding;
    if (next.override_stimulus)
      b.stimulus_id = *next.override_stimulus;
    if (next.add_page) {
      BackendOperation op;
      op.type = BackendOperation::Type::CandidateSnapshot;
      CandidatePage page;
      page.entries.push_back(CandidateEntry{"1", "ni", "", false});
      op.page = page;
      b.operations.push_back(op);
    }
    if (on_send)
      on_send(*this, stimulus);
    return b;
  }
};

// Exercises the base Backend::bind_with_mode fallback (a pre-R76 double that only
// overrides bind()): it must stay source-compatible and report mode 0.
struct OnlyBindBackend final : Backend {
  std::uint64_t session = 7;
  bool bind_ok = true;
  int bind_calls = 0;
  bool bind(Binding) override {
    ++bind_calls;
    return bind_ok;
  }
  bool reset(Binding) override { return true; }
  void unbind(Binding) override {}
  bool healthy() const override { return true; }
  std::uint64_t session_id() const override { return session; }
  BackendBatch send(const BackendStimulus &stimulus) override {
    BackendBatch b;
    b.backend_session_id = session;
    b.binding = stimulus.binding;
    b.stimulus_id = stimulus.stimulus_id;
    b.disposition = BackendBatch::Disposition::Forward;
    return b;
  }
};

KeyAction char_key(char ch, std::uint32_t keysym) {
  KeyAction a;
  a.type = KeyAction::Type::AppendChar;
  a.ch = ch;
  a.virtual_key = static_cast<std::uint32_t>(ch >= 'a' && ch <= 'z' ? ch - 'a' + 'A' : ch);
  a.keysym = keysym;
  return a;
}

KeyAction shift_down() {
  KeyAction a;
  a.type = KeyAction::Type::Pass;
  a.virtual_key = 0x10;
  a.keysym = kKeysymShiftL;
  return a;
}

void test_pure_table() {
  IndicatorDisplayInput reserved{};
  reserved.fusion_active = reserved.context_present = reserved.host_link_established = true;
  reserved.mode = std::uint8_t{0x82};
  require(decide_indicator_glyph(reserved) == IndicatorGlyph::BrandOnly, "reserved bind high bit");
  // Base eligible input across ALL 128 unsigned 7-bit wire codes.
  for (int m = 0; m < 128; ++m) {
    auto in = base_input();
    in.mode = static_cast<std::uint8_t>(m);
    const IndicatorGlyph g = decide_indicator_glyph(in);
    IndicatorGlyph expected = IndicatorGlyph::BrandOnly;
    if (m == 1)
      expected = IndicatorGlyph::English;
    else if (m == 2)
      expected = IndicatorGlyph::Shuangpin;
    else if (m == 3)
      expected = IndicatorGlyph::Pinyin;
    require(g == expected, "0..127 exhaustive code mapping at " + std::to_string(m));
  }

  // Row 1: Withdraw on deactivation/other IME beats every other row.
  {
    auto in = base_input();
    in.fusion_active = false;
    in.keyboard_open = false;
    in.host_link_established = false;
    in.sensitive_scope = true;
    in.mode = kModeShuangpin;
    require(decide_indicator_glyph(in) == IndicatorGlyph::Withdraw, "row 1 Withdraw priority");
    in.context_present = false;
    require(decide_indicator_glyph(in) == IndicatorGlyph::Withdraw, "row 1 never covers other IME");
  }

  // Row 2: Ctrl+Space closed even before first key; reopen recomputes evidence.
  {
    auto in = base_input();
    in.keyboard_open = false;
    in.mode = std::nullopt;
    require(decide_indicator_glyph(in) == IndicatorGlyph::English, "row 2 close before first key");
    in.mode = kModeShuangpin;
    in.host_link_established = false;
    require(decide_indicator_glyph(in) == IndicatorGlyph::English, "row 2 close beats sample/link");
    // Reopen with link back and still-valid shuangpin sample recomputes 双 (no toggle guess).
    in.host_link_established = true;
    in.keyboard_open = true;
    require(decide_indicator_glyph(in) == IndicatorGlyph::Shuangpin, "row 2 reopen recomputes sample");
    // Reopen with unknown/no sample gives BrandOnly, not forced activation.
    in.mode = std::nullopt;
    require(decide_indicator_glyph(in) == IndicatorGlyph::BrandOnly, "row 2 reopen without sample");
    // Reopen after sample became inactive gives 英.
    in.mode = kModeInactive;
    require(decide_indicator_glyph(in) == IndicatorGlyph::English, "row 2 reopen after shift off");
    // Unreadable compartment (nullopt) is not an observed close.
    in.keyboard_open = std::nullopt;
    in.mode = kModePinyin;
    require(decide_indicator_glyph(in) == IndicatorGlyph::Pinyin, "unknown openclose not fabricated close");
  }

  // Row 3: Host absent / link lost / incompatible -> 英 as soon as observed.
  {
    auto in = base_input();
    in.host_link_established = false;
    in.mode = kModeShuangpin;
    require(decide_indicator_glyph(in) == IndicatorGlyph::English, "row 3 link lost beats mode 2");
    in.mode = kModePinyin;
    require(decide_indicator_glyph(in) == IndicatorGlyph::English, "row 3 link lost beats mode 3");
    // Resume from new accepted bind (host_link_established true + new sample).
    in.host_link_established = true;
    in.mode = kModePinyin;
    require(decide_indicator_glyph(in) == IndicatorGlyph::Pinyin, "row 3 resume from new bind");
  }

  // Row 4: Sensitive/password, disabled, empty or missing context -> 英.
  {
    auto in = base_input();
    in.mode = kModeShuangpin;
    in.sensitive_scope = true;
    require(decide_indicator_glyph(in) == IndicatorGlyph::English, "row 4 sensitive");
    in = base_input();
    in.mode = kModeShuangpin;
    in.keyboard_disabled = true;
    require(decide_indicator_glyph(in) == IndicatorGlyph::English, "row 4 keyboard disabled");
    in = base_input();
    in.mode = kModeShuangpin;
    in.empty_context = true;
    require(decide_indicator_glyph(in) == IndicatorGlyph::English, "row 4 empty context compartment");
    in = base_input();
    in.mode = kModeShuangpin;
    in.context_present = false;
    require(decide_indicator_glyph(in) == IndicatorGlyph::English, "row 4 missing context");
    // Unknown InputScope does NOT prove password: sensitive_scope stays false.
    in = base_input(); // default sensitive_scope=false represents Unknown InputScope
    in.mode = kModeShuangpin;
    require(decide_indicator_glyph(in) == IndicatorGlyph::Shuangpin, "Unknown InputScope not password");
  }

  // Row 5 + delayed discovery: BrandOnly until a valid known sample arrives.
  {
    auto in = base_input();
    for (std::uint8_t code : {kModeUnknown, kModeOther, std::uint8_t(5), std::uint8_t(17),
                              std::uint8_t(64), std::uint8_t(127)}) {
      in.mode = code;
      require(decide_indicator_glyph(in) == IndicatorGlyph::BrandOnly,
              "row 5 unknown/other/reserved code " + std::to_string(code));
    }
    in.mode = std::nullopt;
    require(decide_indicator_glyph(in) == IndicatorGlyph::BrandOnly, "row 5 no sample BrandOnly");
    in.mode = kModeShuangpin;
    require(decide_indicator_glyph(in) == IndicatorGlyph::Shuangpin, "delayed discovery resolves 双");
  }

  // Lazy context vs missing context (focus resolution supplies context_present).
  {
    auto in = base_input();
    in.mode = std::nullopt;
    in.context_present = true; // lazy ITfContext exists, not bound yet
    require(decide_indicator_glyph(in) == IndicatorGlyph::BrandOnly, "lazy context waits BrandOnly");
    in.context_present = false;
    require(decide_indicator_glyph(in) == IndicatorGlyph::English, "absent context is 英");
  }

  std::cout << "PASS r76 display pure decision table (rows 1-7, 0..127 codes, precedence)\n";
}

void test_binding_sample_lifecycle() {
  // Bind sample before first key for every mode family.
  for (auto pair : {std::pair<std::uint8_t, IndicatorGlyph>{kModeShuangpin, IndicatorGlyph::Shuangpin},
                    {kModePinyin, IndicatorGlyph::Pinyin},
                    {kModeInactive, IndicatorGlyph::English},
                    {kModeUnknown, IndicatorGlyph::BrandOnly},
                    {kModeOther, IndicatorGlyph::BrandOnly},
                    {std::uint8_t(99), IndicatorGlyph::BrandOnly}}) {
    FakeBackend fake;
    fake.bind_mode = pair.first;
    SemanticController c(11, 256, fake);
    require(c.indicator_mode_view().mode.has_value(), "bind sample published before first key");
    require(glyph_of(c) == pair.second, "bind mode glyph");
    require(fake.send_calls == 0, "no Send needed to learn bind mode");
  }

  // Refused initial bind: never sets a mode, shows 英 (row 3 refusal observed).
  {
    FakeBackend fake;
    fake.bind_ok = false;
    fake.bind_mode = kModeShuangpin; // must NOT leak through refusal
    SemanticController c(12, 256, fake);
    const auto view = c.indicator_mode_view();
    require(!view.host_link_established && !view.mode.has_value(), "refused bind rejected");
    require(glyph_of(c) == IndicatorGlyph::English, "refused bind displays 英");
  }

  // Legacy backend without bind_with_mode override: default returns mode 0 -> BrandOnly.
  {
    OnlyBindBackend legacy;
    SemanticController c(13, 256, legacy);
    const auto view = c.indicator_mode_view();
    require(view.host_link_established && view.mode == kModeUnknown, "legacy bind fallback mode 0");
    require(glyph_of(c) == IndicatorGlyph::BrandOnly, "legacy bind BrandOnly");
  }

  // Accepted Shift release changes 3 -> 1 -> 3 on actual reply; dropped release
  // leaves observed state alone and sends nothing.
  {
    FakeBackend fake;
    fake.bind_mode = kModePinyin;
    SemanticController c(14, 256, fake);
    require(glyph_of(c) == IndicatorGlyph::Pinyin, "start active pinyin");

    fake.next.mode = kModePinyin;
    fake.next.context_was_active = true;
    (void)c.begin_key(shift_down(), true);
    const int sends_before_press_ok = fake.send_calls;

    fake.next.mode = kModeInactive;
    fake.next.context_was_active = false;
    const auto rel = c.release_key([&] {
      KeyAction r = shift_down();
      r.release = true;
      return r;
    }());
    (void)rel;
    require(glyph_of(c) == IndicatorGlyph::English, "Shift release to English on actual reply");
    // Inactive even when off slot is named pinyin/shuangpin is already mode=1 from engine.

    // Simulate the Shift press that the engine received, then a letter keydown
    // making it a combination -> the later release is dropped.
    fake.next.mode = kModeInactive;
    fake.next.context_was_active = false;
    (void)c.begin_key(shift_down(), true);
    c.observe_key_down(char_key('a', 0x61)); // breaks lone-Shift chain
    const int sends_before_drop = fake.send_calls;
    KeyAction dropped_rel = shift_down();
    dropped_rel.release = true;
    (void)c.release_key(dropped_rel);
    require(fake.send_calls == sends_before_drop, "dropped release issues no Send");
    require(glyph_of(c) == IndicatorGlyph::English, "dropped release leaves state alone");
    (void)sends_before_press_ok;

    // Rebuild a lone Shift press and switch back to Shuangpin on release.
    fake.next.mode = kModeInactive;
    fake.next.context_was_active = false;
    (void)c.begin_key(shift_down(), true);
    fake.next.mode = kModeShuangpin;
    fake.next.context_was_active = true;
    KeyAction rel2 = shift_down();
    rel2.release = true;
    (void)c.release_key(rel2);
    require(glyph_of(c) == IndicatorGlyph::Shuangpin, "Shift back to 双 on release reply");
  }

  // Forward and ordinary forward preserve/update mode independently of context_was_active.
  {
    FakeBackend fake;
    fake.bind_mode = kModePinyin;
    SemanticController c(15, 256, fake);

    // Batch reports context_was_active=false (inactive pass-through shape) but
    // mode=3 for the display test: cached_mode_ and indicator sample stay separate.
    fake.next.disposition = BackendBatch::Disposition::Forward;
    fake.next.context_was_active = false;
    fake.next.mode = kModePinyin;
    (void)c.begin_key(char_key('n', 0x6e), true);
    require(glyph_of(c) == IndicatorGlyph::Pinyin, "forward batch mode sample 3");

    // Inverse: context_was_active=true with mode=1 (Shift toggle batch shape):
    // display shows 英 while cached_mode_ (R53 admission) keeps historical true.
    fake.next.disposition = BackendBatch::Disposition::Consumed;
    fake.next.context_was_active = true;
    fake.next.mode = kModeInactive;
    (void)c.begin_key(shift_down(), true);
    require(glyph_of(c) == IndicatorGlyph::English, "toggle batch mode 1 displays 英");
    const bool t_work_after_toggle = c.engine_has_work_for(char_key('a', 0x61));
    require(t_work_after_toggle, "context_was_active true still drives R53 T gate, not display mode");
  }

  // Candidate action supplies a display sample without touching cached_mode_.
  {
    FakeBackend fake;
    fake.bind_mode = kModePinyin;
    SemanticController c(16, 256, fake);
    fake.next.disposition = BackendBatch::Disposition::Consumed;
    fake.next.context_was_active = true;
    fake.next.mode = kModePinyin;
    fake.next.add_page = true;
    (void)c.begin_key(char_key('n', 0x6e), true);
    require(glyph_of(c) == IndicatorGlyph::Pinyin, "pre-candidate mode 拼");

    fake.next.add_page = false;
    fake.next.disposition = BackendBatch::Disposition::Consumed;
    fake.next.context_was_active = false; // candidate action default
    fake.next.mode = kModeInactive;      // engine turned inactive from candidate choice
    (void)c.begin_candidate_action(CandidateAction::Select, 0);
    require(glyph_of(c) == IndicatorGlyph::English, "candidate action sample updates display");
    require(c.engine_has_work_for(char_key('a', 0x61)),
            "candidate action did not write cached_mode_ from default context_was_active");
  }

  // transport_generated forward and rejected batch never set a mode.
  {
    FakeBackend fake;
    fake.bind_mode = kModePinyin;
    SemanticController c(17, 256, fake);

    fake.next.disposition = BackendBatch::Disposition::Forward;
    fake.next.transport_generated = true;
    fake.next.mode = kModeInactive;
    (void)c.begin_key(char_key('z', 0x7a), true);
    require(glyph_of(c) == IndicatorGlyph::Pinyin, "transport_generated never overwrites sample");

    fake.next.transport_generated = false;
    fake.next.disposition = BackendBatch::Disposition::Reject;
    fake.next.mode = kModeShuangpin;
    (void)c.begin_key(char_key('z', 0x7a), true);
    const auto view = c.indicator_mode_view();
    require(view.mode != kModeShuangpin, "rejected batch never sets mode");
    // Existing rejected-batch reset invalidates until another sample; link still up -> BrandOnly.
    require(view.host_link_established && !view.mode.has_value(), "rejected batch reset invalidation");
    fake.next.disposition = BackendBatch::Disposition::Forward;
    fake.next.mode = kModeShuangpin;
    (void)c.begin_key(char_key('z', 0x7a), true);
    require(glyph_of(c) == IndicatorGlyph::Shuangpin, "next valid sample after reject recovers");
  }

  // Reset invalidates until another sample; recovery from next Send.
  {
    FakeBackend fake;
    fake.bind_mode = kModeShuangpin;
    SemanticController c(18, 256, fake);
    require(glyph_of(c) == IndicatorGlyph::Shuangpin, "initial 双");
    c.note_composition_terminated();
    const auto flush = c.flush_backend_reset(ResetSource::FocusOut);
    require(flush.issued && flush.ok, "reset issued");
    const auto view = c.indicator_mode_view();
    require(view.host_link_established && !view.mode.has_value(), "reset invalidates sample only");
    require(glyph_of(c) == IndicatorGlyph::BrandOnly, "after reset BrandOnly until sample");
    fake.next.mode = kModeShuangpin;
    (void)c.begin_key(char_key('s', 0x73), true);
    require(glyph_of(c) == IndicatorGlyph::Shuangpin, "sample after reset restores glyph");
  }

  // Link invalidation discards sample and shows 英 until a new accepted bind.
  {
    FakeBackend fake;
    fake.bind_mode = kModeShuangpin;
    SemanticController c(19, 256, fake);
    fake.link.state = LinkState::Disconnected;
    const auto view = c.indicator_mode_view();
    require(!view.host_link_established && !view.mode.has_value(), "link invalidation discards sample");
    require(glyph_of(c) == IndicatorGlyph::English, "link lost shows 英");

    // Even if transport reconnects on a new connection generation, old sample is
    // gone: display stays 英 until ensure_semantic_ready performs a new bind.
    fake.link.state = LinkState::Established;
    fake.link.connection_generation = 11;
    const auto view2 = c.indicator_mode_view();
    require(!view2.mode.has_value(), "no resurrection of pre-disconnect sample");
    fake.bind_mode = kModePinyin;
    fake.next.mode = kModePinyin;
    (void)c.begin_key(char_key('a', 0x61), true);
    require(glyph_of(c) == IndicatorGlyph::Pinyin, "rebind after reconnect replaces sample");
    require(fake.bind_with_mode_calls >= 2, "reconnect rebound on new connection");

    // Rebind refusal shows 英 (refusal observed), not a stale glyph. On a moved
    // connection generation before the next normal operation, the old sample is
    // already invalid for that connection, so the glyph is BrandOnly (not borrowed).
    fake.link.connection_generation = 12;
    fake.bind_ok = false;
    fake.bind_mode = kModePinyin;
    const auto before_refusal = glyph_of(c);
    require(before_refusal == IndicatorGlyph::BrandOnly, "old sample invalid on moved connection");
    (void)c.begin_key(char_key('a', 0x61), true); // triggers rebind which fails
    require(glyph_of(c) == IndicatorGlyph::English, "refused rebind after link move shows 英");
  }

  // Teardown/destroy and context replacement discard or replace the sample.
  {
    FakeBackend fake;
    fake.bind_mode = kModePinyin;
    SemanticController c(20, 256, fake);
    require(glyph_of(c) == IndicatorGlyph::Pinyin, "before replace");
    fake.bind_mode = kModeShuangpin;
    require(c.replace_context(21) == Result::Accepted, "replace context accepted");
    require(fake.unbind_calls >= 1, "replace unbound previous binding");
    require(glyph_of(c) == IndicatorGlyph::Shuangpin, "replace rebind replaced sample");

    c.destroy();
    const auto view = c.indicator_mode_view();
    require(!view.mode.has_value() && !view.host_link_established, "destroy discards sample");
    require(glyph_of(c) == IndicatorGlyph::English, "eviction/teardown unbound state");
    require(fake.unbind_calls >= 2, "destroy unbound current binding");
  }

  std::cout << "PASS r76 binding sample capture and lifecycle\n";
}

void test_identity_and_reentry_fences() {
  // Wrong session / binding / stimulus inside a Send reply must never publish.
  for (int kind = 0; kind < 5; ++kind) {
    FakeBackend fake;
    fake.bind_mode = kModePinyin;
    SemanticController c(30 + kind, 256, fake);
    fake.next.disposition = BackendBatch::Disposition::Forward;
    fake.next.mode = kModeInactive; // poison value
    fake.next.context_was_active = true;
    const auto b = c.core().binding();
    if (kind == 0)
      fake.next.override_session = fake.session + 100;
    else if (kind == 1)
      fake.next.override_binding = Binding{b.context + 1, b.lifetime, b.epoch};
    else if (kind == 2)
      fake.next.override_binding = Binding{b.context, b.lifetime + 1, b.epoch};
    else if (kind == 3)
      fake.next.override_binding = Binding{b.context, b.lifetime, b.epoch + 1};
    else
      fake.next.override_stimulus = 999999;
    (void)c.begin_key(char_key('a', 0x61), true);
    require(c.indicator_mode_view().mode != kModeInactive,
            "mismatched identity batch never set poison mode (kind " + std::to_string(kind) + ")");
  }

  // Link incarnation / connection moves *during* send (after ensure_semantic_ready
  // already passed): valid-shaped batch must be rejected by link recheck.
  for (int kind = 0; kind < 3; ++kind) {
    FakeBackend fake;
    fake.bind_mode = kModePinyin;
    SemanticController c(40 + kind, 256, fake);
    require(glyph_of(c) == IndicatorGlyph::Pinyin, "pre-move sample 拼");
    fake.next.disposition = BackendBatch::Disposition::Forward;
    fake.next.mode = kModeInactive;
    fake.on_send = [kind](FakeBackend &f, const BackendStimulus &) {
      if (kind == 0)
        f.link.host_incarnation = 999;
      else if (kind == 1)
        f.link.connection_generation += 1;
      else
        f.link.state = LinkState::Disconnected;
    };
    (void)c.begin_key(char_key('a', 0x61), true);
    const auto view = c.indicator_mode_view();
    require(!view.mode.has_value() || *view.mode != kModeInactive,
            "link moved during send: stale reply mode discarded");
    if (kind == 2) {
      require(!view.host_link_established, "link disconnected during send observed");
      require(glyph_of(c) == IndicatorGlyph::English, "link disconnected during send shows 英");
    }
  }

  // Re-entry during send: a nested reset discards the outer reply's sample.
  {
    FakeBackend fake;
    fake.bind_mode = kModePinyin;
    SemanticController c(50, 256, fake);
    fake.next.disposition = BackendBatch::Disposition::Forward;
    fake.next.mode = kModeInactive; // outer stale reply wants to publish 英
    fake.on_send = [](FakeBackend &f, const BackendStimulus &) {
      f.on_send = {}; // one-shot re-entry
      // Reach controller through a stored pointer below.
    };
    SemanticController *ptr = &c;
    fake.on_send = [ptr](FakeBackend &f, const BackendStimulus &) {
      f.on_send = {};
      ptr->note_composition_terminated();
      (void)ptr->flush_backend_reset(ResetSource::Key);
    };
    (void)c.begin_key(char_key('b', 0x62), true);
    require(!c.indicator_mode_view().mode.has_value(), "re-entrant reset invalidated outer reply sample");
    require(glyph_of(c) == IndicatorGlyph::BrandOnly, "after re-entrant reset BrandOnly");
  }

  // Re-entry during send: nested context replacement rebinds and publishes its
  // OWN bind sample; outer stale reply must not overwrite it.
  {
    FakeBackend fake;
    fake.bind_mode = kModePinyin;
    SemanticController c(51, 256, fake);
    SemanticController *ptr = &c;
    fake.next.disposition = BackendBatch::Disposition::Forward;
    fake.next.mode = kModeInactive; // outer poison
    fake.on_send = [ptr](FakeBackend &f, const BackendStimulus &) {
      f.on_send = {};
      f.bind_mode = kModeShuangpin; // inner rebind learns 双
      (void)ptr->replace_context(ptr->context_id());
    };
    (void)c.begin_key(char_key('c', 0x63), true);
    require(glyph_of(c) == IndicatorGlyph::Shuangpin,
            "re-entrant replace_context: inner bind sample wins over outer stale reply");
  }

  // Re-entry during send: nested destroy must never be resurrected by outer reply.
  {
    FakeBackend fake;
    fake.bind_mode = kModePinyin;
    SemanticController c(52, 256, fake);
    SemanticController *ptr = &c;
    fake.next.disposition = BackendBatch::Disposition::Forward;
    fake.next.mode = kModePinyin;
    fake.on_send = [ptr](FakeBackend &f, const BackendStimulus &) {
      f.on_send = {};
      ptr->destroy();
    };
    (void)c.begin_key(char_key('d', 0x64), true);
    require(!c.indicator_mode_view().mode.has_value(), "destroy during send not resurrected");
    require(glyph_of(c) == IndicatorGlyph::English, "destroy during send remains unbound 英");
  }

  std::cout << "PASS r76 identity and re-entry fences\n";
}

void test_focus_and_isolation() {
  // Two contexts with different modes on one shared backend: switching focus only
  // re-evaluates the destination's sample, never queries engine or borrows glyph.
  FakeBackend fake;
  fake.bind_mode = kModePinyin;
  SemanticController a(61, 256, fake);
  fake.bind_mode = kModeInactive;
  SemanticController b(62, 256, fake);
  // Note: FakeBackend::session/link is shared; each controller stores its own binding.
  require(glyph_of(a) == IndicatorGlyph::Pinyin && glyph_of(b) == IndicatorGlyph::English,
          "two contexts keep distinct samples");

  const int queries_before = fake.engine_queries();
  const int sends_before = fake.send_calls;
  const int binds_before = fake.bind_calls;
  for (int i = 0; i < 200; ++i) {
    const IndicatorGlyph ga = glyph_of(a);
    const IndicatorGlyph gb = glyph_of(b);
    require(ga == IndicatorGlyph::Pinyin && gb == IndicatorGlyph::English,
            "repeated focus switches do not cross samples");
    // Lazy pushed context with no controller yet: no sample, context present.
    IndicatorDisplayInput lazy = base_input();
    lazy.mode = std::nullopt;
    lazy.context_present = true;
    require(decide_indicator_glyph(lazy) == IndicatorGlyph::BrandOnly, "lazy context no borrow");
    // Focus to missing context: 英.
    IndicatorDisplayInput missing = base_input();
    missing.context_present = false;
    missing.mode = ga == IndicatorGlyph::Pinyin ? std::optional<std::uint8_t>(kModePinyin)
                                                : std::optional<std::uint8_t>(kModeInactive);
    require(decide_indicator_glyph(missing) == IndicatorGlyph::English, "focus loss 英");
  }
  require(fake.engine_queries() == queries_before && fake.send_calls == sends_before &&
              fake.bind_calls == binds_before,
          "focus change and display read issue zero engine queries / IPC");

  // Unchanged glyph across focus: A and C both Shuangpin -> glyph stays 双 even
  // though context identity changed, and samples remain per binding.
  FakeBackend fake2;
  fake2.bind_mode = kModeShuangpin;
  SemanticController c1(63, 256, fake2);
  SemanticController c2(64, 256, fake2);
  require(glyph_of(c1) == glyph_of(c2) && glyph_of(c1) == IndicatorGlyph::Shuangpin,
          "unchanged glyph across focus");

  std::cout << "PASS r76 focus re-evaluation and zero engine query on focus\n";
}

} // namespace

int main() {
  try {
    test_pure_table();
    test_binding_sample_lifecycle();
    test_identity_and_reentry_fences();
    test_focus_and_isolation();
    std::cout << "PASS r76 indicator display and per-binding mode tests\n";
    return 0;
  } catch (const std::exception &e) {
    std::cerr << e.what() << "\n";
    return 1;
  }
}
