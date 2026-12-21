#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QMessageBox>
#include <QPointer>
#include "llt/config.hpp"
#include "llt/controller.hpp"
#include "widgets.hpp"
#include "extras.hpp"
#include "power_settings.hpp"
#include "gpu_settings.hpp"
#include "settings.hpp"
#include "llt/machine.h"
#include <QActionGroup>
#include <QMouseEvent>
#include <QSignalBlocker>
#include <QElapsedTimer>
#include <QShortcut>
#include <QMap>
#include <QFileInfo>
#include <utility>

#include <QAction>
#include <QButtonGroup>
#include <QCloseEvent>
#include <QColorDialog>
#include <QDialog>
#include <QDialogButtonBox>
#include <QFileDialog>
#include <QFormLayout>
#include <QInputDialog>
#include <QListWidget>
#include <QStyleHints>
#include <QComboBox>
#include <QFile>
#include <QDir>
#include <QFutureWatcher>
#include <QGridLayout>
#include <QLineEdit>
#include <QMenu>
#include <QProcess>
#include <QProgressBar>
#include <QSaveFile>
#include <QScreen>
#include <QScrollArea>
#include <QScrollBar>
#include <QSettings>
#include <QSlider>
#include <QSpinBox>
#include <QStackedWidget>
#include <QStandardItemModel>
#include <QStandardPaths>
#include <QSystemTrayIcon>
#include <QTimeEdit>
#include <QTimer>
#include <QUuid>
#include <QtConcurrent/QtConcurrentRun>
#include <algorithm>
#include <functional>
#include <iostream>
#include <signal.h>
#include <unistd.h>

std::function<void(const llt::SystemSnapshot&)> addDesktopTools(QVBoxLayout*, QSettings&, QSystemTrayIcon*, bool);
bool desktopToolsTest();
QVBoxLayout* addLampEditor(QVBoxLayout*, bool);
bool lampEditorSelfTest();

bool validMacroBackup(const QVariantList& rows) {
  return !macro_ui::parse(rows).isEmpty();
}

bool validActionBackup(const QString& spec) {
  const auto command = spec.section(':', 0, 0);
  return std::ranges::any_of(automation::steps, [&](auto step) { return command == step.command; });
}

namespace {
using namespace ui;
using namespace llt;
using Mode = PowerMode;
using Result = std::expected<void, std::string>;
using Job = std::function<Result(const LegionController&)>;
constexpr Mode modes[]{Mode::Quiet, Mode::Balanced, Mode::Performance, Mode::Extreme, Mode::Custom};
const QStringList names{"安静模式", "均衡模式", "性能模式", "极致模式", "自定义模式"};

QString state(std::optional<bool> value) {
  return !value ? "未检测到接口" : *value ? "已开启" : "已关闭";
}

void addModes(QComboBox* combo) {
  for (int i = 0; i < 5; i++) combo->addItem(names[i], int(modes[i]));
}

QSpinBox* spin(int lo, int hi, int value) {
  auto* s = new QSpinBox;
  s->setRange(lo, hi);
  s->setValue(value);
  return s;
}

struct Readings {
  quint64 total{}, idle{};
  QString clock, memory, model, capacity, remaining, design, runtime;
  QString cpuName, gpuName, gpuClock, cpuPower, gpuPower, vram;
  int memoryPct = -1, cpuClockPct = -1, gpuPct = -1, vramPct = -1, gpuClockPct = -1;
  qint64 energy = -1, sampledAt = 0;
  std::array<std::optional<double>, 2> disks{};
};

QByteArray readValue(const QString& path) {
  QFile file(path);
  return file.open(QIODevice::ReadOnly) ? file.readAll().trimmed() : QByteArray{};
}

Readings readMetrics(const SystemSnapshot& snapshot) {
  const auto& b = snapshot.battery;
  Readings r;
  const auto proc = qEnvironmentVariable("LLT_PROC_ROOT", "/proc");
  const auto sys = qEnvironmentVariable("LLT_SYSFS_ROOT", "/sys");
  const auto ticks = readValue(proc + "/stat").split('\n').value(0).simplified().split(' ');
  if (ticks.value(0) == "cpu") {
    for (int i = 1; i <= 8; ++i) r.total += ticks.value(i).toULongLong();
    r.idle = ticks.value(4).toULongLong() + ticks.value(5).toULongLong();
  }
  const auto khz = readValue(sys + "/devices/system/cpu/cpu0/cpufreq/scaling_cur_freq").toDouble();
  if (khz > 0) r.clock = QString::number(khz / 1e6, 'f', 2) + " GHz";
  double total = 0, available = -1;
  for (auto line : readValue(proc + "/meminfo").split('\n')) {
    auto fields = line.simplified().split(' ');
    if (fields.value(0) == "MemTotal:") total = fields.value(1).toDouble();
    if (fields.value(0) == "MemAvailable:") available = fields.value(1).toDouble();
  }
  if (total > 0 && available >= 0 && available <= total) {
    r.memoryPct = qRound(100 * (total - available) / total);
    r.memory = QString("%1/%2 GiB").arg((total - available) / 1048576, 0, 'f', 1)
                   .arg(total / 1048576, 0, 'f', 1);
  }
  for (const auto& line : readValue(proc + "/cpuinfo").split('\n')) {
    if (!line.startsWith("model name")) continue;
    r.cpuName = QString::fromUtf8(line).section(':', 1).simplified();
    r.cpuName.remove("(R)").remove("(TM)").remove(" CPU").remove(" Processor");
    r.cpuName = r.cpuName.section(" @ ", 0, 0).section(" with Radeon", 0, 0);
    break;
  }
  const auto maxKhz = readValue(sys + "/devices/system/cpu/cpu0/cpufreq/cpuinfo_max_freq").toDouble();
  if (khz > 0 && maxKhz > 0) r.cpuClockPct = qRound(100 * khz / maxKhz);

  auto power = [](const QString& dir) -> QString {
    for (const auto* file : {"power1_average", "power1_input"}) {
      bool ok = false;
      double uw = readValue(dir + file).toDouble(&ok);
      if (ok && uw >= 0) return QString::number(uw / 1e6, 'f', 0) + " W";
    }
    return {};
  };
  int diskIndex = 0;
  const QDir monitors(sys + "/class/hwmon");
  for (const auto& node : monitors.entryList({"hwmon*"}, QDir::Dirs, QDir::Name)) {
    const auto dir = monitors.filePath(node) + "/";
    auto name = readValue(dir + "name");
    if (name == "k10temp" || name == "zenpower" || name == "coretemp") {
      if (r.cpuPower.isEmpty()) r.cpuPower = power(dir);
    }
    if ((name == "nvme" || name == "drivetemp") && diskIndex < 2) {
      // One composite temperature per physical controller, not one per NAND sensor.
      bool ok = false;
      const auto temp = readValue(dir + "temp1_input").toDouble(&ok);
      if (ok) r.disks[diskIndex] = temp / 1000;
      ++diskIndex;
    }
  }
  if (r.cpuPower.isEmpty()) {
    for (const auto* zone : {"intel-rapl:0", "amd-rapl:0"}) {
      auto path = sys + "/class/powercap/" + zone + "/";
      if (!readValue(path + "name").startsWith("package")) continue;
      bool ok = false;
      auto energy = readValue(path + "energy_uj").toLongLong(&ok);
      if (!ok || energy < 0) continue;
      QElapsedTimer timer;
      timer.start();
      r.sampledAt = timer.msecsSinceReference();
      r.energy = energy;
      break;
    }
  }

  const GpuDeviceInfo* selected = nullptr;
  int priority = -1;
  for (const auto& device : snapshot.gpu.devices) {
    const auto pci = sys + "/bus/pci/devices/" + str(device.slot) + "/";
    const int rank = device.vendor_id == "0x10de" ? 2 : readValue(pci + "boot_vga") == "0" ? 1 : 0;
    if (rank > priority) {
      selected = &device;
      priority = rank;
    }
  }
  if (selected) {
    const auto& g = *selected;
    r.gpuName = str(g.driver_model).remove("NVIDIA ").remove(" Laptop GPU");
    if (r.gpuName.isEmpty()) r.gpuName = str(g.vendor_name + " " + g.device_id);
    const auto pci = sys + "/bus/pci/devices/" + str(g.slot) + "/";
    // Never invoke management tools or open DRM nodes to poll a sleeping GPU.
    auto awake = [&] {
      if (g.runtime_status != "active" || readValue(pci + "power/runtime_status") != "active") return false;
      const auto state = readValue(pci + "power_state");
      return state.isEmpty() || state == "D0";
    };
    if (awake()) {
      bool ok = false;
      const int busy = readValue(pci + "gpu_busy_percent").toInt(&ok);
      if (ok && busy >= 0 && busy <= 100) r.gpuPct = busy;
      const double bytes = readValue(pci + "mem_info_vram_total").toDouble();
      const double used = readValue(pci + "mem_info_vram_used").toDouble(&ok);
      if (ok && bytes > 0 && used >= 0 && used <= bytes) {
        r.vramPct = qRound(100 * used / bytes);
        r.vram = QString("%1/%2 GiB").arg(used / 1073741824., 0, 'f', 1).arg(bytes / 1073741824., 0, 'f', 1);
      }
      QDir gpuMonitors(pci + "hwmon");
      for (const auto& node : gpuMonitors.entryList({"hwmon*"}, QDir::Dirs)) {
        const auto dir = gpuMonitors.filePath(node) + "/";
        if (!awake()) break;
        r.gpuPower = power(dir);
        if (!awake()) break;
        auto hz = readValue(dir + "freq1_input").toDouble();
        if (hz > 0) r.gpuClock = QString::number(hz / 1e6, 'f', 0) + " MHz";
        break;
      }
      if (!g.drm_card.empty() && awake()) {
        const auto card = sys + "/class/drm/" + str(g.drm_card) + "/";
        const auto mhz = readValue(card + "gt_cur_freq_mhz").toDouble();
        const auto maxMhz = readValue(card + "gt_max_freq_mhz").toDouble();
        if (mhz > 0) {
          r.gpuClock = QString::number(mhz, 'f', 0) + " MHz";
          if (maxMhz > 0) r.gpuClockPct = qRound(100 * mhz / maxMhz);
        }
      }
    }
  }
  if (!b.present || b.name.empty()) return r;
  const auto path = sys + "/class/power_supply/" + str(b.name) + "/";
  r.model = QString::fromUtf8(readValue(path + "manufacturer") + " " + readValue(path + "model_name")).trimmed();
  for (QString prefix : {"energy_", "charge_"}) {
    auto full = readValue(path + prefix + "full").toDouble();
    if (full <= 0) continue;
    auto unit = prefix == "energy_" ? " Wh" : " Ah";
    auto format = [unit](double n) { return QString::number(n / 1e6, 'f', 2) + unit; };
    r.capacity = format(full);
    auto design = readValue(path + prefix + "full_design").toDouble();
    if (design > 0) r.design = format(design);
    bool valid = false;
    auto now = readValue(path + prefix + "now").toDouble(&valid);
    if (valid) {
      r.remaining = format(now);
      auto rate = readValue(path + (prefix == "energy_" ? "power_now" : "current_now")).toDouble();
      if (rate > 0 && b.status == "Discharging")
        r.runtime = QString("%1 分钟").arg(qRound64(60 * now / rate));
    }
    break;
  }
  return r;
}
struct Update {
  Readings readings;
  SystemSnapshot snap;
  bool daemon;
  Result result;
};

namespace automation_v2 {
using llt::AutomationActionKind;
using llt::AutomationRule;
using llt::AutomationStep;
using llt::AutomationTriggerKind;

inline QString triggerLabel(AutomationTriggerKind k) {
  switch (k) {
    case AutomationTriggerKind::Manual: return "手动运行";
    case AutomationTriggerKind::Startup: return "工具箱启动时";
    case AutomationTriggerKind::AcConnected: return "接通电源适配器时";
    case AutomationTriggerKind::AcDisconnected: return "断开电源适配器时";
    case AutomationTriggerKind::LowWattageAcConnected: return "接通低功率适配器时";
    case AutomationTriggerKind::BatteryBelow: return "电量降至阈值时";
    case AutomationTriggerKind::BatteryAbove: return "电量升至阈值时";
    case AutomationTriggerKind::Time: return "每天定时";
    case AutomationTriggerKind::TimeRange: return "进入时间段";
    case AutomationTriggerKind::Periodic: return "周期执行";
    case AutomationTriggerKind::ExternalDisplayConnected: return "外接显示器连接时";
    case AutomationTriggerKind::ExternalDisplayDisconnected: return "外接显示器断开时";
    case AutomationTriggerKind::ProcessStarted: return "指定进程启动时";
    case AutomationTriggerKind::ProcessExited: return "指定进程退出时";
    case AutomationTriggerKind::GameStarted: return "游戏启动时";
    case AutomationTriggerKind::GameStopped: return "游戏退出时";
    case AutomationTriggerKind::PowerModeChanged: return "性能模式切换至";
    case AutomationTriggerKind::HybridModeEnabled: return "进入混合显卡模式时";
    case AutomationTriggerKind::HybridModeDisabled: return "进入独显直连模式时";
    case AutomationTriggerKind::SessionLocked: return "锁定屏幕时";
    case AutomationTriggerKind::SessionUnlocked: return "解锁屏幕时";
    case AutomationTriggerKind::Resume: return "从睡眠恢复时";
    case AutomationTriggerKind::LidClosed: return "合上盖子时";
    case AutomationTriggerKind::LidOpened: return "打开盖子时";
    case AutomationTriggerKind::WifiConnected: return "连接 Wi-Fi 时";
    case AutomationTriggerKind::WifiDisconnected: return "断开 Wi-Fi 时";
    case AutomationTriggerKind::UserInactivity: return "用户空闲超时";
  }
  return "手动运行";
}

inline QString actionLabel(AutomationActionKind k) {
  switch (k) {
    case AutomationActionKind::PowerMode: return "性能模式";
    case AutomationActionKind::FanMaxSpeed: return "风扇全速";
    case AutomationActionKind::ConservationMode: return "电池养护模式";
    case AutomationActionKind::RapidCharge: return "快速充电";
    case AutomationActionKind::OvernightCharge: return "隔夜充电";
    case AutomationActionKind::DisplayRefreshRate: return "屏幕刷新率";
    case AutomationActionKind::DisplayResolution: return "屏幕分辨率";
    case AutomationActionKind::DisplayHdr: return "屏幕 HDR";
    case AutomationActionKind::DisplayBrightness: return "内置屏幕亮度";
    case AutomationActionKind::DisplayTurnOff: return "关闭显示器";
    case AutomationActionKind::DisplayTurnOn: return "唤醒显示器";
    case AutomationActionKind::KbdPreset: return "键盘背光预设";
    case AutomationActionKind::KbdBrightness: return "键盘背光亮度";
    case AutomationActionKind::KbdRgbZones: return "四区键盘 RGB";
    case AutomationActionKind::Overdrive: return "屏幕响应时间加速";
    case AutomationActionKind::HybridMode: return "显卡工作模式";
    case AutomationActionKind::DeactivateGpuKillApps: return "停用独显并退出占用应用";
    case AutomationActionKind::FnLock: return "Fn 锁定";
    case AutomationActionKind::TouchpadLock: return "触摸板开关";
    case AutomationActionKind::CameraPower: return "摄像头供电";
    case AutomationActionKind::UsbCharging: return "关机 USB 供电";
    case AutomationActionKind::PowerLed: return "电源按钮指示灯";
    case AutomationActionKind::Macro: return "运行宏";
    case AutomationActionKind::CloseApp: return "关闭应用";
    case AutomationActionKind::ShowApp: return "显示主窗口";
    case AutomationActionKind::RunScript: return "运行脚本/程序";
    case AutomationActionKind::Notification: return "显示通知";
    case AutomationActionKind::PlaySound: return "播放提示音";
    case AutomationActionKind::SpeakerMute: return "扬声器静音";
    case AutomationActionKind::SpeakerVolume: return "扬声器音量";
    case AutomationActionKind::MicrophoneMute: return "麦克风静音";
    case AutomationActionKind::Wifi: return "Wi-Fi 开关";
    case AutomationActionKind::AirplaneMode: return "飞行模式";
    case AutomationActionKind::Delay: return "等待";
  }
  return "等待";
}

inline QString defaultStepValue(AutomationActionKind k) {
  switch (k) {
    case AutomationActionKind::PowerMode: return "balanced";
    case AutomationActionKind::KbdPreset: return "high";
    case AutomationActionKind::KbdBrightness: return "2";
    case AutomationActionKind::KbdRgbZones: return "#4cc2ff,#4cc2ff,#4cc2ff,#4cc2ff";
    case AutomationActionKind::DisplayRefreshRate: return "60";
    case AutomationActionKind::DisplayResolution: return "1920x1080";
    case AutomationActionKind::DisplayBrightness: return "70";
    case AutomationActionKind::SpeakerVolume: return "50";
    case AutomationActionKind::Delay: return "2";
    case AutomationActionKind::Notification: return "自动化已执行";
    case AutomationActionKind::Macro: return "pad0";
    case AutomationActionKind::DisplayTurnOff:
    case AutomationActionKind::DisplayTurnOn:
    case AutomationActionKind::DeactivateGpuKillApps:
    case AutomationActionKind::ShowApp:
      return {};
    default: return "on";
  }
}

inline QString stepSummary(const AutomationStep& s) {
  const auto label = actionLabel(s.kind);
  if (s.value.empty()) return label;
  QString val = QString::fromStdString(s.value);
  if (val == "on") val = "开启";
  else if (val == "off") val = "关闭";
  else if (val == "quiet") val = "安静";
  else if (val == "balanced") val = "均衡";
  else if (val == "performance") val = "性能";
  else if (val == "extreme") val = "极致";
  else if (val == "custom") val = "自定义";
  else if (s.kind == AutomationActionKind::DisplayRefreshRate) val += " Hz";
  else if (s.kind == AutomationActionKind::DisplayBrightness ||
           s.kind == AutomationActionKind::SpeakerVolume) val += "%";
  else if (s.kind == AutomationActionKind::Delay) val += " 秒";
  return label + " · " + val;
}

inline bool isProtectedProcessName(const QString& name) {
  static const QStringList kProtected{
      "systemd", "dbus-daemon", "dbus-broker", "plasmashell", "ksmserver",
      "kwin_wayland", "kwin_x11", "Xorg", "Xwayland", "gnome-shell",
      "sway", "Hyprland", "legion-toolkit", "legion-toolkitd"};
  return kProtected.contains(name);
}

struct Sample {
  std::optional<bool> ac;
  bool lowWattAc = false;
  int battery = -1;
  int screens = 0;
  QTime clock;
  llt::PowerMode mode = llt::PowerMode::Unknown;
  std::optional<bool> hybrid;
  std::optional<bool> lidClosed;
  QString wifiSsid;
  bool gameActive = false;
  std::optional<QSet<QString>> processes;
};

inline bool matches(const AutomationRule& r, const std::optional<Sample>& prev, const Sample& now) {
  using T = AutomationTriggerKind;
  if (!prev) return r.trigger == T::Startup;
  const auto& old = *prev;
  switch (r.trigger) {
    case T::AcConnected: return old.ac == false && now.ac == true;
    case T::AcDisconnected: return old.ac == true && now.ac == false;
    case T::LowWattageAcConnected: return !old.lowWattAc && now.lowWattAc;
    case T::BatteryBelow: return old.battery > r.battery_pct && now.battery >= 0 && now.battery <= r.battery_pct;
    case T::BatteryAbove: return old.battery >= 0 && old.battery < r.battery_pct && now.battery >= r.battery_pct;
    case T::Time: {
      const auto t = QTime::fromString(QString::fromStdString(r.time_start), "HH:mm");
      return t.isValid() && old.clock != now.clock && t.hour() == now.clock.hour() && t.minute() == now.clock.minute();
    }
    case T::TimeRange: {
      const auto a = QTime::fromString(QString::fromStdString(r.time_start), "HH:mm");
      const auto b = QTime::fromString(QString::fromStdString(r.time_end), "HH:mm");
      if (!a.isValid() || !b.isValid() || a == b) return false;
      auto in = [=](QTime t) { return a < b ? (t >= a && t < b) : (t >= a || t < b); };
      return !in(old.clock) && in(now.clock);
    }
    case T::Periodic:
      return r.periodic_minutes > 0 && old.clock != now.clock &&
             ((now.clock.hour() * 60 + now.clock.minute()) % r.periodic_minutes == 0);
    case T::ExternalDisplayConnected: return now.screens > old.screens;
    case T::ExternalDisplayDisconnected: return now.screens < old.screens;
    case T::ProcessStarted:
    case T::ProcessExited: {
      if (!old.processes || !now.processes) return false;
      const auto name = QString::fromStdString(r.target_name);
      const bool b0 = old.processes->contains(name), b1 = now.processes->contains(name);
      return b0 != b1 && b1 == (r.trigger == T::ProcessStarted);
    }
    case T::GameStarted: return !old.gameActive && now.gameActive;
    case T::GameStopped: return old.gameActive && !now.gameActive;
    case T::PowerModeChanged:
      return old.mode != llt::PowerMode::Unknown && now.mode != llt::PowerMode::Unknown &&
             now.mode != old.mode && now.mode == r.trigger_mode;
    case T::HybridModeEnabled: return old.hybrid == false && now.hybrid == true;
    case T::HybridModeDisabled: return old.hybrid == true && now.hybrid == false;
    case T::LidClosed: return old.lidClosed == false && now.lidClosed == true;
    case T::LidOpened: return old.lidClosed == true && now.lidClosed == false;
    case T::WifiConnected:
      if (now.wifiSsid.isEmpty() || old.wifiSsid == now.wifiSsid) return false;
      return r.target_name.empty() || QString::fromStdString(r.target_name) == now.wifiSsid;
    case T::WifiDisconnected:
      if (old.wifiSsid.isEmpty() || !now.wifiSsid.isEmpty()) return false;
      return r.target_name.empty() || QString::fromStdString(r.target_name) == old.wifiSsid;
    default: return false;
  }
}

inline QVariantList toVariantList(const std::vector<AutomationRule>& rules) {
  QVariantList out;
  for (const auto& r : rules) {
    QVariantList stepList;
    for (const auto& s : r.steps) {
      stepList << QVariantMap{{"kind", int(s.kind)},
                              {"value", QString::fromStdString(s.value)},
                              {"args", QString::fromStdString(s.args)},
                              {"wait", s.wait_for_exit},
                              {"silent", s.silent}};
    }
    out << QVariantMap{{"id", QString::fromStdString(r.id)},
                       {"name", QString::fromStdString(r.name)},
                       {"enabled", r.enabled},
                       {"trigger", int(r.trigger)},
                       {"battery_pct", r.battery_pct},
                       {"time_start", QString::fromStdString(r.time_start)},
                       {"time_end", QString::fromStdString(r.time_end)},
                       {"periodic_minutes", r.periodic_minutes},
                       {"inactivity_minutes", r.inactivity_minutes},
                       {"target_name", QString::fromStdString(r.target_name)},
                       {"trigger_mode", int(r.trigger_mode)},
                       {"steps", stepList}};
  }
  return out;
}

inline std::vector<AutomationRule> fromVariantList(const QVariantList& list) {
  std::vector<AutomationRule> out;
  for (const auto& item : list) {
    const auto m = item.toMap();
    AutomationRule r;
    r.id = m.value("id").toString().toStdString();
    r.name = m.value("name").toString().toStdString();
    r.enabled = m.value("enabled", true).toBool();
    const int trig = m.value("trigger").toInt();
    if (trig < 0 || trig > int(AutomationTriggerKind::UserInactivity)) continue;
    r.trigger = AutomationTriggerKind(trig);
    r.battery_pct = m.value("battery_pct", 20).toInt();
    r.time_start = m.value("time_start").toString().toStdString();
    r.time_end = m.value("time_end").toString().toStdString();
    r.periodic_minutes = m.value("periodic_minutes", 30).toInt();
    r.inactivity_minutes = m.value("inactivity_minutes", 10).toInt();
    r.target_name = m.value("target_name").toString().toStdString();
    r.trigger_mode = llt::PowerMode(m.value("trigger_mode", int(llt::PowerMode::Balanced)).toInt());
    for (const auto& stVar : m.value("steps").toList()) {
      const auto sm = stVar.toMap();
      const int kind = sm.value("kind").toInt();
      if (kind < 0 || kind > int(AutomationActionKind::Delay)) continue;
      AutomationStep st;
      st.kind = AutomationActionKind(kind);
      st.value = sm.value("value").toString().toStdString();
      st.args = sm.value("args").toString().toStdString();
      st.wait_for_exit = sm.value("wait", false).toBool();
      st.silent = sm.value("silent", true).toBool();
      r.steps.push_back(std::move(st));
    }
    if (llt::validate_automation_rule(r).has_value()) out.push_back(std::move(r));
  }
  return out;
}

inline bool selfTest() {
  Sample ac{true, false, 30, 1, QTime(21, 59), llt::PowerMode::Balanced, true, false, "Home", false, QSet<QString>{}};
  Sample dc{false, false, 20, 2, QTime(22, 0), llt::PowerMode::Performance, false, true, "", true, QSet<QString>{"game"}};
  AutomationRule r;
  r.id = "t1"; r.name = "Test"; r.enabled = true;
  r.trigger = AutomationTriggerKind::AcDisconnected;
  r.steps = {{AutomationActionKind::PowerMode, "quiet", "", false, true}};
  if (!matches(r, ac, dc) || matches(r, dc, dc)) return false;
  r.trigger = AutomationTriggerKind::BatteryBelow; r.battery_pct = 20;
  if (!matches(r, ac, dc)) return false;
  r.trigger = AutomationTriggerKind::ExternalDisplayConnected;
  if (!matches(r, ac, dc)) return false;
  r.trigger = AutomationTriggerKind::GameStarted;
  if (!matches(r, ac, dc)) return false;
  r.trigger = AutomationTriggerKind::LidClosed;
  if (!matches(r, ac, dc)) return false;
  r.trigger = AutomationTriggerKind::WifiDisconnected; r.target_name = "Home";
  if (!matches(r, ac, dc)) return false;
  r.trigger = AutomationTriggerKind::TimeRange; r.time_start = "22:00"; r.time_end = "06:00";
  if (!matches(r, ac, dc)) return false;
  r.trigger = AutomationTriggerKind::HybridModeDisabled;
  if (!matches(r, ac, dc)) return false;
  const auto round = fromVariantList(toVariantList({r}));
  return round.size() == 1 && round[0].id == "t1" && round[0].steps.size() == 1;
}

class Panel final : public QObject {
  QSettings& settings;
  QWidget* ownerWindow;
  QMenu* quickMenu;
  bool testMode;
  ui::Card header;
  ui::Toggle* master;
  QVBoxLayout* autoCards;
  QVBoxLayout* quickCards;
  std::vector<AutomationRule> rules;
  std::optional<Sample> previous;
  QProcess process;
  struct Job { QString name; std::vector<AutomationStep> steps; };
  QList<Job> queue;
  std::optional<llt::PowerMode> pendingMode;
  std::function<void(const QString&, bool)> onStatus;

