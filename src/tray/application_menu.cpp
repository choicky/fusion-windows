#include "tray/application_menu.hpp"
#include "tray/tray_text.hpp"
#include "ipc/pipe_client.hpp"
#include <atomic>
#include <memory>
#include <thread>

namespace fusion::tray {
namespace {
using namespace ipc;
using namespace std::chrono_literals;

// Each request has its own authenticated connection. Fence every subsequent
// read and the write to the first reply's Host incarnation.
bool request(std::uint64_t &id, const char *uri, SettingsSnapshot &out,
             const SettingsValue *update = nullptr) {
  PipeClient client;
  if (!client.connect() ||
      client.send_request(MessageType::SettingsHelloRequest,
          serialize_settings_hello(protocol_version, settings_api_version)) != WriteOutcome::Written)
    return false;
  auto hello = client.recv_response(200ms);
  if (!hello || hello->type != MessageType::SettingsHelloResponse)
    return false;
  detail::Reader h{hello->payload.data(), hello->payload.size()};
  auto incarnation = h.read_u64();
  auto version = h.read_u32();
  auto session = h.read_u64();
  auto api = h.read_u32();
  auto status = deserialize_settings_status(h);
  if (!incarnation || !*incarnation || (id && id != *incarnation) ||
      version != protocol_version || !session || !api || *api < settings_api_version ||
      !status || status->status != SettingsStatus::Ok || !h.at_end())
    return false;
  id = *incarnation;
  std::vector<std::uint8_t> body;
  if (update) {
    if (!serialize_settings_set_request(body, uri, *update))
      return false;
  } else {
    body = serialize_settings_get_request(uri);
  }
  if (client.send_request(update ? MessageType::SettingsSetConfigRequest :
                                  MessageType::SettingsGetConfigRequest, body) != WriteOutcome::Written)
    return false;
  auto reply = client.recv_response(update ? kRequestTimeout : 200ms);
  if (!reply || reply->type != (update ? MessageType::SettingsSetConfigResponse :
                                         MessageType::SettingsGetConfigResponse))
    return false;
  detail::Reader r{reply->payload.data(), reply->payload.size()};
  if (r.read_u64() != id)
    return false;
  status = deserialize_settings_status(r, update != nullptr);
  return status && status->status == SettingsStatus::Ok && settings_detail::read_snapshot(r, out) &&
         r.at_end();
}

ApplicationMenu read_menu() {
  std::uint64_t id = 0;
  SettingsSnapshot policy, recent;
  if (!request(id, application_uri, policy) || !request(id, recent_uri, recent))
    return {};
  return ApplicationMenu::read(id, policy, recent.values);
}

constexpr UINT first = 20;
constexpr UINT traditional = first + 3;
constexpr UINT_PTR refresh_timer = 2;
struct Read {
  ApplicationMenu result;
  std::uint64_t host = 0;
  SettingsSnapshot output;
  std::optional<SettingsValue> toggle;
  std::atomic<bool> ready{false};
};
std::shared_ptr<Read> pending;
HMENU parent = nullptr;

void CALLBACK refresh(HWND window, UINT, UINT_PTR timer, DWORD) {
  if (!pending || !pending->ready.load())
    return;
  KillTimer(window, timer);
  if (pending->toggle) {
    auto flags = MF_BYCOMMAND | MF_STRING;
    if (pending->output.values.entries.at("Enabled").scalar == "True")
      flags |= MF_CHECKED;
    ModifyMenuW(parent, traditional, flags, traditional, tray_text(GetUserDefaultUILanguage()).traditional);
  }
  const auto &item = pending->result;
  if (!item.available())
    return;
  const auto &copy = tray_text(GetUserDefaultUILanguage());
  auto submenu = CreatePopupMenu();
  if (!submenu)
    return;
  std::wstring label;
  for (auto c : program_name(item.name)) {
    if (c == L'&')
      label += c;
    label += c;
  }
  AppendMenuW(submenu, MF_STRING | MF_GRAYED, 0, label.c_str());
  UINT id = first;
  for (auto text : {copy.chinese, copy.english, copy.unlisted})
    AppendMenuW(submenu, MF_STRING, id++, text);
  CheckMenuRadioItem(submenu, first, first + 2, first + static_cast<UINT>(item.checked), MF_BYCOMMAND);
  if (!ModifyMenuW(parent, first, MF_BYCOMMAND | MF_POPUP, reinterpret_cast<UINT_PTR>(submenu),
                   copy.recent))
    DestroyMenu(submenu);
}
} // namespace

void begin_application_menu(HWND window, HMENU menu, bool running) {
  parent = menu;
  AppendMenuW(menu, MF_STRING | MF_GRAYED, traditional, tray_text(GetUserDefaultUILanguage()).traditional);
  AppendMenuW(menu, MF_STRING | MF_GRAYED, first, tray_text(GetUserDefaultUILanguage()).recent);
  if (!running)
    return;
  pending = std::make_shared<Read>();
  std::thread([read = pending] {
    read->result = read_menu();
    if (request(read->host, traditional_uri, read->output))
      read->toggle = traditional_toggle(read->output.values);
    read->ready.store(true);
  }).detach();
  SetTimer(window, refresh_timer, 30, refresh);
}

void end_application_menu(HWND window, UINT command) {
  KillTimer(window, refresh_timer);
  parent = nullptr;
  auto read = std::move(pending);
  if (!read || !read->ready.load())
    return;
  if (command == traditional && read->toggle) {
    std::thread([read] {
      SettingsSnapshot reply;
      // The Host compares the complete displayed snapshot. Never replay a stale toggle.
      request(read->host, traditional_uri, reply, &*read->toggle);
    }).detach();
    return;
  }
  if (command < first || command > first + 2)
    return;
  std::thread([read, command] {
    auto fresh = read_menu();
    if (auto change = read->result.change(fresh, static_cast<Choice>(command - first))) {
      SettingsSnapshot reply;
      if (!request(fresh.incarnation, application_uri, reply, &*change))
        (void)read_menu(); // Conflict or uncertain write: reread, never replay.
    }
  }).detach();
}
} // namespace fusion::tray
