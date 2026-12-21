#include "widgets.hpp"
#include "llt/ipc.hpp"
#include "llt/types.hpp"

#include <QColor>
#include <QDateTime>
#include <QDialog>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileDialog>
#include <QHBoxLayout>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLabel>
#include <QListWidget>
#include <QMessageBox>
#include <QPlainTextEdit>
#include <QProcess>
#include <QPushButton>
#include <QRegularExpression>
#include <QSaveFile>
#include <QScreen>
#include <QSettings>
#include <QShortcut>
#include <QSplitter>
#include <QStandardPaths>
#include <QSyntaxHighlighter>
#include <QSystemTrayIcon>
#include <QTemporaryFile>
#include <QTextCharFormat>
#include <QTimer>
#include <QUuid>
#include <QVBoxLayout>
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

// Mirrors official LLT ScriptWindow OutputColorizingTransformer
class OutputHighlighter final : public QSyntaxHighlighter {
 public:
  explicit OutputHighlighter(QTextDocument* doc) : QSyntaxHighlighter(doc) {
    headerFmt_.setForeground(QColor("#58a6ff"));
    headerFmt_.setFontWeight(QFont::Bold);
    valueFmt_.setForeground(QColor("#79c0ff"));
    errorFmt_.setForeground(QColor("#ff7b72"));
    errorFmt_.setFontWeight(QFont::Bold);
    elapsedFmt_.setForeground(QColor("#7ee787"));
    hintFmt_.setForeground(QColor("#8b949e"));
  }

 protected:
  void highlightBlock(const QString& text) override {
    if (text.startsWith("› ")) {
      setFormat(0, text.size(), headerFmt_);
    } else if (text.startsWith("✗ ")) {
      setFormat(0, text.size(), errorFmt_);
    } else if (text.startsWith("⇒ ")) {
      setFormat(0, text.size(), valueFmt_);
    } else if (text.startsWith("⏱ ")) {
      setFormat(0, text.size(), elapsedFmt_);
    } else if (text.startsWith("# ") || text.startsWith("// ")) {
      setFormat(0, text.size(), hintFmt_);
    }
  }

 private:
  QTextCharFormat headerFmt_;
  QTextCharFormat valueFmt_;
  QTextCharFormat errorFmt_;
  QTextCharFormat elapsedFmt_;
  QTextCharFormat hintFmt_;
};

class Console final : public QDialog {
  enum Mode { ModeSession = 0, ModeCli = 1, ModeShell = 2, ModeRoslyn = 3 };
  enum StatusColor { StatusDefault = 0, StatusSuccess = 1, StatusError = 2 };

  QPlainTextEdit *input = new QPlainTextEdit, *output = new QPlainTextEdit;
  QListWidget* varsList = new QListWidget;
  QComboBox* language = new QComboBox;
  QPushButton *run = new QPushButton("执行"), *stop = new QPushButton("停止");
  QLabel* status = label("就绪", "sub");
  QLabel* backendBadge = label("", "sub");
  QProcess process;
  QTimer timeout;
  QList<QStringList> pending;
  QTemporaryFile script{QDir::tempPath() + "/llt-XXXXXX.csx"};
  bool isolated;
  QString csi = QStandardPaths::findExecutable("csi");
  QString sessionId;
  llt::IpcClient ipc;
  llt::ScriptSession localSession;
  llt::SysfsBackend localSysfs;
  bool useDaemonSession = false;

  void setStatus(const QString& text, StatusColor color = StatusDefault) {
    status->setText(text);
    if (color == StatusSuccess) {
      status->setStyleSheet("color:#7ee787;font-weight:600;");
    } else if (color == StatusError) {
      status->setStyleSheet("color:#ff7b72;font-weight:600;");
    } else {
      status->setStyleSheet("");
    }
  }

  void updateVarsPanel(const QString& varsJson) {
    varsList->clear();
    const auto doc = QJsonDocument::fromJson(varsJson.toUtf8());
    if (!doc.isObject()) return;
    const auto obj = doc.object();
    if (obj.isEmpty()) {
      varsList->addItem("(无变量绑定)");
      return;
    }
    for (auto it = obj.begin(); it != obj.end(); ++it) {
      varsList->addItem(QString("%1 = %2").arg(it.key(), it.value().toVariant().toString()));
    }
  }

  void done(const QString& text, StatusColor color = StatusDefault) {
    timeout.stop();
    pending.clear();
    setStatus(text, color);
    run->setEnabled(true);
    stop->setEnabled(false);
    language->setEnabled(true);
    if (script.isOpen()) script.remove();
  }

