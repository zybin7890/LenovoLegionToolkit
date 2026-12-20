#include "llt/config.hpp"

#include <algorithm>
#include <cctype>
#include <charconv>
#include <cstdlib>
#include <format>
#include <fstream>
#include <sstream>

namespace fs = std::filesystem;

namespace llt {

namespace {

std::string trim_copy(std::string_view sv) {
  while (!sv.empty() && std::isspace(static_cast<unsigned char>(sv.front()))) {
    sv.remove_prefix(1);
  }
  while (!sv.empty() && std::isspace(static_cast<unsigned char>(sv.back()))) {
    sv.remove_suffix(1);
  }
  return std::string(sv);
}

std::string to_lower_copy(std::string_view sv) {
  std::string out;
  out.reserve(sv.size());
  for (unsigned char ch : sv) {
    out.push_back(static_cast<char>(std::tolower(ch)));
  }
  return out;
}

std::optional<int> parse_kbd_setting(std::string_view val) {
  const auto lower = to_lower_copy(trim_copy(val));
  if (lower == "off") {
    return 0;
  }
  if (lower == "low") {
    return 1;
  }
  if (lower == "high") {
    return 255;
  }
  int num = 0;
  const auto [ptr, ec] = std::from_chars(lower.data(), lower.data() + lower.size(), num);
  if (ec == std::errc{} && ptr == lower.data() + lower.size() && num >= 0 && num <= 255) {
    return num;
  }
  return std::nullopt;
}

std::optional<std::array<RgbColor, 4>> parse_rgb_zones(std::string_view val) {
  std::array<RgbColor, 4> zones{};
  int idx = 0;
  std::size_t pos = 0;
  while (pos <= val.size() && idx < 4) {
    const auto sep = val.find_first_of(", ", pos);
    auto tok = trim_copy(sep == std::string_view::npos ? val.substr(pos) : val.substr(pos, sep - pos));
    if (tok.empty()) {
      if (sep == std::string_view::npos) break;
      pos = sep + 1;
      continue;
    }
    if (tok.front() == '#') tok.erase(0, 1);
    if (tok.size() != 6) return std::nullopt;
    unsigned int packed = 0;
    const auto [ptr, ec] = std::from_chars(tok.data(), tok.data() + tok.size(), packed, 16);
    if (ec != std::errc{} || ptr != tok.data() + tok.size()) return std::nullopt;
    zones[idx++] = RgbColor{
        static_cast<std::uint8_t>((packed >> 16) & 0xff),
        static_cast<std::uint8_t>((packed >> 8) & 0xff),
        static_cast<std::uint8_t>(packed & 0xff),
    };
    if (sep == std::string_view::npos) break;
    pos = sep + 1;
  }
  if (idx != 4) return std::nullopt;
  return zones;
}

std::string format_rgb_zones(const std::array<RgbColor, 4>& z) {
  return std::format("{:02x}{:02x}{:02x},{:02x}{:02x}{:02x},{:02x}{:02x}{:02x},{:02x}{:02x}{:02x}",
                     z[0].r, z[0].g, z[0].b, z[1].r, z[1].g, z[1].b,
                     z[2].r, z[2].g, z[2].b, z[3].r, z[3].g, z[3].b);
}

std::optional<int> parse_ranged_int(std::string_view val, int lo, int hi) {
  const auto clean = trim_copy(val);
  int num = 0;
  const auto [ptr, ec] = std::from_chars(clean.data(), clean.data() + clean.size(), num);
  if (ec == std::errc{} && ptr == clean.data() + clean.size() && num >= lo && num <= hi) return num;
  return std::nullopt;
}

void apply_profile_kv(AutomationProfile& prof, std::string_view key, std::string_view val) {
  if (key == "power_mode") {
    if (const auto m = parse_power_mode(val)) prof.power_mode = *m;
  } else if (key == "kbd_brightness") {
    if (const auto k = parse_kbd_setting(val)) prof.kbd_brightness = *k;
  } else if (key == "overdrive") {
    if (const auto b = parse_on_off(val)) prof.overdrive = *b;
  } else if (key == "conservation_mode") {
    if (const auto b = parse_on_off(val)) prof.conservation_mode = *b;
  } else if (key == "rapid_charge") {
    if (const auto b = parse_on_off(val)) prof.rapid_charge = *b;
  } else if (key == "overnight_charge") {
    if (const auto b = parse_on_off(val)) prof.overnight_charge = *b;
  } else if (key == "fn_lock") {
    if (const auto b = parse_on_off(val)) prof.fn_lock = *b;
  } else if (key == "touchpad") {
    if (const auto b = parse_on_off(val)) prof.touchpad = *b;
  } else if (key == "camera_power") {
    if (const auto b = parse_on_off(val)) prof.camera_power = *b;
  } else if (key == "usb_charging") {
    if (const auto b = parse_on_off(val)) prof.usb_charging = *b;
  } else if (key == "power_led") {
    if (const auto b = parse_on_off(val)) prof.power_led = *b;
  } else if (key == "fan_max_speed") {
    if (const auto b = parse_on_off(val)) prof.fan_max_speed = *b;
  } else if (key == "kbd_rgb_zones") {
    if (const auto z = parse_rgb_zones(val)) prof.kbd_rgb_zones = *z;
  } else if (key == "gpu_hybrid_mode") {
    if (const auto b = parse_on_off(val)) prof.gpu_hybrid_mode = *b;
  } else if (key == "gpu_kill_apps") {
    if (const auto b = parse_on_off(val)) prof.gpu_kill_apps = *b;
  } else if (key == "display_refresh_hz") {
    if (const auto hz = parse_ranged_int(val, 24, 1000)) prof.display_refresh_hz = *hz;
  } else if (key == "display_resolution") {
    if (!val.empty()) prof.display_resolution = std::string(val);
  } else if (key == "display_hdr") {
    if (const auto b = parse_on_off(val)) prof.display_hdr = *b;
  } else if (key == "display_turn_off") {
    if (const auto b = parse_on_off(val)) prof.display_turn_off = *b;
  } else if (key == "display_brightness") {
    if (const auto br = parse_ranged_int(val, 1, 100)) prof.display_brightness = *br;
  } else if (key == "audio_mute") {
    if (const auto b = parse_on_off(val)) prof.audio_mute = *b;
  } else if (key == "audio_volume") {
    if (const auto vol = parse_ranged_int(val, 0, 100)) prof.audio_volume = *vol;
  } else if (key == "mic_mute") {
    if (const auto b = parse_on_off(val)) prof.mic_mute = *b;
  } else if (key == "wifi") {
    if (const auto b = parse_on_off(val)) prof.wifi = *b;
  } else if (key == "airplane_mode") {
    if (const auto b = parse_on_off(val)) prof.airplane_mode = *b;
  } else if (key == "macro_id") {
    if (!val.empty()) prof.macro_id = std::string(val);
  } else if (key == "notification_text") {
    if (!val.empty()) prof.notification_text = std::string(val);
  } else if (key == "script_path") {
    if (!val.empty()) prof.script_path = std::string(val);
  } else if (key == "script_args") {
    prof.script_args = std::string(val);
  }
}

void write_profile_ini(std::ostringstream& os, std::string_view section, const AutomationProfile& p) {
  auto wb = [&](std::string_view k, const std::optional<bool>& v) {
    if (v) os << k << " = " << (*v ? "on" : "off") << "\n";
  };
  os << "[" << section << "]\n";
  if (p.power_mode) os << "power_mode = " << to_string(*p.power_mode) << "\n";
  if (p.kbd_brightness) os << "kbd_brightness = " << *p.kbd_brightness << "\n";
  wb("overdrive", p.overdrive);
  wb("conservation_mode", p.conservation_mode);
  wb("rapid_charge", p.rapid_charge);
  wb("overnight_charge", p.overnight_charge);
  wb("fn_lock", p.fn_lock);
  wb("touchpad", p.touchpad);
  wb("camera_power", p.camera_power);
  wb("usb_charging", p.usb_charging);
  wb("power_led", p.power_led);
  wb("fan_max_speed", p.fan_max_speed);
  if (p.kbd_rgb_zones) os << "kbd_rgb_zones = " << format_rgb_zones(*p.kbd_rgb_zones) << "\n";
  wb("gpu_hybrid_mode", p.gpu_hybrid_mode);
  wb("gpu_kill_apps", p.gpu_kill_apps);
  if (p.display_refresh_hz) os << "display_refresh_hz = " << *p.display_refresh_hz << "\n";
  if (p.display_resolution) os << "display_resolution = " << *p.display_resolution << "\n";
  wb("display_hdr", p.display_hdr);
  wb("display_turn_off", p.display_turn_off);
  if (p.display_brightness) os << "display_brightness = " << *p.display_brightness << "\n";
  wb("audio_mute", p.audio_mute);
  if (p.audio_volume) os << "audio_volume = " << *p.audio_volume << "\n";
  wb("mic_mute", p.mic_mute);
  wb("wifi", p.wifi);
  wb("airplane_mode", p.airplane_mode);
  if (p.macro_id) os << "macro_id = " << *p.macro_id << "\n";
  if (p.notification_text) os << "notification_text = " << *p.notification_text << "\n";
  if (p.script_path) os << "script_path = " << *p.script_path << "\n";
  if (p.script_args) os << "script_args = " << *p.script_args << "\n";
  os << "\n";
}

void merge_profile(AutomationProfile& dst, const AutomationProfile& src) {
  auto take = [](auto& d, const auto& s) {
    if (s.has_value()) d = s;
  };
  take(dst.power_mode, src.power_mode);
  take(dst.kbd_brightness, src.kbd_brightness);
  take(dst.overdrive, src.overdrive);
  take(dst.conservation_mode, src.conservation_mode);
  take(dst.rapid_charge, src.rapid_charge);
  take(dst.overnight_charge, src.overnight_charge);
  take(dst.fn_lock, src.fn_lock);
  take(dst.touchpad, src.touchpad);
  take(dst.camera_power, src.camera_power);
  take(dst.usb_charging, src.usb_charging);
  take(dst.power_led, src.power_led);
  take(dst.fan_max_speed, src.fan_max_speed);
  take(dst.kbd_rgb_zones, src.kbd_rgb_zones);
  take(dst.gpu_hybrid_mode, src.gpu_hybrid_mode);
  take(dst.gpu_kill_apps, src.gpu_kill_apps);
  take(dst.display_refresh_hz, src.display_refresh_hz);
  take(dst.display_resolution, src.display_resolution);
  take(dst.display_hdr, src.display_hdr);
  take(dst.display_turn_off, src.display_turn_off);
  take(dst.display_brightness, src.display_brightness);
  take(dst.audio_mute, src.audio_mute);
  take(dst.audio_volume, src.audio_volume);
  take(dst.mic_mute, src.mic_mute);
  take(dst.wifi, src.wifi);
  take(dst.airplane_mode, src.airplane_mode);
  take(dst.macro_id, src.macro_id);
  take(dst.notification_text, src.notification_text);
  take(dst.script_path, src.script_path);
  take(dst.script_args, src.script_args);
}

std::string escape_ini_field(std::string_view sv) {
  std::string out;
  out.reserve(sv.size());
  for (char c : sv) {
    if (c == '\\') out += "\\\\";
    else if (c == '|') out += "\\p";
    else if (c == '\n') out += "\\n";
    else if (c == '\r') out += "\\r";
    else out.push_back(c);
  }
  return out;
}

std::string unescape_ini_field(std::string_view sv) {
  std::string out;
  out.reserve(sv.size());
  for (std::size_t i = 0; i < sv.size(); ++i) {
    if (sv[i] == '\\' && i + 1 < sv.size()) {
      const char n = sv[++i];
      if (n == 'p') out.push_back('|');
      else if (n == 'n') out.push_back('\n');
      else if (n == 'r') out.push_back('\r');
      else out.push_back(n);
    } else {
      out.push_back(sv[i]);
    }
  }
  return out;
}

std::vector<std::string> split_escaped_pipes(std::string_view sv) {
  std::vector<std::string> parts;
  std::string cur;
  for (std::size_t i = 0; i < sv.size(); ++i) {
    if (sv[i] == '\\' && i + 1 < sv.size()) {
      cur.push_back(sv[i]);
      cur.push_back(sv[++i]);
    } else if (sv[i] == '|') {
      parts.push_back(unescape_ini_field(cur));
      cur.clear();
    } else {
      cur.push_back(sv[i]);
    }
  }
  parts.push_back(unescape_ini_field(cur));
  return parts;
}

}  // namespace

fs::path system_config_path() {
  if (const char* override_sys = std::getenv("LLT_SYSTEM_CONFIG");
      override_sys != nullptr && *override_sys != '\0') {
    return fs::path(override_sys);
  }
  return "/etc/lenovo-legion-toolkit/config.ini";
}

fs::path automation_config_path() {
  return system_config_path().parent_path() / "automation.ini";
}

fs::path automation_rules_path() {
  if (const char* override_rules = std::getenv("LLT_RULES_PATH");
      override_rules != nullptr && *override_rules != '\0') {
    return fs::path(override_rules);
  }
  return user_config_path().parent_path() / "rules.ini";
}

fs::path user_config_path() {
  if (const char* override_usr = std::getenv("LLT_CONFIG_PATH");
      override_usr != nullptr && *override_usr != '\0') {
    return fs::path(override_usr);
  }
  const char* xdg = std::getenv("XDG_CONFIG_HOME");
  if (xdg != nullptr && *xdg != '\0') {
    return fs::path(xdg) / "lenovo-legion-toolkit/config.ini";
  }
  const char* home = std::getenv("HOME");
  if (home != nullptr && *home != '\0') {
    return fs::path(home) / ".config/lenovo-legion-toolkit/config.ini";
  }
  return "/tmp/lenovo-legion-toolkit-config.ini";
}

std::vector<fs::path> config_search_paths() {
  return {system_config_path(), user_config_path()};
}

std::expected<AutomationConfig, std::string> parse_automation_ini(std::string_view content,
                                                                  std::string source_label) {
  AutomationConfig cfg;
  cfg.loaded_from = std::move(source_label);

  std::istringstream iss{std::string(content)};
  std::string line;
  std::string current_section;
  while (std::getline(iss, line)) {
    std::string clean = trim_copy(line);
    if (clean.empty() || clean.front() == '#' || clean.front() == ';') {
      continue;
    }
    const auto eq_preview = clean.find('=');
    const std::string key_preview = eq_preview == std::string::npos
                                        ? std::string{}
                                        : to_lower_copy(trim_copy(std::string_view(clean).substr(0, eq_preview)));
    if (key_preview != "kbd_rgb_zones" && key_preview != "notification_text" &&
        key_preview != "script_args") {
      const auto comment_pos = clean.find_first_of("#;");
      if (comment_pos != std::string::npos) {
        clean = trim_copy(std::string_view(clean).substr(0, comment_pos));
      }
    }
    if (clean.empty()) {
      continue;
    }
    if (clean.front() == '[' && clean.back() == ']' && clean.size() >= 2) {
      current_section = to_lower_copy(trim_copy(std::string_view(clean).substr(1, clean.size() - 2)));
      continue;
    }
    const auto eq = clean.find('=');
    if (eq == std::string::npos) {
      continue;
    }
    const std::string key = to_lower_copy(trim_copy(std::string_view(clean).substr(0, eq)));
    const std::string val = trim_copy(std::string_view(clean).substr(eq + 1));
    if (current_section == "automation" || current_section.empty()) {
      if (key == "enabled") {
        if (const auto b = parse_on_off(val)) {
          cfg.enabled = *b;
        }
      } else if (key == "poll_interval_ms") {
        int ms = 0;
        const auto [ptr, ec] = std::from_chars(val.data(), val.data() + val.size(), ms);
        if (ec == std::errc{} && ptr == val.data() + val.size()) {
          cfg.poll_interval_ms = std::clamp(ms, 250, 60000);
        }
      }
    } else if (current_section == "on_ac") {
      apply_profile_kv(cfg.on_ac, key, val);
    } else if (current_section == "on_battery") {
      apply_profile_kv(cfg.on_battery, key, val);
    }
  }
  return cfg;
}

AutomationConfig load_automation_config() {
  // A complete, daemon-managed profile takes precedence. Empty fields must
  // explicitly disable old actions instead of merging settings from another UID.
  const auto managed = automation_config_path();
  if (std::ifstream in{managed}; in) {
    std::ostringstream content;
    content << in.rdbuf();
    if (auto cfg = parse_automation_ini(content.str(), managed.string())) return *cfg;
  }
  AutomationConfig merged;
  std::error_code ec;
  for (const auto& path : config_search_paths()) {
    if (!fs::exists(path, ec)) {
      continue;
    }
    std::ifstream ifs(path);
    if (!ifs.is_open()) {
      continue;
    }
    std::ostringstream ss;
    ss << ifs.rdbuf();
    if (const auto parsed = parse_automation_ini(ss.str(), path.string())) {
      merged.enabled = parsed->enabled;
      merged.poll_interval_ms = parsed->poll_interval_ms;
      merge_profile(merged.on_ac, parsed->on_ac);
      merge_profile(merged.on_battery, parsed->on_battery);
      merged.loaded_from = path.string();
    }
  }
  return merged;
}

std::string serialize_automation_ini(const AutomationConfig& cfg) {
  std::ostringstream os;
  os << "# Lenovo Legion Toolkit automation rules\n";
  os << "[automation]\n";
  os << "enabled = " << (cfg.enabled ? "true" : "false") << "\n";
  os << "poll_interval_ms = " << cfg.poll_interval_ms << "\n\n";
  write_profile_ini(os, "on_ac", cfg.on_ac);
  write_profile_ini(os, "on_battery", cfg.on_battery);
  return os.str();
}

std::expected<void, std::string> save_automation_config(const AutomationConfig& cfg,
                                                        const fs::path& path) {
  std::error_code ec;
  if (path.has_parent_path()) {
    fs::create_directories(path.parent_path(), ec);
    if (ec) {
      return std::unexpected("failed to create config dir: " + ec.message());
    }
  }
  std::ofstream ofs(path, std::ios::out | std::ios::trunc);
  if (!ofs.is_open()) {
    return std::unexpected("failed to open config for writing: " + path.string());
  }
  ofs << serialize_automation_ini(cfg);
  ofs.flush();
  if (!ofs.good()) {
    return std::unexpected("failed writing config: " + path.string());
  }
  return {};
}

std::string serialize_automation_rules_ini(const std::vector<AutomationRule>& rules) {
  std::ostringstream os;
  os << "# Lenovo Legion Toolkit automation pipelines\n";
  for (std::size_t i = 0; i < rules.size(); ++i) {
    const auto& r = rules[i];
    os << "[rule." << i << "]\n";
    os << "id = " << escape_ini_field(r.id) << "\n";
    os << "name = " << escape_ini_field(r.name) << "\n";
    os << "enabled = " << (r.enabled ? "true" : "false") << "\n";
    os << "trigger = " << to_string(r.trigger) << "\n";
    os << "battery_pct = " << r.battery_pct << "\n";
    if (!r.time_start.empty()) os << "time_start = " << r.time_start << "\n";
    if (!r.time_end.empty()) os << "time_end = " << r.time_end << "\n";
    os << "periodic_minutes = " << r.periodic_minutes << "\n";
    os << "inactivity_minutes = " << r.inactivity_minutes << "\n";
    if (!r.target_name.empty()) os << "target_name = " << escape_ini_field(r.target_name) << "\n";
    os << "trigger_mode = " << to_string(r.trigger_mode) << "\n";
    for (const auto& s : r.steps) {
      os << "step = " << to_string(s.kind) << "|" << escape_ini_field(s.value) << "|"
         << escape_ini_field(s.args) << "|" << (s.wait_for_exit ? "1" : "0") << "|"
         << (s.silent ? "1" : "0") << "\n";
    }
    os << "\n";
  }
  return os.str();
}

std::expected<std::vector<AutomationRule>, std::string> parse_automation_rules_ini(
    std::string_view content) {
  std::vector<AutomationRule> rules;
  std::istringstream iss{std::string(content)};
  std::string line;
  bool in_rule = false;
  AutomationRule current;
  auto flush = [&]() -> std::expected<void, std::string> {
    if (!in_rule) return {};
    if (auto ok = validate_automation_rule(current); !ok) return ok;
    rules.push_back(std::move(current));
    current = AutomationRule{};
    in_rule = false;
    return {};
  };

  while (std::getline(iss, line)) {
    if (!line.empty() && line.back() == '\r') line.pop_back();
    const std::string clean = trim_copy(line);
    if (clean.empty() || clean.front() == '#' || clean.front() == ';') continue;
    if (clean.front() == '[' && clean.back() == ']') {
      const auto section = to_lower_copy(trim_copy(std::string_view(clean).substr(1, clean.size() - 2)));
      if (auto ok = flush(); !ok) return std::unexpected(ok.error());
      if (section.starts_with("rule.")) {
        in_rule = true;
        current = AutomationRule{};
      }
      continue;
    }
    if (!in_rule) continue;
    const auto eq = clean.find('=');
    if (eq == std::string::npos) continue;
    const std::string key = to_lower_copy(trim_copy(std::string_view(clean).substr(0, eq)));
    const std::string val = trim_copy(std::string_view(clean).substr(eq + 1));
    if (key == "id") current.id = unescape_ini_field(val);
    else if (key == "name") current.name = unescape_ini_field(val);
    else if (key == "enabled") {
      if (auto b = parse_on_off(val)) current.enabled = *b;
      else return std::unexpected("invalid enabled boolean in rule");
    } else if (key == "trigger") {
      if (auto t = parse_automation_trigger(val)) current.trigger = *t;
      else return std::unexpected("unknown automation trigger: " + val);
    } else if (key == "battery_pct") {
      if (auto n = parse_ranged_int(val, 0, 100)) current.battery_pct = *n;
      else return std::unexpected("invalid battery_pct in rule");
    } else if (key == "time_start") current.time_start = val;
    else if (key == "time_end") current.time_end = val;
    else if (key == "periodic_minutes") {
      if (auto n = parse_ranged_int(val, 1, 1440)) current.periodic_minutes = *n;
      else return std::unexpected("invalid periodic_minutes in rule");
    } else if (key == "inactivity_minutes") {
      if (auto n = parse_ranged_int(val, 1, 240)) current.inactivity_minutes = *n;
      else return std::unexpected("invalid inactivity_minutes in rule");
    } else if (key == "target_name") current.target_name = unescape_ini_field(val);
    else if (key == "trigger_mode") {
      if (auto m = parse_power_mode(val)) current.trigger_mode = *m;
    } else if (key == "step") {
      const auto parts = split_escaped_pipes(val);
      if (parts.empty()) return std::unexpected("empty automation step");
      const auto kind = parse_automation_action(parts[0]);
      if (!kind) return std::unexpected("unknown automation action: " + parts[0]);
      AutomationStep st;
      st.kind = *kind;
      if (parts.size() > 1) st.value = parts[1];
      if (parts.size() > 2) st.args = parts[2];
      if (parts.size() > 3) st.wait_for_exit = (parts[3] == "1" || to_lower_copy(parts[3]) == "true");
      if (parts.size() > 4) st.silent = (parts[4] != "0" && to_lower_copy(parts[4]) != "false");
      current.steps.push_back(std::move(st));
    }
  }
  if (auto ok = flush(); !ok) return std::unexpected(ok.error());
  return rules;
}

std::expected<void, std::string> save_automation_rules(const std::vector<AutomationRule>& rules,
                                                       const fs::path& path) {
  for (const auto& r : rules) {
    if (auto ok = validate_automation_rule(r); !ok) return ok;
  }
  std::error_code ec;
  if (path.has_parent_path()) {
    fs::create_directories(path.parent_path(), ec);
    if (ec) return std::unexpected("failed to create rules dir: " + ec.message());
  }
  const fs::path tmp = path.string() + ".tmp";
  std::ofstream ofs(tmp, std::ios::out | std::ios::trunc);
  if (!ofs.is_open()) return std::unexpected("failed to open temp rules file: " + tmp.string());
  ofs << serialize_automation_rules_ini(rules);
  ofs.flush();
  if (!ofs.good()) return std::unexpected("failed writing rules file: " + tmp.string());
  ofs.close();
  fs::rename(tmp, path, ec);
  if (ec) return std::unexpected("failed committing rules file: " + ec.message());
  return {};
}

std::vector<AutomationRule> load_automation_rules(const fs::path& path) {
  std::ifstream ifs(path);
  if (!ifs.is_open()) return {};
  std::ostringstream ss;
  ss << ifs.rdbuf();
  if (auto parsed = parse_automation_rules_ini(ss.str())) return std::move(*parsed);
  return {};
}

}  // namespace llt
