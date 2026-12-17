#include "llt/controller.hpp"

#include <cstdlib>
#include <format>

namespace llt {

namespace {

bool env_nonempty(const char* name) {
  const char* v = std::getenv(name);
  return v != nullptr && *v != '\0';
}

std::expected<void, std::string> check_ipc_ok(const std::string& resp) {
  if (resp.find("\"ok\":true") != std::string::npos) {
    return {};
  }
  const std::string needle = "\"error\":\"";
  const auto pos = resp.find(needle);
  if (pos != std::string::npos) {
    const auto start = pos + needle.size();
    const auto end = resp.find('"', start);
    if (end != std::string::npos) {
      return std::unexpected(resp.substr(start, end - start));
    }
  }
  return std::unexpected("daemon returned error: " + resp);
}

std::optional<std::string> extract_json_object_field(const std::string& resp,
                                                     std::string_view key) {
  const std::string needle = std::format("\"{}\":", key);
  const auto pos = resp.find(needle);
  if (pos == std::string::npos) {
    return std::nullopt;
  }
  const auto start = pos + needle.size();
  if (start >= resp.size() || resp[start] != '{') {
    return std::nullopt;
  }
  int depth = 0;
  bool in_str = false;
  bool escaped = false;
  for (std::size_t i = start; i < resp.size(); ++i) {
    const char c = resp[i];
    if (escaped) {
      escaped = false;
      continue;
    }
    if (c == '\\' && in_str) {
      escaped = true;
      continue;
    }
    if (c == '"') {
      in_str = !in_str;
      continue;
    }
    if (!in_str) {
      if (c == '{') {
        ++depth;
      } else if (c == '}') {
        --depth;
        if (depth == 0) {
          return resp.substr(start, i - start + 1);
        }
      }
    }
  }
  return std::nullopt;
}

}  // namespace

LegionController::LegionController() = default;

LegionController::LegionController(SysfsBackend sysfs, IpcClient ipc)
    : sysfs_(std::move(sysfs)), ipc_(std::move(ipc)) {}

bool LegionController::should_use_ipc() const {
  if (env_nonempty("LLT_DIRECT_SYSFS")) {
    return false;
  }
  if (env_nonempty("LLT_SOCKET_PATH")) {
    return true;
  }
  return ipc_.is_daemon_reachable();
}

bool LegionController::using_daemon() const {
  return should_use_ipc() && ipc_.is_daemon_reachable();
}

SystemSnapshot LegionController::get_snapshot() const {
  return sysfs_.read_snapshot();
}

FanTelemetry LegionController::get_thermals() const {
  return sysfs_.read_thermals();
}

std::vector<PowerLimitAttribute> LegionController::get_power_limits() const {
  return sysfs_.read_power_limits();
}

std::expected<std::string, std::string> LegionController::get_status_json() const {
  if (should_use_ipc()) {
    const auto resp = ipc_.send_raw("STATUS");
    if (!resp) {
      if (env_nonempty("LLT_SOCKET_PATH")) {
        return std::unexpected(resp.error());
      }
    } else {
      if (const auto ok = check_ipc_ok(*resp); !ok) {
        return std::unexpected(ok.error());
      }
      if (const auto inner = extract_json_object_field(*resp, "snapshot")) {
        return *inner;
      }
      return *resp;
    }
  }
  return to_json(sysfs_.read_snapshot());
}

std::expected<std::string, std::string> LegionController::get_fans_json() const {
  if (should_use_ipc()) {
    const auto resp = ipc_.send_raw("FANS");
    if (!resp) {
      if (env_nonempty("LLT_SOCKET_PATH")) {
        return std::unexpected(resp.error());
      }
    } else {
      if (const auto ok = check_ipc_ok(*resp); !ok) {
        return std::unexpected(ok.error());
      }
      if (const auto inner = extract_json_object_field(*resp, "thermals")) {
        return *inner;
      }
      return *resp;
    }
  }
  return to_json(sysfs_.read_thermals());
}

std::expected<std::string, std::string> LegionController::get_power_limits_json() const {
  if (should_use_ipc()) {
    const auto resp = ipc_.send_raw("POWER");
    if (!resp) {
      if (env_nonempty("LLT_SOCKET_PATH")) {
        return std::unexpected(resp.error());
      }
    } else {
      if (const auto ok = check_ipc_ok(*resp); !ok) {
        return std::unexpected(ok.error());
      }
      if (const auto inner = extract_json_object_field(*resp, "power")) {
        return *inner;
      }
      return *resp;
    }
  }
  return to_json(sysfs_.read_power_limits());
}

std::expected<void, std::string> LegionController::send_ipc_mutation(std::string_view cmd) const {
  const auto resp = ipc_.send_raw(cmd);
  if (!resp) {
    return std::unexpected(resp.error());
  }
  return check_ipc_ok(*resp);
}

std::expected<void, std::string> LegionController::set_power_mode(PowerMode mode) const {
  if (should_use_ipc()) {
    return send_ipc_mutation(std::format("SET_MODE {}", to_string(mode)));
  }
  return sysfs_.set_power_mode(mode);
}

std::expected<void, std::string> LegionController::set_conservation_mode(bool enabled) const {
  if (should_use_ipc()) {
    return send_ipc_mutation(std::format("SET_CONSERVATION {}", enabled ? "on" : "off"));
  }
  return sysfs_.set_conservation_mode(enabled);
}

std::expected<void, std::string> LegionController::set_hybrid_mode(bool enabled) const {
  if (should_use_ipc()) {
    return send_ipc_mutation(std::format("SET_HYBRID_MODE {}", enabled ? "on" : "off"));
  }
  return sysfs_.set_hybrid_mode(enabled);
}

std::expected<void, std::string> LegionController::set_rapid_charge(bool enabled) const {
  if (should_use_ipc()) {
    return send_ipc_mutation(std::format("SET_RAPID_CHARGE {}", enabled ? "on" : "off"));
  }
  return sysfs_.set_rapid_charge(enabled);
}

std::expected<void, std::string> LegionController::set_charge_thresholds(int start_pct,
                                                                         int end_pct) const {
  if (should_use_ipc()) {
    return send_ipc_mutation(std::format("SET_CHARGE_THRESHOLD {} {}", start_pct, end_pct));
  }
  return sysfs_.set_charge_thresholds(start_pct, end_pct);
}

std::expected<void, std::string> LegionController::set_hardware_switch(HardwareSwitch sw,
                                                                       bool enabled) const {
  if (should_use_ipc()) {
    return send_ipc_mutation(
        std::format("SET_SWITCH {} {}", to_cli_name(sw), enabled ? "on" : "off"));
  }
  return sysfs_.set_hardware_switch(sw, enabled);
}

std::expected<void, std::string> LegionController::set_kbd_preset(KbdPreset preset) const {
  std::string_view label = "off";
  switch (preset) {
    case KbdPreset::Off:
      label = "off";
      break;
    case KbdPreset::Low:
      label = "low";
      break;
    case KbdPreset::High:
      label = "high";
      break;
  }
  if (should_use_ipc()) {
    return send_ipc_mutation(std::format("SET_KBD {}", label));
  }
  return sysfs_.set_kbd_preset(preset);
}

std::expected<void, std::string> LegionController::set_kbd_brightness(int value) const {
  if (should_use_ipc()) {
    return send_ipc_mutation(std::format("SET_KBD {}", value));
  }
  return sysfs_.set_kbd_brightness(value);
}

std::expected<void, std::string> LegionController::set_kbd_rgb_zones(
    const std::array<RgbColor, 4>& zones) const {
  if (should_use_ipc()) {
    return send_ipc_mutation(std::format("SET_KBD_RGB {:02x}{:02x}{:02x} {:02x}{:02x}{:02x} {:02x}{:02x}{:02x} {:02x}{:02x}{:02x}",
                                         zones[0].r, zones[0].g, zones[0].b,
                                         zones[1].r, zones[1].g, zones[1].b,
                                         zones[2].r, zones[2].g, zones[2].b,
                                         zones[3].r, zones[3].g, zones[3].b));
  }
  return sysfs_.set_kbd_rgb_zones(zones);
}

std::expected<void, std::string> LegionController::set_fan_curve(
    int fan_index, const std::vector<FanCurvePoint>& points) const {
  if (should_use_ipc()) {
    std::string encoded;
    for (std::size_t i = 0; i < points.size(); ++i) {
      if (i > 0) {
        encoded += ",";
      }
      encoded += std::format("{}:{}", points[i].temp_c, points[i].rpm_or_pct);
    }
    return send_ipc_mutation(std::format("SET_FAN_CURVE {} {}", fan_index, encoded));
  }
  return sysfs_.set_fan_curve(fan_index, points);
}

std::expected<void, std::string> LegionController::set_power_limit(std::string_view attr,
                                                                   int value) const {
  if (should_use_ipc()) {
    return send_ipc_mutation(std::format("SET_POWER_LIMIT {} {}", attr, value));
  }
  return sysfs_.set_power_limit(attr, value);
}

std::expected<void, std::string> LegionController::set_power_led(int value) const {
  if (should_use_ipc()) {
    return send_ipc_mutation(std::format("SET_POWER_LED {}", value));
  }
  return sysfs_.set_power_led(value);
}

std::expected<void, std::string> LegionController::set_automation(const AutomationConfig& cfg) const {
  auto profile = [](const AutomationProfile& p) {
    auto flag = [](std::optional<bool> v) { return !v ? "-" : *v ? "on" : "off"; };
    return std::format("{} {} {} {}", p.power_mode ? to_string(*p.power_mode) : "-",
                       p.kbd_brightness ? std::to_string(*p.kbd_brightness) : "-",
                       flag(p.overdrive), flag(p.conservation_mode));
  };
  // The daemon owns both the saved file and the live profiles. A direct
  // sysfs write cannot implement persistent, event-driven rules.
  return send_ipc_mutation(std::format("SET_AUTOMATION {} {} {} {}",
      cfg.enabled ? "on" : "off", cfg.poll_interval_ms, profile(cfg.on_ac), profile(cfg.on_battery)));
}

std::expected<void, std::string> LegionController::reload_daemon_config() const {
  if (should_use_ipc()) {
    return send_ipc_mutation("RELOAD_CONFIG");
  }
  return {};
}

}  // namespace llt
