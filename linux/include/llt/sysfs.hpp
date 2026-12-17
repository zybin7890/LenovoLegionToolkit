#pragma once

#include "llt/types.hpp"

#include <expected>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace llt {

class SysfsBackend {
 public:
  SysfsBackend();
  explicit SysfsBackend(std::filesystem::path sysfs_root, std::filesystem::path proc_root);

  [[nodiscard]] const std::filesystem::path& sysfs_root() const noexcept { return sysfs_root_; }
  [[nodiscard]] const std::filesystem::path& proc_root() const noexcept { return proc_root_; }

  [[nodiscard]] SystemSnapshot read_snapshot() const;
  [[nodiscard]] FanTelemetry read_thermals() const;
  [[nodiscard]] BatteryTelemetry read_battery() const;
  [[nodiscard]] HardwareSwitchesState read_switches() const;
  [[nodiscard]] GpuState read_gpu_state() const;
  [[nodiscard]] KbdBacklightState read_keyboard() const;
  [[nodiscard]] std::pair<PowerMode, std::string> read_power_mode() const;
  [[nodiscard]] std::vector<std::string> read_available_power_modes() const;
  [[nodiscard]] std::optional<bool> read_ac_online() const;
  [[nodiscard]] std::vector<PowerLimitAttribute> read_power_limits() const;
  [[nodiscard]] PowerLedState read_power_led() const;

  [[nodiscard]] std::expected<void, std::string> set_power_mode(PowerMode mode) const;
  [[nodiscard]] std::expected<void, std::string> set_conservation_mode(bool enabled) const;
  [[nodiscard]] std::expected<void, std::string> set_hybrid_mode(bool enabled) const;
  [[nodiscard]] std::expected<void, std::string> set_rapid_charge(bool enabled) const;
  [[nodiscard]] std::expected<void, std::string> set_charge_thresholds(int start_pct, int end_pct) const;
  [[nodiscard]] std::expected<void, std::string> set_hardware_switch(HardwareSwitch sw, bool enabled) const;
  [[nodiscard]] std::expected<void, std::string> set_kbd_brightness(int value) const;
  [[nodiscard]] std::expected<void, std::string> set_kbd_preset(KbdPreset preset) const;
  [[nodiscard]] std::expected<void, std::string> set_kbd_rgb_zones(const std::array<RgbColor, 4>& zones) const;
  [[nodiscard]] std::expected<void, std::string> set_fan_curve(int fan_index, const std::vector<FanCurvePoint>& points) const;
  [[nodiscard]] std::expected<void, std::string> set_power_limit(std::string_view attr, int value) const;
  [[nodiscard]] std::expected<void, std::string> set_power_led(int value) const;

 private:
  std::filesystem::path sysfs_root_;
  std::filesystem::path proc_root_;

  [[nodiscard]] std::optional<std::filesystem::path> find_ideapad_attr(std::string_view attr) const;
  [[nodiscard]] std::optional<std::filesystem::path> find_legion_attr(std::string_view attr) const;
  [[nodiscard]] std::optional<std::filesystem::path> find_kbd_led_dir() const;
  [[nodiscard]] std::optional<std::filesystem::path> find_power_led_dir() const;
  [[nodiscard]] std::optional<std::filesystem::path> find_battery_dir() const;
  [[nodiscard]] std::optional<std::filesystem::path> find_legion_hwmon_dir() const;
  [[nodiscard]] std::optional<std::filesystem::path> find_power_limit_attr_dir(std::string_view attr) const;

  [[nodiscard]] std::expected<std::string, std::string> read_sysfs_file(const std::filesystem::path& path) const;
  [[nodiscard]] std::expected<void, std::string> write_sysfs_file(const std::filesystem::path& path, std::string_view value) const;
  [[nodiscard]] bool is_under_root(const std::filesystem::path& candidate, const std::filesystem::path& root) const;
};

}  // namespace llt
