#pragma once

#include "llt/sysfs.hpp"
#include "llt/types.hpp"

#include <array>
#include <expected>
#include <filesystem>
#include <functional>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

namespace llt {

enum class IpcCommandKind : std::uint8_t {
  Ping,
  Status,
  Fans,
  SetMode,
  SetConservation,
  SetHybridMode,
  SetRapidCharge,
  SetSwitch,
  SetKbd,
  SetKbdRgb,
  SetFanCurve,
  Power,
  SetPowerLimit,
  SetChargeThreshold,
  SetPowerLed,
  SetAutomation,
  ReloadConfig,
  ScriptEval,
  ScriptReset,
  ScriptVars,
  MacroStatus,
  MacroRecordStart,
  MacroRecordPoll,
  MacroRecordStop,
  MacroPlay,
  MacroStop,
  GetSmartFn,
  SetSmartFn
};

enum class MacroStepKind : std::uint8_t {
  Keyboard = 0,
  Button = 1,
  Wheel = 2,
  Motion = 3
};

struct MacroEvent {
  MacroStepKind kind{MacroStepKind::Keyboard};
  int code{0};
  bool down{false};
  int x{0};
  int y{0};
  int delay_ms{0};
};

struct ScriptValue {
  std::variant<std::monostate, bool, std::int64_t, double, std::string> data{};
  [[nodiscard]] std::string to_display() const;
  [[nodiscard]] std::string type_name() const noexcept;
  [[nodiscard]] bool to_bool() const noexcept;
};

struct ScriptSession {
  std::map<std::string, ScriptValue> vars;
  std::uint64_t eval_count{0};
  void reset() noexcept {
    vars.clear();
    eval_count = 0;
  }
  [[nodiscard]] std::string vars_json() const;
};

struct ScriptEvalResult {
  bool ok{false};
  std::string output;
  std::string value;
  std::string error;
  int error_line{0};
  std::string vars_json{"{}"};
  bool reload_requested{false};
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
  std::string power_attr;
  int power_value{0};
  int charge_start{0};
  int charge_end{0};
  int power_led_value{0};
  AutomationConfig automation;
  std::string session_id;
  std::string script_code;
  int macro_sources{1};  // bit 0 = keyboard, bit 1 = mouse/pointer
  int macro_repeat{1};
  bool macro_ignore_delay{false};
  bool macro_interrupt_on_other_key{false};
  std::vector<MacroEvent> macro_events;
  int smart_fn_mode{0};  // 0=off, 1=hold Alt, 2=hold Alt/Ctrl/Shift, 3=tap Alt toggle
};

struct IpcPeerCred {
  std::uint32_t pid{0};
  std::uint32_t uid{0};
  std::uint32_t gid{0};
};

struct IpcAuthPolicy {
  std::uint32_t daemon_uid{0};
  bool allow_group_members{true};
};

[[nodiscard]] std::filesystem::path default_socket_path();
[[nodiscard]] bool contains_unsafe_chars(std::string_view text) noexcept;
[[nodiscard]] bool is_valid_session_id(std::string_view id) noexcept;
[[nodiscard]] bool is_valid_smart_fn_mode(int mode) noexcept;
[[nodiscard]] std::string base64url_encode(std::string_view input);
[[nodiscard]] std::expected<std::string, std::string> base64url_decode(std::string_view input);
[[nodiscard]] std::string encode_macro_events(const std::vector<MacroEvent>& events);
[[nodiscard]] std::expected<std::vector<MacroEvent>, std::string>
decode_and_validate_macro_events(std::string_view encoded);
[[nodiscard]] std::string macro_events_to_json(const std::vector<MacroEvent>& events);
[[nodiscard]] ScriptEvalResult evaluate_script(ScriptSession& session,
                                               std::string_view code,
                                               const SysfsBackend& sysfs,
                                               bool allow_mutations);
[[nodiscard]] std::string script_eval_result_to_json(std::string_view session_id,
                                                     const ScriptEvalResult& res);
[[nodiscard]] bool is_ipc_mutation(IpcCommandKind kind) noexcept;
[[nodiscard]] bool is_peer_authorized_for_mutation(const IpcPeerCred& peer,
                                                   const IpcAuthPolicy& policy);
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
