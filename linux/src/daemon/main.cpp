#include "llt/config.hpp"
#include "llt/ipc.hpp"
#include "llt/sysfs.hpp"
#include "llt/types.hpp"

#include <atomic>
#include <cerrno>
#include <charconv>
#include <chrono>
#include <csignal>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <format>
#include <iostream>
#include <optional>
#include <poll.h>
#include <string>
#include <string_view>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <unistd.h>

namespace fs = std::filesystem;

namespace {

std::atomic<bool> g_stop_requested{false};

void signal_handler(int /*sig*/) {
  g_stop_requested.store(true, std::memory_order_relaxed);
}

void apply_automation_profile(const llt::SysfsBackend& sysfs,
                              const llt::AutomationProfile& profile,
                              std::string_view label) {
  if (profile.power_mode.has_value()) {
    if (const auto res = sysfs.set_power_mode(*profile.power_mode); !res) {
      std::cerr << std::format("[automation:{}] power_mode skipped: {}\n", label, res.error())
                << std::flush;
    } else {
      std::cout << std::format("[automation:{}] power_mode={} applied\n",
                               label, llt::to_string(*profile.power_mode))
                << std::flush;
    }
  }
  if (profile.kbd_brightness.has_value()) {
    if (const auto res = sysfs.set_kbd_brightness(*profile.kbd_brightness); !res) {
      std::cerr << std::format("[automation:{}] kbd_brightness skipped: {}\n", label, res.error())
                << std::flush;
    } else {
      std::cout << std::format("[automation:{}] kbd_brightness={} applied\n",
                               label, *profile.kbd_brightness)
                << std::flush;
    }
  }
  if (profile.overdrive.has_value()) {
    if (const auto res = sysfs.set_hardware_switch(llt::HardwareSwitch::Overdrive, *profile.overdrive);
        !res) {
      std::cerr << std::format("[automation:{}] overdrive skipped: {}\n", label, res.error())
                << std::flush;
    } else {
      std::cout << std::format("[automation:{}] overdrive={} applied\n",
                               label, *profile.overdrive ? "on" : "off")
                << std::flush;
    }
  }
  if (profile.conservation_mode.has_value()) {
    if (const auto res = sysfs.set_conservation_mode(*profile.conservation_mode); !res) {
      std::cerr << std::format("[automation:{}] conservation_mode skipped: {}\n", label, res.error())
                << std::flush;
    } else {
      std::cout << std::format("[automation:{}] conservation_mode={} applied\n",
                               label, *profile.conservation_mode ? "on" : "off")
                << std::flush;
    }
  }
}

void handle_client(int client_fd, const llt::SysfsBackend& sysfs, llt::AutomationConfig& cfg,
                   int& last_ac, const llt::IpcAuthPolicy& auth_policy, bool automation_allowed) {
  std::optional<llt::IpcPeerCred> peer_cred;
  struct ucred uc{};
  socklen_t ulen = sizeof(uc);
  if (::getsockopt(client_fd, SOL_SOCKET, SO_PEERCRED, &uc, &ulen) == 0 && ulen == sizeof(uc)) {
    peer_cred = llt::IpcPeerCred{
        static_cast<std::uint32_t>(uc.pid),
        static_cast<std::uint32_t>(uc.uid),
        static_cast<std::uint32_t>(uc.gid),
    };
  }

  std::string line;
  char buf[1025];
  pollfd pfd{client_fd, POLLIN, 0};
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
  while (line.size() <= 1024 && line.find('\n') == std::string::npos) {
    const auto left = std::chrono::duration_cast<std::chrono::milliseconds>(
        deadline - std::chrono::steady_clock::now()).count();
    if (left <= 0 || ::poll(&pfd, 1, static_cast<int>(left)) <= 0 || !(pfd.revents & POLLIN))
      return;
    const auto n = ::recv(client_fd, buf, sizeof(buf), MSG_DONTWAIT);
    if (n <= 0) return;
    line.append(buf, static_cast<std::size_t>(n));
  }

  std::string response;
  const auto parsed = llt::parse_and_validate_ipc_request(line);
  if (!parsed) {
    response = std::format("{{\"ok\":false,\"error\":\"{}\"}}", llt::json_escape(parsed.error()));
  } else if (llt::is_ipc_mutation(parsed->kind) &&
             (!peer_cred.has_value() ||
              !llt::is_peer_authorized_for_mutation(*peer_cred, auth_policy))) {
    response = R"({"ok":false,"error":"permission denied: peer not authorized for hardware writes"})";
  } else if (parsed->kind == llt::IpcCommandKind::SetAutomation && !automation_allowed) {
    response = R"({"ok":false,"error":"daemon started with --no-automation"})";
  } else {
    response = llt::execute_ipc_command(*parsed, sysfs);
    if (parsed->kind == llt::IpcCommandKind::SetAutomation && response == R"({"ok":true})") {
      cfg = parsed->automation;
      last_ac = -1;
    }
    if (parsed->kind == llt::IpcCommandKind::ReloadConfig) {
      cfg = llt::load_automation_config();
      last_ac = -1;
    }
  }
  response.push_back('\n');

  std::size_t sent = 0;
  while (sent < response.size()) {
    const ssize_t n = ::send(client_fd, response.data() + sent, response.size() - sent, MSG_NOSIGNAL);
    if (n <= 0) {
      break;
    }
    sent += static_cast<std::size_t>(n);
  }
}

int run_self_test() {
  const auto bad1 = llt::parse_and_validate_ipc_request("SET_MODE ../../etc/passwd");
  const auto bad2 = llt::parse_and_validate_ipc_request("SET_SWITCH fn-lock on;id");
  const auto bad3 = llt::parse_and_validate_ipc_request("SET_POWER_LIMIT unknown_attr 90");
  const auto bad4 = llt::parse_and_validate_ipc_request("SET_POWER_LIMIT ../ppt_pl1_spl 90");
  const auto good1 = llt::parse_and_validate_ipc_request("PING");
  const auto good2 = llt::parse_and_validate_ipc_request("SET_MODE max-power");
  const auto good3 = llt::parse_and_validate_ipc_request("SET_POWER_LIMIT ppt_pl1_spl 90");
  if (bad1.has_value() || bad2.has_value() || bad3.has_value() || bad4.has_value() ||
      !good1.has_value() || !good2.has_value() || !good3.has_value()) {
    std::cerr << "daemon self-test failed allowlist check\n";
    return 1;
  }
  std::cout << "legion-toolkitd self-test passed\n";
  return 0;
}

void print_usage() {
  std::cout << "Usage: legion-toolkitd [options]\n"
            << "  --socket <path>     Unix socket path (default /run/lenovo-legion-toolkit.sock)\n"
            << "  --no-automation     Disable AC plug/unplug automation loop\n"
            << "  --auth-uid <uid>    Override authorized daemon UID for SO_PEERCRED checks\n"
            << "  --no-group-auth     Require exact UID match (disallow group authorization)\n"
            << "  --foreground        Run in foreground (default)\n"
            << "  --self-test         Validate IPC security allowlist and exit\n"
            << "  --version           Print version\n"
            << "  --help              Show this help\n";
}

}  // namespace

