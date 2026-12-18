#include "llt/sysfs.hpp"

#include <algorithm>
#include <cctype>
#include <charconv>
#include <cstdlib>
#include <filesystem>
#include <format>
#include <fstream>
#include <cerrno>
#include <chrono>
#include <cstring>
#include <fcntl.h>
#include <thread>
#include <unistd.h>
#include <set>
#include <sstream>
#include <unordered_map>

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

std::optional<long long> parse_ll(std::string_view sv) {
  const auto clean = trim_copy(sv);
  if (clean.empty()) {
    return std::nullopt;
  }
  long long value = 0;
  const char* begin = clean.data();
  const char* end = clean.data() + clean.size();
  const auto [ptr, ec] = std::from_chars(begin, end, value);
  if (ec != std::errc{} || ptr != end) {
    return std::nullopt;
  }
  return value;
}

std::vector<std::string> split_ws(std::string_view sv) {
  std::vector<std::string> tokens;
  std::istringstream iss{std::string(sv)};
  std::string tok;
  while (iss >> tok) {
    tokens.push_back(tok);
  }
  return tokens;
}

std::vector<fs::path> sorted_entries(const fs::path& dir) {
  std::vector<fs::path> entries;
  std::error_code ec;
  if (!fs::exists(dir, ec) || !fs::is_directory(dir, ec)) {
    return entries;
  }
  for (const auto& entry : fs::directory_iterator(dir, ec)) {
    entries.push_back(entry.path());
  }
  std::ranges::sort(entries, [](const fs::path& a, const fs::path& b) {
    return a.filename().string() < b.filename().string();
  });
  return entries;
}

std::string pci_vendor_name(std::string_view vendor_hex) {
  const auto lower = to_lower_copy(vendor_hex);
  if (lower == "0x10de") {
    return "NVIDIA";
  }
  if (lower == "0x1002") {
    return "AMD";
  }
  if (lower == "0x8086") {
    return "Intel";
  }
  return "GPU";
}

bool is_display_pci_class(std::string_view class_hex) {
  const auto lower = to_lower_copy(class_hex);
  // Display controller PCI base class 0x03 (VGA 0x0300xx, 3D 0x0302xx, Display 0x0380xx)
  return lower.starts_with("0x03");
}

std::optional<RgbColor> parse_rgb_triplet_or_hex(std::string_view text) {
  const auto clean = trim_copy(text);
  if (clean.empty()) {
    return std::nullopt;
  }
  // Format 1: "R G B"
  const auto parts = split_ws(clean);
  if (parts.size() == 3) {
    const auto r = parse_ll(parts[0]);
    const auto g = parse_ll(parts[1]);
    const auto b = parse_ll(parts[2]);
    if (r && g && b) {
      return RgbColor{
          static_cast<std::uint8_t>(std::clamp(*r, 0LL, 255LL)),
          static_cast<std::uint8_t>(std::clamp(*g, 0LL, 255LL)),
          static_cast<std::uint8_t>(std::clamp(*b, 0LL, 255LL)),
      };
    }
  }
  // Format 2: "#RRGGBB" or "RRGGBB"
  std::string_view hex = clean;
  if (hex.starts_with('#')) {
    hex.remove_prefix(1);
  }
  if (hex.size() == 6) {
    unsigned int val = 0;
    const auto [ptr, ec] = std::from_chars(hex.data(), hex.data() + hex.size(), val, 16);
    if (ec == std::errc{} && ptr == hex.data() + hex.size()) {
      return RgbColor{
          static_cast<std::uint8_t>((val >> 16) & 0xff),
          static_cast<std::uint8_t>((val >> 8) & 0xff),
          static_cast<std::uint8_t>(val & 0xff),
      };
    }
  }
  return std::nullopt;
}

std::vector<FanCurvePoint> parse_curve_text(std::string_view text) {
  std::vector<FanCurvePoint> points;
  for (const auto& tok : split_ws(text)) {
    const auto sep = tok.find_first_of(":,");
    if (sep == std::string::npos) {
      continue;
    }
    const auto temp = parse_ll(std::string_view(tok).substr(0, sep));
    const auto val = parse_ll(std::string_view(tok).substr(sep + 1));
    if (temp && val) {
      points.push_back(FanCurvePoint{static_cast<int>(*temp), static_cast<int>(*val)});
    }
  }
  return points;
}

bool is_legion_hwmon_name(std::string_view hwmon_name) {
  const auto lower = to_lower_copy(hwmon_name);
  return lower == "legion_hwmon" || lower == "legion" ||
         lower == "lenovo_wmi_other" || lower == "lenovo-wmi-other";
}

bool is_lenovo_wmi_fw_attr_dir(std::string_view dir_name) {
  const auto lower = to_lower_copy(dir_name);
  return lower.starts_with("lenovo-wmi-other") || lower.starts_with("lenovo_wmi_other");
}

struct ParsedChargeTypes {
  std::vector<std::string> tokens;
  std::optional<std::string> active;
};

ParsedChargeTypes parse_charge_types(std::string_view raw) {
  ParsedChargeTypes res;
  for (const auto& tok : split_ws(raw)) {
    if (tok.size() >= 2 && tok.front() == '[' && tok.back() == ']') {
      std::string clean = tok.substr(1, tok.size() - 2);
      res.active = clean;
      res.tokens.push_back(std::move(clean));
    } else {
      res.tokens.push_back(tok);
    }
  }
  if (!res.active.has_value() && res.tokens.size() == 1) {
    res.active = res.tokens.front();
  }
  return res;
}

std::optional<std::string> find_charge_type_token(const ParsedChargeTypes& ct,
                                                  std::string_view target_lower) {
  for (const auto& tok : ct.tokens) {
    if (to_lower_copy(tok) == target_lower) {
      return tok;
    }
  }
  return std::nullopt;
}

bool is_all_digits(std::string_view sv) noexcept {
  if (sv.empty()) {
    return false;
  }
  for (unsigned char ch : sv) {
    if (!std::isdigit(ch)) {
      return false;
    }
  }
  return true;
}

bool is_dgpu_awake(const GpuDeviceInfo& d) {
  const auto rt = to_lower_copy(d.runtime_status);
  const auto ps = to_lower_copy(d.power_state);
  if (rt == "suspended" || ps == "d3hot" || ps == "d3cold") {
    return false;
  }
  return rt == "active" || ps == "d0";
}

}  // namespace

SysfsBackend::SysfsBackend() {
  const char* env_sys = std::getenv("LLT_SYSFS_ROOT");
  const char* env_proc = std::getenv("LLT_PROC_ROOT");
  sysfs_root_ = (env_sys != nullptr && *env_sys != '\0') ? fs::path(env_sys) : fs::path("/sys");
  proc_root_ = (env_proc != nullptr && *env_proc != '\0') ? fs::path(env_proc) : fs::path("/proc");
}

SysfsBackend::SysfsBackend(fs::path sysfs_root, fs::path proc_root)
    : sysfs_root_(std::move(sysfs_root)), proc_root_(std::move(proc_root)) {}

