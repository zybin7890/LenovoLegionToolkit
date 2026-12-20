#include "widgets.hpp"
#include "llt/types.hpp"
#include <QDateTime>
#include <QDialog>
#include <QDir>
#include <QFile>
#include <QFileDialog>
#include <QMessageBox>
#include <QPlainTextEdit>
#include <QProcess>
#include <QRegularExpression>
#include <QSaveFile>
#include <QScreen>
#include <QSettings>
#include <QShortcut>
#include <QStandardPaths>
#include <QSystemTrayIcon>
#include <QTemporaryFile>
#include <QTimer>
#include <functional>
#include <optional>
#include <unistd.h>

namespace {
using namespace ui;
using Snapshot = llt::SystemSnapshot;

std::optional<QList<QStringList>> parseCommands(QString input, bool readOnly) {
  QList<QStringList> result;
  for (auto line : input.split('\n')) {
    line = line.trimmed();
    if (line.isEmpty() || line.startsWith('#')) continue;
    auto args = line.split(QRegularExpression("\\s+"), Qt::SkipEmptyParts);
    if (args.front() == "llt") args.removeFirst();
    if (args.isEmpty() ||
        !QStringList{"status", "fans", "power", "mode", "gpu", "battery", "kbd", "set"}.contains(args.front()))
      return {};
    if (readOnly && (args.front() == "set" || args.size() > 2 || (args.size() == 2 && args.last() != "--json")))
      return {};
    result.append(args);
  }
  if (result.isEmpty() || result.size() > 100) return {};
  return result;
}

class Console final : public QDialog {
  QPlainTextEdit *input = new QPlainTextEdit, *output = new QPlainTextEdit;
  QComboBox* language = new QComboBox;
  QPushButton *run = new QPushButton("执行"), *stop = new QPushButton("停止");
  QLabel* status = label("就绪", "sub");
  QProcess process;
  QTimer timeout;
  QList<QStringList> pending;
  QTemporaryFile script{QDir::tempPath() + "/llt-XXXXXX.csx"};
  bool isolated;
  QString csi = QStandardPaths::findExecutable("csi");
  void done(QString text) {
    timeout.stop();
    pending.clear();
    status->setText(text);
    run->setEnabled(true);
    stop->setEnabled(false);
    language->setEnabled(true);
    if (script.isOpen()) script.remove();
  }
  void next() {
    if (pending.isEmpty()) return done("执行完成");
    auto args = pending.takeFirst();
    output->appendPlainText("› llt " + args.join(" "));
    process.start("/usr/bin/llt", args);
    process.closeWriteChannel();
  }
  void execute() {
    if (!run->isEnabled()) return;
    auto code = input->toPlainText();
    if (code.trimmed().isEmpty()) return;
    if (language->currentIndex()) {
      if (isolated || csi.isEmpty() || geteuid() == 0) return done("需要普通用户及 Roslyn csi。");
      if (code.contains("#r") || code.contains("#load")) return done("不允许引用或加载外部脚本");
      if (QMessageBox::warning(this, "执行 C# 脚本",
                               "脚本以当前用户身份运行，可访问个人文件。只运行自己信任的代码。继续吗？",
                               QMessageBox::Yes | QMessageBox::No, QMessageBox::No) != QMessageBox::Yes)
        return;
      auto data = QString("void Print(object value) => System.Console.WriteLine(value);\n" + code).toUtf8();
      if (!script.open() || script.write(data) != data.size() || !script.flush()) return done("无法准备脚本");
    } else {
      auto commands = parseCommands(code, isolated);
      if (!commands) return done("命令无效，隔离环境仅允许查询。");
      if (!parseCommands(code, true) &&
          QMessageBox::question(this, "执行命令", "脚本可能修改设备状态。继续吗？",
                                QMessageBox::Yes | QMessageBox::No, QMessageBox::No) != QMessageBox::Yes)
        return;
      pending = *commands;
    }
    status->setText("运行中");
    run->setEnabled(false);
    stop->setEnabled(true);
    language->setEnabled(false);
    timeout.start(30000);
    if (language->currentIndex()) {
      process.start(csi, {"/nologo", script.fileName()});
      process.closeWriteChannel();
    } else
      next();
  }

