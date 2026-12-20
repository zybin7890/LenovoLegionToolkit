#include "llt/config.hpp"
#include "llt/ipc.hpp"
#include "llt/sysfs.hpp"
#include "llt/types.hpp"
#include "test_helpers.hpp"

#include <cmath>
#include <cstdlib>
#include <filesystem>
#include <iostream>
#include <sys/stat.h>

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

  const auto power = env.sysfs / "class/hwmon/hwmon1/device/power/runtime_status";
  llt_test::write_text(power, "suspended\n");
  LLT_CHECK(backend.read_thermals().temps.size() == 2);
  llt_test::write_text(power, "active\n");
  LLT_CHECK(backend.read_thermals().temps.size() == 3);

  // 2. Mutations & readback
  LLT_CHECK(backend.set_power_mode(llt::PowerMode::Performance).has_value());
  LLT_CHECK(backend.read_power_mode().first == llt::PowerMode::Performance);

  const auto hybrid_path = env.sysfs / "devices/platform/legion_laptop/hybrid_mode";
  llt_test::write_text(hybrid_path, "2\n");
  LLT_CHECK(!backend.read_gpu_state().hybrid_mode.has_value());
  LLT_CHECK(!backend.set_hybrid_mode(false));
  LLT_CHECK(llt_test::read_text(hybrid_path) == "2");
  std::filesystem::remove(hybrid_path);
  LLT_CHECK(!backend.set_hybrid_mode(true));
  LLT_CHECK(!std::filesystem::exists(hybrid_path));
  llt_test::write_text(hybrid_path, "off\n");
  LLT_CHECK(backend.set_hybrid_mode(true));
  LLT_CHECK(llt_test::read_text(hybrid_path) == "on");
  LLT_CHECK(backend.read_gpu_state().hybrid_mode == true);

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

  // A single-zone keyboard or partial RGB interface cannot apply four colors.
  const auto led = env.sysfs / "class/leds/rgb:kbd_backlight";
  std::filesystem::remove(led / "zone3_rgb");
  llt_test::write_text(led / "multi_intensity", "12 23 34\n");
  LLT_CHECK(!backend.read_keyboard().supports_rgb_zones);
  zones[0].r = 42;
  LLT_CHECK(!backend.set_kbd_rgb_zones(zones));
  LLT_CHECK(backend.read_keyboard().zones[0].r == 255);
  LLT_CHECK(!backend.set_power_mode(llt::PowerMode::Extreme));
  LLT_CHECK(backend.read_power_mode().first == llt::PowerMode::Performance);

  // The first AC source is offline but a second supply powers the laptop.
  const auto supplies = env.sysfs / "class/power_supply";
  llt_test::write_text(supplies / "AC/online", "0\n");
  llt_test::write_text(supplies / "C0/type", "USB_PD\n");
  llt_test::write_text(supplies / "C0/online", "1\n");
  LLT_CHECK(backend.read_ac_online() == true);
  llt_test::write_text(supplies / "C0/scope", "Device\n");
  LLT_CHECK(backend.read_ac_online() == false);

  // 3. Env override test (LLT_SYSFS_ROOT / LLT_PROC_ROOT)
  ::setenv("LLT_SYSFS_ROOT", env.sysfs.c_str(), 1);
  ::setenv("LLT_PROC_ROOT", env.procfs.c_str(), 1);
  const llt::SysfsBackend env_backend;
  LLT_CHECK(env_backend.read_power_mode().first == llt::PowerMode::Performance);
  ::unsetenv("LLT_SYSFS_ROOT");
  ::unsetenv("LLT_PROC_ROOT");

  // 4. Config INI roundtrip (including extended Linux-feasible profile actions)
  llt::AutomationConfig cfg;
  cfg.enabled = true;
  cfg.poll_interval_ms = 1500;
  cfg.on_ac.power_mode = llt::PowerMode::Performance;
  cfg.on_ac.kbd_brightness = 2;
  cfg.on_ac.overdrive = true;
  cfg.on_ac.rapid_charge = true;
  cfg.on_ac.fn_lock = true;
  cfg.on_ac.touchpad = true;
  cfg.on_ac.camera_power = true;
  cfg.on_ac.usb_charging = true;
  cfg.on_ac.power_led = true;
  cfg.on_ac.fan_max_speed = false;
  cfg.on_ac.display_refresh_hz = 240;
  cfg.on_ac.display_resolution = "2560x1600";
  cfg.on_ac.display_hdr = true;
  cfg.on_ac.display_brightness = 80;
  cfg.on_ac.gpu_hybrid_mode = false;
  cfg.on_ac.audio_volume = 65;
  cfg.on_ac.audio_mute = false;
  cfg.on_ac.mic_mute = false;
  cfg.on_ac.wifi = true;
  cfg.on_ac.kbd_rgb_zones = std::array<llt::RgbColor, 4>{{{255, 0, 0}, {0, 255, 0}, {0, 0, 255}, {255, 255, 255}}};
  cfg.on_battery.power_mode = llt::PowerMode::Quiet;
  cfg.on_battery.kbd_brightness = 0;
  cfg.on_battery.conservation_mode = true;
  cfg.on_battery.overnight_charge = true;
  cfg.on_battery.display_refresh_hz = 60;
  cfg.on_battery.gpu_hybrid_mode = true;
  cfg.on_battery.gpu_kill_apps = true;
  cfg.on_battery.display_turn_off = false;
  cfg.on_battery.notification_text = "Battery saver active";
  cfg.on_battery.macro_id = "pad1";
  cfg.on_battery.script_path = "/usr/local/bin/battery-hook.sh";
  cfg.on_battery.script_args = "--quiet";
  const auto ini_path = env.root / "config.ini";
  LLT_CHECK(llt::save_automation_config(cfg, ini_path).has_value());
  ::setenv("LLT_SYSTEM_CONFIG", (env.root / "system/config.ini").c_str(), 1);
  ::setenv("LLT_CONFIG_PATH", ini_path.c_str(), 1);
  const auto loaded = llt::load_automation_config();
  LLT_CHECK(loaded.enabled == true);
  LLT_CHECK(loaded.poll_interval_ms == 1500);
  LLT_CHECK(loaded.on_ac.power_mode == llt::PowerMode::Performance);
  LLT_CHECK(loaded.on_ac.rapid_charge == true);
  LLT_CHECK(loaded.on_ac.fn_lock == true);
  LLT_CHECK(loaded.on_ac.display_refresh_hz == 240);
  LLT_CHECK(loaded.on_ac.display_resolution == "2560x1600");
  LLT_CHECK(loaded.on_ac.display_hdr == true);
  LLT_CHECK(loaded.on_ac.display_brightness == 80);
  LLT_CHECK(loaded.on_ac.gpu_hybrid_mode == false);
  LLT_CHECK(loaded.on_ac.audio_volume == 65);
  LLT_CHECK(loaded.on_ac.kbd_rgb_zones.has_value() && (*loaded.on_ac.kbd_rgb_zones)[0].r == 255);
  LLT_CHECK(loaded.on_battery.power_mode == llt::PowerMode::Quiet);
  LLT_CHECK(loaded.on_battery.overnight_charge == true);
  LLT_CHECK(loaded.on_battery.display_refresh_hz == 60);
  LLT_CHECK(loaded.on_battery.gpu_kill_apps == true);
  LLT_CHECK(loaded.on_battery.macro_id == "pad1");
  LLT_CHECK(loaded.on_battery.notification_text == "Battery saver active");
  LLT_CHECK(loaded.on_battery.script_path == "/usr/local/bin/battery-hook.sh");
  LLT_CHECK(loaded.on_battery.script_args == "--quiet");
  ::unsetenv("LLT_CONFIG_PATH");

  // 4b. Structured AutomationRule / AutomationStep bijection, INI & JSON roundtrip, validation
  for (int i = 0; i <= static_cast<int>(llt::AutomationTriggerKind::UserInactivity); ++i) {
    const auto k = static_cast<llt::AutomationTriggerKind>(i);
    LLT_CHECK(llt::parse_automation_trigger(llt::to_string(k)) == k);
  }
  for (int i = 0; i <= static_cast<int>(llt::AutomationActionKind::Delay); ++i) {
    const auto k = static_cast<llt::AutomationActionKind>(i);
    LLT_CHECK(llt::parse_automation_action(llt::to_string(k)) == k);
  }
  llt::AutomationRule ac_rule;
  ac_rule.id = "r1";
  ac_rule.name = "Gaming | Boost";
  ac_rule.enabled = true;
  ac_rule.trigger = llt::AutomationTriggerKind::GameStarted;
  ac_rule.steps = {
      {llt::AutomationActionKind::PowerMode, "performance", "", false, true},
      {llt::AutomationActionKind::FanMaxSpeed, "on", "", false, true},
      {llt::AutomationActionKind::DisplayRefreshRate, "240", "", false, true},
      {llt::AutomationActionKind::DisplayHdr, "on", "", false, true},
      {llt::AutomationActionKind::KbdRgbZones, "#ff0000,#00ff00,#0000ff,#ffffff", "", false, true},
      {llt::AutomationActionKind::Notification, "Game|Boost ON", "", false, true},
      {llt::AutomationActionKind::RunScript, "/usr/bin/true", "--flag", true, false},
  };
  llt::AutomationRule dc_rule;
  dc_rule.id = "r2";
  dc_rule.name = "Battery Saver";
  dc_rule.enabled = true;
  dc_rule.trigger = llt::AutomationTriggerKind::BatteryBelow;
  dc_rule.battery_pct = 30;
  dc_rule.steps = {
      {llt::AutomationActionKind::ConservationMode, "on", "", false, true},
      {llt::AutomationActionKind::DisplayRefreshRate, "60", "", false, true},
      {llt::AutomationActionKind::SpeakerVolume, "35", "", false, true},
      {llt::AutomationActionKind::DeactivateGpuKillApps, "", "", false, true},
      {llt::AutomationActionKind::Macro, "pad0", "", false, true},
  };
  const auto rules_path = env.root / "rules.ini";
  LLT_CHECK(llt::save_automation_rules({ac_rule, dc_rule}, rules_path).has_value());
  const auto loaded_rules = llt::load_automation_rules(rules_path);
  LLT_CHECK(loaded_rules.size() == 2);
  LLT_CHECK(loaded_rules[0].name == "Gaming | Boost");
  LLT_CHECK(loaded_rules[0].trigger == llt::AutomationTriggerKind::GameStarted);
  LLT_CHECK(loaded_rules[0].steps.size() == 7);
  LLT_CHECK(loaded_rules[0].steps[5].value == "Game|Boost ON");
  LLT_CHECK(loaded_rules[0].steps[6].wait_for_exit == true && loaded_rules[0].steps[6].silent == false);
  LLT_CHECK(loaded_rules[1].battery_pct == 30);
  LLT_CHECK(llt::to_json(loaded_rules[0]).find("\"trigger\":\"game_started\"") != std::string::npos);

  // Negative rule validation checks
  LLT_CHECK(!llt::validate_automation_step({llt::AutomationActionKind::RunScript, "relative.sh", ""}).has_value());
  LLT_CHECK(!llt::validate_automation_step({llt::AutomationActionKind::RunScript, "/tmp/../evil.sh", ""}).has_value());
  LLT_CHECK(!llt::validate_automation_step({llt::AutomationActionKind::CloseApp, "/usr/bin/app", ""}).has_value());
  LLT_CHECK(!llt::validate_automation_step({llt::AutomationActionKind::DisplayRefreshRate, "10", ""}).has_value());
  LLT_CHECK(!llt::validate_automation_step({llt::AutomationActionKind::DisplayResolution, "badres", ""}).has_value());
  LLT_CHECK(!llt::validate_automation_step({llt::AutomationActionKind::KbdRgbZones, "#ff0000,#00ff00", ""}).has_value());
  LLT_CHECK(!llt::validate_automation_step({llt::AutomationActionKind::SpeakerVolume, "150", ""}).has_value());
  LLT_CHECK(!llt::validate_automation_step({llt::AutomationActionKind::Delay, "0", ""}).has_value());
  LLT_CHECK(!llt::validate_automation_step({llt::AutomationActionKind::Macro, "../escape", ""}).has_value());
  LLT_CHECK(!llt::parse_automation_rules_ini("[rule.0]\nname=Bad\ntrigger=bogus\nstep=delay|1\n").has_value());

  // 5. Security / negative parser tests
  LLT_CHECK(!llt::parse_and_validate_ipc_request("SET_MODE ../performance").has_value());
  LLT_CHECK(!llt::parse_and_validate_ipc_request("SET_SWITCH fn-lock on;id").has_value());
  LLT_CHECK(!llt::parse_and_validate_ipc_request("SET_KBD 300").has_value());
  LLT_CHECK(!llt::parse_and_validate_ipc_request("SET_FAN_CURVE 3 50:2000").has_value());
  LLT_CHECK(!llt::parse_and_validate_ipc_request(std::string(1500, 'A')).has_value());
  LLT_CHECK(!llt::parse_and_validate_ipc_request("SET_POWER_LIMIT unknown_attr 100").has_value());
  LLT_CHECK(!llt::parse_and_validate_ipc_request("SET_POWER_LIMIT ../ppt_pl1_spl 100").has_value());
  LLT_CHECK(!llt::parse_and_validate_ipc_request("SET_CHARGE_THRESHOLD 85 80").has_value());

  // 6. v1.1.0 Linux 7.0 / Lenovo Y9000P features
  {
    llt_test::SyntheticLegionEnv env7("linux7");
    namespace fs = std::filesystem;

    // 6a. PowerMode::Extreme (max-power)
    llt_test::write_text(env7.sysfs / "firmware/acpi/platform_profile_choices",
                         "low-power balanced performance max-power custom\n");
    llt_test::write_text(env7.sysfs / "firmware/acpi/platform_profile", "max-power\n");

    // 6b. lenovo_wmi_other hwmon (replace legion_hwmon) + firmware-attributes power limits
    fs::remove_all(env7.sysfs / "class/hwmon/hwmon0");
    const fs::path hw_wmi = env7.sysfs / "class/hwmon/hwmon6";
    llt_test::write_text(hw_wmi / "name", "lenovo_wmi_other\n");
    llt_test::write_text(hw_wmi / "fan1_input", "2400\n");
    llt_test::write_text(hw_wmi / "fan1_min", "1600\n");
    llt_test::write_text(hw_wmi / "fan1_max", "5200\n");
    llt_test::write_text(hw_wmi / "fan1_target", "2500\n");
    llt_test::write_text(hw_wmi / "fan2_input", "2300\n");
    llt_test::write_text(hw_wmi / "fan4_input", "1800\n");

    const fs::path fw_attrs = env7.sysfs / "class/firmware-attributes/lenovo-wmi-other-0/attributes";
    llt_test::write_text(fw_attrs / "ppt_pl1_spl/current_value", "90\n");
    llt_test::write_text(fw_attrs / "ppt_pl1_spl/default_value", "90\n");
    llt_test::write_text(fw_attrs / "ppt_pl1_spl/min_value", "50\n");
    llt_test::write_text(fw_attrs / "ppt_pl1_spl/max_value", "165\n");
    llt_test::write_text(fw_attrs / "ppt_pl1_spl/scalar_increment", "1\n");
    llt_test::write_text(fw_attrs / "ppt_pl1_spl/display_name", "Set the CPU sustained power limit\n");
    llt_test::write_text(fw_attrs / "ppt_pl1_spl/type", "integer\n");

    llt_test::write_text(fw_attrs / "ppt_pl2_sppt/current_value", "125\n");
    llt_test::write_text(fw_attrs / "ppt_pl2_sppt/min_value", "60\n");
    llt_test::write_text(fw_attrs / "ppt_pl2_sppt/max_value", "210\n");
    llt_test::write_text(fw_attrs / "ppt_pl2_sppt/type", "integer\n");

    // 6c. BAT0 charge_types & thresholds (without ideapad conservation_mode/rapid_charge)
    fs::remove(env7.sysfs / "bus/platform/drivers/ideapad_acpi/VPC2004:00/conservation_mode");
    fs::remove(env7.sysfs / "bus/platform/drivers/ideapad_acpi/VPC2004:00/rapid_charge");
    llt_test::write_text(env7.sysfs / "class/power_supply/BAT0/charge_types",
                         "Fast [Standard] Long_Life\n");
    llt_test::write_text(env7.sysfs / "class/power_supply/BAT0/charge_control_start_threshold", "40\n");
    llt_test::write_text(env7.sysfs / "class/power_supply/BAT0/charge_control_end_threshold", "60\n");

    // 6d. Suspended dGPU with active proc fd -> must NOT report blockers when suspended
    llt_test::write_text(env7.sysfs / "bus/pci/devices/0000:01:00.0/power_state", "D3hot\n");
    fs::create_directories(env7.sysfs / "class/drm/renderD129");
    fs::create_symlink("../../../bus/pci/devices/0000:01:00.0",
                       env7.sysfs / "class/drm/renderD129/device");
    llt_test::write_text(env7.procfs / "1234/comm", "cuda-worker\n");
    fs::create_directories(env7.procfs / "1234/fd");
    fs::create_symlink("/dev/nvidia0", env7.procfs / "1234/fd/3");

    const llt::SysfsBackend b7(env7.sysfs, env7.procfs);
    const auto s7 = b7.read_snapshot();
    LLT_CHECK(s7.power_mode == llt::PowerMode::Extreme);
    LLT_CHECK(llt::parse_power_mode("extreme") == llt::PowerMode::Extreme);
    LLT_CHECK(llt::parse_power_mode("max-power") == llt::PowerMode::Extreme);
    LLT_CHECK(b7.set_power_mode(llt::PowerMode::Quiet).has_value());
    LLT_CHECK(llt_test::read_text(env7.sysfs / "firmware/acpi/platform_profile") == "low-power");
    LLT_CHECK(b7.set_power_mode(llt::PowerMode::Extreme).has_value());
    LLT_CHECK(llt_test::read_text(env7.sysfs / "firmware/acpi/platform_profile") == "max-power");

    // Verify lenovo_wmi_other fans
    LLT_CHECK(s7.thermals.fans.size() == 3);
    LLT_CHECK(s7.thermals.fans[0].label == "CPU Fan");
    LLT_CHECK(s7.thermals.fans[0].min_rpm == 1600);
    LLT_CHECK(s7.thermals.fans[0].max_rpm == 5200);
    LLT_CHECK(s7.thermals.fans[0].target_rpm == 2500);
    LLT_CHECK(s7.thermals.fans[1].label == "GPU Fan");
    LLT_CHECK(s7.thermals.fans[2].label == "System/PCH Fan");
    LLT_CHECK(!s7.thermals.supports_custom_curve);

    // Verify power limits read + validated write
    LLT_CHECK(s7.power_limits.size() == 2);
    LLT_CHECK(s7.power_limits[0].name == "ppt_pl1_spl");
    LLT_CHECK(s7.power_limits[0].current_value == 90);
    LLT_CHECK(b7.set_power_limit("ppt_pl1_spl", 110).has_value());
    LLT_CHECK(llt_test::read_text(fw_attrs / "ppt_pl1_spl/current_value") == "110");
    LLT_CHECK(!b7.set_power_limit("ppt_pl1_spl", 40).has_value());
    LLT_CHECK(!b7.set_power_limit("ppt_pl1_spl", 200).has_value());
    LLT_CHECK(!b7.set_power_limit("evil_attr", 100).has_value());

    // Verify battery charge_types & thresholds
    LLT_CHECK(s7.battery.charge_type == "Standard");
    LLT_CHECK(s7.battery.conservation_mode == false);
    LLT_CHECK(s7.battery.rapid_charge == false);
    LLT_CHECK(s7.battery.charge_start_threshold == 40);
    LLT_CHECK(s7.battery.charge_end_threshold == 60);
    LLT_CHECK(b7.set_rapid_charge(true).has_value());
    LLT_CHECK(llt_test::read_text(env7.sysfs / "class/power_supply/BAT0/charge_types") == "Fast");
    llt_test::write_text(env7.sysfs / "class/power_supply/BAT0/charge_types",
                         "[Fast] Standard Long_Life\n");
    LLT_CHECK(b7.read_battery().rapid_charge == true);
    LLT_CHECK(b7.set_conservation_mode(true).has_value());
    LLT_CHECK(llt_test::read_text(env7.sysfs / "class/power_supply/BAT0/charge_types") == "Long_Life");
    llt_test::write_text(env7.sysfs / "class/power_supply/BAT0/charge_types",
                         "Fast Standard [Long_Life]\n");
    LLT_CHECK(b7.read_battery().conservation_mode == true);
    LLT_CHECK(b7.set_rapid_charge(false));
    LLT_CHECK(b7.read_battery().conservation_mode == true);
    llt_test::write_text(env7.sysfs / "class/power_supply/BAT0/charge_types",
                         "Standard [Long_Life]\n");
    LLT_CHECK(!b7.read_battery().rapid_charge);
    LLT_CHECK(!b7.set_rapid_charge(true));
    LLT_CHECK(b7.set_charge_thresholds(75, 80).has_value());
    LLT_CHECK(llt_test::read_text(env7.sysfs / "class/power_supply/BAT0/charge_control_start_threshold") == "75");
    LLT_CHECK(llt_test::read_text(env7.sysfs / "class/power_supply/BAT0/charge_control_end_threshold") == "80");
    LLT_CHECK(!b7.set_charge_thresholds(80, 80).has_value());

    // Verify sleep-safe dGPU + blockers when awake + unreadable PID graceful skip
    LLT_CHECK(s7.gpu.devices[0].power_state == "D3hot");
    LLT_CHECK(s7.gpu.blockers.empty());
    llt_test::write_text(env7.sysfs / "bus/pci/devices/0000:01:00.0/power/runtime_status", "active\n");
    llt_test::write_text(env7.sysfs / "bus/pci/devices/0000:01:00.0/power_state", "D0\n");
    llt_test::write_text(env7.procfs / "2345/comm", "render-app\n");
    fs::create_directories(env7.procfs / "2345/fd");
    fs::create_symlink("/dev/dri/renderD129", env7.procfs / "2345/fd/4");
    const fs::path unreadable_fd = env7.procfs / "9999/fd";
    fs::create_directories(unreadable_fd);
    ::chmod(unreadable_fd.c_str(), 0000);
    const auto g_awake = b7.read_gpu_state();
    ::chmod(unreadable_fd.c_str(), 0755);
    LLT_CHECK(g_awake.blockers.size() == 2);

    // Power LED gating & control
    LLT_CHECK(!s7.power_led.available);
    LLT_CHECK(!b7.set_power_led(1).has_value());
    llt_test::write_text(env7.sysfs / "class/leds/platform::power/brightness", "0\n");
    llt_test::write_text(env7.sysfs / "class/leds/platform::power/max_brightness", "1\n");
    LLT_CHECK(b7.read_power_led().available);
    LLT_CHECK(b7.set_power_led(1).has_value());
    LLT_CHECK(llt_test::read_text(env7.sysfs / "class/leds/platform::power/brightness") == "1");
  }

  std::cout << "test_llt_core passed\n";
  return 0;
}
