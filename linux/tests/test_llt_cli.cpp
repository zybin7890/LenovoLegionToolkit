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
#include <vector>

namespace fs = std::filesystem;

namespace {

struct CmdResult {
  int exit_code{-1};
  std::string output;
};

CmdResult run_cli(const std::vector<std::string>& args, const fs::path& sysfs, const fs::path& procfs,
                  const fs::path& sock) {
  int pipefd[2]{};
  LLT_CHECK(::pipe(pipefd) == 0);
  const pid_t pid = ::fork();
  LLT_CHECK(pid >= 0);
  if (pid == 0) {
    ::close(pipefd[0]);
    ::dup2(pipefd[1], STDOUT_FILENO);
    ::dup2(pipefd[1], STDERR_FILENO);
    ::close(pipefd[1]);
    ::setenv("LLT_SYSFS_ROOT", sysfs.c_str(), 1);
    ::setenv("LLT_PROC_ROOT", procfs.c_str(), 1);
    ::setenv("LLT_SOCKET_PATH", sock.c_str(), 1);

    std::vector<char*> argv;
    argv.push_back(const_cast<char*>(LLT_CLI_BIN));
    for (const auto& a : args) {
      argv.push_back(const_cast<char*>(a.c_str()));
    }
    argv.push_back(nullptr);
    ::execv(LLT_CLI_BIN, argv.data());
    ::_exit(127);
  }
  ::close(pipefd[1]);
  std::string out;
  char buf[1024];
  while (true) {
    const ssize_t n = ::read(pipefd[0], buf, sizeof(buf));
    if (n <= 0) break;
    out.append(buf, static_cast<std::size_t>(n));
  }
  ::close(pipefd[0]);
  int st = 0;
  ::waitpid(pid, &st, 0);
  const int code = WIFEXITED(st) ? WEXITSTATUS(st) : -1;
  return CmdResult{code, std::move(out)};
}

}  // namespace