 public:
  explicit Console(QWidget* parent, bool sandbox) : QDialog(parent), isolated(sandbox) {
    setWindowTitle("脚本控制台");
    resize(760, 560);
    auto* layout = new QVBoxLayout(this);
    language->addItems({"Legion Toolkit CLI", "C# · Roslyn csi"});
    layout->addWidget(language);
    input->setPlainText("llt status --json");
    input->setTabChangesFocus(false);
    output->setReadOnly(true);
    output->setMaximumBlockCount(1500);
    for (auto* editor : {input, output}) {
      editor->setStyleSheet("font-family:monospace;font-size:14px;padding:6px");
      layout->addWidget(editor);
    }
    auto* buttons = new QHBoxLayout;
    layout->addLayout(buttons);
    buttons->addWidget(status, 1);
    auto* reset = new QPushButton("重置");
    auto* clear = new QPushButton("清空输出");
    for (auto* b : {reset, clear, stop, run}) buttons->addWidget(b);
    stop->setEnabled(false);
    connect(clear, &QPushButton::clicked, output, &QPlainTextEdit::clear);
    connect(reset, &QPushButton::clicked, this, [this] {
      if (run->isEnabled()) {
        input->clear();
        output->clear();
        done("已重置");
      }
    });
    connect(language, &QComboBox::currentIndexChanged, this, [this](int i) {
      status->setText(
          i ? (isolated || csi.isEmpty() || !geteuid() ? "需普通用户和 Roslyn csi" : "每次使用独立的 C# 会话")
            : "每行一条 llt 命令");
    });
    connect(run, &QPushButton::clicked, this, &Console::execute);
    new QShortcut(QKeySequence("Ctrl+Return"), this, [this] { execute(); });
    connect(stop, &QPushButton::clicked, &process, &QProcess::kill);
    timeout.setSingleShot(true);
    connect(&timeout, &QTimer::timeout, &process, &QProcess::kill);
    process.setProcessChannelMode(QProcess::MergedChannels);
    connect(&process, &QProcess::readyReadStandardOutput, this, [this] {
      output->appendPlainText(QString::fromUtf8(process.readAllStandardOutput()).trimmed().left(65536));
    });
    connect(&process, &QProcess::errorOccurred, this, [this](auto e) {
      if (e == QProcess::FailedToStart) done(process.errorString());
    });
    connect(&process, &QProcess::finished, this, [this](int rc, QProcess::ExitStatus reason) {
      if (rc || reason != QProcess::NormalExit) return done("执行中断或失败");
      QTimer::singleShot(0, this, [this] { next(); });
    });
  }
  void reject() override {
    pending.clear();
    if (process.state() != QProcess::NotRunning) process.kill();
    QDialog::reject();
  }
};

QStringList readings(const Snapshot& s) {
  QStringList lines;
  for (auto& t : s.thermals.temps) lines << QString("%1   %2 °C").arg(str(t.label)).arg(t.celsius, 0, 'f', 1);
  for (auto& f : s.thermals.fans) lines << QString("%1   %2 RPM").arg(str(f.label)).arg(f.rpm);
  if (s.battery.present && s.battery.capacity_pct >= 0) lines << QString("电池   %1%").arg(s.battery.capacity_pct);
  return lines;
}

void resetSettings(Card card, QSettings& settings) {
  if (settings.value("power/nightOwned").toBool()) return card.hint("请先关闭隔夜充电并等待工具箱恢复充电状态。");
  if (QMessageBox::question(card.box, "重置设置",
                            "将备份并清空本地偏好、自动化规则和宏，然后退出。系统服务和 KDE 快捷键不变。继续吗？",
                            QMessageBox::Yes | QMessageBox::No, QMessageBox::No) != QMessageBox::Yes)
    return;
  settings.sync();
  QString path = settings.fileName();
  QString backup = path + QDateTime::currentDateTime().toString(".yyyyMMdd-HHmmss") + ".bak";
  QFile original(path);
  QSaveFile copy(backup);
  if (!original.open(QIODevice::ReadOnly) || !copy.open(QIODevice::WriteOnly) ||
      !copy.setPermissions(QFile::ReadOwner | QFile::WriteOwner) ||
      copy.write(original.readAll()) != original.size() || !copy.commit())
    return card.hint("备份失败，未清空设置。");
  QMessageBox::information(card.box, "已备份", backup);
  QObject::connect(qApp, &QCoreApplication::aboutToQuit, qApp, [&settings] {
    settings.clear();
    settings.sync();
  });
  QCoreApplication::quit();
}
}  // namespace

