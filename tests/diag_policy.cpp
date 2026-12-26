#include "tsf/diag.hpp"
#include "host/host_diag.hpp"
#include "tsf/diag_summary.hpp"
#include "tsf/key_measurement.hpp"
#include <filesystem>
#include "tsf/key_map.hpp"

#include <windows.h>

#include <cinttypes>
#include <cstdio>
#include <fstream>
#include <set>
#include <stdexcept>
#include <string>

namespace {
constexpr auto process_header = sizeof(void *) == 4 ? " PROCESS exe=diag_policy.exe arch=x86\n"
                                                   : " PROCESS exe=diag_policy.exe arch=x64\n";
void require(bool value, const char *message) {
  if (!value)
    throw std::runtime_error(message);
}

std::string path() {
  char temp[MAX_PATH]{};
  require(GetTempPathA(MAX_PATH, temp) != 0, "GetTempPath failed");
  return std::string(temp) + "fusion-tsf-diag-policy.log";
}

// R52: the whole modifier diagnostic rests on one rule — a key *position* may be named, a key
// that could carry content may not. So the vocabulary is fixed here, and anything the rule
// would let through that is not one of these eight words is a failure.
constexpr const char *kModifierNames[] = {"lshift", "rshift", "lctrl", "rctrl",
                                          "lalt",   "ralt",   "lwin",  "rwin"};

bool is_modifier_name(const char *name) {
  const std::string found = name != nullptr ? name : "";
  for (const char *allowed : kModifierNames)
    if (found == allowed)
      return true;
  return false;
}

void check_modifier_vocabulary() {
  using fusion::tsf::modifier_identity;
  std::set<std::string> names;
  int named_codes = 0;
  for (std::uint32_t vk = 0; vk < 256; ++vk) {
    // No scan code and no extended flag: the left/right virtual keys answer on their own, and
    // every other key must answer with nothing at all.
    const char *name = modifier_identity(vk, 0, false);
    if (name == nullptr)
      continue;
    ++named_codes;
    require(is_modifier_name(name), "a key that is not a modifier was given a name");
    names.insert(name);
  }
  require(names.size() == 8, "the eight modifier positions are not all named");
  // The three generic codes Windows reports for either side, plus the eight left/right keys.
  require(named_codes == 11, "the named key codes are not the modifier set");

  // Letters, digits and punctuation are never named, whatever the rest of the event says —
  // including when they arrive with the scan code and extended flag of a real press.
  const std::uint32_t ordinary_keys[] = {'A',           'F',       'Z',     'a',       'f',
                                         '0',           '5',       '9',     VK_SPACE,  VK_OEM_1,
                                         VK_OEM_PERIOD, VK_RETURN, VK_BACK, VK_ESCAPE, VK_TAB};
  for (const std::uint32_t vk : ordinary_keys) {
    require(modifier_identity(vk, 0x1E, true) == nullptr,
            "a letter, digit or punctuation key was given a name");
  }

  // Which side of a pair, when Windows only reports the generic code: the two Shift keys have
  // their own scan codes, and Ctrl and Alt are separated by the extended flag alone.
  require(std::string(modifier_identity(VK_SHIFT, fusion::tsf::kScanShiftLeft, false)) == "lshift",
          "the left Shift scan code was not named left");
  require(std::string(modifier_identity(VK_SHIFT, fusion::tsf::kScanShiftRight, false)) == "rshift",
          "the right Shift scan code was not named right");
  require(std::string(modifier_identity(VK_SHIFT, 0, true)) == "rshift",
          "an extended generic Shift was not named right");
  require(std::string(modifier_identity(VK_SHIFT, 0, false)) == "lshift",
          "a plain generic Shift was not named left");
  require(std::string(modifier_identity(VK_CONTROL, 0x1D, true)) == "rctrl",
          "an extended generic Control was not named right");
  require(std::string(modifier_identity(VK_CONTROL, 0x1D, false)) == "lctrl",
          "a plain generic Control was not named left");
  require(std::string(modifier_identity(VK_MENU, 0x1D, true)) == "ralt",
          "an extended generic Alt was not named right");
  require(std::string(modifier_identity(VK_MENU, 0x1D, false)) == "lalt",
          "a plain generic Alt was not named left");
}
}

