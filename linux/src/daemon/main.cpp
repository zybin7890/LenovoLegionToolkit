#include "llt/config.hpp"
#include "llt/ipc.hpp"
#include "llt/sysfs.hpp"
#include "llt/types.hpp"

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <charconv>
#include <chrono>
#include <condition_variable>
#include <csignal>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <dirent.h>
#include <fcntl.h>
#include <filesystem>
#include <format>
#include <fstream>
#include <iostream>
#include <linux/input.h>
#include <linux/uinput.h>
#include <map>
#include <mutex>
#include <optional>
#include <poll.h>
#include <set>
#include <string>
#include <string_view>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <thread>
#include <unistd.h>
#include <vector>

namespace fs = std::filesystem;

namespace {

constexpr std::size_t kMaxDaemonIpcLine = 16384;
constexpr std::size_t kMaxScriptSessions = 32;
constexpr std::size_t kMaxMacroEvents = 512;
constexpr int kSmartFnHoldMs = 180;
constexpr int kSmartFnSettleMs = 150;
constexpr int kSmartFnTapMaxMs = 300;
constexpr int kMacroRecordMaxSec = 60;
constexpr std::uint16_t kUinputVendorId = 0x17ef;
constexpr std::uint16_t kUinputProductId = 0x61a0;
constexpr std::string_view kUinputDeviceName = "Lenovo Legion Toolkit Virtual Input";
constexpr std::string_view kSimulatedSelfTag = "event_llt_self";

std::atomic<bool> g_stop_requested{false};

void signal_handler(int /*sig*/) {
  g_stop_requested.store(true, std::memory_order_relaxed);
}

bool env_nonempty(const char* name) {
  const char* v = std::getenv(name);
  return v != nullptr && *v != '\0';
}

std::string input_dir_path() {
  if (const char* v = std::getenv("LLT_INPUT_DIR"); v != nullptr && *v != '\0') {
    return std::string(v);
  }
  return "/dev/input";
}

std::string uinput_device_path() {
  if (const char* v = std::getenv("LLT_UINPUT_PATH"); v != nullptr && *v != '\0') {
    return std::string(v);
  }
  return "/dev/uinput";
}

bool is_self_virtual_evdev_fd(int fd, std::string_view name, bool simulated_env) {
  if (simulated_env && name.find(kSimulatedSelfTag) != std::string_view::npos) {
    return true;
  }
  char dev_name[256]{};
  if (::ioctl(fd, EVIOCGNAME(sizeof(dev_name) - 1), dev_name) >= 0) {
    if (std::string_view(dev_name) == kUinputDeviceName) {
      return true;
    }
  }
  struct input_id id{};
  if (::ioctl(fd, EVIOCGID, &id) == 0) {
    if (id.bustype == BUS_VIRTUAL) {
      return true;
    }
    if (id.vendor == kUinputVendorId && id.product == kUinputProductId) {
      return true;
    }
  }
  return false;
}

std::string sessions_dir_path() {
  if (const char* v = std::getenv("LLT_SESSIONS_DIR"); v != nullptr && *v != '\0') {
    return std::string(v);
  }
  return "/run/systemd/sessions";
}

bool is_session_locked() {
  if (const char* env_lock = std::getenv("LLT_LOCK_STATE_FILE");
      env_lock != nullptr && *env_lock != '\0') {
    std::ifstream ifs(env_lock);
    if (!ifs.is_open()) return false;
    std::string state;
    ifs >> state;
    return state == "1" || state == "true" || state == "yes" || state == "locked";
  }

  // Real system check: inspect systemd-logind session state files under /run/systemd/sessions
  // (LockedHint=yes is avoided if unavailable; also check active session directories).
  const std::string sessions_dir = sessions_dir_path();
  DIR* dir = ::opendir(sessions_dir.c_str());
  if (!dir) return false;
  bool locked = false;
  while (dirent* ent = ::readdir(dir)) {
    const std::string_view name(ent->d_name);
    if (name.empty() || name[0] == '.' || name.ends_with(".ref")) continue;
    std::ifstream ifs(sessions_dir + "/" + std::string(name));
    if (!ifs.is_open()) continue;
    std::string line;
    bool active = false;
    bool session_locked = false;
    while (std::getline(ifs, line)) {
      if (line == "STATE=active") active = true;
      if (line == "LOCKED=yes" || line == "LOCKED=1") session_locked = true;
    }
    if (active && session_locked) {
      locked = true;
      break;
    }
  }
  ::closedir(dir);
  return locked;
}

bool is_peer_active_local_seat(std::uint32_t peer_uid,
                               const llt::IpcAuthPolicy& auth_policy,
                               bool auth_uid_overridden) {
  if (peer_uid == 0) {
    return true;
  }
  if (auth_uid_overridden && peer_uid == auth_policy.daemon_uid) {
    return true;
  }

  const bool explicit_sessions_dir = env_nonempty("LLT_SESSIONS_DIR");
  const std::string sessions_dir = sessions_dir_path();
  DIR* dir = ::opendir(sessions_dir.c_str());
  if (!dir) {
    // Fall back gracefully only when /run/systemd/sessions does not exist and LLT_SESSIONS_DIR is unset.
    return !explicit_sessions_dir;
  }

  const std::string uid_line = "UID=" + std::to_string(peer_uid);
  bool found_active_local = false;
  while (dirent* ent = ::readdir(dir)) {
    const std::string_view name(ent->d_name);
    if (name.empty() || name[0] == '.' || name.ends_with(".ref")) continue;
    std::ifstream ifs(sessions_dir + "/" + std::string(name));
    if (!ifs.is_open()) continue;
    std::string line;
    bool uid_match = false;
    bool active = false;
    bool remote = false;
    while (std::getline(ifs, line)) {
      if (!line.empty() && line.back() == '\r') line.pop_back();
      if (line == uid_line) uid_match = true;
      if (line == "STATE=active" || line == "ACTIVE=1") active = true;
      if (line == "REMOTE=1" || line == "REMOTE=yes") remote = true;
    }
    if (uid_match && active && !remote) {
      found_active_local = true;
      break;
    }
  }
  ::closedir(dir);
  return found_active_local;
}

bool requires_active_local_seat(llt::IpcCommandKind kind) noexcept {
  switch (kind) {
    case llt::IpcCommandKind::MacroRecordStart:
    case llt::IpcCommandKind::MacroRecordPoll:
    case llt::IpcCommandKind::MacroRecordStop:
    case llt::IpcCommandKind::MacroPlay:
    case llt::IpcCommandKind::MacroStop:
    case llt::IpcCommandKind::SetSmartFn:
    case llt::IpcCommandKind::ScriptEval:
    case llt::IpcCommandKind::ScriptReset:
    case llt::IpcCommandKind::ScriptVars:
      return true;
    default:
      return false;
  }
}

bool test_bit(const unsigned char* bits, int bit) noexcept {
  return (bits[bit / 8] & (1U << (bit % 8))) != 0;
}

struct OpenedEvdev {
  int fd{-1};
  std::string path;
  bool has_kbd{false};
  bool has_mouse{false};
  bool simulated{false};
};

struct EvdevScanResult {
  std::vector<OpenedEvdev> devices;
  std::string error;
};

EvdevScanResult scan_evdev_devices(int wanted_mask, bool open_fds) {
  // wanted_mask: bit 0 = keyboard, bit 1 = mouse/pointer
  EvdevScanResult out;
  const std::string dir_str = input_dir_path();
  const bool simulated_env = env_nonempty("LLT_INPUT_DIR");

  DIR* dir = ::opendir(dir_str.c_str());
  if (!dir) {
    out.error = std::format("cannot open {}: {}", dir_str, std::strerror(errno));
    return out;
  }

  std::vector<std::string> names;
  while (dirent* ent = ::readdir(dir)) {
    const std::string_view name(ent->d_name);
    if (name.starts_with("event")) {
      names.emplace_back(name);
    }
  }
  ::closedir(dir);
  std::ranges::sort(names);

  bool saw_permission_denied = false;
  for (const auto& name : names) {
    const std::string full = dir_str + "/" + name;
    const int fd = ::open(full.c_str(), O_RDONLY | O_NONBLOCK | O_CLOEXEC);
    if (fd < 0) {
      if (errno == EACCES || errno == EPERM) {
        saw_permission_denied = true;
      }
      continue;
    }

    struct stat st{};
    if (::fstat(fd, &st) != 0) {
      ::close(fd);
      continue;
    }
    const bool is_chr = S_ISCHR(st.st_mode);
    if (!is_chr && !(simulated_env && (S_ISREG(st.st_mode) || S_ISFIFO(st.st_mode)))) {
      ::close(fd);
      continue;
    }

    // P0 anti-loop guard: never capture or watch LLT's own uinput virtual device.
    if (is_self_virtual_evdev_fd(fd, name, simulated_env)) {
      ::close(fd);
      continue;
    }

    bool has_kbd = false;
    bool has_mouse = false;
    bool is_sim = !is_chr;

    if (is_chr) {
      unsigned char ev_bits[(EV_MAX / 8) + 1]{};
      if (::ioctl(fd, EVIOCGBIT(0, sizeof(ev_bits)), ev_bits) >= 0) {
        if (test_bit(ev_bits, EV_KEY)) {
          unsigned char key_bits[(KEY_MAX / 8) + 1]{};
          if (::ioctl(fd, EVIOCGBIT(EV_KEY, sizeof(key_bits)), key_bits) >= 0) {
            has_kbd = test_bit(key_bits, KEY_A) || test_bit(key_bits, KEY_SPACE) ||
                      test_bit(key_bits, KEY_ENTER) || test_bit(key_bits, KEY_LEFTALT) ||
                      test_bit(key_bits, KEY_LEFTCTRL);
            has_mouse = test_bit(key_bits, BTN_LEFT);
          }
        }
        if (test_bit(ev_bits, EV_REL)) {
          unsigned char rel_bits[(REL_MAX / 8) + 1]{};
          if (::ioctl(fd, EVIOCGBIT(EV_REL, sizeof(rel_bits)), rel_bits) >= 0) {
            has_mouse = has_mouse || test_bit(rel_bits, REL_X) || test_bit(rel_bits, REL_Y) ||
                        test_bit(rel_bits, REL_WHEEL);
          }
        }
      } else if (simulated_env && errno == ENOTTY) {
        has_kbd = true;
        has_mouse = true;
        is_sim = true;
      }
    } else {
      has_kbd = true;
      has_mouse = true;
    }

    const bool matches =
        ((wanted_mask & 1) != 0 && has_kbd) || ((wanted_mask & 2) != 0 && has_mouse);
    if (!matches) {
      ::close(fd);
      continue;
    }

    if (open_fds) {
      out.devices.push_back(OpenedEvdev{fd, full, has_kbd, has_mouse, is_sim});
    } else {
      ::close(fd);
      out.devices.push_back(OpenedEvdev{-1, full, has_kbd, has_mouse, is_sim});
    }
  }

  if (out.devices.empty()) {
    if (saw_permission_denied) {
      out.error = std::format("permission denied accessing {}/event* (add user/service to input group)", dir_str);
    } else if (names.empty()) {
      out.error = std::format("no event* input devices found in {}", dir_str);
    } else {
      out.error = std::format("no matching keyboard/mouse evdev nodes in {}", dir_str);
    }
  }
  return out;
}

struct UinputProbe {
  bool available{false};
  std::string error;
};

UinputProbe probe_uinput() {
  const std::string path = uinput_device_path();
  const bool simulated_env = env_nonempty("LLT_UINPUT_PATH");
  const int fd = ::open(path.c_str(), O_WRONLY | O_NONBLOCK | O_CLOEXEC);
  if (fd < 0) {
    return UinputProbe{false, std::format("cannot open {}: {}", path, std::strerror(errno))};
  }
  struct stat st{};
  if (::fstat(fd, &st) != 0) {
    const int err = errno;
    ::close(fd);
    return UinputProbe{false, std::format("fstat({}) failed: {}", path, std::strerror(err))};
  }
  ::close(fd);
  if (!S_ISCHR(st.st_mode) && !(simulated_env && (S_ISREG(st.st_mode) || S_ISFIFO(st.st_mode)))) {
    return UinputProbe{false, std::format("{} is not a character device", path)};
  }
  return UinputProbe{true, ""};
}

class UinputInjector {
 public:
  ~UinputInjector() { close_device(); }

