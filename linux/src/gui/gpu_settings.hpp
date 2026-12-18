#pragma once

#include "widgets.hpp"
#include "llt/types.hpp"
#include <QDialog>
#include <QDialogButtonBox>
#include <QFile>
#include <QFileInfo>
#include <QFormLayout>
#include <QLibrary>
#include <QMessageBox>
#include <QRegularExpression>
#include <QSettings>
#include <QSpinBox>
#include <functional>
#include <memory>

namespace gpu_settings {
inline QByteArray read(const QString& path) {
  QFile f(path);
  if (!f.open(QIODevice::ReadOnly)) return {};
  return f.read(80).trimmed();
}

// ABI of nvmlClockOffset_v1_t. Resolve NVML only when opening the panel
// so a sleeping GPU isn't resumed by ordinary dashboard refreshes.
struct Offset {
  unsigned version = (1u << 24) | 24u;
  int domain = 0, pstate = 0, mhz = 0, low = 0, high = 0;
};
static_assert(sizeof(Offset) == 24);
struct Nvml {
  QLibrary lib{"libnvidia-ml.so.1"};
  struct Handle;
  Handle* device = nullptr;
  using Lifecycle = int (*)();
  using Find = int (*)(const char*, Handle**);
  using Transfer = int (*)(Handle*, Offset*);
  Lifecycle shutdown = nullptr;
  Transfer get = nullptr, put = nullptr;
  explicit Nvml(const QString& slot) {
    auto init = reinterpret_cast<Lifecycle>(lib.resolve("nvmlInit_v2"));
    auto close = reinterpret_cast<Lifecycle>(lib.resolve("nvmlShutdown"));
    auto find = reinterpret_cast<Find>(lib.resolve("nvmlDeviceGetHandleByPciBusId_v2"));
    get = reinterpret_cast<Transfer>(lib.resolve("nvmlDeviceGetClockOffsets"));
    put = reinterpret_cast<Transfer>(lib.resolve("nvmlDeviceSetClockOffsets"));
    if (!init || !close || !find || !get || !put || init() != 0) return;
    shutdown = close;
    if (find(slot.toLatin1().constData(), &device) != 0) device = nullptr;
  }
  ~Nvml() {
    if (shutdown) shutdown();
  }
  bool query(int domain, Offset& o) {
    o = Offset{};
    o.domain = domain;
    return device && !get(device, &o) && o.domain == domain && o.pstate == 0 && o.low <= 0 && o.high >= 0 &&
           o.low < o.high && o.mhz >= o.low && o.mhz <= o.high;
  }
  bool set(const Offset& base, int value) {
    if (value < base.low || value > base.high) return false;
    Offset req = base, check;
    req.mhz = value;
    return !put(device, &req) && query(base.domain, check) && check.mhz == value;
  }
};

struct State {
  QString slot, path;
  bool blocked = false;
  QStringList tasks;
  bool active() const {
    return !path.isEmpty() && read(path + "/vendor") == "0x10de" &&
           read(path + "/power/runtime_status") == "active";
  }
  bool canSleep() const {
    return !blocked && active() && read(path + "/boot_vga") == "0" && read(path + "/power/control") == "on" &&
           QFileInfo(path + "/power/control").isWritable();
  }
};

inline void clocks(QWidget* parent, const QString& slot, QSettings& settings) {
  Nvml api(slot);
  Offset core, memory;
  if (!api.query(0, core) || !api.query(2, memory)) {
    QMessageBox::information(parent, "显卡超频", "当前 NVIDIA 驱动没有提供可用的 P0 核心和显存频率偏移范围。");
    return;
  }
  QDialog dialog(parent);
  dialog.setWindowTitle("显卡超频");
  dialog.setMinimumWidth(440);
  auto* form = new QFormLayout(&dialog);
  form->addRow(ui::label("NVIDIA  ·  " + slot + "  ·  P0"));
  const auto group = "gpu/" + slot + "/";
  auto spin = [&](QString title, const Offset& o) {
    auto* n = new QSpinBox;
    n->setRange(o.low, o.high);
    n->setSuffix(" MHz");
    n->setValue(o.mhz);
    form->addRow(title, n);
    return n;
  };
  auto* a = spin("核心频率偏移", core);
  auto* b = spin("显存频率偏移", memory);
  auto* actions = new QDialogButtonBox(QDialogButtonBox::Cancel);
  auto* apply = actions->addButton("应用", QDialogButtonBox::AcceptRole);
  auto* reset = actions->addButton("归零", QDialogButtonBox::ResetRole);
  auto* load = actions->addButton("载入上次配置", QDialogButtonBox::ActionRole);
  load->setEnabled(settings.contains(group + "core") && settings.contains(group + "memory"));
  QObject::connect(load, &QPushButton::clicked, &dialog, [&] {
    a->setValue(settings.value(group + "core").toInt());
    b->setValue(settings.value(group + "memory").toInt());
  });
  QObject::connect(reset, &QPushButton::clicked, &dialog, [&] {
    a->setValue(0);
    b->setValue(0);
  });
  QObject::connect(actions, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
  QObject::connect(apply, &QPushButton::clicked, &dialog, [&] {
    if (a->value() == core.mhz && b->value() == memory.mhz) return dialog.reject();
    if (QMessageBox::warning(
            &dialog, "确认频率偏移",
            QString("核心 %1 MHz，显存 %2 MHz。调整频率可能导致系统不稳定。请保存工作，确认后应用。")
                .arg(a->value())
                .arg(b->value()),
            QMessageBox::Yes | QMessageBox::No, QMessageBox::No) != QMessageBox::Yes)
      return;
    Offset c, m;
    if (!api.query(0, c) || !api.query(2, m) || c.mhz != core.mhz || m.mhz != memory.mhz) {
      QMessageBox::warning(&dialog, "显卡超频", "驱动状态已变化，请重新打开设置。");
      return dialog.reject();
    }
    bool ok = (a->value() == c.mhz || api.set(c, a->value())) && (b->value() == m.mhz || api.set(m, b->value()));
    Offset currentCore, currentMem;
    if (!ok || !api.query(0, currentCore) || currentCore.mhz != a->value() || !api.query(2, currentMem) ||
        currentMem.mhz != b->value()) {
      auto restore = [&](const Offset& old, int requested) {
        Offset now;
        if (!api.query(old.domain, now)) return false;
        if (now.mhz == old.mhz) return true;
        return now.mhz == requested && api.set(old, old.mhz);
      };
      bool memOk = restore(m, b->value()), coreOk = restore(c, a->value());
      QMessageBox::warning(&dialog, "显卡超频",
                           memOk && coreOk ? "驱动拒绝操作或回读失败，已确认原偏移。写入需要驱动授权。"
                                           : "未能确认原偏移已恢复，请立即检查显卡状态。");
      return dialog.reject();
    }
    settings.setValue(group + "core", a->value());
    settings.setValue(group + "memory", b->value());
    dialog.accept();
  });
  form->addRow(ui::label("写入需要驱动授权。关闭后不会自动重新应用。", "sub"));
  form->addRow(actions);
  dialog.exec();
}
}  // namespace gpu_settings

inline std::function<void(const llt::SystemSnapshot&)> addGpuSettings(QVBoxLayout* gpu, QSettings& settings,
                                                                      bool test) {
  using namespace gpu_settings;
  auto state = std::make_shared<State>();
  ui::Card discrete(gpu, "独立显卡"), overclock(gpu, "显卡超频");
  discrete.icon(2);
  overclock.icon(7);
  auto* stop = discrete.add(new QPushButton("停用"));
  auto* config = overclock.add(new QPushButton("频率设置"));
  stop->setEnabled(false);
  config->setEnabled(false);
  QObject::connect(stop, &QPushButton::clicked, stop, [state, stop] {
    const QString path = state->path;
    if (!state->canSleep()) return;
    if (QMessageBox::question(stop, "独立显卡",
                              "允许内核在显卡空闲时自动休眠？不会关闭应用，连接外接屏时显卡可能保持活动。",
                              QMessageBox::Yes | QMessageBox::No, QMessageBox::No) != QMessageBox::Yes)
      return;
    if (path != state->path || !state->canSleep()) {
      QMessageBox::information(stop, "独立显卡", "状态已变化，未修改电源策略。");
      return;
    }
    QFile f(path + "/power/control");
    bool ok = f.open(QIODevice::WriteOnly | QIODevice::Unbuffered) && f.write("auto\n", 5) == 5;
    f.close();
    if (!ok || read(path + "/power/control") != "auto")
      QMessageBox::warning(stop, "独立显卡", "未能启用自动休眠，请检查电源管理权限。");
    else
      stop->setEnabled(false);
  });
  QObject::connect(config, &QPushButton::clicked, config, [state, config, &settings] {
    const auto slot = state->slot;
    if (state->active()) clocks(config, slot, settings);
  });
  return [state, stop, config, discrete, overclock, test](const llt::SystemSnapshot& s) {
    *state = State{};
    const bool isolated =
        test || qEnvironmentVariableIsSet("LLT_SYSFS_ROOT") || qEnvironmentVariableIsSet("LLT_PROC_ROOT");
    static const QRegularExpression pci("^[0-9a-f]{4}:[0-9a-f]{2}:[0-9a-f]{2}\\.[0-7]$");
    for (const auto& d : s.gpu.devices) {
      auto slot = ui::str(d.slot);
      if (d.vendor_id != "0x10de" || !pci.match(slot).hasMatch()) continue;
      if (!state->slot.isEmpty()) {
        *state = State{};
        break;
      }
      state->slot = slot;
      if (!isolated) state->path = "/sys/bus/pci/devices/" + slot;
    }
    state->blocked = !s.gpu.blockers.empty() || !s.gpu.hybrid_mode.value_or(false) || s.gpu.devices.size() < 2;
    bool active = state->active();
    stop->setEnabled(state->canSleep());
    config->setEnabled(active);
    if (state->path.isEmpty())
      discrete.hint("未识别到可控制的单张 NVIDIA 独显");
    else if (!active)
      discrete.hint(read(state->path + "/power/runtime_status") == "suspended" ? "已休眠" : "设备状态不可用");
    else if (!s.gpu.blockers.empty())
      discrete.hint("使用中，请先关闭占用独显的应用。");
    else if (state->blocked)
      discrete.hint("停用需要混合模式和集成显卡。");
    else if (read(state->path + "/power/control") == "auto")
      discrete.hint("已启用自动休眠，当前仍在运行。");
    else
      discrete.hint(stop->isEnabled() ? "允许空闲独显自动休眠。" : "当前接口不允许更改电源策略。");
    overclock.hint(active ? "读取 NVIDIA 驱动提供的频率范围。" : "需要活动的 NVIDIA 独显和 NVML 驱动。");
  };
}
