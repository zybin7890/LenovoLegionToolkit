#include "llt/config.hpp"
#include "llt/controller.hpp"
#include "llt/ipc.hpp"
#include "llt/types.hpp"

#include <charconv>
#include <format>
#include <fstream>
#include <iostream>
#include <sstream>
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
      << "  fans [--json]                                     Show temperatures, fan RPMs, curves\n"
      << "  script [-e <code> | -f <file> | --vars | --reset] [--session <id>]\n"
      << "                                                    Stateful LLT script session / REPL\n"
      << "  macro [status | stop]                             Query or stop daemon global macro engine\n"
      << "  smart-fn [get | set <0|1|2|3>]                    Query or set daemon global Smart Fn Lock\n";
}

std::string json_get_string(std::string_view json, std::string_view key) {
  const std::string needle = std::format("\"{}\":\"", key);
  const auto pos = json.find(needle);
  if (pos == std::string_view::npos) return {};
  std::string out;
  bool esc = false;
  for (std::size_t i = pos + needle.size(); i < json.size(); ++i) {
    const char c = json[i];
    if (esc) {
      if (c == 'n') out.push_back('\n');
      else if (c == 't') out.push_back('\t');
      else if (c == 'r') out.push_back('\r');
      else out.push_back(c);
      esc = false;
      continue;
    }
    if (c == '\\') {
      esc = true;
      continue;
    }
    if (c == '"') break;
    out.push_back(c);
  }
  return out;
}

int eval_script_code(const llt::IpcClient& ipc, bool use_daemon, const std::string& session_id,
                     llt::ScriptSession& local_session, const llt::SysfsBackend& sysfs,
                     std::string_view code, bool raw_json) {
  if (use_daemon) {
    const std::string req =
        std::format("SCRIPT_EVAL {} {}", session_id, llt::base64url_encode(code));
    const auto resp = ipc.send_raw(req);
    if (!resp) {
      std::cerr << "Error: " << resp.error() << "\n";
      return 1;
    }
    if (raw_json) {
      std::cout << *resp << "\n";
      return resp->find("\"ok\":true") != std::string::npos ? 0 : 1;
    }
    const std::string out = json_get_string(*resp, "output");
    if (!out.empty()) {
      std::cout << out << "\n";
    }
    if (resp->find("\"ok\":true") == std::string::npos) {
      std::cerr << "Error: " << json_get_string(*resp, "error") << "\n";
      return 1;
    }
    const std::string val = json_get_string(*resp, "value");
    if (!val.empty() && val != out) {
      std::cout << "=> " << val << "\n";
    }
    return 0;
  }

  const auto res = llt::evaluate_script(local_session, code, sysfs, true);
  if (raw_json) {
    std::cout << llt::script_eval_result_to_json(session_id, res) << "\n";
    return res.ok ? 0 : 1;
  }
  if (!res.output.empty()) {
    std::cout << res.output << "\n";
  }
  if (!res.ok) {
    std::cerr << "Error [line " << res.error_line << "]: " << res.error << "\n";
    return 1;
  }
  if (!res.value.empty() && res.value != res.output) {
    std::cout << "=> " << res.value << "\n";
  }
  return 0;
}