bool SysfsBackend::is_under_root(const fs::path& candidate, const fs::path& root) const {
  std::error_code ec;
  const fs::path norm_root = fs::weakly_canonical(root, ec);
  if (ec) {
    return false;
  }
  const fs::path norm_cand = fs::weakly_canonical(candidate, ec);
  if (ec) {
    return false;
  }
  auto r_it = norm_root.begin();
  auto c_it = norm_cand.begin();
  for (; r_it != norm_root.end(); ++r_it, ++c_it) {
    if (c_it == norm_cand.end() || *r_it != *c_it) {
      return false;
    }
  }
  return true;
}

std::expected<std::string, std::string> SysfsBackend::read_sysfs_file(const fs::path& path) const {
  const bool in_sys = is_under_root(path, sysfs_root_);
  const bool in_proc = is_under_root(path, proc_root_);
  if (!in_sys && !in_proc) {
    return std::unexpected("path outside allowed sysfs/procfs root: " + path.string());
  }
  std::ifstream ifs(path, std::ios::in);
  if (!ifs.is_open()) {
    return std::unexpected("failed to open for reading: " + path.string());
  }
  std::ostringstream ss;
  ss << ifs.rdbuf();
  if (ifs.bad()) {
    return std::unexpected("read error: " + path.string());
  }
  return trim_copy(ss.str());
}

std::expected<void, std::string> SysfsBackend::write_sysfs_file(const fs::path& path,
                                                                std::string_view value) const {
  if (!is_under_root(path, sysfs_root_)) {
    return std::unexpected("write path outside allowed sysfs root: " + path.string());
  }
  // Never create a missing node. sysfs consumes the entire value in a
  // single write, and accepting a write does not imply the EC applied it.
  const std::string payload = std::string(value) + '\n';
  const int fd = ::open(path.c_str(), O_WRONLY | O_TRUNC | O_CLOEXEC | O_NOFOLLOW);
  if (fd < 0) {
    const int err = errno;
    return std::unexpected(std::format("cannot open {}: {}", path.string(), std::strerror(err)));
  }
  const auto count = ::write(fd, payload.data(), payload.size());
  const int err = errno;
  ::close(fd);
  if (count != static_cast<ssize_t>(payload.size())) {
    return std::unexpected(std::format("cannot write {}: {}", path.string(),
                                       count < 0 ? std::strerror(err) : "short write"));
  }
  const auto requested = split_ws(value);
  std::string actual;
  for (int attempt = 0; attempt < 4; ++attempt) {
    if (attempt) std::this_thread::sleep_for(std::chrono::milliseconds(30));
    const auto readback = read_sysfs_file(path);
    if (!readback) return std::unexpected("cannot verify write: " + readback.error());
    actual = *readback;
    if (path.filename() == "charge_types") {
      actual = parse_charge_types(actual).active.value_or("");
    }
    if (split_ws(actual) == requested) return {};
  }
  return std::unexpected(std::format("{}: expected '{}', read back '{}'", path.string(), value, actual));
}

std::optional<fs::path> SysfsBackend::find_ideapad_attr(std::string_view attr) const {
  std::error_code ec;
  const std::array<fs::path, 2> candidates = {
      sysfs_root_ / "bus/platform/drivers/ideapad_acpi/VPC2004:00" / attr,
      sysfs_root_ / "bus/platform/devices/VPC2004:00" / attr,
  };
  for (const auto& p : candidates) {
    if (fs::exists(p, ec)) {
      return p;
    }
  }
  const fs::path driver_dir = sysfs_root_ / "bus/platform/drivers/ideapad_acpi";
  for (const auto& entry : sorted_entries(driver_dir)) {
    const fs::path p = entry / attr;
    if (fs::exists(p, ec)) {
      return p;
    }
  }
  return std::nullopt;
}

std::optional<fs::path> SysfsBackend::find_legion_attr(std::string_view attr) const {
  std::error_code ec;
  const std::array<fs::path, 3> direct = {
      sysfs_root_ / "devices/platform/legion_laptop" / attr,
      sysfs_root_ / "bus/platform/devices/legion_laptop" / attr,
      sysfs_root_ / "class/legion-laptop" / attr,
  };
  for (const auto& p : direct) {
    if (fs::exists(p, ec)) {
      return p;
    }
  }
  const fs::path driver_dir = sysfs_root_ / "bus/platform/drivers/legion_laptop";
  for (const auto& entry : sorted_entries(driver_dir)) {
    const fs::path p = entry / attr;
    if (fs::exists(p, ec)) {
      return p;
    }
  }
  return std::nullopt;
}

std::optional<fs::path> SysfsBackend::find_kbd_led_dir() const {
  const fs::path leds_dir = sysfs_root_ / "class/leds";
  std::optional<fs::path> fallback;
  for (const auto& entry : sorted_entries(leds_dir)) {
    const std::string name = to_lower_copy(entry.filename().string());
    if (name.find("kbd_backlight") != std::string::npos) {
      if (name.find("rgb") != std::string::npos || name.find("legion") != std::string::npos) {
        return entry;
      }
      if (!fallback) {
        fallback = entry;
      }
    }
  }
  return fallback;
}

std::optional<fs::path> SysfsBackend::find_power_led_dir() const {
  const fs::path leds_dir = sysfs_root_ / "class/leds";
  for (const auto& entry : sorted_entries(leds_dir)) {
    const std::string name = to_lower_copy(entry.filename().string());
    if (name.find("power") == std::string::npos) {
      continue;
    }
    if (name.find("kbd") != std::string::npos ||
        name.find("capslock") != std::string::npos ||
        name.find("numlock") != std::string::npos ||
        name.find("scrolllock") != std::string::npos ||
        name.find("phy") != std::string::npos ||
        name.find("igc-") != std::string::npos) {
      continue;
    }
    return entry;
  }
  return std::nullopt;
}

std::optional<fs::path> SysfsBackend::find_battery_dir() const {
  const fs::path ps_dir = sysfs_root_ / "class/power_supply";
  for (const auto& entry : sorted_entries(ps_dir)) {
    const std::string name = entry.filename().string();
    if (name.starts_with("BAT")) {
      return entry;
    }
  }
  for (const auto& entry : sorted_entries(ps_dir)) {
    if (const auto t = read_sysfs_file(entry / "type"); t && to_lower_copy(*t) == "battery") {
      return entry;
    }
  }
  return std::nullopt;
}

std::optional<fs::path> SysfsBackend::find_legion_hwmon_dir() const {
  const fs::path hwmon_dir = sysfs_root_ / "class/hwmon";
  std::optional<fs::path> wmi_fallback;
  for (const auto& entry : sorted_entries(hwmon_dir)) {
    const auto runtime = read_sysfs_file(entry / "device/power/runtime_status");
    if (runtime && (*runtime == "suspended" || *runtime == "suspending" || *runtime == "resuming")) continue;
    const auto name = read_sysfs_file(entry / "name");
    if (!name) {
      continue;
    }
    const auto lower = to_lower_copy(*name);
    if (lower == "legion_hwmon" || lower == "legion") {
      return entry;
    }
    if (!wmi_fallback && (lower == "lenovo_wmi_other" || lower == "lenovo-wmi-other")) {
      wmi_fallback = entry;
    }
  }
  return wmi_fallback;
}

