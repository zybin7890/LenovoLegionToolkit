#include "llt/ipc.hpp"

#include "llt/config.hpp"

#include <algorithm>
#include <cctype>
#include <cerrno>
#include <charconv>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <format>
#include <grp.h>
#include <limits>
#include <pwd.h>
#include <set>
#include <sstream>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>
#include <vector>

namespace fs = std::filesystem;

namespace llt {

namespace {

constexpr std::size_t kMaxIpcLineBytes = 16384;
constexpr std::size_t kMaxScriptBytes = 8192;
constexpr std::size_t kMaxScriptVars = 128;
constexpr std::size_t kMaxScriptOutput = 16384;
constexpr int kMaxScriptDepth = 32;
constexpr int kMaxScriptStatements = 200;
constexpr std::size_t kMaxMacroEvents = 512;

std::string trim_copy(std::string_view sv) {
  while (!sv.empty() && std::isspace(static_cast<unsigned char>(sv.front()))) {
    sv.remove_prefix(1);
  }
  while (!sv.empty() && std::isspace(static_cast<unsigned char>(sv.back()))) {
    sv.remove_suffix(1);
  }
  return std::string(sv);
}

std::string to_upper_copy(std::string_view sv) {
  std::string out;
  out.reserve(sv.size());
  for (unsigned char ch : sv) {
    out.push_back(static_cast<char>(std::toupper(ch)));
  }
  return out;
}

std::string to_lower_copy(std::string_view sv) {
  std::string out;
  out.reserve(sv.size());
  for (unsigned char ch : sv) {
    out.push_back(static_cast<char>(std::tolower(ch)));
  }
  return out;
}

std::vector<std::string> split_ws(std::string_view sv) {
  std::vector<std::string> out;
  std::istringstream iss{std::string(sv)};
  std::string tok;
  while (iss >> tok) {
    out.push_back(tok);
  }
  return out;
}

std::optional<RgbColor> parse_hex_rgb(std::string_view tok) {
  if (tok.starts_with('#')) {
    tok.remove_prefix(1);
  }
  if (tok.size() != 6) {
    return std::nullopt;
  }
  unsigned int val = 0;
  const auto [ptr, ec] = std::from_chars(tok.data(), tok.data() + tok.size(), val, 16);
  if (ec != std::errc{} || ptr != tok.data() + tok.size()) {
    return std::nullopt;
  }
  return RgbColor{
      static_cast<std::uint8_t>((val >> 16) & 0xff),
      static_cast<std::uint8_t>((val >> 8) & 0xff),
      static_cast<std::uint8_t>(val & 0xff),
  };
}

std::optional<int> parse_int_strict(std::string_view sv, int low, int high) {
  if (sv.empty()) return std::nullopt;
  int val = 0;
  const auto [ptr, ec] = std::from_chars(sv.data(), sv.data() + sv.size(), val);
  if (ec != std::errc{} || ptr != sv.data() + sv.size() || val < low || val > high) {
    return std::nullopt;
  }
  return val;
}

std::string format_rgb_hex(const RgbColor& c) {
  return std::format("#{:02x}{:02x}{:02x}", c.r, c.g, c.b);
}

std::optional<FanCurvePoint> parse_curve_pair(std::string_view pair) {
  const auto colon = pair.find(':');
  if (colon == std::string_view::npos) return std::nullopt;
  const auto temp = parse_int_strict(pair.substr(0, colon), 0, 110);
  const auto val = parse_int_strict(pair.substr(colon + 1), 0, 10000);
  if (!temp || !val) return std::nullopt;
  return FanCurvePoint{*temp, *val};
}

std::expected<std::vector<FanCurvePoint>, std::string> parse_fan_curve_spec(std::string_view spec) {
  std::vector<FanCurvePoint> points;
  std::size_t start = 0;
  while (start <= spec.size()) {
    const auto comma = spec.find(',', start);
    const auto part = comma == std::string_view::npos ? spec.substr(start) : spec.substr(start, comma - start);
    if (part.empty()) {
      return std::unexpected("empty fan curve point");
    }
    const auto pt = parse_curve_pair(part);
    if (!pt) {
      return std::unexpected("invalid fan curve point (expected temp:value within safe range)");
    }
    points.push_back(*pt);
    if (comma == std::string_view::npos) break;
    start = comma + 1;
  }
  if (points.empty() || points.size() > 10) {
    return std::unexpected("fan curve must contain 1..10 points");
  }
  return points;
}

std::string make_error_json(std::string_view msg) {
  return std::format("{{\"ok\":false,\"error\":\"{}\"}}", json_escape(msg));
}

constexpr std::string_view kBase64UrlChars =
    "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-_";

int b64url_val(char ch) noexcept {
  if (ch >= 'A' && ch <= 'Z') return ch - 'A';
  if (ch >= 'a' && ch <= 'z') return 26 + (ch - 'a');
  if (ch >= '0' && ch <= '9') return 52 + (ch - '0');
  if (ch == '-') return 62;
  if (ch == '_') return 63;
  return -1;
}

std::optional<gid_t> lookup_group_gid(const char* name) {
  long buf_len = ::sysconf(_SC_GETGR_R_SIZE_MAX);
  if (buf_len <= 0) {
    buf_len = 4096;
  }
  std::vector<char> buf(static_cast<std::size_t>(buf_len));
  group grp{};
  group* result = nullptr;
  while (::getgrnam_r(name, &grp, buf.data(), buf.size(), &result) == ERANGE) {
    buf.resize(buf.size() * 2);
  }
  if (result == nullptr) {
    return std::nullopt;
  }
  return result->gr_gid;
}

}  // namespace

bool is_valid_session_id(std::string_view id) noexcept {
  if (id.empty() || id.size() > 32) return false;
  for (unsigned char ch : id) {
    if (!std::isalnum(ch) && ch != '_' && ch != '-') return false;
  }
  return true;
}

bool is_valid_smart_fn_mode(int mode) noexcept {
  return mode >= 0 && mode <= 3;
}

std::string base64url_encode(std::string_view input) {
  std::string out;
  out.reserve(((input.size() + 2) / 3) * 4);
  std::uint32_t val = 0;
  int valb = -6;
  for (unsigned char c : input) {
    val = (val << 8) + c;
    valb += 8;
    while (valb >= 0) {
      out.push_back(kBase64UrlChars[(val >> valb) & 0x3F]);
      valb -= 6;
    }
  }
  if (valb > -6) {
    out.push_back(kBase64UrlChars[((val << 8) >> (valb + 8)) & 0x3F]);
  }
  return out;
}

std::expected<std::string, std::string> base64url_decode(std::string_view input) {
  if (input.size() % 4 == 1) {
    return std::unexpected("invalid base64url length");
  }
  std::string out;
  out.reserve((input.size() * 3) / 4);
  std::uint32_t val = 0;
  int valb = -8;
  for (char c : input) {
    const int d = b64url_val(c);
    if (d < 0) {
      return std::unexpected("invalid base64url character");
    }
    val = (val << 6) + static_cast<std::uint32_t>(d);
    valb += 6;
    if (valb >= 0) {
      out.push_back(static_cast<char>((val >> valb) & 0xFF));
      valb -= 8;
    }
  }
  return out;
}

std::string encode_macro_events(const std::vector<MacroEvent>& events) {
  std::string out;
  for (std::size_t i = 0; i < events.size(); ++i) {
    if (i > 0) out.push_back(',');
    const auto& e = events[i];
    switch (e.kind) {
      case MacroStepKind::Keyboard:
        out += std::format("k:{}:{}:{}", e.code, e.down ? 1 : 0, e.delay_ms);
        break;
      case MacroStepKind::Button:
        out += std::format("b:{}:{}:{}", e.code, e.down ? 1 : 0, e.delay_ms);
        break;
      case MacroStepKind::Wheel:
        out += std::format("w:{}:{}:{}", e.x, e.y, e.delay_ms);
        break;
      case MacroStepKind::Motion:
        out += std::format("m:{}:{}:{}", e.x, e.y, e.delay_ms);
        break;
    }
  }
  return out;
}

std::expected<std::vector<MacroEvent>, std::string>
decode_and_validate_macro_events(std::string_view encoded) {
  if (encoded.empty()) {
    return std::unexpected("macro event sequence is empty");
  }
  std::vector<MacroEvent> events;
  std::set<int> held;
  std::size_t pos = 0;
  while (pos <= encoded.size()) {
    const auto comma = encoded.find(',', pos);
    const auto item =
        comma == std::string_view::npos ? encoded.substr(pos) : encoded.substr(pos, comma - pos);
    if (item.empty()) {
      return std::unexpected("empty macro event entry");
    }
    if (events.size() >= kMaxMacroEvents) {
      return std::unexpected("macro exceeds maximum of 512 events");
    }
    std::array<std::string_view, 4> parts{};
    std::size_t p = 0;
    std::size_t count = 0;
    while (count < 4) {
      const auto colon = item.find(':', p);
      if (colon == std::string_view::npos) {
        parts[count++] = item.substr(p);
        p = item.size() + 1;
        break;
      }
      parts[count++] = item.substr(p, colon - p);
      p = colon + 1;
    }
    if (count != 4 || p <= item.size() || parts[0].size() != 1) {
      return std::unexpected("malformed macro event record");
    }
    const char tag = parts[0][0];
    const auto delay = parse_int_strict(parts[3], 0, 60000);
    if (!delay) {
      return std::unexpected("macro delay out of range (0..60000)");
    }
    MacroEvent ev;
    ev.delay_ms = *delay;
    if (tag == 'k' || tag == 'b') {
      ev.kind = (tag == 'k') ? MacroStepKind::Keyboard : MacroStepKind::Button;
      const int min_c = (tag == 'k') ? 1 : 272;
      const int max_c = (tag == 'k') ? 767 : 276;
      const auto code = parse_int_strict(parts[1], min_c, max_c);
      const auto down = parse_int_strict(parts[2], 0, 1);
      if (!code || !down) {
        return std::unexpected("macro key/button code or state out of range");
      }
      ev.code = *code;
      ev.down = (*down == 1);
      const int token = (ev.kind == MacroStepKind::Button) ? -ev.code : ev.code;
      if (held.contains(token) == ev.down) {
        return std::unexpected("unbalanced macro key/button press-release sequence");
      }
      if (ev.down) {
        held.insert(token);
      } else {
        held.erase(token);
      }
    } else if (tag == 'w' || tag == 'm') {
      ev.kind = (tag == 'w') ? MacroStepKind::Wheel : MacroStepKind::Motion;
      const auto dx = parse_int_strict(parts[1], -65535, 65535);
      const auto dy = parse_int_strict(parts[2], -65535, 65535);
      if (!dx || !dy || (*dx == 0 && *dy == 0)) {
        return std::unexpected("macro wheel/motion delta out of range");
      }
      ev.x = *dx;
      ev.y = *dy;
    } else {
      return std::unexpected("unknown macro event kind");
    }
    events.push_back(ev);
    if (comma == std::string_view::npos) break;
    pos = comma + 1;
  }
  if (!held.empty()) {
    return std::unexpected("macro leaves key or button pressed at end");
  }
  return events;
}

std::string macro_events_to_json(const std::vector<MacroEvent>& events) {
  std::string out = "[";
  for (std::size_t i = 0; i < events.size(); ++i) {
    if (i > 0) out.push_back(',');
    const auto& e = events[i];
    out += std::format("{{\"kind\":{},\"key\":{},\"down\":{},\"x\":{},\"y\":{},\"delay\":{}}}",
                       static_cast<int>(e.kind), e.code, e.down ? "true" : "false",
                       e.x, e.y, e.delay_ms);
  }
  out.push_back(']');
  return out;
}

std::string ScriptValue::to_display() const {
  if (std::holds_alternative<std::monostate>(data)) return "null";
  if (const auto* b = std::get_if<bool>(&data)) return *b ? "true" : "false";
  if (const auto* i = std::get_if<std::int64_t>(&data)) return std::to_string(*i);
  if (const auto* d = std::get_if<double>(&data)) {
    std::string s = std::format("{:.4f}", *d);
    while (s.size() > 1 && s.back() == '0' && s.find('.') != std::string::npos) s.pop_back();
    if (!s.empty() && s.back() == '.') s.pop_back();
    return s;
  }
  return std::get<std::string>(data);
}

std::string ScriptValue::type_name() const noexcept {
  if (std::holds_alternative<std::monostate>(data)) return "null";
  if (std::holds_alternative<bool>(data)) return "bool";
  if (std::holds_alternative<std::int64_t>(data)) return "int";
  if (std::holds_alternative<double>(data)) return "double";
  return "string";
}

bool ScriptValue::to_bool() const noexcept {
  if (std::holds_alternative<std::monostate>(data)) return false;
  if (const auto* b = std::get_if<bool>(&data)) return *b;
  if (const auto* i = std::get_if<std::int64_t>(&data)) return *i != 0;
  if (const auto* d = std::get_if<double>(&data)) return *d != 0.0;
  const auto& s = std::get<std::string>(data);
  return !s.empty() && to_lower_copy(s) != "false" && s != "0";
}

std::string ScriptSession::vars_json() const {
  std::string out = "{";
  bool first = true;
  for (const auto& [k, v] : vars) {
    if (!first) out.push_back(',');
    first = false;
    out += std::format("\"{}\":\"{}\"", json_escape(k), json_escape(v.to_display()));
  }
  out.push_back('}');
  return out;
}

std::string script_eval_result_to_json(std::string_view session_id, const ScriptEvalResult& res) {
  if (!res.ok) {
    return std::format(
        "{{\"ok\":false,\"session\":\"{}\",\"error\":\"{}\",\"line\":{},\"output\":\"{}\",\"vars\":{}}}",
        json_escape(session_id), json_escape(res.error), res.error_line,
        json_escape(res.output), res.vars_json);
  }
  return std::format(
      "{{\"ok\":true,\"session\":\"{}\",\"output\":\"{}\",\"value\":\"{}\",\"vars\":{}}}",
      json_escape(session_id), json_escape(res.output), json_escape(res.value), res.vars_json);
}

namespace {

struct ScriptError {
  std::string message;
  int line{1};
};

struct ScriptEnv {
  ScriptSession& session;
  const SysfsBackend& sysfs;
  bool allow_mutations{false};
  std::string output;
  bool reload_requested{false};
  int statements_executed{0};

