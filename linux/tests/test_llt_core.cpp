#include "llt/config.hpp"
#include "llt/ipc.hpp"
#include "llt/sysfs.hpp"
#include "llt/types.hpp"
#include "test_helpers.hpp"

#include <cmath>
#include <cstdlib>
#include <iostream>

int main() {
  llt_test::SyntheticLegionEnv env("core");
  const llt::SysfsBackend backend(env.sysfs, env.procfs);

  // 1. Snapshot read checks
  const auto snap = backend.read_snapshot();
  LLT_CHECK(snap.power_mode == llt::PowerMode::Balanced);
  LLT_CHECK(snap.power_mode_source == "acpi_platform_profile");
  LLT_CHECK(snap.battery.present);
  LLT_CHECK(snap.battery.capacity_pct == 78);
  LLT_CHECK(std::abs(snap.battery.power_watts - 24.5) < 0.01);
  LLT_CHECK(std::abs(snap.battery.voltage_volts - 16.2) < 0.01);
  LLT_CHECK(snap.battery.has_temp && std::abs(snap.battery.temp_celsius - 31.5) < 0.01);
  LLT_CHECK(snap.battery.cycle_count == 42);
  LLT_CHECK(std::abs(snap.battery.health_pct - 95.0) < 0.01);
  LLT_CHECK(snap.battery.ac_online == true);
  LLT_CHECK(snap.battery.conservation_mode == false);
  LLT_CHECK(snap.battery.rapid_charge == false);

  LLT_CHECK(snap.switches.fn_lock == false);
  LLT_CHECK(snap.switches.touchpad == true);
  LLT_CHECK(snap.switches.camera_power == true);
  LLT_CHECK(snap.switches.usb_charging == false);
  LLT_CHECK(snap.switches.overdrive == false);

  LLT_CHECK(snap.gpu.hybrid_mode == true);
  LLT_CHECK(snap.gpu.devices.size() == 2);
  LLT_CHECK(snap.gpu.devices[0].vendor_name == "NVIDIA");
  LLT_CHECK(snap.gpu.devices[0].driver_model.find("RTX 4060") != std::string::npos);

  LLT_CHECK(snap.keyboard.available);
  LLT_CHECK(snap.keyboard.brightness == 1);
  LLT_CHECK(snap.keyboard.max_brightness == 2);
  LLT_CHECK(snap.keyboard.supports_rgb_zones);

  LLT_CHECK(snap.thermals.temps.size() == 3);
  LLT_CHECK(snap.thermals.fans.size() == 2);
  LLT_CHECK(snap.thermals.fans[0].rpm == 2400);
  LLT_CHECK(snap.thermals.fans[1].rpm == 2200);
  LLT_CHECK(snap.thermals.supports_custom_curve);
  LLT_CHECK(snap.thermals.fan1_curve.size() == 3);

  // 2. Mutations & readback
  LLT_CHECK(backend.set_power_mode(llt::PowerMode::Performance).has_value());
  LLT_CHECK(backend.read_power_mode().first == llt::PowerMode::Performance);

  LLT_CHECK(backend.set_conservation_mode(true).has_value());
  LLT_CHECK(backend.set_rapid_charge(true).has_value());
  LLT_CHECK(backend.set_hardware_switch(llt::HardwareSwitch::FnLock, true).has_value());
  LLT_CHECK(backend.set_hardware_switch(llt::HardwareSwitch::Overdrive, true).has_value());
  LLT_CHECK(backend.set_kbd_preset(llt::KbdPreset::High).has_value());
  LLT_CHECK(backend.read_keyboard().brightness == 2);

  std::array<llt::RgbColor, 4> zones{{
      {0xff, 0x00, 0x00},
      {0x00, 0xff, 0x00},
      {0x00, 0x00, 0xff},
      {0xff, 0xff, 0xff},
  }};
  LLT_CHECK(backend.set_kbd_rgb_zones(zones).has_value());
  const auto k2 = backend.read_keyboard();
  LLT_CHECK(k2.zones[0].r == 0xff && k2.zones[1].g == 0xff && k2.zones[2].b == 0xff);

  LLT_CHECK(backend.set_fan_curve(1, {{40, 1500}, {65, 3000}, {85, 4500}}).has_value());
  const auto th2 = backend.read_thermals();
  LLT_CHECK(th2.fan1_curve.size() == 3 && th2.fan1_curve[1].rpm_or_pct == 3000);

  // 3. Env override test (LLT_SYSFS_ROOT / LLT_PROC_ROOT)
  ::setenv("LLT_SYSFS_ROOT", env.sysfs.c_str(), 1);
  ::setenv("LLT_PROC_ROOT", env.procfs.c_str(), 1);
  const llt::SysfsBackend env_backend;
  LLT_CHECK(env_backend.read_power_mode().first == llt::PowerMode::Performance);
  ::unsetenv("LLT_SYSFS_ROOT");
  ::unsetenv("LLT_PROC_ROOT");

  // 4. Config INI roundtrip
  llt::AutomationConfig cfg;
  cfg.enabled = true;
  cfg.poll_interval_ms = 1500;
  cfg.on_ac.power_mode = llt::PowerMode::Performance;
  cfg.on_ac.kbd_brightness = 2;
  cfg.on_ac.overdrive = true;
  cfg.on_battery.power_mode = llt::PowerMode::Quiet;
  cfg.on_battery.kbd_brightness = 0;
  cfg.on_battery.conservation_mode = true;
  const auto ini_path = env.root / "config.ini";
  LLT_CHECK(llt::save_automation_config(cfg, ini_path).has_value());
  ::setenv("LLT_CONFIG_PATH", ini_path.c_str(), 1);
  const auto loaded = llt::load_automation_config();
  LLT_CHECK(loaded.enabled == true);
  LLT_CHECK(loaded.poll_interval_ms == 1500);
  LLT_CHECK(loaded.on_ac.power_mode == llt::PowerMode::Performance);
  LLT_CHECK(loaded.on_battery.power_mode == llt::PowerMode::Quiet);
  ::unsetenv("LLT_CONFIG_PATH");

  // 5. Security / negative parser tests
  LLT_CHECK(!llt::parse_and_validate_ipc_request("SET_MODE ../performance").has_value());
  LLT_CHECK(!llt::parse_and_validate_ipc_request("SET_SWITCH fn-lock on;id").has_value());
  LLT_CHECK(!llt::parse_and_validate_ipc_request("SET_KBD 300").has_value());
  LLT_CHECK(!llt::parse_and_validate_ipc_request("SET_FAN_CURVE 3 50:2000").has_value());
  LLT_CHECK(!llt::parse_and_validate_ipc_request(std::string(1500, 'A')).has_value());

  std::cout << "test_llt_core passed\n";
  return 0;
}
