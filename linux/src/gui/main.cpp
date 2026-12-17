#include "llt/config.hpp"
#include "llt/controller.hpp"
#include "widgets.hpp"
#include "extras.hpp"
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
#include <QSettings>
#include <QSlider>
#include <QSpinBox>
#include <QStackedWidget>
#include <QStandardItemModel>
#include <QStandardPaths>
#include <QSystemTrayIcon>
#include <QTimer>
#include <QtConcurrent/QtConcurrentRun>
#include <algorithm>
#include <functional>
#include <iostream>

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
  int memoryPct = -1;
};

QByteArray readValue(const QString& path) {
  QFile file(path);
  return file.open(QIODevice::ReadOnly) ? file.readAll().trimmed() : QByteArray{};
}

Readings readMetrics(const BatteryTelemetry& b) {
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
    r.memory = QString("%1 / %2 GiB").arg((total - available) / 1048576, 0, 'f', 1)
                   .arg(total / 1048576, 0, 'f', 1);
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

class Window final : public QWidget {
  QSettings settings;
  const bool test;
  bool dark;
  QStackedWidget* pages = new QStackedWidget;
  QButtonGroup* nav = new QButtonGroup(this);
  QLabel* heading = label("", "title");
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
  Toggle *autoEnabled = nullptr, *themeToggle = nullptr;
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
      return Update{readMetrics(snap.battery), std::move(snap), ctl.using_daemon(), std::move(result)};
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
    button->setFixedSize(76, 68);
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
    theme(dark);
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
    for (auto* b : nav->buttons()) b->setFixedHeight(std::clamp((height()-62)/9, 45, 76));
    layoutGroups();
  }
  void closeEvent(QCloseEvent* e) override {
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
    for (int i = 0; i < 4; ++i) {
      panels[i] = new QFrame;
      panels[i]->setObjectName("card");
      auto* col = cols[i] = column(panels[i], 7);
      col->setContentsMargins(15, 13, 15, 16);
      col->addWidget(label(headings[i], "sensorTitle"));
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
        bar->setFixedSize(48,7);
        bar->setStyleSheet("QProgressBar{background:#dcdcdc;border:0;}QProgressBar::chunk{background:#008aca;}");
        line->addWidget(bar);
      }
      return Meter{value,bar};
    };
    auto split = [&](int i, QString title) {
      auto* line = new QFrame;
      line->setFrameShape(QFrame::HLine);
      line->setFixedHeight(1);
      line->setStyleSheet("background:palette(base);");
      cols[i]->addSpacing(4);
      cols[i]->addWidget(line);
      cols[i]->addWidget(label(title,"sensorTitle"));
    };
    auto cpu = row(0,"使用率"), freq = row(0,"核心频率",false);
    auto fan0 = row(0,"风扇"), temp0 = row(0,"温度");
    auto gpuStatus = row(1,"工作状态",false), fan1 = row(1,"风扇"), temp1 = row(1,"核心温度");
    auto tasks = row(1,"占用进程",false);
    auto fan2 = row(2,"风扇"), temp2 = row(2,"温度");
    split(2,"电池");
    auto ac = row(2,"状态",false), level = row(2,"电量");
    auto ram = row(3,"使用率"), used = row(3,"容量",false);
    split(3,"磁盘");
    auto disk = row(3,"最高温度");
    for (auto* col : cols) col->addStretch();
    render.emplace_back([=, this](const SystemSnapshot& s) {
      auto pct = [](int n) { return n < 0 ? QString("—") : QString::number(n) + "%"; };
      cpu.set(pct(cpuPct),cpuPct);
      freq.set(metrics.clock);
      ram.set(pct(metrics.memoryPct),metrics.memoryPct);
      used.set(metrics.memory);
      const auto& b = s.battery;
      ac.set(b.ac_online ? (*b.ac_online ? "已接通电源" : "使用电池") :
             b.status == "Discharging" ? "放电中" : "—");
      level.set(pct(b.capacity_pct),b.capacity_pct);
      QString state;
      for (const auto& dev : s.gpu.devices) {
        state = str(dev.power_state);
        if (dev.vendor_id == "0x10de") break;
      }
      gpuStatus.set(state);
      tasks.set(QString::number(s.gpu.blockers.size()));
      std::array<std::optional<double>, 4> hottest{};
      for (const auto& t : s.thermals.temps) {
        auto name = str(t.hwmon_name + " " + t.label).toLower();
        int i = name.contains("gpu") || name.contains("nvidia") ? 1 :
                name.contains("nvme") || name.contains("drivetemp") ? 3 :
                name.contains("coretemp") || name.contains("k10temp") || name.contains("cpu") ? 0 : 2;
        if (!hottest[i] || t.celsius > *hottest[i]) hottest[i] = t.celsius;
      }
      std::array<Meter, 3> fans{fan0,fan1,fan2};
      for (auto m : fans) m.set({});
      for (const auto& f : s.thermals.fans) {
        auto name = str(f.label).toLower();
        int i = name.contains("gpu") ? 1 : name.contains("cpu") ? 0 : 2;
        fans[i].set(QString::number(f.rpm) + " RPM",
                    f.max_rpm.value_or(0) > 0 ? 100*f.rpm / *f.max_rpm : -1);
      }
      std::array<Meter, 4> temperatures{temp0,temp1,temp2,disk};
      for (int i=0; i<4; ++i)
        temperatures[i].set(hottest[i] ? QString::number(*hottest[i], 'f', 0)+" °C" : "—",
                            qRound(hottest[i].value_or(0)));
    });
    groups = new QGridLayout;
    groups->setSpacing(20);
    v->addLayout(groups);
    const QStringList titles{"电源", "显卡", "显示", "其他"};
    std::array<QVBoxLayout*, 4> boxes;
    for (int i = 0; i < 4; i++) {
      sections[i] = new QWidget;
      boxes[i] = column(sections[i], 10);
      boxes[i]->addWidget(label(titles[i], "group"));
    }
    layoutGroups();
    auto [power, gpu, display, other] = boxes;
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
    chargeMode.icon(1);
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
    Card graphics(gpu, "显卡工作模式"), chips(gpu, "图形设备"), blockers(gpu, "独显占用进程");
    graphics.icon(10); chips.icon(11); blockers.icon(16);
    auto* gpuMode = graphics.add(new QComboBox);
    gpuMode->setMinimumWidth(154);
    gpuMode->setMinimumHeight(43);
    gpuMode->addItems({"混合模式", "独显直连"});
    gpuMode->setPlaceholderText("只读");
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
      QStringList devices, tasks;
      graphics.hint(g.hybrid_mode ? "切换显卡工作模式可能需要重启。" : str(g.mode_summary));
      for (const auto& d : g.devices)
        devices << str(d.vendor_name + "  " + d.slot + "  " + d.driver_model + "  " + d.power_state);
      chips.hint(devices.isEmpty() ? "未发现图形设备" : devices.join('\n'));
      for (const auto& b : g.blockers) tasks << QString("%1   PID %2").arg(str(b.name)).arg(b.pid);
      blockers.hint(tasks.isEmpty() ? "未检测到占用" : tasks.join('\n'));
    });
    Card screen(display, "分辨率和刷新率");
    screen.icon(11);
    render.emplace_back([this, screen](const auto&) {
      auto* out = this->screen();
      if (!out) return;
      auto size = out->size() * out->devicePixelRatio();
      screen.hint(QString("%1 × %2   ·   %3 Hz   ·   %4%")
                      .arg(size.width())
                      .arg(size.height())
                      .arg(qRound(out->refreshRate()))
                      .arg(qRound(out->devicePixelRatio() * 100)));
    });
    auto* kcm = screen.add(new QPushButton("显示设置"));
    auto kcmshell = QStandardPaths::findExecutable("kcmshell6");
    kcm->setEnabled(!kcmshell.isEmpty());
    connect(kcm, &QPushButton::clicked, this, [this, kcmshell] {
      if (!QProcess::startDetached(kcmshell, {"kcm_kscreen"}))
        showMessage("无法打开 KDE 显示设置", true);
    });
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
    render.emplace_back([=, this, initialized = false, since = QElapsedTimer{},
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
      show(temp, b.has_temp ? QString::number(b.temp_celsius, 'f', 1) + " °C" : QString{});
      show(remaining, metrics.remaining);
      show(capacity, metrics.capacity);
      show(design, metrics.design);
      show(model, metrics.model);
      show(health, b.health_pct >= 0 ? QString::number(b.health_pct, 'f', 1) + "%" : QString{});
      show(cycles, b.cycle_count >= 0 ? QString::number(b.cycle_count) : QString{});
      show(voltage, b.voltage_volts > 0 ? QString::number(b.voltage_volts, 'f', 2) + " V" : QString{});
      show(charge, b.charge_type ? str(*b.charge_type) : QString{});
      if (b.present && discharging) {
        if (!since.isValid()) since.start();
        auto seconds = since.elapsed() / 1000;
        duration->setText(QString("%1 小时 %2 分钟").arg(seconds / 3600).arg(seconds / 60 % 60));
      } else {
        since.invalidate();
        duration->setText("—");
      }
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
    Card level(v, "亮度");
    level.box->setMinimumHeight(62);
    level.row->insertWidget(0, label("☼"));
    level.row->itemAt(0)->widget()->setStyleSheet("font-size:26px;");
    auto* slider = level.add(new QSlider(Qt::Horizontal));
    slider->setFixedSize(202, 30);
    slider->setTickPosition(QSlider::TicksBelow);
    slider->setStyleSheet("QSlider::groove:horizontal{height:4px;background:#494a4b;border-radius:2px;}"
                          "QSlider::handle:horizontal{width:16px;margin:-6px 0;background:#0067c0;border-radius:8px;}");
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
    v->addSpacing(18);
    auto* profiles = new QButtonGroup(this);
    auto* bar = new QHBoxLayout;
    bar->setSpacing(8);
    v->addLayout(bar);
    for (int i = 1; i <= 6; ++i) {
      auto* b = new QPushButton(QString::number(i));
      b->setAccessibleName(QString("灯光配置 %1").arg(i));
      b->setCheckable(true);
      b->setFixedHeight(36);
      b->setStyleSheet("QPushButton {background:palette(button); font-size:15px;}"
                       "QPushButton:hover {border-color:#777;} QPushButton:checked {background:#0067c0;color:white;}");
      profiles->addButton(b, i);
      bar->addWidget(b, 1);
    }
    v->addSpacing(38);

    class KeyboardView final : public QWidget {
      struct Lamp { QRectF rect; int hue; int zone; };
      QList<Lamp> lamps;
      QRectF area() const {
        double w = qMin(width() * 0.76, height() * 1262.0 / 694);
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
      int heightForWidth(int w) const override { return std::max(210,qRound(w*0.76*694/1262)); }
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
    for (int i = 1; i <= 2; i++) {
      Card fan(v, QString("风扇 %1").arg(i));
      auto* line = fan.add(new QLineEdit);
      line->setMinimumWidth(240);
      line->setPlaceholderText("温度:数值,温度:数值");
      auto* apply = fan.add(new QPushButton("应用"));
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
        fan.box->setEnabled(th.supports_custom_curve);
        QStringList points;
        for (const auto& pt : i == 1 ? th.fan1_curve : th.fan2_curve)
          points << QString("%1:%2").arg(pt.temp_c).arg(pt.rpm_or_pct);
        if (!line->isModified() && !line->hasFocus()) line->setText(points.join(','));
        fan.hint(th.supports_custom_curve ? "按温度升序输入，数值单位取决于驱动"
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
    render.emplace_back(addSessionRules(v, settings, test));
    auto cfg = load_automation_config();
    Card master(v, "自动切换配置", "由系统服务在电源状态发生变化时执行");
    autoEnabled = master.add(new Toggle("自动切换配置"));
    autoEnabled->setChecked(cfg.enabled);
    auto* interval = Card(v, "检测间隔").add(spin(250, 60000, cfg.poll_interval_ms));
    interval->setSuffix(" ms");
    interval->setSingleStep(250);
    auto rule = [v](QString title, const AutomationProfile& a) {
      v->addWidget(label(title, "group"));
      auto* mode = Card(v, "性能模式").add(new QComboBox);
      mode->addItem("保持不变", -1);
      addModes(mode);
      if (a.power_mode) mode->setCurrentIndex(mode->findData(int(*a.power_mode)));
      auto* light = Card(v, "键盘亮度").add(spin(-1, 255, a.kbd_brightness.value_or(-1)));
      light->setSpecialValueText("保持不变");
      auto choice = [v](const QString& name, std::optional<bool> b) {
        auto* combo = Card(v, name).add(new QComboBox);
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
    v->addWidget(save, 0, Qt::AlignRight);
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
      connect(button,&QPushButton::clicked,content,[content,index]{ content->setCurrentIndex(index); });
      auto* group = column(page,10);
      group->setAlignment(Qt::AlignTop);
      return group;
    };
    auto* app = category("应用行为",0);
    auto* appearance = category("外观",11);
    tabs->addStretch();
    categories->button(0)->setChecked(true);
    v = appearance;
    auto* showSensors = Card(v, "在主页显示传感器").add(new Toggle("显示传感器"));
    showSensors->setChecked(!sensors->isHidden());
    connect(showSensors, &Toggle::clicked, this, [this](bool on) {
      sensors->setVisible(on);
      if (!test) settings.setValue("sensors", on);
    });
    themeToggle = Card(v, "深色主题").add(new Toggle("深色主题"));
    themeToggle->setChecked(dark);
    connect(themeToggle, &Toggle::clicked, this, [this](bool on) {
      dark = on;
      applyTheme();
      if (!test) settings.setValue("dark", dark);
    });
    v = app;
    auto* minimize =
        Card(v, "关闭时最小化到系统托盘", "仅在桌面托盘可用时生效").add(new Toggle("最小化到托盘"));
    minimize->setChecked(settings.value("tray", true).toBool());
    connect(minimize, &Toggle::clicked, this, [this](bool value) { settings.setValue("tray", value); });
    auto* login = Card(v, "登录时启动", "使用 KDE 会话的自动启动目录").add(new Toggle("登录时启动"));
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
    auto setting = [this,v](QString title, QString hint, QString key, int icon, auto apply) {
      Card card(v,title,hint);
      card.icon(icon);
      auto* toggle = card.add(new Toggle(title));
      toggle->setChecked(settings.value(key,false).toBool());
      if (toggle->isChecked() && !test) apply(true);
      connect(toggle,&Toggle::clicked,this,[this,key,apply](bool on) {
        if (!test) settings.setValue(key,on);
        apply(on);
      });
    };
    setting("锁定窗口大小","阻止调整窗口大小。","lockSize",13,[this](bool on) {
      if (on) setFixedSize(size());
      else {
        setMinimumSize(650,600);
        setMaximumSize(QWIDGETSIZE_MAX,QWIDGETSIZE_MAX);
      }
    });
    setting("窗口置顶","请求窗口管理器将工具箱保持在其他窗口上方。","onTop",11,[this](bool on) {
      const bool visible = isVisible();
      setWindowFlag(Qt::WindowStaysOnTopHint,on);
      if (visible) show();
    });
    auto* rate = Card(v, "状态刷新间隔").add(spin(1, 60, settings.value("seconds", 3).toInt()));
    rate->setSuffix(" s");
    poll.setInterval(rate->value() * 1000);
    connect(rate, &QSpinBox::valueChanged, this, [this](int n) {
      poll.setInterval(n * 1000);
      settings.setValue("seconds", n);
    });
  }

  void runTest() {
    bool ok = ::automation::checkTriggers() && macroSelfTest() && pages->count() == 9 && profile->count() == 5 && !to_json(snapshot).empty() &&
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
    for (auto* b : pages->currentWidget()->findChildren<QPushButton*>())
      if (b->text() == "外观") b->click();
    ok &= themeToggle->isVisible();
    themeToggle->click();
    ok &= dark == themeToggle->isChecked();
    themeToggle->click();
    nav->button(0)->click();
    if (!qEnvironmentVariableIsEmpty("LLT_SCREENSHOT")) resize(1480, 870);
    QTimer::singleShot(100, this, [this, ok] {
      auto path = qEnvironmentVariable("LLT_SCREENSHOT");
      bool passed = ok && (path.isEmpty() || grab().save(path));
      if (!path.isEmpty()) {
        const QStringList names{"home", "battery", "keyboard", "cooling", "rules", "macro"};
        for (int i : {1, 2, 4, 5}) {
          nav->button(i)->click();
          // Let the scroll area settle after height-for-width widgets receive their new width.
          QCoreApplication::processEvents(QEventLoop::ExcludeUserInputEvents);
          QCoreApplication::sendPostedEvents(nullptr, QEvent::LayoutRequest);
          passed &= grab().save(QFileInfo(path).absolutePath() + "/" + QFileInfo(path).completeBaseName()
                                + "-" + names[i] + ".png");
        }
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
    auto* root = new QHBoxLayout(this);
    root->setContentsMargins(14, 12, 14, 14);
    root->setSpacing(14);
    auto* rail = column(nullptr, 4);
    root->addLayout(rail);
    auto* panel = new QFrame;
    panel->setObjectName("panel");
    root->addWidget(panel, 1);
    auto* body = column(panel, 8);
    body->setContentsMargins(30, 20, 12, 8);
    auto* top = new QHBoxLayout;
    body->addLayout(top);
    top->addWidget(heading);
    top->addStretch();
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
  app.setStyle("Fusion");
  Window window(test);
  if (test || !background || !QSystemTrayIcon::isSystemTrayAvailable()) window.show();
  return app.exec();
}