std::vector<std::string> SysfsBackend::read_available_power_modes() const {
  const fs::path choices_path = sysfs_root_ / "firmware/acpi/platform_profile_choices";
  if (const auto res = read_sysfs_file(choices_path); res && !res->empty()) {
    return split_ws(*res);
  }
  if (const auto legion_choices = find_legion_attr("power_mode_choices")) {
    if (const auto res = read_sysfs_file(*legion_choices); res && !res->empty()) {
      return split_ws(*res);
    }
  }
  return {"quiet", "balanced", "performance", "extreme", "custom"};
}

std::pair<PowerMode, std::string> SysfsBackend::read_power_mode() const {
  const fs::path acpi_profile = sysfs_root_ / "firmware/acpi/platform_profile";
  if (const auto res = read_sysfs_file(acpi_profile); res) {
    if (const auto parsed = parse_power_mode(*res)) {
      return {*parsed, "acpi_platform_profile"};
    }
  }

  for (const std::string_view attr : {"power_mode", "platform_profile"}) {
    if (const auto p = find_legion_attr(attr)) {
      if (const auto res = read_sysfs_file(*p)) {
        if (const auto parsed = parse_power_mode(*res)) {
          return {*parsed, "legion_laptop"};
        }
        if (const auto num = parse_ll(*res)) {
          switch (*num) {
            case 1:
              return {PowerMode::Quiet, "legion_laptop"};
            case 2:
              return {PowerMode::Balanced, "legion_laptop"};
            case 3:
              return {PowerMode::Performance, "legion_laptop"};
            case 255:
            case 4:
              return {PowerMode::Custom, "legion_laptop"};
            default:
              break;
          }
        }
      }
    }
  }

  for (const std::string_view attr : {"platform_profile", "fan_mode"}) {
    if (const auto p = find_ideapad_attr(attr)) {
      if (const auto res = read_sysfs_file(*p)) {
        if (const auto parsed = parse_power_mode(*res)) {
          return {*parsed, "ideapad_acpi"};
        }
        if (const auto num = parse_ll(*res)) {
          switch (*num) {
            case 2:
              return {PowerMode::Quiet, "ideapad_acpi"};
            case 1:
              return {PowerMode::Balanced, "ideapad_acpi"};
            case 4:
            case 3:
              return {PowerMode::Performance, "ideapad_acpi"};
            default:
              break;
          }
        }
      }
    }
  }

  return {PowerMode::Unknown, "unavailable"};
}

std::expected<void, std::string> SysfsBackend::set_power_mode(PowerMode mode) const {
  if (mode == PowerMode::Unknown) {
    return std::unexpected("cannot set unknown power mode");
  }

  const fs::path acpi_profile = sysfs_root_ / "firmware/acpi/platform_profile";
  std::error_code ec;
  if (fs::exists(acpi_profile, ec)) {
    const auto choices = read_available_power_modes();
    auto has_choice = [&](std::string_view needle) {
      return std::ranges::find(choices, needle) != choices.end();
    };
    std::string target = std::string(to_string(mode));
    if (mode == PowerMode::Quiet && !has_choice("quiet") && has_choice("low-power")) {
      target = "low-power";
    } else if (mode == PowerMode::Extreme && !has_choice("extreme") && has_choice("max-power")) {
      target = "max-power";
    }
    if (!has_choice(target)) {
      return std::unexpected("unsupported ACPI platform profile: " + target);
    }
    return write_sysfs_file(acpi_profile, target);
  }

  if (const auto p = find_legion_attr("power_mode")) {
    return write_sysfs_file(*p, to_string(mode));
  }
  if (const auto p = find_legion_attr("platform_profile")) {
    return write_sysfs_file(*p, to_string(mode));
  }
  if (const auto p = find_ideapad_attr("platform_profile")) {
    return write_sysfs_file(*p, to_string(mode));
  }
  if (const auto p = find_ideapad_attr("fan_mode")) {
    std::string_view code = "1";
    switch (mode) {
      case PowerMode::Quiet:
        code = "2";
        break;
      case PowerMode::Balanced:
        code = "1";
        break;
      case PowerMode::Performance:
        code = "4";
        break;
      case PowerMode::Custom:
      case PowerMode::Extreme:
        return std::unexpected("requested mode unavailable on ideapad fan_mode");
      case PowerMode::Unknown:
        break;
    }
    return write_sysfs_file(*p, code);
  }

  return std::unexpected("no supported power/thermal profile sysfs node found");
}

std::optional<bool> SysfsBackend::read_ac_online() const {
  const fs::path ps_dir = sysfs_root_ / "class/power_supply";
  // A connected USB-C charger can coexist with an offline barrel jack.
  // Ignore device-scoped supplies such as a mouse connected over USB.
  bool known = false;
  for (const auto& entry : sorted_entries(ps_dir)) {
    const auto name = entry.filename().string();
    const auto type = to_lower_copy(read_sysfs_file(entry / "type").value_or(""));
    if (type != "mains" && type != "usb" && !type.starts_with("usb_") &&
        !name.starts_with("AC") && !name.starts_with("ADP")) continue;
    if (to_lower_copy(read_sysfs_file(entry / "scope").value_or("")) == "device") continue;
    if (const auto online = read_sysfs_file(entry / "online")) {
      if (const auto num = parse_ll(*online); num && *num >= 0) {
        if (*num > 0) return true;
        known = true;
      }
    }
  }
  if (known) return false;
  return std::nullopt;
}

