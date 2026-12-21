#pragma once

#include "llt/types.hpp"
#include "widgets.hpp"
#include <QDateTime>
#include <QFileInfo>
#include <QProcess>
#include <QSettings>
#include <QSysInfo>
#include <QTimeEdit>
#include <QTimer>
#include <algorithm>
#include <functional>

inline QString lltBatteryElapsed(const QSettings& settings) {
  const auto start = settings.value("power/unplugged").toLongLong();
  const auto elapsed = QDateTime::currentSecsSinceEpoch() - start;
  if (!start || elapsed < 0) return "—";
  return QString("%1 小时 %2 分钟").arg(elapsed / 3600).arg(elapsed / 60 % 60);
}

namespace power_ui {
// A midnight-crossing interval belongs to the calendar day on which it started.
inline QDate nightDate(const QDateTime& now, QTime start, QTime finish) {
  const auto t = now.time();
  if (start == finish) return {};
  if (start < finish) return t >= start && t < finish ? now.date() : QDate{};
  if (t < finish) return now.date().addDays(-1);
  return t >= start ? now.date() : QDate{};
}

inline void run(ui::Card card, QString program, QStringList args, std::function<void(bool)> completed) {
  auto* process = new QProcess(card.box);
  auto* timeout = new QTimer(process);
  timeout->setSingleShot(true);
  QObject::connect(timeout, &QTimer::timeout, process, &QProcess::kill);
  auto done = [process, card, completed](bool ok) {
    if (!ok) {
      auto error = QString::fromUtf8(process->readAllStandardError()).trimmed();
      card.hint("操作失败 · " + (error.isEmpty() ? process->errorString() : error.left(160)));
    }
    process->deleteLater();
    completed(ok);
  };
  QObject::connect(process, &QProcess::errorOccurred, process, [done](QProcess::ProcessError e) {
    if (e == QProcess::FailedToStart) done(false);
  });
  QObject::connect(process, &QProcess::finished, process, [done](int code, QProcess::ExitStatus status) {
    done(status == QProcess::NormalExit && !code);
  });
  timeout->start(10000);
  process->start(program, args);
}
}  // namespace power_ui

