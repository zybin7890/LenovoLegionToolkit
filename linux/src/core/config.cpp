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

void apply_profile_kv(AutomationProfile& prof, std::string_view key, std::string_view val) {
  if (key == "power_mode") {
    if (const auto m = parse_power_mode(val)) {
      prof.power_mode = *m;
    }
  } else if (key == "kbd_brightness") {
    if (const auto k = parse_kbd_setting(val)) {
      prof.kbd_brightness = *k;
    }
  } else if (key == "overdrive") {
    if (const auto b = parse_on_off(val)) {
      prof.overdrive = *b;
    }
  } else if (key == "conservation_mode") {
    if (const auto b = parse_on_off(val)) {
      prof.conservation_mode = *b;
    }
  }
}

void write_profile_ini(std::ostringstream& os, std::string_view section, const AutomationProfile& p) {
  os << "[" << section << "]\n";
  if (p.power_mode.has_value()) {
    os << "power_mode = " << to_string(*p.power_mode) << "\n";
  }
  if (p.kbd_brightness.has_value()) {
    os << "kbd_brightness = " << *p.kbd_brightness << "\n";
  }
  if (p.overdrive.has_value()) {
    os << "overdrive = " << (*p.overdrive ? "on" : "off") << "\n";
  }
  if (p.conservation_mode.has_value()) {
    os << "conservation_mode = " << (*p.conservation_mode ? "on" : "off") << "\n";
  }
  os << "\n";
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
    const auto comment_pos = line.find_first_of("#;");
    if (comment_pos != std::string::npos) {
      line.erase(comment_pos);
    }
    const std::string clean = trim_copy(line);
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
      if (parsed->on_ac.power_mode) merged.on_ac.power_mode = parsed->on_ac.power_mode;
      if (parsed->on_ac.kbd_brightness) merged.on_ac.kbd_brightness = parsed->on_ac.kbd_brightness;
      if (parsed->on_ac.overdrive) merged.on_ac.overdrive = parsed->on_ac.overdrive;
      if (parsed->on_ac.conservation_mode) {
        merged.on_ac.conservation_mode = parsed->on_ac.conservation_mode;
      }
      if (parsed->on_battery.power_mode) {
        merged.on_battery.power_mode = parsed->on_battery.power_mode;
      }
      if (parsed->on_battery.kbd_brightness) {
        merged.on_battery.kbd_brightness = parsed->on_battery.kbd_brightness;
      }
      if (parsed->on_battery.overdrive) merged.on_battery.overdrive = parsed->on_battery.overdrive;
      if (parsed->on_battery.conservation_mode) {
        merged.on_battery.conservation_mode = parsed->on_battery.conservation_mode;
      }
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

}  // namespace llt