BatteryTelemetry SysfsBackend::read_battery() const {
  BatteryTelemetry bat;
  bat.ac_online = read_ac_online();

  if (const auto p = find_ideapad_attr("conservation_mode")) {
    if (const auto val = read_sysfs_file(*p)) {
      if (const auto num = parse_ll(*val)) {
        bat.conservation_mode = (*num != 0);
      }
    }
  } else if (const auto lp = find_legion_attr("conservation_mode")) {
    if (const auto val = read_sysfs_file(*lp)) {
      if (const auto num = parse_ll(*val)) {
        bat.conservation_mode = (*num != 0);
      }
    }
  }

  if (const auto p = find_ideapad_attr("rapid_charge")) {
    if (const auto val = read_sysfs_file(*p)) {
      if (const auto num = parse_ll(*val)) {
        bat.rapid_charge = (*num != 0);
      }
    }
  } else if (const auto lp = find_legion_attr("rapid_charge")) {
    if (const auto val = read_sysfs_file(*lp)) {
      if (const auto num = parse_ll(*val)) {
        bat.rapid_charge = (*num != 0);
      }
    }
  }

  const auto bat_dir = find_battery_dir();
  if (!bat_dir) {
    return bat;
  }

  bat.present = true;
  bat.name = bat_dir->filename().string();
  if (const auto status = read_sysfs_file(*bat_dir / "status")) {
    bat.status = *status;
  }
  if (const auto cap = read_sysfs_file(*bat_dir / "capacity")) {
    if (const auto num = parse_ll(*cap)) {
      bat.capacity_pct = static_cast<int>(*num);
    }
  }

  std::optional<long long> voltage_uv;
  if (const auto volt = read_sysfs_file(*bat_dir / "voltage_now")) {
    voltage_uv = parse_ll(*volt);
    if (voltage_uv) {
      bat.voltage_volts = static_cast<double>(*voltage_uv) / 1'000'000.0;
    }
  }

  if (const auto pwr = read_sysfs_file(*bat_dir / "power_now")) {
    if (const auto p_uw = parse_ll(*pwr)) {
      bat.power_watts = static_cast<double>(*p_uw) / 1'000'000.0;
    }
  } else if (const auto cur = read_sysfs_file(*bat_dir / "current_now")) {
    if (const auto c_ua = parse_ll(*cur); c_ua && voltage_uv) {
      bat.power_watts =
          (static_cast<double>(*c_ua) * static_cast<double>(*voltage_uv)) / 1'000'000'000'000.0;
    }
  }

  if (const auto temp = read_sysfs_file(*bat_dir / "temp")) {
    if (const auto t_tenths = parse_ll(*temp)) {
      bat.temp_celsius = static_cast<double>(*t_tenths) / 10.0;
      bat.has_temp = true;
    }
  }

  if (const auto cyc = read_sysfs_file(*bat_dir / "cycle_count")) {
    if (const auto num = parse_ll(*cyc)) {
      bat.cycle_count = static_cast<int>(*num);
    }
  }

  auto compute_health = [&](std::string_view full_attr, std::string_view design_attr) {
    const auto full = read_sysfs_file(*bat_dir / full_attr);
    const auto design = read_sysfs_file(*bat_dir / design_attr);
    if (full && design) {
      const auto f_num = parse_ll(*full);
      const auto d_num = parse_ll(*design);
      if (f_num && d_num && *d_num > 0) {
        bat.health_pct = (static_cast<double>(*f_num) * 100.0) / static_cast<double>(*d_num);
        return true;
      }
    }
    return false;
  };
  if (!compute_health("energy_full", "energy_full_design")) {
    compute_health("charge_full", "charge_full_design");
  }

  if (const auto start_t = read_sysfs_file(*bat_dir / "charge_control_start_threshold")) {
    if (const auto num = parse_ll(*start_t)) {
      bat.charge_start_threshold = static_cast<int>(*num);
    }
  }
  if (const auto end_t = read_sysfs_file(*bat_dir / "charge_control_end_threshold")) {
    if (const auto num = parse_ll(*end_t)) {
      bat.charge_end_threshold = static_cast<int>(*num);
    }
  }

  std::optional<ParsedChargeTypes> parsed_ct;
  if (const auto ct_raw = read_sysfs_file(*bat_dir / "charge_types")) {
    parsed_ct = parse_charge_types(*ct_raw);
    bat.available_charge_types = parsed_ct->tokens;
    bat.charge_type = parsed_ct->active;
  }

  if (!bat.conservation_mode.has_value()) {
    if (parsed_ct && parsed_ct->active.has_value() &&
        find_charge_type_token(*parsed_ct, "long_life").has_value()) {
      bat.conservation_mode = (to_lower_copy(*parsed_ct->active) == "long_life");
    } else if (bat.charge_end_threshold.has_value()) {
      bat.conservation_mode = (*bat.charge_end_threshold <= 85);
    }
  }

  if (!bat.rapid_charge.has_value() && parsed_ct && parsed_ct->active.has_value() &&
      find_charge_type_token(*parsed_ct, "fast")) {
    const auto active_lower = to_lower_copy(*parsed_ct->active);
    if (active_lower == "fast") {
      bat.rapid_charge = true;
    } else if (active_lower == "standard" || active_lower == "long_life") {
      bat.rapid_charge = false;
    }
  }

  return bat;
}

std::expected<void, std::string> SysfsBackend::set_conservation_mode(bool enabled) const {
  const std::string_view val = enabled ? "1" : "0";
  if (const auto p = find_ideapad_attr("conservation_mode")) {
    return write_sysfs_file(*p, val);
  }
  if (const auto lp = find_legion_attr("conservation_mode")) {
    return write_sysfs_file(*lp, val);
  }
  if (const auto bat = find_battery_dir()) {
    std::error_code ec;
    const fs::path ct_path = *bat / "charge_types";
    if (const auto ct_raw = read_sysfs_file(ct_path)) {
      const auto ct = parse_charge_types(*ct_raw);
      const auto long_life = find_charge_type_token(ct, "long_life");
      const auto standard = find_charge_type_token(ct, "standard");
      if (long_life.has_value()) {
        if (!enabled && ct.active && ct.active != long_life) return {};
        if (!enabled && !standard) return std::unexpected("Standard charge mode unavailable");
        return write_sysfs_file(ct_path, enabled ? *long_life : *standard);
      }
    }
    const fs::path thresh = *bat / "charge_control_end_threshold";
    if (fs::exists(thresh, ec)) {
      return write_sysfs_file(thresh, enabled ? "80" : "100");
    }
  }
  return std::unexpected("conservation_mode sysfs node not found");
}

std::expected<void, std::string> SysfsBackend::set_rapid_charge(bool enabled) const {
  const std::string_view val = enabled ? "1" : "0";
  if (const auto p = find_ideapad_attr("rapid_charge")) {
    return write_sysfs_file(*p, val);
  }
  if (const auto lp = find_legion_attr("rapid_charge")) {
    return write_sysfs_file(*lp, val);
  }
  if (const auto bat = find_battery_dir()) {
    std::error_code ec;
    const fs::path ct_path = *bat / "charge_types";
    if (fs::exists(ct_path, ec)) {
      if (const auto ct_raw = read_sysfs_file(ct_path)) {
        const auto ct = parse_charge_types(*ct_raw);
        const auto fast = find_charge_type_token(ct, "fast");
        const auto standard = find_charge_type_token(ct, "standard");
        if (!enabled && ct.active && ct.active != fast) return {};
        const auto target = enabled ? fast : standard;
        if (!target) return std::unexpected("requested charge type unavailable");
        return write_sysfs_file(ct_path, *target);
      }
    }
  }
  return std::unexpected("rapid_charge sysfs node not found");
}

std::expected<void, std::string> SysfsBackend::set_charge_thresholds(int start_pct,
                                                                     int end_pct) const {
  if (start_pct < 0 || start_pct > 99 || end_pct < 1 || end_pct > 100 || start_pct >= end_pct) {
    return std::unexpected("invalid charge thresholds (expected 0<=start<end<=100)");
  }
  const auto bat = find_battery_dir();
  if (!bat) {
    return std::unexpected("battery sysfs node not found");
  }

  std::error_code ec;
  const fs::path start_path = *bat / "charge_control_start_threshold";
  const fs::path end_path = *bat / "charge_control_end_threshold";
  const bool has_start = fs::exists(start_path, ec);
  const bool has_end = fs::exists(end_path, ec);
  if (!has_start && !has_end) {
    return std::unexpected("charge_control_*_threshold sysfs nodes not found");
  }

  if (has_start && has_end) {
    const auto cur_end_raw = read_sysfs_file(end_path);
    const auto cur_end = cur_end_raw ? parse_ll(*cur_end_raw) : std::nullopt;
    // Raise end threshold before raising start threshold to avoid kernel -EINVAL (start >= end).
    if (cur_end && start_pct >= *cur_end) {
      if (auto r = write_sysfs_file(end_path, std::to_string(end_pct)); !r) {
        return r;
      }
      return write_sysfs_file(start_path, std::to_string(start_pct));
    }
    if (auto r = write_sysfs_file(start_path, std::to_string(start_pct)); !r) {
      return r;
    }
    return write_sysfs_file(end_path, std::to_string(end_pct));
  }

  if (has_start) {
    return write_sysfs_file(start_path, std::to_string(start_pct));
  }
  return write_sysfs_file(end_path, std::to_string(end_pct));
}