  std::expected<void, std::string> open_device() {
    close_device();
    const std::string path = uinput_device_path();
    const bool simulated_env = env_nonempty("LLT_UINPUT_PATH");
    fd_ = ::open(path.c_str(), O_WRONLY | O_NONBLOCK | O_CLOEXEC);
    if (fd_ < 0) {
      return std::unexpected(std::format("cannot open {}: {}", path, std::strerror(errno)));
    }
    struct stat st{};
    if (::fstat(fd_, &st) != 0) {
      const std::string err = std::strerror(errno);
      ::close(fd_);
      fd_ = -1;
      return std::unexpected(std::format("fstat({}) failed: {}", path, err));
    }
    const bool is_chr = S_ISCHR(st.st_mode);
    if (!is_chr && !(simulated_env && (S_ISREG(st.st_mode) || S_ISFIFO(st.st_mode)))) {
      ::close(fd_);
      fd_ = -1;
      return std::unexpected(std::format("{} is not a character device", path));
    }

    if (is_chr && ::ioctl(fd_, UI_SET_EVBIT, EV_KEY) == 0) {
      ::ioctl(fd_, UI_SET_EVBIT, EV_SYN);
      ::ioctl(fd_, UI_SET_EVBIT, EV_REL);
      for (int k = 1; k <= 255; ++k) {
        ::ioctl(fd_, UI_SET_KEYBIT, k);
      }
      for (int b = BTN_LEFT; b <= BTN_TASK; ++b) {
        ::ioctl(fd_, UI_SET_KEYBIT, b);
      }
      ::ioctl(fd_, UI_SET_RELBIT, REL_X);
      ::ioctl(fd_, UI_SET_RELBIT, REL_Y);
      ::ioctl(fd_, UI_SET_RELBIT, REL_WHEEL);
      ::ioctl(fd_, UI_SET_RELBIT, REL_HWHEEL);

      uinput_setup setup{};
      setup.id.bustype = BUS_VIRTUAL;
      setup.id.vendor = kUinputVendorId;
      setup.id.product = kUinputProductId;
      setup.id.version = 1;
      std::strncpy(setup.name, kUinputDeviceName.data(), UINPUT_MAX_NAME_SIZE - 1);
      if (::ioctl(fd_, UI_DEV_SETUP, &setup) != 0 || ::ioctl(fd_, UI_DEV_CREATE) != 0) {
        const std::string err = std::strerror(errno);
        ::close(fd_);
        fd_ = -1;
        return std::unexpected(std::format("failed to create uinput device: {}", err));
      }
      real_uinput_ = true;
      std::this_thread::sleep_for(std::chrono::milliseconds(80));
    } else if (!simulated_env) {
      const std::string err = std::strerror(errno);
      ::close(fd_);
      fd_ = -1;
      return std::unexpected(std::format("uinput ioctl failed: {}", err));
    } else {
      real_uinput_ = false;
    }
    return {};
  }

