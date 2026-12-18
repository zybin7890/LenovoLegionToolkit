#pragma once

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <span>
#include <string>
#include <thread>
#include <vector>
#include <fcntl.h>
#include <linux/hidraw.h>
#include <linux/input.h>
#include <sys/file.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <sys/sysmacros.h>
#include <unistd.h>

namespace lighting {
struct Lamp { int id, x, y, key; };
using Color = std::array<uint8_t, 3>;

namespace detail {
using Bytes = std::span<const uint8_t>;
inline uint32_t number(Bytes bytes) {
  uint32_t v = 0;
  for (size_t i = 0; i < bytes.size(); ++i) v |= uint32_t(bytes[i]) << (8 * i);
  return v;
}

inline bool target(const hidraw_devinfo& id, const std::string& interface) {
  return id.bustype == BUS_USB && uint16_t(id.vendor) == 0x048d &&
         uint16_t(id.product) == 0xc193 && interface == "01";
}

// The dedicated LampArray application must contain only six feature reports.
// Return the length of the lamp response, including its report ID.
inline int layout(Bytes data) {
  unsigned page = 0, usage = 0, size = 0, count = 0, id = 0, depth = 0;
  bool found = false;
  std::array<unsigned, 7> bits{};
  while (!data.empty()) {
    auto tag = data.front();
    unsigned n = tag & 3;
    if (n == 3) n = 4;
    if (tag == 0xfe || data.size() < n + 1) return 0;
    auto v = number(data.subspan(1, n));
    data = data.subspan(n + 1);
    switch (tag & 0xfc) {
      case 0x04: page = v; break;
      case 0x08: usage = v; break;
      case 0x74: size = v; break;
      case 0x94: count = v; break;
      case 0x84:
        if (!v || v >= bits.size()) return 0;
        id = v;
        break;
      case 0xa0:
        if (!depth) {
          if (found || page != 0x59 || usage != 1 || v != 1) return 0;
          found = true;
        }
        ++depth;
        usage = 0;
        break;
      case 0xc0:
        if (!depth) return 0;
        --depth;
        break;
      case 0xb0:
        if (!depth || !id || page != 0x59 || !size || size > 32 || !count || count > 400) return 0;
        if ((id == 2 && usage != 0x21) || (id == 6 && usage != 0x71)) return 0;
        bits[id] += size * count;
        usage = 0;
        break;
      case 0x80: case 0x90: case 0xa4: case 0xb4: return 0;
    }
  }
  if (depth || bits[1] != 176 || bits[2] != 16 || (bits[3] != 224 && bits[3] != 232) ||
      bits[4] != 400 || bits[5] != 72 || bits[6] != 8) return 0;
  return 1 + bits[3] / 8;
}

inline bool matches(Bytes attrs) {
  return attrs.size() == 23 && attrs[0] == 1 && number(attrs.subspan(1,2)) == 311 &&
         number(attrs.subspan(3,4)) == 365000 && number(attrs.subspan(7,4)) == 275000 &&
         number(attrs.subspan(11,4)) == 28000 && number(attrs.subspan(15,4)) == 1 &&
         number(attrs.subspan(19,4)) == 32200;
}

struct Levels {
  std::array<uint8_t,4> max;
  bool programmable;
};

inline bool decode(Bytes a, int id, Lamp& lamp, Levels& levels) {
  if ((a.size() != 29 && a.size() != 30) || a[0] != 3 || number(a.subspan(1,2)) != unsigned(id) ||
      a[27] > 1) return false;
  auto x = number(a.subspan(3,4)), y = number(a.subspan(7,4));
  if (x > 365000 || y > 275000) return false;
  lamp = {id, int(x), int(y), int(number(a.subspan(28)))};
  levels = {{a[23], a[24], a[25], a[26]}, a[27] != 0};
  return true;
}

// USB HID HUTRR84 §3.4. Eight little-endian IDs followed by eight RGBI tuples.
template<class Write>
bool frame(std::span<const Color> colors, std::span<const Levels> levels, Write write) {
  if (colors.empty() || colors.size() != levels.size() || colors.size() > 311) return false;
  for (size_t offset = 0; offset < colors.size(); offset += 8) {
    std::array<uint8_t,51> report{4};
    report[1] = std::min<size_t>(8, colors.size() - offset);
    report[2] = offset + report[1] == colors.size();
    for (size_t i = 0; i < report[1]; ++i) {
      size_t id = offset + i;
      report[3 + 2*i] = uint8_t(id);
      report[4 + 2*i] = uint8_t(id >> 8);
      auto& c = colors[id];
      auto& l = levels[id];
      auto* rgb = report.data() + 19 + 4*i;
      if (l.programmable) {
        for (int j = 0; j < 3; ++j) rgb[j] = (c[j] * l.max[j] + 127) / 255;
        rgb[3] = l.max[3];
      } else {
        rgb[3] = (std::max({c[0],c[1],c[2]}) * l.max[3] + 127) / 255;
      }
    }
    if (!write(report)) return false;
  }
  return true;
}
}  // namespace detail

class Device {
  using Clock = std::chrono::steady_clock;
  Clock::time_point next{};
  std::vector<detail::Levels> levels;
  int fd = -1;
  bool controlled = false;