namespace {
namespace fs = std::filesystem;
namespace tip = fusion::tsf::diag;
namespace host = fusion::host::diag;
namespace measure = fusion::tsf::measurement_detail;

std::string read_log(const fs::path &file) {
  std::ifstream stream(file);
  return std::string(std::istreambuf_iterator<char>(stream), {});
}

void verify_cap(const fs::path &file, void (*write)(const char *, const char *)) {
  const auto prefix = read_log(file);
  const std::string pad(450, 'p');
  for (int i = 0; i < 5000; ++i)
    write("PAD", pad.c_str());
  const auto bytes = fs::file_size(file);
  require(bytes <= tip::kMaxFileBytes && bytes > tip::kMaxFileBytes - 1024, "summary cap");
  write("TAIL", "x");
  require(fs::file_size(file) == bytes && read_log(file).starts_with(prefix), "summary recreated");
}

void privacy(const fs::path &detail, const fs::path &summary, auto event, auto write) {
  for (const char *marker : {"vk=", "symbolic=", "text=", "preedit=", "commit=", "candidate="}) {
    const std::string fields = std::string(marker) + "secret";
    const auto name = "CHECK_" + std::string(marker, std::strlen(marker) - 1);
    event(name.c_str(), fields.c_str());
    write(name.c_str(), fields.c_str());
    for (const auto &file : {detail, summary}) {
      const auto log = read_log(file);
      require(log.find(name + " privacy=redacted") != log.npos &&
                  log.find("secret") == log.npos, "forbidden marker escaped");
    }
  }
}

void collision_checks(const std::string &mode) {
  const bool is_host = mode == "collision-host";
  const bool custom = mode == "collision-override";
  const auto pid = std::to_string(GetCurrentProcessId());
  const auto root = fs::temp_directory_path() / (mode + pid);
  const auto dir = root / (is_host ? "fusion-host" : "fusion-tsf");
  require(fs::create_directories(dir), "collision scratch");
  const auto stem = custom ? "fusion-summary-probe" :
      (is_host ? "fusion-summary-host-" : "fusion-summary-tsf-") + pid;
  const auto path = [&](const char *suffix) { return dir / (stem + suffix + ".log"); };
  const std::string prior = "ts=1 pid=1 tid=1 PROCESS exe=previous.exe\r\n";
  for (const char *suffix : {"", "-2", "-4"})
    std::ofstream(path(suffix), std::ios::binary) << prior;
  require(SetEnvironmentVariableW(L"LOCALAPPDATA", root.c_str()), "collision root");
  if (is_host) {
    require(SetEnvironmentVariableW(L"FUSION_HOST_DIAGNOSTICS", L"1"), "host diagnostics");
    host::initialize();
    host::sample_send(1, 7);
    host::flush_latency();
  } else {
    const auto override_path = dir / "probe";
    require(SetEnvironmentVariableW(L"FUSION_TSF_LOG", custom ? override_path.c_str() : nullptr) &&
                SetEnvironmentVariableW(L"FUSION_TSF_DIAGNOSTICS", L"1"), "TIP diagnostics");
    tip::event("START", "");
    tip::summary("KEY_PAIRING", "t=1");
    tip::summary("DEACTIVATE", "");
  }
  for (const char *suffix : {"", "-2", "-4"}) {
    std::ifstream input(path(suffix), std::ios::binary);
    require(std::string(std::istreambuf_iterator<char>(input), {}) == prior, "old file changed");
  }
  const auto log = read_log(path("-3"));
  require(log.find(" pid=" + pid + " ") != log.npos, "missing new process");
  if (is_host) {
    require(log.find("HOST_LATENCY series=host_invoke") != log.npos &&
                log.find(" PROCESS ") == log.npos, "Host collision");
    host::reset_for_tests();
  } else {
    require(log.find(process_header) < log.find('\n') &&
                log.find(" PROCESS ") == log.rfind(" PROCESS ") &&
                log.find(" KEY_PAIRING t=1\n") != log.npos &&
                log.ends_with(" DEACTIVATE \n"), "incomplete suffixed summary");
  }
}

void host_checks(bool on) {
  const auto root = fs::temp_directory_path() / ("host-policy-" + std::to_string(GetCurrentProcessId()));
  const auto dir = root / "fusion-host";
  const auto pid = std::to_string(GetCurrentProcessId()) + ".log";
  const auto summary = dir / ("fusion-summary-host-" + pid);
  const auto detail = dir / ("fusion-host-" + pid);
  SetEnvironmentVariableW(L"LOCALAPPDATA", root.c_str());
  SetEnvironmentVariableW(L"FUSION_HOST_DIAGNOSTICS", on ? L"1" : nullptr);
  if (on) {
    fs::create_directories(dir);
    for (int i = 0; i < 24; ++i) {
      for (const char *prefix : {"fusion-host-", "fusion-summary-host-"}) {
        const auto f = dir / (prefix + std::to_string(900000 + i) +
                              (i == 23 ? "-2.log" : ".log"));
        std::ofstream(f).put('x');
        fs::last_write_time(f, fs::file_time_type::clock::now() - std::chrono::hours(24 - i));
      }
    }
  }
  host::initialize();
  host::event("START", "");
  host::summary("HOST_LATENCY", "probe=1");
  require(host::enabled() == on, "Host opt-in");
  if (!on) {
    require(!fs::exists(dir), "disabled Host created logs");
    return;
  }
  unsigned summaries = 0, details = 0;
  for (const auto &file : fs::directory_iterator(dir)) {
    if (file.path().filename().string().starts_with("fusion-summary-host-"))
      ++summaries;
    else
      ++details;
  }
  require(summaries == 20 && details == 5 && !fs::exists(dir / "fusion-summary-host-900004.log") &&
              fs::exists(dir / "fusion-summary-host-900005.log"), "independent retention");
  for (int i = 0; i < 200; ++i)
    host::sample_send(1, 49999);
  host::sample_send(2, 50000);
  host::flush_latency();
  const auto lines = read_log(summary);
  require(lines.find("HOST_LATENCY series=host_invoke window_seq=1 ") != lines.npos &&
              lines.find(" n=200 max_us=49999") != lines.npos &&
              lines.find("window_seq=2 ") != lines.npos &&
              lines.find(" n=1 max_us=50000") != lines.npos &&
              lines.find("HOST_INVOKE_SLOW kind=send elapsed_ms=50") != lines.npos &&
              lines.find("HOST_INVOKE_SLOW") == lines.rfind("HOST_INVOKE_SLOW") &&
              lines.find("PROCESS") == lines.npos, "Host window or threshold");
  privacy(detail, summary, host::event, host::summary);
  verify_cap(summary, host::summary);
  host::reset_for_tests();
}

void tip_checks(const fs::path &file, const fs::path &summary) {
  auto &state = measure::data();
  BOOL eaten = FALSE;
  for (int i = 0; i < 200; ++i) {
    {
      measure::Callback t;
      state.pairing.on_test_key(measure::identity(0), true);
    }
    measure::Callback k(&eaten);
    k.arrival(0);
    fusion::tsf::KeySample::current->fail_open = true;
  }
  const auto log = read_log(summary);
  const auto pos = log.find(process_header);
  require(pos != log.npos && pos < log.find('\n') &&
              log.find(" PROCESS ") == log.rfind(" PROCESS ") &&
              read_log(file).find(" PROCESS ") == log.npos, "process header");
  require(log.find("KEY_PAIRING t=200 t_true=200 k=200 ") != log.npos &&
              log.find("KEY_OUTCOMES window_seq=1 t_true_k_fail_open=200 ") != log.npos &&
              log.find("KEY_LATENCY series=k_total window_seq=1 ") != log.npos &&
              log.find("privacy=redacted") == log.npos, "window contents");
  privacy(file, summary, tip::event, tip::summary);
  tip::summary("CHECK", "exe=forged");
  require(read_log(summary).find("forged") == log.npos, "injected image");
  const auto before = read_log(summary);
  const std::string pad(450, 'p');
  for (int i = 0; i < 5000; ++i)
    tip::event("PAD", pad.c_str());
  require(read_log(file).find("TECHNICAL") == log.npos && read_log(summary) == before,
          "detail recreation changed summary");
  verify_cap(summary, tip::summary);
}
} // namespace