  void emit_line(std::string_view text) {
    if (output.size() >= kMaxScriptOutput) return;
    if (!output.empty()) output.push_back('\n');
    const std::size_t avail = kMaxScriptOutput - output.size();
    output.append(text.substr(0, avail));
  }

  std::optional<ScriptError> require_mutation(int line) const {
    if (!allow_mutations) {
      return ScriptError{"permission denied: peer not authorized for hardware writes", line};
    }
    return std::nullopt;
  }
};

bool is_numeric(const ScriptValue& v) noexcept {
  return std::holds_alternative<std::int64_t>(v.data) || std::holds_alternative<double>(v.data);
}

double as_double(const ScriptValue& v) noexcept {
  if (const auto* d = std::get_if<double>(&v.data)) return *d;
  if (const auto* i = std::get_if<std::int64_t>(&v.data)) return static_cast<double>(*i);
  if (const auto* b = std::get_if<bool>(&v.data)) return *b ? 1.0 : 0.0;
  return 0.0;
}

bool values_equal(const ScriptValue& a, const ScriptValue& b) {
  if (a.data.index() == b.data.index()) {
    return a.data == b.data;
  }
  if (is_numeric(a) && is_numeric(b)) {
    return as_double(a) == as_double(b);
  }
  return a.to_display() == b.to_display();
}

bool is_builtin_object(std::string_view name) noexcept {
  static constexpr std::string_view kObjects[] = {
      "PowerMode", "powerMode", "Mode",
      "Battery", "battery",
      "RGB", "rgb", "Keyboard", "keyboard", "Kbd", "kbd",
      "Fan", "fan", "Fans", "fans", "Thermal", "thermal", "Thermals",
      "Display", "display",
      "GPU", "Gpu", "gpu",
      "Switch", "switch", "Switches", "switches",
      "Power", "power",
      "Automation", "automation",
      "Status", "status",
      "Console", "console",
      "true", "false", "null", "var", "let", "const",
      "int", "double", "string", "bool", "if", "else"
  };
  for (auto o : kObjects) {
    if (name == o) return true;
  }
  return false;
}

std::string canonical_object_name(std::string_view name) {
  const std::string low = to_lower_copy(name);
  if (low == "powermode" || low == "mode") return "PowerMode";
  if (low == "battery") return "Battery";
  if (low == "rgb" || low == "keyboard" || low == "kbd") return "RGB";
  if (low == "fan" || low == "fans" || low == "thermal" || low == "thermals") return "Fan";
  if (low == "display") return "Display";
  if (low == "gpu") return "GPU";
  if (low == "switch" || low == "switches") return "Switch";
  if (low == "power") return "Power";
  if (low == "automation") return "Automation";
  if (low == "status") return "Status";
  if (low == "console") return "Console";
  return "";
}

enum class TokKind {
  End, Ident, Int, Double, String, InterpString,
  LParen, RParen, LBrace, RBrace, Comma, Dot, Semi,
  Assign, Plus, Minus, Star, Slash, Percent, Bang,
  Eq, Neq, Lt, Le, Gt, Ge, And, Or
};

struct Token {
  TokKind kind{TokKind::End};
  std::string text;
  std::int64_t int_val{0};
  double dbl_val{0.0};
  int line{1};
};

std::expected<std::vector<Token>, ScriptError> tokenize_script(std::string_view src) {
  std::vector<Token> toks;
  std::size_t i = 0;
  int line = 1;
  while (i < src.size()) {
    const char c = src[i];
    if (c == '\n') {
      ++line;
      ++i;
      continue;
    }
    if (std::isspace(static_cast<unsigned char>(c))) {
      ++i;
      continue;
    }
    if (c == '/' && i + 1 < src.size() && src[i + 1] == '/') {
      while (i < src.size() && src[i] != '\n') ++i;
      continue;
    }
    if (c == '/' && i + 1 < src.size() && src[i + 1] == '*') {
      i += 2;
      while (i + 1 < src.size() && !(src[i] == '*' && src[i + 1] == '/')) {
        if (src[i] == '\n') ++line;
        ++i;
      }
      if (i + 1 >= src.size()) return std::unexpected(ScriptError{"unterminated block comment", line});
      i += 2;
      continue;
    }
    if (c == '#') {
      while (i < src.size() && src[i] != '\n') ++i;
      continue;
    }
    if (c == '$' && i + 1 < src.size() && src[i + 1] == '"') {
      const int start_line = line;
      i += 2;
      std::string s;
      bool closed = false;
      while (i < src.size()) {
        if (src[i] == '\\' && i + 1 < src.size()) {
          const char n = src[++i];
          if (n == 'n') s.push_back('\n');
          else if (n == 't') s.push_back('\t');
          else s.push_back(n);
          ++i;
          continue;
        }
        if (src[i] == '"') {
          closed = true;
          ++i;
          break;
        }
        if (src[i] == '\n') ++line;
        s.push_back(src[i++]);
      }
      if (!closed) return std::unexpected(ScriptError{"unterminated interpolated string", start_line});
      toks.push_back(Token{TokKind::InterpString, std::move(s), 0, 0.0, start_line});
      continue;
    }
    if (c == '"' || c == '\'') {
      const char quote = c;
      const int start_line = line;
      ++i;
      std::string s;
      bool closed = false;
      while (i < src.size()) {
        if (src[i] == '\\' && i + 1 < src.size()) {
          const char n = src[++i];
          if (n == 'n') s.push_back('\n');
          else if (n == 't') s.push_back('\t');
          else if (n == 'r') s.push_back('\r');
          else s.push_back(n);
          ++i;
          continue;
        }
        if (src[i] == quote) {
          closed = true;
          ++i;
          break;
        }
        if (src[i] == '\n') ++line;
        s.push_back(src[i++]);
      }
      if (!closed) return std::unexpected(ScriptError{"unterminated string literal", start_line});
      toks.push_back(Token{TokKind::String, std::move(s), 0, 0.0, start_line});
      continue;
    }
    if (std::isdigit(static_cast<unsigned char>(c))) {
      const std::size_t start = i;
      bool is_dbl = false;
      while (i < src.size() && (std::isdigit(static_cast<unsigned char>(src[i])) || src[i] == '.')) {
        if (src[i] == '.') {
          if (is_dbl) break;
          is_dbl = true;
        }
        ++i;
      }
      const std::string num(src.substr(start, i - start));
      if (is_dbl) {
        char* endp = nullptr;
        const double dv = std::strtod(num.c_str(), &endp);
        if (endp == num.c_str()) return std::unexpected(ScriptError{"invalid number literal", line});
        toks.push_back(Token{TokKind::Double, num, 0, dv, line});
      } else {
        std::int64_t iv = 0;
        const auto [ptr, ec] = std::from_chars(num.data(), num.data() + num.size(), iv);
        if (ec != std::errc{} || ptr != num.data() + num.size()) {
          return std::unexpected(ScriptError{"invalid integer literal", line});
        }
        toks.push_back(Token{TokKind::Int, num, iv, 0.0, line});
      }
      continue;
    }
    if (std::isalpha(static_cast<unsigned char>(c)) || c == '_') {
      const std::size_t start = i;
      while (i < src.size() && (std::isalnum(static_cast<unsigned char>(src[i])) || src[i] == '_')) {
        ++i;
      }
      toks.push_back(Token{TokKind::Ident, std::string(src.substr(start, i - start)), 0, 0.0, line});
      continue;
    }
    const char n = (i + 1 < src.size()) ? src[i + 1] : '\0';
    if (c == '=' && n == '=') { toks.push_back({TokKind::Eq, "==", 0, 0, line}); i += 2; continue; }
    if (c == '!' && n == '=') { toks.push_back({TokKind::Neq, "!=", 0, 0, line}); i += 2; continue; }
    if (c == '<' && n == '=') { toks.push_back({TokKind::Le, "<=", 0, 0, line}); i += 2; continue; }
    if (c == '>' && n == '=') { toks.push_back({TokKind::Ge, ">=", 0, 0, line}); i += 2; continue; }
    if (c == '&' && n == '&') { toks.push_back({TokKind::And, "&&", 0, 0, line}); i += 2; continue; }
    if (c == '|' && n == '|') { toks.push_back({TokKind::Or, "||", 0, 0, line}); i += 2; continue; }
    TokKind single = TokKind::End;
    switch (c) {
      case '(': single = TokKind::LParen; break;
      case ')': single = TokKind::RParen; break;
      case '{': single = TokKind::LBrace; break;
      case '}': single = TokKind::RBrace; break;
      case ',': single = TokKind::Comma; break;
      case '.': single = TokKind::Dot; break;
      case ';': single = TokKind::Semi; break;
      case '=': single = TokKind::Assign; break;
      case '+': single = TokKind::Plus; break;
      case '-': single = TokKind::Minus; break;
      case '*': single = TokKind::Star; break;
      case '/': single = TokKind::Slash; break;
      case '%': single = TokKind::Percent; break;
      case '!': single = TokKind::Bang; break;
      case '<': single = TokKind::Lt; break;
      case '>': single = TokKind::Gt; break;
      default:
        return std::unexpected(ScriptError{std::format("unexpected character '{}'", c), line});
    }
    toks.push_back({single, std::string(1, c), 0, 0, line});
    ++i;
  }
  toks.push_back({TokKind::End, "", 0, 0, line});
  return toks;
}

class ScriptParser {
 public:
  ScriptParser(std::vector<Token> tokens, ScriptEnv& env, int depth = 0)
      : toks_(std::move(tokens)), env_(env), depth_(depth) {}

  std::expected<ScriptValue, ScriptError> run_all() {
    ScriptValue last;
    while (!at_end()) {
      skip_semis();
      if (at_end()) break;
      if (++env_.statements_executed > kMaxScriptStatements) {
        return std::unexpected(ScriptError{"script exceeded maximum statement limit", cur().line});
      }
      auto res = parse_statement();
      if (!res) return res;
      last = std::move(*res);
      skip_semis();
    }
    return last;
  }

  std::expected<ScriptValue, ScriptError> parse_single_expr() {
    auto res = parse_or();
    if (!res) return res;
    skip_semis();
    if (!at_end()) {
      return std::unexpected(ScriptError{std::format("unexpected token '{}'", cur().text), cur().line});
    }
    return res;
  }

 private:
  std::vector<Token> toks_;
  std::size_t pos_{0};
  ScriptEnv& env_;
  int depth_{0};

  const Token& cur() const noexcept { return toks_[std::min(pos_, toks_.size() - 1)]; }
  const Token& peek(std::size_t offset = 1) const noexcept {
    return toks_[std::min(pos_ + offset, toks_.size() - 1)];
  }
  bool at_end() const noexcept { return cur().kind == TokKind::End; }
  void skip_semis() noexcept {
    while (cur().kind == TokKind::Semi) ++pos_;
  }
  bool match(TokKind k) noexcept {
    if (cur().kind == k) {
      ++pos_;
      return true;
    }
    return false;
  }

  std::expected<ScriptValue, ScriptError> parse_statement() {
    if (depth_ > kMaxScriptDepth) {
      return std::unexpected(ScriptError{"maximum nesting depth exceeded", cur().line});
    }
    if (cur().kind == TokKind::Ident && cur().text == "if") {
      return parse_if();
    }
    if (cur().kind == TokKind::Ident &&
        (cur().text == "var" || cur().text == "let" || cur().text == "const" ||
         cur().text == "int" || cur().text == "double" || cur().text == "string" ||
         cur().text == "bool") &&
        peek(1).kind == TokKind::Ident && peek(2).kind == TokKind::Assign) {
      const std::string name = peek(1).text;
      const int ln = peek(1).line;
      if (is_builtin_object(name)) {
        return std::unexpected(ScriptError{std::format("cannot shadow reserved name '{}'", name), ln});
      }
      pos_ += 3;
      auto val = parse_or();
      if (!val) return val;
      if (!env_.session.vars.contains(name) && env_.session.vars.size() >= kMaxScriptVars) {
        return std::unexpected(ScriptError{"maximum session variable limit reached", ln});
      }
      env_.session.vars[name] = *val;
      return val;
    }
    if (cur().kind == TokKind::Ident && peek(1).kind == TokKind::Assign) {
      const std::string name = cur().text;
      const int ln = cur().line;
      if (is_builtin_object(name)) {
        return std::unexpected(ScriptError{std::format("cannot assign to reserved name '{}'", name), ln});
      }
      pos_ += 2;
      auto val = parse_or();
      if (!val) return val;
      if (!env_.session.vars.contains(name) && env_.session.vars.size() >= kMaxScriptVars) {
        return std::unexpected(ScriptError{"maximum session variable limit reached", ln});
      }
      env_.session.vars[name] = *val;
      return val;
    }
    return parse_or();
  }