HardwareSwitchesState SysfsBackend::read_switches() const {
  HardwareSwitchesState sw;
  auto read_bool_attr = [&](std::string_view attr, bool check_legion_first) -> std::optional<bool> {
    std::optional<fs::path> p = check_legion_first ? find_legion_attr(attr) : find_ideapad_attr(attr);
    if (!p) {
      p = check_legion_first ? find_ideapad_attr(attr) : find_legion_attr(attr);
    }
    if (!p) {
      return std::nullopt;
    }
    if (const auto content = read_sysfs_file(*p)) {
      if (const auto num = parse_ll(*content)) {
        return *num != 0;
      }
      return parse_on_off(*content);
    }
    return std::nullopt;
  };

  sw.fn_lock = read_bool_attr("fn_lock", false);
  sw.touchpad = read_bool_attr("touchpad", false);
  sw.camera_power = read_bool_attr("camera_power", false);
  sw.usb_charging = read_bool_attr("usb_charging", false);
  sw.overdrive = read_bool_attr("overdrive", true);
  return sw;
}

std::expected<void, std::string> SysfsBackend::set_hardware_switch(HardwareSwitch sw,
                                                                   bool enabled) const {
  const std::string_view attr = to_string(sw);
  const bool prefer_legion = (sw == HardwareSwitch::Overdrive);
  std::optional<fs::path> p = prefer_legion ? find_legion_attr(attr) : find_ideapad_attr(attr);
  if (!p) {
    p = prefer_legion ? find_ideapad_attr(attr) : find_legion_attr(attr);
  }
  if (!p) {
    return std::unexpected(std::format("sysfs attribute '{}' not found", attr));
  }
  return write_sysfs_file(*p, enabled ? "1" : "0");
}

std::expected<void, std::string> SysfsBackend::set_hybrid_mode(bool enabled) const {
  const auto path = find_legion_attr("hybrid_mode");
  if (!path) return std::unexpected("hybrid_mode sysfs node not found");
  const auto current = read_sysfs_file(*path);
  if (!current) return std::unexpected(current.error());
  // Never treat a multi-state GPU selector as a boolean switch.
  if (*current == "0" || *current == "1")
    return write_sysfs_file(*path, enabled ? "1" : "0");
  if (*current == "on" || *current == "off")
    return write_sysfs_file(*path, enabled ? "on" : "off");
  return std::unexpected("unsupported hybrid_mode format");
}

GpuState SysfsBackend::read_gpu_state() const {
  GpuState gpu;

  if (const auto p = find_legion_attr("hybrid_mode")) {
    if (const auto val = read_sysfs_file(*p)) {
      if (*val == "0" || *val == "1" || *val == "on" || *val == "off")
        gpu.hybrid_mode = parse_on_off(*val);
    }
  }
  if (const auto p = find_legion_attr("gsync")) {
    if (const auto val = read_sysfs_file(*p)) {
      if (const auto num = parse_ll(*val)) {
        gpu.gsync_enabled = (*num != 0);
      } else {
        gpu.gsync_enabled = parse_on_off(*val);
      }
    }
  }

  // Map PCI slot -> DRM card & render nodes
  std::vector<std::pair<std::string, std::string>> slot_to_drm;
  std::unordered_map<std::string, std::vector<std::string>> slot_to_drm_nodes;
  const fs::path drm_dir = sysfs_root_ / "class/drm";
  for (const auto& entry : sorted_entries(drm_dir)) {
    const std::string node_name = entry.filename().string();
    const bool is_card = node_name.starts_with("card") && node_name.find('-') == std::string::npos;
    const bool is_render = node_name.starts_with("renderD");
    if (!is_card && !is_render) {
      continue;
    }
    std::error_code ec;
    const fs::path dev_link = entry / "device";
    if (fs::exists(dev_link, ec)) {
      const fs::path target = fs::weakly_canonical(dev_link, ec);
      if (!ec) {
        const std::string slot = target.filename().string();
        if (is_card) {
          slot_to_drm.emplace_back(slot, node_name);
        }
        slot_to_drm_nodes[slot].push_back(node_name);
      }
    }
  }

  // Read NVIDIA procfs info if available (safe static file, does not wake PCI)
  std::string nvidia_model;
  const fs::path nv_gpus = proc_root_ / "driver/nvidia/gpus";
  for (const auto& entry : sorted_entries(nv_gpus)) {
    if (const auto info = read_sysfs_file(entry / "information")) {
      std::istringstream iss(*info);
      std::string line;
      while (std::getline(iss, line)) {
        if (line.starts_with("Model:")) {
          nvidia_model = trim_copy(std::string_view(line).substr(6));
          break;
        }
      }
      if (!nvidia_model.empty()) {
        break;
      }
    }
  }

  const fs::path pci_dir = sysfs_root_ / "bus/pci/devices";
  std::vector<std::pair<GpuDeviceInfo, std::string>> raw_devices;
  for (const auto& entry : sorted_entries(pci_dir)) {
    const auto cls = read_sysfs_file(entry / "class");
    if (!cls || !is_display_pci_class(*cls)) {
      continue;
    }
    GpuDeviceInfo info;
    info.slot = entry.filename().string();
    info.vendor_id = read_sysfs_file(entry / "vendor").value_or("unknown");
    info.vendor_name = pci_vendor_name(info.vendor_id);
    info.device_id = read_sysfs_file(entry / "device").value_or("unknown");
    info.runtime_status = read_sysfs_file(entry / "power/runtime_status").value_or("unknown");
    info.power_state = read_sysfs_file(entry / "power_state").value_or("unknown");
    for (const auto& [slot, card] : slot_to_drm) {
      if (slot == info.slot) {
        info.drm_card = card;
        break;
      }
    }
    if (info.vendor_name == "NVIDIA" && !nvidia_model.empty()) {
      info.driver_model = nvidia_model;
    }
    const std::string boot_vga = read_sysfs_file(entry / "boot_vga").value_or("");
    raw_devices.emplace_back(std::move(info), boot_vga);
  }

  bool any_nvidia_awake = false;
  std::set<std::string> awake_dgpu_drm_paths;
  for (const auto& [dev, boot_vga] : raw_devices) {
    const bool is_nvidia = (to_lower_copy(dev.vendor_id) == "0x10de");
    const bool is_dgpu = is_nvidia || (raw_devices.size() >= 2 && boot_vga != "1" &&
                                       to_lower_copy(dev.vendor_id) != "0x8086");
    if (is_dgpu && is_dgpu_awake(dev)) {
      if (is_nvidia) {
        any_nvidia_awake = true;
      }
      if (const auto it = slot_to_drm_nodes.find(dev.slot); it != slot_to_drm_nodes.end()) {
        for (const auto& node : it->second) {
          awake_dgpu_drm_paths.insert("/dev/dri/" + node);
        }
      }
    }
    gpu.devices.push_back(dev);
  }

  // Only inspect procfs FDs for dGPU blockers when a dGPU is actually awake
  if (any_nvidia_awake || !awake_dgpu_drm_paths.empty()) {
    std::error_code ec;
    std::unordered_map<int, std::size_t> pid_to_idx;
    std::set<std::pair<int, std::string>> seen_pid_dev;
    for (auto p_it = fs::directory_iterator(proc_root_, ec);
         !ec && p_it != fs::directory_iterator();
         p_it.increment(ec)) {
      const std::string pid_str = p_it->path().filename().string();
      if (!is_all_digits(pid_str)) {
        continue;
      }
      const auto pid_opt = parse_ll(pid_str);
      if (!pid_opt || *pid_opt <= 0) {
        continue;
      }
      const int pid = static_cast<int>(*pid_opt);
      const fs::path fd_dir = p_it->path() / "fd";
      std::error_code fd_ec;
      for (auto f_it = fs::directory_iterator(fd_dir, fd_ec);
           !fd_ec && f_it != fs::directory_iterator();
           f_it.increment(fd_ec)) {
        std::error_code link_ec;
        const fs::path target = fs::read_symlink(f_it->path(), link_ec);
        if (link_ec) {
          continue;
        }
        const std::string target_str = target.string();
        const bool is_nv_dev = any_nvidia_awake && target_str.starts_with("/dev/nvidia");
        const bool is_drm_dev = awake_dgpu_drm_paths.contains(target_str);
        if (!is_nv_dev && !is_drm_dev) {
          continue;
        }
        if (!seen_pid_dev.emplace(pid, target_str).second) {
          continue;
        }
        if (const auto idx_it = pid_to_idx.find(pid); idx_it != pid_to_idx.end()) {
          gpu.blockers[idx_it->second].device += ", " + target_str;
        } else {
          const std::string proc_name =
              read_sysfs_file(p_it->path() / "comm").value_or("pid-" + pid_str);
          pid_to_idx.emplace(pid, gpu.blockers.size());
          gpu.blockers.push_back(GpuProcessBlocker{pid, proc_name, target_str});
        }
      }
    }
  }

  if (gpu.hybrid_mode.has_value()) {
    gpu.mode_summary = *gpu.hybrid_mode ? "Hybrid (iGPU + dGPU)" : "dGPU Only (Discrete)";
  } else if (gpu.gsync_enabled.has_value()) {
    gpu.mode_summary = *gpu.gsync_enabled ? "dGPU G-Sync Active" : "Hybrid Mode";
  } else if (gpu.devices.size() >= 2) {
    gpu.mode_summary = "Multi-GPU (Hybrid)";
  } else if (gpu.devices.size() == 1) {
    gpu.mode_summary = std::format("Single GPU ({})", gpu.devices[0].vendor_name);
  } else {
    gpu.mode_summary = "No DRM/PCI GPU detected";
  }

  return gpu;
}