int main(int argc, char **argv) {
  try {
    require(argc == 2, "mode required");
    const std::string mode(argv[1]);
    if (mode.starts_with("collision-")) {
      collision_checks(mode);
      return 0;
    }
    if (mode == "host-off" || mode == "host-on") {
      host_checks(mode == "host-on");
      return 0;
    }
    check_modifier_vocabulary();
    const std::string file = path();
    const auto summary = fs::path(file).parent_path() / "fusion-summary-fusion-tsf-diag-policy.log";
    fs::remove(summary);
    DeleteFileA(file.c_str());
    SetEnvironmentVariableA("FUSION_TSF_LOG", file.c_str());
    SetEnvironmentVariableA("FUSION_TSF_DIAGNOSTICS", argc == 2 && std::string(argv[1]) == "optin"
                                                            ? "1"
                                                            : nullptr);
    fusion::tsf::diag::event("TEST_KEY", "vk=0x41 text=secret");
    if (std::string(argv[1]) == "default") {
      tip::summary("KEY_PAIRING", "t=1");
      require(!tip::enabled() && !fs::exists(summary), "disabled TIP created a summary");
      require(GetFileAttributesA(file.c_str()) == INVALID_FILE_ATTRIBUTES,
              "diagnostics are enabled by default");
      return 0;
    }
    fusion::tsf::diag::event("TECHNICAL", "hr=0x0 count=2");
    // R52: the shape a key diagnostic takes once the key is a modifier. It is written verbatim
    // because it names a position, not a character — the line the shell writes for Shift.
    fusion::tsf::diag::event("TEST_KEY",
                             "mod=lshift down eligible=1 seq=12 sent=0 result=none");
    fusion::tsf::diag::event("KEY_ARRIVAL",
                             "mod=rctrl down ctx=0000000000000000 cid=7 seq=13");
    fusion::tsf::diag::event("TEST_KEY_UP",
                             "mod=rctrl up eligible=1 seq=13 sent=0 result=none");
    // R53: the shape the shell writes for every key that is not a modifier. It carries the
    // sequence number and the eligibility answer and nothing else — no virtual key, no scan
    // code, no character — so it is written verbatim as well. The pairing counters join the
    // lines by `seq`, which is why the line does not need the key at all.
    fusion::tsf::diag::event("TEST_KEY", "seq=14 eligible=1 sent=0 result=none");
    fusion::tsf::diag::event("KEY_ARRIVAL", "seq=14 ctx=0000000000000000 cid=7");
    fusion::tsf::diag::event("KEY_PAIRING",
                             "t=200 t_true=67 k=200 t_true_without_k=1 t_repeated=0 "
                             "k_without_t=0 async_effects=3");
    // The open/close line the compartment sink writes. It carries no cid: the compartment
    // belongs to the thread, and every line here already names the thread.
    fusion::tsf::diag::event("OPENCLOSE", "old=closed new=open source=self");
    fusion::tsf::diag::event("CONTEXT_POP", "ctx=0000000000000000 cid=62 known=1 entries=9 end_context=1");
    fusion::tsf::diag::event("DOCMGR_UNINIT", "dim=0000000000000000 cid=0 known=0 reclaimed=0 entries=8");
    fusion::tsf::diag::event("DOCMGR_UNINIT", "dim=0000000000000000 cid=61 known=1 reclaimed=1 entries=7");
    fusion::tsf::diag::event("CONTEXT_POP", "ctx=0000000000000000 cid=62 known=1 entries=9 end_context=1 text=secret");
    fusion::tsf::diag::event("DOCMGR_UNINIT", "dim=0000000000000000 cid=0 known=0 reclaimed=0 entries=8 preedit=secret");
    fusion::tsf::diag::diagf("ENTRY_EVICT_BLOCKED",
                            "reason=no-clean entries=%zu records=%zu audit=%zu pending=%zu "
                            "composition=%zu cleanup=%zu",
                            std::size_t{12}, std::size_t{8}, std::size_t{5}, std::size_t{4},
                            std::size_t{3}, std::size_t{2});
    // R55: a host-side modification after a successful write is reported by counts
    // only. The exact shapes the product writes are checked here so the privacy
    // policy cannot silently redact them.
    fusion::tsf::diag::diagf("EFFECT_HOST_MODIFIED",
                             "cid=%" PRIu64 " reason=readback len=%lu want=%zu",
                             std::uint64_t{7}, 1ul, std::size_t{1});
    fusion::tsf::diag::diagf("STATE_HOST_MODIFIED",
                             "cid=%" PRIu64 " reason=caret len=%lu want=%zu",
                             std::uint64_t{7}, 3ul, std::size_t{3});
    fusion::tsf::diag::event("RECOVERY_SETTLED", "cid=7 settled=1");
    fusion::tsf::diag::event("RECOVERY_LOST", "cid=7 count=2 reason=write-failed");
    fusion::tsf::diag::event("RECOVERY_LOST", "cid=7 count=1 reason=no-session");
    fusion::tsf::diag::event("RECOVERY_LOST", "cid=7 count=1 reason=teardown");
    fusion::tsf::diag::event("RECOVERY_LOST", "cid=7 count=1 reason=terminated");
    fusion::tsf::diag::event("CANCELLED_RECOVERY", "cid=7 key.seq=18 reason=waiting");
    fusion::tsf::diag::event("CANCELLED_RECOVERY", "cid=7 reason=waiting");
    fusion::tsf::diag::event("CONTEXT_TEARDOWN",
                            "reason=deactivate cid=7 owned=1 clean=1 "
                            "waits=5 queued-behind=4 eaten_waiting=1 lost=4 settled=1");
    std::ifstream input(file);
    const std::string contents((std::istreambuf_iterator<char>(input)), {});
    require(contents.find("TEST_KEY privacy=redacted") != std::string::npos,
            "prohibited fields were not redacted");
    require(contents.find("TECHNICAL hr=0x0 count=2") != std::string::npos,
            "technical opt-in event missing");
    require(contents.find("TEST_KEY mod=lshift down eligible=1 seq=12 sent=0 result=none") !=
                std::string::npos,
            "a modifier press was not recorded");
    require(contents.find("KEY_ARRIVAL mod=rctrl down") != std::string::npos,
            "a modifier arrival was not recorded");
    require(contents.find("TEST_KEY_UP mod=rctrl up") != std::string::npos,
            "a modifier release was not recorded");
    // R53: an ordinary key's line carries the sequence number and the eligibility answer, and
    // the pairing summary carries the counters — both verbatim, because neither names a key.
    require(contents.find("TEST_KEY seq=14 eligible=1 sent=0 result=none") != std::string::npos,
            "an ordinary key's test line was not recorded");
    require(contents.find("KEY_ARRIVAL seq=14 ctx=") != std::string::npos,
            "an ordinary key's arrival line was not recorded");
    require(contents.find("KEY_PAIRING t=200 t_true=67 k=200 t_true_without_k=1 t_repeated=0 "
                          "k_without_t=0 async_effects=3") != std::string::npos,
            "the pairing summary was not recorded");
    require(contents.find("OPENCLOSE old=closed new=open source=self") != std::string::npos,
            "the open/close compartment change was not recorded");
    require(contents.find("CONTEXT_POP ctx=0000000000000000 cid=62 known=1 entries=9 end_context=1") != std::string::npos,
            "pop counters were redacted");
    require(contents.find("DOCMGR_UNINIT dim=0000000000000000 cid=0 known=0 reclaimed=0 entries=8") != std::string::npos &&
                contents.find("DOCMGR_UNINIT dim=0000000000000000 cid=61 known=1 reclaimed=1 entries=7") !=
                    std::string::npos,
            "document destruction counters were redacted");
    require(contents.find("CONTEXT_POP privacy=redacted") != std::string::npos &&
                contents.find("DOCMGR_UNINIT privacy=redacted") != std::string::npos,
            "lifecycle diagnostics allowed content fields");
    require(contents.find("ENTRY_EVICT_BLOCKED reason=no-clean entries=12 records=8 audit=5 "
                          "pending=4 composition=3 cleanup=2") != std::string::npos,
            "eviction blocker counts were redacted");
    require(contents.find("EFFECT_HOST_MODIFIED cid=7 reason=readback len=1 want=1") !=
                std::string::npos &&
                contents.find("STATE_HOST_MODIFIED cid=7 reason=caret len=3 want=3") !=
                    std::string::npos,
            "host-modification diagnostics were redacted");
    require(contents.find("RECOVERY_SETTLED cid=7 settled=1") != std::string::npos &&
                contents.find("RECOVERY_LOST cid=7 count=2 reason=write-failed") != std::string::npos &&
                contents.find("RECOVERY_LOST cid=7 count=1 reason=no-session") != std::string::npos &&
                contents.find("RECOVERY_LOST cid=7 count=1 reason=teardown") != std::string::npos &&
                contents.find("RECOVERY_LOST cid=7 count=1 reason=terminated") != std::string::npos &&
                contents.find("CANCELLED_RECOVERY cid=7 key.seq=18 reason=waiting") != std::string::npos &&
                contents.find("CANCELLED_RECOVERY cid=7 reason=waiting") != std::string::npos &&
                contents.find("waits=5 queued-behind=4 eaten_waiting=1 lost=4 settled=1") !=
                    std::string::npos,
            "recovery diagnostics were redacted");
    require(contents.find("RECOVERY_HOLD") == std::string::npos &&
                contents.find("RECOVERY_FORCED") == std::string::npos,
            "retired recovery diagnostics appeared");
    require(contents.find("vk=") == std::string::npos && contents.find("secret") == std::string::npos,
            "diagnostic content policy leaked key/text data");
    tip_checks(file, summary);
    DeleteFileA(file.c_str());
    return 0;
  } catch (const std::exception &error) {
    std::fprintf(stderr, "FAIL %s\n", error.what());
    return 1;
  }
}
