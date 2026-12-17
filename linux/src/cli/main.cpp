#include "llt/config.hpp"
#include "llt/controller.hpp"
#include "llt/ipc.hpp"
#include "llt/types.hpp"

#include <charconv>
#include <format>
#include <iostream>
#include <string_view>

namespace {

void print_usage() {
  std::cout
      << "Lenovo Legion Toolkit CLI (C++26)\n"
      << "Usage: legion-toolkit-cli <command> [args]\n"
      << "  --version                                         Print version\n"
      << "  --self-test                                       Run built-in self-test\n"
      << "  status [--json]                                   Show full system telemetry\n"
      << "  mode [quiet|balanced|performance|extreme|custom]  Get or set thermal/power mode\n"
      << "  power [--json]                                    Show custom power limits\n"
      << "  power set <attr> <value>                          Set firmware power limit\n"
      << "  gpu [hybrid|discrete]                             Get or set GPU mode (may require reboot)\n"
      << "  battery [conservation on|off | rapid-charge on|off | threshold <start> <end>]\n"
      << "  set <fn-lock|touchpad|camera|usb-charging|overdrive> <on|off>\n"
      << "  kbd [off|low|high|0..255]                         Get or set keyboard backlight\n"
      << "  kbd rgb <z0> <z1> <z2> <z3>                       Set 4-zone RRGGBB hex colors\n"
      << "  fans [--json]                                     Show temperatures, fan RPMs, curves\n";
}

std::optional<int> parse_int_range(std::string_view sv, int min_v, int max_v) {
  int val = 0;
  const auto [ptr, ec] = std::from_chars(sv.data(), sv.data() + sv.size(), val);
  if (ec != std::errc{} || ptr != sv.data() + sv.size() || val < min_v || val > max_v) {
    return std::nullopt;
  }
  return val;
}

std::optional<int> parse_u8(std::string_view sv) {
  return parse_int_range(sv, 0, 255);
}

std::optional<llt::RgbColor> parse_hex_color(std::string_view sv) {
  if (sv.starts_with('#')) {
    sv.remove_prefix(1);
  }
  if (sv.size() != 6) {
    return std::nullopt;
  }
  unsigned int v = 0;
  const auto [ptr, ec] = std::from_chars(sv.data(), sv.data() + sv.size(), v, 16);
  if (ec != std::errc{} || ptr != sv.data() + sv.size()) {
    return std::nullopt;
  }
  return llt::RgbColor{
      static_cast<std::uint8_t>((v >> 16) & 0xff),
      static_cast<std::uint8_t>((v >> 8) & 0xff),
      static_cast<std::uint8_t>(v & 0xff),
  };
}

int run_self_test() {
  const auto r1 = llt::parse_and_validate_ipc_request("SET_MODE performance");
  const auto r2 = llt::parse_and_validate_ipc_request("SET_MODE max-power");
  const auto r3 = llt::parse_and_validate_ipc_request("SET_POWER_LIMIT ppt_pl1_spl 90");
  const auto bad1 = llt::parse_and_validate_ipc_request("SET_MODE ../evil");
  const auto bad2 = llt::parse_and_validate_ipc_request("SET_POWER_LIMIT ../evil 90");
  if (!r1.has_value() || !r2.has_value() || !r3.has_value() ||
      bad1.has_value() || bad2.has_value()) {
    std::cerr << "CLI self-test failed IPC parser validation\n";
    return 1;
  }
  const llt::LegionController ctrl;
  const auto snap = ctrl.get_snapshot();
  const auto json = llt::to_json(snap);
  if (json.empty() || json.front() != '{' || json.back() != '}') {
    std::cerr << "CLI self-test failed JSON serialization\n";
    return 1;
  }
  std::cout << "legion-toolkit-cli self-test passed\n";
  return 0;
}

}  // namespace