  void next() {
    if (pending.isEmpty()) return done("执行完成", StatusSuccess);
    auto args = pending.takeFirst();
    output->appendPlainText("› llt " + args.join(" "));
    process.start("/usr/bin/llt", args);
    process.closeWriteChannel();
  }

  void executeStatefulSession(const QString& code) {
    QElapsedTimer timer;
    timer.start();
    const auto firstLine = code.section('\n', 0, 0).trimmed();
    output->appendPlainText(QString("› %1%2").arg(firstLine, code.contains('\n') ? " ..." : ""));

    useDaemonSession = !isolated && ipc.is_daemon_reachable();
    backendBadge->setText(useDaemonSession ? "后端: 守护进程会话" : "后端: 本地会话");

    if (useDaemonSession) {
      const auto encoded = llt::base64url_encode(code.toStdString());
      const auto resp = ipc.send_raw(
          "SCRIPT_EVAL " + sessionId.toStdString() + " " + encoded);
      const qint64 elapsedMs = timer.elapsed();
      if (!resp) {
        output->appendPlainText("✗ " + QString::fromStdString(resp.error()));
        output->appendPlainText(QString("⏱ %1 ms").arg(elapsedMs));
        setStatus("守护进程连接失败", StatusError);
        return;
      }
      const auto doc = QJsonDocument::fromJson(QByteArray::fromStdString(*resp));
      if (!doc.isObject()) {
        output->appendPlainText("✗ 无效的守护进程响应");
        output->appendPlainText(QString("⏱ %1 ms").arg(elapsedMs));
        setStatus("响应解析失败", StatusError);
        return;
      }
      const auto obj = doc.object();
      const QString out = obj.value("output").toString();
      const QString val = obj.value("value").toString();
      const QString varsJson = QString::fromUtf8(
          QJsonDocument(obj.value("vars").toObject()).toJson(QJsonDocument::Compact));
      updateVarsPanel(varsJson);
      if (!out.isEmpty()) output->appendPlainText(out);
      if (!obj.value("ok").toBool()) {
        const int line = obj.value("line").toInt();
        const QString err = obj.value("error").toString();
        output->appendPlainText(line > 0 ? QString("✗ [第 %1 行] %2").arg(line).arg(err)
                                         : QString("✗ %1").arg(err));
        output->appendPlainText(QString("⏱ %1 ms").arg(elapsedMs));
        setStatus(QString("执行错误 (%1 ms)").arg(elapsedMs), StatusError);
        return;
      }
      if (!val.isEmpty() && val != out) {
        output->appendPlainText("⇒ " + val);
      }
      output->appendPlainText(QString("⏱ %1 ms").arg(elapsedMs));
      setStatus(QString("执行完成 (%1 ms)").arg(elapsedMs), StatusSuccess);
      return;
    }

    // In-process fallback (isolated tests or when daemon isn't running)
    const auto res = llt::evaluate_script(localSession, code.toStdString(), localSysfs, !isolated);
    const qint64 elapsedMs = timer.elapsed();
    updateVarsPanel(QString::fromStdString(res.vars_json));
    if (!res.output.empty()) {
      output->appendPlainText(QString::fromStdString(res.output));
    }
    if (!res.ok) {
      output->appendPlainText(res.error_line > 0
                                  ? QString("✗ [第 %1 行] %2")
                                        .arg(res.error_line)
                                        .arg(QString::fromStdString(res.error))
                                  : QString("✗ %1").arg(QString::fromStdString(res.error)));
      output->appendPlainText(QString("⏱ %1 ms").arg(elapsedMs));
      setStatus(QString("执行错误 (%1 ms)").arg(elapsedMs), StatusError);
      return;
    }
    if (!res.value.empty() && res.value != res.output) {
      output->appendPlainText("⇒ " + QString::fromStdString(res.value));
    }
    output->appendPlainText(QString("⏱ %1 ms").arg(elapsedMs));
    setStatus(QString("执行完成 (%1 ms)").arg(elapsedMs), StatusSuccess);
  }