std::function<void(const Snapshot&)> addDesktopTools(QVBoxLayout* layout, QSettings& settings,
                                                     QSystemTrayIcon* tray, bool test) {
  const bool isolated =
      test || qEnvironmentVariableIsSet("LLT_SYSFS_ROOT") || qEnvironmentVariableIsSet("LLT_SOCKET_PATH");
  Card alerts(layout, "通知", "电源连接、性能模式和电池状态变化时显示桌面通知。");
  auto* notify = alerts.add(new Toggle("通知"));
  notify->setChecked(settings.value("desktop/notifications", false).toBool());
  auto* preview = alerts.add(new QPushButton("测试"));
  QObject::connect(preview, &QPushButton::clicked, preview, [=] {
    if (!QSystemTrayIcon::supportsMessages() || !QSystemTrayIcon::isSystemTrayAvailable())
      return alerts.hint("当前会话没有可用的通知服务。");
    tray->showMessage("Lenovo Legion Toolkit", "通知测试");
  });
  Card overlay(layout, "屏幕显示", "在屏幕上叠加温度、风扇和电池读数，鼠标可以穿透。");
  auto* osd = overlay.add(new Toggle("屏幕显示"));
  auto* corner = overlay.add(new QComboBox);
  corner->addItems({"左上角", "右上角", "左下角", "右下角"});
  corner->setCurrentIndex(qBound(0, settings.value("desktop/corner", 1).toInt(), 3));
  QObject::connect(corner, &QComboBox::currentIndexChanged, corner,
                   [&settings](int n) { settings.setValue("desktop/corner", n); });
  auto* panel = label("");
  panel->setParent(tray->parent() ? qobject_cast<QWidget*>(tray->parent()) : layout->parentWidget(),
                   Qt::ToolTip | Qt::FramelessWindowHint | Qt::WindowStaysOnTopHint |
                       Qt::WindowTransparentForInput | Qt::WindowDoesNotAcceptFocus);
  panel->setStyleSheet("background:rgba(22,22,25,220);color:white;padding:12px;font-size:16px;");
  panel->setAttribute(Qt::WA_ShowWithoutActivating);
  osd->setChecked(settings.value("desktop/osd").toBool());
  Card log(layout, "启用日志", "仅记录模式和电源状态变化。");
  auto* trace = log.add(new Toggle("启用日志"));
  trace->setChecked(settings.value("desktop/log").toBool());
  QString dir = QStandardPaths::writableLocation(QStandardPaths::AppLocalDataLocation);
  auto filename = dir + "/events.log";
  auto* showLog = log.add(new QPushButton("查看日志"));
  QObject::connect(showLog, &QPushButton::clicked, showLog, [=] {
    QFile f(filename);
    if (!f.open(QIODevice::ReadOnly)) return log.hint("暂无日志。");
    QDialog dlg(log.box);
    dlg.setWindowTitle("日志");
    auto* v = new QVBoxLayout(&dlg);
    auto* text = new QPlainTextEdit;
    text->setReadOnly(true);
    text->setPlainText(QString::fromUtf8(f.readAll()));
    v->addWidget(text);
    dlg.resize(660, 420);
    dlg.exec();
  });
  for (auto [widget, key] :
       std::initializer_list<std::pair<Toggle*, QString>>{{notify, "notifications"}, {osd, "osd"}, {trace, "log"}})
    QObject::connect(widget, &QCheckBox::clicked, widget,
                     [&settings, key](bool on) { settings.setValue("desktop/" + key, on); });
  QObject::connect(osd, &QCheckBox::clicked, osd, [panel](bool on) {
    if (!on) panel->hide();
  });
  Card console(layout, "脚本控制台", "运行工具箱命令，Ctrl+Enter 执行。");
  auto* open = console.add(new QPushButton("打开"));
  QObject::connect(open, &QPushButton::clicked, open, [=] {
    Console dlg(open, isolated);
    dlg.exec();
  });
  Card reset(layout, "重置设置", "先备份设置文件，再还原本地偏好。");
  auto* clear = reset.add(new QPushButton("重置"));
  clear->setEnabled(!test);
  QObject::connect(clear, &QPushButton::clicked, clear, [=, &settings] { resetSettings(reset, settings); });
  return [=, previous = QString{}](const Snapshot& s) mutable {
    if (test) return;
    if (osd->isChecked()) {
      auto lines = readings(s);
      panel->setText(lines.isEmpty() ? "未检测到传感器" : lines.mid(0, 14).join("\n"));
      panel->adjustSize();
      auto area = overlay.box->screen()->availableGeometry().adjusted(16, 16, -16, -16);
      int i = corner->currentIndex();
      panel->move(i % 2 ? area.right() - panel->width() : area.x(),
                  i >= 2 ? area.bottom() - panel->height() : area.y());
      panel->show();
    }
    QString state =
        str(std::string(llt::to_string(s.power_mode))) + "  ·  " +
        (s.battery.ac_online ? s.battery.ac_online.value() ? "已接通电源" : "使用电池" : str(s.battery.status));
    if (previous == state) return;
    if (!previous.isEmpty() && notify->isChecked()) tray->showMessage("Lenovo Legion Toolkit", state);
    previous = state;
    if (trace->isChecked() && QDir().mkpath(dir)) {
      QFile file(filename);
      if (file.open(QIODevice::WriteOnly | (file.size() > 1048576 ? QIODevice::Truncate : QIODevice::Append)))
        file.write((QDateTime::currentDateTime().toString(Qt::ISODate) + "  " + state + "\n").toUtf8());
    }
  };
}
bool desktopToolsTest() {
  Snapshot s;
  s.thermals.temps.push_back({"coretemp", "CPU", 42.5});
  auto list = parseCommands("llt status --json\n# test\nfans", true);
  return list && list->size() == 2 && !parseCommands("mode quiet", true) && !parseCommands("sh -c x", false) &&
         readings(s).join("").contains("42.5");
}