KbdBacklightState SysfsBackend::read_keyboard() const {
  KbdBacklightState state;
  const auto led_dir = find_kbd_led_dir();
  if (!led_dir) {
    return state;
  }

  state.available = true;
  state.device_name = led_dir->filename().string();
  if (const auto b = read_sysfs_file(*led_dir / "brightness")) {
    state.brightness = static_cast<int>(parse_ll(*b).value_or(0));
  }
  if (const auto mb = read_sysfs_file(*led_dir / "max_brightness")) {
    state.max_brightness = static_cast<int>(parse_ll(*mb).value_or(2));
  }

  std::size_t found_zones = 0;
  for (std::size_t i = 0; i < 4; ++i) {
    for (const std::string& attr : {std::format("zone{}_rgb", i), std::format("kbd_backlight_zone{}", i)}) {
      if (const auto content = read_sysfs_file(*led_dir / attr)) {
        if (const auto color = parse_rgb_triplet_or_hex(*content)) {
          state.zones[i] = *color;
          ++found_zones;
          break;
        }
      }
    }
  }
  if (found_zones != 4) {
    if (const auto mi = read_sysfs_file(*led_dir / "multi_intensity")) {
      const auto toks = split_ws(*mi);
      if (toks.size() == 12) {
        for (std::size_t z = 0; z < 4; ++z) {
          const std::size_t base = z * 3;
          state.zones[z] = RgbColor{
              static_cast<std::uint8_t>(std::clamp(parse_ll(toks[base]).value_or(0), 0LL, 255LL)),
              static_cast<std::uint8_t>(std::clamp(parse_ll(toks[base + 1]).value_or(0), 0LL, 255LL)),
              static_cast<std::uint8_t>(std::clamp(parse_ll(toks[base + 2]).value_or(0), 0LL, 255LL)),
          };
        }
        found_zones = 4;
      }
    }
  }
  state.supports_rgb_zones = found_zones == 4;
  return state;
}

std::expected<void, std::string> SysfsBackend::set_kbd_brightness(int value) const {
  if (value < 0 || value > 255) {
    return std::unexpected("keyboard brightness must be in range 0..255");
  }
  const auto led_dir = find_kbd_led_dir();
  if (!led_dir) {
    return std::unexpected("keyboard backlight sysfs LED not found");
  }
  int max_b = 255;
  if (const auto mb = read_sysfs_file(*led_dir / "max_brightness")) {
    if (const auto parsed = parse_ll(*mb); parsed && *parsed > 0) {
      max_b = static_cast<int>(*parsed);
    }
  }
  const int clamped = std::clamp(value, 0, max_b);
  return write_sysfs_file(*led_dir / "brightness", std::to_string(clamped));
}

std::expected<void, std::string> SysfsBackend::set_kbd_preset(KbdPreset preset) const {
  const auto led_dir = find_kbd_led_dir();
  if (!led_dir) {
    return std::unexpected("keyboard backlight sysfs LED not found");
  }
  int max_b = 2;
  if (const auto mb = read_sysfs_file(*led_dir / "max_brightness")) {
    if (const auto parsed = parse_ll(*mb); parsed && *parsed > 0) {
      max_b = static_cast<int>(*parsed);
    }
  }
  int target = 0;
  switch (preset) {
    case KbdPreset::Off:
      target = 0;
      break;
    case KbdPreset::Low:
      target = (max_b >= 2) ? (max_b / 2) : 1;
      break;
    case KbdPreset::High:
      target = max_b;
      break;
  }
  return write_sysfs_file(*led_dir / "brightness", std::to_string(target));
}