  void execute() {
    if (!run->isEnabled()) return;
    QString code = input->textCursor().hasSelection()
                       ? input->textCursor().selectedText().replace(QChar::ParagraphSeparator, '\n')
                       : input->toPlainText();
    if (code.trimmed().isEmpty()) return;

    const int mode = language->currentIndex();
    if (mode == ModeSession) {
      executeStatefulSession(code);
      return;
    }
    if (mode == ModeRoslyn) {
      if (isolated || csi.isEmpty() || geteuid() == 0) {
        return done("需要普通用户及 Roslyn csi。", StatusError);
      }
      if (code.contains("#r") || code.contains("#load")) {
        return done("不允许引用或加载外部脚本", StatusError);
      }
      if (QMessageBox::warning(this, "执行 C# 脚本",
                               "脚本以当前用户身份运行，可访问个人文件。只运行自己信任的代码。继续吗？",
                               QMessageBox::Yes | QMessageBox::No, QMessageBox::No) != QMessageBox::Yes)
        return;
      auto data = QString("void Print(object value) => System.Console.WriteLine(value);\n" + code).toUtf8();
      if (!script.open() || script.write(data) != data.size() || !script.flush()) {
        return done("无法准备脚本", StatusError);
      }
    } else if (mode == ModeShell) {
      if (isolated || geteuid() == 0) {
        return done("隔离环境或 root 下禁止直接执行 Shell。", StatusError);
      }
      if (QMessageBox::warning(this, "执行 Shell 命令",
                               "将在当前用户 Shell 中执行输入命令。请确认内容安全。继续吗？",
                               QMessageBox::Yes | QMessageBox::No, QMessageBox::No) != QMessageBox::Yes)
        return;
      output->appendPlainText("› sh: " + code.section('\n', 0, 0).trimmed());
    } else {
      auto commands = parseCommands(code, isolated);
      if (!commands) return done("命令无效，隔离环境仅允许查询。", StatusError);
      if (!parseCommands(code, true) &&
          QMessageBox::question(this, "执行命令", "脚本可能修改设备状态。继续吗？",
                                QMessageBox::Yes | QMessageBox::No, QMessageBox::No) != QMessageBox::Yes)
        return;
      pending = *commands;
    }

    setStatus("运行中…");
    run->setEnabled(false);
    stop->setEnabled(true);
    language->setEnabled(false);
    timeout.start(30000);
    if (mode == ModeRoslyn) {
      process.start(csi, {"/nologo", script.fileName()});
      process.closeWriteChannel();
    } else if (mode == ModeShell) {
      process.start("/bin/sh", {"-c", code});
      process.closeWriteChannel();
    } else {
      next();
    }
  }

  void resetSession() {
    if (!run->isEnabled()) return;
    if (useDaemonSession && !isolated) {
      (void)ipc.send_raw("SCRIPT_RESET " + sessionId.toStdString());
    }
    localSession.reset();
    updateVarsPanel("{}");
    setStatus("会话变量已重置");
  }

