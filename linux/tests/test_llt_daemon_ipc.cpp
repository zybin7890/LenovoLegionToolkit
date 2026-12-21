#include "llt/config.hpp"
#include "llt/controller.hpp"
#include "llt/ipc.hpp"
#include "test_helpers.hpp"

#include <chrono>
#include <csignal>
#include <cstdlib>
#include <fcntl.h>
#include <filesystem>
#include <fstream>
#include <grp.h>
#include <iostream>
#include <linux/input.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <thread>
#include <unistd.h>
#include <vector>

namespace fs = std::filesystem;

namespace {

struct SpawnedDaemon {
  pid_t pid{-1};
  int out_fd{-1};
  int err_fd{-1};
};

SpawnedDaemon spawn_daemon(const fs::path& sock_path, const fs::path& sysfs,
                           const fs::path& procfs, const fs::path& cfg_path) {
  int out_pipe[2]{};
  int err_pipe[2]{};
  LLT_CHECK(::pipe(out_pipe) == 0);
  LLT_CHECK(::pipe(err_pipe) == 0);
  const pid_t pid = ::fork();
  LLT_CHECK(pid >= 0);
  if (pid == 0) {
    ::close(out_pipe[0]);
    ::close(err_pipe[0]);
    ::dup2(out_pipe[1], STDOUT_FILENO);
    ::dup2(err_pipe[1], STDERR_FILENO);
    ::close(out_pipe[1]);
    ::close(err_pipe[1]);
    ::setenv("LLT_SYSFS_ROOT", sysfs.c_str(), 1);
    ::setenv("LLT_PROC_ROOT", procfs.c_str(), 1);
    ::setenv("LLT_SOCKET_PATH", sock_path.c_str(), 1);
    ::setenv("LLT_CONFIG_PATH", cfg_path.c_str(), 1);
    ::execl(LLT_DAEMON_BIN, LLT_DAEMON_BIN, "--socket", sock_path.c_str(), nullptr);
    ::_exit(127);
  }
  ::close(out_pipe[1]);
  ::close(err_pipe[1]);
  return SpawnedDaemon{pid, out_pipe[0], err_pipe[0]};
}

std::string drain_fd(int fd) {
  std::string out;
  char buf[1024];
  while (true) {
    const ssize_t n = ::read(fd, buf, sizeof(buf));
    if (n <= 0) {
      break;
    }
    out.append(buf, static_cast<std::size_t>(n));
  }
  ::close(fd);
  return out;
}

void append_input_event(int fd, std::uint16_t type, std::uint16_t code, std::int32_t value) {
  input_event ev{};
  ev.type = type;
  ev.code = code;
  ev.value = value;
  const ssize_t n = ::write(fd, &ev, sizeof(ev));
  LLT_CHECK(n == static_cast<ssize_t>(sizeof(ev)));
}

std::vector<input_event> read_input_events_file(const fs::path& p) {
  std::ifstream ifs(p, std::ios::binary);
  LLT_CHECK(ifs.is_open());
  std::vector<input_event> out;
  input_event ev{};
  while (ifs.read(reinterpret_cast<char*>(&ev), sizeof(ev))) {
    out.push_back(ev);
  }
  return out;
}

}  // namespace