  bool emit(std::uint16_t type, std::uint16_t code, std::int32_t value) {
    if (fd_ < 0) return false;
    input_event ev{};
    ev.type = type;
    ev.code = code;
    ev.value = value;
    const auto* ptr = reinterpret_cast<const unsigned char*>(&ev);
    std::size_t written = 0;
    while (written < sizeof(ev)) {
      const ssize_t n = ::write(fd_, ptr + written, sizeof(ev) - written);
      if (n > 0) {
        written += static_cast<std::size_t>(n);
      } else if (n < 0 && errno == EINTR) {
        continue;
      } else {
        return false;
      }
    }
    return true;
  }

  bool emit_syn() { return emit(EV_SYN, SYN_REPORT, 0); }

  void close_device() {
    if (fd_ >= 0) {
      if (real_uinput_) {
        ::ioctl(fd_, UI_DEV_DESTROY);
      }
      ::close(fd_);
      fd_ = -1;
      real_uinput_ = false;
    }
  }

 private:
  int fd_{-1};
  bool real_uinput_{false};
};

class MacroManager {
 public:
  ~MacroManager() { stop_all(); }

  std::expected<int, std::string> start_record(int sources) {
    if (is_session_locked()) {
      return std::unexpected("session is locked: refusing to record input on lock screen");
    }
    stop_playback();
    close_record_fds();
    events_.clear();
    held_tokens_.clear();
    pending_dx_ = 0;
    pending_dy_ = 0;
    has_last_event_ = false;
    aborted_reason_.clear();
    sources_ = sources;

    auto scanned = scan_evdev_devices(sources, true);
    if (scanned.devices.empty()) {
      return std::unexpected(scanned.error);
    }
    fds_ = std::move(scanned.devices);
    recording_ = true;
    started_at_ = std::chrono::steady_clock::now();
    return static_cast<int>(fds_.size());
  }

  bool is_recording() const noexcept { return recording_; }
  bool is_playing() const noexcept { return playing_.load(std::memory_order_relaxed); }
  const std::string& aborted_reason() const noexcept { return aborted_reason_; }
  std::size_t recorded_count() const {
    return events_.size();
  }

  void enforce_lock_safety() {
    if (recording_ && is_session_locked()) {
      aborted_reason_ = "session locked: macro recording aborted for security";
      finalize_recording();
    }
  }

  void append_pollfds(std::vector<pollfd>& pfds, std::size_t& start_idx) const {
    start_idx = pfds.size();
    if (!recording_) return;
    for (const auto& d : fds_) {
      pfds.push_back(pollfd{d.fd, POLLIN, 0});
    }
  }

