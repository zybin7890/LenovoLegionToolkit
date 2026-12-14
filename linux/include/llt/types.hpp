#pragma once

#include <array>
#include <cstdint>
#include <expected>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace llt {

enum class PowerMode : std::uint8_t {
  Quiet = 0,
  Balanced = 1,
  Performance = 2,
  Custom = 3,
  Unknown = 255
};

enum class HardwareSwitch : std::uint8_t {
  FnLock,
  Touchpad,
  CameraPower,
  UsbCharging,
  Overdrive
};

enum class KbdPreset : std::uint8_t {
  Off,
  Low,
  High
};

struct BatteryTelemetry {
  bool present{false};
  std::string name;
  std::string status{"Unknown"};
  int capacity_pct{-1};
  double power_watts{0.0};
  double voltage_volts{0.0};
  double temp_celsius{0.0};
  bool has_temp{false};
  int cycle_count{-1};
  double health_pct{-1.0};
  std::optional<bool> conservation_mode;
  std::optional<bool> rapid_charge;
  std::optional<bool> ac_online;
};

struct HardwareSwitchesState {
  std::optional<bool> fn_lock;
  std::optional<bool> touchpad;
  std::optional<bool> camera_power;
  std::optional<bool> usb_charging;
  std::optional<bool> overdrive;
};

struct GpuDeviceInfo {
  std::string slot;
  std::string vendor_id;
  std::string vendor_name;
  std::string device_id;
  std::string drm_card;
  std::string runtime_status;
  std::string driver_model;
};

struct GpuState {
  std::optional<bool> hybrid_mode;
  std::optional<bool> gsync_enabled;
  std::string mode_summary{"Unknown"};
  std::vector<GpuDeviceInfo> devices;
};

struct RgbColor {
  std::uint8_t r{0};
  std::uint8_t g{0};
  std::uint8_t b{0};
};

struct KbdBacklightState {
  bool available{false};
  std::string device_name;
  int brightness{0};
  int max_brightness{0};
  bool supports_rgb_zones{false};
  std::array<RgbColor, 4> zones{};
};

struct TempSensor {
  std::string hwmon_name;
  std::string label;
  double celsius{0.0};
};

struct FanReading {
  std::string hwmon_name;
  std::string label;
  int rpm{0};
};

struct FanCurvePoint {
  int temp_c{0};
  int rpm_or_pct{0};
};

struct FanTelemetry {
  std::vector<TempSensor> temps;
  std::vector<FanReading> fans;
  std::vector<FanCurvePoint> fan1_curve;
  std::vector<FanCurvePoint> fan2_curve;
  bool supports_custom_curve{false};
};

struct SystemSnapshot {
  PowerMode power_mode{PowerMode::Unknown};
  std::string power_mode_source{"unavailable"};
  std::vector<std::string> available_power_modes;
  BatteryTelemetry battery;
  HardwareSwitchesState switches;
  GpuState gpu;
  KbdBacklightState keyboard;
  FanTelemetry thermals;
};

struct AutomationProfile {
  std::optional<PowerMode> power_mode;
  std::optional<int> kbd_brightness;
  std::optional<bool> overdrive;
  std::optional<bool> conservation_mode;
};

struct AutomationConfig {
  bool enabled{false};
  int poll_interval_ms{2000};
  AutomationProfile on_ac;
  AutomationProfile on_battery;
  std::string loaded_from;
};

[[nodiscard]] std::string_view to_string(PowerMode mode) noexcept;
[[nodiscard]] std::optional<PowerMode> parse_power_mode(std::string_view text) noexcept;

[[nodiscard]] std::string_view to_string(HardwareSwitch sw) noexcept;
[[nodiscard]] std::string_view to_cli_name(HardwareSwitch sw) noexcept;
[[nodiscard]] std::optional<HardwareSwitch> parse_hardware_switch(std::string_view text) noexcept;

[[nodiscard]] std::optional<bool> parse_on_off(std::string_view text) noexcept;
[[nodiscard]] std::string json_escape(std::string_view input);
[[nodiscard]] std::string to_json(const FanTelemetry& thermals);
[[nodiscard]] std::string to_json(const SystemSnapshot& snapshot);
[[nodiscard]] std::string format_status_human(const SystemSnapshot& snapshot);
[[nodiscard]] std::string format_fans_human(const FanTelemetry& thermals);

}  // namespace llt