  bool get(std::span<uint8_t> data) const {
    auto id = data[0];
    return ::ioctl(fd, HIDIOCGFEATURE(data.size()), data.data()) == int(data.size()) && data[0] == id;
  }
  bool put(detail::Bytes data) const {
    return ::ioctl(fd, HIDIOCSFEATURE(data.size()), data.data()) == int(data.size());
  }
  bool fail(const char* reason) {
    error = reason;
    close();
    return false;
  }
  int identify() const {
    struct stat st{};
    hidraw_devinfo id{};
    if (::fstat(fd, &st) || !S_ISCHR(st.st_mode) || ::ioctl(fd, HIDIOCGRAWINFO, &id)) return 0;
    std::string path = "/sys/dev/char/" + std::to_string(major(st.st_rdev)) + ":" +
                       std::to_string(minor(st.st_rdev)) + "/device/../bInterfaceNumber";
    std::string iface;
    std::ifstream(path) >> iface;
    if (!detail::target(id, iface)) return 0;
    int n = 0;
    if (::ioctl(fd, HIDIOCGRDESCSIZE, &n) || n <= 0 || n > HID_MAX_DESCRIPTOR_SIZE) return 0;
    hidraw_report_descriptor desc{};
    desc.size = n;
    if (::ioctl(fd, HIDIOCGRDESC, &desc) || desc.size != unsigned(n)) return 0;
    return detail::layout({desc.value, desc.size});
  }

 public:
  std::vector<Lamp> lamps;
  int minIntervalMs = 33;
  std::string error;
  Device() = default;
  Device(const Device&) = delete;
  Device& operator=(const Device&) = delete;
  ~Device() { close(); }

  bool open() {
    if (controlled) return true;
    error.clear();
    std::error_code ec;
    for (std::filesystem::directory_iterator it("/dev", ec), end; !ec && it != end; it.increment(ec)) {
      const auto& path = it->path();
      if (!path.filename().string().starts_with("hidraw")) continue;
      fd = ::open(path.c_str(), O_RDWR | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK);
      if (fd < 0) continue;
      const int length = identify();
      std::array<uint8_t,23> attributes{1};
      if (!length || ::flock(fd, LOCK_EX | LOCK_NB) || !get(attributes) || !detail::matches(attributes)) {
        close();
        continue;
      }
      // HUTRR84 §3.2.1: each successful response advances the device's lamp cursor.
      if (!put(std::array<uint8_t,3>{2,0,0})) return fail("无法请求灯光位置");
      for (int i = 0; i < 311; ++i) {
        std::array<uint8_t,30> buffer{3};
        auto data = std::span(buffer).first(length);
        Lamp lamp{};
        detail::Levels limit{};
        if (!get(data) || !detail::decode(data, i, lamp, limit)) return fail("灯光属性不匹配");
        lamps.push_back(lamp);
        levels.push_back(limit);
      }
      controlled = true;
      if (!put(std::array<uint8_t,2>{6,0})) return fail("无法接管灯光控制");
      next = Clock::now() + std::chrono::microseconds(32200);
      return true;
    }
    return fail("未找到匹配的 048D:C193 LampArray 接口，请检查设备及访问权限");
  }

  bool send(const std::vector<Color>& colors) {
    if (!controlled || colors.size() != levels.size()) {
      error = "设备未连接或颜色数量不匹配";
      return false;
    }
    error.clear();
    std::this_thread::sleep_until(next);
    if (!detail::frame(colors, levels, [this](auto& report) { return put(report); }))
      return fail("灯光写入失败");
    next = Clock::now() + std::chrono::microseconds(32200);
    return true;
  }

  void close() {
    if (controlled && !put(std::array<uint8_t,2>{6,1})) error += " 无法恢复设备自主灯效";
    controlled = false;
    if (fd >= 0) ::close(fd);
    fd = -1;
    lamps.clear();
    levels.clear();
  }
};
}  // namespace lighting
