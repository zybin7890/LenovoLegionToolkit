#include "llt/ipc.hpp"

#include "llt/config.hpp"

#include <algorithm>
#include <cctype>
#include <cerrno>
#include <charconv>
#include <cstdlib>
#include <cstring>
#include <format>
#include <grp.h>
#include <pwd.h>
#include <sstream>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>
#include <vector>

namespace fs = std::filesystem;

namespace llt {

namespace {

constexpr std::size_t kMaxIpcLineBytes = 1024;

std::string trim_copy(std::string_view sv) {
  while (!sv.empty() && std::isspace(static_cast<unsigned char>(sv.front()))) {
    sv.remove_prefix(1);
  }
  while (!sv.empty() && std::isspace(static_cast<unsigned char>(sv.back()))) {
    sv.remove_suffix(1);
  }
  return std::string(sv);
}

std::string to_upper_copy(std::string_view sv) {
  std::string out;
  out.reserve(sv.size());
  for (unsigned char ch : sv) {
    out.push_back(static_cast<char>(std::toupper(ch)));
  }
  return out;
}

std::string to_lower_copy(std::string_view sv) {
  std::string out;
  out.reserve(sv.size());
  for (unsigned char ch : sv) {
    out.push_back(static_cast<char>(std::tolower(ch)));
  }
  return out;
}

std::vector<std::string> split_ws(std::string_view sv) {
  std::vector<std::string> out;
  std::istringstream iss{std::string(sv)};
  std::string tok;
  while (iss >> tok) {
    out.push_back(tok);
  }
  return out;
}

std::optional<RgbColor> parse_hex_rgb(std::string_view tok) {
  if (tok.starts_with('#')) {
    tok.remove_prefix(1);
  }
  if (tok.size() != 6) {
    return std::nullopt;
  }
  unsigned int val = 0;
  const auto [ptr, ec] = std::from_chars(tok.data(), tok.data() + tok.size(), val, 16);
  if (ec != std::errc{} || ptr != tok.data() + tok.size()) {
    return std::nullopt;
  }
  return RgbColor{
      static_cast<std::uint8_t>((val >> 16) & 0xff),
      static_cast<std::uint8_t>((val >> 8) & 0xff),
      static_cast<std::uint8_t>(val & 0xff),
  };
}

std::string make_error_json(std::string_view msg) {
  return std::format("{{\"ok\":false,\"error\":\"{}\"}}", json_escape(msg));
}

std::optional<gid_t> lookup_group_gid(const char* name) {
  long buf_len = ::sysconf(_SC_GETGR_R_SIZE_MAX);
  if (buf_len <= 0) {
    buf_len = 4096;
  }
  std::vector<char> buf(static_cast<std::size_t>(buf_len));
  group grp{};
  group* result = nullptr;
  while (::getgrnam_r(name, &grp, buf.data(), buf.size(), &result) == ERANGE) {
    buf.resize(buf.size() * 2);
  }
  if (result == nullptr) {
    return std::nullopt;
  }
  return result->gr_gid;
}

}  // namespace

bool is_ipc_mutation(IpcCommandKind kind) noexcept {
  switch (kind) {
    case IpcCommandKind::Ping:
    case IpcCommandKind::Status:
    case IpcCommandKind::Fans:
    case IpcCommandKind::Power:
      return false;
    case IpcCommandKind::SetMode:
    case IpcCommandKind::SetConservation:
    case IpcCommandKind::SetHybridMode:
    case IpcCommandKind::SetRapidCharge:
    case IpcCommandKind::SetSwitch:
    case IpcCommandKind::SetKbd:
    case IpcCommandKind::SetKbdRgb:
    case IpcCommandKind::SetFanCurve:
    case IpcCommandKind::SetPowerLimit:
    case IpcCommandKind::SetChargeThreshold:
    case IpcCommandKind::SetPowerLed:
    case IpcCommandKind::SetAutomation:
    case IpcCommandKind::ReloadConfig:
      return true;
  }
  return true;
}

bool is_peer_authorized_for_mutation(const IpcPeerCred& peer, const IpcAuthPolicy& policy) {
  if (peer.uid == 0) {
    return true;
  }
  if (policy.daemon_uid != 0 && peer.uid == policy.daemon_uid) {
    return true;
  }
  if (!policy.allow_group_members) {
    return false;
  }

  std::vector<gid_t> allowed_gids;
  for (const char* gname : {"legion", "plugdev", "sudo", "wheel"}) {
    if (const auto gid = lookup_group_gid(gname)) {
      allowed_gids.push_back(*gid);
    }
  }
  if (allowed_gids.empty()) {
    return false;
  }
  const gid_t peer_gid = static_cast<gid_t>(peer.gid);
  if (std::ranges::find(allowed_gids, peer_gid) != allowed_gids.end()) {
    return true;
  }

  long pw_len = ::sysconf(_SC_GETPW_R_SIZE_MAX);
  if (pw_len <= 0) {
    pw_len = 4096;
  }
  std::vector<char> pw_buf(static_cast<std::size_t>(pw_len));
  passwd pwd{};
  passwd* pw_res = nullptr;
  while (::getpwuid_r(static_cast<uid_t>(peer.uid), &pwd, pw_buf.data(), pw_buf.size(), &pw_res) == ERANGE) {
    pw_buf.resize(pw_buf.size() * 2);
  }
  if (pw_res == nullptr || pw_res->pw_name == nullptr) {
    return false;
  }

  int ngroups = 16;
  std::vector<gid_t> groups(static_cast<std::size_t>(ngroups));
  if (::getgrouplist(pw_res->pw_name, peer_gid, groups.data(), &ngroups) == -1) {
    if (ngroups <= 0) {
      return false;
    }
    groups.resize(static_cast<std::size_t>(ngroups));
    if (::getgrouplist(pw_res->pw_name, peer_gid, groups.data(), &ngroups) == -1) {
      return false;
    }
  }
  groups.resize(static_cast<std::size_t>(ngroups));
  for (const gid_t g : groups) {
    if (std::ranges::find(allowed_gids, g) != allowed_gids.end()) {
      return true;
    }
  }
  return false;
}

fs::path default_socket_path() {
  if (const char* env_sock = std::getenv("LLT_SOCKET_PATH");
      env_sock != nullptr && *env_sock != '\0') {
    return fs::path(env_sock);
  }
  return "/run/lenovo-legion-toolkit.sock";
}

bool contains_unsafe_chars(std::string_view text) noexcept {
  if (text.find("..") != std::string_view::npos) {
    return true;
  }
  for (unsigned char ch : text) {
    if (ch < 0x20 || ch == 0x7f) {
      return true;
    }
    switch (ch) {
      case '/':
      case '\\':
      case ';':
      case '|':
      case '&':
      case '$':
      case '`':
      case '>':
      case '<':
      case '(':
      case ')':
      case '{':
      case '}':
      case '\'':
      case '"':
        return true;
      default:
        break;
    }
  }
  return false;
}

std::expected<IpcCommand, std::string> parse_and_validate_ipc_request(std::string_view line) {
  if (line.size() > kMaxIpcLineBytes) {
    return std::unexpected("request exceeds maximum size");
  }
  const std::string clean = trim_copy(line);
  if (clean.empty()) {
    return std::unexpected("empty request");
  }
  if (contains_unsafe_chars(clean)) {
    return std::unexpected("rejected unsafe characters or path traversal");
  }

  const auto tokens = split_ws(clean);
  if (tokens.empty()) {
    return std::unexpected("empty command");
  }

  const std::string verb = to_upper_copy(tokens[0]);
  IpcCommand cmd;

  if (verb == "PING" && tokens.size() == 1) {
    cmd.kind = IpcCommandKind::Ping;
    return cmd;
  }
  if (verb == "STATUS" && tokens.size() == 1) {
    cmd.kind = IpcCommandKind::Status;
    return cmd;
  }
  if (verb == "FANS" && tokens.size() == 1) {
    cmd.kind = IpcCommandKind::Fans;
    return cmd;
  }
  if (verb == "POWER" && tokens.size() == 1) {
    cmd.kind = IpcCommandKind::Power;
    return cmd;
  }
  if (verb == "SET_AUTOMATION" && tokens.size() == 11) {
    // Fixed-width, typed fields only. Never accept a path or raw INI over IPC.
    auto number = [](const std::string& s, int low, int high) -> std::optional<int> {
      int n{};
      const auto [end, ec] = std::from_chars(s.data(), s.data() + s.size(), n);
      if (ec != std::errc{} || end != s.data() + s.size() || n < low || n > high) return {};
      return n;
    };
    auto profile = [&](AutomationProfile& p, std::size_t i) {
      if (tokens[i] != "-") {
        p.power_mode = parse_power_mode(tokens[i]);
        if (!p.power_mode || *p.power_mode == PowerMode::Unknown) return false;
      }
      if (tokens[i + 1] != "-" && !(p.kbd_brightness = number(tokens[i + 1], 0, 255))) return false;
      if (tokens[i + 2] != "-" && !(p.overdrive = parse_on_off(tokens[i + 2]))) return false;
      if (tokens[i + 3] != "-" && !(p.conservation_mode = parse_on_off(tokens[i + 3]))) return false;
      return true;
    };
    const auto enabled = parse_on_off(tokens[1]);
    const auto interval = number(tokens[2], 250, 60000);
    if (!enabled || !interval || !profile(cmd.automation.on_ac, 3) ||
        !profile(cmd.automation.on_battery, 7)) {
      return std::unexpected("invalid automation profile");
    }
    cmd.kind = IpcCommandKind::SetAutomation;
    cmd.automation.enabled = *enabled;
    cmd.automation.poll_interval_ms = *interval;
    return cmd;
  }
  if (verb == "RELOAD_CONFIG" && tokens.size() == 1) {
    cmd.kind = IpcCommandKind::ReloadConfig;
    return cmd;
  }
  if (verb == "SET_MODE" && tokens.size() == 2) {
    const auto mode = parse_power_mode(tokens[1]);
    if (!mode || *mode == PowerMode::Unknown) {
      return std::unexpected("invalid power mode");
    }
    cmd.kind = IpcCommandKind::SetMode;
    cmd.mode = *mode;
    return cmd;
  }
  if (verb == "SET_CONSERVATION" && tokens.size() == 2) {
    const auto val = parse_on_off(tokens[1]);
    if (!val) {
      return std::unexpected("invalid conservation mode value (expected on|off)");
    }
    cmd.kind = IpcCommandKind::SetConservation;
    cmd.toggle = *val;
    return cmd;
  }
  if (verb == "SET_HYBRID_MODE" && tokens.size() == 2) {
    const auto val = parse_on_off(tokens[1]);
    if (!val) {
      return std::unexpected("invalid hybrid-mode value (expected on|off)");
    }
    cmd.kind = IpcCommandKind::SetHybridMode;
    cmd.toggle = *val;
    return cmd;
  }
  if (verb == "SET_RAPID_CHARGE" && tokens.size() == 2) {
    const auto val = parse_on_off(tokens[1]);
    if (!val) {
      return std::unexpected("invalid rapid-charge value (expected on|off)");
    }
    cmd.kind = IpcCommandKind::SetRapidCharge;
    cmd.toggle = *val;
    return cmd;
  }
  if (verb == "SET_SWITCH" && tokens.size() == 3) {
    const auto sw = parse_hardware_switch(tokens[1]);
    const auto val = parse_on_off(tokens[2]);
    if (!sw) {
      return std::unexpected("unknown hardware switch");
    }
    if (!val) {
      return std::unexpected("invalid switch state (expected on|off)");
    }
    cmd.kind = IpcCommandKind::SetSwitch;
    cmd.hw_switch = *sw;
    cmd.toggle = *val;
    return cmd;
  }
  if (verb == "SET_KBD" && tokens.size() == 2) {
    const std::string arg = to_lower_copy(tokens[1]);
    cmd.kind = IpcCommandKind::SetKbd;
    if (arg == "off") {
      cmd.kbd_preset = KbdPreset::Off;
      return cmd;
    }
    if (arg == "low") {
      cmd.kbd_preset = KbdPreset::Low;
      return cmd;
    }
    if (arg == "high") {
      cmd.kbd_preset = KbdPreset::High;
      return cmd;
    }
    int num = 0;
    const auto [ptr, ec] = std::from_chars(arg.data(), arg.data() + arg.size(), num);
    if (ec != std::errc{} || ptr != arg.data() + arg.size() || num < 0 || num > 255) {
      return std::unexpected("invalid kbd value (expected off|low|high|0..255)");
    }
    cmd.kbd_value = num;
    return cmd;
  }
  if (verb == "SET_KBD_RGB" && tokens.size() == 5) {
    cmd.kind = IpcCommandKind::SetKbdRgb;
    for (std::size_t i = 0; i < 4; ++i) {
      const auto c = parse_hex_rgb(tokens[i + 1]);
      if (!c) {
        return std::unexpected("invalid RRGGBB hex color for zone");
      }
      cmd.kbd_zones[i] = *c;
    }
    return cmd;
  }
  if (verb == "SET_FAN_CURVE" && tokens.size() == 3) {
    int fan_idx = 0;
    const auto [p1, ec1] =
        std::from_chars(tokens[1].data(), tokens[1].data() + tokens[1].size(), fan_idx);
    if (ec1 != std::errc{} || p1 != tokens[1].data() + tokens[1].size() ||
        (fan_idx != 1 && fan_idx != 2)) {
      return std::unexpected("fan index must be 1 or 2");
    }
    cmd.kind = IpcCommandKind::SetFanCurve;
    cmd.fan_index = fan_idx;

    std::istringstream css(tokens[2]);
    std::string pair;
    while (std::getline(css, pair, ',')) {
      const auto colon = pair.find(':');
      if (colon == std::string::npos) {
        return std::unexpected("invalid fan curve point (expected temp:value)");
      }
      int temp = 0;
      int val = 0;
      const std::string_view ts(pair.data(), colon);
      const std::string_view vs(pair.data() + colon + 1, pair.size() - colon - 1);
      const auto [pt, et] = std::from_chars(ts.data(), ts.data() + ts.size(), temp);
      const auto [pv, ev] = std::from_chars(vs.data(), vs.data() + vs.size(), val);
      if (et != std::errc{} || pt != ts.data() + ts.size() ||
          ev != std::errc{} || pv != vs.data() + vs.size()) {
        return std::unexpected("non-numeric fan curve point");
      }
      if (temp < 0 || temp > 110 || val < 0 || val > 10000) {
        return std::unexpected("fan curve point out of safe range");
      }
      cmd.fan_curve.push_back(FanCurvePoint{temp, val});
    }
    if (cmd.fan_curve.empty() || cmd.fan_curve.size() > 10) {
      return std::unexpected("fan curve must contain 1..10 points");
    }
    return cmd;
  }
  if (verb == "SET_POWER_LIMIT" && tokens.size() == 3) {
    if (!is_valid_power_limit_attr_name(tokens[1])) {
      return std::unexpected("invalid or disallowed power limit attribute");
    }
    int val = 0;
    const auto [ptr, ec] =
        std::from_chars(tokens[2].data(), tokens[2].data() + tokens[2].size(), val);
    if (ec != std::errc{} || ptr != tokens[2].data() + tokens[2].size() || val < 0 || val > 10000) {
      return std::unexpected("invalid power limit integer value");
    }
    cmd.kind = IpcCommandKind::SetPowerLimit;
    cmd.power_attr = tokens[1];
    cmd.power_value = val;
    return cmd;
  }
  if (verb == "SET_CHARGE_THRESHOLD" && tokens.size() == 3) {
    int start_pct = 0;
    int end_pct = 0;
    const auto [p1, ec1] =
        std::from_chars(tokens[1].data(), tokens[1].data() + tokens[1].size(), start_pct);
    const auto [p2, ec2] =
        std::from_chars(tokens[2].data(), tokens[2].data() + tokens[2].size(), end_pct);
    if (ec1 != std::errc{} || p1 != tokens[1].data() + tokens[1].size() ||
        ec2 != std::errc{} || p2 != tokens[2].data() + tokens[2].size() ||
        start_pct < 0 || start_pct > 99 || end_pct < 1 || end_pct > 100 ||
        start_pct >= end_pct) {
      return std::unexpected("invalid charge thresholds (expected 0<=start<end<=100)");
    }
    cmd.kind = IpcCommandKind::SetChargeThreshold;
    cmd.charge_start = start_pct;
    cmd.charge_end = end_pct;
    return cmd;
  }
  if (verb == "SET_POWER_LED" && tokens.size() == 2) {
    const std::string arg = to_lower_copy(tokens[1]);
    cmd.kind = IpcCommandKind::SetPowerLed;
    if (arg == "on") {
      cmd.power_led_value = -1;
      return cmd;
    }
    if (arg == "off") {
      cmd.power_led_value = 0;
      return cmd;
    }
    int val = 0;
    const auto [ptr, ec] = std::from_chars(arg.data(), arg.data() + arg.size(), val);
    if (ec != std::errc{} || ptr != arg.data() + arg.size() || val < 0 || val > 255) {
      return std::unexpected("invalid power LED value (expected on|off|0..255)");
    }
    cmd.power_led_value = val;
    return cmd;
  }

  return std::unexpected("unknown command or invalid argument count");
}

std::string execute_ipc_command(const IpcCommand& cmd, const SysfsBackend& sysfs) {
  switch (cmd.kind) {
    case IpcCommandKind::Ping:
      return R"({"ok":true,"pong":true})";
    case IpcCommandKind::Status:
      return std::format("{{\"ok\":true,\"snapshot\":{}}}", to_json(sysfs.read_snapshot()));
    case IpcCommandKind::Fans:
      return std::format("{{\"ok\":true,\"thermals\":{}}}", to_json(sysfs.read_thermals()));
    case IpcCommandKind::SetMode: {
      if (const auto res = sysfs.set_power_mode(cmd.mode); !res) {
        return make_error_json(res.error());
      }
      return std::format("{{\"ok\":true,\"power_mode\":\"{}\"}}", to_string(cmd.mode));
    }
    case IpcCommandKind::SetConservation: {
      if (const auto res = sysfs.set_conservation_mode(cmd.toggle); !res) {
        return make_error_json(res.error());
      }
      return std::format("{{\"ok\":true,\"conservation_mode\":{}}}",
                         cmd.toggle ? "true" : "false");
    }
    case IpcCommandKind::SetHybridMode: {
      if (const auto res = sysfs.set_hybrid_mode(cmd.toggle); !res) {
        return make_error_json(res.error());
      }
      return std::format("{{\"ok\":true,\"hybrid_mode\":{}}}",
                         cmd.toggle ? "true" : "false");
    }
    case IpcCommandKind::SetRapidCharge: {
      if (const auto res = sysfs.set_rapid_charge(cmd.toggle); !res) {
        return make_error_json(res.error());
      }
      return std::format("{{\"ok\":true,\"rapid_charge\":{}}}",
                         cmd.toggle ? "true" : "false");
    }
    case IpcCommandKind::SetSwitch: {
      if (const auto res = sysfs.set_hardware_switch(cmd.hw_switch, cmd.toggle); !res) {
        return make_error_json(res.error());
      }
      return std::format("{{\"ok\":true,\"switch\":\"{}\",\"enabled\":{}}}",
                         to_cli_name(cmd.hw_switch), cmd.toggle ? "true" : "false");
    }
    case IpcCommandKind::SetKbd: {
      std::expected<void, std::string> res;
      if (cmd.kbd_preset.has_value()) {
        res = sysfs.set_kbd_preset(*cmd.kbd_preset);
      } else {
        res = sysfs.set_kbd_brightness(cmd.kbd_value);
      }
      if (!res) {
        return make_error_json(res.error());
      }
      const auto k = sysfs.read_keyboard();
      return std::format("{{\"ok\":true,\"brightness\":{},\"max_brightness\":{}}}",
                         k.brightness, k.max_brightness);
    }
    case IpcCommandKind::SetKbdRgb: {
      if (const auto res = sysfs.set_kbd_rgb_zones(cmd.kbd_zones); !res) {
        return make_error_json(res.error());
      }
      return R"({"ok":true})";
    }
    case IpcCommandKind::SetFanCurve: {
      if (const auto res = sysfs.set_fan_curve(cmd.fan_index, cmd.fan_curve); !res) {
        return make_error_json(res.error());
      }
      return R"({"ok":true})";
    }
    case IpcCommandKind::Power:
      return std::format("{{\"ok\":true,\"power\":{}}}", to_json(sysfs.read_power_limits()));
    case IpcCommandKind::SetPowerLimit: {
      if (const auto res = sysfs.set_power_limit(cmd.power_attr, cmd.power_value); !res) {
        return make_error_json(res.error());
      }
      return std::format("{{\"ok\":true,\"attr\":\"{}\",\"value\":{}}}",
                         json_escape(cmd.power_attr), cmd.power_value);
    }
    case IpcCommandKind::SetChargeThreshold: {
      if (const auto res = sysfs.set_charge_thresholds(cmd.charge_start, cmd.charge_end); !res) {
        return make_error_json(res.error());
      }
      return std::format("{{\"ok\":true,\"start\":{},\"end\":{}}}",
                         cmd.charge_start, cmd.charge_end);
    }
    case IpcCommandKind::SetPowerLed: {
      int target = cmd.power_led_value;
      if (target < 0) {
        const auto cur = sysfs.read_power_led();
        target = cur.available && cur.max_brightness > 0 ? cur.max_brightness : 1;
      }
      if (const auto res = sysfs.set_power_led(target); !res) {
        return make_error_json(res.error());
      }
      return std::format("{{\"ok\":true,\"power_led\":{}}}", target);
    }
    case IpcCommandKind::SetAutomation: {
      const auto path = automation_config_path();
      const fs::path temp = path.string() + ".new";
      if (auto saved = save_automation_config(cmd.automation, temp); !saved) {
        return make_error_json(saved.error());
      }
      std::error_code ec;
      fs::rename(temp, path, ec);
      if (ec) return make_error_json("failed to publish automation rules: " + ec.message());
      return R"({"ok":true})";
    }
    case IpcCommandKind::ReloadConfig: {
      const auto cfg = load_automation_config();
      return std::format("{{\"ok\":true,\"automation_enabled\":{}}}",
                         cfg.enabled ? "true" : "false");
    }
  }
  return make_error_json("internal command dispatch error");
}

IpcClient::IpcClient(fs::path socket_path) : socket_path_(std::move(socket_path)) {}

bool IpcClient::is_daemon_reachable() const {
  const auto res = send_raw("PING");
  return res.has_value() && res->find("\"pong\":true") != std::string::npos;
}

std::expected<std::string, std::string> IpcClient::send_raw(std::string_view request_line) const {
  const std::string sock_str = socket_path_.string();
  if (sock_str.size() >= sizeof(sockaddr_un::sun_path)) {
    return std::unexpected("socket path too long");
  }

  const int fd = ::socket(AF_UNIX, SOCK_STREAM, 0);
  if (fd < 0) {
    return std::unexpected(std::string("socket() failed: ") + std::strerror(errno));
  }

  sockaddr_un addr{};
  addr.sun_family = AF_UNIX;
  std::memcpy(addr.sun_path, sock_str.data(), sock_str.size());

  const timeval timeout{3, 0};
  ::setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout));
  ::setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &timeout, sizeof(timeout));
  if (::connect(fd, reinterpret_cast<const sockaddr*>(&addr), sizeof(addr)) != 0) {
    const int err = errno;
    ::close(fd);
    return std::unexpected(std::string("connect() failed: ") + std::strerror(err));
  }

  std::string payload(request_line);
  if (payload.empty() || payload.back() != '\n') {
    payload.push_back('\n');
  }

  std::size_t sent = 0;
  while (sent < payload.size()) {
    const ssize_t n = ::send(fd, payload.data() + sent, payload.size() - sent, MSG_NOSIGNAL);
    if (n <= 0) {
      const int err = errno;
      ::close(fd);
      return std::unexpected(std::string("send() failed: ") + std::strerror(err));
    }
    sent += static_cast<std::size_t>(n);
  }

  std::string response;
  std::array<char, 4096> buf{};
  while (true) {
    const ssize_t n = ::recv(fd, buf.data(), buf.size(), 0);
    if (n > 0) {
      response.append(buf.data(), static_cast<std::size_t>(n));
      if (response.find('\n') != std::string::npos) {
        break;
      }
      if (response.size() > 262144) {
        break;
      }
    } else if (n == 0) {
      break;
    } else {
      if (errno == EINTR) {
        continue;
      }
      const int err = errno;
      ::close(fd);
      return std::unexpected(std::string("recv() failed: ") + std::strerror(err));
    }
  }
  ::close(fd);

  while (!response.empty() && (response.back() == '\n' || response.back() == '\r')) {
    response.pop_back();
  }
  if (response.empty()) {
    return std::unexpected("empty response from daemon");
  }
  return response;
}

}  // namespace llt