 public:
  explicit Console(QWidget* parent, bool sandbox)
      : QDialog(parent),
        isolated(sandbox),
        sessionId("gui-" + QUuid::createUuid().toString(QUuid::Id128).left(12)),
        useDaemonSession(!sandbox && ipc.is_daemon_reachable()) {
    setWindowTitle("脚本控制台");
    resize(860, 620);
    auto* layout = new QVBoxLayout(this);

    auto* topRow = new QHBoxLayout;
    language->addItems({"LLT 交互会话（有状态 · C# 表达式 / CLI）",
                        "Legion Toolkit CLI（批处理）",
                        "Shell 命令（当前用户）",
                        "C# · Roslyn csi"});
    topRow->addWidget(language, 1);
    backendBadge->setText(useDaemonSession ? "后端: 守护进程会话" : "后端: 本地会话");
    topRow->addWidget(backendBadge);
    layout->addLayout(topRow);

    // Quick-insert convenience expressions matching LLT objects
    auto* snippets = new QHBoxLayout;
    snippets->setSpacing(6);
    snippets->addWidget(label("快捷对象:", "sub"));
    const QList<QPair<QString, QString>> quickList{
        {"PowerMode", "var mode = PowerMode.Get();\nPrint($\"当前模式: {mode}\");"},
        {"Battery", "var pct = Battery.Capacity();\nPrint($\"电量: {pct}% / 充电中: {Battery.Status()}\");"},
        {"RGB", "Print($\"背光: {RGB.Brightness()}/{RGB.MaxBrightness()} · 区域: {RGB.Zones()}\");"},
        {"Fan", "Print($\"最高温度: {Fan.MaxTemp()}°C · {Fan.Rpms()}\");"},
        {"Display", "Print(Display.Info());"},
        {"GPU", "Print($\"GPU: {GPU.Mode()} · 阻止进程: {GPU.Blockers()}\");"},
        {"Automation", "Print(Automation.Status());"},
        {"Help", "help"},
    };
    for (const auto& [name, expr] : quickList) {
      auto* btn = new QPushButton(name);
      btn->setMaximumHeight(26);
      connect(btn, &QPushButton::clicked, this, [this, expr] {
        language->setCurrentIndex(ModeSession);
        input->setPlainText(expr);
        input->setFocus();
      });
      snippets->addWidget(btn);
    }
    snippets->addStretch(1);
    layout->addLayout(snippets);

    input->setPlainText(
        "// 有状态交互会话：变量在多次执行间保留，支持选中部分运行 (Ctrl+Enter)\n"
        "var mode = PowerMode.Get();\n"
        "var pct = Battery.Capacity();\n"
        "Print($\"模式: {mode} · 电量: {pct}% · 温度: {Fan.MaxTemp()}°C\");");
    input->setTabChangesFocus(false);
    output->setReadOnly(true);
    output->setMaximumBlockCount(2000);
    new OutputHighlighter(output->document());

    input->setStyleSheet("font-family:monospace;font-size:13px;padding:8px");
    output->setStyleSheet("font-family:monospace;font-size:13px;padding:8px;background:#0d1117;color:#e6edf3;");
    varsList->setMaximumWidth(210);
    varsList->setStyleSheet("font-family:monospace;font-size:12px;");
    updateVarsPanel("{}");

    auto* splitter = new QSplitter(Qt::Horizontal);
    auto* editorSplit = new QSplitter(Qt::Vertical);
    editorSplit->addWidget(input);
    editorSplit->addWidget(output);
    editorSplit->setSizes({210, 290});
    splitter->addWidget(editorSplit);

    auto* varsBox = new QWidget;
    auto* varsLayout = new QVBoxLayout(varsBox);
    varsLayout->setContentsMargins(4, 0, 0, 0);
    varsLayout->addWidget(label("会话变量", "sub"));
    varsLayout->addWidget(varsList, 1);
    splitter->addWidget(varsBox);
    splitter->setSizes({640, 190});
    layout->addWidget(splitter, 1);

    auto* buttons = new QHBoxLayout;
    layout->addLayout(buttons);
    buttons->addWidget(status, 1);
    auto* reset = new QPushButton("重置会话");
    auto* clear = new QPushButton("清空输出");
    auto* saveOut = new QPushButton("导出输出");
    for (auto* b : {reset, clear, saveOut, stop, run}) buttons->addWidget(b);
    stop->setEnabled(false);

    connect(clear, &QPushButton::clicked, output, &QPlainTextEdit::clear);
    connect(saveOut, &QPushButton::clicked, this, [this] {
      const QString file = QFileDialog::getSaveFileName(this, "导出输出", "llt-console.log", "Text (*.log *.txt)");
      if (file.isEmpty()) return;
      QSaveFile out(file);
      if (out.open(QIODevice::WriteOnly)) {
        out.write(output->toPlainText().toUtf8());
        if (out.commit()) setStatus("已导出 " + file, StatusSuccess);
        else setStatus("导出失败", StatusError);
      } else {
        setStatus("无法写入文件", StatusError);
      }
    });
    connect(reset, &QPushButton::clicked, this, &Console::resetSession);
    connect(language, &QComboBox::currentIndexChanged, this, [this](int i) {
      if (i == ModeSession) {
        setStatus(useDaemonSession ? "守护进程有状态会话，Ctrl+Enter 执行" : "本地有状态会话，Ctrl+Enter 执行");
      } else if (i == ModeCli) {
        setStatus("每行一条 llt 命令");
      } else if (i == ModeShell) {
        setStatus(isolated || !geteuid() ? "隔离环境或 root 下不可用" : "当前用户 Shell，执行前会弹窗确认");
      } else {
        setStatus(isolated || csi.isEmpty() || !geteuid() ? "需普通用户和 Roslyn csi" : "独立的 Roslyn C# 会话");
      }
    });
    connect(run, &QPushButton::clicked, this, &Console::execute);
    new QShortcut(QKeySequence("Ctrl+Return"), this, [this] { execute(); });
    new QShortcut(QKeySequence("Ctrl+Enter"), this, [this] { execute(); });
    connect(stop, &QPushButton::clicked, &process, &QProcess::kill);
    timeout.setSingleShot(true);
    connect(&timeout, &QTimer::timeout, &process, &QProcess::kill);
    process.setProcessChannelMode(QProcess::MergedChannels);
    connect(&process, &QProcess::readyReadStandardOutput, this, [this] {
      output->appendPlainText(QString::fromUtf8(process.readAllStandardOutput()).trimmed().left(65536));
    });
    connect(&process, &QProcess::errorOccurred, this, [this](auto e) {
      if (e == QProcess::FailedToStart) done(process.errorString(), StatusError);
    });
    connect(&process, &QProcess::finished, this, [this](int rc, QProcess::ExitStatus reason) {
      if (rc || reason != QProcess::NormalExit) return done("✗ 执行中断或失败", StatusError);
      if (language->currentIndex() == ModeCli) {
        QTimer::singleShot(0, this, [this] { next(); });
      } else {
        done("执行完成", StatusSuccess);
      }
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
  Card overlay(layout, "屏幕显示", "在屏幕上叠加温度、风扇和电池读数，鼠标可以穿透。");
  overlay.icon(11);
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
  log.icon(44);
  auto* trace = log.add(new Toggle("启用日志"));
  trace->setObjectName("lltLogToggle");
  trace->setChecked(settings.value("desktop/log").toBool());
  QString dir = QStandardPaths::writableLocation(QStandardPaths::AppLocalDataLocation);
  auto filename = dir + "/events.log";
  auto* showLog = log.add(new QPushButton("查看日志"));
  showLog->setObjectName("lltViewLogButton");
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
       std::initializer_list<std::pair<Toggle*, QString>>{{osd, "osd"}, {trace, "log"}})
    QObject::connect(widget, &QCheckBox::clicked, widget,
                     [&settings, key](bool on) { settings.setValue("desktop/" + key, on); });
  QObject::connect(osd, &QCheckBox::clicked, osd, [panel](bool on) {
    if (!on) panel->hide();
  });
  Card console(layout, "脚本控制台", "有状态多行会话，支持 LLT 对象表达式、CLI 和 Shell 命令，Ctrl+Enter 执行。");
  console.icon(45);
  auto* open = console.add(new QPushButton("打开"));
  QObject::connect(open, &QPushButton::clicked, open, [=] {
    Console dlg(open, isolated);
    dlg.exec();
  });
  Card reset(layout, "重置设置", "先备份设置文件，再还原本地偏好。");
  reset.icon(4);
  auto* clear = reset.add(new QPushButton("重置"));
  clear->setEnabled(!test);
  QObject::connect(clear, &QPushButton::clicked, clear, [=, &settings] { resetSettings(reset, settings); });
  return [=, &settings, previousMode = QString{}, previousPower = QString{}, previousState = QString{}](const Snapshot& s) mutable {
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
    const QString modeText = str(std::string(llt::to_string(s.power_mode)));
    const QString powerText =
        s.battery.ac_online ? (s.battery.ac_online.value() ? "已接通电源" : "使用电池") : str(s.battery.status);
    const QString state = modeText + "  ·  " + powerText;
    if (previousState == state) return;
    const bool modeChanged = !previousMode.isEmpty() && previousMode != modeText;
    const bool powerChanged = !previousPower.isEmpty() && previousPower != powerText;
    const bool notifyAll = settings.value("desktop/notifications", false).toBool();
    const bool notifyMode = settings.value("notifications/powerMode", true).toBool();
    const bool notifyBattery = settings.value("notifications/battery", true).toBool();
    if (!previousState.isEmpty() && notifyAll &&
        ((modeChanged && notifyMode) || (powerChanged && notifyBattery))) {
      tray->showMessage("Lenovo Legion Toolkit", state);
    }
    previousMode = modeText;
    previousPower = powerText;
    previousState = state;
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
  if (!(list && list->size() == 2 && !parseCommands("mode quiet", true) &&
        !parseCommands("sh -c x", false) && readings(s).join("").contains("42.5"))) {
    return false;
  }
  llt::ScriptSession sess;
  llt::SysfsBackend sysfs;
  auto r1 = llt::evaluate_script(sess, "var x = 21;\nvar y = x * 2;\nPrint($\"ans={y}\");", sysfs, false);
  auto r2 = llt::evaluate_script(sess, "y + 8", sysfs, false);
  auto r3 = llt::evaluate_script(sess, "unknown_var", sysfs, false);
  auto r4 = llt::evaluate_script(sess, "PowerMode.Set(\"quiet\")", sysfs, false);
  return r1.ok && r1.output == "ans=42" && r2.ok && r2.value == "50" &&
         !r3.ok && r3.error_line == 1 && !r4.ok &&
         r4.error.find("permission denied") != std::string::npos;
}