  void persist() {
    settings.setValue("automation/rulesV2", toVariantList(rules));
    settings.sync();
    if (!testMode) {
      const auto res = llt::save_automation_rules(rules, llt::automation_rules_path());
      if (!res && onStatus) onStatus("规则文件保存失败 · " + QString::fromStdString(res.error()), true);
    }
    populate();
  }

  void notifyUser(const QString& title, const QString& body) {
    if (!settings.value("notifications/automation", true).toBool()) return;
    if (auto* tray = ownerWindow->findChild<QSystemTrayIcon*>())
      if (QSystemTrayIcon::supportsMessages()) tray->showMessage(title, body);
  }

  static void killUserProcesses(const QString& matchName, const std::vector<llt::GpuProcessBlocker>& blockers, bool gpuMode) {
    if (!getuid() || getuid() != geteuid()) return;
    const auto ownUid = QByteArray::number(getuid());
    auto tryKill = [&](int pid, const QString& comm) {
      if (pid <= 1 || pid == getpid() || pid == getppid() || isProtectedProcessName(comm)) return;
      if (!gpuMode && comm != matchName) return;
      const QString base = "/proc/" + QString::number(pid);
      QFile status(base + "/status");
      if (!status.open(QIODevice::ReadOnly)) return;
      bool same = false;
      for (const auto& line : status.readAll().split('\n'))
        if (line.startsWith("Uid:")) same = line.simplified() == "Uid: " + ownUid + " " + ownUid + " " + ownUid + " " + ownUid;
      if (!same) return;
      if (readValue(base + "/comm") != comm.toUtf8()) return;
      const auto exe = QFileInfo(base + "/exe").canonicalFilePath();
      if (exe.isEmpty() || isProtectedProcessName(QFileInfo(exe).fileName())) return;
      ::kill(pid, SIGTERM);
    };
    if (gpuMode) {
      for (const auto& b : blockers) tryKill(b.pid, QString::fromStdString(b.name));
    } else {
      QDir proc(qEnvironmentVariable("LLT_PROC_ROOT", "/proc"));
      for (const auto& pidDir : proc.entryList({"[0-9]*"}, QDir::Dirs | QDir::NoDotAndDotDot, QDir::Unsorted))
        tryKill(pidDir.toInt(), QString::fromUtf8(readValue(proc.filePath(pidDir + "/comm"))));
    }
  }

  QString findKscreenModeId(const QString& wantRes, int wantHz) const {
    const auto doctor = QStandardPaths::findExecutable("kscreen-doctor");
    if (doctor.isEmpty()) return {};
    QProcess p;
    p.start(doctor, {"-j"});
    if (!p.waitForFinished(3000)) return {};
    const auto outputs = QJsonDocument::fromJson(p.readAllStandardOutput()).object()["outputs"].toArray();
    for (const auto& item : outputs) {
      const auto o = item.toObject();
      if (!o["connected"].toBool() || !o["enabled"].toBool()) continue;
      const auto name = o["name"].toString();
      const auto modes = o["modes"].toArray();
      QString bestId;
      double bestDelta = 1e9;
      for (const auto& mv : modes) {
        const auto m = mv.toObject();
        const auto sz = m["size"].toObject();
        const QString res = QString("%1x%2").arg(sz["width"].toInt()).arg(sz["height"].toInt());
        const double hz = m["refreshRate"].toDouble();
        const auto id = m["id"].toVariant().toString();
        if (id.isEmpty() || id.contains('.')) continue;
        if (!wantRes.isEmpty() && res == wantRes) {
          if (wantHz <= 0) return name + ":" + id;
          const double d = qAbs(hz - wantHz);
          if (d < bestDelta) { bestDelta = d; bestId = name + ":" + id; }
        } else if (wantRes.isEmpty() && wantHz > 0) {
          const double d = qAbs(hz - wantHz);
          if (d < 1.5 && d < bestDelta) { bestDelta = d; bestId = name + ":" + id; }
        }
      }
      if (!bestId.isEmpty()) return bestId;
    }
    return {};
  }

  void runNext(const QString& error = {}) {
    if (queue.isEmpty()) return;
    auto& job = queue.front();
    if (job.steps.empty() || !error.isEmpty()) {
      const QString msg = job.name + (error.isEmpty() ? " · 已执行" : " · " + error);
      header.hint(msg);
      if (onStatus) onStatus(msg, !error.isEmpty());
      queue.removeFirst();
      if (!queue.isEmpty()) runNext();
      return;
    }
    const auto s = job.steps.front();
    job.steps.erase(job.steps.begin());
    header.hint(job.name + " · " + stepSummary(s));

    auto runTool = [this](const QString& tool, const QStringList& args) -> bool {
      const auto bin = QStandardPaths::findExecutable(tool);
      if (bin.isEmpty()) {
        runNext("未安装 " + tool);
        return false;
      }
      process.start(bin, args);
      return true;
    };

    using A = AutomationActionKind;
    const QString val = QString::fromStdString(s.value);
    const QString argsStr = QString::fromStdString(s.args);
    switch (s.kind) {
      case A::Delay:
        QTimer::singleShot(std::clamp(val.toInt(), 1, 3600) * 1000, this, [this] { runNext(); });
        return;
      case A::ShowApp:
        ownerWindow->showNormal();
        ownerWindow->raise();
        ownerWindow->activateWindow();
        QTimer::singleShot(0, this, [this] { runNext(); });
        return;
      case A::Notification:
        notifyUser(job.name, val);
        QTimer::singleShot(0, this, [this] { runNext(); });
        return;
      case A::OvernightCharge:
        settings.setValue("power/night", val == "on");
        QTimer::singleShot(0, this, [this] { runNext(); });
        return;
      case A::CloseApp:
        killUserProcesses(val, {}, false);
        QTimer::singleShot(0, this, [this] { runNext(); });
        return;
      case A::DeactivateGpuKillApps:
        killUserProcesses({}, llt::LegionController{}.get_snapshot().gpu.blockers, true);
        QTimer::singleShot(0, this, [this] { runNext(); });
        return;
      case A::PowerMode:
        pendingMode = llt::parse_power_mode(s.value);
        runTool("llt", {"mode", val});
        return;
      case A::FanMaxSpeed:
        runTool("llt", val == "on" ? QStringList{"mode", "extreme"} : QStringList{"mode", "balanced"});
        return;
      case A::ConservationMode:
        runTool("llt", {"battery", "conservation", val});
        return;
      case A::RapidCharge:
        runTool("llt", {"battery", "rapid-charge", val});
        return;
      case A::KbdPreset:
        runTool("llt", {"kbd", val});
        return;
      case A::KbdBrightness:
        runTool("llt", {"kbd", val});
        return;
      case A::KbdRgbZones: {
        auto parts = val.split(',', Qt::SkipEmptyParts);
        for (auto& p : parts) p.remove('#');
        if (parts.size() != 4) return runNext("RGB 参数无效");
        QStringList args{"kbd", "rgb"};
        args.append(parts);
        runTool("llt", args);
        return;
      }
      case A::Overdrive:
        runTool("llt", {"set", "overdrive", val});
        return;
      case A::HybridMode:
        runTool("llt", {"gpu", "hybrid", val});
        return;
      case A::FnLock:
        runTool("llt", {"set", "fn-lock", val});
        return;
      case A::TouchpadLock:
        runTool("llt", {"set", "touchpad", val});
        return;
      case A::CameraPower:
        runTool("llt", {"set", "camera", val});
        return;
      case A::UsbCharging:
        runTool("llt", {"set", "usb-charging", val});
        return;
      case A::PowerLed:
        runTool("llt", {"power-led", val == "on" ? "1" : "0"});
        return;
      case A::DisplayBrightness:
        runTool("brightnessctl", {"--class=backlight", "set", QString::number(qBound(1, val.toInt(), 100)) + "%"});
        return;
      case A::DisplayTurnOff:
        runTool("kscreen-doctor", {"--dpms", "off"});
        return;
      case A::DisplayTurnOn:
        runTool("kscreen-doctor", {"--dpms", "on"});
        return;
      case A::DisplayHdr: {
        const auto doctor = QStandardPaths::findExecutable("kscreen-doctor");
        if (doctor.isEmpty()) return runNext("未安装 kscreen-doctor");
        QString outName;
        QProcess probe; probe.start(doctor, {"-j"});
        if (probe.waitForFinished(3000)) {
          for (const auto& it : QJsonDocument::fromJson(probe.readAllStandardOutput()).object()["outputs"].toArray()) {
            const auto o = it.toObject();
            if (o["connected"].toBool() && o["enabled"].toBool()) { outName = o["name"].toString(); break; }
          }
        }
        if (outName.isEmpty()) return runNext("未找到活动显示器");
        process.start(doctor, {QString("output.%1.hdr.%2").arg(outName, val == "on" ? "enable" : "disable")});
        return;
      }
      case A::DisplayRefreshRate:
      case A::DisplayResolution: {
        const auto target = s.kind == A::DisplayRefreshRate
                                ? findKscreenModeId({}, val.toInt())
                                : findKscreenModeId(val, 0);
        if (target.isEmpty()) return runNext("未找到匹配的显示模式");
        runTool("kscreen-doctor", {QString("output.%1.mode.%2").arg(target.section(':', 0, 0), target.section(':', 1))});
        return;
      }
      case A::SpeakerMute:
        runTool("wpctl", {"set-mute", "@DEFAULT_AUDIO_SINK@", val == "on" ? "1" : "0"});
        return;
      case A::SpeakerVolume:
        runTool("wpctl", {"set-volume", "@DEFAULT_AUDIO_SINK@", QString::number(qBound(0, val.toInt(), 100)) + "%"});
        return;
      case A::MicrophoneMute:
        runTool("wpctl", {"set-mute", "@DEFAULT_AUDIO_SOURCE@", val == "on" ? "1" : "0"});
        return;
      case A::Wifi:
        runTool("nmcli", {"radio", "wifi", val});
        return;
      case A::AirplaneMode:
        runTool("nmcli", {"radio", "all", val == "on" ? "off" : "on"});
        return;
      case A::PlaySound: {
        if (!QFileInfo::exists(val)) return runNext("音频文件不存在");
        const auto player = !QStandardPaths::findExecutable("pw-play").isEmpty() ? "pw-play"
                            : !QStandardPaths::findExecutable("paplay").isEmpty() ? "paplay" : "aplay";
        runTool(player, {val});
        return;
      }
      case A::RunScript: {
        if (!QFileInfo(val).isExecutable()) return runNext("脚本不可执行");
        const auto argv = QProcess::splitCommand(argsStr);
        if (s.wait_for_exit) {
          process.start(val, argv);
        } else {
          if (!QProcess::startDetached(val, argv)) return runNext("启动脚本失败");
          QTimer::singleShot(0, this, [this] { runNext(); });
        }
        return;
      }
      case A::Macro: {
        if (auto* act = ownerWindow->findChild<QAction*>("llt-macro-" + val)) {
          act->trigger();
          QTimer::singleShot(0, this, [this] { runNext(); });
        } else {
          runNext("未找到宏 " + val + "（请在宏页面确认已保存）");
        }
        return;
      }
    }
    runNext("未知动作");
  }

  void runRule(const AutomationRule& r) {
    queue.append(Job{QString::fromStdString(r.name), r.steps});
    if (queue.size() == 1) runNext();
  }

  void clearLayout(QVBoxLayout* lay) {
    while (auto* item = lay->takeAt(0)) {
      if (item->widget()) item->widget()->deleteLater();
      delete item;
    }
  }

  void populate() {
    if (quickMenu) quickMenu->clear();
    clearLayout(autoCards);
    clearLayout(quickCards);
    int autoCount = 0, quickCount = 0;

    for (std::size_t i = 0; i < rules.size(); ++i) {
      const auto& r = rules[i];
      const bool isManual = r.trigger == AutomationTriggerKind::Manual;
      QVBoxLayout* target = isManual ? quickCards : autoCards;
      if (isManual) ++quickCount; else ++autoCount;
      if (isManual && quickMenu)
        quickMenu->addAction(QString::fromStdString(r.name).replace('&', "&&"), this, [this, r] { runRule(r); });

      QString detail = QString("%1 个步骤").arg(r.steps.size());
      if (!isManual) {
        detail += "  ·  " + triggerLabel(r.trigger);
        if (r.trigger == AutomationTriggerKind::BatteryBelow || r.trigger == AutomationTriggerKind::BatteryAbove)
          detail += QString(" %1%").arg(r.battery_pct);
        if (r.trigger == AutomationTriggerKind::Time) detail += " " + QString::fromStdString(r.time_start);
        if (r.trigger == AutomationTriggerKind::TimeRange)
          detail += QString(" %1 – %2").arg(QString::fromStdString(r.time_start), QString::fromStdString(r.time_end));
        if (r.trigger == AutomationTriggerKind::Periodic) detail += QString("（每 %1 分钟）").arg(r.periodic_minutes);
        if (!r.target_name.empty()) detail += " · " + QString::fromStdString(r.target_name);
        if (!r.enabled) detail += "  ·  已停用";
      }
      ui::Card card(target, QString::fromStdString(r.name), detail);
      card.icon(isManual ? 26 : 25);
      card.box->setMinimumHeight(74);
      auto* grip = new ui::Glyph(24);
      grip->setToolTip("顺序控制请展开后使用上移/下移");
      card.row->addWidget(grip);
      auto* expand = card.add(new QToolButton);
      expand->setArrowType(Qt::DownArrow);
      expand->setCheckable(true);
      expand->setFixedSize(32, 32);
      expand->setAccessibleName("展开操作");

      auto* drawer = new QFrame;
      drawer->setObjectName("card");
      drawer->hide();
      auto* dl = new QHBoxLayout(drawer);
      dl->setContentsMargins(16, 10, 16, 10);
      QStringList seq;
      for (const auto& s : r.steps) seq << stepSummary(s);
      auto* summary = ui::label(seq.join("  →  "), "sub");
      summary->setWordWrap(true);
      dl->addWidget(summary, 1);

      auto addBtn = [&](const QString& txt, auto fn, const char* id = nullptr) {
        auto* b = new QPushButton(txt);
        if (id) b->setObjectName(id);
        dl->addWidget(b);
        QObject::connect(b, &QPushButton::clicked, drawer, fn);
        return b;
      };
      if (!isManual) {
        addBtn(r.enabled ? "停用" : "启用", [this, i] {
          rules[i].enabled = !rules[i].enabled;
          persist();
        });
      }
      addBtn("上移", [this, i] {
        if (i == 0) return;
        std::swap(rules[i], rules[i - 1]);
        persist();
      })->setEnabled(i > 0);
      addBtn("下移", [this, i] {
        if (i + 1 >= rules.size()) return;
        std::swap(rules[i], rules[i + 1]);
        persist();
      })->setEnabled(i + 1 < rules.size());
      addBtn("运行", [this, r] { runRule(r); });
      addBtn("编辑", [this, i] { editRule(int(i), false); });
      addBtn("复制", [this, i] {
        auto copy = rules[i];
        copy.id = QUuid::createUuid().toString(QUuid::Id128).toStdString();
        copy.name += " · 副本";
        copy.enabled = false;
        rules.insert(rules.begin() + int(i) + 1, std::move(copy));
        persist();
      });
      addBtn("删除", [this, i] {
        rules.erase(rules.begin() + int(i));
        persist();
      }, "danger");
      target->addWidget(drawer);
      QObject::connect(expand, &QToolButton::toggled, drawer, [drawer, expand](bool open) {
        drawer->setVisible(open);
        expand->setArrowType(open ? Qt::UpArrow : Qt::DownArrow);
      });
    }
    if (!autoCount) autoCards->addWidget(ui::label("暂无自动操作。点击右下角「添加新操作」创建规则。", "sub"));
    if (!quickCount) quickCards->addWidget(ui::label("暂无快捷操作。创建后可从此处或系统托盘一键执行。", "sub"));
    if (quickMenu) quickMenu->menuAction()->setVisible(quickCount > 0);
  }