  std::expected<std::vector<Token>, ScriptError> collect_block() {
    const int open_line = cur().line;
    if (!match(TokKind::LBrace)) {
      return std::unexpected(ScriptError{"expected '{'", open_line});
    }
    std::vector<Token> inner;
    int brace_depth = 1;
    while (!at_end() && brace_depth > 0) {
      if (cur().kind == TokKind::LBrace) ++brace_depth;
      else if (cur().kind == TokKind::RBrace) --brace_depth;
      if (brace_depth > 0) {
        inner.push_back(cur());
      }
      ++pos_;
    }
    if (brace_depth != 0) {
      return std::unexpected(ScriptError{"unterminated '{' block", open_line});
    }
    inner.push_back({TokKind::End, "", 0, 0, open_line});
    return inner;
  }

  std::expected<ScriptValue, ScriptError> parse_if() {
    const int ln = cur().line;
    ++pos_;  // 'if'
    if (!match(TokKind::LParen)) {
      return std::unexpected(ScriptError{"expected '(' after if", ln});
    }
    auto cond = parse_or();
    if (!cond) return cond;
    if (!match(TokKind::RParen)) {
      return std::unexpected(ScriptError{"expected ')' after if condition", cur().line});
    }
    const bool take_then = cond->to_bool();
    ScriptValue result;
    if (cur().kind == TokKind::LBrace) {
      auto then_toks = collect_block();
      if (!then_toks) return std::unexpected(then_toks.error());
      if (take_then) {
        ScriptParser sub(std::move(*then_toks), env_, depth_ + 1);
        auto r = sub.run_all();
        if (!r) return r;
        result = std::move(*r);
      }
    } else {
      if (take_then) {
        auto r = parse_statement();
        if (!r) return r;
        result = std::move(*r);
      } else {
        // skip single statement up to ';' or 'else'
        while (!at_end() && cur().kind != TokKind::Semi &&
               !(cur().kind == TokKind::Ident && cur().text == "else")) {
          ++pos_;
        }
      }
      skip_semis();
    }
    if (cur().kind == TokKind::Ident && cur().text == "else") {
      ++pos_;
      if (cur().kind == TokKind::LBrace) {
        auto else_toks = collect_block();
        if (!else_toks) return std::unexpected(else_toks.error());
        if (!take_then) {
          ScriptParser sub(std::move(*else_toks), env_, depth_ + 1);
          auto r = sub.run_all();
          if (!r) return r;
          result = std::move(*r);
        }
      } else if (!take_then) {
        auto r = parse_statement();
        if (!r) return r;
        result = std::move(*r);
      } else {
        while (!at_end() && cur().kind != TokKind::Semi) ++pos_;
      }
    }
    return result;
  }

  std::expected<ScriptValue, ScriptError> parse_or() {
    auto left = parse_and();
    if (!left) return left;
    while (match(TokKind::Or)) {
      auto right = parse_and();
      if (!right) return right;
      left = ScriptValue{left->to_bool() || right->to_bool()};
    }
    return left;
  }

  std::expected<ScriptValue, ScriptError> parse_and() {
    auto left = parse_eq();
    if (!left) return left;
    while (match(TokKind::And)) {
      auto right = parse_eq();
      if (!right) return right;
      left = ScriptValue{left->to_bool() && right->to_bool()};
    }
    return left;
  }

  std::expected<ScriptValue, ScriptError> parse_eq() {
    auto left = parse_rel();
    if (!left) return left;
    while (cur().kind == TokKind::Eq || cur().kind == TokKind::Neq) {
      const auto op = cur().kind;
      ++pos_;
      auto right = parse_rel();
      if (!right) return right;
      const bool eq = values_equal(*left, *right);
      left = ScriptValue{op == TokKind::Eq ? eq : !eq};
    }
    return left;
  }

  std::expected<ScriptValue, ScriptError> parse_rel() {
    auto left = parse_add();
    if (!left) return left;
    while (cur().kind == TokKind::Lt || cur().kind == TokKind::Le ||
           cur().kind == TokKind::Gt || cur().kind == TokKind::Ge) {
      const auto op = cur().kind;
      ++pos_;
      auto right = parse_add();
      if (!right) return right;
      bool res = false;
      if (is_numeric(*left) && is_numeric(*right)) {
        const double a = as_double(*left), b = as_double(*right);
        res = (op == TokKind::Lt) ? a < b : (op == TokKind::Le) ? a <= b : (op == TokKind::Gt) ? a > b : a >= b;
      } else {
        const std::string a = left->to_display(), b = right->to_display();
        res = (op == TokKind::Lt) ? a < b : (op == TokKind::Le) ? a <= b : (op == TokKind::Gt) ? a > b : a >= b;
      }
      left = ScriptValue{res};
    }
    return left;
  }

  std::expected<ScriptValue, ScriptError> parse_add() {
    auto left = parse_mul();
    if (!left) return left;
    while (cur().kind == TokKind::Plus || cur().kind == TokKind::Minus) {
      const auto op = cur().kind;
      const int ln = cur().line;
      ++pos_;
      auto right = parse_mul();
      if (!right) return right;
      if (op == TokKind::Plus &&
          (std::holds_alternative<std::string>(left->data) ||
           std::holds_alternative<std::string>(right->data))) {
        left = ScriptValue{left->to_display() + right->to_display()};
      } else if (std::holds_alternative<std::int64_t>(left->data) &&
                 std::holds_alternative<std::int64_t>(right->data)) {
        const auto a = std::get<std::int64_t>(left->data);
        const auto b = std::get<std::int64_t>(right->data);
        left = ScriptValue{op == TokKind::Plus ? a + b : a - b};
      } else if (is_numeric(*left) && is_numeric(*right)) {
        left = ScriptValue{op == TokKind::Plus ? as_double(*left) + as_double(*right)
                                               : as_double(*left) - as_double(*right)};
      } else {
        return std::unexpected(ScriptError{"invalid operands for +/- operator", ln});
      }
    }
    return left;
  }

  std::expected<ScriptValue, ScriptError> parse_mul() {
    auto left = parse_unary();
    if (!left) return left;
    while (cur().kind == TokKind::Star || cur().kind == TokKind::Slash || cur().kind == TokKind::Percent) {
      const auto op = cur().kind;
      const int ln = cur().line;
      ++pos_;
      auto right = parse_unary();
      if (!right) return right;
      if (!is_numeric(*left) || !is_numeric(*right)) {
        return std::unexpected(ScriptError{"arithmetic operator requires numeric operands", ln});
      }
      if ((op == TokKind::Slash || op == TokKind::Percent) && as_double(*right) == 0.0) {
        return std::unexpected(ScriptError{"division by zero", ln});
      }
      if (std::holds_alternative<std::int64_t>(left->data) &&
          std::holds_alternative<std::int64_t>(right->data)) {
        const auto a = std::get<std::int64_t>(left->data);
        const auto b = std::get<std::int64_t>(right->data);
        left = ScriptValue{op == TokKind::Star ? a * b : op == TokKind::Slash ? a / b : a % b};
      } else if (op == TokKind::Percent) {
        left = ScriptValue{std::fmod(as_double(*left), as_double(*right))};
      } else {
        left = ScriptValue{op == TokKind::Star ? as_double(*left) * as_double(*right)
                                               : as_double(*left) / as_double(*right)};
      }
    }
    return left;
  }

  std::expected<ScriptValue, ScriptError> parse_unary() {
    if (match(TokKind::Bang)) {
      auto v = parse_unary();
      if (!v) return v;
      return ScriptValue{!v->to_bool()};
    }
    if (match(TokKind::Minus)) {
      auto v = parse_unary();
      if (!v) return v;
      if (const auto* i = std::get_if<std::int64_t>(&v->data)) return ScriptValue{-*i};
      if (const auto* d = std::get_if<double>(&v->data)) return ScriptValue{-*d};
      return std::unexpected(ScriptError{"unary '-' requires numeric operand", cur().line});
    }
    if (match(TokKind::Plus)) {
      return parse_unary();
    }
    return parse_postfix();
  }

  std::expected<std::vector<ScriptValue>, ScriptError> parse_arg_list() {
    std::vector<ScriptValue> args;
    if (!match(TokKind::LParen)) {
      return std::unexpected(ScriptError{"expected '('", cur().line});
    }
    if (!match(TokKind::RParen)) {
      while (true) {
        auto arg = parse_or();
        if (!arg) return std::unexpected(arg.error());
        args.push_back(std::move(*arg));
        if (match(TokKind::RParen)) break;
        if (!match(TokKind::Comma)) {
          return std::unexpected(ScriptError{"expected ',' or ')' in argument list", cur().line});
        }
      }
    }
    return args;
  }

