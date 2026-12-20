#pragma once

#include "widgets.hpp"
#include "llt/types.hpp"
#include <QDialog>
#include <QDir>
#include <QHeaderView>
#include <QTabWidget>
#include <QTreeWidget>
#include <sys/syscall.h>
#include <signal.h>
#include <unistd.h>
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
  llt::GpuState snapshot;
  bool active() const {
    return !path.isEmpty() && read(path + "/vendor") == "0x10de" &&
           read(path + "/power/runtime_status") == "active";
  }
  bool canSleep() const {
    return !blocked && active() && read(path + "/boot_vga") == "0" && read(path + "/power/control") == "on" &&
           QFileInfo(path + "/power/control").isWritable();
  }
};

// A process name or PID alone is not an identity. Pin the task while the dialog
// is open, then recheck its executable, UIDs and GPU descriptors at confirmation.
inline QString application(const llt::GpuProcessBlocker& task) {
  if (!getuid() || getuid() != geteuid() || task.pid <= 1 || task.pid == getpid() || task.pid == getppid())
    return {};
  const QString base = "/proc/" + QString::number(task.pid);
  QFile status(base + "/status");
  if (!status.open(QIODevice::ReadOnly)) return {};
  const auto ids = status.readAll().split('\n');
  const auto own = QByteArray::number(getuid());
  bool same = false;
  for (const auto& line : ids)
    if (line.startsWith("Uid:")) same = line.simplified() == "Uid: " + own + " " + own + " " + own + " " + own;
  if (!same || read(base + "/comm").toStdString() != task.name) return {};
  const auto exe = QFileInfo(base + "/exe").canonicalFilePath();
  static const QStringList protectedApps{
      "systemd", "dbus-daemon", "dbus-broker", "plasmashell", "ksmserver", "kwin_wayland",  "kwin_x11",
      "Xorg",    "Xwayland",    "gnome-shell", "sway",        "Hyprland",  "legion-toolkit"};
  if (exe.isEmpty() || protectedApps.contains(QFileInfo(exe).fileName())) return {};
  const auto devices = ui::str(task.device).split(", ");
  const QDir fds(base + "/fd");
  static const QRegularExpression node("^/dev/(nvidia[0-9]+|dri/(card|renderD)[0-9]+)$");
  for (const auto& name : fds.entryList(QDir::AllEntries | QDir::System | QDir::NoDotAndDotDot, QDir::Unsorted)) {
    const auto target = QFileInfo(fds.filePath(name)).symLinkTarget();
    if (node.match(target).hasMatch() && devices.contains(target)) return exe;
  }
  return {};
}