  void process_pollfds(const std::vector<pollfd>& pfds, std::size_t start_idx) {
    if (!recording_) return;
    enforce_lock_safety();
    if (!recording_) return;
    const auto now = std::chrono::steady_clock::now();
    if (std::chrono::duration_cast<std::chrono::seconds>(now - started_at_).count() >=
        kMacroRecordMaxSec) {
      finalize_recording();
      return;
    }

    bool any_closed = false;
    for (std::size_t i = 0; i < fds_.size() && start_idx + i < pfds.size(); ++i) {
      const short rev = pfds[start_idx + i].revents;
      if ((rev & (POLLIN | POLLHUP | POLLERR | POLLNVAL)) == 0) continue;

      if ((rev & (POLLERR | POLLNVAL)) != 0) {
        release_fd(fds_[i]);
        any_closed = true;
        continue;
      }

      input_event buf[32]{};
      while (recording_) {
        const ssize_t n = ::read(fds_[i].fd, buf, sizeof(buf));
        if (n == 0) {
          release_fd(fds_[i]);
          any_closed = true;
          break;
        }
        if (n < 0) {
          if (errno == EAGAIN || errno == EWOULDBLOCK) break;
          if (errno == EINTR) continue;
          // ENODEV / EIO / other hot-unplug error: release safely and drop device.
          if (errno == ENODEV) {
            aborted_reason_ = "input device disconnected (ENODEV)";
          }
          release_fd(fds_[i]);
          any_closed = true;
          break;
        }
        const std::size_t count = static_cast<std::size_t>(n) / sizeof(input_event);
        for (std::size_t k = 0; k < count && recording_; ++k) {
          handle_input_event(buf[k]);
        }
      }
    }
    if (any_closed) {
      std::erase_if(fds_, [](const OpenedEvdev& d) { return d.fd < 0; });
    }
    if (recording_ && fds_.empty()) {
      // Wait for caller to call MACRO_RECORD_STOP so captured events remain readable.
      flush_pending_motion();
      balance_held_events();
      recording_ = false;
    }
  }

  std::vector<llt::MacroEvent> stop_record() {
    finalize_recording();
    return events_;
  }

  std::vector<llt::MacroEvent> poll_events() const {
    return events_;
  }

  std::expected<void, std::string> start_play(std::vector<llt::MacroEvent> events,
                                              int repeat, bool ignore_delay,
                                              bool interrupt_on_other_key = false) {
    stop_playback();
    if (recording_) {
      finalize_recording();
    }
    if (events.empty()) {
      return std::unexpected("macro event list is empty");
    }
    const auto probe = probe_uinput();
    if (!probe.available) {
      return std::unexpected(probe.error);
    }

    stop_play_.store(false, std::memory_order_relaxed);
    playing_.store(true, std::memory_order_relaxed);
    play_error_.clear();

    play_thread_ = std::thread([this, evs = std::move(events), repeat, ignore_delay, interrupt_on_other_key] {
      UinputInjector inj;
      if (auto ok = inj.open_device(); !ok) {
        {
          std::lock_guard lock(play_mu_);
          play_error_ = ok.error();
        }
        playing_.store(false, std::memory_order_relaxed);
        return;
      }

      // Optional global interrupt-on-other-key watcher (matches official LLT MacroSequence.InterruptOnOtherKey)
      std::vector<OpenedEvdev> watch_fds;
      std::set<int> macro_keys;
      if (interrupt_on_other_key) {
        for (const auto& ev : evs) {
          if (ev.kind == llt::MacroStepKind::Keyboard) {
            macro_keys.insert(ev.code);
          }
        }
        auto scanned = scan_evdev_devices(1, true);
        watch_fds = std::move(scanned.devices);
      }

      auto check_interrupted = [&]() {
        for (auto& d : watch_fds) {
          if (d.fd < 0) continue;
          input_event buf[16]{};
          while (true) {
            const ssize_t n = ::read(d.fd, buf, sizeof(buf));
            if (n <= 0) {
              if (n == 0) {
                ::close(d.fd);
                d.fd = -1;
              }
              break;
            }
            const std::size_t cnt = static_cast<std::size_t>(n) / sizeof(input_event);
            for (std::size_t k = 0; k < cnt; ++k) {
              if (buf[k].type == EV_KEY && buf[k].value == 1 &&
                  !macro_keys.contains(static_cast<int>(buf[k].code))) {
                return true;
              }
            }
          }
        }
        return false;
      };

      std::set<int> held;
      for (int r = 0; r < repeat && !stop_play_.load(std::memory_order_relaxed); ++r) {
        for (const auto& ev : evs) {
          if (stop_play_.load(std::memory_order_relaxed)) break;
          if (interrupt_on_other_key && check_interrupted()) {
            stop_play_.store(true, std::memory_order_relaxed);
            break;
          }
          if (!ignore_delay && ev.delay_ms > 0) {
            std::unique_lock lock(play_mu_);
            play_cv_.wait_for(lock, std::chrono::milliseconds(ev.delay_ms), [this] {
              return stop_play_.load(std::memory_order_relaxed);
            });
            if (stop_play_.load(std::memory_order_relaxed)) break;
          }
          if (interrupt_on_other_key && check_interrupted()) {
            stop_play_.store(true, std::memory_order_relaxed);
            break;
          }
          if (ev.kind == llt::MacroStepKind::Keyboard || ev.kind == llt::MacroStepKind::Button) {
            const int token = (ev.kind == llt::MacroStepKind::Button) ? -ev.code : ev.code;
            if (ev.down) held.insert(token);
            else held.erase(token);
            inj.emit(EV_KEY, static_cast<std::uint16_t>(ev.code), ev.down ? 1 : 0);
            inj.emit_syn();
          } else if (ev.kind == llt::MacroStepKind::Wheel) {
            if (ev.x != 0) inj.emit(EV_REL, REL_HWHEEL, ev.x);
            if (ev.y != 0) inj.emit(EV_REL, REL_WHEEL, ev.y);
            inj.emit_syn();
          } else if (ev.kind == llt::MacroStepKind::Motion) {
            if (ev.x != 0) inj.emit(EV_REL, REL_X, ev.x);
            if (ev.y != 0) inj.emit(EV_REL, REL_Y, ev.y);
            inj.emit_syn();
          }
        }
      }

      for (auto& d : watch_fds) {
        if (d.fd >= 0) ::close(d.fd);
      }

      // Always release any held keys/buttons to prevent stuck modifiers/keys.
      for (int token : held) {
        const std::uint16_t code = static_cast<std::uint16_t>(std::abs(token));
        inj.emit(EV_KEY, code, 0);
      }
      if (!held.empty()) {
        inj.emit_syn();
      }
      inj.close_device();
      playing_.store(false, std::memory_order_relaxed);
    });

    return {};
  }

