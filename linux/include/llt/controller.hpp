#pragma once

#include "llt/ipc.hpp"
#include "llt/sysfs.hpp"
#include "llt/types.hpp"

#include <array>
#include <expected>
#include <string>
#include <string_view>
#include <vector>

namespace llt {

class LegionController {
 public:
  LegionController();
  LegionController(SysfsBackend sysfs, IpcClient ipc);

  [[nodiscard]] bool using_daemon() const;
  [[nodiscard]] SystemSnapshot get_snapshot() const;
  [[nodiscard]] FanTelemetry get_thermals() const;
  [[nodiscard]] std::vector<PowerLimitAttribute> get_power_limits() const;
  [[nodiscard]] std::expected<std::string, std::string> get_status_json() const;
  [[nodiscard]] std::expected<std::string, std::string> get_fans_json() const;
  [[nodiscard]] std::expected<std::string, std::string> get_power_limits_json() const;

  [[nodiscard]] std::expected<void, std::string> set_power_mode(PowerMode mode) const;
  [[nodiscard]] std::expected<void, std::string> set_conservation_mode(bool enabled) const;
  [[nodiscard]] std::expected<void, std::string> set_hybrid_mode(bool enabled) const;
  [[nodiscard]] std::expected<void, std::string> set_rapid_charge(bool enabled) const;
  [[nodiscard]] std::expected<void, std::string> set_charge_thresholds(int start_pct, int end_pct) const;
  [[nodiscard]] std::expected<void, std::string> set_hardware_switch(HardwareSwitch sw, bool enabled) const;
  [[nodiscard]] std::expected<void, std::string> set_kbd_preset(KbdPreset preset) const;
  [[nodiscard]] std::expected<void, std::string> set_kbd_brightness(int value) const;
  [[nodiscard]] std::expected<void, std::string> set_kbd_rgb_zones(const std::array<RgbColor, 4>& zones) const;
  [[nodiscard]] std::expected<void, std::string> set_fan_curve(int fan_index, const std::vector<FanCurvePoint>& points) const;
  [[nodiscard]] std::expected<void, std::string> set_power_limit(std::string_view attr, int value) const;
  [[nodiscard]] std::expected<void, std::string> set_power_led(int value) const;
  [[nodiscard]] std::expected<void, std::string> set_automation(const AutomationConfig& cfg) const;
  [[nodiscard]] std::expected<void, std::string> reload_daemon_config() const;

 private:
  SysfsBackend sysfs_;
  IpcClient ipc_;

  [[nodiscard]] bool should_use_ipc() const;
  [[nodiscard]] std::expected<void, std::string> send_ipc_mutation(std::string_view cmd) const;
};

}  // namespace llt
