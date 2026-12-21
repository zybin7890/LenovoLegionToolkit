#include "settings.hpp"
#include "widgets.hpp"
#include "power_settings.hpp"
#include <KGlobalAccel>
#include <QAction>
#include <QClipboard>
#include <QDialog>
#include <QDialogButtonBox>
#include <QDir>
#include <QFileDialog>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QKeySequenceEdit>
#include <QLineEdit>
#include <QMessageBox>
#include <QRegularExpression>
#include <QSaveFile>
#include <QStandardPaths>
#include <QVersionNumber>

void addSmartFn(QVBoxLayout*,QSettings&,bool);
bool smartFnSelfTest();
std::function<void(const llt::SystemSnapshot&)> addHwinfo(QVBoxLayout*,QSettings&,bool);
bool hwinfoSelfTest();
void addLogoEditor(ui::Card,bool);
namespace {
using namespace ui;

using Callback = std::function<void()>;
using Refresh = std::function<void(const llt::SystemSnapshot&)>;

void button(Card c, QString text, Callback callback) {
  auto* b = c.add(new QPushButton(text));
  QObject::connect(b, &QPushButton::clicked, b, std::move(callback));
}
Toggle* option(Card c, QSettings& config, QString key) {
  auto* t = c.add(new Toggle(c.title->text()));
  t->setChecked(config.value(key, false).toBool());
  QObject::connect(t, &QCheckBox::clicked, t, [&config, key](bool on) { config.setValue(key, on); });
  return t;
}
QComboBox* choice(Card c, QSettings& config, QString key, QStringList labels) {
  auto* combo = c.add(new QComboBox);
  combo->addItems(labels);
  combo->setMinimumWidth(176);
  combo->setCurrentIndex(qBound(0, config.value(key, 0).toInt(), combo->count() - 1));
  QObject::connect(combo, &QComboBox::currentIndexChanged, combo,
                   [&config, key](int index) { config.setValue(key, index); });
  return combo;
}
void command(Card c, QString program, QStringList args, std::function<void(QByteArray)> success) {
  auto* p = new QProcess(c.box);
  auto env = QProcessEnvironment::systemEnvironment();
  env.insert("LC_ALL", "C");
  p->setProcessEnvironment(env);
  auto* timer = new QTimer(p);
  timer->setSingleShot(true);
  QObject::connect(timer, &QTimer::timeout, p, &QProcess::kill);
  QObject::connect(p, &QProcess::errorOccurred, p, [=](QProcess::ProcessError e) {
    if (e == QProcess::FailedToStart) {
      c.hint(p->errorString());
      p->deleteLater();
    }
  });
  QObject::connect(p, &QProcess::finished, p, [=](int code, QProcess::ExitStatus status) {
    p->deleteLater();
    if (code || status != QProcess::NormalExit) {
      auto error = QString::fromUtf8(p->readAllStandardError()).trimmed();
      return c.hint(error.isEmpty() ? "命令未完成，请检查桌面服务和权限。" : error.left(200));
    }
    success(p->readAllStandardOutput());
  });
  timer->start(20000);
  p->start(program, args);
}
void shortcuts(QVBoxLayout* keys, QSettings& settings, bool isolated, Callback cycle, Callback show,
               Callback home) {
  Card exclude(keys, "排除刷新率", "输入 Fn+R 循环时跳过的刷新率，多个数值以逗号分隔。");
  exclude.icon(11);
  auto* edit = exclude.add(new QLineEdit(settings.value("excludedHz").toStringList().join(", ")));
  edit->setPlaceholderText("60, 120");
  edit->setMinimumWidth(210);
  edit->setMaximumWidth(210);
  QObject::connect(edit, &QLineEdit::editingFinished, edit, [=, &settings] {
    QStringList list;
    for (const auto& s : edit->text().split(QRegularExpression("[，,\\s]+"), Qt::SkipEmptyParts)) {
      if (s.toInt() <= 0 || s.toInt() > 2000) return exclude.hint("请输入 1 至 2000 之间的整数。");
      list << QString::number(s.toInt());
    }
    list.removeDuplicates();
    settings.setValue("excludedHz", list);
    exclude.hint(list.isEmpty() ? "循环全部刷新率。" : "已排除 " + list.join(", ") + " Hz");
  });
  Card smart(keys, "智能按键", "使用 KDE 全局快捷键绑定操作，需保持工具箱运行。");
  smart.icon(2);
  auto* dialog = new QDialog(smart.box->window());
  dialog->setWindowTitle("智能按键");
  dialog->setMinimumWidth(550);
  auto* list = new QVBoxLayout(dialog);
  auto bind = [=](QString name, QString id, Callback fn) {
    Card row(list, name);
    auto* key = row.add(new QKeySequenceEdit);
    key->setMaximumSequenceLength(1);
    key->setClearButtonEnabled(true);
    applyShortcutPlaceholder(key);
    QObject::connect(key, &QKeySequenceEdit::editingFinished, key, [key] { applyShortcutPlaceholder(key); });
    QObject::connect(key, &QKeySequenceEdit::keySequenceChanged, key, [key] { applyShortcutPlaceholder(key); });
    auto* a = new QAction(name, dialog);
    a->setObjectName("llt-smart-" + id);
    QObject::connect(a, &QAction::triggered, a, fn);
    if (isolated || !qEnvironmentVariableIsSet("KDE_FULL_SESSION")) {
      row.hint("需要 KDE 桌面会话");
      key->setEnabled(false);
      return;
    }
    auto* accel = KGlobalAccel::self();
    accel->setShortcut(a, {});
    key->setKeySequence(accel->shortcut(a).value(0));
    QObject::connect(key, &QKeySequenceEdit::editingFinished, a, [=] {
      auto seq = key->keySequence();
      if (seq.isEmpty() || accel->shortcut(a).contains(seq) || KGlobalAccel::isGlobalShortcutAvailable(seq))
        accel->setShortcut(a, seq.isEmpty() ? QList<QKeySequence>{} : QList<QKeySequence>{seq},
                           KGlobalAccel::NoAutoloading);
      key->setKeySequence(accel->shortcut(a).value(0));
      row.hint(seq != key->keySequence() ? "快捷键已被占用" : seq.isEmpty() ? "已解绑" : "已绑定");
    });
  };
  bind("打开工具箱", "show", show);
  bind("切换刷新率", "rate", [=] {
    show();
    home();
    cycle();
  });
  for (auto mode : QStringList{"quiet", "balanced", "performance"})
    bind(mode == "quiet"      ? "安静模式"
         : mode == "balanced" ? "均衡模式"
                              : "性能模式",
         mode, [=] {
           power_ui::run(smart, "/usr/bin/llt", {"mode", mode}, [smart, mode](bool ok) {
             if (ok) smart.hint("已切换至 " + mode);
           });
         });
  button(smart, "配置", [dialog] {
    dialog->show();
    dialog->raise();
  });
  Card discover(keys, "按键发现", "点击右侧输入框，按下组合键查看桌面收到的按键。");
  discover.icon(47);
  auto* capture = discover.add(new QKeySequenceEdit);
  capture->setMaximumSequenceLength(1);
  capture->setMinimumWidth(210);
  capture->setMaximumWidth(210);
  applyShortcutPlaceholder(capture);
  QObject::connect(capture, &QKeySequenceEdit::editingFinished, capture,
                   [capture] { applyShortcutPlaceholder(capture); });
  QObject::connect(capture, &QKeySequenceEdit::keySequenceChanged, capture, [=](QKeySequence seq) {
    applyShortcutPlaceholder(capture);
    discover.hint(seq.isEmpty() ? "未收到按键" : seq.toString(QKeySequence::PortableText));
  });
}

QString release(QByteArray bytes, bool prerelease) {
  auto versions = QJsonDocument::fromJson(bytes).array();
  for (auto item : versions) {
    auto r = item.toObject();
    if (r["draft"].toBool() || (!prerelease && r["prerelease"].toBool())) continue;
    for (auto asset : r["assets"].toArray()) {
      auto name = asset.toObject()["name"].toString();
      if (name.startsWith("lenovo-legion-toolkit_") && name.endsWith("_amd64.deb")) return name.section('_', 1, 1);
    }
  }
  return {};
}
void updateSettings(QVBoxLayout* v, QSettings& settings, bool test) {
  Card check(v, "检查更新", "当前版本 " LLT_VERSION);
  check.icon(6);
  auto* run = check.add(new QPushButton("检查"));
  run->setMinimumWidth(168);
  Card channel(v, "更新通道", "选择稳定版、测试版或开发版发布渠道。");
  channel.icon(4);
  auto* stable = choice(channel, settings, "updates/channel", {"稳定版", "测试版", "开发版"});
  channel.box->setVisible(true);
  Card method(v, "更新方式", "APT 使用本机软件包索引，GitHub 仅匹配 amd64 DEB。");
  method.icon(4);
  auto* source = choice(method, settings, "updates/source", {"APT", "GitHub"});
  Card freq(v, "检查频率", "自动检查只在工具箱运行时执行。");
  freq.icon(38);
  auto* period = choice(freq, settings, "updates/period", {"从不", "每次启动", "每天", "每周"});
  auto inspect = [=, &settings] {
    if (test) return;
    check.hint("正在检查…");
    settings.setValue("updates/last", QDateTime::currentSecsSinceEpoch());
    if (!source->currentIndex()) {
      command(check, "/usr/bin/apt-cache", {"policy", "lenovo-legion-toolkit"}, [check](QByteArray bytes) {
        auto m = QRegularExpression("Candidate: +([^\\s]+)").match(QString::fromUtf8(bytes));
        check.hint(m.hasMatch() ? "APT 候选版本  " + m.captured(1) + "    当前版本  " LLT_VERSION
                                : "本机索引中没有此软件包。");
      });
    } else {
      command(check, "/usr/bin/curl",
              {"-fsS", "--max-time", "15", "https://api.github.com/repos/zybin7890/LenovoLegionToolkit/releases"},
              [check, stable](QByteArray bytes) {
                auto ver = release(bytes, stable->currentIndex() >= 1);
                check.hint(ver.isEmpty() ? "所选通道尚未发布 amd64 DEB。"
                                         : "已发布版本  " + ver + "    当前版本  " LLT_VERSION);
              });
    }
  };
  QObject::connect(run, &QPushButton::clicked, run, inspect);
  auto* tick = new QTimer(run);
  auto due = [=, &settings](bool startup) {
    auto i = period->currentIndex();
    if (!i || (i == 1 && !startup)) return;
    if (i == 1 || QDateTime::currentSecsSinceEpoch() - settings.value("updates/last").toLongLong() >=
                      (i == 2 ? 86400 : 604800))
      inspect();
  };
  QObject::connect(tick, &QTimer::timeout, tick, [due] { due(false); });
  if (!test) {
    tick->start(3600000);
    QTimer::singleShot(1200, run, [due] { due(true); });
  }
}

void softwareControls(QVBoxLayout* v, bool isolated) {
  Card status(v, "联想软件",
              "Vantage、Legion Zone、Legion Space 和 Lenovo Utility 使用 Windows 服务，Debian 无需停用。");
  status.icon(34);
  status.callout("ⓘ 变更系统电源相关服务后，建议重新启动系统或确认无策略冲突。");
  for (auto unit : QStringList{"power-profiles-daemon", "tlp", "tuned", "legiond"}) {
    Card service(v, unit);
    service.icon(15);
    auto* action = service.add(new QPushButton("检查"));
    auto probe = [=] {
      command(service, "/usr/bin/systemctl", {"show", unit + ".service", "-p", "LoadState", "-p", "ActiveState"},
              [=](QByteArray data) {
                bool installed = data.contains("LoadState=loaded");
                bool active = data.contains("ActiveState=active");
                service.hint(!installed ? "未安装" : active ? "运行中" : "未运行");
                action->setEnabled(installed && !isolated);
                action->setText(active ? "停止" : "启动");
                action->setProperty("active", active);
              });
    };
    QObject::connect(action, &QPushButton::clicked, action, [=] {
      const QString op = action->property("active").toBool() ? "stop" : "start";
      if (QMessageBox::question(service.box, "软件控制",
                                action->text() + " " + unit + " 可能改变系统电源策略。继续吗？",
                                QMessageBox::Yes | QMessageBox::No, QMessageBox::No) != QMessageBox::Yes)
        return;
      command(service, "/usr/bin/systemctl", {op, unit + ".service"}, [probe](QByteArray) { probe(); });
    });
    action->setEnabled(false);
    if (isolated)
      service.hint("隔离环境中不控制服务");
    else
      probe();
  }
}
int currentBrightness(const QString& panel) {
  auto read = [&](QString key) {
    QFile f("/sys/class/backlight/" + panel + "/" + key);
    return f.open(QIODevice::ReadOnly) ? f.readAll().trimmed().toInt() : -1;
  };
  int max = read("max_brightness"), value = read("brightness");
  return max > 0 && value >= 0 && value <= max ? qRound(100. * value / max) : -1;
}
bool storeData(const QString& path, const QByteArray& data) {
  QSaveFile file(path);
  return file.open(QIODevice::WriteOnly) && file.setPermissions(QFile::ReadOwner | QFile::WriteOwner) &&
         file.write(data) == data.size() && file.commit();
}
}  // namespace