int handle_script_command(int argc, char* argv[]) {
  std::string session_id = "cli";
  std::string eval_code;
  std::string script_file;
  bool has_eval = false;
  bool has_file = false;
  bool do_reset = false;
  bool do_vars = false;
  bool raw_json = false;

  for (int i = 2; i < argc; ++i) {
    const std::string_view arg(argv[i]);
    if (arg == "--session" && i + 1 < argc) {
      session_id = argv[++i];
    } else if ((arg == "-e" || arg == "--eval") && i + 1 < argc) {
      has_eval = true;
      eval_code = argv[++i];
    } else if ((arg == "-f" || arg == "--file") && i + 1 < argc) {
      has_file = true;
      script_file = argv[++i];
    } else if (arg == "--reset") {
      do_reset = true;
    } else if (arg == "--vars") {
      do_vars = true;
    } else if (arg == "--json") {
      raw_json = true;
    } else {
      std::cerr << "Unknown script option: " << arg << "\n";
      return 2;
    }
  }

  if (!llt::is_valid_session_id(session_id)) {
    std::cerr << "Invalid session id '" << session_id << "' (expected [a-zA-Z0-9_-]{1,32})\n";
    return 2;
  }

  const llt::IpcClient ipc;
  const llt::SysfsBackend sysfs;
  const bool use_daemon = ipc.is_daemon_reachable();
  llt::ScriptSession local_session;

  if (do_reset) {
    if (!use_daemon) {
      std::cout << "{\"ok\":true,\"session\":\"" << llt::json_escape(session_id)
                << "\",\"reset\":true,\"vars\":{}}\n";
      return 0;
    }
    const auto resp = ipc.send_raw("SCRIPT_RESET " + session_id);
    if (!resp) {
      std::cerr << "Error: " << resp.error() << "\n";
      return 1;
    }
    std::cout << *resp << "\n";
    return resp->find("\"ok\":true") != std::string::npos ? 0 : 1;
  }

  if (do_vars) {
    if (!use_daemon) {
      std::cout << "{\"ok\":true,\"session\":\"" << llt::json_escape(session_id)
                << "\",\"vars\":{}}\n";
      return 0;
    }
    const auto resp = ipc.send_raw("SCRIPT_VARS " + session_id);
    if (!resp) {
      std::cerr << "Error: " << resp.error() << "\n";
      return 1;
    }
    std::cout << *resp << "\n";
    return resp->find("\"ok\":true") != std::string::npos ? 0 : 1;
  }

  if (has_eval) {
    return eval_script_code(ipc, use_daemon, session_id, local_session, sysfs, eval_code, raw_json);
  }

  if (has_file) {
    std::ifstream ifs(script_file);
    if (!ifs.is_open()) {
      std::cerr << "Error: cannot open script file '" << script_file << "'\n";
      return 1;
    }
    std::ostringstream ss;
    ss << ifs.rdbuf();
    return eval_script_code(ipc, use_daemon, session_id, local_session, sysfs, ss.str(), raw_json);
  }

  // Interactive stateful REPL
  std::cout << "Lenovo Legion Toolkit Script Console (session=" << session_id
            << ", backend=" << (use_daemon ? "daemon" : "local-sysfs") << ")\n"
            << "Type 'help' for objects/commands, ':vars', ':reset', or ':quit'.\n";
  std::string buffer;
  std::string line;
  while (true) {
    std::cout << (buffer.empty() ? "llt> " : "...> ") << std::flush;
    if (!std::getline(std::cin, line)) {
      break;
    }
    if (buffer.empty()) {
      if (line == ":quit" || line == ":exit" || line == "exit" || line == "quit") {
        break;
      }
      if (line == ":reset") {
        if (use_daemon) {
          const auto r = ipc.send_raw("SCRIPT_RESET " + session_id);
          std::cout << (r ? *r : r.error()) << "\n";
        } else {
          local_session.reset();
          std::cout << "session reset\n";
        }
        continue;
      }
      if (line == ":vars") {
        if (use_daemon) {
          const auto r = ipc.send_raw("SCRIPT_VARS " + session_id);
          std::cout << (r ? *r : r.error()) << "\n";
        } else {
          std::cout << local_session.vars_json() << "\n";
        }
        continue;
      }
      if (line == ":help") {
        line = "help";
      }
    }
    if (!buffer.empty()) buffer.push_back('\n');
    buffer += line;

    // Simple multi-line continuation for open braces/parens or trailing backslash
    int braces = 0;
    int parens = 0;
    bool in_q = false;
    char qch = '\0';
    for (std::size_t k = 0; k < buffer.size(); ++k) {
      const char ch = buffer[k];
      if (in_q) {
        if (ch == '\\' && k + 1 < buffer.size()) {
          ++k;
          continue;
        }
        if (ch == qch) in_q = false;
      } else if (ch == '"' || ch == '\'') {
        in_q = true;
        qch = ch;
      } else if (ch == '{') {
        ++braces;
      } else if (ch == '}') {
        --braces;
      } else if (ch == '(') {
        ++parens;
      } else if (ch == ')') {
        --parens;
      }
    }
    if (!buffer.empty() && buffer.back() == '\\') {
      buffer.pop_back();
      continue;
    }
    if (braces > 0 || parens > 0) {
      continue;
    }
    if (buffer.empty()) continue;
    (void)eval_script_code(ipc, use_daemon, session_id, local_session, sysfs, buffer, raw_json);
    buffer.clear();
  }
  return 0;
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

  if (cmd == "script") {
    return handle_script_command(argc, argv);
  }

  if (cmd == "macro") {
    const llt::IpcClient ipc;
    const std::string_view sub = (argc >= 3) ? std::string_view(argv[2]) : "status";
    if (sub == "status") {
      const auto resp = ipc.send_raw("MACRO_STATUS");
      if (!resp) {
        std::cerr << "Error: " << resp.error() << "\n";
        return 1;
      }
      std::cout << *resp << "\n";
      return resp->find("\"ok\":true") != std::string::npos ? 0 : 1;
    }
    if (sub == "stop") {
      const auto resp = ipc.send_raw("MACRO_STOP");
      if (!resp) {
        std::cerr << "Error: " << resp.error() << "\n";
        return 1;
      }
      std::cout << *resp << "\n";
      return resp->find("\"ok\":true") != std::string::npos ? 0 : 1;
    }
    std::cerr << "Usage: legion-toolkit-cli macro [status | stop]\n";
    return 2;
  }

  if (cmd == "smart-fn") {
    const llt::IpcClient ipc;
    const std::string_view sub = (argc >= 3) ? std::string_view(argv[2]) : "get";
    if (sub == "get") {
      const auto resp = ipc.send_raw("GET_SMART_FN");
      if (!resp) {
        std::cerr << "Error: " << resp.error() << "\n";
        return 1;
      }
      std::cout << *resp << "\n";
      return resp->find("\"ok\":true") != std::string::npos ? 0 : 1;
    }
    if (sub == "set" && argc == 4) {
      const auto mode = parse_int_range(argv[3], 0, 3);
      if (!mode) {
        std::cerr << "Invalid smart-fn mode '" << argv[3] << "'. Expected: 0|1|2|3\n";
        return 2;
      }
      const auto resp = ipc.send_raw(std::format("SET_SMART_FN {}", *mode));
      if (!resp) {
        std::cerr << "Error: " << resp.error() << "\n";
        return 1;
      }
      std::cout << *resp << "\n";
      return resp->find("\"ok\":true") != std::string::npos ? 0 : 1;
    }
    std::cerr << "Usage: legion-toolkit-cli smart-fn [get | set <0|1|2|3>]\n";
    return 2;
  }

  std::cerr << "Unknown command: " << cmd << "\n";
  print_usage();
  return 2;
}