std::expected<void, std::string> SysfsBackend::set_kbd_rgb_zones(
    const std::array<RgbColor, 4>& zones) const {
  const auto led_dir = find_kbd_led_dir();
  if (!led_dir) {
    return std::unexpected("keyboard backlight sysfs LED not found");
  }
  std::error_code ec;
  std::array<fs::path, 4> paths;
  for (std::size_t i = 0; i < paths.size(); ++i) {
    for (const auto& attr : {std::format("zone{}_rgb", i), std::format("kbd_backlight_zone{}", i)}) {
      if (fs::exists(*led_dir / attr, ec)) {
        paths[i] = *led_dir / attr;
        break;
      }
    }
  }
  if (std::ranges::all_of(paths, [](const auto& p) { return !p.empty(); })) {
    for (std::size_t i = 0; i < paths.size(); ++i) {
      const auto& c = zones[i];
      if (auto r = write_sysfs_file(paths[i], std::format("{} {} {}", c.r, c.g, c.b)); !r) return r;
    }
    return {};
  }
  const fs::path mi = *led_dir / "multi_intensity";
  if (fs::exists(mi, ec)) {
    const auto cur = read_sysfs_file(mi).value_or("");
    if (split_ws(cur).size() == 12) {
      std::string payload;
      for (std::size_t i = 0; i < 4; ++i) {
        if (i > 0) {
          payload += " ";
        }
        payload += std::format("{} {} {}", zones[i].r, zones[i].g, zones[i].b);
      }
      return write_sysfs_file(mi, payload);
    }
    return std::unexpected("keyboard does not expose four independent RGB zones");
  }
  return std::unexpected("keyboard RGB zones sysfs interface not found");
}

FanTelemetry SysfsBackend::read_thermals() const {
  FanTelemetry out;
  const fs::path hwmon_dir = sysfs_root_ / "class/hwmon";
  for (const auto& entry : sorted_entries(hwmon_dir)) {
    const auto runtime = read_sysfs_file(entry / "device/power/runtime_status");
    if (runtime && (*runtime == "suspended" || *runtime == "suspending" || *runtime == "resuming")) continue;
    const std::string name = read_sysfs_file(entry / "name").value_or(entry.filename().string());

    for (int idx = 1; idx <= 16; ++idx) {
      const fs::path temp_path = entry / std::format("temp{}_input", idx);
      if (const auto raw = read_sysfs_file(temp_path)) {
        if (const auto milli = parse_ll(*raw)) {
          std::string label = read_sysfs_file(entry / std::format("temp{}_label", idx))
                                  .value_or(std::format("{} temp{}", name, idx));
          out.temps.push_back(TempSensor{
              name,
              std::move(label),
              static_cast<double>(*milli) / 1000.0,
          });
        }
      }
    }

    const bool legion_fan_hwmon = is_legion_hwmon_name(name);
    for (int idx = 1; idx <= 8; ++idx) {
      const fs::path fan_path = entry / std::format("fan{}_input", idx);
      if (const auto raw = read_sysfs_file(fan_path)) {
        if (const auto rpm = parse_ll(*raw)) {
          std::string label;
          if (const auto lbl = read_sysfs_file(entry / std::format("fan{}_label", idx));
              lbl && !lbl->empty()) {
            label = *lbl;
          } else if (legion_fan_hwmon) {
            switch (idx) {
              case 1:
                label = "CPU Fan";
                break;
              case 2:
                label = "GPU Fan";
                break;
              case 3:
              case 4:
                label = "System/PCH Fan";
                break;
              default:
                label = std::format("Fan {}", idx);
                break;
            }
          } else {
            label = std::format("Fan {}", idx);
          }

          FanReading reading;
          reading.hwmon_name = name;
          reading.label = std::move(label);
          reading.rpm = static_cast<int>(*rpm);
          if (const auto rmin = read_sysfs_file(entry / std::format("fan{}_min", idx))) {
            if (const auto v = parse_ll(*rmin)) {
              reading.min_rpm = static_cast<int>(*v);
            }
          }
          if (const auto rmax = read_sysfs_file(entry / std::format("fan{}_max", idx))) {
            if (const auto v = parse_ll(*rmax)) {
              reading.max_rpm = static_cast<int>(*v);
            }
          }
          if (const auto rtarget = read_sysfs_file(entry / std::format("fan{}_target", idx))) {
            if (const auto v = parse_ll(*rtarget)) {
              reading.target_rpm = static_cast<int>(*v);
            }
          }
          out.fans.push_back(std::move(reading));
        }
      }
    }

    if (to_lower_copy(name) == "legion_hwmon" || to_lower_copy(name) == "legion") {
      if (const auto c1 = read_sysfs_file(entry / "fan1_curve")) {
        out.fan1_curve = parse_curve_text(*c1);
        out.supports_custom_curve = true;
      }
      if (const auto c2 = read_sysfs_file(entry / "fan2_curve")) {
        out.fan2_curve = parse_curve_text(*c2);
        out.supports_custom_curve = true;
      }
      if (!out.supports_custom_curve) {
        std::vector<FanCurvePoint> auto_pts;
        for (int p = 1; p <= 10; ++p) {
          const auto t = read_sysfs_file(entry / std::format("pwm1_auto_point{}_temp", p));
          const auto v = read_sysfs_file(entry / std::format("pwm1_auto_point{}_pwm", p));
          if (t && v) {
            if (const auto tv = parse_ll(*t), pv = parse_ll(*v); tv && pv) {
              auto_pts.push_back(FanCurvePoint{
                  static_cast<int>(*tv > 200 ? *tv / 1000 : *tv),
                  static_cast<int>(*pv),
              });
            }
          }
        }
        if (!auto_pts.empty()) {
          out.fan1_curve = std::move(auto_pts);
          out.supports_custom_curve = true;
        }
      }
    }
  }

  if (!out.supports_custom_curve) {
    if (const auto c1 = find_legion_attr("fan1_curve")) {
      if (const auto raw = read_sysfs_file(*c1)) {
        out.fan1_curve = parse_curve_text(*raw);
        out.supports_custom_curve = true;
      }
    }
    if (const auto c2 = find_legion_attr("fan2_curve")) {
      if (const auto raw = read_sysfs_file(*c2)) {
        out.fan2_curve = parse_curve_text(*raw);
        out.supports_custom_curve = true;
      }
    }
  }

  return out;
}

std::expected<void, std::string> SysfsBackend::set_fan_curve(
    int fan_index, const std::vector<FanCurvePoint>& points) const {
  if (fan_index != 1 && fan_index != 2) {
    return std::unexpected("fan_index must be 1 or 2");
  }
  if (points.empty() || points.size() > 10) {
    return std::unexpected("fan curve must contain 1..10 points");
  }
  for (const auto& pt : points) {
    if (pt.temp_c < 0 || pt.temp_c > 110 || pt.rpm_or_pct < 0 || pt.rpm_or_pct > 10000) {
      return std::unexpected("fan curve point out of safe range");
    }
  }

  std::string encoded;
  for (std::size_t i = 0; i < points.size(); ++i) {
    if (i > 0) {
      encoded += " ";
    }
    encoded += std::format("{}:{}", points[i].temp_c, points[i].rpm_or_pct);
  }

  const std::string attr = std::format("fan{}_curve", fan_index);
  std::error_code ec;
  if (const auto hw = find_legion_hwmon_dir()) {
    const fs::path curve_path = *hw / attr;
    if (fs::exists(curve_path, ec)) {
      return write_sysfs_file(curve_path, encoded);
    }
    const fs::path first_temp = *hw / std::format("pwm{}_auto_point1_temp", fan_index);
    if (fs::exists(first_temp, ec)) {
      for (std::size_t i = 0; i < points.size(); ++i) {
        const auto p_idx = i + 1;
        auto r1 = write_sysfs_file(*hw / std::format("pwm{}_auto_point{}_temp", fan_index, p_idx),
                                   std::to_string(points[i].temp_c * 1000));
        if (!r1) {
          return r1;
        }
        auto r2 = write_sysfs_file(*hw / std::format("pwm{}_auto_point{}_pwm", fan_index, p_idx),
                                   std::to_string(std::clamp(points[i].rpm_or_pct, 0, 255)));
        if (!r2) {
          return r2;
        }
      }
      return {};
    }
  }
  if (const auto lp = find_legion_attr(attr)) {
    return write_sysfs_file(*lp, encoded);
  }
  return std::unexpected("custom fan curve sysfs interface not found");
}