  void editRule(int index, bool defaultManual) {
    AutomationRule r = index >= 0 ? rules[index] : AutomationRule{};
    if (index < 0) {
      r.id = QUuid::createUuid().toString(QUuid::Id128).toStdString();
      r.trigger = defaultManual ? AutomationTriggerKind::Manual : AutomationTriggerKind::AcConnected;
      r.time_start = "09:00";
      r.time_end = "18:00";
    }
    QDialog dlg(ownerWindow);
    dlg.setWindowTitle(index < 0 ? "添加操作" : "编辑操作");
    dlg.resize(580, 560);
    auto* form = new QFormLayout(&dlg);
    auto* nameEdit = new QLineEdit(QString::fromStdString(r.name));
    nameEdit->setMaxLength(64);
    nameEdit->setPlaceholderText("例如：插电进入性能模式");
    form->addRow("名称", nameEdit);
    auto* enBox = new QCheckBox("启用自动触发");
    enBox->setChecked(r.enabled);
    form->addRow(enBox);
    auto* trig = new QComboBox;
    for (int i = 0; i <= int(AutomationTriggerKind::UserInactivity); ++i)
      trig->addItem(triggerLabel(AutomationTriggerKind(i)), i);
    trig->setCurrentIndex(int(r.trigger));
    form->addRow("触发条件", trig);

    auto* batSpin = new QSpinBox; batSpin->setRange(0, 100); batSpin->setSuffix("%"); batSpin->setValue(r.battery_pct);
    form->addRow("电量阈值", batSpin);
    auto* tStart = new QTimeEdit(QTime::fromString(QString::fromStdString(r.time_start.empty() ? "09:00" : r.time_start), "HH:mm"));
    tStart->setDisplayFormat("HH:mm");
    form->addRow("时间 / 起始", tStart);
    auto* tEnd = new QTimeEdit(QTime::fromString(QString::fromStdString(r.time_end.empty() ? "18:00" : r.time_end), "HH:mm"));
    tEnd->setDisplayFormat("HH:mm");
    form->addRow("结束时间", tEnd);
    auto* periodSpin = new QSpinBox; periodSpin->setRange(1, 1440); periodSpin->setSuffix(" 分钟"); periodSpin->setValue(r.periodic_minutes);
    form->addRow("周期间隔", periodSpin);
    auto* idleSpin = new QSpinBox; idleSpin->setRange(1, 240); idleSpin->setSuffix(" 分钟"); idleSpin->setValue(r.inactivity_minutes);
    form->addRow("空闲时长", idleSpin);
    auto* targetEdit = new QLineEdit(QString::fromStdString(r.target_name));
    targetEdit->setPlaceholderText("进程名或 Wi-Fi SSID");
    form->addRow("目标名称", targetEdit);
    auto* modeCombo = new QComboBox; addModes(modeCombo);
    modeCombo->setCurrentIndex(std::max(0, modeCombo->findData(int(r.trigger_mode))));
    form->addRow("目标性能模式", modeCombo);

    auto updateTrigRows = [=](int kindInt) {
      const auto k = AutomationTriggerKind(kindInt);
      form->setRowVisible(enBox, k != AutomationTriggerKind::Manual);
      form->setRowVisible(batSpin, k == AutomationTriggerKind::BatteryBelow || k == AutomationTriggerKind::BatteryAbove);
      form->setRowVisible(tStart, k == AutomationTriggerKind::Time || k == AutomationTriggerKind::TimeRange);
      form->setRowVisible(tEnd, k == AutomationTriggerKind::TimeRange);
      form->setRowVisible(periodSpin, k == AutomationTriggerKind::Periodic);
      form->setRowVisible(idleSpin, k == AutomationTriggerKind::UserInactivity);
      form->setRowVisible(targetEdit, k == AutomationTriggerKind::ProcessStarted || k == AutomationTriggerKind::ProcessExited ||
                                          k == AutomationTriggerKind::WifiConnected || k == AutomationTriggerKind::WifiDisconnected);
      form->setRowVisible(modeCombo, k == AutomationTriggerKind::PowerModeChanged);
    };
    QObject::connect(trig, &QComboBox::currentIndexChanged, &dlg, updateTrigRows);
    updateTrigRows(trig->currentIndex());

    auto* addRow = new QHBoxLayout;
    auto* actChoice = new QComboBox;
    for (int i = 0; i <= int(AutomationActionKind::Delay); ++i)
      actChoice->addItem(actionLabel(AutomationActionKind(i)), i);
    auto* addBtn = new QPushButton("添加步骤");
    auto* delBtn = new QPushButton("移除");
    addRow->addWidget(actChoice, 1);
    addRow->addWidget(addBtn);
    addRow->addWidget(delBtn);
    form->addRow("动作步骤", addRow);

    auto* stepList = new QListWidget;
    stepList->setDragDropMode(QAbstractItemView::InternalMove);
    stepList->setToolTip("拖动调整顺序，双击修改参数");
    form->addRow("执行顺序", stepList);

    auto promptStep = [&](AutomationStep st) -> std::optional<AutomationStep> {
      using A = AutomationActionKind;
      bool ok = true;
      switch (st.kind) {
        case A::DisplayTurnOff:
        case A::DisplayTurnOn:
        case A::DeactivateGpuKillApps:
        case A::ShowApp:
          st.value.clear();
          return st;
        case A::PowerMode: {
          const QStringList opts{"quiet", "balanced", "performance", "extreme", "custom"};
          const QString picked = QInputDialog::getItem(&dlg, "性能模式", "选择目标模式", opts,
                                                       std::max(0, int(opts.indexOf(QString::fromStdString(st.value)))), false, &ok);
          if (!ok) return std::nullopt;
          st.value = picked.toStdString();
          return st;
        }
        case A::KbdPreset: {
          const QStringList opts{"off", "low", "high"};
          const QString picked = QInputDialog::getItem(&dlg, "键盘背光预设", "选择预设", opts,
                                                       std::max(0, int(opts.indexOf(QString::fromStdString(st.value)))), false, &ok);
          if (!ok) return std::nullopt;
          st.value = picked.toStdString();
          return st;
        }
        case A::FanMaxSpeed:
        case A::ConservationMode:
        case A::RapidCharge:
        case A::OvernightCharge:
        case A::DisplayHdr:
        case A::Overdrive:
        case A::HybridMode:
        case A::FnLock:
        case A::TouchpadLock:
        case A::CameraPower:
        case A::UsbCharging:
        case A::PowerLed:
        case A::SpeakerMute:
        case A::MicrophoneMute:
        case A::Wifi:
        case A::AirplaneMode: {
          const QStringList opts{"on", "off"};
          const QString picked = QInputDialog::getItem(&dlg, actionLabel(st.kind), "状态（on=开启，off=关闭）",
                                                       opts, st.value == "off" ? 1 : 0, false, &ok);
          if (!ok) return std::nullopt;
          st.value = picked.toStdString();
          return st;
        }
        case A::DisplayRefreshRate:
          st.value = std::to_string(QInputDialog::getInt(&dlg, "屏幕刷新率", "目标 Hz（24–1000）",
                                                         st.value.empty() ? 60 : std::stoi(st.value), 24, 1000, 1, &ok));
          return ok ? std::optional{st} : std::nullopt;
        case A::DisplayBrightness:
          st.value = std::to_string(QInputDialog::getInt(&dlg, "内置屏幕亮度", "亮度百分比（1–100）",
                                                         st.value.empty() ? 70 : std::stoi(st.value), 1, 100, 1, &ok));
          return ok ? std::optional{st} : std::nullopt;
        case A::KbdBrightness:
          st.value = std::to_string(QInputDialog::getInt(&dlg, "键盘背光亮度", "数值（0–255）",
                                                         st.value.empty() ? 2 : std::stoi(st.value), 0, 255, 1, &ok));
          return ok ? std::optional{st} : std::nullopt;
        case A::SpeakerVolume:
          st.value = std::to_string(QInputDialog::getInt(&dlg, "扬声器音量", "音量百分比（0–100）",
                                                         st.value.empty() ? 50 : std::stoi(st.value), 0, 100, 1, &ok));
          return ok ? std::optional{st} : std::nullopt;
        case A::Delay:
          st.value = std::to_string(QInputDialog::getInt(&dlg, "等待", "秒（1–3600）",
                                                         st.value.empty() ? 2 : std::stoi(st.value), 1, 3600, 1, &ok));
          return ok ? std::optional{st} : std::nullopt;
        case A::DisplayResolution:
        case A::KbdRgbZones:
        case A::Macro:
        case A::CloseApp:
        case A::Notification:
        case A::PlaySound: {
          const QString hint = st.kind == A::DisplayResolution ? "格式：WIDTHxHEIGHT（如 2560x1600）"
                               : st.kind == A::KbdRgbZones     ? "4 个十六进制颜色，逗号分隔"
                               : st.kind == A::Macro           ? "宏 ID（如 pad0）"
                               : st.kind == A::CloseApp        ? "可执行文件名（不含路径）"
                               : st.kind == A::PlaySound       ? "音频文件绝对路径"
                                                               : "通知内容";
          const QString text = QInputDialog::getText(&dlg, actionLabel(st.kind), hint, QLineEdit::Normal,
                                                     QString::fromStdString(st.value), &ok).trimmed();
          if (!ok || text.isEmpty()) return std::nullopt;
          st.value = text.toStdString();
          return st;
        }
        case A::RunScript: {
          const QString path = QInputDialog::getText(&dlg, "运行脚本/程序", "可执行文件绝对路径",
                                                     QLineEdit::Normal, QString::fromStdString(st.value), &ok).trimmed();
          if (!ok || path.isEmpty()) return std::nullopt;
          const QString argv = QInputDialog::getText(&dlg, "脚本参数", "可选参数（空格分隔，不使用 shell）",
                                                     QLineEdit::Normal, QString::fromStdString(st.args), &ok).trimmed();
          if (!ok) return std::nullopt;
          st.value = path.toStdString();
          st.args = argv.toStdString();
          return st;
        }
      }
      return std::nullopt;
    };

    auto pushItem = [&](const AutomationStep& st, QListWidgetItem* existing = nullptr) {
      auto* item = existing ? existing : new QListWidgetItem(stepList);
      item->setText(stepSummary(st));
      item->setData(Qt::UserRole, QVariantMap{{"kind", int(st.kind)},
                                              {"value", QString::fromStdString(st.value)},
                                              {"args", QString::fromStdString(st.args)},
                                              {"wait", st.wait_for_exit},
                                              {"silent", st.silent}});
    };
    for (const auto& s : r.steps) pushItem(s);

    QObject::connect(addBtn, &QPushButton::clicked, &dlg, [&] {
      const auto k = AutomationActionKind(actChoice->currentData().toInt());
      AutomationStep st; st.kind = k; st.value = defaultStepValue(k).toStdString();
      if (auto chosen = promptStep(st)) pushItem(*chosen);
    });
    QObject::connect(stepList, &QListWidget::itemDoubleClicked, &dlg, [&](QListWidgetItem* item) {
      const auto m = item->data(Qt::UserRole).toMap();
      AutomationStep st{AutomationActionKind(m["kind"].toInt()), m["value"].toString().toStdString(),
                        m["args"].toString().toStdString(), m["wait"].toBool(), m["silent"].toBool()};
      if (auto chosen = promptStep(st)) pushItem(*chosen, item);
    });
    QObject::connect(delBtn, &QPushButton::clicked, &dlg, [&] { delete stepList->takeItem(stepList->currentRow()); });

    auto* errLbl = ui::label("", "sub");
    errLbl->setStyleSheet("color:#ef7d7d;");
    errLbl->setWordWrap(true);
    form->addRow(errLbl);

    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Save | QDialogButtonBox::Cancel);
    form->addRow(buttons);
    QObject::connect(buttons, &QDialogButtonBox::rejected, &dlg, &QDialog::reject);
    QObject::connect(buttons, &QDialogButtonBox::accepted, &dlg, [&] {
      AutomationRule next;
      next.id = r.id;
      next.name = nameEdit->text().trimmed().toStdString();
      next.enabled = enBox->isChecked();
      next.trigger = AutomationTriggerKind(trig->currentIndex());
      next.battery_pct = batSpin->value();
      next.time_start = tStart->time().toString("HH:mm").toStdString();
      next.time_end = tEnd->time().toString("HH:mm").toStdString();
      next.periodic_minutes = periodSpin->value();
      next.inactivity_minutes = idleSpin->value();
      next.target_name = targetEdit->text().trimmed().toStdString();
      next.trigger_mode = llt::PowerMode(modeCombo->currentData().toInt());
      for (int i = 0; i < stepList->count(); ++i) {
        const auto m = stepList->item(i)->data(Qt::UserRole).toMap();
        next.steps.push_back({AutomationActionKind(m["kind"].toInt()),
                              m["value"].toString().toStdString(),
                              m["args"].toString().toStdString(),
                              m["wait"].toBool(), m["silent"].toBool()});
      }
      if (auto ok = llt::validate_automation_rule(next); !ok) {
        errLbl->setText(QString::fromStdString(ok.error()));
        return;
      }
      if (index < 0) rules.push_back(std::move(next));
      else rules[index] = std::move(next);
      dlg.accept();
      persist();
    });
    dlg.exec();
  }

 public:
  Panel(QVBoxLayout* v, QSettings& prefs, QWidget* win, QMenu* menu, bool test,
        std::function<void(const QString&, bool)> statusCb)
      : QObject(v), settings(prefs), ownerWindow(win), quickMenu(menu ? menu->addMenu("快捷操作") : nullptr),
        testMode(test), header(v, "启用", "自动操作需要 Lenovo Legion Toolkit 保持运行。"),
        master(header.add(new ui::Toggle("自动操作"))), autoCards(ui::column(nullptr, 8)),
        quickCards(ui::column(nullptr, 8)), onStatus(std::move(statusCb)) {
    master->setChecked(settings.value("automation/enabled", true).toBool());
    header.icon(25);
    connect(master, &QCheckBox::toggled, this, [this](bool on) { settings.setValue("automation/enabled", on); });

    v->addSpacing(6);
    v->addLayout(autoCards);
    auto* addAuto = new QPushButton("添加新操作");
    addAuto->setObjectName("primary");
    addAuto->setMinimumWidth(134);
    v->addWidget(addAuto, 0, Qt::AlignRight);
    connect(addAuto, &QPushButton::clicked, this, [this] { editRule(-1, false); });

    v->addWidget(ui::label("快捷操作", "group"));
    v->addWidget(ui::label("可从这里或系统托盘菜单手动运行下列操作。", "sub"));
    v->addLayout(quickCards);
    auto* quickBtnRow = new QHBoxLayout;
    quickBtnRow->setSpacing(8);
    auto* expBtn = new QPushButton("导出 rules.ini");
    auto* impBtn = new QPushButton("导入 rules.ini");
    auto* addQuick = new QPushButton("添加新操作");
    addQuick->setObjectName("primary");
    addQuick->setMinimumWidth(134);
    quickBtnRow->addWidget(expBtn);
    quickBtnRow->addWidget(impBtn);
    quickBtnRow->addStretch();
    quickBtnRow->addWidget(addQuick);
    v->addLayout(quickBtnRow);
    connect(addQuick, &QPushButton::clicked, this, [this] { editRule(-1, true); });

    // Load rules: prefer rulesV2, fallback to rules.ini on disk.
    rules = fromVariantList(settings.value("automation/rulesV2").toList());
    if (rules.empty() && !testMode) rules = llt::load_automation_rules();
    // Pre-seed default reference pipelines matching Official Actions.png on first view
    if (rules.empty() && !settings.value("automation/seeded", false).toBool()) {
      AutomationRule ac;
      ac.id = "seed-ac"; ac.name = "当接通交流电源时"; ac.enabled = true;
      ac.trigger = AutomationTriggerKind::AcConnected;
      ac.steps = {{AutomationActionKind::PowerMode, "balanced", "", false, true}};
      AutomationRule dc;
      dc.id = "seed-dc"; dc.name = "当断开交流电源时"; dc.enabled = true;
      dc.trigger = AutomationTriggerKind::AcDisconnected;
      dc.steps = {{AutomationActionKind::PowerMode, "quiet", "", false, true}};
      AutomationRule qa1;
      qa1.id = "seed-qa-quiet"; qa1.name = "切换安静模式"; qa1.enabled = true;
      qa1.trigger = AutomationTriggerKind::Manual;
      qa1.steps = {{AutomationActionKind::PowerMode, "quiet", "", false, true}};
      AutomationRule qa2;
      qa2.id = "seed-qa-gpu"; qa2.name = "停用独立显卡"; qa2.enabled = true;
      qa2.trigger = AutomationTriggerKind::Manual;
      qa2.steps = {{AutomationActionKind::DeactivateGpuKillApps, "", "", false, true}};
      rules = {ac, dc, qa1, qa2};
      if (!testMode) {
        settings.setValue("automation/seeded", true);
        settings.setValue("automation/rulesV2", toVariantList(rules));
      }
    }
    populate();

    connect(expBtn, &QPushButton::clicked, this, [this] {
      const auto path = QFileDialog::getSaveFileName(ownerWindow, "导出自动化规则", "rules.ini", "INI (*.ini)");
      if (path.isEmpty()) return;
      if (auto ok = llt::save_automation_rules(rules, path.toStdString()); !ok)
        header.hint("导出失败 · " + QString::fromStdString(ok.error()));
      else
        header.hint("已导出 " + QString::number(rules.size()) + " 条规则");
    });
    connect(impBtn, &QPushButton::clicked, this, [this] {
      const auto path = QFileDialog::getOpenFileName(ownerWindow, "导入自动化规则", {}, "INI (*.ini)");
      if (path.isEmpty()) return;
      QFile f(path);
      if (!f.open(QIODevice::ReadOnly)) return;
      const auto parsed = llt::parse_automation_rules_ini(f.readAll().toStdString());
      if (!parsed) { header.hint("导入失败 · " + QString::fromStdString(parsed.error())); return; }
      rules = *parsed;
      persist();
      header.hint("已导入 " + QString::number(rules.size()) + " 条规则");
    });

    if (!testMode) {
      auto* locked = new QAction(this);
      locked->setCheckable(true);
      connect(locked, &QAction::toggled, this, [this](bool val) {
        dispatch(val ? AutomationTriggerKind::SessionLocked : AutomationTriggerKind::SessionUnlocked);
      });
      QDBusConnection::sessionBus().connect("org.freedesktop.ScreenSaver", "/ScreenSaver",
          "org.freedesktop.ScreenSaver", "ActiveChanged", locked, SLOT(setChecked(bool)));
      auto* sleeping = new QAction(this);
      sleeping->setCheckable(true);
      connect(sleeping, &QAction::toggled, this, [this](bool val) {
        if (!val) dispatch(AutomationTriggerKind::Resume);
      });
      QDBusConnection::systemBus().connect("org.freedesktop.login1", "/org/freedesktop/login1",
          "org.freedesktop.login1.Manager", "PrepareForSleep", sleeping, SLOT(setChecked(bool)));
    }
    connect(&process, &QProcess::finished, this, [this](int rc, QProcess::ExitStatus st) {
      const auto err = QString::fromUtf8(process.readAllStandardError()).trimmed();
      if (!rc && st == QProcess::NormalExit) runNext();
      else { pendingMode.reset(); runNext(err.isEmpty() ? QString("动作失败") : err); }
    });
    connect(&process, &QProcess::errorOccurred, this, [this](auto e) {
      if (e == QProcess::FailedToStart) { pendingMode.reset(); runNext(process.errorString()); }
    });
  }

