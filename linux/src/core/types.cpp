#include "llt/types.hpp"

#include <algorithm>
#include <cctype>
#include <format>
#include <sstream>

namespace llt {

namespace {

std::string to_lower_ascii(std::string_view sv) {
  std::string out;
  out.reserve(sv.size());
  for (unsigned char ch : sv) {
    out.push_back(static_cast<char>(std::tolower(ch)));
  }
  return out;
}

std::string_view trim_view(std::string_view sv) noexcept {
  while (!sv.empty() && std::isspace(static_cast<unsigned char>(sv.front()))) {
    sv.remove_prefix(1);
  }
  while (!sv.empty() && std::isspace(static_cast<unsigned char>(sv.back()))) {
    sv.remove_suffix(1);
  }
  return sv;
}

std::string opt_bool_json(const std::optional<bool>& v) {
  if (!v.has_value()) {
    return "null";
  }
  return *v ? "true" : "false";
}

std::string opt_int_json(const std::optional<int>& v) {
  if (!v.has_value()) {
    return "null";
  }
  return std::to_string(*v);
}

std::string opt_str_json(const std::optional<std::string>& v) {
  if (!v.has_value()) {
    return "null";
  }
  return std::format("\"{}\"", json_escape(*v));
}

std::string opt_bool_human(const std::optional<bool>& v) {
  if (!v.has_value()) {
    return "unavailable";
  }
  return *v ? "on" : "off";
}

}  // namespace

std::string_view to_string(PowerMode mode) noexcept {
  switch (mode) {
    case PowerMode::Quiet:
      return "quiet";
    case PowerMode::Balanced:
      return "balanced";
    case PowerMode::Performance:
      return "performance";
    case PowerMode::Custom:
      return "custom";
    case PowerMode::Extreme:
      return "extreme";
    case PowerMode::Unknown:
      return "unknown";
  }
  return "unknown";
}

std::optional<PowerMode> parse_power_mode(std::string_view text) noexcept {
  const auto clean = to_lower_ascii(trim_view(text));
  if (clean == "quiet" || clean == "low-power" || clean == "power-saver") {
    return PowerMode::Quiet;
  }
  if (clean == "balanced" || clean == "balanced-performance") {
    return PowerMode::Balanced;
  }
  if (clean == "performance") {
    return PowerMode::Performance;
  }
  if (clean == "custom") {
    return PowerMode::Custom;
  }
  if (clean == "extreme" || clean == "max-power" || clean == "max_power") {
    return PowerMode::Extreme;
  }
  return std::nullopt;
}

std::string_view to_string(HardwareSwitch sw) noexcept {
  switch (sw) {
    case HardwareSwitch::FnLock:
      return "fn_lock";
    case HardwareSwitch::Touchpad:
      return "touchpad";
    case HardwareSwitch::CameraPower:
      return "camera_power";
    case HardwareSwitch::UsbCharging:
      return "usb_charging";
    case HardwareSwitch::Overdrive:
      return "overdrive";
  }
  return "unknown";
}

std::string_view to_cli_name(HardwareSwitch sw) noexcept {
  switch (sw) {
    case HardwareSwitch::FnLock:
      return "fn-lock";
    case HardwareSwitch::Touchpad:
      return "touchpad";
    case HardwareSwitch::CameraPower:
      return "camera";
    case HardwareSwitch::UsbCharging:
      return "usb-charging";
    case HardwareSwitch::Overdrive:
      return "overdrive";
  }
  return "unknown";
}

std::optional<HardwareSwitch> parse_hardware_switch(std::string_view text) noexcept {
  const auto clean = to_lower_ascii(trim_view(text));
  if (clean == "fn-lock" || clean == "fn_lock") {
    return HardwareSwitch::FnLock;
  }
  if (clean == "touchpad") {
    return HardwareSwitch::Touchpad;
  }
  if (clean == "camera" || clean == "camera-power" || clean == "camera_power") {
    return HardwareSwitch::CameraPower;
  }
  if (clean == "usb-charging" || clean == "usb_charging") {
    return HardwareSwitch::UsbCharging;
  }
  if (clean == "overdrive") {
    return HardwareSwitch::Overdrive;
  }
  return std::nullopt;
}

std::optional<bool> parse_on_off(std::string_view text) noexcept {
  const auto clean = to_lower_ascii(trim_view(text));
  if (clean == "on" || clean == "1" || clean == "true" || clean == "enable" || clean == "enabled") {
    return true;
  }
  if (clean == "off" || clean == "0" || clean == "false" || clean == "disable" || clean == "disabled") {
    return false;
  }
  return std::nullopt;
}

bool is_valid_power_limit_attr_name(std::string_view name) noexcept {
  if (name.empty() || name.size() > 64) {
    return false;
  }
  for (unsigned char ch : name) {
    const bool ok = (ch >= 'a' && ch <= 'z') || (ch >= '0' && ch <= '9') || ch == '_';
    if (!ok) {
      return false;
    }
  }
  return name == "ppt_pl1_spl" || name == "ppt_pl2_sppt" || name == "ppt_fppt" ||
         name.starts_with("ppt_") || name.starts_with("cpu_") || name.starts_with("gpu_");
}

std::string json_escape(std::string_view input) {
  std::string out;
  out.reserve(input.size() + 8);
  for (unsigned char ch : input) {
    switch (ch) {
      case '"':
        out += "\\\"";
        break;
      case '\\':
        out += "\\\\";
        break;
      case '\b':
        out += "\\b";
        break;
      case '\f':
        out += "\\f";
        break;
      case '\n':
        out += "\\n";
        break;
      case '\r':
        out += "\\r";
        break;
      case '\t':
        out += "\\t";
        break;
      default:
        if (ch < 0x20) {
          out += std::format("\\u{:04x}", static_cast<unsigned int>(ch));
        } else {
          out.push_back(static_cast<char>(ch));
        }
        break;
    }
  }
  return out;
}

namespace {

void append_curve_json(std::string& out, const std::vector<FanCurvePoint>& curve) {
  out += "[";
  for (std::size_t i = 0; i < curve.size(); ++i) {
    if (i > 0) {
      out += ",";
    }
    out += std::format("{{\"temp_c\":{},\"value\":{}}}", curve[i].temp_c, curve[i].rpm_or_pct);
  }
  out += "]";
}

void append_thermals_fields(std::string& out, const FanTelemetry& thermals) {
  out += "\"temps\":[";
  for (std::size_t i = 0; i < thermals.temps.size(); ++i) {
    if (i > 0) {
      out += ",";
    }
    const auto& t = thermals.temps[i];
    out += std::format("{{\"hwmon\":\"{}\",\"label\":\"{}\",\"celsius\":{:.1f}}}",
                       json_escape(t.hwmon_name), json_escape(t.label), t.celsius);
  }
  out += "],\"fans\":[";
  for (std::size_t i = 0; i < thermals.fans.size(); ++i) {
    if (i > 0) {
      out += ",";
    }
    const auto& f = thermals.fans[i];
    out += std::format(
        "{{\"hwmon\":\"{}\",\"label\":\"{}\",\"rpm\":{},\"min_rpm\":{},\"max_rpm\":{},\"target_rpm\":{}}}",
        json_escape(f.hwmon_name), json_escape(f.label), f.rpm,
        opt_int_json(f.min_rpm), opt_int_json(f.max_rpm), opt_int_json(f.target_rpm));
  }
  out += std::format("],\"supports_custom_curve\":{},\"fan1_curve\":",
                     thermals.supports_custom_curve ? "true" : "false");
  append_curve_json(out, thermals.fan1_curve);
  out += ",\"fan2_curve\":";
  append_curve_json(out, thermals.fan2_curve);
}

void append_power_limits_array(std::string& out, const std::vector<PowerLimitAttribute>& limits) {
  out += "[";
  for (std::size_t i = 0; i < limits.size(); ++i) {
    if (i > 0) {
      out += ",";
    }
    const auto& l = limits[i];
    out += std::format(
        "{{\"name\":\"{}\",\"display_name\":\"{}\",\"source\":\"{}\","
        "\"current_value\":{},\"default_value\":{},\"min_value\":{},\"max_value\":{},\"scalar_increment\":{}}}",
        json_escape(l.name),
        json_escape(l.display_name),
        json_escape(l.source),
        l.current_value,
        l.default_value,
        l.min_value,
        l.max_value,
        l.scalar_increment);
  }
  out += "]";
}

}  // namespace

std::string to_json(const FanTelemetry& thermals) {
  std::string out = "{";
  append_thermals_fields(out, thermals);
  out += "}";
  return out;
}

std::string to_json(const std::vector<PowerLimitAttribute>& limits) {
  std::string out = "{\"power_limits\":";
  append_power_limits_array(out, limits);
  out += "}";
  return out;
}

std::string to_json(const SystemSnapshot& snapshot) {
  std::string out = "{";
  out += std::format("\"power_mode\":\"{}\",\"power_mode_source\":\"{}\",\"available_power_modes\":[",
                     json_escape(to_string(snapshot.power_mode)),
                     json_escape(snapshot.power_mode_source));
  for (std::size_t i = 0; i < snapshot.available_power_modes.size(); ++i) {
    if (i > 0) {
      out += ",";
    }
    out += std::format("\"{}\"", json_escape(snapshot.available_power_modes[i]));
  }
  out += "],";

  const auto& b = snapshot.battery;
  out += "\"battery\":{";
  out += std::format("\"present\":{},\"name\":\"{}\",\"status\":\"{}\",\"capacity_pct\":{},",
                     b.present ? "true" : "false",
                     json_escape(b.name),
                     json_escape(b.status),
                     b.capacity_pct);
  out += std::format("\"power_watts\":{:.2f},\"voltage_volts\":{:.2f},",
                     b.power_watts, b.voltage_volts);
  if (b.has_temp) {
    out += std::format("\"temp_celsius\":{:.1f},", b.temp_celsius);
  } else {
    out += "\"temp_celsius\":null,";
  }
  out += std::format("\"cycle_count\":{},\"health_pct\":{:.1f},",
                     b.cycle_count, b.health_pct);
  out += std::format("\"conservation_mode\":{},\"rapid_charge\":{},\"ac_online\":{},",
                     opt_bool_json(b.conservation_mode),
                     opt_bool_json(b.rapid_charge),
                     opt_bool_json(b.ac_online));
  out += std::format("\"charge_type\":{},\"available_charge_types\":[",
                     opt_str_json(b.charge_type));
  for (std::size_t i = 0; i < b.available_charge_types.size(); ++i) {
    if (i > 0) {
      out += ",";
    }
    out += std::format("\"{}\"", json_escape(b.available_charge_types[i]));
  }
  out += std::format("],\"charge_start_threshold\":{},\"charge_end_threshold\":{}",
                     opt_int_json(b.charge_start_threshold),
                     opt_int_json(b.charge_end_threshold));
  out += "},";

  const auto& s = snapshot.switches;
  out += "\"switches\":{";
  out += std::format("\"fn_lock\":{},\"touchpad\":{},\"camera_power\":{},\"usb_charging\":{},\"overdrive\":{}",
                     opt_bool_json(s.fn_lock),
                     opt_bool_json(s.touchpad),
                     opt_bool_json(s.camera_power),
                     opt_bool_json(s.usb_charging),
                     opt_bool_json(s.overdrive));
  out += "},";

  const auto& g = snapshot.gpu;
  out += "\"gpu\":{";
  out += std::format("\"hybrid_mode\":{},\"gsync_enabled\":{},\"mode_summary\":\"{}\",\"devices\":[",
                     opt_bool_json(g.hybrid_mode),
                     opt_bool_json(g.gsync_enabled),
                     json_escape(g.mode_summary));
  for (std::size_t i = 0; i < g.devices.size(); ++i) {
    if (i > 0) {
      out += ",";
    }
    const auto& d = g.devices[i];
    out += std::format(
        "{{\"slot\":\"{}\",\"vendor_id\":\"{}\",\"vendor_name\":\"{}\",\"device_id\":\"{}\",\"drm_card\":\"{}\",\"runtime_status\":\"{}\",\"power_state\":\"{}\",\"driver_model\":\"{}\"}}",
        json_escape(d.slot),
        json_escape(d.vendor_id),
        json_escape(d.vendor_name),
        json_escape(d.device_id),
        json_escape(d.drm_card),
        json_escape(d.runtime_status),
        json_escape(d.power_state),
        json_escape(d.driver_model));
  }
  out += "],\"blockers\":[";
  for (std::size_t i = 0; i < g.blockers.size(); ++i) {
    if (i > 0) {
      out += ",";
    }
    const auto& blk = g.blockers[i];
    out += std::format("{{\"pid\":{},\"name\":\"{}\",\"device\":\"{}\"}}",
                       blk.pid, json_escape(blk.name), json_escape(blk.device));
  }
  out += "]},";

  const auto& k = snapshot.keyboard;
  out += "\"keyboard\":{";
  out += std::format(
      "\"available\":{},\"device_name\":\"{}\",\"brightness\":{},\"max_brightness\":{},\"supports_rgb_zones\":{},\"zones\":[",
      k.available ? "true" : "false",
      json_escape(k.device_name),
      k.brightness,
      k.max_brightness,
      k.supports_rgb_zones ? "true" : "false");
  for (std::size_t i = 0; i < k.zones.size(); ++i) {
    if (i > 0) {
      out += ",";
    }
    out += std::format("\"{:02x}{:02x}{:02x}\"", k.zones[i].r, k.zones[i].g, k.zones[i].b);
  }
  out += "]},";

  const auto& p = snapshot.power_led;
  out += std::format("\"power_led\":{{\"available\":{},\"device_name\":\"{}\",\"brightness\":{},\"max_brightness\":{}}},",
                     p.available ? "true" : "false",
                     json_escape(p.device_name),
                     p.brightness,
                     p.max_brightness);

  out += "\"thermals\":{";
  append_thermals_fields(out, snapshot.thermals);
  out += "},\"power_limits\":";
  append_power_limits_array(out, snapshot.power_limits);
  out += "}";
  return out;
}

std::string format_status_human(const SystemSnapshot& snapshot) {
  std::ostringstream os;
  os << "Lenovo Legion Toolkit (Linux C++26)\n";
  os << std::format("Power Mode    : {} (source: {})\n",
                    to_string(snapshot.power_mode),
                    snapshot.power_mode_source);

  const auto& b = snapshot.battery;
  os << "Battery       : ";
  if (!b.present) {
    os << "not present\n";
  } else {
    os << std::format("{} | {}% | {:.2f} W | {:.2f} V",
                      b.status, b.capacity_pct, b.power_watts, b.voltage_volts);
    if (b.has_temp) {
      os << std::format(" | {:.1f} C", b.temp_celsius);
    }
    if (b.cycle_count >= 0) {
      os << std::format(" | {} cycles", b.cycle_count);
    }
    if (b.health_pct >= 0.0) {
      os << std::format(" | health {:.1f}%", b.health_pct);
    }
    os << "\n";
  }
  os << std::format("AC Online     : {}\n", opt_bool_human(b.ac_online));
  os << std::format("Conservation  : {}\n", opt_bool_human(b.conservation_mode));
  os << std::format("Rapid Charge  : {}\n", opt_bool_human(b.rapid_charge));
  if (b.charge_type.has_value()) {
    os << std::format("Charge Type   : {}\n", *b.charge_type);
  }
  if (b.charge_start_threshold.has_value() || b.charge_end_threshold.has_value()) {
    os << std::format("Thresholds    : start={} end={}\n",
                      b.charge_start_threshold.has_value() ? std::to_string(*b.charge_start_threshold) + "%" : "N/A",
                      b.charge_end_threshold.has_value() ? std::to_string(*b.charge_end_threshold) + "%" : "N/A");
  }

  const auto& s = snapshot.switches;
  os << std::format("Fn Lock       : {}\n", opt_bool_human(s.fn_lock));
  os << std::format("Touchpad      : {}\n", opt_bool_human(s.touchpad));
  os << std::format("Camera Power  : {}\n", opt_bool_human(s.camera_power));
  os << std::format("USB Charging  : {}\n", opt_bool_human(s.usb_charging));
  os << std::format("Overdrive     : {}\n", opt_bool_human(s.overdrive));

  os << std::format("GPU Mode      : {}\n", snapshot.gpu.mode_summary);
  for (const auto& d : snapshot.gpu.devices) {
    os << std::format("  - {} {} [{}] ({}) power={} ({})\n",
                      d.slot,
                      d.vendor_name,
                      d.device_id,
                      d.drm_card.empty() ? "pci" : d.drm_card,
                      d.runtime_status,
                      d.power_state);
  }
  if (!snapshot.gpu.blockers.empty()) {
    os << "GPU Blockers  :\n";
    for (const auto& blk : snapshot.gpu.blockers) {
      os << std::format("  - {} (pid {}) -> {}\n", blk.name, blk.pid, blk.device);
    }
  }

  const auto& k = snapshot.keyboard;
  if (k.available) {
    os << std::format("Kbd Backlight : {}/{} ({})\n",
                      k.brightness, k.max_brightness, k.device_name);
    if (k.supports_rgb_zones) {
      os << std::format("Kbd 4-Zone RGB: #{:02x}{:02x}{:02x} #{:02x}{:02x}{:02x} #{:02x}{:02x}{:02x} #{:02x}{:02x}{:02x}\n",
                        k.zones[0].r, k.zones[0].g, k.zones[0].b,
                        k.zones[1].r, k.zones[1].g, k.zones[1].b,
                        k.zones[2].r, k.zones[2].g, k.zones[2].b,
                        k.zones[3].r, k.zones[3].g, k.zones[3].b);
    }
  } else {
    os << "Kbd Backlight : unavailable\n";
  }

  if (snapshot.power_led.available) {
    os << std::format("Power LED     : {}/{} ({})\n",
                      snapshot.power_led.brightness,
                      snapshot.power_led.max_brightness,
                      snapshot.power_led.device_name);
  }

  os << format_fans_human(snapshot.thermals);
  if (!snapshot.power_limits.empty()) {
    os << format_power_limits_human(snapshot.power_limits);
  }
  return os.str();
}

std::string format_fans_human(const FanTelemetry& thermals) {
  std::ostringstream os;
  os << "Temperatures  :\n";
  if (thermals.temps.empty()) {
    os << "  (none detected)\n";
  } else {
    for (const auto& t : thermals.temps) {
      os << std::format("  - {} [{}]: {:.1f} C\n", t.label, t.hwmon_name, t.celsius);
    }
  }
  os << "Fans          :\n";
  if (thermals.fans.empty()) {
    os << "  (none detected)\n";
  } else {
    for (const auto& f : thermals.fans) {
      os << std::format("  - {} [{}]: {} RPM", f.label, f.hwmon_name, f.rpm);
      if (f.min_rpm.has_value() || f.max_rpm.has_value() || f.target_rpm.has_value()) {
        os << std::format(" (min={}, max={}, target={})",
                          f.min_rpm.has_value() ? std::to_string(*f.min_rpm) : "-",
                          f.max_rpm.has_value() ? std::to_string(*f.max_rpm) : "-",
                          f.target_rpm.has_value() ? std::to_string(*f.target_rpm) : "-");
      }
      os << "\n";
    }
  }
  if (thermals.supports_custom_curve) {
    os << "Custom Curve  : supported\n";
  }
  return os.str();
}

std::string format_power_limits_human(const std::vector<PowerLimitAttribute>& limits) {
  std::ostringstream os;
  os << "Power Limits  :\n";
  if (limits.empty()) {
    os << "  (none detected)\n";
    return os.str();
  }
  for (const auto& l : limits) {
    os << std::format("  - {} [{}]: {} (min={}, max={}, default={}, step={}) — {}\n",
                      l.name, l.source, l.current_value, l.min_value, l.max_value,
                      l.default_value, l.scalar_increment, l.display_name);
  }
  return os.str();
}

}  // namespace llt