Refresh addPlatformSettings(QVBoxLayout* display, QVBoxLayout* keys, QVBoxLayout* software, QVBoxLayout* updates,
                            QVBoxLayout* integrations, QSettings& settings, bool test, Callback cycle,
                            Callback show, Callback home) {
  bool isolated =
      test || qEnvironmentVariableIsSet("LLT_SYSFS_ROOT") || qEnvironmentVariableIsSet("LLT_SOCKET_PATH");
  Card brightness(display, "同步屏幕亮度", "切换电源时恢复切换前的亮度。需保持工具箱运行。");
  brightness.icon(46);
  auto* sync = option(brightness, settings, "display/sync");
  const auto panel = QDir("/sys/class/backlight").entryList(QDir::Dirs | QDir::NoDotAndDotDot).value(0);
  if (isolated || panel.isEmpty() || !QFileInfo("/usr/bin/brightnessctl").isExecutable()) {
    sync->setEnabled(false);
    brightness.hint("需要内屏背光接口和 brightnessctl。");
  }
  Card boot(display, "启动徽标", "查看固件提供的启动图像。修改徽标需要受支持的固件接口。");
  boot.icon(19);
  boot.callout("ⓘ 此功能会修改 EFI 分区，请谨慎使用。", true);
  auto* preview = boot.add(new QPushButton("查看"));
  QString image = "/sys/firmware/acpi/bgrt/image";
  preview->setEnabled(QFileInfo(image).isReadable());
  QObject::connect(preview, &QPushButton::clicked, preview, [=] {
    QPixmap logo(image, "BMP");
    if (logo.isNull()) return boot.hint("无法读取 BGRT 图像");
    QMessageBox box(boot.box);
    box.setWindowTitle("启动徽标");
    box.setIconPixmap(logo.scaled(600, 400, Qt::KeepAspectRatio, Qt::SmoothTransformation));
    box.exec();
  });
  addLogoEditor(boot,isolated);
  addSmartFn(keys,settings,test);
  Card fn(keys, "Fn 锁定", "切换功能键的默认行为。");
  fn.icon(2);
  auto* lock = fn.add(new Toggle("Fn 锁定"));
  QObject::connect(lock, &QCheckBox::clicked, lock, [=](bool on) {
    lock->setEnabled(false);
    power_ui::run(fn, "/usr/bin/llt", {"set", "fn-lock", on ? "on" : "off"}, [=](bool ok) {
      if (!ok)
        lock->setChecked(!on);
      else
        fn.hint("已更新");
      lock->setEnabled(true);
    });
  });
  shortcuts(keys, settings, isolated, cycle, show, home);
  softwareControls(software, isolated);
  updateSettings(updates, settings, test);
  auto hwinfo=addHwinfo(integrations,settings,test);
  Card sensors(integrations, "共享传感器数据", "仅供当前用户读取。");
  sensors.icon(32);
  const auto runtime = QStandardPaths::writableLocation(QStandardPaths::RuntimeLocation);
  const auto path = runtime + "/legion-toolkit-sensors.json";
  auto* share = option(sensors, settings, "integrations/share");
  share->setEnabled(!runtime.isEmpty() && !test);
  QObject::connect(share, &QCheckBox::clicked, share, [=](bool on) {
    if (!on) {
      QFile::remove(path);
      sensors.hint("已停止共享");
    }
  });
  Card cli(integrations, "命令行接口", "通过本地命令行获取状态，设备写入仍受系统服务权限控制。");
  cli.icon(45);
  const auto tool = QStandardPaths::findExecutable("llt");
  button(cli, "复制命令", [=] {
    QApplication::clipboard()->setText("llt status --json");
    cli.hint("已复制 llt status --json");
  });
  Card cliPath(integrations, "命令行搜索路径", tool.isEmpty() ? "未在 PATH 中找到 llt（默认位于 /usr/bin/llt）" : tool);
  cliPath.icon(48);
  button(cliPath, "复制路径", [=] {
    const auto p = tool.isEmpty() ? QString("/usr/bin/llt") : tool;
    QApplication::clipboard()->setText(p);
    cliPath.hint("已复制 " + p);
  });
  return [=, ac = std::optional<bool>{}, last = -1](const llt::SystemSnapshot& snap) mutable {
    hwinfo(snap);
    lock->setEnabled(!isolated && snap.switches.fn_lock.has_value());
    lock->setChecked(snap.switches.fn_lock.value_or(false));
    if (!test && !runtime.isEmpty() && share->isChecked()) {
      auto data = QByteArray::fromStdString(llt::to_json(snap.thermals));
      sensors.hint(storeData(path, data) ? path : "无法写入运行目录");
    }
    if (!sync->isEnabled() || !sync->isChecked()) {
      ac.reset();
      last = -1;
      return;
    }
    if (!snap.battery.ac_online) return;
    if (ac && ac != snap.battery.ac_online && last > 0) {
      command(
          brightness, "/usr/bin/brightnessctl",
          {"--class=backlight", "--device=" + panel, "set", QString::number(last) + "%"},
          [brightness, value = last](QByteArray) { brightness.hint(QString("已请求恢复亮度至 %1%").arg(value)); });
    } else
      last = currentBrightness(panel);
    ac = snap.battery.ac_online;
  };
}

bool backupSelfTest();
bool platformSettingsTest() {
  const QByteArray data =
      R"([{"prerelease":true,"assets":[{"name":"lenovo-legion-toolkit_3.0-1_amd64.deb"}]},{"assets":[{"name":"windows.exe"},{"name":"lenovo-legion-toolkit_2.3-1_amd64.deb"}]}])";
  const QDate d(2026, 12, 18);
  auto night = [d](int h) { return power_ui::nightDate(QDateTime(d, QTime(h, 0)), QTime(22, 0), QTime(6, 0)); };
  return backupSelfTest() && smartFnSelfTest() && hwinfoSelfTest() && release(data, false) == "2.3-1" && release(data, true) == "3.0-1" && release("[]", false).isEmpty() &&
         night(22) == d && night(2) == d.addDays(-1) && !night(6).isValid();
}