  void dispatch(AutomationTriggerKind kind) {
    if (!master->isChecked()) return;
    for (const auto& r : rules)
      if (r.enabled && r.trigger == kind) runRule(r);
  }

  void sample(const llt::SystemSnapshot& s) {
    if (testMode) return;
    Sample cur;
    cur.ac = s.battery.ac_online;
    cur.battery = s.battery.capacity_pct;
    cur.screens = int(QGuiApplication::screens().size());
    const auto now = QTime::currentTime();
    cur.clock = QTime(now.hour(), now.minute());
    cur.mode = s.power_mode;
    cur.hybrid = s.gpu.hybrid_mode;

    // Lid state if exposed by ACPI
    QDir lids("/proc/acpi/button/lid");
    for (const auto& d : lids.entryList(QDir::Dirs | QDir::NoDotAndDotDot)) {
      const auto st = readValue(lids.filePath(d + "/state"));
      if (st.contains("closed")) { cur.lidClosed = true; break; }
      if (st.contains("open")) { cur.lidClosed = false; break; }
    }

    // Game detection (configured in Settings > App Behavior)
    const int detMode = settings.value("gameDetection/mode", 1).toInt();
    if (detMode == 1) cur.gameActive = !s.gpu.blockers.empty();

    if (pendingMode && cur.mode == *pendingMode) {
      if (previous) previous->mode = cur.mode;
      pendingMode.reset();
    } else if (process.state() == QProcess::NotRunning) {
      pendingMode.reset();
    }

    bool needProc = false;
    bool needWifi = false;
    for (const auto& r : rules) {
      if (!r.enabled) continue;
      if (r.trigger == AutomationTriggerKind::ProcessStarted || r.trigger == AutomationTriggerKind::ProcessExited ||
          ((r.trigger == AutomationTriggerKind::GameStarted || r.trigger == AutomationTriggerKind::GameStopped) && detMode == 2))
        needProc = true;
      if (r.trigger == AutomationTriggerKind::WifiConnected || r.trigger == AutomationTriggerKind::WifiDisconnected)
        needWifi = true;
    }
    if (needProc) {
      QDir proc(qEnvironmentVariable("LLT_PROC_ROOT", "/proc"));
      cur.processes.emplace();
      const auto gameList = settings.value("gameDetection/processes").toStringList();
      for (const auto& pid : proc.entryList({"[0-9]*"}, QDir::Dirs | QDir::NoDotAndDotDot, QDir::Unsorted)) {
        const auto target = QFile::symLinkTarget(proc.filePath(pid + "/exe"));
        if (!target.isEmpty()) {
          const auto fn = QFileInfo(target).fileName();
          cur.processes->insert(fn);
          if (detMode == 2 && gameList.contains(fn, Qt::CaseInsensitive)) cur.gameActive = true;
        }
      }
    }
    if (needWifi) {
      const auto nmcli = QStandardPaths::findExecutable("nmcli");
      if (!nmcli.isEmpty()) {
        QProcess p;
        p.start(nmcli, {"-t", "-f", "active,ssid", "dev", "wifi"});
        if (p.waitForFinished(1000)) {
          for (const auto& line : p.readAllStandardOutput().split('\n'))
            if (line.startsWith("yes:")) { cur.wifiSsid = QString::fromUtf8(line.mid(4)).trimmed(); break; }
        }
      }
    }
    if (master->isChecked()) {
      for (const auto& r : rules)
        if (r.enabled && matches(r, previous, cur)) runRule(r);
    }
    previous = std::move(cur);
  }
};
}  // namespace automation_v2

class Window final : public QWidget {
  QSettings settings;
  QVBoxLayout* homePower = nullptr;
  std::function<void()> cycleRate;
  const bool test;
  bool dark;
  QStackedWidget* pages = new QStackedWidget;
  QButtonGroup* nav = new QButtonGroup(this);
  QLabel* heading = label("", "title");
  QPushButton* topLogBadge = nullptr;
  QPushButton* topModelBadge = nullptr;
  QLabel* feedback = label("");
  QTimer clearMessage, poll;
  QSystemTrayIcon* tray = new QSystemTrayIcon(this);
  QMenu* menu = new QMenu(this);
  QGridLayout* groups = nullptr;
  std::array<QWidget*, 4> sections{};
  bool wide = false;
  QFutureWatcher<Update> watcher;
  bool pendingWrite = false;
  Job queued;
  SystemSnapshot snapshot;
  Readings metrics;
  int cpuPct = -1;
  QWidget* sensors = new QWidget;
  QGridLayout* tiles = new QGridLayout(sensors);
  std::array<QFrame*, 4> panels{};
  std::vector<std::function<void(const SystemSnapshot&)>> render;
  Toggle* autoEnabled = nullptr;
  QComboBox* themeChoice = nullptr;
  Wallpaper* wallpaper = nullptr;
  QColor accent;
  const QColor desktopAccent = qApp->palette().color(QPalette::Highlight);
  bool compact = false;
  QComboBox* profile = nullptr;

  void showMessage(QString text, bool error = false) {
    feedback->setText(text);
    feedback->setStyleSheet(error ? (dark ? "color:#ff9d9d" : "color:#ab1515")
                                  : "color:palette(highlight)");
    feedback->show();
    clearMessage.start(7000);
  }

  // Serialise sysfs reads and writes. A refresh in flight must not lose a user action.
  void updateData(Job job = {}) {
    if (job) {
      if (pendingWrite || queued) {
        showMessage("请等待当前操作完成", true);
        return;
      }
      pages->setEnabled(false);
      menu->setEnabled(false);
    }
    if (busy) {
      if (job) queued = std::move(job);
      return;
    }
    busy = true;
    pendingWrite = bool(job);
    watcher.setFuture(QtConcurrent::run([job = std::move(job)] {
      LegionController ctl;
      Result result = job ? job(ctl) : Result{};
      auto snap = ctl.get_snapshot();
      return Update{readMetrics(snap), std::move(snap), ctl.using_daemon(), std::move(result)};
    }));
  }
  bool busy = false;

  void finishUpdate() {
    auto data = watcher.result();
    busy = false;
    if (queued) {
      updateData(std::exchange(queued, Job{}));
      return;
    }
    pages->setEnabled(true);
    menu->setEnabled(true);
    if (pendingWrite) {
      if (data.result)
        showMessage("已应用设置");
      else
        showMessage("操作失败 · " + str(data.result.error()), true);
      pendingWrite = false;
    }
    snapshot = std::move(data.snap);
    const auto& next = data.readings;
    cpuPct = -1;
    if (metrics.total && next.total > metrics.total && next.idle >= metrics.idle)
      cpuPct = std::clamp(qRound(100.0 * (1.0 - double(next.idle - metrics.idle) /
                                                  double(next.total - metrics.total))), 0, 100);
    metrics = std::move(data.readings);
    for (auto& fn : render) fn(snapshot);
    const auto& bat = snapshot.battery;
    QStringList info;
    if (bat.ac_online) info << (*bat.ac_online ? "已接通电源" : "使用电池");
    if (bat.capacity_pct >= 0) info << QString::number(bat.capacity_pct) + "%";
    info << (data.daemon ? "服务已连接" : "本地模式");
    const auto status = info.join("   ·   ");
    setWindowTitle("Lenovo Legion Toolkit " LLT_VERSION "    ·    " + status);
    tray->setToolTip("Lenovo Legion Toolkit\n" + status);
    if (test) QTimer::singleShot(80, this, [this] { runTest(); });
  }

  QVBoxLayout* page(const QString& name, QVBoxLayout* rail) {
    int index = pages->count();
    auto* button = new RailButton(index);
    button->setToolTip(name);
    button->setFixedSize(68, 64);
    button->setIconSize({24, 24});
    button->setToolButtonStyle(Qt::ToolButtonTextUnderIcon);
    button->setText(name);
    button->setCheckable(true);
    button->setCursor(Qt::PointingHandCursor);
    nav->addButton(button, index);
    rail->addWidget(button);
    auto* scroll = new QScrollArea;
    scroll->setWidgetResizable(true);
    auto* body = new QWidget;
    body->setObjectName("page");
    auto* v = column(body, 10);
    v->setAlignment(Qt::AlignTop);
    v->setContentsMargins(0, 0, 12, 18);
    scroll->setWidget(body);
    pages->addWidget(scroll);
    connect(button, &QToolButton::clicked, this, [this, index, name] {
      pages->setCurrentIndex(index);
      heading->setText(name);
      heading->setVisible(index != 0);
      heading->parentWidget()->layout()->activate();
    });
    return v;
  }

  void applyTheme() {
    int mode = themeChoice->currentIndex();
    auto scheme = QGuiApplication::styleHints()->colorScheme();
    dark = mode == 2 || (mode == 0 && scheme != Qt::ColorScheme::Light);
    theme(dark,accent,!wallpaper->image.isNull(),compact);
    for (auto* frame : findChildren<QFrame*>("card")) {
      frame->setMinimumHeight(compact ? 52 : 70);
      if (frame->layout()) frame->layout()->setContentsMargins(
        compact ? QMargins(12,6,12,6) : QMargins(16,11,16,11));
    }
    for (int i=0;i<pages->count();++i) {
      if (auto* scroll = qobject_cast<QScrollArea*>(pages->widget(i))) {
        scroll->setObjectName("pageScroll");
        scroll->viewport()->setObjectName("pageViewport");
        scroll->viewport()->setAutoFillBackground(false);
        scroll->widget()->setAutoFillBackground(false);
      }
    }
    for (auto* b : findChildren<QPushButton*>()) {
      auto id = b->property("categoryIcon");
      if (id.isValid()) b->setIcon(symbol(id.toInt(),qApp->palette().color(QPalette::WindowText)));
      if (b->accessibleName() == "散热与功耗设置")
        b->setIcon(symbol(7,qApp->palette().color(QPalette::WindowText)));
    }
    for (auto* b : nav->buttons()) b->update();
  }

  void layoutGroups() {
    const bool two = width() > 1070;
    if (!groups || (groups->count() && two == wide)) return;
    wide = two;
    const int cols = two ? 4 : 2;
    for (int i = 0; i < 4; ++i) {
      tiles->removeWidget(panels[i]);
      tiles->addWidget(panels[i], i / cols, i % cols);
      tiles->setColumnStretch(i, i < cols ? 1 : 0);
    }
    for (int i = 0; i < 4; i++) {
      groups->removeWidget(sections[i]);
      groups->addWidget(sections[i], two ? i / 2 : i, two ? i % 2 : 0, Qt::AlignTop);
    }
    groups->setColumnStretch(0, 1);
    groups->setColumnStretch(1, two ? 1 : 0);
  }
  void resizeEvent(QResizeEvent* e) override {
    QWidget::resizeEvent(e);
    for (auto* b : nav->buttons()) b->setFixedHeight(std::clamp((height()-62)/9, 48, 72));
    layoutGroups();
  }
  void rememberGeometry() {
    if (!test && settings.value("remember",false).toBool())
      settings.setValue("windowGeometry", saveGeometry());
  }
  void changeEvent(QEvent* e) override {
    QWidget::changeEvent(e);
    if (e->type()==QEvent::WindowStateChange && isMinimized() &&
        settings.value("minimizeTray", false).toBool()) {
      QTimer::singleShot(0,this,[this] {
        if (isMinimized() && tray->isVisible() && QSystemTrayIcon::isSystemTrayAvailable()) hide();
      });
    }
  }
  void closeEvent(QCloseEvent* e) override {
    rememberGeometry();
    if (tray->isVisible() && QSystemTrayIcon::isSystemTrayAvailable() &&
        settings.value("tray", true).toBool()) {
      hide();
      e->ignore();
    } else
      QWidget::closeEvent(e);
  }
  void restore() {
    showNormal();
    raise();
    activateWindow();
  }

  template <class Read, class Write>
  void toggle(QVBoxLayout* v, QString name, Read read, Write write) {
    Card card(v, name);
    const QMap<QString, int> icons{{"关机 USB 供电",9},{"触摸板",12},{"Fn 锁定",13},
                                  {"摄像头供电",14},{"电源按钮指示灯",15},{"屏幕响应时间加速",17}};
    card.icon(icons.value(name,11));
    auto* b = card.add(new Toggle(name));
    render.emplace_back([=](const SystemSnapshot& s) {
      auto value = read(s);
      b->setEnabled(value.has_value());
      b->setChecked(value.value_or(false));
      card.hint(state(value));
    });
    connect(b, &Toggle::clicked, this,
            [this, write](bool on) { updateData([=](auto& ctl) { return write(ctl, on); }); });
  }

