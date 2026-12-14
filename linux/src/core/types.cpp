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
    out += std::format("{{\"hwmon\":\"{}\",\"label\":\"{}\",\"rpm\":{}}}",
                       json_escape(f.hwmon_name), json_escape(f.label), f.rpm);
  }
  out += std::format("],\"supports_custom_curve\":{},\"fan1_curve\":",
                     thermals.supports_custom_curve ? "true" : "false");
  append_curve_json(out, thermals.fan1_curve);
  out += ",\"fan2_curve\":";
  append_curve_json(out, thermals.fan2_curve);
}

}  // namespace

std::string to_json(const FanTelemetry& thermals) {
  std::string out = "{";
  append_thermals_fields(out, thermals);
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
  out += std::format("\"conservation_mode\":{},\"rapid_charge\":{},\"ac_online\":{}",
                     opt_bool_json(b.conservation_mode),
                     opt_bool_json(b.rapid_charge),
                     opt_bool_json(b.ac_online));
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
        "{{\"slot\":\"{}\",\"vendor_id\":\"{}\",\"vendor_name\":\"{}\",\"device_id\":\"{}\",\"drm_card\":\"{}\",\"runtime_status\":\"{}\",\"driver_model\":\"{}\"}}",
        json_escape(d.slot),
        json_escape(d.vendor_id),
        json_escape(d.vendor_name),
        json_escape(d.device_id),
        json_escape(d.drm_card),
        json_escape(d.runtime_status),
        json_escape(d.driver_model));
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

  out += "\"thermals\":{";
  append_thermals_fields(out, snapshot.thermals);
  out += "}}";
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

  const auto& s = snapshot.switches;
  os << std::format("Fn Lock       : {}\n", opt_bool_human(s.fn_lock));
  os << std::format("Touchpad      : {}\n", opt_bool_human(s.touchpad));
  os << std::format("Camera Power  : {}\n", opt_bool_human(s.camera_power));
  os << std::format("USB Charging  : {}\n", opt_bool_human(s.usb_charging));
  os << std::format("Overdrive     : {}\n", opt_bool_human(s.overdrive));

  os << std::format("GPU Mode      : {}\n", snapshot.gpu.mode_summary);
  for (const auto& d : snapshot.gpu.devices) {
    os << std::format("  - {} {} [{}] ({}) power={}\n",
                      d.slot,
                      d.vendor_name,
                      d.device_id,
                      d.drm_card.empty() ? "pci" : d.drm_card,
                      d.runtime_status);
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

  os << format_fans_human(snapshot.thermals);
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
      os << std::format("  - {} [{}]: {} RPM\n", f.label, f.hwmon_name, f.rpm);
    }
  }
  if (thermals.supports_custom_curve) {
    os << "Custom Curve  : supported\n";
  }
  return os.str();
}

}  // namespace llt