int main() {
  llt_test::SyntheticLegionEnv env("cli");
  llt_test::write_text(env.sysfs / "firmware/acpi/platform_profile_choices",
                       "low-power balanced performance max-power custom\n");
  const fs::path fw_attr = env.sysfs / "class/firmware-attributes/lenovo-wmi-other-0/attributes/ppt_pl1_spl";
  llt_test::write_text(fw_attr / "current_value", "90\n");
  llt_test::write_text(fw_attr / "min_value", "50\n");
  llt_test::write_text(fw_attr / "max_value", "165\n");
  llt_test::write_text(fw_attr / "type", "integer\n");
  llt_test::write_text(env.sysfs / "class/power_supply/BAT0/charge_control_start_threshold", "40\n");
  llt_test::write_text(env.sysfs / "class/power_supply/BAT0/charge_control_end_threshold", "60\n");

  const fs::path sock_path = env.root / "llt_cli.sock";

  const pid_t dpid = ::fork();
  LLT_CHECK(dpid >= 0);
  if (dpid == 0) {
    ::setenv("LLT_SYSFS_ROOT", env.sysfs.c_str(), 1);
    ::setenv("LLT_PROC_ROOT", env.procfs.c_str(), 1);
    ::setenv("LLT_SOCKET_PATH", sock_path.c_str(), 1);
    ::execl(LLT_DAEMON_BIN, LLT_DAEMON_BIN, "--no-automation", "--socket", sock_path.c_str(), nullptr);
    ::_exit(127);
  }

  const llt::IpcClient probe(sock_path);
  bool ready = false;
  for (int i = 0; i < 40; ++i) {
    if (probe.is_daemon_reachable()) {
      ready = true;
      break;
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(50));
  }
  LLT_CHECK(ready);

  const auto disabled = probe.send_raw("SET_AUTOMATION on 500 quiet - - - - - - -");
  LLT_CHECK(disabled && disabled->find("--no-automation") != std::string::npos);

  const auto ver = run_cli({"--version"}, env.sysfs, env.procfs, sock_path);
  LLT_CHECK(ver.exit_code == 0 && ver.output.find("legion-toolkit-cli") != std::string::npos);

  const auto st_test = run_cli({"--self-test"}, env.sysfs, env.procfs, sock_path);
  LLT_CHECK(st_test.exit_code == 0);

  const auto status_json = run_cli({"status", "--json"}, env.sysfs, env.procfs, sock_path);
  LLT_CHECK(status_json.exit_code == 0);
  LLT_CHECK(status_json.output.find("\"power_mode\":\"balanced\"") != std::string::npos);
  LLT_CHECK(status_json.output.find("\"capacity_pct\":78") != std::string::npos);
  LLT_CHECK(status_json.output.find("\"vendor_name\":\"NVIDIA\"") != std::string::npos);

  const auto fans_json = run_cli({"fans", "--json"}, env.sysfs, env.procfs, sock_path);
  LLT_CHECK(fans_json.exit_code == 0);
  LLT_CHECK(fans_json.output.find("\"rpm\":2400") != std::string::npos);
  LLT_CHECK(fans_json.output.find("\"supports_custom_curve\":true") != std::string::npos);

  const auto hybrid_path = env.sysfs / "devices/platform/legion_laptop/hybrid_mode";
  LLT_CHECK(run_cli({"gpu", "discrete"}, env.sysfs, env.procfs, sock_path).exit_code == 0);
  LLT_CHECK(llt_test::read_text(hybrid_path) == "0");
  LLT_CHECK(run_cli({"gpu", "auto"}, env.sysfs, env.procfs, sock_path).exit_code != 0);
  LLT_CHECK(run_cli({"gpu", "hybrid"}, env.sysfs, env.procfs, sock_path).exit_code == 0);
  LLT_CHECK(llt_test::read_text(hybrid_path) == "1");

  LLT_CHECK(run_cli({"mode", "performance"}, env.sysfs, env.procfs, sock_path).exit_code == 0);
  LLT_CHECK(llt_test::read_text(env.sysfs / "firmware/acpi/platform_profile") == "performance");

  LLT_CHECK(run_cli({"mode", "extreme"}, env.sysfs, env.procfs, sock_path).exit_code == 0);
  LLT_CHECK(llt_test::read_text(env.sysfs / "firmware/acpi/platform_profile") == "max-power");

  const auto pwr_json = run_cli({"power", "--json"}, env.sysfs, env.procfs, sock_path);
  LLT_CHECK(pwr_json.exit_code == 0 && pwr_json.output.find("\"ppt_pl1_spl\"") != std::string::npos);

  LLT_CHECK(run_cli({"power", "set", "ppt_pl1_spl", "120"}, env.sysfs, env.procfs, sock_path).exit_code == 0);
  LLT_CHECK(llt_test::read_text(fw_attr / "current_value") == "120");
  LLT_CHECK(run_cli({"power", "set", "ppt_pl1_spl", "999"}, env.sysfs, env.procfs, sock_path).exit_code != 0);

  LLT_CHECK(run_cli({"battery", "threshold", "75", "80"}, env.sysfs, env.procfs, sock_path).exit_code == 0);
  LLT_CHECK(llt_test::read_text(env.sysfs / "class/power_supply/BAT0/charge_control_start_threshold") == "75");
  LLT_CHECK(llt_test::read_text(env.sysfs / "class/power_supply/BAT0/charge_control_end_threshold") == "80");
  LLT_CHECK(run_cli({"battery", "threshold", "85", "80"}, env.sysfs, env.procfs, sock_path).exit_code != 0);

  LLT_CHECK(run_cli({"battery", "conservation", "on"}, env.sysfs, env.procfs, sock_path).exit_code == 0);
  LLT_CHECK(llt_test::read_text(env.sysfs / "bus/platform/drivers/ideapad_acpi/VPC2004:00/conservation_mode") == "1");

  LLT_CHECK(run_cli({"battery", "rapid-charge", "on"}, env.sysfs, env.procfs, sock_path).exit_code == 0);
  LLT_CHECK(llt_test::read_text(env.sysfs / "bus/platform/drivers/ideapad_acpi/VPC2004:00/rapid_charge") == "1");

  LLT_CHECK(run_cli({"set", "touchpad", "off"}, env.sysfs, env.procfs, sock_path).exit_code == 0);
  LLT_CHECK(llt_test::read_text(env.sysfs / "bus/platform/drivers/ideapad_acpi/VPC2004:00/touchpad") == "0");

  LLT_CHECK(run_cli({"set", "overdrive", "on"}, env.sysfs, env.procfs, sock_path).exit_code == 0);
  LLT_CHECK(llt_test::read_text(env.sysfs / "devices/platform/legion_laptop/overdrive") == "1");

  LLT_CHECK(run_cli({"kbd", "2"}, env.sysfs, env.procfs, sock_path).exit_code == 0);
  LLT_CHECK(llt_test::read_text(env.sysfs / "class/leds/rgb:kbd_backlight/brightness") == "2");

  // Negative CLI tests
  LLT_CHECK(run_cli({"mode", "invalid_mode"}, env.sysfs, env.procfs, sock_path).exit_code != 0);
  LLT_CHECK(run_cli({"set", "unknown_switch", "on"}, env.sysfs, env.procfs, sock_path).exit_code != 0);
  LLT_CHECK(run_cli({"kbd", "999"}, env.sysfs, env.procfs, sock_path).exit_code != 0);

  // Stateful script console, macro status, and smart-fn CLI tests
  const auto sc1 = run_cli({"script", "--session", "tcli", "-e", "var c = Battery.Capacity(); Print(c);"},
                           env.sysfs, env.procfs, sock_path);
  LLT_CHECK(sc1.exit_code == 0 && sc1.output.find("78") != std::string::npos);
  const auto sc2 = run_cli({"script", "--session", "tcli", "-e", "c + 2"},
                           env.sysfs, env.procfs, sock_path);
  LLT_CHECK(sc2.exit_code == 0 && sc2.output.find("80") != std::string::npos);
  const auto sc_vars = run_cli({"script", "--session", "tcli", "--vars"},
                               env.sysfs, env.procfs, sock_path);
  LLT_CHECK(sc_vars.exit_code == 0 && sc_vars.output.find("\"c\":\"78\"") != std::string::npos);
  LLT_CHECK(run_cli({"script", "--session", "tcli", "--reset"},
                    env.sysfs, env.procfs, sock_path).exit_code == 0);
  LLT_CHECK(run_cli({"script", "--session", "tcli", "-e", "c"},
                    env.sysfs, env.procfs, sock_path).exit_code != 0);
  LLT_CHECK(run_cli({"macro", "status"}, env.sysfs, env.procfs, sock_path).exit_code == 0);
  LLT_CHECK(run_cli({"smart-fn", "get"}, env.sysfs, env.procfs, sock_path).exit_code == 0);
  LLT_CHECK(run_cli({"smart-fn", "set", "9"}, env.sysfs, env.procfs, sock_path).exit_code != 0);

  ::kill(dpid, SIGTERM);
  int st = 0;
  ::waitpid(dpid, &st, 0);

#ifdef LLT_GUI_BIN
  {
    int pipefd[2]{};
    LLT_CHECK(::pipe(pipefd) == 0);
    const pid_t gpid = ::fork();
    LLT_CHECK(gpid >= 0);
    if (gpid == 0) {
      ::close(pipefd[0]);
      ::dup2(pipefd[1], STDOUT_FILENO);
      ::dup2(pipefd[1], STDERR_FILENO);
      ::close(pipefd[1]);
      ::unsetenv("DISPLAY");
      ::unsetenv("WAYLAND_DISPLAY");
      ::unsetenv("XDG_RUNTIME_DIR");
      ::setenv("QT_QPA_PLATFORM", "offscreen", 1);
      ::setenv("LLT_SYSFS_ROOT", env.sysfs.c_str(), 1);
      ::setenv("LLT_PROC_ROOT", env.procfs.c_str(), 1);
      ::execl(LLT_GUI_BIN, LLT_GUI_BIN, "--self-test", nullptr);
      ::_exit(127);
    }
    ::close(pipefd[1]);
    std::string gout;
    char buf[1024];
    while (true) {
      const ssize_t n = ::read(pipefd[0], buf, sizeof(buf));
      if (n <= 0) break;
      gout.append(buf, static_cast<std::size_t>(n));
    }
    ::close(pipefd[0]);
    int gst = 0;
    ::waitpid(gpid, &gst, 0);
    LLT_CHECK(WIFEXITED(gst) && WEXITSTATUS(gst) == 0);
    LLT_CHECK(gout.find("headless mode") != std::string::npos);
  }
#endif

  std::cout << "test_llt_cli passed\n";
  return 0;
}