std::optional<fs::path> SysfsBackend::find_power_limit_attr_dir(std::string_view attr) const {
  if (!is_valid_power_limit_attr_name(attr)) {
    return std::nullopt;
  }
  const fs::path fw_root = sysfs_root_ / "class/firmware-attributes";
  std::error_code ec;
  for (const auto& entry : sorted_entries(fw_root)) {
    if (!is_lenovo_wmi_fw_attr_dir(entry.filename().string())) {
      continue;
    }
    const fs::path attr_dir = entry / "attributes" / attr;
    if (fs::exists(attr_dir, ec) && fs::is_directory(attr_dir, ec)) {
      return attr_dir;
    }
  }
  return std::nullopt;
}

std::vector<PowerLimitAttribute> SysfsBackend::read_power_limits() const {
  std::vector<PowerLimitAttribute> out;
  const fs::path fw_root = sysfs_root_ / "class/firmware-attributes";
  std::error_code ec;
  for (const auto& entry : sorted_entries(fw_root)) {
    const std::string source_name = entry.filename().string();
    if (!is_lenovo_wmi_fw_attr_dir(source_name)) {
      continue;
    }
    const fs::path attrs_dir = entry / "attributes";
    for (const auto& attr_entry : sorted_entries(attrs_dir)) {
      if (!fs::is_directory(attr_entry, ec)) {
        continue;
      }
      const std::string attr_name = attr_entry.filename().string();
      if (!is_valid_power_limit_attr_name(attr_name)) {
        continue;
      }
      if (const auto type_val = read_sysfs_file(attr_entry / "type")) {
        if (to_lower_copy(*type_val) != "integer") {
          continue;
        }
      }
      const auto cur_raw = read_sysfs_file(attr_entry / "current_value");
      const auto min_raw = read_sysfs_file(attr_entry / "min_value");
      const auto max_raw = read_sysfs_file(attr_entry / "max_value");
      if (!cur_raw || !min_raw || !max_raw) {
        continue;
      }
      const auto cur_v = parse_ll(*cur_raw);
      const auto min_v = parse_ll(*min_raw);
      const auto max_v = parse_ll(*max_raw);
      if (!cur_v || !min_v || !max_v || *min_v > *max_v) {
        continue;
      }
      const auto def_raw = read_sysfs_file(attr_entry / "default_value");
      const auto def_v = def_raw ? parse_ll(*def_raw) : std::nullopt;
      const auto step_raw = read_sysfs_file(attr_entry / "scalar_increment");
      const auto step_v = step_raw ? parse_ll(*step_raw) : std::nullopt;

      PowerLimitAttribute item;
      item.name = attr_name;
      item.display_name = read_sysfs_file(attr_entry / "display_name").value_or(attr_name);
      item.source = source_name;
      item.current_value = static_cast<int>(*cur_v);
      item.default_value = static_cast<int>(def_v.value_or(*cur_v));
      item.min_value = static_cast<int>(*min_v);
      item.max_value = static_cast<int>(*max_v);
      item.scalar_increment = static_cast<int>(std::max(1LL, step_v.value_or(1)));
      out.push_back(std::move(item));
    }
  }
  return out;
}

std::expected<void, std::string> SysfsBackend::set_power_limit(std::string_view attr,
                                                               int value) const {
  if (!is_valid_power_limit_attr_name(attr)) {
    return std::unexpected(std::format("power limit attribute '{}' is not allowlisted", attr));
  }
  const auto attr_dir = find_power_limit_attr_dir(attr);
  if (!attr_dir) {
    return std::unexpected(std::format("power limit attribute '{}' not found", attr));
  }
  const auto min_raw = read_sysfs_file(*attr_dir / "min_value");
  const auto max_raw = read_sysfs_file(*attr_dir / "max_value");
  const auto min_v = min_raw ? parse_ll(*min_raw) : std::nullopt;
  const auto max_v = max_raw ? parse_ll(*max_raw) : std::nullopt;
  if (!min_v || !max_v) {
    return std::unexpected(std::format("power limit bounds missing for '{}'", attr));
  }
  if (value < *min_v || value > *max_v) {
    return std::unexpected(
        std::format("value {} out of bounds [{}, {}] for '{}'", value, *min_v, *max_v, attr));
  }
  return write_sysfs_file(*attr_dir / "current_value", std::to_string(value));
}

PowerLedState SysfsBackend::read_power_led() const {
  PowerLedState state;
  const auto led_dir = find_power_led_dir();
  if (!led_dir) {
    return state;
  }
  state.available = true;
  state.device_name = led_dir->filename().string();
  if (const auto b = read_sysfs_file(*led_dir / "brightness")) {
    state.brightness = static_cast<int>(parse_ll(*b).value_or(0));
  }
  if (const auto mb = read_sysfs_file(*led_dir / "max_brightness")) {
    state.max_brightness = static_cast<int>(parse_ll(*mb).value_or(1));
  }
  return state;
}

std::expected<void, std::string> SysfsBackend::set_power_led(int value) const {
  const auto led_dir = find_power_led_dir();
  if (!led_dir) {
    return std::unexpected("power button LED sysfs node not found");
  }
  int max_b = 1;
  if (const auto mb = read_sysfs_file(*led_dir / "max_brightness")) {
    if (const auto parsed = parse_ll(*mb); parsed && *parsed > 0) {
      max_b = static_cast<int>(*parsed);
    }
  }
  if (value < 0 || value > max_b) {
    return std::unexpected(std::format("power LED brightness must be in range 0..{}", max_b));
  }
  return write_sysfs_file(*led_dir / "brightness", std::to_string(value));
}

SystemSnapshot SysfsBackend::read_snapshot() const {
  SystemSnapshot snap;
  const auto [mode, source] = read_power_mode();
  snap.power_mode = mode;
  snap.power_mode_source = source;
  snap.available_power_modes = read_available_power_modes();
  snap.battery = read_battery();
  snap.switches = read_switches();
  snap.gpu = read_gpu_state();
  snap.keyboard = read_keyboard();
  snap.power_led = read_power_led();
  snap.thermals = read_thermals();
  snap.power_limits = read_power_limits();
  return snap;
}

}  // namespace llt