  void stop_playback() {
    {
      std::lock_guard lock(play_mu_);
      stop_play_.store(true, std::memory_order_relaxed);
    }
    play_cv_.notify_all();
    if (play_thread_.joinable()) {
      play_thread_.join();
    }
    playing_.store(false, std::memory_order_relaxed);
  }

  void stop_all() {
    stop_playback();
    finalize_recording();
  }

 private:
  bool recording_{false};
  int sources_{1};
  std::vector<OpenedEvdev> fds_;
  std::vector<llt::MacroEvent> events_;
  std::set<int> held_tokens_;
  int pending_dx_{0};
  int pending_dy_{0};
  bool has_last_event_{false};
  std::chrono::steady_clock::time_point last_event_ts_{};
  std::chrono::steady_clock::time_point started_at_{};

  std::atomic<bool> playing_{false};
  std::atomic<bool> stop_play_{false};
  std::mutex play_mu_;
  std::condition_variable play_cv_;
  std::string play_error_;
  std::string aborted_reason_;
  std::thread play_thread_;

  static void release_fd(OpenedEvdev& d) {
    if (d.fd >= 0) {
      // Always ungrab defensively if any grab was held (harmless no-op when ungrabbed).
      if (!d.simulated) {
        (void)::ioctl(d.fd, EVIOCGRAB, 0);
      }
      ::close(d.fd);
      d.fd = -1;
    }
  }

  int next_delay_ms() {
    const auto now = std::chrono::steady_clock::now();
    int delay = 0;
    if (has_last_event_) {
      delay = static_cast<int>(std::clamp<std::int64_t>(
          std::chrono::duration_cast<std::chrono::milliseconds>(now - last_event_ts_).count(),
          0, 60000));
    }
    has_last_event_ = true;
    last_event_ts_ = now;
    return delay;
  }

  void flush_pending_motion() {
    if (pending_dx_ == 0 && pending_dy_ == 0) return;
    if (events_.size() >= kMaxMacroEvents) {
      pending_dx_ = 0;
      pending_dy_ = 0;
      return;
    }
    llt::MacroEvent ev;
    ev.kind = llt::MacroStepKind::Motion;
    ev.x = std::clamp(pending_dx_, -65535, 65535);
    ev.y = std::clamp(pending_dy_, -65535, 65535);
    ev.delay_ms = next_delay_ms();
    events_.push_back(ev);
    pending_dx_ = 0;
    pending_dy_ = 0;
  }

  void balance_held_events() {
    for (int token : held_tokens_) {
      if (events_.size() >= kMaxMacroEvents) break;
      llt::MacroEvent rel;
      rel.kind = (token < 0) ? llt::MacroStepKind::Button : llt::MacroStepKind::Keyboard;
      rel.code = std::abs(token);
      rel.down = false;
      rel.delay_ms = 0;
      events_.push_back(rel);
    }
    held_tokens_.clear();
  }

  void close_record_fds() {
    for (auto& d : fds_) {
      release_fd(d);
    }
    fds_.clear();
  }

  void finalize_recording() {
    flush_pending_motion();
    balance_held_events();
    close_record_fds();
    recording_ = false;
  }

  void handle_input_event(const input_event& ev) {
    if (events_.size() >= kMaxMacroEvents) {
      finalize_recording();
      return;
    }
    if (ev.type == EV_SYN && ev.code == SYN_REPORT) {
      flush_pending_motion();
      return;
    }
    if (ev.type == EV_KEY) {
      if (ev.value == 2) return;  // ignore auto-repeat
      const bool down = (ev.value != 0);
      if (ev.code >= 272 && ev.code <= 276) {
        if ((sources_ & 2) == 0) return;
        flush_pending_motion();
        const int token = -static_cast<int>(ev.code);
        if (held_tokens_.contains(token) == down) return;
        if (down) held_tokens_.insert(token);
        else held_tokens_.erase(token);
        events_.push_back(llt::MacroEvent{llt::MacroStepKind::Button, ev.code, down, 0, 0, next_delay_ms()});
      } else if (ev.code >= 1 && ev.code <= 767) {
        if ((sources_ & 1) == 0) return;
        flush_pending_motion();
        const int token = static_cast<int>(ev.code);
        if (held_tokens_.contains(token) == down) return;
        if (down) held_tokens_.insert(token);
        else held_tokens_.erase(token);
        events_.push_back(llt::MacroEvent{llt::MacroStepKind::Keyboard, ev.code, down, 0, 0, next_delay_ms()});
      }
      return;
    }
    if (ev.type == EV_REL && (sources_ & 2) != 0) {
      if (ev.code == REL_X) {
        pending_dx_ += ev.value;
      } else if (ev.code == REL_Y) {
        pending_dy_ += ev.value;
      } else if (ev.code == REL_WHEEL && ev.value != 0) {
        flush_pending_motion();
        events_.push_back(llt::MacroEvent{llt::MacroStepKind::Wheel, 0, false, 0,
                                          std::clamp(ev.value, -65535, 65535), next_delay_ms()});
      } else if (ev.code == REL_HWHEEL && ev.value != 0) {
        flush_pending_motion();
        events_.push_back(llt::MacroEvent{llt::MacroStepKind::Wheel, 0, false,
                                          std::clamp(ev.value, -65535, 65535), 0, next_delay_ms()});
      }
    }
  }
};

class SmartFnTracker {
 public:
  int mode() const noexcept { return mode_; }
  bool active() const noexcept { return owned_override_; }
  int device_count() const noexcept { return static_cast<int>(fds_.size()); }
  const std::string& last_error() const noexcept { return last_error_; }