  std::expected<ScriptValue, ScriptError> call_object_method(
      const std::string& obj, const std::string& member,
      const std::vector<ScriptValue>& args, int ln) {
    const std::string m = to_lower_copy(member);
    if (obj == "Console") {
      if (m == "writeline" || m == "write" || m == "print") {
        std::string line;
        for (std::size_t i = 0; i < args.size(); ++i) {
          if (i > 0) line.push_back(' ');
          line += args[i].to_display();
        }
        env_.emit_line(line);
        return ScriptValue{line};
      }
      return std::unexpected(ScriptError{std::format("unknown Console method '{}'", member), ln});
    }
    if (obj == "PowerMode") {
      if (m == "get" || m == "current") {
        return ScriptValue{std::string(to_string(env_.sysfs.read_snapshot().power_mode))};
      }
      if (m == "available") {
        const auto modes = env_.sysfs.read_snapshot().available_power_modes;
        std::string s;
        for (std::size_t i = 0; i < modes.size(); ++i) {
          if (i > 0) s += ",";
          s += modes[i];
        }
        return ScriptValue{s};
      }
      if (m == "isquiet") return ScriptValue{env_.sysfs.read_snapshot().power_mode == PowerMode::Quiet};
      if (m == "isbalanced") return ScriptValue{env_.sysfs.read_snapshot().power_mode == PowerMode::Balanced};
      if (m == "isperformance") return ScriptValue{env_.sysfs.read_snapshot().power_mode == PowerMode::Performance};
      if (m == "isextreme") return ScriptValue{env_.sysfs.read_snapshot().power_mode == PowerMode::Extreme};
      if (m == "iscustom") return ScriptValue{env_.sysfs.read_snapshot().power_mode == PowerMode::Custom};
      if (m == "set") {
        if (auto err = env_.require_mutation(ln)) return std::unexpected(*err);
        if (args.size() != 1) return std::unexpected(ScriptError{"PowerMode.Set expects 1 argument", ln});
        const auto mode = parse_power_mode(args[0].to_display());
        if (!mode || *mode == PowerMode::Unknown) {
          return std::unexpected(ScriptError{"invalid power mode (expected quiet|balanced|performance|extreme|custom)", ln});
        }
        if (auto res = env_.sysfs.set_power_mode(*mode); !res) {
          return std::unexpected(ScriptError{res.error(), ln});
        }
        return ScriptValue{std::string(to_string(*mode))};
      }
      return std::unexpected(ScriptError{std::format("unknown PowerMode member '{}'", member), ln});
    }
    if (obj == "Battery") {
      if (m == "capacity" || m == "percent") {
        return ScriptValue{static_cast<std::int64_t>(env_.sysfs.read_snapshot().battery.capacity_pct)};
      }
      if (m == "status") return ScriptValue{env_.sysfs.read_snapshot().battery.status};
      if (m == "powerwatts" || m == "power") return ScriptValue{env_.sysfs.read_snapshot().battery.power_watts};
      if (m == "voltagevolts" || m == "voltage") return ScriptValue{env_.sysfs.read_snapshot().battery.voltage_volts};
      if (m == "temp" || m == "temperature") return ScriptValue{env_.sysfs.read_snapshot().battery.temp_celsius};
      if (m == "cycles" || m == "cyclecount") {
        return ScriptValue{static_cast<std::int64_t>(env_.sysfs.read_snapshot().battery.cycle_count)};
      }
      if (m == "health") return ScriptValue{env_.sysfs.read_snapshot().battery.health_pct};
      if (m == "aconline" || m == "ac") {
        const auto ac = env_.sysfs.read_snapshot().battery.ac_online;
        return ac ? ScriptValue{*ac} : ScriptValue{};
      }
      if (m == "onbattery") {
        const auto ac = env_.sysfs.read_snapshot().battery.ac_online;
        return ac ? ScriptValue{!*ac} : ScriptValue{};
      }
      if (m == "conservation") {
        const auto c = env_.sysfs.read_snapshot().battery.conservation_mode;
        return c ? ScriptValue{*c} : ScriptValue{};
      }
      if (m == "rapidcharge") {
        const auto r = env_.sysfs.read_snapshot().battery.rapid_charge;
        return r ? ScriptValue{*r} : ScriptValue{};
      }
      if (m == "thresholds") {
        const auto b = env_.sysfs.read_snapshot().battery;
        return ScriptValue{std::format("{}/{}",
            b.charge_start_threshold ? std::to_string(*b.charge_start_threshold) : "-",
            b.charge_end_threshold ? std::to_string(*b.charge_end_threshold) : "-")};
      }
      if (m == "setconservation") {
        if (auto err = env_.require_mutation(ln)) return std::unexpected(*err);
        if (args.size() != 1) return std::unexpected(ScriptError{"Battery.SetConservation expects 1 bool argument", ln});
        const bool on = args[0].to_bool();
        if (auto res = env_.sysfs.set_conservation_mode(on); !res) {
          return std::unexpected(ScriptError{res.error(), ln});
        }
        return ScriptValue{on};
      }
      if (m == "setrapidcharge") {
        if (auto err = env_.require_mutation(ln)) return std::unexpected(*err);
        if (args.size() != 1) return std::unexpected(ScriptError{"Battery.SetRapidCharge expects 1 bool argument", ln});
        const bool on = args[0].to_bool();
        if (auto res = env_.sysfs.set_rapid_charge(on); !res) {
          return std::unexpected(ScriptError{res.error(), ln});
        }
        return ScriptValue{on};
      }
      if (m == "setthresholds") {
        if (auto err = env_.require_mutation(ln)) return std::unexpected(*err);
        if (args.size() != 2 || !is_numeric(args[0]) || !is_numeric(args[1])) {
          return std::unexpected(ScriptError{"Battery.SetThresholds expects (start, end)", ln});
        }
        const int s = static_cast<int>(as_double(args[0]));
        const int e = static_cast<int>(as_double(args[1]));
        if (s < 0 || s > 99 || e < 1 || e > 100 || s >= e) {
          return std::unexpected(ScriptError{"invalid charge thresholds (expected 0<=start<end<=100)", ln});
        }
        if (auto res = env_.sysfs.set_charge_thresholds(s, e); !res) {
          return std::unexpected(ScriptError{res.error(), ln});
        }
        return ScriptValue{std::format("{}/{}", s, e)};
      }
      return std::unexpected(ScriptError{std::format("unknown Battery member '{}'", member), ln});
    }
    if (obj == "RGB") {
      if (m == "brightness") {
        return ScriptValue{static_cast<std::int64_t>(env_.sysfs.read_keyboard().brightness)};
      }
      if (m == "maxbrightness") {
        return ScriptValue{static_cast<std::int64_t>(env_.sysfs.read_keyboard().max_brightness)};
      }
      if (m == "zones") {
        const auto k = env_.sysfs.read_keyboard();
        return ScriptValue{std::format("{} {} {} {}",
            format_rgb_hex(k.zones[0]), format_rgb_hex(k.zones[1]),
            format_rgb_hex(k.zones[2]), format_rgb_hex(k.zones[3]))};
      }
      if (m == "setbrightness") {
        if (auto err = env_.require_mutation(ln)) return std::unexpected(*err);
        if (args.size() != 1 || !is_numeric(args[0])) {
          return std::unexpected(ScriptError{"RGB.SetBrightness expects integer 0..255", ln});
        }
        const int v = static_cast<int>(as_double(args[0]));
        if (v < 0 || v > 255) return std::unexpected(ScriptError{"brightness out of range 0..255", ln});
        if (auto res = env_.sysfs.set_kbd_brightness(v); !res) {
          return std::unexpected(ScriptError{res.error(), ln});
        }
        return ScriptValue{static_cast<std::int64_t>(v)};
      }
      if (m == "setpreset") {
        if (auto err = env_.require_mutation(ln)) return std::unexpected(*err);
        if (args.size() != 1) return std::unexpected(ScriptError{"RGB.SetPreset expects off|low|high", ln});
        const std::string p = to_lower_copy(args[0].to_display());
        KbdPreset preset = KbdPreset::Off;
        if (p == "off") preset = KbdPreset::Off;
        else if (p == "low") preset = KbdPreset::Low;
        else if (p == "high") preset = KbdPreset::High;
        else return std::unexpected(ScriptError{"invalid keyboard preset (expected off|low|high)", ln});
        if (auto res = env_.sysfs.set_kbd_preset(preset); !res) {
          return std::unexpected(ScriptError{res.error(), ln});
        }
        return ScriptValue{p};
      }
      if (m == "setzones") {
        if (auto err = env_.require_mutation(ln)) return std::unexpected(*err);
        if (args.size() != 4) return std::unexpected(ScriptError{"RGB.SetZones expects 4 RRGGBB hex colors", ln});
        std::array<RgbColor, 4> zones{};
        for (std::size_t i = 0; i < 4; ++i) {
          const auto c = parse_hex_rgb(args[i].to_display());
          if (!c) return std::unexpected(ScriptError{"invalid RRGGBB hex color for zone", ln});
          zones[i] = *c;
        }
        if (auto res = env_.sysfs.set_kbd_rgb_zones(zones); !res) {
          return std::unexpected(ScriptError{res.error(), ln});
        }
        return ScriptValue{std::format("{} {} {} {}",
            format_rgb_hex(zones[0]), format_rgb_hex(zones[1]),
            format_rgb_hex(zones[2]), format_rgb_hex(zones[3]))};
      }
      return std::unexpected(ScriptError{std::format("unknown RGB member '{}'", member), ln});
    }
    if (obj == "Fan") {
      const auto t = env_.sysfs.read_thermals();
      if (m == "temps") {
        std::string s;
        for (std::size_t i = 0; i < t.temps.size(); ++i) {
          if (i > 0) s += ", ";
          s += std::format("{}: {:.1f}C", t.temps[i].label, t.temps[i].celsius);
        }
        return ScriptValue{s};
      }
      if (m == "rpms") {
        std::string s;
        for (std::size_t i = 0; i < t.fans.size(); ++i) {
          if (i > 0) s += ", ";
          s += std::format("{}: {} RPM", t.fans[i].label, t.fans[i].rpm);
        }
        return ScriptValue{s};
      }
      if (m == "rpm") {
        const int idx = (args.size() == 1 && is_numeric(args[0])) ? static_cast<int>(as_double(args[0])) : 1;
        if (idx < 1 || static_cast<std::size_t>(idx) > t.fans.size()) {
          return std::unexpected(ScriptError{std::format("fan index {} unavailable", idx), ln});
        }
        return ScriptValue{static_cast<std::int64_t>(t.fans[static_cast<std::size_t>(idx - 1)].rpm)};
      }
      if (m == "maxtemp") {
        double max_t = 0.0;
        for (const auto& s : t.temps) max_t = std::max(max_t, s.celsius);
        return ScriptValue{max_t};
      }
      if (m == "supportscustomcurve") return ScriptValue{t.supports_custom_curve};
      if (m == "setcurve") {
        if (auto err = env_.require_mutation(ln)) return std::unexpected(*err);
        if (args.size() != 2 || !is_numeric(args[0])) {
          return std::unexpected(ScriptError{"Fan.SetCurve expects (fanIndex, \"40:1600,75:3900\")", ln});
        }
        const int fan_idx = static_cast<int>(as_double(args[0]));
        if (fan_idx != 1 && fan_idx != 2) {
          return std::unexpected(ScriptError{"fan index must be 1 or 2", ln});
        }
        const auto pts = parse_fan_curve_spec(args[1].to_display());
        if (!pts) return std::unexpected(ScriptError{pts.error(), ln});
        if (auto res = env_.sysfs.set_fan_curve(fan_idx, *pts); !res) {
          return std::unexpected(ScriptError{res.error(), ln});
        }
        return ScriptValue{true};
      }
      if (m == "summary" || m == "get") return ScriptValue{format_fans_human(t)};
      return std::unexpected(ScriptError{std::format("unknown Fan member '{}'", member), ln});
    }
    if (obj == "Display") {
      if (m == "overdrive") {
        const auto od = env_.sysfs.read_switches().overdrive;
        return od ? ScriptValue{*od} : ScriptValue{};
      }
      if (m == "setoverdrive") {
        if (auto err = env_.require_mutation(ln)) return std::unexpected(*err);
        if (args.size() != 1) return std::unexpected(ScriptError{"Display.SetOverdrive expects 1 bool argument", ln});
        const bool on = args[0].to_bool();
        if (auto res = env_.sysfs.set_hardware_switch(HardwareSwitch::Overdrive, on); !res) {
          return std::unexpected(ScriptError{res.error(), ln});
        }
        return ScriptValue{on};
      }
      if (m == "powerled") {
        return ScriptValue{static_cast<std::int64_t>(env_.sysfs.read_power_led().brightness)};
      }
      if (m == "setpowerled") {
        if (auto err = env_.require_mutation(ln)) return std::unexpected(*err);
        if (args.size() != 1 || !is_numeric(args[0])) {
          return std::unexpected(ScriptError{"Display.SetPowerLed expects integer 0..255", ln});
        }
        const int v = static_cast<int>(as_double(args[0]));
        if (v < 0 || v > 255) return std::unexpected(ScriptError{"power LED value out of range 0..255", ln});
        if (auto res = env_.sysfs.set_power_led(v); !res) {
          return std::unexpected(ScriptError{res.error(), ln});
        }
        return ScriptValue{static_cast<std::int64_t>(v)};
      }
      if (m == "info" || m == "summary") {
        const auto od = env_.sysfs.read_switches().overdrive;
        const auto led = env_.sysfs.read_power_led();
        return ScriptValue{std::format("overdrive={} power_led={}/{}",
            od ? (*od ? "on" : "off") : "unavailable",
            led.brightness, led.max_brightness)};
      }
      return std::unexpected(ScriptError{std::format("unknown Display member '{}'", member), ln});
    }
    if (obj == "GPU") {
      const auto g = env_.sysfs.read_snapshot().gpu;
      if (m == "mode" || m == "summary") return ScriptValue{g.mode_summary};
      if (m == "hybrid") return g.hybrid_mode ? ScriptValue{*g.hybrid_mode} : ScriptValue{};
      if (m == "count") return ScriptValue{static_cast<std::int64_t>(g.devices.size())};
      if (m == "blockers") {
        if (g.blockers.empty()) return ScriptValue{std::string("none")};
        std::string s;
        for (std::size_t i = 0; i < g.blockers.size(); ++i) {
          if (i > 0) s += ", ";
          s += std::format("{}({})", g.blockers[i].name, g.blockers[i].pid);
        }
        return ScriptValue{s};
      }
      if (m == "sethybrid") {
        if (auto err = env_.require_mutation(ln)) return std::unexpected(*err);
        if (args.size() != 1) return std::unexpected(ScriptError{"GPU.SetHybrid expects 1 bool argument", ln});
        const bool on = args[0].to_bool();
        if (auto res = env_.sysfs.set_hybrid_mode(on); !res) {
          return std::unexpected(ScriptError{res.error(), ln});
        }
        return ScriptValue{on};
      }
      if (m == "setmode") {
        if (auto err = env_.require_mutation(ln)) return std::unexpected(*err);
        if (args.size() != 1) return std::unexpected(ScriptError{"GPU.SetMode expects hybrid|discrete", ln});
        const std::string mode = to_lower_copy(args[0].to_display());
        if (mode != "hybrid" && mode != "discrete") {
          return std::unexpected(ScriptError{"invalid GPU mode (expected hybrid|discrete)", ln});
        }
        if (auto res = env_.sysfs.set_hybrid_mode(mode == "hybrid"); !res) {
          return std::unexpected(ScriptError{res.error(), ln});
        }
        return ScriptValue{mode};
      }
      return std::unexpected(ScriptError{std::format("unknown GPU member '{}'", member), ln});
    }
    if (obj == "Switch") {
      if (m == "get") {
        if (args.size() != 1) return std::unexpected(ScriptError{"Switch.Get expects switch name", ln});
        const auto sw = parse_hardware_switch(args[0].to_display());
        if (!sw) return std::unexpected(ScriptError{"unknown hardware switch", ln});
        const auto st = env_.sysfs.read_switches();
        std::optional<bool> val;
        switch (*sw) {
          case HardwareSwitch::FnLock: val = st.fn_lock; break;
          case HardwareSwitch::Touchpad: val = st.touchpad; break;
          case HardwareSwitch::CameraPower: val = st.camera_power; break;
          case HardwareSwitch::UsbCharging: val = st.usb_charging; break;
          case HardwareSwitch::Overdrive: val = st.overdrive; break;
        }
        return val ? ScriptValue{*val} : ScriptValue{};
      }
      if (m == "set") {
        if (auto err = env_.require_mutation(ln)) return std::unexpected(*err);
        if (args.size() != 2) return std::unexpected(ScriptError{"Switch.Set expects (name, bool)", ln});
        const auto sw = parse_hardware_switch(args[0].to_display());
        if (!sw) return std::unexpected(ScriptError{"unknown hardware switch", ln});
        const bool on = args[1].to_bool();
        if (auto res = env_.sysfs.set_hardware_switch(*sw, on); !res) {
          return std::unexpected(ScriptError{res.error(), ln});
        }
        return ScriptValue{on};
      }
      return std::unexpected(ScriptError{std::format("unknown Switch member '{}'", member), ln});
    }
    if (obj == "Power") {
      if (m == "limits" || m == "summary") return ScriptValue{format_power_limits_human(env_.sysfs.read_power_limits())};
      if (m == "json") return ScriptValue{to_json(env_.sysfs.read_power_limits())};
      if (m == "setlimit") {
        if (auto err = env_.require_mutation(ln)) return std::unexpected(*err);
        if (args.size() != 2 || !is_numeric(args[1])) {
          return std::unexpected(ScriptError{"Power.SetLimit expects (attr, int)", ln});
        }
        const std::string attr = args[0].to_display();
        if (!is_valid_power_limit_attr_name(attr)) {
          return std::unexpected(ScriptError{"invalid or disallowed power limit attribute", ln});
        }
        const int v = static_cast<int>(as_double(args[1]));
        if (v < 0 || v > 10000) return std::unexpected(ScriptError{"power limit out of range 0..10000", ln});
        if (auto res = env_.sysfs.set_power_limit(attr, v); !res) {
          return std::unexpected(ScriptError{res.error(), ln});
        }
        return ScriptValue{static_cast<std::int64_t>(v)};
      }
      return std::unexpected(ScriptError{std::format("unknown Power member '{}'", member), ln});
    }
    if (obj == "Automation") {
      auto cfg = load_automation_config();
      if (m == "enabled") return ScriptValue{cfg.enabled};
      if (m == "pollinterval") return ScriptValue{static_cast<std::int64_t>(cfg.poll_interval_ms)};
      if (m == "status" || m == "summary") {
        return ScriptValue{std::format("enabled={} poll_ms={} on_ac={} on_battery={}",
            cfg.enabled ? "true" : "false", cfg.poll_interval_ms,
            cfg.on_ac.power_mode ? to_string(*cfg.on_ac.power_mode) : "-",
            cfg.on_battery.power_mode ? to_string(*cfg.on_battery.power_mode) : "-")};
      }
      if (m == "reload") {
        if (auto err = env_.require_mutation(ln)) return std::unexpected(*err);
        env_.reload_requested = true;
        return ScriptValue{true};
      }
      if (m == "setenabled") {
        if (auto err = env_.require_mutation(ln)) return std::unexpected(*err);
        if (args.size() != 1) return std::unexpected(ScriptError{"Automation.SetEnabled expects 1 bool argument", ln});
        cfg.enabled = args[0].to_bool();
        const auto path = automation_config_path();
        if (auto saved = save_automation_config(cfg, path); !saved) {
          return std::unexpected(ScriptError{saved.error(), ln});
        }
        env_.reload_requested = true;
        return ScriptValue{cfg.enabled};
      }
      if (m == "setpollinterval") {
        if (auto err = env_.require_mutation(ln)) return std::unexpected(*err);
        if (args.size() != 1 || !is_numeric(args[0])) {
          return std::unexpected(ScriptError{"Automation.SetPollInterval expects integer 250..60000", ln});
        }
        const int ms = static_cast<int>(as_double(args[0]));
        if (ms < 250 || ms > 60000) {
          return std::unexpected(ScriptError{"poll interval out of range 250..60000", ln});
        }
        cfg.poll_interval_ms = ms;
        if (auto saved = save_automation_config(cfg, automation_config_path()); !saved) {
          return std::unexpected(ScriptError{saved.error(), ln});
        }
        env_.reload_requested = true;
        return ScriptValue{static_cast<std::int64_t>(ms)};
      }
      return std::unexpected(ScriptError{std::format("unknown Automation member '{}'", member), ln});
    }
    if (obj == "Status") {
      if (m == "json") return ScriptValue{to_json(env_.sysfs.read_snapshot())};
      if (m == "summary" || m == "snapshot" || m == "get") {
        return ScriptValue{format_status_human(env_.sysfs.read_snapshot())};
      }
      return std::unexpected(ScriptError{std::format("unknown Status member '{}'", member), ln});
    }
    return std::unexpected(ScriptError{std::format("unknown object '{}'", obj), ln});
  }