inline void details(QWidget* parent, const std::shared_ptr<State>& current, bool isolated) {
  QDialog dialog(parent);
  dialog.setWindowTitle("独立显卡管理");
  dialog.resize(740, 480);
  auto* layout = new QVBoxLayout(&dialog);
  auto* tabs = new QTabWidget;
  layout->addWidget(tabs);
  auto* apps = new QTreeWidget;
  auto* cards = new QTreeWidget;
  for (auto* table : {apps, cards}) {
    table->setRootIsDecorated(false);
    table->setSelectionMode(QAbstractItemView::SingleSelection);
    table->setAlternatingRowColors(true);
  }
  apps->setHeaderLabels({"应用程序", "PID", "设备", "可执行文件"});
  cards->setHeaderLabels({"PCI 地址", "厂商", "设备 ID", "驱动", "DRM", "运行状态", "电源状态"});
  tabs->addTab(apps, "占用进程");
  tabs->addTab(cards, "显卡信息");
  auto* note = ui::label("", "sub");
  note->setWordWrap(true);
  layout->addWidget(note);
  auto* buttons = new QDialogButtonBox(QDialogButtonBox::Close);
  auto* update = buttons->addButton("刷新", QDialogButtonBox::ActionRole);
  auto* quit = buttons->addButton("请求退出", QDialogButtonBox::ActionRole);
  layout->addWidget(buttons);
  QObject::connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
  auto snapshot = current->snapshot;
  std::vector<std::unique_ptr<QFile>> handles;
  auto populate = [&] {
    quit->setEnabled(false);
    apps->clear();
    cards->clear();
    handles.clear();
    snapshot = current->snapshot;
    for (const auto& d : snapshot.devices)
      new QTreeWidgetItem(cards,
                          {ui::str(d.slot), ui::str(d.vendor_name), ui::str(d.device_id), ui::str(d.driver_model),
                           ui::str(d.drm_card), ui::str(d.runtime_status), ui::str(d.power_state)});
    for (const auto& task : snapshot.blockers) {
      auto handle = std::make_unique<QFile>();
      QString path;
      if (!isolated && task.pid > 1 && getuid()) {
        int fd = int(::syscall(SYS_pidfd_open, task.pid, 0));
        if (fd >= 0) {
          if (handle->open(fd, QIODevice::ReadOnly, QFileDevice::AutoCloseHandle))
            path = application(task);
          else
            ::close(fd);
        }
      }
      handles.emplace_back(std::move(handle));
      auto* row =
          new QTreeWidgetItem(apps, {ui::str(task.name), QString::number(task.pid), ui::str(task.device), path});
      row->setToolTip(3, path.isEmpty() ? "无法确认进程身份、用户或设备，仅读取状态。" : path);
    }
    for (auto* table : {apps, cards})
      for (int i = 0; i < table->columnCount() - 1; ++i) table->resizeColumnToContents(i);
    note->setText(snapshot.blockers.empty()
                      ? "未检测到占用独显的进程。"
                      : "仅可请求当前用户的应用退出。先保存工作，再选择单个进程。刷新显示工具箱最近一次采样。");
  };
  QObject::connect(update, &QPushButton::clicked, &dialog, populate);
  auto selection = [apps, tabs, quit] {
    const auto rows = apps->selectedItems();
    quit->setEnabled(tabs->currentIndex() == 0 && rows.size() == 1 && !rows.first()->text(3).isEmpty());
  };
  QObject::connect(apps, &QTreeWidget::itemSelectionChanged, &dialog, selection);
  QObject::connect(tabs, &QTabWidget::currentChanged, &dialog, selection);
  QObject::connect(quit, &QPushButton::clicked, &dialog, [&] {
    const auto rows = apps->selectedItems();
    if (isolated || rows.size() != 1) return;
    const int index = apps->indexOfTopLevelItem(rows.first());
    if (index < 0) return;
    const auto path = rows.first()->text(3);
    const auto task = snapshot.blockers.at(index);
    const int fd = handles.at(index)->handle();
    if (path.isEmpty() || fd < 0) return;
    QMessageBox confirm(QMessageBox::Warning, "请求退出应用程序",
                        QString("向 %1（PID %2）发送退出请求？未保存的工作可能丢失。").arg(path).arg(task.pid),
                        QMessageBox::Yes | QMessageBox::No, &dialog);
    confirm.setTextFormat(Qt::PlainText);
    confirm.setDefaultButton(QMessageBox::No);
    if (confirm.exec() != QMessageBox::Yes) return;
    if (application(task) != path || ::syscall(SYS_pidfd_send_signal, fd, SIGTERM, nullptr, 0) != 0)
      note->setText("应用状态已改变或权限不足，未发送退出请求。");
    else
      note->setText("已发送退出请求，请在下次采样后刷新。");
    apps->clearSelection();
  });
  populate();
  dialog.exec();
}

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
  discrete.icon(30);
  overclock.icon(31);
  auto* statusDot = new QLabel;
  statusDot->setFixedSize(10, 10);
  statusDot->setStyleSheet("background:#888;border-radius:5px;");
  auto* statusText = ui::label("未识别", "sub");
  statusText->setStyleSheet("font-size:13px;font-weight:600;");
  auto* badge = new QHBoxLayout;
  badge->setSpacing(6);
  badge->addWidget(statusDot);
  badge->addWidget(statusText);
  discrete.row->addLayout(badge);
  auto* info = discrete.add(new QPushButton("管理"));
  auto* stop = discrete.add(new QPushButton("停用"));
  auto* config = overclock.add(new QPushButton("频率设置"));
  stop->setEnabled(false);
  config->setEnabled(false);
  const bool isolated = test || qEnvironmentVariableIsSet("LLT_SYSFS_ROOT") ||
                        qEnvironmentVariableIsSet("LLT_PROC_ROOT") || qEnvironmentVariableIsSet("LLT_SOCKET_PATH");
  QObject::connect(info, &QPushButton::clicked, info, [state, info, isolated] { details(info, state, isolated); });
  auto previous = std::make_shared<QString>();
  QObject::connect(stop, &QPushButton::clicked, stop, [state, stop, previous] {
    const QString path = state->path;
    if (path.isEmpty()) return;
    if (*previous == path && read(path + "/power/control") == "auto") {
      if (QMessageBox::question(stop, "恢复电源策略", "撤销本次自动休眠设置？独显可能会被唤醒。",
                                QMessageBox::Yes | QMessageBox::No, QMessageBox::No) != QMessageBox::Yes)
        return;
      QFile file(path + "/power/control");
      if (state->path != path || read(path + "/vendor") != "0x10de" || read(path + "/power/control") != "auto" ||
          !file.open(QIODevice::WriteOnly | QIODevice::Unbuffered) || file.write("on\n", 3) != 3 ||
          read(path + "/power/control") != "on")
        return void(QMessageBox::warning(stop, "独立显卡", "未能确认原电源策略已恢复。"));
      previous->clear();
      stop->setEnabled(false);
      return;
    }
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
    else {
      *previous = path;
      stop->setEnabled(false);
    }
  });
  QObject::connect(config, &QPushButton::clicked, config, [state, config, &settings] {
    const auto slot = state->slot;
    if (state->active()) clocks(config, slot, settings);
  });
  return [state, stop, config, discrete, overclock, isolated, previous, statusDot,
          statusText](const llt::SystemSnapshot& s) {
    *state = State{};
    state->snapshot = s.gpu;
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
    const bool undo =
        !previous->isEmpty() && *previous == state->path && read(state->path + "/power/control") == "auto";
    if (!undo) previous->clear();
    stop->setText(undo ? "撤销休眠策略" : "停用");
    stop->setEnabled(undo || state->canSleep());
    config->setEnabled(active);
    auto setBadge = [&](const QString& color, const QString& label) {
      statusDot->setStyleSheet("background:" + color + ";border-radius:5px;");
      statusText->setText(label);
    };
    if (state->path.isEmpty()) {
      setBadge("#888888", "未识别");
      discrete.hint("未识别到可控制的单张 NVIDIA 独显");
    } else if (!active) {
      const bool suspended = read(state->path + "/power/runtime_status") == "suspended";
      setBadge(suspended ? "#e0533c" : "#888888", suspended ? "已休眠" : "不可用");
      discrete.hint(suspended ? "已休眠（低功耗）" : "设备状态不可用");
    } else if (!s.gpu.blockers.empty()) {
      setBadge("#f0a020", "运行中");
      discrete.hint(QString("使用中（%1 个进程），请先关闭占用独显的应用。").arg(s.gpu.blockers.size()));
    } else if (state->blocked) {
      setBadge("#2ea043", "已启用");
      discrete.hint("停用需要混合模式和集成显卡。");
    } else if (read(state->path + "/power/control") == "auto") {
      setBadge("#2ea043", "等待休眠");
      discrete.hint("已启用自动休眠，当前仍在运行。");
    } else {
      setBadge("#2ea043", "已启用");
      discrete.hint(stop->isEnabled() ? "允许空闲独显自动休眠。" : "当前接口不允许更改电源策略。");
    }
    overclock.hint(active ? "读取 NVIDIA 驱动提供的频率范围。" : "需要活动的 NVIDIA 独显和 NVML 驱动。");
  };
}