  void set_mode(int next_mode, const llt::SysfsBackend& sysfs) {
    if (owned_override_) {
      (void)sysfs.set_hardware_switch(llt::HardwareSwitch::FnLock, true);
      owned_override_ = false;
    }
    pending_hold_ = false;
    held_mask_ = 0;
    alt_tap_candidate_ = false;
    alt_tap_other_key_ = false;
    close_fds();
    mode_ = next_mode;
    last_error_.clear();

    if (mode_ == 0) {
      return;
    }

    auto scanned = scan_evdev_devices(1, true);
    last_error_ = scanned.error;
    fds_ = std::move(scanned.devices);
  }

  void append_pollfds(std::vector<pollfd>& pfds, std::size_t& start_idx) const {
    start_idx = pfds.size();
    if (mode_ == 0) return;
    for (const auto& d : fds_) {
      pfds.push_back(pollfd{d.fd, POLLIN, 0});
    }
  }

  void process_pollfds(const std::vector<pollfd>& pfds, std::size_t start_idx,
                       const llt::SysfsBackend& sysfs) {
    if (mode_ == 0) return;
    bool any_closed = false;
    for (std::size_t i = 0; i < fds_.size() && start_idx + i < pfds.size(); ++i) {
      const short rev = pfds[start_idx + i].revents;
      if ((rev & (POLLIN | POLLHUP | POLLERR | POLLNVAL)) == 0) continue;

      if ((rev & (POLLERR | POLLNVAL)) != 0) {
        release_fd(fds_[i]);
        any_closed = true;
        continue;
      }

      input_event buf[32]{};
      while (true) {
        const ssize_t n = ::read(fds_[i].fd, buf, sizeof(buf));
        if (n == 0) {
          release_fd(fds_[i]);
          any_closed = true;
          break;
        }
        if (n < 0) {
          if (errno == EAGAIN || errno == EWOULDBLOCK) break;
          if (errno == EINTR) continue;
          if (errno == ENODEV) {
            last_error_ = "keyboard evdev disconnected (ENODEV)";
          }
          release_fd(fds_[i]);
          any_closed = true;
          break;
        }
        const std::size_t count = static_cast<std::size_t>(n) / sizeof(input_event);
        for (std::size_t k = 0; k < count; ++k) {
          handle_key_event(buf[k], sysfs);
        }
      }
    }
    if (any_closed) {
      std::erase_if(fds_, [](const OpenedEvdev& d) { return d.fd < 0; });
      // Balance held modifiers & restore Fn Lock when all keyboards disconnect (ENODEV/hot-unplug).
      if (fds_.empty()) {
        reset_modifier_state(sysfs);
      }
    }
  }

  void tick(const llt::SysfsBackend& sysfs) {
    if ((mode_ == 1 || mode_ == 2) && pending_hold_ && !owned_override_) {
      const auto now = std::chrono::steady_clock::now();
      const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
                               now - press_time_)
                               .count();
      const auto settled = std::chrono::duration_cast<std::chrono::milliseconds>(
                               now - last_ec_write_)
                               .count();
      if (elapsed >= kSmartFnHoldMs && settled >= kSmartFnSettleMs) {
        pending_hold_ = false;
        const auto cur = sysfs.read_switches().fn_lock;
        if (cur == true) {
          if (sysfs.set_hardware_switch(llt::HardwareSwitch::FnLock, false)) {
            owned_override_ = true;
            last_ec_write_ = now;
          }
        }
      }
    }
  }

  int next_timeout_ms() const {
    if ((mode_ == 1 || mode_ == 2) && pending_hold_ && !owned_override_) {
      const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
                               std::chrono::steady_clock::now() - press_time_)
                               .count();
      const auto remain = kSmartFnHoldMs - elapsed;
      return static_cast<int>(std::clamp<std::int64_t>(remain, 5, 500));
    }
    return 500;
  }

  void restore_on_shutdown(const llt::SysfsBackend& sysfs) {
    reset_modifier_state(sysfs);
    close_fds();
  }

 private:
  int mode_{0};
  std::vector<OpenedEvdev> fds_;
  std::string last_error_;
  std::uint32_t held_mask_{0};
  bool pending_hold_{false};
  bool owned_override_{false};
  bool alt_tap_candidate_{false};
  bool alt_tap_other_key_{false};
  std::chrono::steady_clock::time_point press_time_{};
  std::chrono::steady_clock::time_point last_ec_write_{std::chrono::steady_clock::now() - std::chrono::seconds(1)};

  static void release_fd(OpenedEvdev& d) {
    if (d.fd >= 0) {
      if (!d.simulated) {
        (void)::ioctl(d.fd, EVIOCGRAB, 0);
      }
      ::close(d.fd);
      d.fd = -1;
    }
  }

  void reset_modifier_state(const llt::SysfsBackend& sysfs) {
    held_mask_ = 0;
    pending_hold_ = false;
    alt_tap_candidate_ = false;
    alt_tap_other_key_ = false;
    if (owned_override_) {
      (void)sysfs.set_hardware_switch(llt::HardwareSwitch::FnLock, true);
      owned_override_ = false;
      last_ec_write_ = std::chrono::steady_clock::now();
    }
  }

  void close_fds() {
    for (auto& d : fds_) {
      release_fd(d);
    }
    fds_.clear();
  }

  static std::uint32_t mod_bit(std::uint16_t code) noexcept {
    switch (code) {
      case KEY_LEFTALT: return 1u << 0;
      case KEY_RIGHTALT: return 1u << 1;
      case KEY_LEFTCTRL: return 1u << 2;
      case KEY_RIGHTCTRL: return 1u << 3;
      case KEY_LEFTSHIFT: return 1u << 4;
      case KEY_RIGHTSHIFT: return 1u << 5;
      default: return 0u;
    }
  }

  void handle_key_event(const input_event& ev, const llt::SysfsBackend& sysfs) {
    if (ev.type != EV_KEY || ev.value == 2) return;
    const bool down = (ev.value != 0);
    const std::uint32_t bit = mod_bit(ev.code);

    if (mode_ == 3) {
      const bool is_alt = (bit & 0x03u) != 0;
      if (is_alt && down) {
        alt_tap_candidate_ = true;
        alt_tap_other_key_ = false;
        press_time_ = std::chrono::steady_clock::now();
      } else if (!is_alt && down && alt_tap_candidate_) {
        alt_tap_other_key_ = true;
      } else if (is_alt && !down && alt_tap_candidate_) {
        const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
                                 std::chrono::steady_clock::now() - press_time_)
                                 .count();
        const bool should_toggle = !alt_tap_other_key_ && elapsed <= kSmartFnTapMaxMs;
        alt_tap_candidate_ = false;
        alt_tap_other_key_ = false;
        if (should_toggle) {
          const auto now = std::chrono::steady_clock::now();
          if (std::chrono::duration_cast<std::chrono::milliseconds>(now - last_ec_write_).count() >=
              kSmartFnSettleMs) {
            const auto cur = sysfs.read_switches().fn_lock;
            if (cur.has_value()) {
              (void)sysfs.set_hardware_switch(llt::HardwareSwitch::FnLock, !*cur);
              last_ec_write_ = now;
            }
          }
        }
      }
      return;
    }

    if (bit == 0) return;
    if (down) held_mask_ |= bit;
    else held_mask_ &= ~bit;

    const std::uint32_t wanted = (mode_ == 1) ? 0x03u : 0x3Fu;
    if ((held_mask_ & wanted) != 0) {
      if (!pending_hold_ && !owned_override_) {
        pending_hold_ = true;
        press_time_ = std::chrono::steady_clock::now();
      }
    } else {
      pending_hold_ = false;
      if (owned_override_) {
        if (sysfs.set_hardware_switch(llt::HardwareSwitch::FnLock, true)) {
          owned_override_ = false;
          last_ec_write_ = std::chrono::steady_clock::now();
        }
      }
    }
  }
};