  void dashboard(QVBoxLayout* v) {
    tiles->setContentsMargins(0, 0, 0, 0);
    tiles->setSpacing(10);
    v->addWidget(sensors);
    sensors->setVisible(settings.value("sensors", true).toBool());
    const QStringList headings{"CPU", "GPU", "主板", "内存"};
    struct Meter {
      QLabel* text;
      QProgressBar* bar;
      void set(QString value, int level = -1) const {
        text->setText(value.isEmpty() ? "—" : value);
        if (bar) bar->setValue(std::clamp(level, 0, 100));
      }
    };
    std::array<QVBoxLayout*, 4> cols;
    class ModelName final : public QLabel {
     public:
      ModelName() { setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred); }
      void paintEvent(QPaintEvent*) override {
        QPainter p(this);
        p.setPen(palette().color(QPalette::WindowText));
        p.drawText(rect(), Qt::AlignRight | Qt::AlignVCenter,
                   fontMetrics().elidedText(text(), Qt::ElideLeft, width()));
      }
    };
    std::array<ModelName*, 2> models{};
    for (int i = 0; i < 4; ++i) {
      panels[i] = new QFrame;
      panels[i]->setObjectName("card");
      auto* col = cols[i] = column(panels[i], 6);
      col->setContentsMargins(15, 13, 15, 16);
      auto* top = new QHBoxLayout;
      col->addLayout(top);
      top->addWidget(label(headings[i], "sensorTitle"));
      if (i < 2) top->addWidget(models[i] = new ModelName, 1);
      col->addSpacing(i < 2 ? 3 : 0);
    }
    auto row = [&](int i, QString name, bool gauge = true) {
      auto* line = new QHBoxLayout;
      line->setSpacing(6);
      cols[i]->addLayout(line);
      line->addWidget(label(name,"sub"),1);
      auto* value = label("—");
      value->setStyleSheet("font-weight:600;");
      line->addWidget(value);
      QProgressBar* bar = nullptr;
      if (gauge) {
        bar = new QProgressBar;
        bar->setTextVisible(false);
        bar->setFixedSize(50,7);
        bar->setStyleSheet("QProgressBar{background:#dcdcdc;border:0;}QProgressBar::chunk{background:#008aca;}");
        line->addWidget(bar);
      }
      return Meter{value,bar};
    };
    auto split = [&](int i, QString title) {
      cols[i]->addSpacing(10);
      cols[i]->addWidget(label(title,"sensorTitle"));
    };
    auto cpu = row(0,"使用率"), freq = row(0,"核心频率");
    auto fan0 = row(0,"风扇"), temp0 = row(0,"温度"), watts0 = row(0,"功耗",false);
    auto gpuUtil = row(1,"使用率"), vram = row(1,"显存使用率"), gpuFreq = row(1,"核心频率");
    auto fan1 = row(1,"风扇");
    auto* pair = new QHBoxLayout;
    cols[1]->addLayout(pair);
    pair->addWidget(label("核心温度","sub"));
    pair->addStretch();
    Meter temp1{label("—"),nullptr}, vramTemp{label("—"),nullptr};
    pair->addWidget(temp1.text);
    pair->addSpacing(8);
    pair->addWidget(label("显存温度","sub"));
    pair->addStretch();
    pair->addWidget(vramTemp.text);
    auto watts1 = row(1,"功耗",false);
    auto fan2 = row(2,"风扇"), temp2 = row(2,"PCH 温度");
    split(2,"电池");
    auto ac = row(2,"状态",false), level = row(2,"电量");
    auto ram = row(3,"使用率"), ramTemp = row(3,"温度");
    split(3,"磁盘");
    std::array<Meter,2> disks{row(3,"磁盘 1 温度"), row(3,"磁盘 2 温度")};
    for (auto* col : cols) col->addStretch();
    render.emplace_back([=, this, lastEnergy = qint64(-1), lastTime = qint64(0)](const SystemSnapshot& s) mutable {
      auto pct = [](int n) { return n < 0 ? QString("—") : QString::number(n) + "%"; };
      auto name = [](ModelName* field, const QString& value) {
        field->setText(value);
        field->setToolTip(value);
      };
      name(models[0], metrics.cpuName);
      name(models[1], metrics.gpuName);
      cpu.set(pct(cpuPct),cpuPct);
      freq.set(metrics.clock, metrics.cpuClockPct);
      auto cpuPower = metrics.cpuPower;
      if (lastEnergy >= 0 && metrics.energy >= lastEnergy && metrics.sampledAt > lastTime)
        cpuPower = QString::number(double(metrics.energy - lastEnergy) /
                                  (1000. * double(metrics.sampledAt - lastTime)), 'f', 0) + " W";
      lastEnergy = metrics.energy;
      lastTime = metrics.sampledAt;
      watts0.set(cpuPower);
      gpuUtil.set(pct(metrics.gpuPct), metrics.gpuPct);
      gpuFreq.set(metrics.gpuClock, metrics.gpuClockPct);
      vram.set(pct(metrics.vramPct), metrics.vramPct);
      vram.text->setToolTip(metrics.vram);
      watts1.set(metrics.gpuPower);
      ram.set(metrics.memory,metrics.memoryPct);
      ram.text->setToolTip(pct(metrics.memoryPct));
      const auto& b = s.battery;
      ac.set(b.ac_online ? (*b.ac_online ? "已接通电源" : "使用电池") :
             b.status == "Discharging" ? "放电中" : "—");
      level.set(pct(b.capacity_pct),b.capacity_pct);
      std::array<std::optional<double>, 5> hottest{};
      for (const auto& t : s.thermals.temps) {
        auto id = str(t.hwmon_name + " " + t.label).toLower();
        int i = -1;
        if (id.contains("gpu") || id.contains("nvidia") || id.contains("nouveau"))
          i = id.contains("mem") || id.contains("vram") ? 4 : 1;
        else if (id.contains("coretemp") || id.contains("k10temp") || id.contains("cpu") ||
                 id.contains("zenpower")) i = 0;
        else if (id.contains("pch") || id.contains("chipset")) i = 2;
        else if (id.contains("dimm") || id.contains("spd5118") || id.contains("jc42") ||
                 id.contains("ddr")) i = 3;
        if (i >= 0 && (!hottest[i] || t.celsius > *hottest[i])) hottest[i] = t.celsius;
      }
      std::array<Meter, 3> fans{fan0,fan1,fan2};
      for (auto m : fans) m.set({});
      for (const auto& f : s.thermals.fans) {
        auto id = str(f.hwmon_name + " " + f.label).toLower();
        int i = id.contains("gpu") || id.contains("nvidia") || id.contains("nouveau") ? 1 :
                id.contains("cpu") ? 0 : 2;
        fans[i].set(QString::number(f.rpm) + " RPM",
                    f.max_rpm.value_or(0) > 0 ? 100*f.rpm / *f.max_rpm : -1);
      }
      auto temperature = [](Meter m, std::optional<double> degrees) {
        m.set(degrees ? QString::number(*degrees, 'f', 0)+" °C" : "—", qRound(degrees.value_or(0)));
      };
      std::array<Meter,5> temps{temp0,temp1,temp2,ramTemp,vramTemp};
      for (int i = 0; i < 5; ++i) temperature(temps[i], hottest[i]);
      for (int i = 0; i < 2; ++i) temperature(disks[i], metrics.disks[i]);
    });
    groups = new QGridLayout;
    groups->setSpacing(14);
    v->addLayout(groups);
    const QStringList titles{"电源", "显卡", "显示", "其他"};
    std::array<QVBoxLayout*, 4> boxes;
    for (int i = 0; i < 4; i++) {
      sections[i] = new QWidget;
      boxes[i] = column(sections[i], 8);
      boxes[i]->addWidget(label(titles[i], "group"));
    }
    layoutGroups();
    auto [power, gpu, display, other] = boxes;
    homePower = power;
    Card mode(power, "性能模式");
    mode.icon(3);
    auto* custom = mode.add(new QPushButton);
    custom->setFixedSize(43,43);
    custom->setIcon(symbol(7,palette().color(QPalette::WindowText)));
    custom->setIconSize({22,22});
    custom->setAccessibleName("散热与功耗设置");
    custom->setToolTip(custom->accessibleName());
    connect(custom, &QPushButton::clicked, this, [this] { nav->button(3)->click(); });
    profile = mode.add(new QComboBox);
    profile->setMinimumWidth(154);
    profile->setMinimumHeight(43);
    profile->setPlaceholderText("不可用");
    addModes(profile);
    connect(profile, &QComboBox::activated, this,
            [this](int i) { updateData([i](auto& c) { return c.set_power_mode(modes[i]); }); });
    auto* group = new QActionGroup(menu);
    std::array<QAction*, 5> actions{};
    for (int i = 0; i < 5; i++) {
      auto* a = menu->addAction(names[i]);
      actions[i] = a;
      group->addAction(a);
      a->setCheckable(true);
      connect(a, &QAction::triggered, this,
              [this, i] { updateData([i](auto& c) { return c.set_power_mode(modes[i]); }); });
    }
    render.emplace_back([this, mode, actions](const SystemSnapshot& s) {
      const bool present = s.power_mode != Mode::Unknown;
      mode.hint(present ? "更改性能模式，也可以使用 Fn + Q 切换。" : "未检测到平台性能配置");
      profile->setEnabled(present);
      profile->setCurrentIndex(profile->findData(int(s.power_mode)));
      for (int i = 0; i < 5; i++) {
        bool allowed = present && std::ranges::any_of(s.available_power_modes, [i](const auto& n) {
                         return parse_power_mode(n) == modes[i];
                       });
        static_cast<QStandardItemModel*>(profile->model())->item(i)->setEnabled(allowed);
        actions[i]->setEnabled(allowed);
        actions[i]->setChecked(s.power_mode == modes[i]);
      }
    });
    Card chargeMode(power, "电池模式", "选择电池的充电方式。");
    chargeMode.icon(28);
    auto* charge = chargeMode.add(new QComboBox);
    charge->setMinimumWidth(154);
    charge->setMinimumHeight(43);
    charge->addItems({"正常充电", "养护模式", "快速充电"});
    charge->setPlaceholderText("不可用");
    render.emplace_back([charge](const SystemSnapshot& s) {
      const auto& b = s.battery;
      charge->setEnabled(b.conservation_mode || b.rapid_charge);
      charge->setCurrentIndex(!charge->isEnabled() ? -1 : b.rapid_charge.value_or(false) ? 2 :
                              b.conservation_mode.value_or(false) ? 1 : 0);
      auto* model = static_cast<QStandardItemModel*>(charge->model());
      model->item(1)->setEnabled(b.conservation_mode.has_value());
      model->item(2)->setEnabled(b.rapid_charge.has_value());
    });
    connect(charge, &QComboBox::activated, this, [this](int index) {
      updateData([index](const LegionController& c) -> Result {
        const auto b = c.get_snapshot().battery;
        if (index != 2 && b.rapid_charge.value_or(false))
          if (auto r = c.set_rapid_charge(false); !r) return r;
        if (index != 1 && b.conservation_mode.value_or(false))
          if (auto r = c.set_conservation_mode(false); !r) return r;
        if (index == 1) return c.set_conservation_mode(true);
        if (index == 2) return c.set_rapid_charge(true);
        return {};
      });
    });
    auto hw = [this](auto* v, QString name, HardwareSwitch sw, auto field) {
      toggle(
          v, name, [field](auto& s) { return s.switches.*field; },
          [sw](auto& c, bool on) { return c.set_hardware_switch(sw, on); });
    };
    hw(power, "关机 USB 供电", HardwareSwitch::UsbCharging, &HardwareSwitchesState::usb_charging);
    Card graphics(gpu, "显卡工作模式");
    graphics.icon(29);
    auto* gpuMode = graphics.add(new QComboBox);
    gpuMode->setMinimumWidth(154);
    gpuMode->setMinimumHeight(43);
    gpuMode->addItems({"混合模式", "独显直连"});
    gpuMode->setPlaceholderText("只读");
    auto* gpuInfo = graphics.add(new QPushButton);
    gpuInfo->setFixedSize(43, 43);
    gpuInfo->setIcon(symbol(99, palette().color(QPalette::WindowText)));
    gpuInfo->setIconSize({20, 20});
    gpuInfo->setToolTip("查看显卡设备与模式说明");
    gpuInfo->setAccessibleName("显卡工作模式详情");
    connect(gpuInfo, &QPushButton::clicked, this, [this] {
      QStringList lines;
      lines << "当前摘要：" + str(snapshot.gpu.mode_summary);
      if (!snapshot.gpu.devices.empty()) {
        lines << "\n图形设备：";
        for (const auto& d : snapshot.gpu.devices)
          lines << QString("• %1  %2  %3  [%4 / %5]")
                       .arg(str(d.vendor_name), str(d.slot), str(d.driver_model),
                            str(d.runtime_status), str(d.power_state));
      }
      if (!snapshot.gpu.blockers.empty()) {
        lines << "\n占用独显进程：";
        for (const auto& b : snapshot.gpu.blockers)
          lines << QString("• %1 (PID %2)").arg(str(b.name)).arg(b.pid);
      }
      QMessageBox::information(this, "显卡工作模式", lines.join('\n'));
    });
    connect(gpuMode, &QComboBox::activated, this, [this, gpuMode](int i) {
      const auto current = snapshot.gpu.hybrid_mode;
      if (!current || *current == (i == 0)) return;
      gpuMode->setCurrentIndex(*current ? 0 : 1);
      if (QMessageBox::question(this, "显卡工作模式",
            "切换显卡可能需要重启才能生效，请先保存工作。现在切换吗？",
            QMessageBox::Yes | QMessageBox::No, QMessageBox::No) == QMessageBox::Yes)
        updateData([i](auto& c) { return c.set_hybrid_mode(i == 0); });
    });
    render.emplace_back([=](const SystemSnapshot& s) {
      const auto& g = s.gpu;
      gpuMode->setEnabled(g.hybrid_mode.has_value());
      gpuMode->setCurrentIndex(!g.hybrid_mode ? -1 : *g.hybrid_mode ? 0 : 1);
      graphics.hint(g.hybrid_mode ? "根据负载切换显卡工作模式，更改可能需要重启。" : str(g.mode_summary));
    });
    render.emplace_back(addGpuSettings(gpu, settings, test));
    Card screen(display, "显示器");
    screen.icon(11);
    auto* kcm = screen.add(new QPushButton("显示设置"));
    auto kcmshell = QStandardPaths::findExecutable("kcmshell6");
    kcm->setEnabled(!kcmshell.isEmpty());
    connect(kcm, &QPushButton::clicked, this, [this, kcmshell] {
      if (!QProcess::startDetached(kcmshell, {"kcm_kscreen"}))
        showMessage("无法打开 KDE 显示设置", true);
    });

    class DisplayControls final : public QObject {
      Window *owner;
      ui::Card screen, resolution, frequency, hdrCard, backlight, power;
      QComboBox *sizes, *rates;
      ui::Toggle *hdrToggle;
      QSlider *brightness;
      QPushButton *off;
      QString doctor = QStandardPaths::findExecutable("kscreen-doctor");
      QString lightTool = QStandardPaths::findExecutable("brightnessctl");
      QString panel;
      QElapsedTimer last;
      bool busy = false, probing = false;
      QJsonObject output;
      using Done = std::function<void(bool,QByteArray)>;

      void command(QString path, QStringList args, Done done) {
        auto *proc = new QProcess(this);
        auto *timeout = new QTimer(proc);
        timeout->setSingleShot(true);
        connect(timeout,&QTimer::timeout,proc,&QProcess::kill);
        connect(proc,&QProcess::errorOccurred,this,[=](auto err) {
          if (err != QProcess::FailedToStart) return;
          proc->deleteLater();
          done(false,{});
        });
        connect(proc,&QProcess::finished,this,[=](int code,QProcess::ExitStatus status) {
          proc->deleteLater();
          done(!code && status == QProcess::NormalExit, proc->readAllStandardOutput());
        });
        timeout->start(5000);
        proc->start(path,args);
      }

      static QString sizeText(const QJsonObject& mode) {
        auto size = mode["size"].toObject();
        int w = size["width"].toInt(), h = size["height"].toInt();
        return w>0 && h>0 ? QString("%1 × %2").arg(w).arg(h) : QString();
      }

      static QString modeId(const QJsonObject& data) {
        return data["currentModeId"].toVariant().toString();
      }

      static QString id(const QJsonObject& mode) {
        return mode["id"].toVariant().toString();
      }

      void inspect(QString name, std::function<void(QJsonObject)> callback) {
        command(doctor,{"-j"},[=](bool ok,QByteArray data){
          if (ok) {
            auto outputs = QJsonDocument::fromJson(data).object()["outputs"].toArray();
            for (auto item : outputs) {
              auto o = item.toObject();
              if (o["connected"].toBool() && o["enabled"].toBool() && o["name"].toString()==name) {
                callback(o);
                return;
              }
            }
          }
          callback({});
        });
      }

      void fill(QJsonObject data) {
        output=data;
        sizes->clear();
        rates->clear();
        const auto current=modeId(data);
        QJsonObject active;
        const auto modes=data["modes"].toArray();
        for (auto item:modes) {
          auto m=item.toObject();
          auto text=sizeText(m);
          if (text.isEmpty() || id(m).isEmpty() || id(m).contains('.') || m["refreshRate"].toDouble()<=0) continue;
          if (sizes->findText(text)<0) sizes->addItem(text);
          if (id(m)==current) active=m;
        }
        if (!active.isEmpty()) {
          sizes->setCurrentText(sizeText(active));
          for (auto item:modes) {
            auto m=item.toObject();
            const double hz=m["refreshRate"].toDouble();
            if (sizeText(m)!=sizes->currentText() || id(m).isEmpty() || id(m).contains('.') || hz<=0) continue;
            rates->addItem(QString::number(hz,'f',2)+" Hz",id(m));
          }
          rates->setCurrentIndex(rates->findData(current));
        }
        resolution.box->setVisible(!active.isEmpty());
        frequency.box->setVisible(!active.isEmpty());
        sizes->setEnabled(sizes->count()>1);
        rates->setEnabled(rates->count()>1);
        const bool hasHdr = data.contains("hdr") && data.value("hdr").isBool();
        hdrCard.box->setVisible(hasHdr);
        if (hasHdr) {
          QSignalBlocker block(hdrToggle);
          hdrToggle->setChecked(data.value("hdr").toBool());
          hdrCard.hint(hdrToggle->isChecked() ? "已开启高动态范围显示" : "已关闭高动态范围显示");
        }
      }

      void finish(QString error={}) {
        if (!error.isEmpty()) owner->showMessage(error,true);
        busy=false;
        last.invalidate();
        refresh();
      }

      void change(QString desired) {
        const QString name=output["name"].toString(), old=modeId(output);
        if (busy || desired==old || desired.isEmpty() || old.isEmpty() || name.isEmpty()) return;
        busy=true;
        sizes->setEnabled(false);
        rates->setEnabled(false);
        inspect(name,[=,this](QJsonObject before) {
          const auto modes=before["modes"].toArray();
          bool supported=false;
          for (auto item:modes) if (id(item.toObject())==desired) supported=true;
          if (modeId(before)!=old || modes!=output["modes"].toArray() || !supported)
            return finish("显示器配置已变化，请重新选择。");
          const QString prefix="output."+name+".mode.";
          command(doctor,{prefix+desired},[=,this](bool applied,QByteArray) {
            inspect(name,[=,this](QJsonObject after) {
              if (modeId(after)==old) return finish("显示模式未生效。");
              if (applied && modeId(after)==desired) {
                QMessageBox ask(QMessageBox::Question,"显示设置","保留新的显示模式？",
                                QMessageBox::Yes|QMessageBox::No,owner);
                ask.setDefaultButton(QMessageBox::No);
                ask.button(QMessageBox::Yes)->setText("保留");
                ask.button(QMessageBox::No)->setText("还原");
                QTimer timer;
                int seconds=15;
                ask.setInformativeText("15 秒后自动还原。");
                connect(&timer,&QTimer::timeout,&ask,[&]{
                  ask.setInformativeText(QString("%1 秒后自动还原。").arg(--seconds));
                  if (!seconds) ask.reject();
                });
                timer.start(1000);
                if (ask.exec()==QMessageBox::Yes) return finish();
              }
              command(doctor,{prefix+old},[=,this](bool,QByteArray){
                inspect(name,[=,this](QJsonObject restored){
                  finish(modeId(restored)==old ? QString() : QString("无法确认已还原，请检查 KDE 显示设置。"));
                });
              });
            });
          });
        });
      }

      void readBrightness() {
        if (lightTool.isEmpty() || brightness->isSliderDown()) return;
        auto root=qEnvironmentVariable("LLT_SYSFS_ROOT","/sys")+"/class/backlight";
        auto devices=QDir(root).entryList(QDir::Dirs|QDir::NoDotAndDotDot);
        panel=devices.value(0);
        auto read=[&](QString attr){
          QFile f(root+"/"+panel+"/"+attr);
          bool valid=false;
          int n=f.open(QIODevice::ReadOnly) ? f.readAll().trimmed().toInt(&valid) : -1;
          return valid?n:-1;
        };
        int max=read("max_brightness"), value=read("brightness");
        bool valid=!panel.isEmpty() && max>0 && value>=0 && value<=max;
        backlight.box->setVisible(valid);
        if (valid) {
          QSignalBlocker block(brightness);
          brightness->setValue(qRound(100.0*value/max));
          backlight.hint(QString("%1%").arg(brightness->value()));
        }
      }