inline std::function<void(const llt::SystemSnapshot&)> addPowerSettings(
    QVBoxLayout* home, QVBoxLayout* power, QSettings& settings, bool test) {
  using namespace ui;
  using llt::PowerMode;
  const bool isolated = test || qEnvironmentVariableIsSet("LLT_SYSFS_ROOT") ||
                        qEnvironmentVariableIsSet("LLT_SOCKET_PATH");
  auto toggle = [&settings](Card c, QString key) {
    auto* t = c.add(new Toggle(c.title->text()));
    t->setChecked(settings.value(key, false).toBool());
    QObject::connect(t, &QCheckBox::clicked, t, [&settings, key](bool on) { settings.setValue(key, on); });
    return t;
  };

  Card night(home, "隔夜充电");
  night.icon(27);
  auto* enabled = toggle(night, "power/night");
  Card restore(power, "启动时恢复性能模式", "启动工具箱时恢复上次使用的受支持模式。");
  restore.icon(3);
  auto* remember = toggle(restore, "power/restore");
  Card fnqCustom(power, "使用 Fn+Q 切换到自定义模式", "允许通过 Fn+Q 在性能模式循环中包含自定义模式。");
  fnqCustom.icon(3);
  toggle(fnqCustom, "power/fnqCustom");
  Card mapping(power, "电源模式映射", "性能模式变化时同步系统电源配置。");
  mapping.icon(17);
  auto* sync = mapping.add(new QComboBox);
  sync->setMinimumWidth(168);
  sync->addItems({"禁用", "系统电源配置"});
  sync->setCurrentIndex(settings.value("power/map").toBool() ? 1 : 0);
  if (!QFileInfo("/usr/bin/powerprofilesctl").isExecutable()) {
    sync->setEnabled(false);
    mapping.hint("未安装 powerprofilesctl");
  }
  QObject::connect(sync, &QComboBox::activated, sync, [&settings](int index) {
    settings.setValue("power/map", index == 1);
  });
  Card plans(power, "系统电源管理", "配置交流供电和使用电池时的电源策略。");
  plans.icon(17);
  auto* open = plans.add(new QPushButton("打开设置"));
  open->setMinimumWidth(112);
  open->setEnabled(QFileInfo("/usr/bin/kcmshell6").isExecutable() && !test);
  QObject::connect(open, &QPushButton::clicked, open, [plans] {
    if (!QProcess::startDetached("/usr/bin/kcmshell6", {"kcm_powerdevil"}))
      plans.hint("无法启动 KDE 电源管理");
  });
  Card timing(power, "隔夜充电时段", "需在主页启用并保持工具箱运行。起始时间进入养护模式，结束时恢复正常充电。");
  timing.icon(27);
  auto editor = [&settings, timing](QString key, QTime fallback) {
    auto* t = timing.add(new QTimeEdit(settings.value(key, fallback).toTime()));
    t->setDisplayFormat("HH:mm");
    QObject::connect(t, &QTimeEdit::timeChanged, t, [&settings, key](QTime value) { settings.setValue(key, value); });
    return t;
  };
  auto* start = editor("power/start", QTime(22, 0));
  timing.add(label("至"));
  auto* finish = editor("power/end", QTime(6, 0));
  Card counter(power, "系统重启后重置电池计时");
  counter.icon(1);
  auto* reset = toggle(counter, "power/resetCounter");
  const auto boot = QSysInfo::bootUniqueId();
  if (!test && !boot.isEmpty() && settings.value("power/boot").toByteArray() != boot) {
    if (reset->isChecked()) settings.remove("power/unplugged");
    settings.setValue("power/boot", boot);
  }

  return [=, &settings, first = true, previous = PowerMode::Unknown, pending = false,
          failed = false, mapped = false](const llt::SystemSnapshot& snap) mutable {
    const auto& b = snap.battery;
    if (!test) {
      if (b.ac_online.value_or(false) || !b.present) settings.remove("power/unplugged");
      else if (b.ac_online == false || b.status == "Discharging") {
        if (!settings.contains("power/unplugged"))
          settings.setValue("power/unplugged", QDateTime::currentSecsSinceEpoch());
      }
    }
    counter.hint("使用电池时长  " + lltBatteryElapsed(settings));
    const auto mode = snap.power_mode;
    remember->setEnabled(!snap.available_power_modes.empty());
    if (!isolated && mode != PowerMode::Unknown) {
      bool restoring = false;
      if (first && remember->isChecked()) {
        const auto saved = settings.value("power/lastMode").toString();
        auto target = llt::parse_power_mode(saved.toStdString());
        if (target && *target != mode && std::ranges::any_of(snap.available_power_modes, [target](const auto& m) {
              return llt::parse_power_mode(m) == target;
            })) {
          restoring = true;
          power_ui::run(restore, "/usr/bin/llt", {"mode", saved}, [restore](bool ok) {
            if (ok) restore.hint("已恢复性能模式");
          });
        }
      }
      first = false;
      if (!restoring && mode != previous)
        settings.setValue("power/lastMode", QString::fromStdString(std::string(llt::to_string(mode))));
      const bool requested = sync->isEnabled() && sync->currentIndex() == 1;
      if (!restoring && requested && (!mapped || previous != mode)) {
        QString profile = mode == PowerMode::Quiet ? "power-saver" :
                          mode == PowerMode::Performance || mode == PowerMode::Extreme ? "performance" : "balanced";
        power_ui::run(mapping, "/usr/bin/powerprofilesctl", {"set", profile}, [mapping, profile](bool ok) {
          if (ok) mapping.hint("已同步至 " + profile);
        });
      }
      mapped = requested && !restoring;
      previous = mode;
    }
    if (pending) return;
    const auto day = power_ui::nightDate(QDateTime::currentDateTime(), start->time(), finish->time());
    const bool owned = settings.value("power/nightOwned").toBool();
    const bool supported = b.present && b.conservation_mode.has_value();
    enabled->setEnabled(supported || enabled->isChecked());
    if (!supported) return night.hint("未检测到电池养护接口");
    if (isolated) return night.hint("模拟环境，未控制充电。");
    if (failed) {
      if (!enabled->isChecked()) failed = false;
      return;
    }
    bool on = enabled->isChecked() && day.isValid();
    if (owned && !*b.conservation_mode) {
      // An external change takes precedence over this interval.
      settings.remove("power/nightOwned");
      return night.hint("已手动退出养护模式");
    }
    if (!owned) {
      if (!enabled->isChecked()) return night.hint("夜间开启养护模式，早晨恢复正常充电。");
      if (start->time() == finish->time()) return night.hint("请在电源设置中选择不同的起止时间。");
      if (!on) return night.hint("等待夜间时段 · " + start->text() + " – " + finish->text());
      if (*b.conservation_mode) return night.hint("保留已有的养护模式。");
      if (b.rapid_charge.value_or(false)) return night.hint("请先关闭快速充电。");
      if (b.charge_end_threshold && *b.charge_end_threshold != 100)
        return night.hint("保留已有的充电阈值。");
      if (settings.value("power/nightDate").toDate() == day) return night.hint("本时段已结束。");
    } else if (on) return night.hint("正在养护，将于 " + finish->text() + " 恢复正常充电。");
    pending = true;
    enabled->setEnabled(false);
    power_ui::run(night, "/usr/bin/llt", {"battery", "conservation", on ? "on" : "off"},
                  [&settings, &pending, &failed, on, day, enabled](bool ok) {
      pending = false;
      failed = !ok;
      enabled->setEnabled(true);
      if (!ok) return;
      settings.setValue("power/nightOwned", on);
      if (on) settings.setValue("power/nightDate", day);
      settings.sync();
    });
  };
}