struct DaemonState {
  MacroManager macro;
  SmartFnTracker smart_fn;
  std::map<std::pair<std::uint32_t, std::string>, llt::ScriptSession> sessions;
  std::vector<std::pair<std::uint32_t, std::string>> session_order;

  llt::ScriptSession& get_session(std::uint32_t uid, const std::string& id) {
    const auto key = std::make_pair(uid, id);
    if (auto it = sessions.find(key); it != sessions.end()) {
      return it->second;
    }
    if (sessions.size() >= kMaxScriptSessions && !session_order.empty()) {
      sessions.erase(session_order.front());
      session_order.erase(session_order.begin());
    }
    session_order.push_back(key);
    return sessions[key];
  }
};

std::string build_macro_status_json(const DaemonState& state) {
  const auto evdev_probe = scan_evdev_devices(3, false);
  const auto ui_probe = probe_uinput();
  return std::format(
      "{{\"ok\":true,\"evdev_available\":{},\"evdev_devices\":{},\"evdev_error\":\"{}\","
      "\"uinput_available\":{},\"uinput_error\":\"{}\","
      "\"recording\":{},\"playing\":{},\"recorded_count\":{},\"aborted_reason\":\"{}\","
      "\"session_locked\":{},\"smart_fn_mode\":{},\"smart_fn_active\":{}}}",
      !evdev_probe.devices.empty() ? "true" : "false",
      evdev_probe.devices.size(),
      llt::json_escape(evdev_probe.error),
      ui_probe.available ? "true" : "false",
      llt::json_escape(ui_probe.error),
      state.macro.is_recording() ? "true" : "false",
      state.macro.is_playing() ? "true" : "false",
      state.macro.recorded_count(),
      llt::json_escape(state.macro.aborted_reason()),
      is_session_locked() ? "true" : "false",
      state.smart_fn.mode(),
      state.smart_fn.active() ? "true" : "false");
}