     public:
      DisplayControls(Window* win,QVBoxLayout* v,ui::Card card)
          : QObject(v), owner(win), screen(card), resolution(v,"分辨率"), frequency(v,"刷新率"),
            hdrCard(v,"HDR"), backlight(v,"内置屏幕亮度"), power(v,"关闭显示器"),
            sizes(resolution.add(new QComboBox)), rates(frequency.add(new QComboBox)),
            hdrToggle(hdrCard.add(new ui::Toggle("HDR"))),
            brightness(backlight.add(new QSlider(Qt::Horizontal))), off(power.add(new QPushButton("关闭"))) {
        for(auto box:{resolution.box,frequency.box,hdrCard.box,backlight.box,power.box}) box->hide();
        hdrCard.icon(11);
        connect(hdrToggle,&ui::Toggle::clicked,this,[this](bool on){
          const QString name=output["name"].toString();
          if (name.isEmpty() || doctor.isEmpty()) return;
          hdrToggle->setEnabled(false);
          command(doctor,{QString("output.%1.hdr.%2").arg(name,on?"enable":"disable")},
                  [this,on](bool ok,QByteArray){
                    hdrToggle->setEnabled(true);
                    if (!ok) {
                      QSignalBlocker b(hdrToggle);
                      hdrToggle->setChecked(!on);
                      owner->showMessage("切换 HDR 失败，当前显示器或桌面可能不支持。",true);
                    } else hdrCard.hint(on ? "已开启高动态范围显示" : "已关闭高动态范围显示");
                  });
        });
        for(auto combo:{sizes,rates}) combo->setMinimumWidth(154);
        brightness->setRange(1,100);
        brightness->setMinimumWidth(154);
        brightness->setTracking(false);
        connect(brightness,&QSlider::valueChanged,this,[this](int n){
          brightness->setEnabled(false);
          command(lightTool,{"--class=backlight","--device="+panel,"set",QString::number(n)+"%"},
                  [this](bool ok,QByteArray){
                    brightness->setEnabled(true);
                    if (!ok) owner->showMessage("调节背光失败，请检查设备权限。",true);
                    readBrightness();
                  });
        });
        connect(rates,&QComboBox::activated,this,[this](int i){ change(rates->itemData(i).toString()); });
        connect(sizes,&QComboBox::activated,this,[this](int i){
          double current=0, distance=1e6;
          QString chosen;
          const auto modes=output["modes"].toArray();
          for (auto item:modes) {
            auto m=item.toObject();
            if(id(m)==modeId(output)) current=m["refreshRate"].toDouble();
          }
          for(auto item:modes) {
            auto m=item.toObject();
            double hz=m["refreshRate"].toDouble(), delta=qAbs(hz-current);
            if (sizeText(m)==sizes->itemText(i) && !id(m).isEmpty() && !id(m).contains('.') && hz>0 && delta<distance) {
              distance=delta;
              chosen=id(m);
            }
          }
          change(chosen);
        });
        connect(off,&QPushButton::clicked,this,[this]{
          off->setEnabled(false);
          command(doctor,{"--dpms","off"},[this](bool ok,QByteArray){
            off->setEnabled(true);
            if (!ok) owner->showMessage("关闭显示器失败。",true);
          });
        });
      }
      void cycle() {
        if (busy || rates->count()<2) return owner->showMessage("没有其他可用刷新率",true);
        auto excluded=owner->settings.value("excludedHz").toStringList();
        for (int i=1;i<rates->count();++i) {
          int n=(rates->currentIndex()+i)%rates->count();
          if (!excluded.contains(QString::number(qRound(rates->itemText(n).section(' ',0,0).toDouble()))))
            return change(rates->itemData(n).toString());
        }
        owner->showMessage("其他刷新率已排除",true);
      }
      void refresh() {
        auto* out=owner->screen();
        if (!out) return;
        auto size=out->size()*out->devicePixelRatio();
        screen.hint(QString("%1   ·   %2 × %3   ·   %4 Hz   ·   %5%").arg(out->name())
                      .arg(size.width()).arg(size.height()).arg(qRound(out->refreshRate()))
                      .arg(qRound(out->devicePixelRatio()*100)));
        if (owner->test || busy || probing) return;
        readBrightness();
        if (doctor.isEmpty() || (last.isValid() && last.elapsed()<10000 && (output.isEmpty() || out->name()==output["name"].toString()))) return;
        last.start();
        probing=true;
        inspect(out->name(),[this](QJsonObject data){
          probing=false;
          if (!busy && (data!=output || !sizes->isEnabled() || !rates->isEnabled())) fill(data);
        });
        if (QGuiApplication::platformName().startsWith("wayland"))
          command(doctor,{"--dpms","show"},[this](bool ok,QByteArray data){
            power.box->setVisible(ok && data.contains("dpms mode for screen"));
          });
      }
    };
    auto* monitor=new DisplayControls(this,display,screen);
    cycleRate = [monitor]{ monitor->cycle(); };
    render.emplace_back([monitor](const SystemSnapshot&){ monitor->refresh(); });
    hw(display, "屏幕响应时间加速", HardwareSwitch::Overdrive, &HardwareSwitchesState::overdrive);
    hw(other, "触摸板", HardwareSwitch::Touchpad, &HardwareSwitchesState::touchpad);
    hw(other, "Fn 锁定", HardwareSwitch::FnLock, &HardwareSwitchesState::fn_lock);
    hw(other, "摄像头供电", HardwareSwitch::CameraPower, &HardwareSwitchesState::camera_power);
    toggle(
        other, "电源按钮指示灯",
        [](auto& s) -> std::optional<bool> {
          if (!s.power_led.available) return {};
          return s.power_led.brightness > 0;
        },
        [](auto& c, bool on) {
          return c.set_power_led(on ? c.get_snapshot().power_led.max_brightness : 0);
        });
  }

  void battery(QVBoxLayout* v) {
    class BatteryIcon final : public QWidget {
     public:
      int level = -1;
      void paintEvent(QPaintEvent*) override {
        QPainter p(this);
        p.setRenderHint(QPainter::Antialiasing);
        p.scale(width() / 120., height() / 120.);
        const QColor ink = palette().color(QPalette::WindowText);
        p.setPen(QPen(ink, 7.5));
        p.drawRoundedRect(QRectF(13.75, 33.75, 82.5, 52.5), 11, 11);
        p.setPen(Qt::NoPen);
        p.setBrush(ink);
        p.drawRoundedRect(QRectF(96, 50, 14, 20), 5, 5);
        if (level > 0)
          p.drawRoundedRect(QRectF(25, 45, 60 * std::min(level, 100) / 100., 30), 4, 4);
      }
    };
    v->setSpacing(10);
    auto* header = new QHBoxLayout;
    header->setSpacing(20);
    auto* icon = new BatteryIcon;
    icon->setFixedSize(120, 120);
    header->addWidget(icon);
    auto* text = column(nullptr, 4);
    auto* percent = label("—");
    percent->setStyleSheet("font-size:40px;font-weight:600;");
    auto* detail = label("", "sub");
    detail->setStyleSheet("font-size:20px;font-weight:500;");
    detail->setWordWrap(true);
    text->addWidget(percent);
    text->addWidget(detail);
    header->addLayout(text, 1);
    header->setAlignment(text, Qt::AlignVCenter);
    v->addLayout(header);
    v->addSpacing(16);
    auto value = [v](QString title, QString hint) {
      Card card(v, title, hint);
      card.box->setMinimumHeight(90);
      auto* output = card.add(label("—"));
      output->setStyleSheet("font-size:17px;");
      output->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
      output->setTextInteractionFlags(Qt::TextSelectableByMouse);
      return output;
    };
    auto* temp = value("电池温度", "当前电池温度。");
    v->addSpacing(10);
    auto* rate = value("电池充放电功率", "【+】为电池充电，【-】为电池放电。");
    auto* minimum = value("最小放电功率", "电池在充电(+)或放电(-)时的最小功率。");
    auto* maximum = value("最大放电功率", "电池在充电(+)或放电(-)时的最大功率。");
    auto* remaining = value("当前容量", "当前电池容量。");
    auto* capacity = value("满电容量", "当电池充满电时的容量。");
    auto* design = value("设计容量", "电池设计容量。");
    auto* health = value("电池健康度", "满电容量占设计容量的百分比。");
    auto* duration = value("电池使用时间", "本次断开电源后，工具箱监测到的使用时长。");
    auto* cycles = value("循环次数", "电池充放电循环次数。");
    auto* model = value("制造商与型号", "电池制造商与型号。");
    auto* voltage = value("电池电压", "当前电池电压。");
    auto* charge = value("充电方式", "当前电池充电方式。");
    v->addSpacing(10);
    Card thresholds(v, "充电阈值");
    auto *start = thresholds.add(spin(0, 99, 0)), *end = thresholds.add(spin(1, 100, 100));
    start->setSuffix("%");
    end->setSuffix("%");
    start->setAccessibleName("开始充电");
    end->setAccessibleName("停止充电");
    auto* apply = thresholds.add(new QPushButton("应用"));
    connect(apply, &QPushButton::clicked, this, [=, this] {
      int a = start->value(), b = end->value();
      if (a >= b) {
        showMessage("起始值应小于停止充电的阈值", true);
        return;
      }
      updateData([a, b](auto& c) { return c.set_charge_thresholds(a, b); });
    });
    render.emplace_back([=, this, initialized = false,
                         previous = std::string{}, low = 0., high = 0.](const SystemSnapshot& s) mutable {
      const auto& b = s.battery;
      icon->level = b.capacity_pct;
      icon->update();
      percent->setText(b.capacity_pct < 0 ? "—" : QString::number(b.capacity_pct) + "%");
      const bool discharging = b.status == "Discharging";
      QString desc;
      if (!b.present) desc = "未检测到电池";
      else if (discharging)
        desc = metrics.runtime.isEmpty() ? "正在使用电池" : "预估剩余时间：" + metrics.runtime;
      else if (b.status == "Charging") desc = "已插入电源适配器，充电中...";
      else if (b.status == "Full") desc = "已充满";
      else if (b.ac_online.value_or(false)) desc = "已插入电源适配器，未充电...";
      else desc = b.status == "Not charging" ? "未充电" : "电池状态未知";
      detail->setText(desc);
      detail->setToolTip(str(b.name));
      auto show = [](QLabel* field, const QString& reading) {
        field->setText(reading.isEmpty() ? QStringLiteral("—") : reading);
      };
      show(temp, b.has_temp ? QString::number(b.temp_celsius, 'f', 1) + " °C" : QStringLiteral("— °C"));
      show(remaining, metrics.remaining);
      show(capacity, metrics.capacity);
      show(design, metrics.design);
      show(model, metrics.model);
      show(health, b.health_pct >= 0 ? QString::number(b.health_pct, 'f', 1) + "%" : QString{});
      show(cycles, b.cycle_count >= 0 ? QString::number(b.cycle_count) : QString{});
      show(voltage, b.voltage_volts > 0 ? QString::number(b.voltage_volts, 'f', 2) + " V" : QString{});
      show(charge, b.charge_type ? str(*b.charge_type) : QString{});
      duration->setText(b.present && discharging ? lltBatteryElapsed(settings) : "—");
      if (!b.present || b.status == "Unknown" || (b.power_watts == 0 && (discharging || b.status == "Charging"))) {
        for (auto* field : {rate, minimum, maximum}) field->setText("—");
        previous.clear();
      } else {
        double watts = std::abs(b.power_watts);
        if (discharging) watts = -watts;
        if (previous != b.status) low = high = watts;
        previous = b.status;
        low = std::min(low, watts);
        high = std::max(high, watts);
        auto formatted = [](double w) { return QString::number(w, 'f', 2) + " W"; };
        rate->setText(formatted(watts));
        minimum->setText(formatted(low));
        maximum->setText(formatted(high));
      }
      const bool valid = b.charge_start_threshold && b.charge_end_threshold;
      thresholds.box->setEnabled(valid);
      if (valid && !initialized) {
        start->setValue(*b.charge_start_threshold);
        end->setValue(*b.charge_end_threshold);
        initialized = true;
      }
      thresholds.hint(valid ? QString("当前从 %1% 充至 %2%")
                                  .arg(*b.charge_start_threshold)
                                  .arg(*b.charge_end_threshold)
                            : "未检测到阈值接口");
    });
  }
  void keyboard(QVBoxLayout* v) {
    v = addLampEditor(v, test);
    Card level(v, "亮度");
    level.icon(46);
    level.box->setMinimumHeight(60);
    auto* slider = level.add(new TickedSlider(Qt::Horizontal));
    slider->setFixedSize(220, 36);
    slider->setTickPosition(QSlider::TicksBelow);
    slider->setTickInterval(1);
    slider->setStyleSheet("QSlider::groove:horizontal{height:4px;background:palette(mid);border-radius:2px;margin-bottom:8px;}"
                          "QSlider::sub-page:horizontal{height:4px;background:palette(highlight);border-radius:2px;margin-bottom:8px;}"
                          "QSlider::handle:horizontal{width:16px;height:16px;margin:-6px 0;background:palette(highlight);border:2px solid palette(button);border-radius:8px;}");
    auto* presets = new QMenu(slider);
    slider->setContextMenuPolicy(Qt::CustomContextMenu);
    slider->setToolTip("拖动调整亮度，右键选择预设");
    connect(slider, &QSlider::customContextMenuRequested, this,
            [=](QPoint p) { presets->popup(slider->mapToGlobal(p)); });
    connect(slider, &QSlider::valueChanged, this, [this, slider](int n) {
      if (!slider->isSliderDown()) updateData([n](auto& c) { return c.set_kbd_brightness(n); });
    });
    connect(slider, &QSlider::sliderReleased, this, [this, slider] {
      updateData([n = slider->value()](auto& c) { return c.set_kbd_brightness(n); });
    });
    for (auto [text, value] : std::initializer_list<std::pair<const char*, KbdPreset>>{
             {"关闭", KbdPreset::Off}, {"低", KbdPreset::Low}, {"高", KbdPreset::High}}) {
      presets->addAction(text, this, [this, value] {
        updateData([value](auto& c) { return c.set_kbd_preset(value); });
      });
    }
    v->addSpacing(8);
    auto* profiles = new QButtonGroup(this);
    auto* bar = new QHBoxLayout;
    bar->setSpacing(8);
    v->addLayout(bar);
    for (int i = 1; i <= 6; ++i) {
      auto* b = new QPushButton(QString::number(i));
      b->setAccessibleName(QString("灯光配置 %1").arg(i));
      b->setCheckable(true);
      b->setFixedHeight(34);
      b->setStyleSheet("QPushButton {background:palette(button); font-size:15px;}"
                       "QPushButton:hover {border-color:palette(highlight);}"
                       "QPushButton:checked {background:palette(highlight);color:palette(highlighted-text);}");
      profiles->addButton(b, i);
      bar->addWidget(b, 1);
    }
    v->addSpacing(10);

    class KeyboardView final : public QWidget {
      struct Lamp { QRectF rect; int hue; int zone; };
      QList<Lamp> lamps;
      QRectF area() const {
        double w = qMin(width() * 0.67, height() * 1262.0 / 694);
        return {(width()-w)/2, 0, w, w * 694 / 1262};
      }
     public:
      std::array<QPushButton*, 4> zones{};
      bool example = false;
      KeyboardView() {
        auto policy = QSizePolicy(QSizePolicy::Expanding, QSizePolicy::Preferred);
        policy.setHeightForWidth(true);
        setSizePolicy(policy);
        setMinimumHeight(210);
        setCursor(Qt::PointingHandCursor);
        setToolTip("点击键帽切换分区，示意图中的灯条不单独控制");
        auto lamp = [this](int x, int y, int w, int h, int hue) {
          lamps.append(Lamp{QRectF(x,y,w,h), hue, std::clamp((x+w/2-125)/253, 0, 3)});
        };
        lamp(989,53,178,49,241);
        lamp(99,143,172,31,74); lamp(277,143,173,31,125);
        lamp(813,143,173,31,248); lamp(992,143,172,31,2);
        int side[]{46,33,33,54,263,268,0,318};
        for (int i=0; i<8; ++i) lamp(i<4?55:1171, 180+91*(i%2)+246*((i/2)%2),37,84,side[i]);
        int strip[]{93,155,231,253,265,271};
        for (int i=0; i<6; ++i) lamp(99+179*i,607,172,31,strip[i]);
        int top[]{220,217,214,210,207,204,198,190,181,170,136,115,100,93,86,81,79,76,74,73,70};
        for (int i=0; i<21; ++i) lamp(123+qRound(49.4*i),205,44,37,top[i]);
        auto row = [&](int y, std::initializer_list<int> hues, std::initializer_list<int> widths) {
          int x=123, i=0;
          for (int hue : hues) {
            int w = i < int(widths.size()) ? widths.begin()[i] : 50;
            if (hue>=0) lamp(x,y,w,50,hue);
            x+=w+6;
            ++i;
          }
        };
        row(248,{222,220,220,217,217,215,213,210,197,181,119,101,87,76,72,68,66,63},
                 {38,50,50,50,50,50,50,50,50,50,50,50,50,50,80});
        row(304,{229,228,225,224,221,219,218,211,204,195,114,88,71,65,61,60,60},{69});
        row(359,{237,233,230,228,227,223,220,217,212,54,54,54,54,54,54,53},
                 {87,50,50,50,50,50,50,50,50,50,50,50,50,86});
        row(415,{239,239,238,237,236,234,234,245,260,348,18,35,40,42,44},
                 {115,50,50,50,50,50,50,50,50,50,50,50,115});
        row(471,{244,244,244,247,250,334,0,-1,32,-1,40,43},
                 {59,50,50,50,273,50,50,50,50,50,105});
        lamp(1090,304,50,105,54); lamp(1090,415,50,105,42);
        for(int i=0;i<3;++i) lamp(746+56*i,526,50,50,15+6*i);
      }
      void resizeEvent(QResizeEvent*) override {
        const int desired = heightForWidth(width());
        if (minimumHeight() != desired) setMinimumHeight(desired);
        int y=0;
        for(auto* b : findChildren<QPushButton*>()) {
          b->move(qMin(width()-44, int(area().right()+width()*0.04)), y);
          y+=43;
        }
      }
      int heightForWidth(int w) const override { return std::max(195, qRound(w * 0.67 * 694 / 1262)); }
      QSize sizeHint() const override { return {900,heightForWidth(900)}; }
      void paintEvent(QPaintEvent*) override {
        QPainter p(this);
        p.setRenderHint(QPainter::Antialiasing);
        auto a=area();
        p.translate(a.topLeft());
        p.scale(a.width()/1262,a.width()/1262);
        const QColor edge = palette().color(QPalette::WindowText).lightness()>128 ? QColor("#404143") : QColor("#d8d8d8");
        p.setPen(QPen(edge,3));
        p.drawRoundedRect(QRectF(2,2,1258,690),13,13);
        p.setPen(Qt::NoPen);
        for(auto& l : lamps) {
          auto* zone=zones[l.zone];
          QColor c=example ? QColor::fromHsv(l.hue,235,250) : zone->property("color").value<QColor>();
          p.setBrush(edge);
          p.drawRoundedRect(l.rect,7,7);
          p.setBrush(zone->isChecked() ? c : c.darker(350));
          p.drawRoundedRect(l.rect.adjusted(6,6,-6,-6),3,3);
        }
      }
      void mousePressEvent(QMouseEvent* e) override {
        if(e->button()!=Qt::LeftButton) return;
        auto a=area();
        auto point=(e->position()-a.topLeft()) * (1262/a.width());
        for(auto& l : lamps) if(l.rect.contains(point)) { zones[l.zone]->click(); break; }
      }
    };
    auto* board = new KeyboardView;
    v->addWidget(board);
    Card select(v, "目标区域", "点击任意键可选择或取消整个分区。");
    auto& zones = board->zones;
    for (int i=0; i<4; ++i) {
      zones[i]=select.add(new QPushButton(QString::number(i+1)));
      zones[i]->setFixedWidth(42);
      zones[i]->setAccessibleName(QString("第 %1 区").arg(i+1));
      zones[i]->setCheckable(true);
      zones[i]->setChecked(true);
    }
    for(int i=0; i<3; ++i) {
      auto* tool=new QPushButton(QStringList{"☑","☐","⟳"}.at(i),board);
      auto name=QStringList{"全选","取消全选","反选"}.at(i);
      tool->setToolTip(name);
      tool->setAccessibleName(name);
      tool->setFixedSize(44,35);
      tool->setStyleSheet("font-size:21px;background:palette(button);padding:0;");
      connect(tool,&QPushButton::clicked,this,[=] {
        for(auto* b:zones) b->setChecked(i==2?!b->isChecked():i==0);
      });
    }
    Card effect(v, "静态灯效", "颜色按四区配置。保存到本机后，可单独应用到键盘。");
    auto* color = effect.add(new QPushButton("设置颜色"));
    auto* gradient = effect.add(new QPushButton("渐变配色"));
    auto* save = effect.add(new QPushButton("保存配置"));
    auto* write = effect.add(new QPushButton("应用"));
    auto repaintZones = [=] {
      int count = 0;
      for (int i = 0; i < 4; ++i) {
        const auto c = zones[i]->property("color").value<QColor>();
        bool selected = zones[i]->isChecked();
        count += selected;
        auto style = QString("QPushButton {background:%1; color:%2; border:1px solid %3;"
                             "border-radius:4px; padding:0; min-height:22px; font-size:11px;}"
                             "QPushButton:hover {border:2px solid palette(highlight);}")
                         .arg(c.name(), c.lightness() < 126 ? "white" : "black",
                              selected ? "palette(highlight)" : "transparent");
        zones[i]->setStyleSheet(style);
        board->update();
      }
      color->setEnabled(count > 0);
      gradient->setEnabled(count > 1);
      select.hint(QString("已选择 %1 个区，点击键帽切换分区。").arg(count));
    };
    for (auto* b : zones) connect(b, &QPushButton::toggled, this, repaintZones);
    auto recolor = [=, this](bool blend) {
      QList<QPushButton*> chosen;
      for (auto* b : zones) if (b->isChecked()) chosen.append(b);
      if (chosen.isEmpty()) return;
      auto start = QColorDialog::getColor(chosen.first()->property("color").value<QColor>(), this,
                                          blend ? "起始颜色" : "选择颜色");
      if (!start.isValid()) return;
      auto end = blend ? QColorDialog::getColor(chosen.last()->property("color").value<QColor>(),
                                                 this, "结束颜色") : start;
      if (!end.isValid()) return;
      for (int i = 0; i < chosen.size(); ++i) {
        const double t = blend ? double(i) / (chosen.size() - 1) : 0;
        auto mix = [t](int a, int b) { return qRound(a + (b - a) * t); };
        chosen[i]->setProperty("color", QColor(mix(start.red(), end.red()), mix(start.green(), end.green()),
                                               mix(start.blue(), end.blue())));
      }
      repaintZones();
      board->example = false; board->update();
      effect.hint("预览已更新，切换配置前请先保存。");
    };
    connect(color, &QPushButton::clicked, this, [=] { recolor(false); });
    connect(gradient, &QPushButton::clicked, this, [=] { recolor(true); });
    auto load = [=, this](int index) {
      auto saved = settings.value(QString("lighting/profile%1").arg(index)).toStringList();
      for (int i = 0; i < 4; ++i) {
        board->example = saved.isEmpty() && !snapshot.keyboard.supports_rgb_zones;
        auto z = snapshot.keyboard.zones[i];
        QColor c(saved.value(i));
        if (!c.isValid()) c = snapshot.keyboard.supports_rgb_zones
                                   ? QColor(z.r, z.g, z.b) : QColor::fromHsv(215 - 55*i, 210, 210);
        zones[i]->setProperty("color", c);
      }
      repaintZones();
      effect.hint(saved.isEmpty() ? "此配置尚未保存，当前显示设备颜色或示例配色。" : "已载入本机配置，点击应用写入设备。");
    };
    connect(profiles, &QButtonGroup::idClicked, this, load);
    connect(save, &QPushButton::clicked, this, [=, this] {
      board->example = false; board->update();
      QStringList saved;
      for (auto* b : zones) saved << b->property("color").value<QColor>().name();
      int index = profiles->checkedId();
      settings.setValue(QString("lighting/profile%1").arg(index), saved);
      settings.setValue("lighting/last", index);
      settings.sync();
      effect.hint(settings.status() == QSettings::NoError ? QString("配置 %1 已保存。").arg(index) : "保存失败");
    });
    connect(write, &QPushButton::clicked, this, [this, zones] {
      std::array<RgbColor, 4> values{};
      for (int i = 0; i < 4; ++i) {
        auto c = zones[i]->property("color").value<QColor>();
        values[i] = {uint8_t(c.red()), uint8_t(c.green()), uint8_t(c.blue())};
      }
      updateData([values](auto& c) { return c.set_kbd_rgb_zones(values); });
    });
    render.emplace_back([=, this, first = true](const SystemSnapshot& s) mutable {
      const auto& k = s.keyboard;
      level.box->setEnabled(k.available);
      level.box->setToolTip(k.available ? QString("当前 %1 / %2").arg(k.brightness).arg(k.max_brightness)
                                      : "未发现键盘背光设备");
      if (k.available && !slider->isSliderDown()) {
        QSignalBlocker block(slider);
        slider->setRange(0, k.max_brightness);
        slider->setValue(k.brightness);
      }
      write->setEnabled(k.supports_rgb_zones);
      write->setText(k.supports_rgb_zones ? "应用" : "无四区接口");
      if (first) {
        int index = qBound(1, settings.value("lighting/last", 1).toInt(), 6);
        profiles->button(index)->setChecked(true);
        load(index);
        first = false;
      }
    });
  }



  void cooling(QVBoxLayout* v) {
    Card temps(v, "温度传感器"), fans(v, "风扇转速");
    render.emplace_back([=](const SystemSnapshot& s) {
      QStringList t, f;
      for (const auto& a : s.thermals.temps)
        t << str(a.hwmon_name + "  " + a.label) + "    " + QString::number(a.celsius, 'f', 1) + " °C";
      for (const auto& a : s.thermals.fans) {
        auto text = str(a.hwmon_name + "  " + a.label) + "    " + QString::number(a.rpm) + " RPM";
        if (a.target_rpm) text += QString("    目标 %1 RPM").arg(*a.target_rpm);
        f << text;
      }
      temps.hint(t.isEmpty() ? "暂无读数" : t.join('\n'));
      fans.hint(f.isEmpty() ? "暂无读数" : f.join('\n'));
    });
    v->addWidget(label("自定义风扇曲线", "group"));
    class FanCurveCanvas final : public QWidget {
     public:
      std::vector<FanCurvePoint> points;
      bool editable = false;
      int dragging = -1;
      std::function<void(const std::vector<FanCurvePoint>&)> onChanged;
      explicit FanCurveCanvas() {
        setMinimumHeight(112);
        setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
        setMouseTracking(true);
      }
      QRectF plotRect() const { return QRectF(46, 14, width() - 62, height() - 36); }
      QPointF toScreen(const FanCurvePoint& pt) const {
        const auto r = plotRect();
        const double maxY = (!points.empty() && points.back().rpm_or_pct > 100) ? 6000.0 : 100.0;
        return {r.left() + std::clamp(pt.temp_c, 0, 100) / 100.0 * r.width(),
                r.bottom() - std::clamp<double>(pt.rpm_or_pct, 0, maxY) / maxY * r.height()};
      }
      FanCurvePoint fromScreen(QPointF p) const {
        const auto r = plotRect();
        const double maxY = (!points.empty() && points.back().rpm_or_pct > 100) ? 6000.0 : 100.0;
        const int t = std::clamp(qRound((p.x() - r.left()) / qMax(1.0, r.width()) * 100.0), 0, 100);
        const int v = std::clamp(qRound((r.bottom() - p.y()) / qMax(1.0, r.height()) * maxY), 0, int(maxY));
        return {t, v};
      }
      void paintEvent(QPaintEvent*) override {
        QPainter p(this);
        p.setRenderHint(QPainter::Antialiasing);
        const auto r = plotRect();
        const auto fg = palette().color(QPalette::WindowText);
        const auto accent = palette().color(QPalette::Highlight);
        QColor grid = fg; grid.setAlpha(35);
        p.setPen(QPen(grid, 1, Qt::DashLine));
        for (int i = 0; i <= 4; ++i) {
          const double y = r.top() + r.height() * i / 4.0;
          const double x = r.left() + r.width() * i / 4.0;
          p.drawLine(QPointF(r.left(), y), QPointF(r.right(), y));
          p.drawLine(QPointF(x, r.top()), QPointF(x, r.bottom()));
        }
        p.setPen(fg);
        QFont f = p.font(); f.setPointSize(9); p.setFont(f);
        const bool isRpm = !points.empty() && points.back().rpm_or_pct > 100;
        p.drawText(QRectF(0, r.top() - 6, 42, 16), Qt::AlignRight | Qt::AlignVCenter, isRpm ? "6000" : "100%");
        p.drawText(QRectF(0, r.bottom() - 8, 42, 16), Qt::AlignRight | Qt::AlignVCenter, "0");
        for (int t : {0, 25, 50, 75, 100})
          p.drawText(QRectF(r.left() + r.width() * t / 100.0 - 18, r.bottom() + 4, 36, 16),
                     Qt::AlignCenter, QString("%1°C").arg(t));
        if (points.empty()) {
          p.setPen(QColor(fg.red(), fg.green(), fg.blue(), 120));
          p.drawText(r, Qt::AlignCenter, "无自定义曲线数据");
          return;
        }
        QPainterPath line;
        for (std::size_t i = 0; i < points.size(); ++i) {
          const auto pt = toScreen(points[i]);
          if (!i) line.moveTo(pt); else line.lineTo(pt);
        }
        p.setPen(QPen(accent, 2.2));
        p.drawPath(line);
        for (const auto& pt : points) {
          const auto s = toScreen(pt);
          p.setBrush(editable ? accent : palette().color(QPalette::Button));
          p.setPen(QPen(fg, 1.2));
          p.drawEllipse(s, 5.5, 5.5);
        }
      }
      void mousePressEvent(QMouseEvent* e) override {
        if (!editable || e->button() != Qt::LeftButton) return;
        for (std::size_t i = 0; i < points.size(); ++i) {
          if (QLineF(toScreen(points[i]), e->position()).length() <= 10.0) {
            dragging = int(i);
            return;
          }
        }
      }
      void mouseMoveEvent(QMouseEvent* e) override {
        if (!editable || dragging < 0 || dragging >= int(points.size())) return;
        auto np = fromScreen(e->position());
        if (dragging > 0) np.temp_c = std::max(np.temp_c, points[dragging - 1].temp_c + 1);
        if (dragging + 1 < int(points.size())) np.temp_c = std::min(np.temp_c, points[dragging + 1].temp_c - 1);
        points[dragging] = np;
        update();
        if (onChanged) onChanged(points);
      }
      void mouseReleaseEvent(QMouseEvent*) override { dragging = -1; }
    };
    for (int i = 1; i <= 2; i++) {
      auto* box = new QFrame;
      box->setObjectName("card");
      auto* col = column(box, 6);
      col->setContentsMargins(19, 12, 19, 14);
      auto* topRow = new QHBoxLayout;
      auto* titleLbl = label(QString("风扇 %1").arg(i), "cardTitle");
      auto* hintLbl = label("未发现曲线控制接口", "sub");
      auto* textCol = column(nullptr, 2);
      textCol->addWidget(titleLbl);
      textCol->addWidget(hintLbl);
      topRow->addLayout(textCol, 1);
      auto* line = new QLineEdit;
      line->setMinimumWidth(220);
      line->setPlaceholderText("温度:数值,温度:数值");
      auto* apply = new QPushButton("应用");
      topRow->addWidget(line);
      topRow->addWidget(apply);
      col->addLayout(topRow);
      auto* canvas = new FanCurveCanvas;
      col->addWidget(canvas);
      v->addWidget(box);
      canvas->onChanged = [line](const std::vector<FanCurvePoint>& pts) {
        QStringList encoded;
        for (const auto& pt : pts) encoded << QString("%1:%2").arg(pt.temp_c).arg(pt.rpm_or_pct);
        line->setText(encoded.join(','));
        line->setModified(true);
      };
      connect(apply, &QPushButton::clicked, this, [this, i, line] {
        auto cmd = parse_and_validate_ipc_request("SET_FAN_CURVE " + std::to_string(i) + " " +
                                                  line->text().trimmed().toStdString());
        if (!cmd) {
          showMessage(str(cmd.error()), true);
          return;
        }
        updateData([i, pts = cmd->fan_curve](auto& c) { return c.set_fan_curve(i, pts); });
      });
      render.emplace_back([=](const SystemSnapshot& s) {
        const auto& th = s.thermals;
        const auto& curve = i == 1 ? th.fan1_curve : th.fan2_curve;
        box->setEnabled(th.supports_custom_curve);
        canvas->editable = th.supports_custom_curve;
        QStringList points;
        for (const auto& pt : curve)
          points << QString("%1:%2").arg(pt.temp_c).arg(pt.rpm_or_pct);
        if (!line->isModified() && !line->hasFocus()) {
          line->setText(points.join(','));
          canvas->points = curve;
          canvas->update();
        }
        hintLbl->setText(th.supports_custom_curve ? "拖动节点或输入温度:转速（升序）"
                                                  : "未发现曲线控制接口");
      });
    }
    v->addWidget(label("自定义功耗限制", "group"));
    auto* empty = label("未检测到可调功耗接口", "sub");
    v->addWidget(empty);
    auto* limits = column();
    v->addLayout(limits);
    render.emplace_back([this, limits, empty,
                         rows = QMap<QString, QSpinBox*>{}](const SystemSnapshot& s) mutable {
      empty->setVisible(s.power_limits.empty());
      for (auto it = rows.begin(); it != rows.end(); ++it)
        it.value()->parentWidget()->setVisible(
            std::ranges::any_of(s.power_limits, [&](auto& a) { return str(a.name) == it.key(); }));
      for (const auto& a : s.power_limits) {
        auto key = str(a.name);
        if (!rows.contains(key)) {
          Card card(limits, str(a.display_name), key);
          auto* val = rows[key] = card.add(spin(a.min_value, a.max_value, a.current_value));
          val->setSingleStep(std::max(a.scalar_increment, 1));
          if (a.default_value >= a.min_value && a.default_value <= a.max_value) {
            auto* reset = card.add(new QPushButton("重置"));
            connect(reset, &QPushButton::clicked, this, [val, def = a.default_value] {
              val->setValue(def);
            });
          }
          auto* save = card.add(new QPushButton("应用"));
          connect(save, &QPushButton::clicked, this, [this, val, key] {
            updateData([n = val->value(), id = key.toStdString()](auto& c) {
              return c.set_power_limit(id, n);
            });
          });
        }
        auto* val = rows[key];
        val->parentWidget()->show();
        val->setToolTip(
            QString("当前 %1   ·   范围 %2–%3").arg(a.current_value).arg(a.min_value).arg(a.max_value));
      }
    });
  }

  void automation(QVBoxLayout* v) {
    auto* intro = ui::label("启用后，每当状态发生变化，工具箱会从上到下检查所有操作，执行符合当前条件的操作。", "sub");
    intro->setWordWrap(true);
    v->addWidget(intro);
    v->addSpacing(8);
    auto* panel = new automation_v2::Panel(v, settings, this, menu, test,
                                           [this](const QString& msg, bool err) { showMessage(msg, err); });
    render.emplace_back([panel](const SystemSnapshot& s) { panel->sample(s); });

    v->addSpacing(8);
    auto* sysToggle = new QPushButton("▸ 系统服务高级配置（AC / 电池自动切换）");
    sysToggle->setCheckable(true);
    sysToggle->setStyleSheet("QPushButton{text-align:left;background:transparent;border:0;font-size:15px;font-weight:600;padding:8px 2px;} QPushButton:hover{color:palette(highlight);}");
    v->addWidget(sysToggle);
    auto* sysBox = new QWidget;
    sysBox->hide();
    auto* sv = column(sysBox, 8);
    v->addWidget(sysBox);
    connect(sysToggle, &QPushButton::toggled, sysBox, [sysBox, sysToggle](bool on) {
      sysBox->setVisible(on);
      sysToggle->setText((on ? "▾ " : "▸ ") + QString("系统服务高级配置（AC / 电池自动切换）"));
    });
    auto cfg = load_automation_config();
    Card master(sv, "自动切换配置", "由系统服务在电源状态发生变化时执行");
    master.icon(15);
    autoEnabled = master.add(new Toggle("自动切换配置"));
    autoEnabled->setChecked(cfg.enabled);
    auto* interval = Card(sv, "检测间隔").add(spin(250, 60000, cfg.poll_interval_ms));
    interval->setButtonSymbols(QAbstractSpinBox::NoButtons);
    interval->setSuffix(" ms");
    interval->setSingleStep(250);
    interval->setMinimumWidth(110);
    auto rule = [sv](QString title, const AutomationProfile& a) {
      sv->addWidget(label(title, "group"));
      auto* mode = Card(sv, "性能模式").add(new QComboBox);
      mode->addItem("保持不变", -1);
      addModes(mode);
      if (a.power_mode) mode->setCurrentIndex(mode->findData(int(*a.power_mode)));
      auto* light = Card(sv, "键盘亮度").add(spin(-1, 255, a.kbd_brightness.value_or(-1)));
      light->setSpecialValueText("保持不变");
      auto choice = [sv](const QString& name, std::optional<bool> b) {
        auto* combo = Card(sv, name).add(new QComboBox);
        combo->addItems({"保持不变", "关闭", "开启"});
        combo->setCurrentIndex(b ? 1 + int(*b) : 0);
        return combo;
      };
      auto *over = choice("屏幕响应时间加速", a.overdrive),
           *cons = choice("电池养护模式", a.conservation_mode);
      return [=] {
        AutomationProfile out;
        if (mode->currentData().toInt() >= 0) out.power_mode = Mode(mode->currentData().toInt());
        if (light->value() >= 0) out.kbd_brightness = light->value();
        if (over->currentIndex()) out.overdrive = over->currentIndex() == 2;
        if (cons->currentIndex()) out.conservation_mode = cons->currentIndex() == 2;
        return out;
      };
    };
    auto ac = rule("接通电源", cfg.on_ac), dc = rule("使用电池", cfg.on_battery);
    auto* save = new QPushButton("保存并应用");
    save->setObjectName("primary");
    sv->addWidget(save, 0, Qt::AlignRight);
    connect(save, &QPushButton::clicked, this, [=, this] {
      AutomationConfig next;
      next.enabled = autoEnabled->isChecked();
      next.poll_interval_ms = interval->value();
      next.on_ac = ac();
      next.on_battery = dc();
      updateData([next](auto& c) { return c.set_automation(next); });
    });
  }

  void preferences(QVBoxLayout* v) {
    auto* layout = new QHBoxLayout;
    layout->setSpacing(28);
    v->addSpacing(14);
    v->addLayout(layout);
    auto* tabs = column(nullptr, 5);
    layout->addLayout(tabs);
    auto* content = new QStackedWidget;
    layout->addWidget(content, 1);
    auto* categories = new QButtonGroup(content);
    auto category = [&](QString title, int icon) {
      auto* button = new QPushButton(title);
      button->setIcon(symbol(icon, qApp->palette().color(QPalette::WindowText)));
      button->setProperty("categoryIcon", icon);
      button->setIconSize({20,20});
      button->setMinimumWidth(148);
      button->setCheckable(true);
      button->setStyleSheet("QPushButton{text-align:left;min-height:44px;background:transparent;"
                            "border:0;border-left:4px solid transparent;padding-left:13px;}"
                            "QPushButton:checked{background:palette(button);border-left-color:palette(highlight);}"
                            "QPushButton:hover{background:palette(button);}");
      tabs->addWidget(button);
      auto* page = new QWidget;
      int index = content->addWidget(page);
      categories->addButton(button,index);
      connect(button,&QPushButton::clicked,content,[this,content,index]{
        content->setCurrentIndex(index);
        if (auto* page=qobject_cast<QScrollArea*>(pages->currentWidget())) page->verticalScrollBar()->setValue(0);
      });
      auto* group = column(page,10);
      group->setAlignment(Qt::AlignTop);
      return group;
    };
    auto* app = category("应用行为", 33);
    auto* appearance = category("外观", 20);
    auto* powerPage = category("电源", 17);
    auto* displayPage = category("显示", 11);
    auto* keysPage = category("智能按键", 2);
    auto* softwarePage = category("软件控制", 34);
    auto* updatesPage = category("更新", 6);
    auto* integrationsPage = category("集成", 35);
    content->setObjectName("settingsPages");
    render.insert(render.begin(),addPowerSettings(homePower,powerPage,settings,test));
    auto* night = homePower->takeAt(homePower->count()-1);
    homePower->insertItem(3,night);
    render.emplace_back(addPlatformSettings(displayPage,keysPage,softwarePage,updatesPage,integrationsPage,
      settings,test,cycleRate,[this]{ restore(); },[this]{ nav->button(0)->click(); }));
    tabs->addStretch();
    categories->button(0)->setChecked(true);
    v = appearance;
    Card langCard(v, "语言", "显示语言偏好（当前版本以简体中文界面为主）。");
    langCard.icon(23);
    auto* langCombo = langCard.add(new QComboBox);
    langCombo->addItems({"跟随系统", "简体中文", "English"});
    langCombo->setMinimumWidth(168);
    langCombo->setCurrentIndex(settings.value("appearance/language", 1).toInt());
    connect(langCombo, &QComboBox::currentIndexChanged, this, [this](int i) {
      if (!test) settings.setValue("appearance/language", i);
    });
    Card mode(v,"主题","选择浅色、深色或跟随系统。");
    mode.icon(18);
    themeChoice = mode.add(new QComboBox);
    themeChoice->setMinimumWidth(168);
    themeChoice->addItems({"跟随系统","浅色","深色"});
    themeChoice->setCurrentIndex(settings.value("themeMode", settings.contains("dark") ? (dark ? 2 : 1) : 0).toInt());
    connect(themeChoice,&QComboBox::currentIndexChanged,this,[this](int i) {
      if (!test) settings.setValue("themeMode",i);
      applyTheme();
    });
    connect(QGuiApplication::styleHints(),&QStyleHints::colorSchemeChanged,this,[this] {
      if (themeChoice->currentIndex()==0) QTimer::singleShot(0,this,&Window::applyTheme);
    });
    Card background(v,"背景图片","为应用窗口设置自定义背景。");
    background.icon(19);
    auto* open = background.add(new QPushButton("选择图片"));
    auto* clear = background.add(new QPushButton("清除"));
    auto* adjustments = new QWidget;
    v->addWidget(adjustments);
    auto* options = column(adjustments,10);
    auto* stretch = Card(options,"缩放方式").add(new QComboBox);
    stretch->addItems({"填充","适应","拉伸"});
    stretch->setCurrentIndex(settings.value("stretch",0).toInt());
    wallpaper->stretch=stretch->currentIndex();
    connect(stretch,&QComboBox::currentIndexChanged,this,[this](int i) {
      wallpaper->stretch=i;
      wallpaper->update();
      if (!test) settings.setValue("stretch",i);
    });
    auto adjust = [this,options](QString label,QString key,int initial,int limit,auto apply) {
      Card row(options,label);
      auto* slider=row.add(new QSlider(Qt::Horizontal));
      slider->setMinimumWidth(145);
      auto* amount=row.add(ui::label(""));
      amount->setMinimumWidth(48);
      slider->setRange(0,limit);
      slider->setValue(settings.value(key,initial).toInt());
      auto change=[=](int value) {
        apply(value);
        amount->setText(QString::number(value)+(limit==100?"%":" px"));
      };
      change(slider->value());
      connect(slider,&QSlider::valueChanged,this,[this,change,key](int value) {
        change(value);
        if (!test) settings.setValue(key,value);
      });
    };
    adjust("背景调暗","dim",65,100,[this](int n){wallpaper->dim=n; wallpaper->update();});
    adjust("模糊半径","blur",0,50,[this](int n){
      wallpaper->blur->setBlurRadius(n);
      wallpaper->blur->setEnabled(n>0);
    });
    auto image=[this,background,clear,adjustments](QString file,bool initial) {
      QPixmap pix;
      if (!file.isEmpty() && !pix.load(file)) {
        if (!initial) return showMessage("无法读取图片，请重新选择。",true);
        background.hint("背景图片不可用，请重新选择。");
      } else background.hint(file.isEmpty() ? "为应用窗口设置自定义背景。" : QFileInfo(file).fileName());
      wallpaper->image=pix;
      wallpaper->setVisible(!pix.isNull());
      wallpaper->update();
      adjustments->setVisible(!pix.isNull());
      clear->setEnabled(!file.isEmpty());
      if (!initial) {
        if (!test) settings.setValue("wallpaper",file);
        applyTheme();
      }
    };
    image(settings.value("wallpaper").toString(),true);
    connect(open,&QPushButton::clicked,this,[this,image] {
      auto file=QFileDialog::getOpenFileName(this,"选择背景图片",{},"图片 (*.jpg *.jpeg *.png *.bmp *.webp)");
      if (!file.isEmpty()) image(file,false);
    });
    connect(clear,&QPushButton::clicked,this,[image]{image({},false);});
    Card tint(v,"强调色","设置导航、开关和主要按钮的颜色。");
    tint.icon(20);
    auto* paletteMode=tint.add(new QComboBox);
    paletteMode->addItems({"默认","系统","自定义"});
    paletteMode->setMinimumWidth(168);
    paletteMode->setCurrentIndex(settings.value("accentMode",0).toInt());
    auto* picker=tint.add(new QPushButton("选择颜色"));
    auto updateColor=[this,picker,paletteMode] {
      int i=paletteMode->currentIndex();
      picker->setVisible(i==2);
      accent=i==1 ? desktopAccent : i==2 ? QColor(settings.value("accentColor","#4cc2ff").toString()) : QColor();
      if (i==2) picker->setText(accent.name());
    };
    updateColor();
    connect(paletteMode,&QComboBox::currentIndexChanged,this,[this,updateColor](int i){
      if (!test) settings.setValue("accentMode",i);
      updateColor();
      applyTheme();
    });
    connect(picker,&QPushButton::clicked,this,[this,picker] {
      auto chosen=QColorDialog::getColor(accent,this,"选择强调色");
      if (!chosen.isValid()) return;
      accent=chosen;
      picker->setText(accent.name());
      if (!test) settings.setValue("accentColor",accent.name());
      applyTheme();
    });
    Card sensorsCard(v, "在主页显示传感器", "在仪表盘顶部显示 CPU、GPU、内存与磁盘状态。");
    sensorsCard.icon(32);
    auto* showSensors = sensorsCard.add(new Toggle("显示传感器"));
    showSensors->setChecked(!sensors->isHidden());
    connect(showSensors, &Toggle::clicked, this, [this](bool on) {
      sensors->setVisible(on);
      if (!test) settings.setValue("sensors", on);
    });
    Card backdropCard(v, "窗口背景效果", "Wayland/X11 下控制主面板半透明效果。");
    backdropCard.icon(36);
    backdropCard.callout("ⓘ 合成器未启用模糊时仅调整不透明度。");
    auto* backdropCombo = backdropCard.add(new QComboBox);
    backdropCombo->addItems({"无", "半透明"});
    backdropCombo->setMinimumWidth(168);
    backdropCombo->setCurrentIndex(settings.value("appearance/backdrop", 0).toInt());
    connect(backdropCombo, &QComboBox::currentIndexChanged, this, [this](int i) {
      if (!test) settings.setValue("appearance/backdrop", i);
      setWindowOpacity(i == 1 ? 0.94 : 1.0);
    });
    if (backdropCombo->currentIndex() == 1 && !test) setWindowOpacity(0.94);
    Card hwAccelCard(v, "硬件加速", "控制界面是否启用硬件渲染加速。");
    hwAccelCard.icon(17);
    hwAccelCard.callout("⚠ 更改此选项后需要重新启动应用程序；混合显卡出现黑屏或闪烁时建议禁用。", true);
    auto* hwAccelCombo = hwAccelCard.add(new QComboBox);
    hwAccelCombo->addItems({"自动", "启用", "禁用"});
    hwAccelCombo->setMinimumWidth(168);
    hwAccelCombo->setCurrentIndex(settings.value("appearance/hwAccel", 0).toInt());
    connect(hwAccelCombo, &QComboBox::currentIndexChanged, this, [this](int i) {
      if (!test) settings.setValue("appearance/hwAccel", i);
    });
    v = app;
    Card gameCard(v, "游戏检测", "用于自动化中的「游戏启动 / 退出」触发条件。");
    gameCard.icon(22);
    auto* gameMode = gameCard.add(new QComboBox);
    gameMode->addItems({"禁用", "独显活动", "进程列表"});
    gameMode->setMinimumWidth(140);
    gameMode->setCurrentIndex(settings.value("gameDetection/mode", 1).toInt());
    auto* gameListBtn = gameCard.add(new QPushButton("进程列表"));
    gameListBtn->setVisible(gameMode->currentIndex() == 2);
    connect(gameMode, &QComboBox::currentIndexChanged, this, [this, gameListBtn](int i) {
      if (!test) settings.setValue("gameDetection/mode", i);
      gameListBtn->setVisible(i == 2);
    });
    connect(gameListBtn, &QPushButton::clicked, this, [this] {
      const QString cur = settings.value("gameDetection/processes").toStringList().join(", ");
      bool ok = false;
      const QString entered = QInputDialog::getText(this, "游戏进程列表",
          "输入游戏可执行文件名（逗号分隔，不含路径）", QLineEdit::Normal, cur, &ok);
      if (!ok) return;
      QStringList items;
      for (const auto& s : entered.split(',', Qt::SkipEmptyParts)) {
        const auto t = s.trimmed();
        if (!t.isEmpty() && !t.contains('/')) items << t;
      }
      if (!test) settings.setValue("gameDetection/processes", items);
    });
    Card loginCard(v, "登录时启动", "使用 KDE 会话的自动启动目录");
    loginCard.icon(26);
    auto* login = loginCard.add(new Toggle("登录时启动"));
    auto path = QStandardPaths::writableLocation(QStandardPaths::ConfigLocation) +
                "/autostart/lenovo-legion-toolkit.desktop";
    login->setChecked(QFile::exists(path));
    connect(login, &Toggle::clicked, this, [this, path, login](bool value) {
      bool ok;
      if (value) {
        QDir().mkpath(QFileInfo(path).absolutePath());
        QSaveFile f(path);
        QByteArray entry =
            "[Desktop Entry]\nType=Application\nName=Lenovo Legion "
            "Toolkit\nExec=/usr/bin/legion-toolkit --tray\nIcon=lenovo-legion-toolkit\n";
        ok = f.open(QIODevice::WriteOnly) && f.write(entry) == entry.size() && f.commit();
      } else
        ok = QFile::remove(path);
      if (!ok) {
        login->setChecked(!value);
        showMessage("无法更新自动启动文件", true);
      }
    });
    auto setting = [this,v](QString title, QString hint, QString key, int icon, auto apply, bool initial=false) {
      Card card(v,title,hint);
      card.icon(icon);
      auto* toggle = card.add(new Toggle(title));
      toggle->setChecked(settings.value(key,initial).toBool());
      if (toggle->isChecked() && !test) apply(true);
      connect(toggle,&Toggle::clicked,this,[this,key,apply](bool on) {
        if (!test) settings.setValue(key,on);
        apply(on);
      });
    };
    setting("最小化到托盘","最小化时隐藏窗口，点击托盘图标还原。","minimizeTray",40,[](bool){});
    setting("关闭时最小化","关闭窗口后继续在系统托盘运行。","tray",41,[](bool){},true);
    setting("锁定窗口大小","阻止调整窗口大小。","lockSize",13,[this](bool on) {
      if (on) setFixedSize(size());
      else {
        setMinimumSize(650,600);
        setMaximumSize(QWIDGETSIZE_MAX,QWIDGETSIZE_MAX);
      }
    });
    setting("窗口置顶","请求窗口管理器将工具箱保持在其他窗口上方。","onTop",42,[this](bool on) {
      const bool visible = isVisible();
      setWindowFlag(Qt::WindowStaysOnTopHint,on);
      if (visible) show();
    });
    setting("紧凑模式","缩小卡片间距和控件高度。","compact",43,[this](bool on) {
      compact=on;
      if (isVisible()) applyTheme();
    });
    setting("记住窗口位置和大小","Wayland 下窗口位置由桌面环境决定。","remember",11,[this](bool on) {
      if (!test && !on) settings.remove("windowGeometry");
    });
    Card notifyCard(v, "通知", "电源连接、性能模式和电池状态变化时显示桌面通知。");
    notifyCard.icon(21);
    auto* notifyMaster = notifyCard.add(new Toggle("通知"));
    notifyMaster->setChecked(settings.value("desktop/notifications", false).toBool());
    connect(notifyMaster, &QCheckBox::clicked, notifyMaster, [this](bool on) {
      if (!test) settings.setValue("desktop/notifications", on);
    });
    auto* notifyTest = notifyCard.add(new QPushButton("测试"));
    connect(notifyTest, &QPushButton::clicked, this, [this, notifyCard] {
      if (!tray->isVisible() || !QSystemTrayIcon::supportsMessages())
        return notifyCard.hint("当前会话未启用系统托盘通知。");
      tray->showMessage("Lenovo Legion Toolkit", "通知测试");
    });
    auto* notifyBtn = notifyCard.add(new QPushButton("自定义"));
    connect(notifyBtn, &QPushButton::clicked, this, [this] {
      QDialog dlg(this);
      dlg.setWindowTitle("通知设置");
      dlg.setMinimumWidth(360);
      auto* lay = new QVBoxLayout(&dlg);
      const QList<QPair<QString, QString>> cats{
          {"性能模式变更", "notifications/powerMode"},
          {"充电状态变化", "notifications/battery"},
          {"自动化执行", "notifications/automation"},
          {"宏执行", "notifications/macro"},
          {"检查到更新", "notifications/updates"},
      };
      for (const auto& [title, key] : cats) {
        Card row(lay, title);
        auto* t = row.add(new Toggle(title));
        t->setChecked(settings.value(key, true).toBool());
        connect(t, &QCheckBox::toggled, &dlg, [this, key](bool on) {
          if (!test) settings.setValue(key, on);
        });
      }
      auto* box = new QDialogButtonBox(QDialogButtonBox::Close);
      connect(box, &QDialogButtonBox::rejected, &dlg, &QDialog::reject);
      lay->addWidget(box);
      dlg.exec();
    });
    render.emplace_back(addDesktopTools(v,settings,tray,test));
    addBackupSettings(v,settings,test);
    Card rateCard(v, "状态刷新间隔");
    rateCard.icon(38);
    auto* rate = rateCard.add(spin(1, 60, settings.value("seconds", 3).toInt()));
    rate->setSuffix(" s");
    poll.setInterval(rate->value() * 1000);
    connect(rate, &QSpinBox::valueChanged, this, [this](int n) {
      poll.setInterval(n * 1000);
      settings.setValue("seconds", n);
    });
  }

  void runTest() {
    bool ok = desktopToolsTest() && lampEditorSelfTest() && ::automation::checkTriggers() &&
              automation_v2::selfTest() && macroSelfTest() && pages->count() == 9 && profile->count() == 5 &&
              !to_json(snapshot).empty() &&
              parse_automation_ini(serialize_automation_ini(load_automation_config())).has_value();
    for (int i = 0; i < pages->count(); i++) {
      nav->button(i)->click();
      ok &= pages->currentIndex() == i && heading->text() == nav->button(i)->text();
    }
    nav->button(2)->click();
    for (auto* button : pages->currentWidget()->findChildren<QPushButton*>()) {
      if (button->accessibleName() == "灯光配置 2") {
        button->click();
        ok &= button->isChecked();
      }
    }
    auto previous = autoEnabled->isChecked();
    nav->button(4)->click();
    autoEnabled->click();
    ok &= autoEnabled->isChecked() != previous;
    autoEnabled->click();
    nav->button(7)->click();
    auto* panels = pages->currentWidget()->findChild<QStackedWidget*>("settingsPages");
    ok &= panels && panels->count()==8 && platformSettingsTest();
    for (auto* b : pages->currentWidget()->findChildren<QPushButton*>())
      if (b->text() == "外观") b->click();
    ok &= themeChoice->isVisible();
    const int savedTheme = themeChoice->currentIndex();
    themeChoice->setCurrentIndex(1);
    ok &= !dark;
    themeChoice->setCurrentIndex(2);
    ok &= dark;
    themeChoice->setCurrentIndex(savedTheme);
    nav->button(0)->click();
    if (!qEnvironmentVariableIsEmpty("LLT_SCREENSHOT")) resize(1480, 870);
    QTimer::singleShot(100, this, [this, ok] {
      auto path = qEnvironmentVariable("LLT_SCREENSHOT");
      bool passed = ok && (path.isEmpty() || grab().save(path));
      if (!path.isEmpty()) {
        const auto dir = QFileInfo(path).absolutePath();
        const auto base = QFileInfo(path).completeBaseName();
        auto settle = [] {
          QCoreApplication::processEvents(QEventLoop::ExcludeUserInputEvents);
          QCoreApplication::sendPostedEvents(nullptr, QEvent::LayoutRequest);
        };
        const QStringList names{"home", "battery", "keyboard", "cooling", "rules", "macro", "updates", "settings", "about"};
        for (int i : {1, 2, 3, 4, 5, 6, 7, 8}) {
          nav->button(i)->click();
          settle();
          passed &= grab().save(dir + "/" + base + "-" + names[i] + ".png");
        }
        // Capture all remaining Settings sub-pages, restoring "外观" afterwards.
        nav->button(7)->click();
        settle();
        const QList<QPair<QString, QString>> subPages{
            {"应用行为", "settings-app"},
            {"电源", "settings-power"},
            {"显示", "settings-display"},
            {"智能按键", "settings-smartkeys"},
            {"软件控制", "settings-software"},
            {"更新", "settings-updates"},
            {"集成", "settings-integrations"},
            {"外观", "settings"},
        };
        const auto settingsBtns = pages->currentWidget()->findChildren<QPushButton*>();
        for (const auto& [label, suffix] : subPages) {
          for (auto* b : settingsBtns) {
            if (b->text() == label && b->isCheckable()) {
              b->click();
              settle();
              if (!grab().save(dir + "/" + base + "-" + suffix + ".png")) passed = false;
              break;
            }
          }
        }
        // Capture LampArray 101-key editor view.
        nav->button(2)->click();
        settle();
        if (auto* modeSel = pages->currentWidget()->findChild<QComboBox*>("lightingModeSelector")) {
          modeSel->setCurrentIndex(1);
          settle();
          if (!grab().save(dir + "/" + base + "-keyboard-lamp.png")) passed = false;
          modeSel->setCurrentIndex(0);
          settle();
        }
        // Capture Light Mode Dashboard view.
        nav->button(0)->click();
        const int prevTheme = themeChoice->currentIndex();
        themeChoice->setCurrentIndex(1);
        settle();
        if (!grab().save(dir + "/" + base + "-light.png")) passed = false;
        themeChoice->setCurrentIndex(prevTheme);
        settle();
      }
      auto platform = QGuiApplication::platformName();
      std::cout << "legion-toolkit GUI self-test " << (passed ? "passed" : "failed") << " (Qt "
                << qVersion() << ", " << platform.toStdString()
                << (platform == "offscreen" ? ", headless mode" : "") << ", 9 pages)\n";
      qApp->exit(passed ? 0 : 1);
    });
  }

 public:
  explicit Window(bool selfTest) : test(selfTest), dark(settings.value("dark", true).toBool()) {
    setWindowTitle("Lenovo Legion Toolkit");
    setMinimumSize(650, 600);
    resize(QSize(1480, 870).boundedTo(screen()->availableGeometry().size() - QSize(32, 64)));
    if (!test && settings.value("remember",false).toBool())
      restoreGeometry(settings.value("windowGeometry").toByteArray());
    connect(qApp,&QCoreApplication::aboutToQuit,this,&Window::rememberGeometry);
    auto* root = new QHBoxLayout(this);
    root->setContentsMargins(10, 10, 12, 12);
    root->setSpacing(10);
    auto* rail = column(nullptr, 4);
    root->addLayout(rail);
    auto* panel = new QFrame;
    wallpaper = new Wallpaper(panel);
    panel->setObjectName("panel");
    root->addWidget(panel, 1);
    auto* body = column(panel, 6);
    body->setContentsMargins(26, 16, 10, 8);
    auto* top = new QHBoxLayout;
    top->setSpacing(8);
    body->addLayout(top);
    top->addWidget(heading);
    top->addStretch();
    topLogBadge = new QPushButton("日志");
    topLogBadge->setObjectName("topLogBadge");
    topLogBadge->setCursor(Qt::PointingHandCursor);
    topLogBadge->setToolTip("查看事件日志");
    topLogBadge->setStyleSheet(
        "QPushButton#topLogBadge{background:#f7b93e;color:#1b1b1b;font-size:12px;font-weight:700;"
        "border:0;border-radius:4px;min-height:22px;max-height:22px;padding:1px 10px;}"
        "QPushButton#topLogBadge:hover{background:#ffcb61;}");
    topLogBadge->setVisible(settings.value("desktop/log", false).toBool());
    top->addWidget(topLogBadge);
    llt_machine_info headerMachine{};
    llt_read_machine(&headerMachine);
    const QString modelText = headerMachine.model[0]
                                  ? QString::fromUtf8(headerMachine.model)
                                  : QString("Debian · %1").arg(QString::fromUtf8(headerMachine.kernel));
    topModelBadge = new QPushButton(modelText);
    topModelBadge->setObjectName("topModelBadge");
    topModelBadge->setCursor(Qt::PointingHandCursor);
    topModelBadge->setToolTip("查看设备与版本信息");
    topModelBadge->setStyleSheet(
        "QPushButton#topModelBadge{background:palette(button);font-size:12px;font-weight:600;"
        "border:1px solid palette(mid);border-radius:4px;min-height:22px;max-height:22px;padding:1px 10px;}"
        "QPushButton#topModelBadge:hover{border-color:palette(highlight);}");
    top->addWidget(topModelBadge);
    connect(topModelBadge, &QPushButton::clicked, this, [this] { nav->button(8)->click(); });
    heading->setSizePolicy(QSizePolicy::Minimum, QSizePolicy::Preferred);
    heading->setMinimumWidth(175);
    new QShortcut(QKeySequence::Refresh, this, [this] { updateData(); });
    menu->addAction("刷新", this, [this] { updateData(); });
    heading->setToolTip("F5 刷新设备状态");
    body->addWidget(pages, 1);
    body->addWidget(feedback);
    feedback->setWordWrap(true);
    feedback->hide();
    clearMessage.setSingleShot(true);
    connect(&clearMessage, &QTimer::timeout, feedback, &QWidget::hide);
    dashboard(page("主页", rail));
    battery(page("电池", rail));
    keyboard(page("键盘背光", rail));
    cooling(page("散热", rail));
    automation(page("自动化", rail));
    addMacros(page("宏", rail));
    addUpdates(page("驱动与更新", rail));
    rail->addStretch();
    preferences(page("设置", rail));
    if (auto* logToggle = findChild<QCheckBox*>("lltLogToggle")) {
      topLogBadge->setVisible(logToggle->isChecked());
      connect(logToggle, &QCheckBox::toggled, topLogBadge, &QWidget::setVisible);
    }
    if (auto* viewLog = findChild<QPushButton*>("lltViewLogButton")) {
      connect(topLogBadge, &QPushButton::clicked, viewLog, &QPushButton::click);
    }
    auto* about = page("关于", rail);
    Card(about, "Lenovo Legion Toolkit",
         QString("Linux %1   ·   Qt %2   ·   %3")
             .arg(LLT_VERSION)
             .arg(qVersion())
             .arg(QGuiApplication::platformName()));
    llt_machine_info machine{};
    llt_read_machine(&machine);
    Card(about, "设备型号", machine.model[0] ? QString::fromUtf8(machine.model) : "未检测到");
    Card(about, "BIOS", machine.bios[0] ? QString::fromUtf8(machine.bios) : "未检测到");
    Card(about, "内核", QString::fromUtf8(machine.kernel));
    Card(about, "许可证", "GNU GPL v3.0 or later");
    applyTheme();
    nav->button(0)->click();
    pages->setEnabled(false);
    menu->setEnabled(false);
    auto icon = QIcon::fromTheme("lenovo-legion-toolkit",
                                 QIcon("/usr/share/pixmaps/lenovo-legion-toolkit.png"));
    if (icon.isNull()) icon = symbol(0, QColor("#76caff"));
    setWindowIcon(icon);
    tray->setIcon(icon);
    menu->addSeparator();
    menu->addAction("打开主窗口", this, &Window::restore);
    menu->addAction("退出", qApp, &QApplication::quit);
    tray->setContextMenu(menu);
    connect(tray, &QSystemTrayIcon::activated, this, [this](auto reason) {
      if (reason == QSystemTrayIcon::Trigger) restore();
    });
    connect(&watcher, &QFutureWatcher<Update>::finished, this, [this] { finishUpdate(); });
    connect(&poll, &QTimer::timeout, this, [this] { updateData(); });
    if (!test) {
      tray->show();
      poll.start();
    }
    updateData();
  }
};
}  // namespace