int main(int argc, char* argv[]) {
  fs::path socket_path = llt::default_socket_path();
  bool automation_allowed = true;
  llt::IpcAuthPolicy auth_policy{static_cast<std::uint32_t>(::geteuid()), true};

  for (int i = 1; i < argc; ++i) {
    const std::string_view arg(argv[i]);
    if (arg == "--version") {
      std::cout << "legion-toolkitd " << LLT_VERSION << " (C++26)\n";
      return 0;
    }
    if (arg == "--help" || arg == "-h") {
      print_usage();
      return 0;
    }
    if (arg == "--self-test") {
      return run_self_test();
    }
    if (arg == "--no-automation") {
      automation_allowed = false;
      continue;
    }
    if (arg == "--no-group-auth") {
      auth_policy.allow_group_members = false;
      continue;
    }
    if (arg == "--auth-uid" && i + 1 < argc) {
      const std::string_view uid_sv(argv[++i]);
      std::uint32_t uid_val = 0;
      const auto [ptr, ec] = std::from_chars(uid_sv.data(), uid_sv.data() + uid_sv.size(), uid_val);
      if (ec != std::errc{} || ptr != uid_sv.data() + uid_sv.size()) {
        std::cerr << "Invalid --auth-uid value: " << uid_sv << "\n";
        return 2;
      }
      auth_policy.daemon_uid = uid_val;
      continue;
    }
    if (arg == "--foreground") {
      continue;
    }
    if (arg == "--socket" && i + 1 < argc) {
      socket_path = fs::path(argv[++i]);
      continue;
    }
    std::cerr << "Unknown option: " << arg << "\n";
    return 2;
  }

  const std::string sock_str = socket_path.string();
  if (sock_str.size() >= sizeof(sockaddr_un::sun_path)) {
    std::cerr << "Socket path exceeds sun_path limit: " << sock_str << "\n";
    return 1;
  }

  std::signal(SIGINT, signal_handler);
  std::signal(SIGTERM, signal_handler);
  std::signal(SIGPIPE, SIG_IGN);

  std::error_code ec;
  if (socket_path.has_parent_path()) {
    fs::create_directories(socket_path.parent_path(), ec);
  }
  ::unlink(sock_str.c_str());

  const int listen_fd = ::socket(AF_UNIX, SOCK_STREAM, 0);
  if (listen_fd < 0) {
    std::cerr << "socket() failed: " << std::strerror(errno) << "\n";
    return 1;
  }

  sockaddr_un addr{};
  addr.sun_family = AF_UNIX;
  std::memcpy(addr.sun_path, sock_str.data(), sock_str.size());

  if (::bind(listen_fd, reinterpret_cast<const sockaddr*>(&addr), sizeof(addr)) != 0) {
    std::cerr << "bind(" << sock_str << ") failed: " << std::strerror(errno) << "\n";
    ::close(listen_fd);
    return 1;
  }

  ::chmod(sock_str.c_str(), 0666);

  if (::listen(listen_fd, 16) != 0) {
    std::cerr << "listen() failed: " << std::strerror(errno) << "\n";
    ::close(listen_fd);
    ::unlink(sock_str.c_str());
    return 1;
  }

  const llt::SysfsBackend sysfs;
  llt::AutomationConfig cfg = llt::load_automation_config();
  int last_ac = -1;
  auto last_auto_check = std::chrono::steady_clock::now();

  if (automation_allowed && cfg.enabled) {
    if (const auto init_ac = sysfs.read_ac_online()) {
      last_ac = *init_ac ? 1 : 0;
      apply_automation_profile(sysfs, *init_ac ? cfg.on_ac : cfg.on_battery,
                               *init_ac ? "on_ac" : "on_battery");
    }
  }

  while (!g_stop_requested.load(std::memory_order_relaxed)) {
    pollfd pfd{listen_fd, POLLIN, 0};
    const int wait_ms = automation_allowed && cfg.enabled && cfg.poll_interval_ms < 500
                            ? cfg.poll_interval_ms : 500;
    const int pr = ::poll(&pfd, 1, wait_ms);
    if (pr > 0 && (pfd.revents & POLLIN)) {
      const int client_fd = ::accept(listen_fd, nullptr, nullptr);
      if (client_fd >= 0) {
        handle_client(client_fd, sysfs, cfg, last_ac, auth_policy, automation_allowed);
        ::close(client_fd);
      }
    } else if (pr < 0 && errno != EINTR) {
      break;
    }

    if (automation_allowed && cfg.enabled) {
      const auto now = std::chrono::steady_clock::now();
      const auto elapsed_ms =
          std::chrono::duration_cast<std::chrono::milliseconds>(now - last_auto_check).count();
      if (last_ac == -1 || elapsed_ms >= cfg.poll_interval_ms) {
        last_auto_check = now;
        if (const auto cur_ac = sysfs.read_ac_online()) {
          const int cur_state = *cur_ac ? 1 : 0;
          if (last_ac != cur_state) {
            last_ac = cur_state;
            apply_automation_profile(sysfs, *cur_ac ? cfg.on_ac : cfg.on_battery,
                                     *cur_ac ? "on_ac" : "on_battery");
          }
        }
      }
    }
  }

  ::close(listen_fd);
  ::unlink(sock_str.c_str());
  return 0;
}