  std::expected<ScriptValue, ScriptError> call_value_method(
      const ScriptValue& base, const std::string& member,
      const std::vector<ScriptValue>& args, int ln) {
    const std::string m = to_lower_copy(member);
    if (m == "tostring") return ScriptValue{base.to_display()};
    if (m == "toupper") return ScriptValue{to_upper_copy(base.to_display())};
    if (m == "tolower") return ScriptValue{to_lower_copy(base.to_display())};
    if (m == "trim") return ScriptValue{trim_copy(base.to_display())};
    if (m == "length") return ScriptValue{static_cast<std::int64_t>(base.to_display().size())};
    if (m == "contains") {
      if (args.size() != 1) return std::unexpected(ScriptError{"Contains expects 1 argument", ln});
      return ScriptValue{base.to_display().find(args[0].to_display()) != std::string::npos};
    }
    return std::unexpected(ScriptError{std::format("unknown method '{}' on type {}", member, base.type_name()), ln});
  }

  std::expected<ScriptValue, ScriptError> eval_interpolated(std::string_view tmpl, int ln) {
    std::string out;
    std::size_t i = 0;
    while (i < tmpl.size()) {
      if (tmpl[i] == '{') {
        const auto close = tmpl.find('}', i + 1);
        if (close == std::string_view::npos) {
          return std::unexpected(ScriptError{"unterminated '{' in interpolated string", ln});
        }
        const auto inner = tmpl.substr(i + 1, close - i - 1);
        auto toks = tokenize_script(inner);
        if (!toks) return std::unexpected(ScriptError{toks.error().message, ln});
        ScriptParser sub(std::move(*toks), env_, depth_ + 1);
        auto val = sub.parse_single_expr();
        if (!val) return std::unexpected(ScriptError{val.error().message, ln});
        out += val->to_display();
        i = close + 1;
      } else {
        out.push_back(tmpl[i++]);
      }
    }
    return ScriptValue{std::move(out)};
  }

  std::expected<ScriptValue, ScriptError> parse_postfix() {
    if (cur().kind == TokKind::Ident) {
      const std::string obj = canonical_object_name(cur().text);
      if (!obj.empty() && peek(1).kind == TokKind::Dot) {
        const int ln = cur().line;
        pos_ += 2;  // obj '.'
        if (cur().kind != TokKind::Ident) {
          return std::unexpected(ScriptError{"expected member name after '.'", ln});
        }
        const std::string member = cur().text;
        ++pos_;
        std::vector<ScriptValue> args;
        if (cur().kind == TokKind::LParen) {
          auto parsed_args = parse_arg_list();
          if (!parsed_args) return std::unexpected(parsed_args.error());
          args = std::move(*parsed_args);
        }
        auto val = call_object_method(obj, member, args, ln);
        if (!val) return val;
        // Allow chaining value methods like PowerMode.Get().ToUpper()
        while (match(TokKind::Dot)) {
          if (cur().kind != TokKind::Ident) {
            return std::unexpected(ScriptError{"expected method name after '.'", cur().line});
          }
          const std::string chain_m = cur().text;
          const int cln = cur().line;
          ++pos_;
          std::vector<ScriptValue> cargs;
          if (cur().kind == TokKind::LParen) {
            auto ca = parse_arg_list();
            if (!ca) return std::unexpected(ca.error());
            cargs = std::move(*ca);
          }
          val = call_value_method(*val, chain_m, cargs, cln);
          if (!val) return val;
        }
        return val;
      }
    }
    auto val = parse_primary();
    if (!val) return val;
    while (match(TokKind::Dot)) {
      if (cur().kind != TokKind::Ident) {
        return std::unexpected(ScriptError{"expected method name after '.'", cur().line});
      }
      const std::string member = cur().text;
      const int ln = cur().line;
      ++pos_;
      std::vector<ScriptValue> args;
      if (cur().kind == TokKind::LParen) {
        auto parsed_args = parse_arg_list();
        if (!parsed_args) return std::unexpected(parsed_args.error());
        args = std::move(*parsed_args);
      }
      val = call_value_method(*val, member, args, ln);
      if (!val) return val;
    }
    return val;
  }

