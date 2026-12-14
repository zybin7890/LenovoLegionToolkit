#pragma once

#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <sstream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <unistd.h>

#define LLT_CHECK(cond)                                                          \
  do {                                                                           \
    if (!(cond)) {                                                               \
      std::cerr << "CHECK FAILED at " << __FILE__ << ":" << __LINE__ << ": "     \
                << #cond << "\n";                                                \
      std::abort();                                                              \
    }                                                                            \
  } while (false)

namespace llt_test {

namespace fs = std::filesystem;

inline void write_text(const fs::path& p, std::string_view content) {
  std::error_code ec;
  fs::create_directories(p.parent_path(), ec);
  std::ofstream ofs(p, std::ios::out | std::ios::trunc);
  if (!ofs.is_open()) {
    throw std::runtime_error("failed to write test file: " + p.string());
  }
  ofs << content;
}

inline std::string read_text(const fs::path& p) {
  std::ifstream ifs(p);
  if (!ifs.is_open()) {
    throw std::runtime_error("failed to read test file: " + p.string());
  }
  std::ostringstream ss;
  ss << ifs.rdbuf();
  std::string s = ss.str();
  while (!s.empty() && (s.back() == '\n' || s.back() == '\r' || s.back() == ' ')) {
    s.pop_back();
  }
  return s;
}

struct SyntheticLegionEnv {
  fs::path root;
  fs::path sysfs;
  fs::path procfs;

  explicit SyntheticLegionEnv(std::string_view tag) {
    root = fs::temp_directory_path() /
           ("llt_test_" + std::string(tag) + "_" + std::to_string(::getpid()));
    fs::remove_all(root);
    sysfs = root / "sys";
    procfs = root / "proc";

    // Power profile
    write_text(sysfs / "firmware/acpi/platform_profile", "balanced\n");
    write_text(sysfs / "firmware/acpi/platform_profile_choices",
               "quiet balanced performance custom\n");

    // ideapad_acpi
    const fs::path vpc = sysfs / "bus/platform/drivers/ideapad_acpi/VPC2004:00";
    write_text(vpc / "conservation_mode", "0\n");
    write_text(vpc / "rapid_charge", "0\n");
    write_text(vpc / "fn_lock", "0\n");
    write_text(vpc / "touchpad", "1\n");
    write_text(vpc / "camera_power", "1\n");
    write_text(vpc / "usb_charging", "0\n");

    // legion_laptop
    const fs::path leg = sysfs / "devices/platform/legion_laptop";
    write_text(leg / "overdrive", "0\n");
    write_text(leg / "hybrid_mode", "1\n");
    write_text(leg / "gsync", "0\n");

    // Battery + AC
    const fs::path bat = sysfs / "class/power_supply/BAT0";
    write_text(bat / "type", "Battery\n");
    write_text(bat / "status", "Charging\n");
    write_text(bat / "capacity", "78\n");
    write_text(bat / "power_now", "24500000\n");
    write_text(bat / "voltage_now", "16200000\n");
    write_text(bat / "temp", "315\n");
    write_text(bat / "cycle_count", "42\n");
    write_text(bat / "energy_full", "76000000\n");
    write_text(bat / "energy_full_design", "80000000\n");

    const fs::path ac = sysfs / "class/power_supply/AC";
    write_text(ac / "type", "Mains\n");
    write_text(ac / "online", "1\n");

    // Keyboard LED + 4-zone RGB
    const fs::path kbd = sysfs / "class/leds/rgb:kbd_backlight";
    write_text(kbd / "brightness", "1\n");
    write_text(kbd / "max_brightness", "2\n");
    write_text(kbd / "zone0_rgb", "255 0 64\n");
    write_text(kbd / "zone1_rgb", "255 0 64\n");
    write_text(kbd / "zone2_rgb", "255 0 64\n");
    write_text(kbd / "zone3_rgb", "255 0 64\n");

    // hwmon0 (legion_hwmon) & hwmon1 (coretemp)
    const fs::path hw0 = sysfs / "class/hwmon/hwmon0";
    write_text(hw0 / "name", "legion_hwmon\n");
    write_text(hw0 / "temp1_label", "CPU Package\n");
    write_text(hw0 / "temp1_input", "62500\n");
    write_text(hw0 / "temp2_label", "GPU Core\n");
    write_text(hw0 / "temp2_input", "54000\n");
    write_text(hw0 / "fan1_label", "CPU Fan\n");
    write_text(hw0 / "fan1_input", "2400\n");
    write_text(hw0 / "fan2_label", "GPU Fan\n");
    write_text(hw0 / "fan2_input", "2200\n");
    write_text(hw0 / "fan1_curve", "45:1800 60:2600 80:4200\n");
    write_text(hw0 / "fan2_curve", "45:1700 60:2500 80:4100\n");

    const fs::path hw1 = sysfs / "class/hwmon/hwmon1";
    write_text(hw1 / "name", "coretemp\n");
    write_text(hw1 / "temp1_label", "Package id 0\n");
    write_text(hw1 / "temp1_input", "63000\n");

    // PCI + DRM + NVIDIA procfs
    const fs::path dgpu = sysfs / "bus/pci/devices/0000:01:00.0";
    write_text(dgpu / "class", "0x030000\n");
    write_text(dgpu / "vendor", "0x10de\n");
    write_text(dgpu / "device", "0x28e0\n");
    write_text(dgpu / "power/runtime_status", "suspended\n");

    const fs::path igpu = sysfs / "bus/pci/devices/0000:05:00.0";
    write_text(igpu / "class", "0x030000\n");
    write_text(igpu / "vendor", "0x1002\n");
    write_text(igpu / "device", "0x15bf\n");
    write_text(igpu / "power/runtime_status", "active\n");

    fs::create_directories(sysfs / "class/drm/card0");
    fs::create_symlink("../../../bus/pci/devices/0000:05:00.0", sysfs / "class/drm/card0/device");
    fs::create_directories(sysfs / "class/drm/card1");
    fs::create_symlink("../../../bus/pci/devices/0000:01:00.0", sysfs / "class/drm/card1/device");

    write_text(procfs / "driver/nvidia/gpus/0000:01:00.0/information",
               "Model: \t\t NVIDIA GeForce RTX 4060 Laptop GPU\nIRQ: \t\t 178\n");
  }

  ~SyntheticLegionEnv() {
    std::error_code ec;
    fs::remove_all(root, ec);
  }
};

}  // namespace llt_test
