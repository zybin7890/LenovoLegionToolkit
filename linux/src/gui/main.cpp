#include "llt/config.hpp"
#include "llt/controller.hpp"
#include "widgets.hpp"
#include "extras.hpp"
#include "llt/machine.h"
#include <QActionGroup>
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
  QString clock, memory, model, capacity, remaining;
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
    auto unit = prefix == "energy_" ? " mWh" : " mAh";
    auto format = [unit](double n) { return QString::number(qRound64(n / 1000)) + unit; };
    r.capacity = "满充 " + format(full);
    auto design = readValue(path + prefix + "full_design").toDouble();
    if (design > 0) r.capacity += "    设计 " + format(design);
    bool valid = false;
    auto now = readValue(path + prefix + "now").toDouble(&valid);
    if (valid) {
      r.remaining = format(now);
      auto rate = readValue(path + (prefix == "energy_" ? "power_now" : "current_now")).toDouble();
      if (rate > 0 && b.status == "Discharging")
        r.remaining += QString("    预计可用 %1 分钟").arg(qRound64(60 * now / rate));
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
  QLabel *heading = label("", "title"), *status = label("正在读取设备…", "status");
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
    status->setText(info.join("   ·   "));
    tray->setToolTip("Lenovo Legion Toolkit\n" + status->text());
    if (test) QTimer::singleShot(80, this, [this] { runTest(); });
  }

  QVBoxLayout* page(const QString& name, QVBoxLayout* rail) {
    int index = pages->count();
    auto* button = new QToolButton;
    button->setFixedSize(76, 58);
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
    auto* v = column(body);
    v->setAlignment(Qt::AlignTop);
    v->setContentsMargins(0, 0, 12, 18);
    scroll->setWidget(body);
    pages->addWidget(scroll);
    connect(button, &QToolButton::clicked, this, [this, index, name] {
      pages->setCurrentIndex(index);
      heading->setText(name);
    });
    return v;
  }

  void applyTheme() {
    theme(dark);
    for (auto* b : nav->buttons())
      b->setIcon(symbol(nav->id(b), palette().color(QPalette::WindowText)));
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
    const QStringList headings{"CPU", "GPU", "主板与电池", "内存与磁盘"};
    std::array<QLabel*, 4> values;
    std::array<QProgressBar*, 4> bars;
    for (int i = 0; i < 4; ++i) {
      panels[i] = new QFrame;
      panels[i]->setObjectName("card");
      auto* col = column(panels[i], 6);
      col->setContentsMargins(14, 12, 14, 14);
      col->addWidget(label(headings[i], "sensorTitle"));
      values[i] = label("", "sub");
      values[i]->setWordWrap(true);
      col->addWidget(values[i], 1, Qt::AlignTop);
      bars[i] = new QProgressBar;
      bars[i]->setTextVisible(false);
      bars[i]->setFixedHeight(5);
      col->addWidget(bars[i]);
    }
    render.emplace_back([this, values, bars](const SystemSnapshot& s) {
      auto pct = [](int n) { return n < 0 ? QString("—") : QString::number(n) + "%"; };
      QStringList rows[4];
      rows[0] << "使用率    " + pct(cpuPct);
      if (!metrics.clock.isEmpty()) rows[0] << "频率    " + metrics.clock;
      for (const auto& gpu : s.gpu.devices)
        rows[1] << str(gpu.vendor_name + "    " + gpu.power_state);
      const auto& b = s.battery;
      if (b.ac_online) rows[2] << (*b.ac_online ? "已接通电源" : "使用电池");
      if (b.present) rows[2] << "电量    " + pct(b.capacity_pct);
      if (!metrics.memory.isEmpty()) rows[3] << metrics.memory;
      std::array<int, 4> levels{cpuPct, -1, b.capacity_pct, metrics.memoryPct};
      std::array<std::optional<double>, 4> hottest{};
      for (const auto& t : s.thermals.temps) {
        auto name = str(t.hwmon_name + " " + t.label).toLower();
        int i = name.contains("gpu") || name.contains("nvidia") ? 1 :
                name.contains("nvme") || name.contains("drivetemp") ? 3 :
                name.contains("coretemp") || name.contains("k10temp") || name.contains("cpu") ? 0 : 2;
        if (!hottest[i] || t.celsius > *hottest[i]) hottest[i] = t.celsius;
      }
      for (const auto& f : s.thermals.fans) {
        auto name = str(f.label).toLower();
        int i = name.contains("gpu") ? 1 : name.contains("cpu") ? 0 : 2;
        if (rows[i].size() < 4) rows[i] << str(f.label) + QString("    %1 RPM").arg(f.rpm);
      }
      if (hottest[1]) levels[1] = std::clamp(qRound(*hottest[1]), 0, 100);
      for (int i = 0; i < 4; ++i) {
        if (hottest[i]) rows[i] << QString(i == 3 ? "磁盘最高温度    %1 °C" : "最高温度    %1 °C")
                                      .arg(*hottest[i], 0, 'f', 0);
        values[i]->setText(rows[i].isEmpty() ? "暂无读数" : rows[i].join('\n'));
        bars[i]->setVisible(levels[i] >= 0);
        bars[i]->setValue(levels[i]);
      }
    });
    groups = new QGridLayout;
    groups->setSpacing(16);
    v->addLayout(groups);
    const QStringList titles{"电源", "显卡", "显示", "其他"};
    std::array<QVBoxLayout*, 4> boxes;
    for (int i = 0; i < 4; i++) {
      sections[i] = new QWidget;
      boxes[i] = column(sections[i]);
      boxes[i]->addWidget(label(titles[i], "group"));
    }
    layoutGroups();
    auto [power, gpu, display, other] = boxes;
    Card mode(power, "性能模式");
    auto* custom = mode.add(new QPushButton("⚙"));
    custom->setAccessibleName("散热与功耗设置");
    custom->setToolTip(custom->accessibleName());
    connect(custom, &QPushButton::clicked, this, [this] { nav->button(3)->click(); });
    profile = mode.add(new QComboBox);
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
    auto* charge = chargeMode.add(new QComboBox);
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
    auto* gpuMode = graphics.add(new QComboBox);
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
    Card meter(v, "电池状态");
    auto* bar = meter.add(new QProgressBar);
    bar->setTextVisible(false);
    bar->setFixedSize(150, 7);
    v->addWidget(label("充电设置", "group"));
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
    v->addWidget(label("电池信息", "group"));
    Card rate(v, "放电功率"), duration(v, "本次使用电池时长");
    render.emplace_back([rate, duration, since = QElapsedTimer{}, low = 0., high = 0.]
                        (const SystemSnapshot& s) mutable {
      const auto& b = s.battery;
      if (!b.present || b.status != "Discharging") {
        since.invalidate();
        low = high = 0;
        rate.hint("未放电");
        duration.hint("—");
        return;
      }
      if (!since.isValid()) since.start();
      auto seconds = since.elapsed() / 1000;
      duration.hint(QString("%1 小时 %2 分钟（从工具箱开始监测时计）")
                        .arg(seconds / 3600).arg(seconds / 60 % 60));
      const double watts = std::abs(b.power_watts);
      if (watts == 0) {
        rate.hint("暂未检测到放电功率");
        return;
      }
      low = low > 0 ? std::min(low, watts) : watts;
      high = std::max(high, watts);
      rate.hint(QString("当前 %1 W    最低 %2 W    最高 %3 W")
                    .arg(watts, 0, 'f', 2).arg(low, 0, 'f', 2).arg(high, 0, 'f', 2));
    });
    Card model(v, "制造商与型号"), capacity(v, "电池容量"), remaining(v, "剩余容量");
    render.emplace_back([this, model, capacity, remaining](const SystemSnapshot&) {
      model.hint(metrics.model.isEmpty() ? "无数据" : metrics.model);
      capacity.hint(metrics.capacity.isEmpty() ? "无数据" : metrics.capacity);
      remaining.hint(metrics.remaining.isEmpty() ? "无数据" : metrics.remaining);
    });
    Card health(v, "电池健康度"), stats(v, "实时读数"), charge(v, "充电方式");
    render.emplace_back([=, initialized = false](const SystemSnapshot& s) mutable {
      const auto& b = s.battery;
      bar->setVisible(b.capacity_pct >= 0);
      bar->setValue(b.capacity_pct);
      QStringList parts;
      if (b.capacity_pct >= 0) parts << QString::number(b.capacity_pct) + "%";
      if (b.present) parts << str(b.name) << str(b.status);
      meter.hint(b.present ? parts.join("   ·   ") : "未检测到电池");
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
      QStringList metrics, history;
      if (b.cycle_count >= 0) history << QString("循环 %1 次").arg(b.cycle_count);
      if (b.health_pct >= 0) history << QString::number(b.health_pct, 'f', 1) + "%";
      if (b.voltage_volts > 0) metrics << QString::number(b.voltage_volts, 'f', 2) + " V";
      if (b.present && b.power_watts != 0) metrics << QString::number(b.power_watts, 'f', 1) + " W";
      if (b.has_temp) metrics << QString::number(b.temp_celsius, 'f', 1) + " °C";
      health.hint(history.isEmpty() ? "无数据" : history.join("   ·   "));
      stats.hint(metrics.isEmpty() ? "无数据" : metrics.join("   ·   "));
      charge.hint(b.charge_type ? str(*b.charge_type) : "无数据");
    });
  }

  void keyboard(QVBoxLayout* v) {
    Card level(v, "亮度");
    auto* slider = level.add(new QSlider(Qt::Horizontal));
    slider->setMinimumWidth(160);
    slider->setTickPosition(QSlider::TicksBelow);
    auto* apply = level.add(new QPushButton("应用"));
    connect(apply, &QPushButton::clicked, this, [this, slider] {
      updateData([n = slider->value()](auto& c) { return c.set_kbd_brightness(n); });
    });
    for (auto [text, value] : std::initializer_list<std::pair<const char*, KbdPreset>>{
             {"关闭", KbdPreset::Off}, {"低", KbdPreset::Low}, {"高", KbdPreset::High}}) {
      auto* b = level.add(new QPushButton(text));
      connect(b, &QPushButton::clicked, this, [this, value, slider] {
        slider->setProperty("dirty", false);
        updateData([value](auto& c) { return c.set_kbd_preset(value); });
      });
    }
    connect(slider, &QSlider::valueChanged, this, [slider] { slider->setProperty("dirty", true); });

    auto* profiles = new QButtonGroup(this);
    auto* bar = new QHBoxLayout;
    v->addLayout(bar);
    for (int i = 1; i <= 6; ++i) {
      auto* b = new QPushButton(QString::number(i));
      b->setAccessibleName(QString("灯光配置 %1").arg(i));
      b->setCheckable(true);
      b->setStyleSheet("QPushButton:checked {background:palette(highlight); color:palette(highlighted-text)}");
      profiles->addButton(b, i);
      bar->addWidget(b, 1);
    }

    // The sysfs backend exposes four zones. Keys in the same zone always move together.
    auto* board = new QFrame;
    board->setObjectName("card");
    board->setMinimumHeight(200);
    auto* layout = new QHBoxLayout(board);
    auto* keyboardRows = new QVBoxLayout;
    auto* numpad = new QGridLayout;
    layout->addLayout(keyboardRows, 15);
    layout->addLayout(numpad, 4);
    numpad->setSpacing(3);
    layout->setContentsMargins(14, 22, 14, 22);
    keyboardRows->setSpacing(4);
    v->addWidget(board);
    const QStringList rows{
        "Esc F1 F2 F3 F4 F5 F6 F7 F8 F9 F10 F11 F12 Prt Ins Del ▶ ■ ◀ ▶",
        "~ 1 2 3 4 5 6 7 8 9 0 - = ⌫ Num / * -",
        "Tab Q W E R T Y U I O P [ ] \\ 7 8 9 +",
        "Caps A S D F G H J K L ; ' Enter 4 5 6 +",
        "Shift Z X C V B N M , . / Shift 1 2 3 ↵",
        "Ctrl Fn Win Alt Space Alt Ctrl ← ↑ ↓ → 0 . ↵"};
    std::array<QList<QPushButton*>, 4> keys;
    Card select(v, "目标区域", "点击任意键可选择或取消整个分区。");
    std::array<QPushButton*, 4> zones;
    for (int i = 0; i < 4; ++i) {
      zones[i] = select.add(new QPushButton(QString::number(i + 1)));
      zones[i]->setAccessibleName(QString("第 %1 区").arg(i + 1));
      zones[i]->setCheckable(true);
      zones[i]->setChecked(true);
    }
    int r = 0;
    for (auto row : rows) {
      auto* line = new QHBoxLayout;
      line->setSpacing(3);
      keyboardRows->addLayout(line);
      const auto caps = row.split(' ');
      for (int j = 0; j < caps.size(); ++j) {
        auto cap = caps.at(j);
        const int col = j - (caps.size() - (r == 5 ? 3 : 4));
        if ((r == 3 || r == 5) && col == (r == 5 ? 2 : 3)) continue;
        const int i = col >= 0 ? 3 : j * 3 / (caps.size() - (r == 5 ? 3 : 4));
        auto* key = new QPushButton(cap);
        key->setFocusPolicy(Qt::NoFocus);
        key->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Expanding);
        key->setCursor(Qt::PointingHandCursor);
        key->setToolTip(QString("%1 · 第 %2 区").arg(cap).arg(i + 1));
        if (col < 0) {
          line->addWidget(key, cap == "Space" ? 5 : (cap.size() > 3 || cap == "⌫" ? 2 : 1));
        } else {
          numpad->addWidget(key, r, r == 5 && col == 1 ? 2 : col,
                            col == 3 && (r == 2 || r == 4) ? 2 : 1, r == 5 && col == 0 ? 2 : 1);
        }
        keys[i].append(key);
        connect(key, &QPushButton::clicked, zones[i], &QPushButton::toggle);
      }
      ++r;
    }
    auto* all = select.add(new QPushButton("全选"));
    auto* none = select.add(new QPushButton("取消全选"));
    connect(all, &QPushButton::clicked, this, [zones] { for (auto* b : zones) b->setChecked(true); });
    connect(none, &QPushButton::clicked, this, [zones] { for (auto* b : zones) b->setChecked(false); });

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
        for (auto* key : keys[i]) key->setStyleSheet(style);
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
      effect.hint("预览已更新，切换配置前请先保存。");
    };
    connect(color, &QPushButton::clicked, this, [=] { recolor(false); });
    connect(gradient, &QPushButton::clicked, this, [=] { recolor(true); });
    auto load = [=, this](int index) {
      auto saved = settings.value(QString("lighting/profile%1").arg(index)).toStringList();
      for (int i = 0; i < 4; ++i) {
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
      level.hint(k.available ? QString("当前 %1 / %2").arg(k.brightness).arg(k.max_brightness)
                             : "未发现键盘背光设备");
      if (k.available) {
        slider->setRange(0, k.max_brightness);
        if (!slider->property("dirty").toBool() || slider->value() == k.brightness) {
          slider->setValue(k.brightness);
          slider->setProperty("dirty", false);
        }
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
    v->addWidget(label("外观", "group"));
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
    v->addWidget(label("应用行为", "group"));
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
    themeToggle->click();
    ok &= dark == themeToggle->isChecked();
    themeToggle->click();
    nav->button(0)->click();
    if (!qEnvironmentVariableIsEmpty("LLT_SCREENSHOT")) resize(1360, 850);
    QTimer::singleShot(100, this, [this, ok] {
      auto path = qEnvironmentVariable("LLT_SCREENSHOT");
      bool passed = ok && (path.isEmpty() || grab().save(path));
      if (!path.isEmpty()) {
        const QStringList names{"home", "battery", "keyboard", "cooling", "rules", "macro"};
        for (int i : {1, 2, 4, 5}) {
          nav->button(i)->click();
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
    resize(QSize(1250, 780).boundedTo(screen()->availableGeometry().size() - QSize(32, 64)));
    auto* root = new QHBoxLayout(this);
    root->setContentsMargins(8, 10, 12, 12);
    root->setSpacing(12);
    auto* rail = column(nullptr, 4);
    root->addLayout(rail);
    auto* panel = new QFrame;
    panel->setObjectName("panel");
    root->addWidget(panel, 1);
    auto* body = column(panel, 8);
    body->setContentsMargins(24, 16, 12, 8);
    auto* top = new QHBoxLayout;
    body->addLayout(top);
    top->addWidget(heading);
    top->addStretch();
    top->addWidget(status);
    auto* refresh = new QPushButton("刷新");
    top->addWidget(refresh);
    connect(refresh, &QPushButton::clicked, this, [this] { updateData(); });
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
    Card(about, "设备型号", QString::fromUtf8(machine.model));
    Card(about, "BIOS", QString::fromUtf8(machine.bios));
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