int main(int argc, char** argv) {
  bool test = false, background = false;
  for (int i = 1; i < argc; i++) {
    std::string_view arg(argv[i]);
    if (arg == "--version" || arg == "-v") {
      std::cout << "legion-toolkit " << LLT_VERSION << " (C++26 Qt " << qVersion() << ")\n";
      return 0;
    }
    if (arg == "--help" || arg == "-h") {
      std::cout << "legion-toolkit [--tray | --self-test | --version]\n";
      return 0;
    }
    if (arg == "--self-test") test = true;
    if (arg == "--tray") background = true;
  }
  if (test && qEnvironmentVariableIsEmpty("DISPLAY") &&
      qEnvironmentVariableIsEmpty("WAYLAND_DISPLAY") && qEnvironmentVariableIsEmpty("QT_QPA_PLATFORM"))
    qputenv("QT_QPA_PLATFORM", "offscreen");
  QApplication app(argc, argv);
  app.setOrganizationName("LenovoLegionToolkit");
  app.setApplicationName("legion-toolkit");
  app.setDesktopFileName("lenovo-legion-toolkit");
  app.setStyle(new ui::ChevronStyle("Fusion"));
  Window window(test);
  if (test || !background || !QSystemTrayIcon::isSystemTrayAvailable()) window.show();
  return app.exec();
}
