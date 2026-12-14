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

struct Update {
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
      return Update{ctl.get_snapshot(), ctl.using_daemon(), std::move(result)};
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
      mode.hint(present ? str(s.power_mode_source) : "未检测到平台性能配置");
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
    toggle(
        power, "电池养护模式", [](auto& s) { return s.battery.conservation_mode; },
        [](auto& c, bool on) { return c.set_conservation_mode(on); });
    toggle(
        power, "快速充电", [](auto& s) { return s.battery.rapid_charge; },
        [](auto& c, bool on) { return c.set_rapid_charge(on); });
    auto hw = [this](auto* v, QString name, HardwareSwitch sw, auto field) {
      toggle(
          v, name, [field](auto& s) { return s.switches.*field; },
          [sw](auto& c, bool on) { return c.set_hardware_switch(sw, on); });
    };
    hw(power, "关机 USB 供电", HardwareSwitch::UsbCharging, &HardwareSwitchesState::usb_charging);
    Card graphics(gpu, "显卡工作模式"), chips(gpu, "图形设备"), blockers(gpu, "独显占用进程");
    render.emplace_back([=](const SystemSnapshot& s) {
      const auto& g = s.gpu;
      QStringList devices, tasks;
      graphics.hint(g.hybrid_mode ? (*g.hybrid_mode ? "混合模式" : "独显直连") : str(g.mode_summary));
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
      if (b.present) metrics << QString::number(b.power_watts, 'f', 1) + " W";
      if (b.has_temp) metrics << QString::number(b.temp_celsius, 'f', 1) + " °C";
      health.hint(history.isEmpty() ? "无数据" : history.join("   ·   "));
      stats.hint(metrics.isEmpty() ? "无数据" : metrics.join("   ·   "));
      charge.hint(b.charge_type ? str(*b.charge_type) : "无数据");
    });
  }

  void keyboard(QVBoxLayout* v) {
    Card preset(v, "键盘背光");
    for (auto [text, value] : std::initializer_list<std::pair<const char*, KbdPreset>>{
             {"关闭", KbdPreset::Off}, {"低", KbdPreset::Low}, {"高", KbdPreset::High}}) {
      auto* b = preset.add(new QPushButton(text));
      connect(b, &QPushButton::clicked, this,
              [this, value] { updateData([value](auto& c) { return c.set_kbd_preset(value); }); });
    }
    Card level(v, "亮度");
    auto* slider = level.add(new QSlider(Qt::Horizontal));
    slider->setMinimumWidth(160);
    auto* apply = level.add(new QPushButton("应用"));
    connect(apply, &QPushButton::clicked, this, [this, slider] {
      updateData([n = slider->value()](auto& c) { return c.set_kbd_brightness(n); });
    });
    v->addWidget(label("四区 RGB", "group"));
    Card rgb(v, "分区颜色");
    std::array<QPushButton*, 4> colors{};
    auto paint = [](auto* b, QColor color) {
      b->setProperty("zone", color);
      b->setStyleSheet(QString("background:%1;color:%2")
                           .arg(color.name(), color.lightness() < 130 ? "white" : "black"));
    };
    for (int i = 0; i < 4; i++) {
      auto* b = colors[i] = rgb.add(new QPushButton(QString::number(i + 1)));
      b->setAccessibleName(QString("第 %1 区").arg(i + 1));
      connect(b, &QPushButton::clicked, this, [=, this] {
        auto color = QColorDialog::getColor(b->property("zone").value<QColor>(), this, "选择颜色");
        if (color.isValid()) paint(b, color);
      });
    }
    auto* save = rgb.add(new QPushButton("应用"));
    connect(save, &QPushButton::clicked, this, [this, colors] {
      std::array<RgbColor, 4> zones{};
      for (int i = 0; i < 4; i++) {
        QColor color = colors[i]->property("zone").value<QColor>();
        zones[i] = {uint8_t(color.red()), uint8_t(color.green()), uint8_t(color.blue())};
      }
      updateData([zones](auto& c) { return c.set_kbd_rgb_zones(zones); });
    });
    render.emplace_back([=, ready = false, loaded = false](const SystemSnapshot& s) mutable {
      const auto& k = s.keyboard;
      preset.box->setEnabled(k.available);
      preset.hint(k.available ? str(k.device_name) : "未发现键盘背光设备");
      level.box->setEnabled(k.available);
      if (k.available) {
        level.hint(QString("当前 %1 / %2").arg(k.brightness).arg(k.max_brightness));
        slider->setRange(0, k.max_brightness);
        if (!ready) {
          slider->setValue(k.brightness);
          ready = true;
        }
      }
      rgb.box->setEnabled(k.supports_rgb_zones);
      rgb.hint(k.supports_rgb_zones ? "选择分区以更改颜色" : "未发现四区背光接口");
      if (!loaded && k.supports_rgb_zones) {
        for (int i = 0; i < 4; i++) {
          auto z = k.zones[i];
          paint(colors[i], QColor(z.r, z.g, z.b));
        }
        loaded = true;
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
    themeToggle = Card(v, "深色主题").add(new Toggle("深色主题"));
    themeToggle->setChecked(dark);
    connect(themeToggle, &Toggle::clicked, this, [this](bool on) {
      dark = on;
      applyTheme();
      if (!test) settings.setValue("dark", dark);
    });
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
    bool ok = pages->count() == 9 && profile->count() == 5 && !to_json(snapshot).empty() &&
              parse_automation_ini(serialize_automation_ini(load_automation_config())).has_value();
    for (int i = 0; i < pages->count(); i++) {
      nav->button(i)->click();
      ok &= pages->currentIndex() == i && heading->text() == nav->button(i)->text();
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
    QTimer::singleShot(100, this, [this, ok] {
      auto path = qEnvironmentVariable("LLT_SCREENSHOT");
      bool passed = ok && (path.isEmpty() || grab().save(path));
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
