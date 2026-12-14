#include "llt/config.hpp"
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

pid_t spawn_daemon(const fs::path& sock_path, const fs::path& sysfs, const fs::path& procfs,
                   const fs::path& cfg_path) {
  const pid_t pid = ::fork();
  LLT_CHECK(pid >= 0);
  if (pid == 0) {
    ::setenv("LLT_SYSFS_ROOT", sysfs.c_str(), 1);
    ::setenv("LLT_PROC_ROOT", procfs.c_str(), 1);
    ::setenv("LLT_SOCKET_PATH", sock_path.c_str(), 1);
    ::setenv("LLT_CONFIG_PATH", cfg_path.c_str(), 1);
    ::execl(LLT_DAEMON_BIN, LLT_DAEMON_BIN, "--socket", sock_path.c_str(), nullptr);
    ::_exit(127);
  }
  return pid;
}

}  // namespace

int main() {
  llt_test::SyntheticLegionEnv env("daemon_ipc");
  const fs::path sock_path = env.root / "llt.sock";
  const fs::path cfg_path = env.root / "auto.ini";

  llt::AutomationConfig cfg;
  cfg.enabled = true;
  cfg.poll_interval_ms = 250;
  cfg.on_ac.power_mode = llt::PowerMode::Performance;
  cfg.on_ac.kbd_brightness = 2;
  cfg.on_battery.power_mode = llt::PowerMode::Quiet;
  cfg.on_battery.kbd_brightness = 0;
  LLT_CHECK(llt::save_automation_config(cfg, cfg_path).has_value());

  const pid_t pid = spawn_daemon(sock_path, env.sysfs, env.procfs, cfg_path);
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

  // Negative security tests over real Unix socket
  const auto neg1 = client.send_raw("SET_MODE ../../etc/shadow");
  LLT_CHECK(neg1.has_value() && neg1->find("\"ok\":false") != std::string::npos);

  const auto neg2 = client.send_raw("SET_SWITCH fn-lock on;reboot");
  LLT_CHECK(neg2.has_value() && neg2->find("\"ok\":false") != std::string::npos);

  const auto neg3 = client.send_raw("UNKNOWN_CMD foo");
  LLT_CHECK(neg3.has_value() && neg3->find("\"ok\":false") != std::string::npos);

  // Trigger AC unplug automation (1 -> 0)
  llt_test::write_text(env.sysfs / "class/power_supply/AC/online", "0\n");
  bool switched_to_quiet = false;
  for (int i = 0; i < 20; ++i) {
    if (llt_test::read_text(env.sysfs / "firmware/acpi/platform_profile") == "quiet") {
      switched_to_quiet = true;
      break;
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(100));
  }
  LLT_CHECK(switched_to_quiet);
  LLT_CHECK(llt_test::read_text(env.sysfs / "class/leds/rgb:kbd_backlight/brightness") == "0");

  ::kill(pid, SIGTERM);
  int status = 0;
  ::waitpid(pid, &status, 0);
  LLT_CHECK(WIFEXITED(status) && WEXITSTATUS(status) == 0);
  LLT_CHECK(!fs::exists(sock_path));

  std::cout << "test_llt_daemon_ipc passed\n";
  return 0;
}
