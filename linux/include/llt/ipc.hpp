#pragma once

#include "llt/sysfs.hpp"
#include "llt/types.hpp"

#include <array>
#include <expected>
#include <filesystem>
#include <string>
#include <string_view>
#include <vector>

namespace llt {

enum class IpcCommandKind : std::uint8_t {
  Ping,
  Status,
  Fans,
  SetMode,
  SetConservation,
  SetRapidCharge,
  SetSwitch,
  SetKbd,
  SetKbdRgb,
  SetFanCurve,
  ReloadConfig
};

struct IpcCommand {
  IpcCommandKind kind{IpcCommandKind::Ping};
  PowerMode mode{PowerMode::Unknown};
  HardwareSwitch hw_switch{HardwareSwitch::FnLock};
  bool toggle{false};
  int kbd_value{-1};
  std::optional<KbdPreset> kbd_preset;
  std::array<RgbColor, 4> kbd_zones{};
  int fan_index{1};
  std::vector<FanCurvePoint> fan_curve;
};

[[nodiscard]] std::filesystem::path default_socket_path();
[[nodiscard]] bool contains_unsafe_chars(std::string_view text) noexcept;
[[nodiscard]] std::expected<IpcCommand, std::string> parse_and_validate_ipc_request(std::string_view line);
[[nodiscard]] std::string execute_ipc_command(const IpcCommand& cmd, const SysfsBackend& sysfs);

class IpcClient {
 public:
  explicit IpcClient(std::filesystem::path socket_path = default_socket_path());

  [[nodiscard]] const std::filesystem::path& socket_path() const noexcept { return socket_path_; }
  [[nodiscard]] bool is_daemon_reachable() const;
  [[nodiscard]] std::expected<std::string, std::string> send_raw(std::string_view request_line) const;

 private:
  std::filesystem::path socket_path_;
};

}  // namespace llt
