#include "llt/config.hpp"
#include "llt/controller.hpp"
#include "llt/ipc.hpp"
#include "test_helpers.hpp"

#include <chrono>
#include <csignal>
#include <cstdlib>
#include <filesystem>
#include <iostream>
#include <sys/wait.h>
#include <thread>
#include <unistd.h>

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
    if (as_root) LLT_CHECK(::seteuid(0) == 0);
    LLT_CHECK(llt_test::read_text(fw_attr / "current_value") == before_pl1);
    LLT_CHECK(!fs::exists(llt::automation_config_path()));
    ::kill(apid, SIGTERM);
    ::waitpid(apid, &status, 0);
  }

  std::cout << "test_llt_daemon_ipc passed\n";
  return 0;
}