int main(int argc, char* argv[]) {
  if (argc < 2) {
    print_usage();
    return 0;
  }

  const std::string_view cmd(argv[1]);
  if (cmd == "--version" || cmd == "-v") {
    std::cout << "legion-toolkit-cli " << LLT_VERSION << " (C++26)\n";
    return 0;
  }
  if (cmd == "--help" || cmd == "-h") {
    print_usage();
    return 0;
  }
  if (cmd == "--self-test") {
    return run_self_test();
  }

  const llt::LegionController ctrl;

  if (cmd == "status") {
    const bool json = (argc >= 3 && std::string_view(argv[2]) == "--json");
    if (json) {
      const auto res = ctrl.get_status_json();
      if (!res) {
        std::cerr << "Error: " << res.error() << "\n";
        return 1;
      }
      std::cout << *res << "\n";
      return 0;
    }
    std::cout << llt::format_status_human(ctrl.get_snapshot());
    return 0;
  }

  if (cmd == "fans") {
    const bool json = (argc >= 3 && std::string_view(argv[2]) == "--json");
    if (json) {
      const auto res = ctrl.get_fans_json();
      if (!res) {
        std::cerr << "Error: " << res.error() << "\n";
        return 1;
      }
      std::cout << *res << "\n";
      return 0;
    }
    std::cout << llt::format_fans_human(ctrl.get_thermals());
    return 0;
  }

  if (cmd == "mode") {
    if (argc == 2) {
      const auto snap = ctrl.get_snapshot();
      std::cout << llt::to_string(snap.power_mode) << "\n";
      return 0;
    }
    const auto mode = llt::parse_power_mode(argv[2]);
    if (!mode || *mode == llt::PowerMode::Unknown) {
      std::cerr << "Invalid mode '" << argv[2]
                << "'. Expected: quiet|balanced|performance|extreme|custom\n";
      return 2;
    }
    if (const auto res = ctrl.set_power_mode(*mode); !res) {
      std::cerr << "Error: " << res.error() << "\n";
      return 1;
    }
    std::cout << "power_mode=" << llt::to_string(*mode) << "\n";
    return 0;
  }

  if (cmd == "power") {
    if (argc == 2) {
      std::cout << llt::format_power_limits_human(ctrl.get_power_limits());
      return 0;
    }
    const std::string_view sub(argv[2]);
    if (argc == 3 && sub == "--json") {
      const auto res = ctrl.get_power_limits_json();
      if (!res) {
        std::cerr << "Error: " << res.error() << "\n";
        return 1;
      }
      std::cout << *res << "\n";
      return 0;
    }
    if (sub == "set" && argc == 5) {
      const std::string_view attr(argv[3]);
      if (!llt::is_valid_power_limit_attr_name(attr)) {
        std::cerr << "Invalid power limit attribute '" << attr << "'\n";
        return 2;
      }
      const auto val = parse_int_range(argv[4], 0, 10000);
      if (!val) {
        std::cerr << "Invalid power limit value '" << argv[4] << "'\n";
        return 2;
      }
      if (const auto res = ctrl.set_power_limit(attr, *val); !res) {
        std::cerr << "Error: " << res.error() << "\n";
        return 1;
      }
      std::cout << attr << "=" << *val << "\n";
      return 0;
    }
    std::cerr << "Usage: legion-toolkit-cli power [--json] | power set <attr> <value>\n";
    return 2;
  }

  if (cmd == "gpu") {
    if (argc == 2) {
      std::cout << ctrl.get_snapshot().gpu.mode_summary << "\n";
      return 0;
    }
    const std::string_view mode(argv[2]);
    if (argc != 3 || (mode != "hybrid" && mode != "discrete")) {
      std::cerr << "Usage: legion-toolkit-cli gpu [hybrid|discrete]\n";
      return 2;
    }
    if (const auto res = ctrl.set_hybrid_mode(mode == "hybrid"); !res) {
      std::cerr << "Error: " << res.error() << "\n";
      return 1;
    }
    std::cout << "gpu=" << mode << " (a reboot may be required)\n";
    return 0;
  }

  if (cmd == "battery") {
    if (argc == 2) {
      const auto b = ctrl.get_snapshot().battery;
      std::cout << std::format("present={} status={} capacity={}% power={:.2f}W voltage={:.2f}V conservation={} rapid_charge={} charge_type={} thresholds={}/{}\n",
                               b.present ? "true" : "false",
                               b.status,
                               b.capacity_pct,
                               b.power_watts,
                               b.voltage_volts,
                               b.conservation_mode.has_value() ? (*b.conservation_mode ? "on" : "off") : "unavailable",
                               b.rapid_charge.has_value() ? (*b.rapid_charge ? "on" : "off") : "unavailable",
                               b.charge_type.value_or("unavailable"),
                               b.charge_start_threshold.has_value() ? std::to_string(*b.charge_start_threshold) : "-",
                               b.charge_end_threshold.has_value() ? std::to_string(*b.charge_end_threshold) : "-");
      return 0;
    }
    const std::string_view sub(argv[2]);
    if (sub == "threshold") {
      if (argc != 5) {
        std::cerr << "Usage: legion-toolkit-cli battery threshold <start> <end>\n";
        return 2;
      }
      const auto start_pct = parse_int_range(argv[3], 0, 99);
      const auto end_pct = parse_int_range(argv[4], 1, 100);
      if (!start_pct || !end_pct || *start_pct >= *end_pct) {
        std::cerr << "Invalid thresholds (expected 0<=start<end<=100)\n";
        return 2;
      }
      if (const auto res = ctrl.set_charge_thresholds(*start_pct, *end_pct); !res) {
        std::cerr << "Error: " << res.error() << "\n";
        return 1;
      }
      std::cout << std::format("charge_thresholds={},{}\n", *start_pct, *end_pct);
      return 0;
    }
    if (argc != 4) {
      std::cerr << "Usage: legion-toolkit-cli battery [conservation on|off | rapid-charge on|off | threshold <start> <end>]\n";
      return 2;
    }
    const auto val = llt::parse_on_off(argv[3]);
    if (!val) {
      std::cerr << "Invalid toggle value '" << argv[3] << "'. Expected: on|off\n";
      return 2;
    }
    if (sub == "conservation") {
      if (const auto res = ctrl.set_conservation_mode(*val); !res) {
        std::cerr << "Error: " << res.error() << "\n";
        return 1;
      }
      std::cout << "conservation=" << (*val ? "on" : "off") << "\n";
      return 0;
    }
    if (sub == "rapid-charge") {
      if (const auto res = ctrl.set_rapid_charge(*val); !res) {
        std::cerr << "Error: " << res.error() << "\n";
        return 1;
      }
      std::cout << "rapid-charge=" << (*val ? "on" : "off") << "\n";
      return 0;
    }
    std::cerr << "Unknown battery subcommand: " << sub << "\n";
    return 2;
  }

  if (cmd == "set") {
    if (argc != 4) {
      std::cerr << "Usage: legion-toolkit-cli set <fn-lock|touchpad|camera|usb-charging|overdrive> <on|off>\n";
      return 2;
    }
    const auto sw = llt::parse_hardware_switch(argv[2]);
    const auto val = llt::parse_on_off(argv[3]);
    if (!sw) {
      std::cerr << "Unknown hardware switch: " << argv[2] << "\n";
      return 2;
    }
    if (!val) {
      std::cerr << "Invalid state '" << argv[3] << "'. Expected: on|off\n";
      return 2;
    }
    if (const auto res = ctrl.set_hardware_switch(*sw, *val); !res) {
      std::cerr << "Error: " << res.error() << "\n";
      return 1;
    }
    std::cout << llt::to_cli_name(*sw) << "=" << (*val ? "on" : "off") << "\n";
    return 0;
  }

  if (cmd == "kbd") {
    if (argc == 2) {
      const auto k = ctrl.get_snapshot().keyboard;
      std::cout << std::format("available={} brightness={} max_brightness={}\n",
                               k.available ? "true" : "false", k.brightness, k.max_brightness);
      return 0;
    }
    const std::string_view arg(argv[2]);
    if (arg == "rgb") {
      if (argc != 7) {
        std::cerr << "Usage: legion-toolkit-cli kbd rgb <z0> <z1> <z2> <z3>\n";
        return 2;
      }
      std::array<llt::RgbColor, 4> zones{};
      for (int i = 0; i < 4; ++i) {
        const auto c = parse_hex_color(argv[3 + i]);
        if (!c) {
          std::cerr << "Invalid RRGGBB hex color: " << argv[3 + i] << "\n";
          return 2;
        }
        zones[static_cast<std::size_t>(i)] = *c;
      }
      if (const auto res = ctrl.set_kbd_rgb_zones(zones); !res) {
        std::cerr << "Error: " << res.error() << "\n";
        return 1;
      }
      std::cout << "kbd_rgb=updated\n";
      return 0;
    }
    if (arg == "off") {
      if (const auto res = ctrl.set_kbd_preset(llt::KbdPreset::Off); !res) {
        std::cerr << "Error: " << res.error() << "\n";
        return 1;
      }
      std::cout << "kbd=off\n";
      return 0;
    }
    if (arg == "low") {
      if (const auto res = ctrl.set_kbd_preset(llt::KbdPreset::Low); !res) {
        std::cerr << "Error: " << res.error() << "\n";
        return 1;
      }
      std::cout << "kbd=low\n";
      return 0;
    }
    if (arg == "high") {
      if (const auto res = ctrl.set_kbd_preset(llt::KbdPreset::High); !res) {
        std::cerr << "Error: " << res.error() << "\n";
        return 1;
      }
      std::cout << "kbd=high\n";
      return 0;
    }
    if (const auto num = parse_u8(arg)) {
      if (const auto res = ctrl.set_kbd_brightness(*num); !res) {
        std::cerr << "Error: " << res.error() << "\n";
        return 1;
      }
      std::cout << "kbd=" << *num << "\n";
      return 0;
    }
    std::cerr << "Invalid kbd argument '" << arg << "'. Expected off|low|high|0..255\n";
    return 2;
  }

  std::cerr << "Unknown command: " << cmd << "\n";
  print_usage();
  return 2;
}