int main() {
  llt_test::SyntheticLegionEnv env("daemon_ipc");
  llt_test::write_text(env.sysfs / "firmware/acpi/platform_profile_choices",
                       "low-power balanced performance max-power custom\n");
  const fs::path fw_attr = env.sysfs / "class/firmware-attributes/lenovo-wmi-other-0/attributes/ppt_pl1_spl";
  llt_test::write_text(fw_attr / "current_value", "90\n");
  llt_test::write_text(fw_attr / "min_value", "50\n");
  llt_test::write_text(fw_attr / "max_value", "165\n");
  llt_test::write_text(fw_attr / "type", "integer\n");
  llt_test::write_text(env.sysfs / "class/power_supply/BAT0/charge_control_start_threshold", "40\n");
  llt_test::write_text(env.sysfs / "class/power_supply/BAT0/charge_control_end_threshold", "60\n");

  const fs::path sock_path = env.root / "llt.sock";
  const fs::path cfg_path = env.root / "auto.ini";
  ::setenv("LLT_SYSTEM_CONFIG", (env.root / "system/config.ini").c_str(), 1);

  llt::AutomationConfig cfg;
  cfg.enabled = true;
  cfg.poll_interval_ms = 250;
  cfg.on_ac.power_mode = llt::PowerMode::Performance;
  cfg.on_ac.kbd_brightness = 2;
  cfg.on_battery.power_mode = llt::PowerMode::Quiet;
  cfg.on_battery.kbd_brightness = 0;
  LLT_CHECK(llt::save_automation_config(cfg, cfg_path).has_value());

  const auto spawned = spawn_daemon(sock_path, env.sysfs, env.procfs, cfg_path);
  const pid_t pid = spawned.pid;
  const llt::IpcClient client(sock_path);

  bool ready = false;
  for (int i = 0; i < 40; ++i) {
    if (client.is_daemon_reachable()) {
      ready = true;
      break;
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(50));
  }
  LLT_CHECK(ready);

  // Check initial on_ac automation applied
  LLT_CHECK(llt_test::read_text(env.sysfs / "firmware/acpi/platform_profile") == "performance");
  LLT_CHECK(llt_test::read_text(env.sysfs / "class/leds/rgb:kbd_backlight/brightness") == "2");

  // IPC commands
  const auto st = client.send_raw("STATUS");
  LLT_CHECK(st.has_value() && st->find("\"ok\":true") != std::string::npos);
  LLT_CHECK(st->find("\"capacity_pct\":78") != std::string::npos);

  const auto fans = client.send_raw("FANS");
  LLT_CHECK(fans.has_value() && fans->find("\"rpm\":2400") != std::string::npos);

  LLT_CHECK(client.send_raw("SET_HYBRID_MODE off")->find("\"hybrid_mode\":false") != std::string::npos);
  LLT_CHECK(client.send_raw("SET_HYBRID_MODE 2")->find("\"ok\":false") != std::string::npos);
  LLT_CHECK(llt_test::read_text(env.sysfs / "devices/platform/legion_laptop/hybrid_mode") == "0");

  LLT_CHECK(client.send_raw("SET_MODE balanced")->find("\"ok\":true") != std::string::npos);
  LLT_CHECK(llt_test::read_text(env.sysfs / "firmware/acpi/platform_profile") == "balanced");

  LLT_CHECK(client.send_raw("SET_CONSERVATION on")->find("\"ok\":true") != std::string::npos);
  LLT_CHECK(llt_test::read_text(env.sysfs / "bus/platform/drivers/ideapad_acpi/VPC2004:00/conservation_mode") == "1");

  LLT_CHECK(client.send_raw("SET_SWITCH fn-lock on")->find("\"ok\":true") != std::string::npos);
  LLT_CHECK(llt_test::read_text(env.sysfs / "bus/platform/drivers/ideapad_acpi/VPC2004:00/fn_lock") == "1");

  LLT_CHECK(client.send_raw("SET_SWITCH overdrive on")->find("\"ok\":true") != std::string::npos);
  LLT_CHECK(llt_test::read_text(env.sysfs / "devices/platform/legion_laptop/overdrive") == "1");

  LLT_CHECK(client.send_raw("SET_KBD low")->find("\"ok\":true") != std::string::npos);
  LLT_CHECK(llt_test::read_text(env.sysfs / "class/leds/rgb:kbd_backlight/brightness") == "1");

  LLT_CHECK(client.send_raw("SET_FAN_CURVE 1 40:1600,75:3900")->find("\"ok\":true") != std::string::npos);
  LLT_CHECK(llt_test::read_text(env.sysfs / "class/hwmon/hwmon0/fan1_curve") == "40:1600 75:3900");

  // v1.1.0 IPC commands: Extreme (max-power), POWER, SET_POWER_LIMIT, SET_CHARGE_THRESHOLD
  LLT_CHECK(client.send_raw("SET_MODE max-power")->find("\"power_mode\":\"extreme\"") != std::string::npos);
  LLT_CHECK(llt_test::read_text(env.sysfs / "firmware/acpi/platform_profile") == "max-power");

  const auto pwr = client.send_raw("POWER");
  LLT_CHECK(pwr.has_value() && pwr->find("\"ppt_pl1_spl\"") != std::string::npos);

  LLT_CHECK(client.send_raw("SET_POWER_LIMIT ppt_pl1_spl 115")->find("\"ok\":true") != std::string::npos);
  LLT_CHECK(llt_test::read_text(fw_attr / "current_value") == "115");

  LLT_CHECK(client.send_raw("SET_CHARGE_THRESHOLD 75 80")->find("\"ok\":true") != std::string::npos);
  LLT_CHECK(llt_test::read_text(env.sysfs / "class/power_supply/BAT0/charge_control_start_threshold") == "75");
  LLT_CHECK(llt_test::read_text(env.sysfs / "class/power_supply/BAT0/charge_control_end_threshold") == "80");

  // Negative security & bounds tests over real Unix socket
  const auto neg1 = client.send_raw("SET_MODE ../../etc/shadow");
  LLT_CHECK(neg1.has_value() && neg1->find("\"ok\":false") != std::string::npos);

  const auto neg2 = client.send_raw("SET_SWITCH fn-lock on;reboot");
  LLT_CHECK(neg2.has_value() && neg2->find("\"ok\":false") != std::string::npos);

  const auto neg3 = client.send_raw("UNKNOWN_CMD foo");
  LLT_CHECK(neg3.has_value() && neg3->find("\"ok\":false") != std::string::npos);

  const auto neg4 = client.send_raw("SET_POWER_LIMIT ppt_pl1_spl 999");
  LLT_CHECK(neg4.has_value() && neg4->find("\"ok\":false") != std::string::npos);

  const auto neg5 = client.send_raw("SET_POWER_LIMIT invalid_attr 90");
  LLT_CHECK(neg5.has_value() && neg5->find("\"ok\":false") != std::string::npos);

  const auto neg6 = client.send_raw("SET_CHARGE_THRESHOLD 85 80");
  LLT_CHECK(neg6.has_value() && neg6->find("\"ok\":false") != std::string::npos);

  // Trigger AC unplug automation (1 -> 0)
  llt_test::write_text(env.sysfs / "class/power_supply/AC/online", "0\n");
  bool switched_to_quiet = false;
  for (int i = 0; i < 20; ++i) {
    if (llt_test::read_text(env.sysfs / "firmware/acpi/platform_profile") == "low-power") {
      switched_to_quiet = true;
      break;
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(100));
  }
  LLT_CHECK(switched_to_quiet);
  LLT_CHECK(llt_test::read_text(env.sysfs / "class/leds/rgb:kbd_backlight/brightness") == "0");

  // The desktop user and root service have different home directories.
  // Saving must transfer the rules, replace old actions, and run on battery
  // immediately without waiting for another plug event.
  llt::LegionController controller(llt::SysfsBackend(env.sysfs, env.procfs), client);
  llt::AutomationConfig replacement;
  replacement.enabled = true;
  replacement.poll_interval_ms = 250;
  replacement.on_battery.power_mode = llt::PowerMode::Balanced;
  replacement.on_battery.overdrive = false;
  LLT_CHECK(controller.set_automation(replacement).has_value());
  const auto managed = llt::load_automation_config();
  LLT_CHECK(managed.loaded_from == (env.root / "system/automation.ini").string());
  LLT_CHECK(managed.on_battery.power_mode == llt::PowerMode::Balanced);
  LLT_CHECK(!managed.on_ac.power_mode.has_value());
  LLT_CHECK(managed.on_battery.overdrive == false);
  LLT_CHECK(client.is_daemon_reachable());
  LLT_CHECK(llt_test::read_text(env.sysfs / "firmware/acpi/platform_profile") == "balanced");
  LLT_CHECK(llt_test::read_text(env.sysfs / "devices/platform/legion_laptop/overdrive") == "0");
  replacement.on_ac.kbd_brightness = 300;
  LLT_CHECK(!controller.set_automation(replacement).has_value());
  LLT_CHECK(!llt::load_automation_config().on_ac.kbd_brightness);
  LLT_CHECK(!llt::parse_and_validate_ipc_request("SET_AUTOMATION on 249 - - - - - - - -"));
  LLT_CHECK(!llt::parse_and_validate_ipc_request("SET_AUTOMATION on 500 turbo - - - - - - -"));

  ::kill(pid, SIGTERM);
  int status = 0;
  ::waitpid(pid, &status, 0);
  LLT_CHECK(WIFEXITED(status) && WEXITSTATUS(status) == 0);
  LLT_CHECK(!fs::exists(sock_path));

  const std::string out_logs = drain_fd(spawned.out_fd);
  const std::string err_logs = drain_fd(spawned.err_fd);
  LLT_CHECK(out_logs.find("[automation:on_ac] power_mode=performance applied") != std::string::npos);
  LLT_CHECK(out_logs.find("[automation:on_battery] power_mode=quiet applied") != std::string::npos);
  LLT_CHECK(err_logs.find("skipped") == std::string::npos);

  // Verify post-success logging does NOT log "applied" when a sysfs write fails
  fs::remove(env.sysfs / "devices/platform/legion_laptop/overdrive");
  fs::remove(llt::automation_config_path());
  cfg.on_ac.overdrive = true;
  LLT_CHECK(llt::save_automation_config(cfg, cfg_path).has_value());
  llt_test::write_text(env.sysfs / "class/power_supply/AC/online", "1\n");
  const auto spawned2 = spawn_daemon(sock_path, env.sysfs, env.procfs, cfg_path);
  bool ready2 = false;
  for (int i = 0; i < 40; ++i) {
    if (client.is_daemon_reachable()) {
      ready2 = true;
      break;
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(50));
  }
  LLT_CHECK(ready2);
  ::kill(spawned2.pid, SIGTERM);
  ::waitpid(spawned2.pid, &status, 0);
  const std::string out2 = drain_fd(spawned2.out_fd);
  const std::string err2 = drain_fd(spawned2.err_fd);
  LLT_CHECK(out2.find("overdrive=on applied") == std::string::npos);
  LLT_CHECK(err2.find("[automation:on_ac] overdrive skipped:") != std::string::npos);

  // SO_PEERCRED authorization check: unauthorized peer can read GET, must be rejected on SET_*
  LLT_CHECK(!llt::is_peer_authorized_for_mutation(
      llt::IpcPeerCred{123, 1000, 1000}, llt::IpcAuthPolicy{0, false}));
  LLT_CHECK(llt::is_peer_authorized_for_mutation(
      llt::IpcPeerCred{123, 0, 0}, llt::IpcAuthPolicy{0, false}));
  {
    const fs::path auth_sock = env.root / "llt_auth.sock";
    const pid_t apid = ::fork();
    LLT_CHECK(apid >= 0);
    if (apid == 0) {
      ::setenv("LLT_SYSFS_ROOT", env.sysfs.c_str(), 1);
      ::setenv("LLT_PROC_ROOT", env.procfs.c_str(), 1);
      ::setenv("LLT_SOCKET_PATH", auth_sock.c_str(), 1);
      ::execl(LLT_DAEMON_BIN, LLT_DAEMON_BIN, "--no-automation", "--auth-uid", "0",
              "--no-group-auth", "--socket", auth_sock.c_str(), nullptr);
      ::_exit(127);
    }
    const llt::IpcClient aclient(auth_sock);
    bool aready = false;
    for (int i = 0; i < 40; ++i) {
      if (aclient.is_daemon_reachable()) {
        aready = true;
        break;
      }
      std::this_thread::sleep_for(std::chrono::milliseconds(50));
    }
    LLT_CHECK(aready);
    // Read-only commands still succeed
    LLT_CHECK(aclient.send_raw("STATUS")->find("\"ok\":true") != std::string::npos);
    LLT_CHECK(aclient.send_raw("POWER")->find("\"ok\":true") != std::string::npos);
    // Mutating commands from unauthorized UID must be rejected without modifying sysfs
    const std::string before_pl1 = llt_test::read_text(fw_attr / "current_value");
    // SO_PEERCRED sees the connecting effective UID. Even when CTest is
    // launched by root, exercise denial with a real unprivileged peer.
    const bool as_root = ::geteuid() == 0;
    if (as_root) {
      fs::permissions(env.root, fs::perms::others_exec, fs::perm_options::add);
      LLT_CHECK(::seteuid(65534) == 0);
    }
    const auto deny_pl = aclient.send_raw("SET_POWER_LIMIT ppt_pl1_spl 130");
    LLT_CHECK(deny_pl.has_value() && deny_pl->find("\"ok\":false") != std::string::npos);
    LLT_CHECK(deny_pl->find("permission denied") != std::string::npos);


    const auto deny_gpu = aclient.send_raw("SET_HYBRID_MODE on");
    LLT_CHECK(deny_gpu.has_value() && deny_gpu->find("permission denied") != std::string::npos);

    const auto deny_mode = aclient.send_raw("SET_MODE extreme");
    LLT_CHECK(deny_mode.has_value() && deny_mode->find("\"ok\":false") != std::string::npos);

    const auto deny_thresh = aclient.send_raw("SET_CHARGE_THRESHOLD 50 70");
    LLT_CHECK(deny_thresh.has_value() && deny_thresh->find("\"ok\":false") != std::string::npos);

    const auto deny_auto = aclient.send_raw("SET_AUTOMATION on 500 quiet - - - - - - -");
    LLT_CHECK(deny_auto && deny_auto->find("permission denied") != std::string::npos);

    // Unprivileged peer can query macro/smart-fn status,
    // but must be rejected on SCRIPT_*, macro capture/play, and SET_SMART_FN.
    LLT_CHECK(aclient.send_raw("MACRO_STATUS")->find("\"ok\":true") != std::string::npos);
    LLT_CHECK(aclient.send_raw("GET_SMART_FN")->find("\"ok\":true") != std::string::npos);
    const auto ro_script = aclient.send_raw(
        "SCRIPT_EVAL ro1 " + llt::base64url_encode("PowerMode.Get()"));
    LLT_CHECK(ro_script && ro_script->find("permission denied") != std::string::npos);
    const auto mut_script = aclient.send_raw(
        "SCRIPT_EVAL ro1 " + llt::base64url_encode("PowerMode.Set(\"quiet\")"));
    LLT_CHECK(mut_script && mut_script->find("permission denied") != std::string::npos);
    LLT_CHECK(aclient.send_raw("SCRIPT_VARS ro1")->find("permission denied") != std::string::npos);
    LLT_CHECK(aclient.send_raw("SCRIPT_RESET ro1")->find("permission denied") != std::string::npos);
    LLT_CHECK(aclient.send_raw("MACRO_RECORD_START kbd")->find("permission denied") != std::string::npos);
    LLT_CHECK(aclient.send_raw("MACRO_RECORD_POLL")->find("permission denied") != std::string::npos);
    LLT_CHECK(aclient.send_raw("MACRO_RECORD_STOP")->find("permission denied") != std::string::npos);
    LLT_CHECK(aclient.send_raw("MACRO_STOP")->find("permission denied") != std::string::npos);
    LLT_CHECK(aclient.send_raw("SET_SMART_FN 1")->find("permission denied") != std::string::npos);
    const std::string encoded_key = llt::base64url_encode("k:30:1:0,k:30:0:10");
    LLT_CHECK(aclient.send_raw("MACRO_PLAY 1 1 " + encoded_key)->find("permission denied") != std::string::npos);

    if (as_root) LLT_CHECK(::seteuid(0) == 0);
    LLT_CHECK(llt_test::read_text(fw_attr / "current_value") == before_pl1);
    LLT_CHECK(!fs::exists(llt::automation_config_path()));
    ::kill(apid, SIGTERM);
    ::waitpid(apid, &status, 0);
  }

  // Test stateful Script Console IPC, simulated evdev/uinput Macro Record & Playback,
  // and Wayland Global Smart Fn Lock (hold & tap) over real Unix socket.
  {
    const fs::path input_dir = env.root / "input";
    const fs::path uinput_sink = env.root / "uinput.bin";
    fs::create_directories(input_dir);
    llt_test::write_text(uinput_sink, "");
    llt_test::write_text(env.sysfs / "bus/platform/drivers/ideapad_acpi/VPC2004:00/fn_lock", "1\n");

    // Create a FIFO event0 so we can push live evdev events into the running daemon.
    const fs::path fifo_path = input_dir / "event0";
    LLT_CHECK(::mkfifo(fifo_path.c_str(), 0600) == 0);

    const fs::path d2_sock = env.root / "llt_v25.sock";
    const pid_t d2_pid = ::fork();
    LLT_CHECK(d2_pid >= 0);
    if (d2_pid == 0) {
      ::setenv("LLT_SYSFS_ROOT", env.sysfs.c_str(), 1);
      ::setenv("LLT_PROC_ROOT", env.procfs.c_str(), 1);
      ::setenv("LLT_SOCKET_PATH", d2_sock.c_str(), 1);
      ::setenv("LLT_INPUT_DIR", input_dir.c_str(), 1);
      ::setenv("LLT_UINPUT_PATH", uinput_sink.c_str(), 1);
      ::execl(LLT_DAEMON_BIN, LLT_DAEMON_BIN, "--no-automation", "--socket", d2_sock.c_str(), nullptr);
      ::_exit(127);
    }

    const llt::IpcClient c2(d2_sock);
    bool d2_ready = false;
    for (int i = 0; i < 40; ++i) {
      if (c2.is_daemon_reachable()) {
        d2_ready = true;
        break;
      }
      std::this_thread::sleep_for(std::chrono::milliseconds(50));
    }
    LLT_CHECK(d2_ready);

    // 1. Stateful Script Console IPC tests
    const auto sc1 = c2.send_raw("SCRIPT_EVAL s1 " + llt::base64url_encode(
        "var base = Battery.Capacity();\nPowerMode.Set(\"performance\");\nvar m = PowerMode.Get();\nPrint($\"m={m},pct={base}\");"));
    LLT_CHECK(sc1 && sc1->find("\"ok\":true") != std::string::npos);
    LLT_CHECK(sc1->find("m=performance,pct=78") != std::string::npos);
    LLT_CHECK(llt_test::read_text(env.sysfs / "firmware/acpi/platform_profile") == "performance");

    const auto sc2 = c2.send_raw("SCRIPT_EVAL s1 " + llt::base64url_encode("base + 22"));
    LLT_CHECK(sc2 && sc2->find("\"value\":\"100\"") != std::string::npos);

    const auto sc_obj = c2.send_raw("SCRIPT_EVAL s1 " + llt::base64url_encode(
        "RGB.SetZones(\"#112233\",\"#445566\",\"#778899\",\"#aabbcc\");\n"
        "Battery.SetConservation(true);\n"
        "if (Fan.MaxTemp() > 50) { Print(\"hot\"); } else { Print(\"cool\"); }\n"
        "GPU.Mode()"));
    LLT_CHECK(sc_obj && sc_obj->find("\"ok\":true") != std::string::npos);
    LLT_CHECK(sc_obj->find("hot") != std::string::npos);
    LLT_CHECK(llt_test::read_text(env.sysfs / "bus/platform/drivers/ideapad_acpi/VPC2004:00/conservation_mode") == "1");

    const auto sc_vars = c2.send_raw("SCRIPT_VARS s1");
    LLT_CHECK(sc_vars && sc_vars->find("\"base\":\"78\"") != std::string::npos);

    LLT_CHECK(c2.send_raw("SCRIPT_RESET s1")->find("\"reset\":true") != std::string::npos);
    const auto sc_after_reset = c2.send_raw("SCRIPT_EVAL s1 " + llt::base64url_encode("base"));
    LLT_CHECK(sc_after_reset && sc_after_reset->find("\"ok\":false") != std::string::npos);
    LLT_CHECK(sc_after_reset->find("\"line\":1") != std::string::npos);

    // 2. Macro status & simulated evdev recording + uinput playback
    const auto mstat = c2.send_raw("MACRO_STATUS");
    LLT_CHECK(mstat && mstat->find("\"evdev_available\":true") != std::string::npos);
    LLT_CHECK(mstat->find("\"uinput_available\":true") != std::string::npos);

    LLT_CHECK(c2.send_raw("MACRO_RECORD_START all")->find("\"recording\":true") != std::string::npos);
    const int fifo_wfd = ::open(fifo_path.c_str(), O_WRONLY | O_NONBLOCK);
    LLT_CHECK(fifo_wfd >= 0);
    append_input_event(fifo_wfd, EV_KEY, KEY_A, 1);
    append_input_event(fifo_wfd, EV_KEY, KEY_A, 0);
    append_input_event(fifo_wfd, EV_KEY, BTN_LEFT, 1);
    append_input_event(fifo_wfd, EV_KEY, BTN_LEFT, 0);
    append_input_event(fifo_wfd, EV_REL, REL_WHEEL, 1);
    append_input_event(fifo_wfd, EV_REL, REL_X, 12);
    append_input_event(fifo_wfd, EV_REL, REL_Y, -5);
    append_input_event(fifo_wfd, EV_SYN, SYN_REPORT, 0);
    std::this_thread::sleep_for(std::chrono::milliseconds(150));

    const auto mstop = c2.send_raw("MACRO_RECORD_STOP");
    LLT_CHECK(mstop && mstop->find("\"ok\":true") != std::string::npos);
    LLT_CHECK(mstop->find("\"count\":6") != std::string::npos);
    ::close(fifo_wfd);

    // Invalid unbalanced macro rejected
    LLT_CHECK(c2.send_raw("MACRO_PLAY 1 1 " + llt::base64url_encode("k:30:1:0"))->find("\"ok\":false") != std::string::npos);

    // Play balanced macro to simulated uinput sink
    const std::string play_seq = "k:30:1:0,k:30:0:5,b:272:1:5,b:272:0:5,w:0:1:5,m:12:-5:5";
    LLT_CHECK(c2.send_raw("MACRO_PLAY 1 1 0 " + llt::base64url_encode(play_seq))->find("\"playing\":true") != std::string::npos);
    bool finished_play = false;
    for (int i = 0; i < 40; ++i) {
      const auto ms = c2.send_raw("MACRO_STATUS");
      if (ms && ms->find("\"playing\":false") != std::string::npos) {
        finished_play = true;
        break;
      }
      std::this_thread::sleep_for(std::chrono::milliseconds(50));
    }
    LLT_CHECK(finished_play);
    const auto written = read_input_events_file(uinput_sink);
    bool saw_a_down = false, saw_btn_down = false, saw_wheel = false, saw_motion = false;
    for (const auto& ev : written) {
      if (ev.type == EV_KEY && ev.code == KEY_A && ev.value == 1) saw_a_down = true;
      if (ev.type == EV_KEY && ev.code == BTN_LEFT && ev.value == 1) saw_btn_down = true;
      if (ev.type == EV_REL && ev.code == REL_WHEEL && ev.value == 1) saw_wheel = true;
      if (ev.type == EV_REL && ev.code == REL_X && ev.value == 12) saw_motion = true;
    }
    LLT_CHECK(saw_a_down && saw_btn_down && saw_wheel && saw_motion);

    // 3. Simulated Wayland Global Smart Fn Lock (hold & tap)
    LLT_CHECK(c2.send_raw("SET_SMART_FN 1")->find("\"evdev_available\":true") != std::string::npos);
    const int sf_wfd = ::open(fifo_path.c_str(), O_WRONLY | O_NONBLOCK);
    LLT_CHECK(sf_wfd >= 0);
    append_input_event(sf_wfd, EV_KEY, KEY_LEFTALT, 1);
    append_input_event(sf_wfd, EV_SYN, SYN_REPORT, 0);
    bool unlocked = false;
    for (int i = 0; i < 20; ++i) {
      if (llt_test::read_text(env.sysfs / "bus/platform/drivers/ideapad_acpi/VPC2004:00/fn_lock") == "0") {
        unlocked = true;
        break;
      }
      std::this_thread::sleep_for(std::chrono::milliseconds(30));
    }
    LLT_CHECK(unlocked);
    append_input_event(sf_wfd, EV_KEY, KEY_LEFTALT, 0);
    append_input_event(sf_wfd, EV_SYN, SYN_REPORT, 0);
    bool restored = false;
    for (int i = 0; i < 20; ++i) {
      if (llt_test::read_text(env.sysfs / "bus/platform/drivers/ideapad_acpi/VPC2004:00/fn_lock") == "1") {
        restored = true;
        break;
      }
      std::this_thread::sleep_for(std::chrono::milliseconds(30));
    }
    LLT_CHECK(restored);

    // Mode 3: tap Alt toggles Fn Lock; Alt+Tab must NOT toggle
    std::this_thread::sleep_for(std::chrono::milliseconds(170));
    LLT_CHECK(c2.send_raw("SET_SMART_FN 3")->find("\"smart_fn_mode\":3") != std::string::npos);
    append_input_event(sf_wfd, EV_KEY, KEY_LEFTALT, 1);
    append_input_event(sf_wfd, EV_KEY, KEY_TAB, 1);
    append_input_event(sf_wfd, EV_KEY, KEY_TAB, 0);
    append_input_event(sf_wfd, EV_KEY, KEY_LEFTALT, 0);
    std::this_thread::sleep_for(std::chrono::milliseconds(100));
    LLT_CHECK(llt_test::read_text(env.sysfs / "bus/platform/drivers/ideapad_acpi/VPC2004:00/fn_lock") == "1");

    append_input_event(sf_wfd, EV_KEY, KEY_LEFTALT, 1);
    append_input_event(sf_wfd, EV_KEY, KEY_LEFTALT, 0);
    bool toggled = false;
    for (int i = 0; i < 20; ++i) {
      if (llt_test::read_text(env.sysfs / "bus/platform/drivers/ideapad_acpi/VPC2004:00/fn_lock") == "0") {
        toggled = true;
        break;
      }
      std::this_thread::sleep_for(std::chrono::milliseconds(30));
    }
    LLT_CHECK(toggled);
    ::close(sf_wfd);

    ::kill(d2_pid, SIGTERM);
    ::waitpid(d2_pid, &status, 0);
  }

  // P0 hardening tests (2.5.1):
  // 1) Self virtual uinput device (`event_llt_self`) is skipped by evdev scan.
  // 2) Hot-unplug / EOF balances held Smart Fn modifier & restores Fn Lock.
  // 3) Lock-screen state (`LLT_LOCK_STATE_FILE`) refuses start & aborts active recording.
  {
    const fs::path p0_input = env.root / "p0_input";
    const fs::path p0_uinput = env.root / "p0_uinput.bin";
    const fs::path p0_lock = env.root / "session.lock";
    fs::create_directories(p0_input);
    llt_test::write_text(p0_uinput, "");
    llt_test::write_text(p0_lock, "0\n");
    llt_test::write_text(env.sysfs / "bus/platform/drivers/ideapad_acpi/VPC2004:00/fn_lock", "1\n");

    const fs::path self_fifo = p0_input / "event_llt_self";
    const fs::path real_fifo = p0_input / "event0";
    LLT_CHECK(::mkfifo(self_fifo.c_str(), 0600) == 0);
    LLT_CHECK(::mkfifo(real_fifo.c_str(), 0600) == 0);

    const fs::path p0_sock = env.root / "llt_p0.sock";
    const pid_t p0_pid = ::fork();
    LLT_CHECK(p0_pid >= 0);
    if (p0_pid == 0) {
      ::setenv("LLT_SYSFS_ROOT", env.sysfs.c_str(), 1);
      ::setenv("LLT_PROC_ROOT", env.procfs.c_str(), 1);
      ::setenv("LLT_SOCKET_PATH", p0_sock.c_str(), 1);
      ::setenv("LLT_INPUT_DIR", p0_input.c_str(), 1);
      ::setenv("LLT_UINPUT_PATH", p0_uinput.c_str(), 1);
      ::setenv("LLT_LOCK_STATE_FILE", p0_lock.c_str(), 1);
      ::execl(LLT_DAEMON_BIN, LLT_DAEMON_BIN, "--no-automation", "--socket", p0_sock.c_str(), nullptr);
      ::_exit(127);
    }

    const llt::IpcClient cp0(p0_sock);
    bool p0_ready = false;
    for (int i = 0; i < 40; ++i) {
      if (cp0.is_daemon_reachable()) {
        p0_ready = true;
        break;
      }
      std::this_thread::sleep_for(std::chrono::milliseconds(50));
    }
    LLT_CHECK(p0_ready);

    // 1) Self virtual device skipped: only 1 device (event0) should be counted, not 2.
    const auto p0_stat = cp0.send_raw("MACRO_STATUS");
    LLT_CHECK(p0_stat && p0_stat->find("\"evdev_devices\":1") != std::string::npos);

    // 2) Active recording aborted immediately when lock screen engages.
    LLT_CHECK(cp0.send_raw("MACRO_RECORD_START kbd")->find("\"recording\":true") != std::string::npos);
    llt_test::write_text(p0_lock, "1\n");
    std::this_thread::sleep_for(std::chrono::milliseconds(150));
    const auto p0_poll = cp0.send_raw("MACRO_RECORD_POLL");
    LLT_CHECK(p0_poll && p0_poll->find("\"recording\":false") != std::string::npos);
    LLT_CHECK(p0_poll->find("session locked") != std::string::npos);
    // Starting recording while locked must be rejected.
    const auto p0_refused = cp0.send_raw("MACRO_RECORD_START kbd");
    LLT_CHECK(p0_refused && p0_refused->find("\"ok\":false") != std::string::npos);
    LLT_CHECK(p0_refused->find("locked") != std::string::npos);
    llt_test::write_text(p0_lock, "0\n");

    // 3) Smart Fn hot-unplug / EOF while Alt is held must restore Fn Lock automatically.
    LLT_CHECK(cp0.send_raw("SET_SMART_FN 1")->find("\"evdev_available\":true") != std::string::npos);
    const int wfd = ::open(real_fifo.c_str(), O_WRONLY | O_NONBLOCK);
    LLT_CHECK(wfd >= 0);
    append_input_event(wfd, EV_KEY, KEY_LEFTALT, 1);
    append_input_event(wfd, EV_SYN, SYN_REPORT, 0);
    bool p0_unlocked = false;
    for (int i = 0; i < 20; ++i) {
      if (llt_test::read_text(env.sysfs / "bus/platform/drivers/ideapad_acpi/VPC2004:00/fn_lock") == "0") {
        p0_unlocked = true;
        break;
      }
      std::this_thread::sleep_for(std::chrono::milliseconds(30));
    }
    LLT_CHECK(p0_unlocked);
    // Simulate sudden disconnect without releasing Alt (close writer -> POLLHUP/EOF).
    ::close(wfd);
    bool p0_restored = false;
    for (int i = 0; i < 20; ++i) {
      if (llt_test::read_text(env.sysfs / "bus/platform/drivers/ideapad_acpi/VPC2004:00/fn_lock") == "1") {
        p0_restored = true;
        break;
      }
      std::this_thread::sleep_for(std::chrono::milliseconds(30));
    }
    LLT_CHECK(p0_restored);

    ::kill(p0_pid, SIGTERM);
    ::waitpid(p0_pid, &status, 0);
  }

  // Active-seat authorization test (2.5.2):
  // Using LLT_SESSIONS_DIR, verify an inactive/remote UID (even if group-authorized via sudo/plugdev)
  // is denied MACRO_RECORD_START, while an active local non-remote seat UID succeeds.
  {
    const fs::path s_input = env.root / "seat_input";
    const fs::path s_uinput = env.root / "seat_uinput.bin";
    const fs::path s_dir = env.root / "sessions";
    fs::create_directories(s_input);
    fs::create_directories(s_dir);
    llt_test::write_text(s_uinput, "");
    const fs::path s_fifo = s_input / "event0";
    LLT_CHECK(::mkfifo(s_fifo.c_str(), 0666) == 0);

    const bool as_root = (::geteuid() == 0);
    const uid_t seat_uid = as_root ? 65534 : ::geteuid();
    const fs::path s_sock = env.root / "llt_seat.sock";
    if (as_root) {
      fs::permissions(env.root, fs::perms::others_exec | fs::perms::others_read, fs::perm_options::add);
      fs::permissions(s_input, fs::perms::others_exec | fs::perms::others_read, fs::perm_options::add);
    }

    // Spawn daemon as current user (if root, run with --no-group-auth? No, test checks real seat
    // denial specifically for non-root UID 65534 by giving daemon --auth-uid 1000 while keeping
    // group auth enabled, or by testing REMOTE=1 session file).
    const pid_t s_pid = ::fork();
    LLT_CHECK(s_pid >= 0);
    if (s_pid == 0) {
      ::setenv("LLT_SYSFS_ROOT", env.sysfs.c_str(), 1);
      ::setenv("LLT_PROC_ROOT", env.procfs.c_str(), 1);
      ::setenv("LLT_SOCKET_PATH", s_sock.c_str(), 1);
      ::setenv("LLT_INPUT_DIR", s_input.c_str(), 1);
      ::setenv("LLT_UINPUT_PATH", s_uinput.c_str(), 1);
      ::setenv("LLT_SESSIONS_DIR", s_dir.c_str(), 1);
      ::execl(LLT_DAEMON_BIN, LLT_DAEMON_BIN, "--no-automation", "--socket", s_sock.c_str(), nullptr);
      ::_exit(127);
    }

    const llt::IpcClient cs(s_sock);
    bool s_ready = false;
    for (int i = 0; i < 40; ++i) {
      if (cs.is_daemon_reachable()) {
        s_ready = true;
        break;
      }
      std::this_thread::sleep_for(std::chrono::milliseconds(50));
    }
    LLT_CHECK(s_ready);

    // Note: test active-local-seat gating via LLT_SESSIONS_DIR.
    // Note that handle_client checks peer_authorized && is_peer_active_local_seat;
    // keep daemon --self-test / group auth accurate by using a non-root check OR
    // spawning as the daemon user. Here we directly verify:
    //   1) Remote session (REMOTE=yes / REMOTE=1) is denied.
    //   2) Inactive session (STATE=closing) is denied.
    //   3) Active local non-remote session (STATE=active, no REMOTE) succeeds.
    if (as_root) {
      // Look up an allowed group (`plugdev`/`sudo`/`wheel`/`legion`) so peer_uid 65534 passes
      // is_peer_authorized_for_mutation() and directly exercises the active-local-seat gate!
      std::optional<gid_t> allowed_gid;
      for (const char* gname : {"plugdev", "sudo", "wheel", "legion"}) {
        if (group* grp = ::getgrnam(gname); grp != nullptr) {
          allowed_gid = grp->gr_gid;
          break;
        }
      }
      if (allowed_gid.has_value()) {
        llt_test::write_text(s_dir / "s1",
                             std::string("UID=") + std::to_string(seat_uid) + "\nSTATE=active\nREMOTE=yes\n");
        LLT_CHECK(::setegid(*allowed_gid) == 0);
        LLT_CHECK(::seteuid(seat_uid) == 0);
        const auto deny_remote = cs.send_raw("MACRO_RECORD_START kbd");
        LLT_CHECK(deny_remote && deny_remote->find("active local session seat required") != std::string::npos);

        // Temporarily elevate to update the session file owned by root, then drop back.
        LLT_CHECK(::seteuid(0) == 0);
        llt_test::write_text(s_dir / "s1",
                             std::string("UID=") + std::to_string(seat_uid) + "\nSTATE=closing\n");
        LLT_CHECK(::seteuid(seat_uid) == 0);
        const auto deny_inactive = cs.send_raw("MACRO_RECORD_START kbd");
        LLT_CHECK(deny_inactive && deny_inactive->find("active local session seat required") != std::string::npos);

        LLT_CHECK(::seteuid(0) == 0);
        llt_test::write_text(s_dir / "s1",
                             std::string("UID=") + std::to_string(seat_uid) + "\nSTATE=active\n");
        LLT_CHECK(::seteuid(seat_uid) == 0);
        const auto ok_local = cs.send_raw("MACRO_RECORD_START kbd");
        LLT_CHECK(ok_local && ok_local->find("\"recording\":true") != std::string::npos);
        LLT_CHECK(cs.send_raw("MACRO_RECORD_STOP")->find("\"ok\":true") != std::string::npos);
        LLT_CHECK(::seteuid(0) == 0);
        LLT_CHECK(::setegid(0) == 0);
      } else {
        llt_test::write_text(s_dir / "s1",
                             std::string("UID=") + std::to_string(seat_uid) + "\nSTATE=active\nREMOTE=yes\n");
        LLT_CHECK(::seteuid(seat_uid) == 0);
        const auto deny_remote = cs.send_raw("MACRO_RECORD_START kbd");
        LLT_CHECK(deny_remote && deny_remote->find("permission denied") != std::string::npos);
        LLT_CHECK(::seteuid(0) == 0);
      }
    } else {
      // Non-root runner: daemon runs as seat_uid without --auth-uid override,
      // so seat check is enforced on the exact same peer_uid!
      llt_test::write_text(s_dir / "s1",
                           std::string("UID=") + std::to_string(seat_uid) + "\nSTATE=active\nREMOTE=yes\n");
      const auto deny_remote = cs.send_raw("MACRO_RECORD_START kbd");
      LLT_CHECK(deny_remote && deny_remote->find("active local session seat required") != std::string::npos);

      llt_test::write_text(s_dir / "s1",
                           std::string("UID=") + std::to_string(seat_uid) + "\nSTATE=closing\n");
      const auto deny_inactive = cs.send_raw("MACRO_RECORD_START kbd");
      LLT_CHECK(deny_inactive && deny_inactive->find("active local session seat required") != std::string::npos);

      llt_test::write_text(s_dir / "s1",
                           std::string("UID=") + std::to_string(seat_uid) + "\nSTATE=active\n");
      const auto ok_local = cs.send_raw("MACRO_RECORD_START kbd");
      LLT_CHECK(ok_local && ok_local->find("\"recording\":true") != std::string::npos);
      LLT_CHECK(cs.send_raw("MACRO_RECORD_STOP")->find("\"ok\":true") != std::string::npos);
    }

    ::kill(s_pid, SIGTERM);
    ::waitpid(s_pid, &status, 0);
  }

  // Missing evdev/uinput nodes must report unavailable cleanly without crashing.
  {
    const fs::path d3_sock = env.root / "llt_no_evdev.sock";
    const pid_t d3_pid = ::fork();
    LLT_CHECK(d3_pid >= 0);
    if (d3_pid == 0) {
      ::setenv("LLT_SYSFS_ROOT", env.sysfs.c_str(), 1);
      ::setenv("LLT_PROC_ROOT", env.procfs.c_str(), 1);
      ::setenv("LLT_SOCKET_PATH", d3_sock.c_str(), 1);
      ::setenv("LLT_INPUT_DIR", (env.root / "missing_input").c_str(), 1);
      ::setenv("LLT_UINPUT_PATH", (env.root / "missing_uinput").c_str(), 1);
      ::execl(LLT_DAEMON_BIN, LLT_DAEMON_BIN, "--no-automation", "--socket", d3_sock.c_str(), nullptr);
      ::_exit(127);
    }
    const llt::IpcClient c3(d3_sock);
    bool d3_ready = false;
    for (int i = 0; i < 40; ++i) {
      if (c3.is_daemon_reachable()) {
        d3_ready = true;
        break;
      }
      std::this_thread::sleep_for(std::chrono::milliseconds(50));
    }
    LLT_CHECK(d3_ready);
    const auto st3 = c3.send_raw("MACRO_STATUS");
    LLT_CHECK(st3 && st3->find("\"evdev_available\":false") != std::string::npos);
    LLT_CHECK(st3->find("\"uinput_available\":false") != std::string::npos);
    LLT_CHECK(c3.send_raw("MACRO_RECORD_START kbd")->find("\"ok\":false") != std::string::npos);
    ::kill(d3_pid, SIGTERM);
    ::waitpid(d3_pid, &status, 0);
  }

  std::cout << "test_llt_daemon_ipc passed\n";
  return 0;
}