std::string build_smart_fn_json(const SmartFnTracker& tracker) {
  const auto evdev_probe = scan_evdev_devices(1, false);
  return std::format(
      "{{\"ok\":true,\"smart_fn_mode\":{},\"active\":{},\"evdev_available\":{},\"evdev_devices\":{},\"evdev_error\":\"{}\"}}",
      tracker.mode(),
      tracker.active() ? "true" : "false",
      !evdev_probe.devices.empty() ? "true" : "false",
      evdev_probe.devices.size(),
      llt::json_escape(evdev_probe.error));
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
                   int& last_ac, const llt::IpcAuthPolicy& auth_policy, bool auth_uid_overridden,
                   bool automation_allowed, DaemonState& state) {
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
  const bool peer_authorized =
      peer_cred.has_value() && llt::is_peer_authorized_for_mutation(*peer_cred, auth_policy);
  const std::uint32_t peer_uid = peer_cred ? peer_cred->uid : 0xFFFFFFFFu;

  std::string line;
  char buf[4096];
  pollfd pfd{client_fd, POLLIN, 0};
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
  while (line.size() <= kMaxDaemonIpcLine && line.find('\n') == std::string::npos) {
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
  } else if (llt::is_ipc_mutation(parsed->kind) && !peer_authorized) {
    response = R"({"ok":false,"error":"permission denied: peer not authorized for hardware writes"})";
  } else if (requires_active_local_seat(parsed->kind) &&
             (!peer_authorized || !is_peer_active_local_seat(peer_uid, auth_policy, auth_uid_overridden))) {
    if (!peer_authorized) {
      response = R"({"ok":false,"error":"permission denied: peer not authorized for hardware writes"})";
    } else {
      response = R"({"ok":false,"error":"permission denied: active local session seat required"})";
    }
  } else if (parsed->kind == llt::IpcCommandKind::SetAutomation && !automation_allowed) {
    response = R"({"ok":false,"error":"daemon started with --no-automation"})";
  } else {
    switch (parsed->kind) {
      case llt::IpcCommandKind::ScriptEval: {
        auto& session = state.get_session(peer_uid, parsed->session_id);
        const auto res = llt::evaluate_script(session, parsed->script_code, sysfs, peer_authorized);
        if (res.reload_requested) {
          cfg = llt::load_automation_config();
          last_ac = -1;
        }
        response = llt::script_eval_result_to_json(parsed->session_id, res);
        break;
      }
      case llt::IpcCommandKind::ScriptReset: {
        auto& session = state.get_session(peer_uid, parsed->session_id);
        session.reset();
        response = std::format("{{\"ok\":true,\"session\":\"{}\",\"reset\":true,\"vars\":{{}}}}",
                               llt::json_escape(parsed->session_id));
        break;
      }
      case llt::IpcCommandKind::ScriptVars: {
        auto& session = state.get_session(peer_uid, parsed->session_id);
        response = std::format("{{\"ok\":true,\"session\":\"{}\",\"vars\":{}}}",
                               llt::json_escape(parsed->session_id), session.vars_json());
        break;
      }
      case llt::IpcCommandKind::MacroStatus: {
        response = build_macro_status_json(state);
        break;
      }
      case llt::IpcCommandKind::MacroRecordStart: {
        const auto res = state.macro.start_record(parsed->macro_sources);
        if (!res) {
          response = std::format("{{\"ok\":false,\"error\":\"{}\"}}", llt::json_escape(res.error()));
        } else {
          response = std::format("{{\"ok\":true,\"recording\":true,\"devices\":{}}}", *res);
        }
        break;
      }
      case llt::IpcCommandKind::MacroRecordPoll: {
        state.macro.enforce_lock_safety();
        const auto evs = state.macro.poll_events();
        response = std::format(
            "{{\"ok\":true,\"recording\":{},\"count\":{},\"aborted_reason\":\"{}\",\"events\":{}}}",
            state.macro.is_recording() ? "true" : "false",
            evs.size(),
            llt::json_escape(state.macro.aborted_reason()),
            llt::macro_events_to_json(evs));
        break;
      }
      case llt::IpcCommandKind::MacroRecordStop: {
        const auto evs = state.macro.stop_record();
        response = std::format("{{\"ok\":true,\"recording\":false,\"count\":{},\"events\":{}}}",
                               evs.size(), llt::macro_events_to_json(evs));
        break;
      }
      case llt::IpcCommandKind::MacroPlay: {
        const auto res = state.macro.start_play(parsed->macro_events,
                                                parsed->macro_repeat,
                                                parsed->macro_ignore_delay,
                                                parsed->macro_interrupt_on_other_key);
        if (!res) {
          response = std::format("{{\"ok\":false,\"error\":\"{}\"}}", llt::json_escape(res.error()));
        } else {
          response = std::format("{{\"ok\":true,\"playing\":true,\"count\":{},\"repeat\":{}}}",
                                 parsed->macro_events.size(), parsed->macro_repeat);
        }
        break;
      }
      case llt::IpcCommandKind::MacroStop: {
        state.macro.stop_all();
        response = R"({"ok":true,"recording":false,"playing":false})";
        break;
      }
      case llt::IpcCommandKind::GetSmartFn: {
        response = build_smart_fn_json(state.smart_fn);
        break;
      }
      case llt::IpcCommandKind::SetSmartFn: {
        state.smart_fn.set_mode(parsed->smart_fn_mode, sysfs);
        response = build_smart_fn_json(state.smart_fn);
        break;
      }
      default: {
        response = llt::execute_ipc_command(*parsed, sysfs);
        if (parsed->kind == llt::IpcCommandKind::SetAutomation && response == R"({"ok":true})") {
          cfg = parsed->automation;
          last_ac = -1;
        }
        if (parsed->kind == llt::IpcCommandKind::ReloadConfig) {
          cfg = llt::load_automation_config();
          last_ac = -1;
        }
        break;
      }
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
  const auto bad5 = llt::parse_and_validate_ipc_request("SET_SMART_FN 9");
  const auto bad6 = llt::parse_and_validate_ipc_request("SCRIPT_EVAL bad/id abc");
  const auto good1 = llt::parse_and_validate_ipc_request("PING");
  const auto good2 = llt::parse_and_validate_ipc_request("SET_MODE max-power");
  const auto good3 = llt::parse_and_validate_ipc_request("SET_POWER_LIMIT ppt_pl1_spl 90");
  const auto good4 = llt::parse_and_validate_ipc_request("MACRO_STATUS");
  const auto good5 = llt::parse_and_validate_ipc_request("SET_SMART_FN 2");
  if (bad1.has_value() || bad2.has_value() || bad3.has_value() || bad4.has_value() ||
      bad5.has_value() || bad6.has_value() ||
      !good1.has_value() || !good2.has_value() || !good3.has_value() ||
      !good4.has_value() || !good5.has_value()) {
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
  bool auth_uid_overridden = false;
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
      auth_uid_overridden = true;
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
  DaemonState state;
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
    std::vector<pollfd> pfds;
    pfds.push_back(pollfd{listen_fd, POLLIN, 0});
    std::size_t macro_idx = 0;
    std::size_t smart_idx = 0;
    state.macro.append_pollfds(pfds, macro_idx);
    state.smart_fn.append_pollfds(pfds, smart_idx);

    int wait_ms = automation_allowed && cfg.enabled && cfg.poll_interval_ms < 500
                      ? cfg.poll_interval_ms
                      : 500;
    wait_ms = std::min(wait_ms, state.smart_fn.next_timeout_ms());
    if (state.macro.is_recording()) {
      wait_ms = std::min(wait_ms, 100);
    }

    const int pr = ::poll(pfds.data(), pfds.size(), wait_ms);
    if (pr > 0) {
      if (pfds[0].revents & POLLIN) {
        const int client_fd = ::accept(listen_fd, nullptr, nullptr);
        if (client_fd >= 0) {
          handle_client(client_fd, sysfs, cfg, last_ac, auth_policy, auth_uid_overridden,
                        automation_allowed, state);
          ::close(client_fd);
        }
      }
      state.macro.process_pollfds(pfds, macro_idx);
      state.smart_fn.process_pollfds(pfds, smart_idx, sysfs);
    } else if (pr < 0 && errno != EINTR) {
      break;
    }

    state.smart_fn.tick(sysfs);
    state.macro.enforce_lock_safety();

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

  state.macro.stop_all();
  state.smart_fn.restore_on_shutdown(sysfs);
  ::close(listen_fd);
  ::unlink(sock_str.c_str());
  return 0;
}