  std::expected<ScriptValue, ScriptError> parse_primary() {
    const Token t = cur();
    switch (t.kind) {
      case TokKind::Int:
        ++pos_;
        return ScriptValue{t.int_val};
      case TokKind::Double:
        ++pos_;
        return ScriptValue{t.dbl_val};
      case TokKind::String:
        ++pos_;
        return ScriptValue{t.text};
      case TokKind::InterpString:
        ++pos_;
        return eval_interpolated(t.text, t.line);
      case TokKind::LParen: {
        ++pos_;
        auto v = parse_or();
        if (!v) return v;
        if (!match(TokKind::RParen)) {
          return std::unexpected(ScriptError{"expected ')'", cur().line});
        }
        return v;
      }
      case TokKind::Ident: {
        ++pos_;
        if (t.text == "true") return ScriptValue{true};
        if (t.text == "false") return ScriptValue{false};
        if (t.text == "null") return ScriptValue{};
        if (cur().kind == TokKind::LParen) {
          auto args = parse_arg_list();
          if (!args) return std::unexpected(args.error());
          const std::string fn = to_lower_copy(t.text);
          if (fn == "print" || fn == "writeline") {
            std::string line;
            for (std::size_t i = 0; i < args->size(); ++i) {
              if (i > 0) line.push_back(' ');
              line += (*args)[i].to_display();
            }
            env_.emit_line(line);
            return ScriptValue{line};
          }
          if (fn == "if" || fn == "iif") {
            if (args->size() != 3) return std::unexpected(ScriptError{"If(cond, a, b) expects 3 arguments", t.line});
            return (*args)[0].to_bool() ? (*args)[1] : (*args)[2];
          }
          if (fn == "typeof") {
            if (args->size() != 1) return std::unexpected(ScriptError{"typeof expects 1 argument", t.line});
            return ScriptValue{(*args)[0].type_name()};
          }
          if (fn == "len") {
            if (args->size() != 1) return std::unexpected(ScriptError{"len expects 1 argument", t.line});
            return ScriptValue{static_cast<std::int64_t>((*args)[0].to_display().size())};
          }
          if (fn == "abs" && args->size() == 1 && is_numeric((*args)[0])) {
            return ScriptValue{std::fabs(as_double((*args)[0]))};
          }
          if (fn == "round" && args->size() == 1 && is_numeric((*args)[0])) {
            return ScriptValue{static_cast<std::int64_t>(std::llround(as_double((*args)[0])))};
          }
          if (fn == "min" && args->size() == 2 && is_numeric((*args)[0]) && is_numeric((*args)[1])) {
            return ScriptValue{std::min(as_double((*args)[0]), as_double((*args)[1]))};
          }
          if (fn == "max" && args->size() == 2 && is_numeric((*args)[0]) && is_numeric((*args)[1])) {
            return ScriptValue{std::max(as_double((*args)[0]), as_double((*args)[1]))};
          }
          return std::unexpected(ScriptError{std::format("unknown function '{}'", t.text), t.line});
        }
        if (const auto it = env_.session.vars.find(t.text); it != env_.session.vars.end()) {
          return it->second;
        }
        return std::unexpected(ScriptError{std::format("undefined variable '{}'", t.text), t.line});
      }
      default:
        return std::unexpected(ScriptError{std::format("unexpected token '{}'", t.text), t.line});
    }
  }
};

std::optional<std::expected<std::string, ScriptError>> try_exec_cli_line(
    std::string_view raw_line, int line_no, ScriptEnv& env) {
  const std::string trimmed = trim_copy(raw_line);
  if (trimmed.empty()) return std::nullopt;
  // Don't intercept object expressions, assignments, or function calls
  if (trimmed.find('.') != std::string::npos ||
      trimmed.find('(') != std::string::npos ||
      trimmed.find('=') != std::string::npos) {
    return std::nullopt;
  }
  auto tokens = split_ws(trimmed);
  if (tokens.empty()) return std::nullopt;
  if (tokens[0] == "llt") {
    tokens.erase(tokens.begin());
    if (tokens.empty()) {
      return std::unexpected(ScriptError{"empty llt command", line_no});
    }
  }
  const std::string verb = to_lower_copy(tokens[0]);
  if (verb == "reset" && tokens.size() == 1) {
    env.session.reset();
    return std::string("session reset");
  }
  if (verb == "vars" && tokens.size() == 1) {
    if (env.session.vars.empty()) return std::string("(no bound variables)");
    std::string out;
    for (const auto& [k, v] : env.session.vars) {
      if (!out.empty()) out.push_back('\n');
      out += std::format("{} ({}) = {}", k, v.type_name(), v.to_display());
    }
    return out;
  }
  if (verb == "help" && tokens.size() == 1) {
    return std::string(
        "Objects: PowerMode (.Get .Set .Available .IsQuiet .IsBalanced .IsPerformance .IsExtreme), "
        "Battery (.Capacity .Status .PowerWatts .VoltageVolts .Temp .Cycles .Health .AcOnline "
        ".Conservation .SetConservation .RapidCharge .SetRapidCharge .Thresholds .SetThresholds), "
        "RGB (.Brightness .MaxBrightness .SetBrightness .SetPreset .Zones .SetZones), "
        "Fan (.Temps .Rpms .Rpm .MaxTemp .SupportsCustomCurve .SetCurve), "
        "Display (.Overdrive .SetOverdrive .PowerLed .SetPowerLed .Info), "
        "GPU (.Mode .Hybrid .Count .Blockers .SetHybrid .SetMode), "
        "Switch (.Get .Set), Power (.Limits .Json .SetLimit), "
        "Automation (.Enabled .SetEnabled .PollInterval .SetPollInterval .Status .Reload), "
        "Status (.Json .Summary), Print/Console.WriteLine.\n"
        "Meta: vars | reset | help. CLI: status | fans | power | mode | gpu | battery | kbd | set.");
  }
  if (verb == "status") {
    if (tokens.size() == 2 && tokens[1] == "--json") {
      return to_json(env.sysfs.read_snapshot());
    }
    if (tokens.size() == 1) return format_status_human(env.sysfs.read_snapshot());
    return std::unexpected(ScriptError{"usage: status [--json]", line_no});
  }
  if (verb == "fans") {
    if (tokens.size() == 2 && tokens[1] == "--json") {
      return to_json(env.sysfs.read_thermals());
    }
    if (tokens.size() == 1) return format_fans_human(env.sysfs.read_thermals());
    return std::unexpected(ScriptError{"usage: fans [--json]", line_no});
  }
  if (verb == "power") {
    if (tokens.size() == 1) return format_power_limits_human(env.sysfs.read_power_limits());
    if (tokens.size() == 2 && tokens[1] == "--json") return to_json(env.sysfs.read_power_limits());
    if (tokens.size() == 4 && to_lower_copy(tokens[1]) == "set") {
      if (auto err = env.require_mutation(line_no)) return std::unexpected(*err);
      if (!is_valid_power_limit_attr_name(tokens[2])) {
        return std::unexpected(ScriptError{"invalid power limit attribute", line_no});
      }
      const auto v = parse_int_strict(tokens[3], 0, 10000);
      if (!v) return std::unexpected(ScriptError{"invalid power limit value", line_no});
      if (auto res = env.sysfs.set_power_limit(tokens[2], *v); !res) {
        return std::unexpected(ScriptError{res.error(), line_no});
      }
      return std::format("{}={}", tokens[2], *v);
    }
    return std::unexpected(ScriptError{"usage: power [--json] | power set <attr> <value>", line_no});
  }
  if (verb == "mode") {
    if (tokens.size() == 1) return std::string(to_string(env.sysfs.read_snapshot().power_mode));
    if (tokens.size() == 2) {
      if (auto err = env.require_mutation(line_no)) return std::unexpected(*err);
      const auto mode = parse_power_mode(tokens[1]);
      if (!mode || *mode == PowerMode::Unknown) {
        return std::unexpected(ScriptError{"invalid power mode", line_no});
      }
      if (auto res = env.sysfs.set_power_mode(*mode); !res) {
        return std::unexpected(ScriptError{res.error(), line_no});
      }
      return std::format("power_mode={}", to_string(*mode));
    }
    return std::unexpected(ScriptError{"usage: mode [quiet|balanced|performance|extreme|custom]", line_no});
  }
  if (verb == "gpu") {
    if (tokens.size() == 1) return env.sysfs.read_snapshot().gpu.mode_summary;
    if (tokens.size() == 2 && (tokens[1] == "hybrid" || tokens[1] == "discrete")) {
      if (auto err = env.require_mutation(line_no)) return std::unexpected(*err);
      if (auto res = env.sysfs.set_hybrid_mode(tokens[1] == "hybrid"); !res) {
        return std::unexpected(ScriptError{res.error(), line_no});
      }
      return std::format("gpu={}", tokens[1]);
    }
    return std::unexpected(ScriptError{"usage: gpu [hybrid|discrete]", line_no});
  }
  if (verb == "battery") {
    if (tokens.size() == 1) {
      const auto b = env.sysfs.read_snapshot().battery;
      return std::format("capacity={}% status={} conservation={} rapid_charge={}",
          b.capacity_pct, b.status,
          b.conservation_mode ? (*b.conservation_mode ? "on" : "off") : "unavailable",
          b.rapid_charge ? (*b.rapid_charge ? "on" : "off") : "unavailable");
    }
    if (tokens.size() == 3 && (tokens[1] == "conservation" || tokens[1] == "rapid-charge")) {
      if (auto err = env.require_mutation(line_no)) return std::unexpected(*err);
      const auto on = parse_on_off(tokens[2]);
      if (!on) return std::unexpected(ScriptError{"expected on|off", line_no});
      const auto res = (tokens[1] == "conservation") ? env.sysfs.set_conservation_mode(*on)
                                                     : env.sysfs.set_rapid_charge(*on);
      if (!res) return std::unexpected(ScriptError{res.error(), line_no});
      return std::format("{}={}", tokens[1], *on ? "on" : "off");
    }
    if (tokens.size() == 4 && tokens[1] == "threshold") {
      if (auto err = env.require_mutation(line_no)) return std::unexpected(*err);
      const auto s = parse_int_strict(tokens[2], 0, 99);
      const auto e = parse_int_strict(tokens[3], 1, 100);
      if (!s || !e || *s >= *e) {
        return std::unexpected(ScriptError{"invalid charge thresholds (0<=start<end<=100)", line_no});
      }
      if (auto res = env.sysfs.set_charge_thresholds(*s, *e); !res) {
        return std::unexpected(ScriptError{res.error(), line_no});
      }
      return std::format("charge_thresholds={},{}", *s, *e);
    }
    return std::unexpected(ScriptError{"invalid battery command", line_no});
  }
  if (verb == "set" && tokens.size() == 3) {
    if (auto err = env.require_mutation(line_no)) return std::unexpected(*err);
    const auto sw = parse_hardware_switch(tokens[1]);
    const auto on = parse_on_off(tokens[2]);
    if (!sw) return std::unexpected(ScriptError{"unknown hardware switch", line_no});
    if (!on) return std::unexpected(ScriptError{"expected on|off", line_no});
    if (auto res = env.sysfs.set_hardware_switch(*sw, *on); !res) {
      return std::unexpected(ScriptError{res.error(), line_no});
    }
    return std::format("{}={}", to_cli_name(*sw), *on ? "on" : "off");
  }
  if (verb == "kbd") {
    if (tokens.size() == 1) {
      const auto k = env.sysfs.read_keyboard();
      return std::format("available={} brightness={} max_brightness={}",
                         k.available ? "true" : "false", k.brightness, k.max_brightness);
    }
    if (tokens.size() == 2) {
      if (auto err = env.require_mutation(line_no)) return std::unexpected(*err);
      const std::string arg = to_lower_copy(tokens[1]);
      std::expected<void, std::string> res;
      if (arg == "off") res = env.sysfs.set_kbd_preset(KbdPreset::Off);
      else if (arg == "low") res = env.sysfs.set_kbd_preset(KbdPreset::Low);
      else if (arg == "high") res = env.sysfs.set_kbd_preset(KbdPreset::High);
      else if (const auto num = parse_int_strict(arg, 0, 255)) res = env.sysfs.set_kbd_brightness(*num);
      else return std::unexpected(ScriptError{"invalid kbd value (expected off|low|high|0..255)", line_no});
      if (!res) return std::unexpected(ScriptError{res.error(), line_no});
      return std::format("kbd={}", arg);
    }
    if (tokens.size() == 6 && tokens[1] == "rgb") {
      if (auto err = env.require_mutation(line_no)) return std::unexpected(*err);
      std::array<RgbColor, 4> zones{};
      for (std::size_t i = 0; i < 4; ++i) {
        const auto c = parse_hex_rgb(tokens[2 + i]);
        if (!c) return std::unexpected(ScriptError{"invalid RRGGBB hex color", line_no});
        zones[i] = *c;
      }
      if (auto res = env.sysfs.set_kbd_rgb_zones(zones); !res) {
        return std::unexpected(ScriptError{res.error(), line_no});
      }
      return std::string("kbd_rgb=updated");
    }
    return std::unexpected(ScriptError{"invalid kbd command", line_no});
  }
  return std::nullopt;
}

}  // namespace

ScriptEvalResult evaluate_script(ScriptSession& session, std::string_view code,
                                 const SysfsBackend& sysfs, bool allow_mutations) {
  ScriptEvalResult result;
  if (code.size() > kMaxScriptBytes) {
    result.error = "script exceeds maximum size (8192 bytes)";
    result.error_line = 1;
    result.vars_json = session.vars_json();
    return result;
  }

  ScriptEnv env{session, sysfs, allow_mutations, {}, false, 0};
  ++session.eval_count;

  // Group multi-line input: execute bare CLI lines individually when brace/paren depth == 0,
  // and accumulate expression/script chunks to preserve multi-line blocks and exact line numbers.
  std::vector<std::string> lines;
  std::size_t start = 0;
  while (start <= code.size()) {
    const auto nl = code.find('\n', start);
    std::string_view line = nl == std::string_view::npos ? code.substr(start) : code.substr(start, nl - start);
    if (!line.empty() && line.back() == '\r') line.remove_suffix(1);
    lines.emplace_back(line);
    if (nl == std::string_view::npos) break;
    start = nl + 1;
  }

  std::string expr_buf;
  int expr_start_line = 1;
  ScriptValue last_val;
  bool had_value = false;

  auto flush_expr = [&]() -> std::optional<ScriptError> {
    if (trim_copy(expr_buf).empty()) {
      expr_buf.clear();
      return std::nullopt;
    }
    auto toks = tokenize_script(expr_buf);
    if (!toks) {
      return ScriptError{toks.error().message, expr_start_line + toks.error().line - 1};
    }
    ScriptParser parser(std::move(*toks), env);
    auto r = parser.run_all();
    if (!r) {
      return ScriptError{r.error().message, expr_start_line + r.error().line - 1};
    }
    last_val = std::move(*r);
    had_value = true;
    expr_buf.clear();
    return std::nullopt;
  };

  int brace_depth = 0;
  int paren_depth = 0;
  for (std::size_t idx = 0; idx < lines.size(); ++idx) {
    const int line_no = static_cast<int>(idx) + 1;
    const std::string& line = lines[idx];
    const std::string trimmed = trim_copy(line);
    if (trimmed.empty() || trimmed.starts_with("//") || trimmed.starts_with('#')) {
      if (!expr_buf.empty()) expr_buf.push_back('\n');
      continue;
    }
    if (brace_depth == 0 && paren_depth == 0 && trim_copy(expr_buf).empty()) {
      if (auto cli_res = try_exec_cli_line(trimmed, line_no, env)) {
        if (!*cli_res) {
          result.ok = false;
          result.error = cli_res->error().message;
          result.error_line = cli_res->error().line;
          result.output = env.output;
          result.vars_json = session.vars_json();
          return result;
        }
        env.emit_line(**cli_res);
        last_val = ScriptValue{**cli_res};
        had_value = true;
        continue;
      }
    }
    if (trim_copy(expr_buf).empty()) {
      expr_start_line = line_no;
      expr_buf.clear();
    } else {
      expr_buf.push_back('\n');
    }
    expr_buf += line;
    bool in_q = false;
    char qch = '\0';
    for (std::size_t k = 0; k < line.size(); ++k) {
      const char ch = line[k];
      if (in_q) {
        if (ch == '\\' && k + 1 < line.size()) {
          ++k;
          continue;
        }
        if (ch == qch) in_q = false;
        continue;
      }
      if (ch == '"' || ch == '\'') {
        in_q = true;
        qch = ch;
      } else if (ch == '{') {
        ++brace_depth;
      } else if (ch == '}') {
        brace_depth = std::max(0, brace_depth - 1);
      } else if (ch == '(') {
        ++paren_depth;
      } else if (ch == ')') {
        paren_depth = std::max(0, paren_depth - 1);
      }
    }
    if (brace_depth == 0 && paren_depth == 0 && idx + 1 < lines.size()) {
      const std::string next_trim = trim_copy(lines[idx + 1]);
      if (!next_trim.starts_with("else")) {
        if (auto err = flush_expr()) {
          result.ok = false;
          result.error = err->message;
          result.error_line = err->line;
          result.output = env.output;
          result.vars_json = session.vars_json();
          return result;
        }
      }
    }
  }

  if (auto err = flush_expr()) {
    result.ok = false;
    result.error = err->message;
    result.error_line = err->line;
    result.output = env.output;
    result.vars_json = session.vars_json();
    return result;
  }

  result.ok = true;
  result.output = env.output;
  result.value = had_value ? last_val.to_display() : "";
  result.vars_json = session.vars_json();
  result.reload_requested = env.reload_requested;
  return result;
}

bool is_ipc_mutation(IpcCommandKind kind) noexcept {
  switch (kind) {
    case IpcCommandKind::Ping:
    case IpcCommandKind::Status:
    case IpcCommandKind::Fans:
    case IpcCommandKind::Power:
    case IpcCommandKind::MacroStatus:
    case IpcCommandKind::GetSmartFn:
    case IpcCommandKind::ScriptVars:
    case IpcCommandKind::ScriptEval:
    case IpcCommandKind::ScriptReset:
      return false;
    case IpcCommandKind::SetMode:
    case IpcCommandKind::SetConservation:
    case IpcCommandKind::SetHybridMode:
    case IpcCommandKind::SetRapidCharge:
    case IpcCommandKind::SetSwitch:
    case IpcCommandKind::SetKbd:
    case IpcCommandKind::SetKbdRgb:
    case IpcCommandKind::SetFanCurve:
    case IpcCommandKind::SetPowerLimit:
    case IpcCommandKind::SetChargeThreshold:
    case IpcCommandKind::SetPowerLed:
    case IpcCommandKind::SetAutomation:
    case IpcCommandKind::ReloadConfig:
    case IpcCommandKind::MacroRecordStart:
    case IpcCommandKind::MacroRecordPoll:
    case IpcCommandKind::MacroRecordStop:
    case IpcCommandKind::MacroPlay:
    case IpcCommandKind::MacroStop:
    case IpcCommandKind::SetSmartFn:
      return true;
  }
  return true;
}

bool is_peer_authorized_for_mutation(const IpcPeerCred& peer, const IpcAuthPolicy& policy) {
  if (peer.uid == 0) {
    return true;
  }
  if (policy.daemon_uid != 0 && peer.uid == policy.daemon_uid) {
    return true;
  }
  if (!policy.allow_group_members) {
    return false;
  }

  std::vector<gid_t> allowed_gids;
  for (const char* gname : {"legion", "plugdev", "sudo", "wheel"}) {
    if (const auto gid = lookup_group_gid(gname)) {
      allowed_gids.push_back(*gid);
    }
  }
  if (allowed_gids.empty()) {
    return false;
  }
  const gid_t peer_gid = static_cast<gid_t>(peer.gid);
  if (std::ranges::find(allowed_gids, peer_gid) != allowed_gids.end()) {
    return true;
  }

  long pw_len = ::sysconf(_SC_GETPW_R_SIZE_MAX);
  if (pw_len <= 0) {
    pw_len = 4096;
  }
  std::vector<char> pw_buf(static_cast<std::size_t>(pw_len));
  passwd pwd{};
  passwd* pw_res = nullptr;
  while (::getpwuid_r(static_cast<uid_t>(peer.uid), &pwd, pw_buf.data(), pw_buf.size(), &pw_res) == ERANGE) {
    pw_buf.resize(pw_buf.size() * 2);
  }
  if (pw_res == nullptr || pw_res->pw_name == nullptr) {
    return false;
  }

  int ngroups = 16;
  std::vector<gid_t> groups(static_cast<std::size_t>(ngroups));
  if (::getgrouplist(pw_res->pw_name, peer_gid, groups.data(), &ngroups) == -1) {
    if (ngroups <= 0) {
      return false;
    }
    groups.resize(static_cast<std::size_t>(ngroups));
    if (::getgrouplist(pw_res->pw_name, peer_gid, groups.data(), &ngroups) == -1) {
      return false;
    }
  }
  groups.resize(static_cast<std::size_t>(ngroups));
  for (const gid_t g : groups) {
    if (std::ranges::find(allowed_gids, g) != allowed_gids.end()) {
      return true;
    }
  }
  return false;
}

fs::path default_socket_path() {
  if (const char* env_sock = std::getenv("LLT_SOCKET_PATH");
      env_sock != nullptr && *env_sock != '\0') {
    return fs::path(env_sock);
  }
  return "/run/lenovo-legion-toolkit.sock";
}

bool contains_unsafe_chars(std::string_view text) noexcept {
  if (text.find("..") != std::string_view::npos) {
    return true;
  }
  for (unsigned char ch : text) {
    if (ch < 0x20 || ch == 0x7f) {
      return true;
    }
    switch (ch) {
      case '/':
      case '\\':
      case ';':
      case '|':
      case '&':
      case '$':
      case '`':
      case '>':
      case '<':
      case '(':
      case ')':
      case '{':
      case '}':
      case '\'':
      case '"':
        return true;
      default:
        break;
    }
  }
  return false;
}

std::expected<IpcCommand, std::string> parse_and_validate_ipc_request(std::string_view line) {
  if (line.size() > kMaxIpcLineBytes) {
    return std::unexpected("request exceeds maximum size");
  }
  const std::string clean = trim_copy(line);
  if (clean.empty()) {
    return std::unexpected("empty request");
  }
  if (contains_unsafe_chars(clean)) {
    return std::unexpected("rejected unsafe characters or path traversal");
  }

  const auto tokens = split_ws(clean);
  if (tokens.empty()) {
    return std::unexpected("empty command");
  }

  const std::string verb = to_upper_copy(tokens[0]);
  IpcCommand cmd;

  if (verb == "PING" && tokens.size() == 1) {
    cmd.kind = IpcCommandKind::Ping;
    return cmd;
  }
  if (verb == "STATUS" && tokens.size() == 1) {
    cmd.kind = IpcCommandKind::Status;
    return cmd;
  }
  if (verb == "FANS" && tokens.size() == 1) {
    cmd.kind = IpcCommandKind::Fans;
    return cmd;
  }
  if (verb == "POWER" && tokens.size() == 1) {
    cmd.kind = IpcCommandKind::Power;
    return cmd;
  }
  if (verb == "SET_AUTOMATION" && tokens.size() == 11) {
    // Fixed-width, typed fields only. Never accept a path or raw INI over IPC.
    auto number = [](const std::string& s, int low, int high) -> std::optional<int> {
      int n{};
      const auto [end, ec] = std::from_chars(s.data(), s.data() + s.size(), n);
      if (ec != std::errc{} || end != s.data() + s.size() || n < low || n > high) return {};
      return n;
    };
    auto profile = [&](AutomationProfile& p, std::size_t i) {
      if (tokens[i] != "-") {
        p.power_mode = parse_power_mode(tokens[i]);
        if (!p.power_mode || *p.power_mode == PowerMode::Unknown) return false;
      }
      if (tokens[i + 1] != "-" && !(p.kbd_brightness = number(tokens[i + 1], 0, 255))) return false;
      if (tokens[i + 2] != "-" && !(p.overdrive = parse_on_off(tokens[i + 2]))) return false;
      if (tokens[i + 3] != "-" && !(p.conservation_mode = parse_on_off(tokens[i + 3]))) return false;
      return true;
    };
    const auto enabled = parse_on_off(tokens[1]);
    const auto interval = number(tokens[2], 250, 60000);
    if (!enabled || !interval || !profile(cmd.automation.on_ac, 3) ||
        !profile(cmd.automation.on_battery, 7)) {
      return std::unexpected("invalid automation profile");
    }
    cmd.kind = IpcCommandKind::SetAutomation;
    cmd.automation.enabled = *enabled;
    cmd.automation.poll_interval_ms = *interval;
    return cmd;
  }
  if (verb == "RELOAD_CONFIG" && tokens.size() == 1) {
    cmd.kind = IpcCommandKind::ReloadConfig;
    return cmd;
  }
  if (verb == "SET_MODE" && tokens.size() == 2) {
    const auto mode = parse_power_mode(tokens[1]);
    if (!mode || *mode == PowerMode::Unknown) {
      return std::unexpected("invalid power mode");
    }
    cmd.kind = IpcCommandKind::SetMode;
    cmd.mode = *mode;
    return cmd;
  }
  if (verb == "SET_CONSERVATION" && tokens.size() == 2) {
    const auto val = parse_on_off(tokens[1]);
    if (!val) {
      return std::unexpected("invalid conservation mode value (expected on|off)");
    }
    cmd.kind = IpcCommandKind::SetConservation;
    cmd.toggle = *val;
    return cmd;
  }
  if (verb == "SET_HYBRID_MODE" && tokens.size() == 2) {
    const auto val = parse_on_off(tokens[1]);
    if (!val) {
      return std::unexpected("invalid hybrid-mode value (expected on|off)");
    }
    cmd.kind = IpcCommandKind::SetHybridMode;
    cmd.toggle = *val;
    return cmd;
  }
  if (verb == "SET_RAPID_CHARGE" && tokens.size() == 2) {
    const auto val = parse_on_off(tokens[1]);
    if (!val) {
      return std::unexpected("invalid rapid-charge value (expected on|off)");
    }
    cmd.kind = IpcCommandKind::SetRapidCharge;
    cmd.toggle = *val;
    return cmd;
  }
  if (verb == "SET_SWITCH" && tokens.size() == 3) {
    const auto sw = parse_hardware_switch(tokens[1]);
    const auto val = parse_on_off(tokens[2]);
    if (!sw) {
      return std::unexpected("unknown hardware switch");
    }
    if (!val) {
      return std::unexpected("invalid switch state (expected on|off)");
    }
    cmd.kind = IpcCommandKind::SetSwitch;
    cmd.hw_switch = *sw;
    cmd.toggle = *val;
    return cmd;
  }
  if (verb == "SET_KBD" && tokens.size() == 2) {
    const std::string arg = to_lower_copy(tokens[1]);
    cmd.kind = IpcCommandKind::SetKbd;
    if (arg == "off") {
      cmd.kbd_preset = KbdPreset::Off;
      return cmd;
    }
    if (arg == "low") {
      cmd.kbd_preset = KbdPreset::Low;
      return cmd;
    }
    if (arg == "high") {
      cmd.kbd_preset = KbdPreset::High;
      return cmd;
    }
    int num = 0;
    const auto [ptr, ec] = std::from_chars(arg.data(), arg.data() + arg.size(), num);
    if (ec != std::errc{} || ptr != arg.data() + arg.size() || num < 0 || num > 255) {
      return std::unexpected("invalid kbd value (expected off|low|high|0..255)");
    }
    cmd.kbd_value = num;
    return cmd;
  }
  if (verb == "SET_KBD_RGB" && tokens.size() == 5) {
    cmd.kind = IpcCommandKind::SetKbdRgb;
    for (std::size_t i = 0; i < 4; ++i) {
      const auto c = parse_hex_rgb(tokens[i + 1]);
      if (!c) {
        return std::unexpected("invalid RRGGBB hex color for zone");
      }
      cmd.kbd_zones[i] = *c;
    }
    return cmd;
  }
  if (verb == "SET_FAN_CURVE" && tokens.size() == 3) {
    int fan_idx = 0;
    const auto [p1, ec1] =
        std::from_chars(tokens[1].data(), tokens[1].data() + tokens[1].size(), fan_idx);
    if (ec1 != std::errc{} || p1 != tokens[1].data() + tokens[1].size() ||
        (fan_idx != 1 && fan_idx != 2)) {
      return std::unexpected("fan index must be 1 or 2");
    }
    cmd.kind = IpcCommandKind::SetFanCurve;
    cmd.fan_index = fan_idx;

    std::istringstream css(tokens[2]);
    std::string pair;
    while (std::getline(css, pair, ',')) {
      const auto colon = pair.find(':');
      if (colon == std::string::npos) {
        return std::unexpected("invalid fan curve point (expected temp:value)");
      }
      int temp = 0;
      int val = 0;
      const std::string_view ts(pair.data(), colon);
      const std::string_view vs(pair.data() + colon + 1, pair.size() - colon - 1);
      const auto [pt, et] = std::from_chars(ts.data(), ts.data() + ts.size(), temp);
      const auto [pv, ev] = std::from_chars(vs.data(), vs.data() + vs.size(), val);
      if (et != std::errc{} || pt != ts.data() + ts.size() ||
          ev != std::errc{} || pv != vs.data() + vs.size()) {
        return std::unexpected("non-numeric fan curve point");
      }
      if (temp < 0 || temp > 110 || val < 0 || val > 10000) {
        return std::unexpected("fan curve point out of safe range");
      }
      cmd.fan_curve.push_back(FanCurvePoint{temp, val});
    }
    if (cmd.fan_curve.empty() || cmd.fan_curve.size() > 10) {
      return std::unexpected("fan curve must contain 1..10 points");
    }
    return cmd;
  }
  if (verb == "SET_POWER_LIMIT" && tokens.size() == 3) {
    if (!is_valid_power_limit_attr_name(tokens[1])) {
      return std::unexpected("invalid or disallowed power limit attribute");
    }
    int val = 0;
    const auto [ptr, ec] =
        std::from_chars(tokens[2].data(), tokens[2].data() + tokens[2].size(), val);
    if (ec != std::errc{} || ptr != tokens[2].data() + tokens[2].size() || val < 0 || val > 10000) {
      return std::unexpected("invalid power limit integer value");
    }
    cmd.kind = IpcCommandKind::SetPowerLimit;
    cmd.power_attr = tokens[1];
    cmd.power_value = val;
    return cmd;
  }
  if (verb == "SET_CHARGE_THRESHOLD" && tokens.size() == 3) {
    int start_pct = 0;
    int end_pct = 0;
    const auto [p1, ec1] =
        std::from_chars(tokens[1].data(), tokens[1].data() + tokens[1].size(), start_pct);
    const auto [p2, ec2] =
        std::from_chars(tokens[2].data(), tokens[2].data() + tokens[2].size(), end_pct);
    if (ec1 != std::errc{} || p1 != tokens[1].data() + tokens[1].size() ||
        ec2 != std::errc{} || p2 != tokens[2].data() + tokens[2].size() ||
        start_pct < 0 || start_pct > 99 || end_pct < 1 || end_pct > 100 ||
        start_pct >= end_pct) {
      return std::unexpected("invalid charge thresholds (expected 0<=start<end<=100)");
    }
    cmd.kind = IpcCommandKind::SetChargeThreshold;
    cmd.charge_start = start_pct;
    cmd.charge_end = end_pct;
    return cmd;
  }
  if (verb == "SET_POWER_LED" && tokens.size() == 2) {
    const std::string arg = to_lower_copy(tokens[1]);
    cmd.kind = IpcCommandKind::SetPowerLed;
    if (arg == "on") {
      cmd.power_led_value = -1;
      return cmd;
    }
    if (arg == "off") {
      cmd.power_led_value = 0;
      return cmd;
    }
    int val = 0;
    const auto [ptr, ec] = std::from_chars(arg.data(), arg.data() + arg.size(), val);
    if (ec != std::errc{} || ptr != arg.data() + arg.size() || val < 0 || val > 255) {
      return std::unexpected("invalid power LED value (expected on|off|0..255)");
    }
    cmd.power_led_value = val;
    return cmd;
  }
  if (verb == "SCRIPT_EVAL" && tokens.size() == 3) {
    if (!is_valid_session_id(tokens[1])) {
      return std::unexpected("invalid script session id");
    }
    const auto decoded = base64url_decode(tokens[2]);
    if (!decoded) {
      return std::unexpected(decoded.error());
    }
    if (decoded->size() > kMaxScriptBytes) {
      return std::unexpected("script exceeds maximum size");
    }
    cmd.kind = IpcCommandKind::ScriptEval;
    cmd.session_id = tokens[1];
    cmd.script_code = *decoded;
    return cmd;
  }
  if (verb == "SCRIPT_RESET" && tokens.size() == 2) {
    if (!is_valid_session_id(tokens[1])) {
      return std::unexpected("invalid script session id");
    }
    cmd.kind = IpcCommandKind::ScriptReset;
    cmd.session_id = tokens[1];
    return cmd;
  }
  if (verb == "SCRIPT_VARS" && tokens.size() == 2) {
    if (!is_valid_session_id(tokens[1])) {
      return std::unexpected("invalid script session id");
    }
    cmd.kind = IpcCommandKind::ScriptVars;
    cmd.session_id = tokens[1];
    return cmd;
  }
  if (verb == "MACRO_STATUS" && tokens.size() == 1) {
    cmd.kind = IpcCommandKind::MacroStatus;
    return cmd;
  }
  if (verb == "MACRO_RECORD_START" && tokens.size() == 2) {
    const std::string src = to_lower_copy(tokens[1]);
    if (src == "kbd" || src == "keyboard") cmd.macro_sources = 1;
    else if (src == "mouse" || src == "pointer") cmd.macro_sources = 2;
    else if (src == "all" || src == "both") cmd.macro_sources = 3;
    else return std::unexpected("invalid macro source (expected kbd|mouse|all)");
    cmd.kind = IpcCommandKind::MacroRecordStart;
    return cmd;
  }
  if (verb == "MACRO_RECORD_POLL" && tokens.size() == 1) {
    cmd.kind = IpcCommandKind::MacroRecordPoll;
    return cmd;
  }
  if (verb == "MACRO_RECORD_STOP" && tokens.size() == 1) {
    cmd.kind = IpcCommandKind::MacroRecordStop;
    return cmd;
  }
  if (verb == "MACRO_PLAY" && (tokens.size() == 4 || tokens.size() == 5)) {
    const auto rep = parse_int_strict(tokens[1], 1, 100);
    const auto ign = parse_int_strict(tokens[2], 0, 1);
    std::optional<int> intr = 0;
    const std::size_t payload_idx = (tokens.size() == 5) ? 4 : 3;
    if (tokens.size() == 5) {
      intr = parse_int_strict(tokens[3], 0, 1);
    }
    if (!rep || !ign || !intr) {
      return std::unexpected("invalid macro play parameters (expected repeat 1..100, ignore 0|1 [, interrupt 0|1])");
    }
    const auto decoded = base64url_decode(tokens[payload_idx]);
    if (!decoded) {
      return std::unexpected(decoded.error());
    }
    const auto events = decode_and_validate_macro_events(*decoded);
    if (!events) {
      return std::unexpected(events.error());
    }
    cmd.kind = IpcCommandKind::MacroPlay;
    cmd.macro_repeat = *rep;
    cmd.macro_ignore_delay = (*ign == 1);
    cmd.macro_interrupt_on_other_key = (*intr == 1);
    cmd.macro_events = *events;
    return cmd;
  }
  if (verb == "MACRO_STOP" && tokens.size() == 1) {
    cmd.kind = IpcCommandKind::MacroStop;
    return cmd;
  }
  if (verb == "GET_SMART_FN" && tokens.size() == 1) {
    cmd.kind = IpcCommandKind::GetSmartFn;
    return cmd;
  }
  if (verb == "SET_SMART_FN" && tokens.size() == 2) {
    const auto mode = parse_int_strict(tokens[1], 0, 3);
    if (!mode) {
      return std::unexpected("invalid smart fn mode (expected 0..3)");
    }
    cmd.kind = IpcCommandKind::SetSmartFn;
    cmd.smart_fn_mode = *mode;
    return cmd;
  }

  return std::unexpected("unknown command or invalid argument count");
}

std::string execute_ipc_command(const IpcCommand& cmd, const SysfsBackend& sysfs) {
  switch (cmd.kind) {
    case IpcCommandKind::Ping:
      return R"({"ok":true,"pong":true})";
    case IpcCommandKind::Status:
      return std::format("{{\"ok\":true,\"snapshot\":{}}}", to_json(sysfs.read_snapshot()));
    case IpcCommandKind::Fans:
      return std::format("{{\"ok\":true,\"thermals\":{}}}", to_json(sysfs.read_thermals()));
    case IpcCommandKind::SetMode: {
      if (const auto res = sysfs.set_power_mode(cmd.mode); !res) {
        return make_error_json(res.error());
      }
      return std::format("{{\"ok\":true,\"power_mode\":\"{}\"}}", to_string(cmd.mode));
    }
    case IpcCommandKind::SetConservation: {
      if (const auto res = sysfs.set_conservation_mode(cmd.toggle); !res) {
        return make_error_json(res.error());
      }
      return std::format("{{\"ok\":true,\"conservation_mode\":{}}}",
                         cmd.toggle ? "true" : "false");
    }
    case IpcCommandKind::SetHybridMode: {
      if (const auto res = sysfs.set_hybrid_mode(cmd.toggle); !res) {
        return make_error_json(res.error());
      }
      return std::format("{{\"ok\":true,\"hybrid_mode\":{}}}",
                         cmd.toggle ? "true" : "false");
    }
    case IpcCommandKind::SetRapidCharge: {
      if (const auto res = sysfs.set_rapid_charge(cmd.toggle); !res) {
        return make_error_json(res.error());
      }
      return std::format("{{\"ok\":true,\"rapid_charge\":{}}}",
                         cmd.toggle ? "true" : "false");
    }
    case IpcCommandKind::SetSwitch: {
      if (const auto res = sysfs.set_hardware_switch(cmd.hw_switch, cmd.toggle); !res) {
        return make_error_json(res.error());
      }
      return std::format("{{\"ok\":true,\"switch\":\"{}\",\"enabled\":{}}}",
                         to_cli_name(cmd.hw_switch), cmd.toggle ? "true" : "false");
    }
    case IpcCommandKind::SetKbd: {
      std::expected<void, std::string> res;
      if (cmd.kbd_preset.has_value()) {
        res = sysfs.set_kbd_preset(*cmd.kbd_preset);
      } else {
        res = sysfs.set_kbd_brightness(cmd.kbd_value);
      }
      if (!res) {
        return make_error_json(res.error());
      }
      const auto k = sysfs.read_keyboard();
      return std::format("{{\"ok\":true,\"brightness\":{},\"max_brightness\":{}}}",
                         k.brightness, k.max_brightness);
    }
    case IpcCommandKind::SetKbdRgb: {
      if (const auto res = sysfs.set_kbd_rgb_zones(cmd.kbd_zones); !res) {
        return make_error_json(res.error());
      }
      return R"({"ok":true})";
    }
    case IpcCommandKind::SetFanCurve: {
      if (const auto res = sysfs.set_fan_curve(cmd.fan_index, cmd.fan_curve); !res) {
        return make_error_json(res.error());
      }
      return R"({"ok":true})";
    }
    case IpcCommandKind::Power:
      return std::format("{{\"ok\":true,\"power\":{}}}", to_json(sysfs.read_power_limits()));
    case IpcCommandKind::SetPowerLimit: {
      if (const auto res = sysfs.set_power_limit(cmd.power_attr, cmd.power_value); !res) {
        return make_error_json(res.error());
      }
      return std::format("{{\"ok\":true,\"attr\":\"{}\",\"value\":{}}}",
                         json_escape(cmd.power_attr), cmd.power_value);
    }
    case IpcCommandKind::SetChargeThreshold: {
      if (const auto res = sysfs.set_charge_thresholds(cmd.charge_start, cmd.charge_end); !res) {
        return make_error_json(res.error());
      }
      return std::format("{{\"ok\":true,\"start\":{},\"end\":{}}}",
                         cmd.charge_start, cmd.charge_end);
    }
    case IpcCommandKind::SetPowerLed: {
      int target = cmd.power_led_value;
      if (target < 0) {
        const auto cur = sysfs.read_power_led();
        target = cur.available && cur.max_brightness > 0 ? cur.max_brightness : 1;
      }
      if (const auto res = sysfs.set_power_led(target); !res) {
        return make_error_json(res.error());
      }
      return std::format("{{\"ok\":true,\"power_led\":{}}}", target);
    }
    case IpcCommandKind::SetAutomation: {
      const auto path = automation_config_path();
      const fs::path temp = path.string() + ".new";
      if (auto saved = save_automation_config(cmd.automation, temp); !saved) {
        return make_error_json(saved.error());
      }
      std::error_code ec;
      fs::rename(temp, path, ec);
      if (ec) return make_error_json("failed to publish automation rules: " + ec.message());
      return R"({"ok":true})";
    }
    case IpcCommandKind::ReloadConfig: {
      const auto cfg = load_automation_config();
      return std::format("{{\"ok\":true,\"automation_enabled\":{}}}",
                         cfg.enabled ? "true" : "false");
    }
    case IpcCommandKind::ScriptEval:
    case IpcCommandKind::ScriptReset:
    case IpcCommandKind::ScriptVars:
    case IpcCommandKind::MacroStatus:
    case IpcCommandKind::MacroRecordStart:
    case IpcCommandKind::MacroRecordPoll:
    case IpcCommandKind::MacroRecordStop:
    case IpcCommandKind::MacroPlay:
    case IpcCommandKind::MacroStop:
    case IpcCommandKind::GetSmartFn:
    case IpcCommandKind::SetSmartFn:
      return make_error_json("command requires active daemon runtime state");
  }
  return make_error_json("internal command dispatch error");
}

IpcClient::IpcClient(fs::path socket_path) : socket_path_(std::move(socket_path)) {}

bool IpcClient::is_daemon_reachable() const {
  const auto res = send_raw("PING");
  return res.has_value() && res->find("\"pong\":true") != std::string::npos;
}

std::expected<std::string, std::string> IpcClient::send_raw(std::string_view request_line) const {
  const std::string sock_str = socket_path_.string();
  if (sock_str.size() >= sizeof(sockaddr_un::sun_path)) {
    return std::unexpected("socket path too long");
  }

  const int fd = ::socket(AF_UNIX, SOCK_STREAM, 0);
  if (fd < 0) {
    return std::unexpected(std::string("socket() failed: ") + std::strerror(errno));
  }

  sockaddr_un addr{};
  addr.sun_family = AF_UNIX;
  std::memcpy(addr.sun_path, sock_str.data(), sock_str.size());

  const timeval timeout{3, 0};
  ::setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout));
  ::setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &timeout, sizeof(timeout));
  if (::connect(fd, reinterpret_cast<const sockaddr*>(&addr), sizeof(addr)) != 0) {
    const int err = errno;
    ::close(fd);
    return std::unexpected(std::string("connect() failed: ") + std::strerror(err));
  }

  std::string payload(request_line);
  if (payload.empty() || payload.back() != '\n') {
    payload.push_back('\n');
  }

  std::size_t sent = 0;
  while (sent < payload.size()) {
    const ssize_t n = ::send(fd, payload.data() + sent, payload.size() - sent, MSG_NOSIGNAL);
    if (n <= 0) {
      const int err = errno;
      ::close(fd);
      return std::unexpected(std::string("send() failed: ") + std::strerror(err));
    }
    sent += static_cast<std::size_t>(n);
  }

  std::string response;
  std::array<char, 4096> buf{};
  while (true) {
    const ssize_t n = ::recv(fd, buf.data(), buf.size(), 0);
    if (n > 0) {
      response.append(buf.data(), static_cast<std::size_t>(n));
      if (response.find('\n') != std::string::npos) {
        break;
      }
      if (response.size() > 262144) {
        break;
      }
    } else if (n == 0) {
      break;
    } else {
      if (errno == EINTR) {
        continue;
      }
      const int err = errno;
      ::close(fd);
      return std::unexpected(std::string("recv() failed: ") + std::strerror(err));
    }
  }
  ::close(fd);

  while (!response.empty() && (response.back() == '\n' || response.back() == '\r')) {
    response.pop_back();
  }
  if (response.empty()) {
    return std::unexpected("empty response from daemon");
  }
  return response;
}

}  // namespace llt
