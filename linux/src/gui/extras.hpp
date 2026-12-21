#pragma once
#include "widgets.hpp"
#include "llt/ipc.hpp"
#include <KGlobalAccel>
#include <QAction>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QKeySequenceEdit>
#include <QProcess>
#include <QStandardPaths>
#include <QSystemTrayIcon>
#include <QMessageBox>
#include <QButtonGroup>
#include <QGridLayout>
#include <QComboBox>
#include <QSignalBlocker>
#include <utility>
#include <QDBusConnection>
#include <QDBusMessage>
#include <QDBusPendingCallWatcher>
#include <QDBusPendingReply>
#include <QDialog>
#include <QDialogButtonBox>
#include <QElapsedTimer>
#include <QHeaderView>
#include <QKeyEvent>
#include <QMouseEvent>
#include <QWheelEvent>
#include <functional>
#include <format>
#include <QLineEdit>
#include <QSet>
#include <QSettings>
#include <QSpinBox>
#include <QTableWidget>
#include <QTimer>
#include <QUuid>

namespace macro_ui {
enum Kind { Keyboard, Button, Wheel, Motion };
inline const QStringList sources{"仅键盘", "键盘和鼠标", "键盘、鼠标及移动"};
struct Step {
  int code, delay;
  bool down;
  QString name;
  int kind = Keyboard, x = 0, y = 0;
  int token() const { return kind == Button ? -code : code; }
};

inline QList<Step> parse(const QVariantList& rows) {
  QList<Step> steps;
  QSet<int> held;
  for (const auto& row : rows) {
    const auto m = row.toMap();
    Step s{m["key"].toInt(), m["delay"].toInt(), m["down"].toBool(), m["name"].toString(),
           m["kind"].toInt(), m["x"].toInt(), m["y"].toInt()};
    if (s.delay < 0 || s.delay > 60000 || s.kind < Keyboard || s.kind > Motion) return {};
    if (s.kind == Keyboard || s.kind == Button) {
      if (s.code <= 0 || s.code > 767 || (s.kind == Button && (s.code < 272 || s.code > 276)) ||
          held.contains(s.token()) == s.down) return {};
      if (s.down) held.insert(s.token());
      else held.remove(s.token());
    } else if ((!s.x && !s.y) || s.x < -65535 || s.x > 65535 || s.y < -65535 || s.y > 65535)
      return {};
    steps.append(s);
  }
  return held.isEmpty() ? steps : QList<Step>{};
}

struct DaemonMacroStatus {
  bool daemon_ok{false};
  bool evdev_ok{false};
  bool uinput_ok{false};
  bool recording{false};
  bool playing{false};
  int evdev_devices{0};
  QString evdev_error;
  QString uinput_error;
};

inline DaemonMacroStatus queryDaemonStatus() {
  DaemonMacroStatus st;
  if (QCoreApplication::arguments().contains("--self-test")) {
    st.evdev_error = "自检模式";
    st.uinput_error = "自检模式";
    return st;
  }
  const llt::IpcClient ipc;
  const auto resp = ipc.send_raw("MACRO_STATUS");
  if (!resp) {
    const QString err = QString::fromStdString(resp.error());
    st.evdev_error = "守护进程不可用: " + err;
    st.uinput_error = "守护进程不可用: " + err;
    return st;
  }
  const auto doc = QJsonDocument::fromJson(QByteArray::fromStdString(*resp));
  if (!doc.isObject()) {
    st.evdev_error = "守护进程响应无效";
    st.uinput_error = "守护进程响应无效";
    return st;
  }
  const auto obj = doc.object();
  st.daemon_ok = obj.value("ok").toBool();
  st.evdev_ok = obj.value("evdev_available").toBool();
  st.uinput_ok = obj.value("uinput_available").toBool();
  st.recording = obj.value("recording").toBool();
  st.playing = obj.value("playing").toBool();
  st.evdev_devices = obj.value("evdev_devices").toInt();
  st.evdev_error = obj.value("evdev_error").toString();
  st.uinput_error = obj.value("uinput_error").toString();
  return st;
}

inline std::vector<llt::MacroEvent> toIpcEvents(const QList<Step>& steps) {
  std::vector<llt::MacroEvent> out;
  out.reserve(static_cast<std::size_t>(steps.size()));
  for (const auto& s : steps) {
    llt::MacroEvent e;
    e.kind = static_cast<llt::MacroStepKind>(s.kind);
    e.code = s.code;
    e.down = s.down;
    e.x = s.x;
    e.y = s.y;
    e.delay_ms = s.delay;
    out.push_back(e);
  }
  return out;
}

inline QVariantMap daemonEventToMap(const QJsonObject& obj) {
  const int kind = obj.value("kind").toInt();
  const int key = obj.value("key").toInt();
  const bool down = obj.value("down").toBool();
  const int x = obj.value("x").toInt();
  const int y = obj.value("y").toInt();
  const int delay = obj.value("delay").toInt();
  QString name;
  if (kind == Wheel) {
    name = x ? QString("水平滚轮 %1").arg(x) : QString("垂直滚轮 %1").arg(y);
  } else if (kind == Motion) {
    name = QString("Δ %1, %2").arg(x).arg(y);
  } else if (kind == Button) {
    const QStringList labels{"鼠标左键", "鼠标右键", "鼠标中键", "后退键", "前进键"};
    const int idx = key - 272;
    name = (idx >= 0 && idx < labels.size()) ? labels.at(idx) : QString("鼠标键 [%1]").arg(key);
  } else {
    name = QString("KEY [%1]").arg(key);
  }
  return QVariantMap{{"kind", kind}, {"key", key}, {"down", down}, {"name", name},
                     {"x", x}, {"y", y}, {"delay", delay}};
}

class Editor final : public QDialog {
  QTableWidget *table = new QTableWidget(0, 3);
  QPushButton *record = new QPushButton("开始录制");
  QCheckBox *globalCapture = new QCheckBox("全局录制 (守护进程 evdev，Wayland/X11)");
  QLabel *globalStatus = ui::label("", "sub");
  QTimer daemonPoll;
  bool daemonRecording = false;
  DaemonMacroStatus backendStatus;
  QElapsedTimer clock;
  QLabel *info = ui::label("仅在此窗口录制按键，按 Esc 停止。双击延迟可修改。请勿录入密码。", "sub");

  QLabel *surface = ui::label("在此区域点击、滚动或移动鼠标，按 Esc 停止录制");
  QPoint last, scroll;
  bool tracking = false;
  int delay() {
    const int elapsed = clock.isValid() ? int(qMin<qint64>(clock.elapsed(), 60000)) : 0;
    clock.start();
    return elapsed;
  }
  bool pointer(QEvent *event) {
    if (event->type() == QEvent::Leave) tracking = false;
    if (event->type() == QEvent::Wheel) {
      scroll += static_cast<QWheelEvent*>(event)->angleDelta();
      const int dx = scroll.x()/120, dy = scroll.y()/120;
      scroll -= QPoint(dx*120,dy*120);
      if (dx) append({{"kind", int(Wheel)}, {"name", QString("水平滚轮 %1").arg(dx)},
                      {"x", dx}, {"delay", delay()}});
      if (dy) append({{"kind", int(Wheel)}, {"name", QString("垂直滚轮 %1").arg(dy)},
                      {"y", -dy}, {"delay", delay()}});
      return true;
    }
    if (event->type() == QEvent::MouseMove && source->currentIndex() == 2) {
      const auto pos = static_cast<QMouseEvent*>(event)->position().toPoint();
      const QPoint d = pos - last;
      last = pos;
      if (tracking && !d.isNull())
        append({{"kind", int(Motion)}, {"name", QString("Δ %1, %2").arg(d.x()).arg(d.y())},
                {"x", d.x()}, {"y", d.y()}, {"delay", delay()}});
      tracking = true;
      return true;
    }
    if (event->type() != QEvent::MouseButtonPress && event->type() != QEvent::MouseButtonRelease &&
        event->type() != QEvent::MouseButtonDblClick) return false;
    const auto button = static_cast<QMouseEvent*>(event)->button();
    const QList<Qt::MouseButton> keys{Qt::LeftButton, Qt::RightButton, Qt::MiddleButton,
                                       Qt::BackButton, Qt::ForwardButton};
    const QStringList labels{"鼠标左键","鼠标右键","鼠标中键","后退键","前进键"};
    int i = keys.indexOf(button);
    if (i >= 0) append({{"kind", int(Button)}, {"key", 272+i}, {"name", labels.at(i)},
                        {"down", event->type()!=QEvent::MouseButtonRelease}, {"delay", delay()}});
    return true;
  }
  void append(QVariantMap entry) {
    int i = table->rowCount();
    table->insertRow(i);
    auto *key = new QTableWidgetItem(entry["name"].toString());
    key->setData(Qt::UserRole, entry);
    auto *direction = new QTableWidgetItem(entry["kind"].toInt()==Wheel ? "滚动" : entry["kind"].toInt()==Motion ? "移动" : entry["down"].toBool() ? "按下" : "释放");
    for (auto *cell : {key, direction}) cell->setFlags(cell->flags() & ~Qt::ItemIsEditable);
    table->setItem(i, 0, key);
    table->setItem(i, 1, direction);
    table->setItem(i, 2, new QTableWidgetItem(QString::number(entry["delay"].toInt())));
    table->scrollToBottom();
  }

  void loadDaemonEvents(const QJsonArray& arr) {
    table->setRowCount(0);
    for (const auto& v : arr) {
      if (v.isObject()) append(daemonEventToMap(v.toObject()));
    }
  }

  void stopDaemonCapture() {
    daemonPoll.stop();
    if (!daemonRecording) return;
    daemonRecording = false;
    const llt::IpcClient ipc;
    if (const auto resp = ipc.send_raw("MACRO_RECORD_STOP"); resp.has_value()) {
      const auto obj = QJsonDocument::fromJson(QByteArray::fromStdString(*resp)).object();
      if (obj.value("ok").toBool()) {
        loadDaemonEvents(obj.value("events").toArray());
        info->setText(QString("全局录制已停止，共捕获 %1 个事件。").arg(obj.value("count").toInt()));
        return;
      }
    }
    info->setText("全局录制已停止。");
  }

  bool eventFilter(QObject *obj, QEvent *event) override {
    if (!record->isChecked()) return QDialog::eventFilter(obj, event);
    if (daemonRecording) {
      if (event->type() == QEvent::KeyPress && static_cast<QKeyEvent*>(event)->key() == Qt::Key_Escape) {
        record->setChecked(false);
        return true;
      }
      return false;
    }
    if (obj == surface) return source->currentIndex() > 0 && pointer(event);
    if (event->type() == QEvent::FocusOut) record->setChecked(false);
    if (event->type() == QEvent::ShortcutOverride) {
      event->accept();
      return true;
    }
    if (event->type() != QEvent::KeyPress && event->type() != QEvent::KeyRelease) return false;
    auto *e = static_cast<QKeyEvent*>(event);
    if (e->key() == Qt::Key_Escape) {
      record->setChecked(false);
      return true;
    }
    if (e->isAutoRepeat() || e->nativeScanCode() <= 8) return true;
    // Qt's XKB scan codes are offset by eight relative to Linux input codes.
    int code = int(e->nativeScanCode()) - 8;
    QString text = QKeySequence(e->key()).toString(QKeySequence::NativeText);
    append({{"key", code}, {"name", QString("%1 [%2]").arg(text).arg(code)},
            {"down", event->type() == QEvent::KeyPress},
            {"delay", clock.isValid() ? int(qMin<qint64>(clock.elapsed(), 60000)) : 0}});
    clock.start();
    return true;
  }

 public:
  QComboBox *source = new QComboBox;
  QLineEdit *name = new QLineEdit;
  QSpinBox *repeat = new QSpinBox;
  QCheckBox *ignore = new QCheckBox("忽略延迟");
  QVariantList rows;

  Editor(QWidget *parent, const QString& path) : QDialog(parent) {
    setWindowTitle("编辑宏");
    resize(550, 470);
    auto *layout = new QVBoxLayout(this);
    QSettings settings;
    settings.beginGroup(path);
    name->setPlaceholderText("宏名称");
    name->setText(settings.value("title", "自定义宏").toString());
    layout->addWidget(name);
    layout->addWidget(info);
    source->addItems(sources);
    source->setCurrentIndex(settings.value("source",0).toInt());
    layout->addWidget(source);
    backendStatus = queryDaemonStatus();
    globalCapture->setEnabled(backendStatus.evdev_ok);
    globalCapture->setChecked(backendStatus.evdev_ok);
    globalStatus->setWordWrap(true);
    globalStatus->setText(
        backendStatus.evdev_ok
            ? QString("守护进程 evdev 就绪（%1 个输入设备），可跨窗口全局录制。").arg(backendStatus.evdev_devices)
            : QString("全局录制不可用（%1），将回退为窗口内录制。").arg(backendStatus.evdev_error));
    layout->addWidget(globalCapture);
    layout->addWidget(globalStatus);
    daemonPoll.setInterval(150);
    connect(&daemonPoll, &QTimer::timeout, this, [this] {
      if (!daemonRecording) return;
      const llt::IpcClient ipc;
      const auto resp = ipc.send_raw("MACRO_RECORD_POLL");
      if (!resp) {
        stopDaemonCapture();
        QSignalBlocker b(record);
        record->setChecked(false);
        record->setText("开始录制");
        source->setEnabled(true);
        globalCapture->setEnabled(backendStatus.evdev_ok);
        return;
      }
      const auto obj = QJsonDocument::fromJson(QByteArray::fromStdString(*resp)).object();
      if (obj.value("ok").toBool()) {
        loadDaemonEvents(obj.value("events").toArray());
        if (!obj.value("recording").toBool() && !obj.value("aborted_reason").toString().isEmpty()) {
          daemonPoll.stop();
          daemonRecording = false;
          QSignalBlocker b(record);
          record->setChecked(false);
          record->setText("开始录制");
          source->setEnabled(true);
          globalCapture->setEnabled(backendStatus.evdev_ok);
          info->setText("录制已自动停止：" + obj.value("aborted_reason").toString());
        }
      }
    });
    surface->setObjectName("macroSurface");
    surface->installEventFilter(this);
    surface->setAlignment(Qt::AlignCenter);
    surface->setFrameShape(QFrame::Box);
    surface->setMinimumHeight(126);
    surface->setMouseTracking(true);
    surface->hide();
    layout->addWidget(surface);
    table->setHorizontalHeaderLabels({"按键", "动作", "延迟 (ms)"});
    table->horizontalHeader()->setSectionResizeMode(QHeaderView::Stretch);
    table->setSelectionBehavior(QAbstractItemView::SelectRows);
    table->setSelectionMode(QAbstractItemView::SingleSelection);
    for (const auto& row : settings.value("steps").toList()) append(row.toMap());
    layout->addWidget(table);
    auto *tools = new QHBoxLayout;
    layout->addLayout(tools);
    record->setCheckable(true);
    record->setObjectName("recordMacro");
    record->installEventFilter(this);
    tools->addWidget(record);
    connect(record, &QPushButton::toggled, this, [this](bool on) {
      record->setText(on ? "停止录制" : "开始录制");
      tracking = false;
      scroll = {};
      source->setEnabled(!on);
      globalCapture->setEnabled(!on && backendStatus.evdev_ok);
      clock.invalidate();
      if (on && globalCapture->isChecked() && backendStatus.evdev_ok) {
        surface->setVisible(false);
        const char* src = source->currentIndex() == 0 ? "kbd" : "all";
        const llt::IpcClient ipc;
        const auto resp = ipc.send_raw(std::string("MACRO_RECORD_START ") + src);
        if (!resp || resp->find("\"ok\":true") == std::string::npos) {
          info->setText("启动全局录制失败，已回退为窗口内录制。");
          surface->setVisible(source->currentIndex() > 0);
          record->setFocus();
          return;
        }
        daemonRecording = true;
        info->setText("正在全局录制（Wayland/X11 均可切换窗口操作），点击停止录制或按 Esc 结束。");
        daemonPoll.start();
        return;
      }
      if (!on && daemonRecording) {
        stopDaemonCapture();
        return;
      }
      surface->setVisible(on && source->currentIndex()>0);
      if (on) record->setFocus();
    });
    auto *remove = new QPushButton("删除行");
    auto *clear = new QPushButton("清空");
    tools->addWidget(remove);
    tools->addWidget(clear);
    connect(remove, &QPushButton::clicked, this, [this] { table->removeRow(table->currentRow()); });
    connect(clear, &QPushButton::clicked, this, [this] { table->setRowCount(0); });
    repeat->setRange(1, qBound(10, settings.value("repeat").toInt(), 100));
    repeat->setPrefix("重复 ");
    repeat->setSuffix(" 次");
    repeat->setValue(settings.value("repeat", 1).toInt());
    ignore->setChecked(settings.value("ignore").toBool());
    tools->addWidget(repeat);
    tools->addWidget(ignore);
    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Save | QDialogButtonBox::Cancel);
    layout->addWidget(buttons);
    connect(buttons, &QDialogButtonBox::rejected, this, [this] {
      stopDaemonCapture();
      reject();
    });
    connect(buttons, &QDialogButtonBox::accepted, this, [this] {
      if (daemonRecording) {
        stopDaemonCapture();
        QSignalBlocker b(record);
        record->setChecked(false);
      }
      rows.clear();
      for (int i = 0; i < table->rowCount(); ++i) {
        auto row = table->item(i, 0)->data(Qt::UserRole).toMap();
        bool valid;
        int delay = table->item(i, 2)->text().toInt(&valid);
        row["delay"] = valid ? delay : -1;
        rows << row;
      }
      if (name->text().trimmed().isEmpty() || parse(rows).isEmpty()) {
        info->setText("请填写名称，保证按下与释放配对，延迟范围 0–60000 毫秒。");
        return;
      }
      accept();
    });
  }
  void reject() override {
    stopDaemonCapture();
    QDialog::reject();
  }
};

class Player final : public QObject {
  Q_OBJECT
  const QString service = "org.freedesktop.portal.Desktop";
  const QString iface = "org.freedesktop.portal.RemoteDesktop";
  QDBusConnection bus = QDBusConnection::sessionBus();
  QString session, request;
  QList<Step> steps;
  QSet<int> held;
  int repeat, position = 0;
  bool ignoreDelay = false;
  bool interruptOnOtherKey = false;
  bool usingDaemonUinput = false;
  uint devices = 0;
  ui::Card card;
  QTimer timer;
  QTimer daemonPoll;
  enum Stage { Create, Select, Start, Playing } stage = Create;
  bool ended = false;

  QDBusMessage call(const QString& method, const QVariantList& args) {
    auto msg = QDBusMessage::createMethodCall(service, "/org/freedesktop/portal/desktop", iface, method);
    msg.setArguments(args);
    return msg;
  }
  QVariant handle() const { return QVariant::fromValue(QDBusObjectPath(session)); }

  void ask(Stage next, QString method, QVariantList args, QVariantMap options = {}) {
    stage = next;
    auto token = "llt_" + QUuid::createUuid().toString(QUuid::Id128);
    options["handle_token"] = token;
    args << options;
    request = "/org/freedesktop/portal/desktop/request/" + bus.baseService().mid(1).replace('.', '_') + "/" + token;
    if (!bus.connect(service, request, "org.freedesktop.portal.Request", "Response", this,
                     SLOT(response(uint,QVariantMap)))) {
      finish("无法连接桌面授权服务");
      return;
    }
    timer.start(120000);
    auto *watcher = new QDBusPendingCallWatcher(bus.asyncCall(call(method, args)), this);
    connect(watcher, &QDBusPendingCallWatcher::finished, this, [this, watcher, next] {
      QDBusPendingReply<QDBusObjectPath> reply = *watcher;
      watcher->deleteLater();
      if (!ended && stage == next && reply.isError()) finish(reply.error().message());
    });
  }
  QDBusMessage eventMessage(const Step& s) {
    if (s.kind == Motion)
      return call("NotifyPointerMotion", {handle(), QVariantMap{}, double(s.x), double(s.y)});
    if (s.kind == Wheel)
      return call("NotifyPointerAxisDiscrete", {handle(), QVariantMap{}, uint(s.x != 0), s.x ? s.x : s.y});
    return call(s.kind == Button ? "NotifyPointerButton" : "NotifyKeyboardKeycode",
                {handle(), QVariantMap{}, s.code, uint(s.down)});
  }
  void play() {
    const auto s = steps.at(position);
    if (s.down && s.kind<=Button) held.insert(s.token());
    auto *watcher = new QDBusPendingCallWatcher(bus.asyncCall(eventMessage(s)), this);
    connect(watcher, &QDBusPendingCallWatcher::finished, this, [this, watcher, s] {
      QDBusPendingReply<> reply = *watcher;
      watcher->deleteLater();
      if (ended) return;
      if (reply.isError()) return finish(reply.error().message());
      if (!s.down && s.kind<=Button) held.remove(s.token());
      if (++position == steps.size()) {
        position = 0;
        if (!--repeat) return finish("播放完成");
      }
      timer.start(steps[position].delay);
    });
  }
 private Q_SLOTS:
  void response(uint rc, const QVariantMap& result) {
    if (ended || stage == Playing) return;
    timer.stop();
    bus.disconnect(service, request, "org.freedesktop.portal.Request", "Response", this,
                   SLOT(response(uint,QVariantMap)));
    request.clear();
    if (rc) return finish("未获得所需的输入控制授权");
    if (stage == Create) {
      session = result.value("session_handle").toString();
      if (!session.startsWith("/org/freedesktop/portal/desktop/session/")) {
        session.clear();
        return finish("无效的桌面会话");
      }
      ask(Select, "SelectDevices", {handle()}, {{"types", devices}});
    } else if (stage == Select) {
      ask(Start, "Start", {handle(), QString()});
    } else if ((result.value("devices").toUInt() & devices) == devices) {
      stage = Playing;
      card.hint("2 秒后向当前焦点窗口回放，请切换到目标窗口");
      timer.start(2000 + steps.first().delay);
    } else finish("桌面未授权所需的输入控制");
  }
 public:
  Player(ui::Card c, const QString& path) : QObject(c.box), card(c) {
    QSettings settings;
    settings.beginGroup(path);
    steps = parse(settings.value("steps").toList());
    for (const auto& s : std::as_const(steps)) devices |= s.kind == Keyboard ? 1u : 2u;
    repeat = qBound(1, settings.value("repeat").toInt(), 100);
    ignoreDelay = settings.value("ignore").toBool();
    interruptOnOtherKey = settings.value("interrupt").toBool();
    if (ignoreDelay) for (auto& s : steps) s.delay = 0;
    timer.setSingleShot(true);
    connect(&timer, &QTimer::timeout, this, [this] {
      if (stage == Playing) play();
      else finish("授权超时");
    });
    daemonPoll.setInterval(200);
    connect(&daemonPoll, &QTimer::timeout, this, [this] {
      if (ended || !usingDaemonUinput) return;
      const auto st = queryDaemonStatus();
      if (!st.daemon_ok) return finish("守护进程已断开");
      if (!st.playing) finish("播放完成（守护进程 uinput）");
    });
    connect(qApp, &QCoreApplication::aboutToQuit, this, [this] { finish("已停止"); });
  }
  void begin() {
    if (steps.isEmpty()) return finish("宏数据无效");
    const auto st = queryDaemonStatus();
    if (st.uinput_ok) {
      const auto encoded = llt::base64url_encode(llt::encode_macro_events(toIpcEvents(steps)));
      const auto cmd = std::format("MACRO_PLAY {} {} {} {}",
                                   repeat, ignoreDelay ? 1 : 0,
                                   interruptOnOtherKey ? 1 : 0, encoded);
      const llt::IpcClient ipc;
      const auto resp = ipc.send_raw(cmd);
      if (resp && resp->find("\"ok\":true") != std::string::npos) {
        usingDaemonUinput = true;
        stage = Playing;
        card.hint(interruptOnOtherKey ? "正在通过守护进程 uinput 回放（按其他键可中断）…"
                                      : "正在通过守护进程 uinput 全局回放…");
        daemonPoll.start();
        return;
      }
      card.hint("守护进程 uinput 启动失败，回退至桌面授权回放。");
    } else if (!st.uinput_error.isEmpty()) {
      card.hint(QString("uinput 不可用（%1），回退至桌面授权窗口…").arg(st.uinput_error));
    } else {
      card.hint("请在桌面授权窗口中确认所需的输入控制");
    }
    ask(Create, "CreateSession", {}, {{"session_handle_token", "llt_" + QUuid::createUuid().toString(QUuid::Id128)}});
  }
  void finish(QString text) {
    if (ended) return;
    ended = true;
    timer.stop();
    daemonPoll.stop();
    if (usingDaemonUinput) {
      (void)llt::IpcClient().send_raw("MACRO_STOP");
    }
    if (!request.isEmpty())
      bus.send(QDBusMessage::createMethodCall(service, request, "org.freedesktop.portal.Request", "Close"));
    if (!session.isEmpty()) {
      for (int key : std::as_const(held))
        bus.send(eventMessage(Step{qAbs(key),0,false,{},key<0 ? Button : Keyboard}));
      bus.send(QDBusMessage::createMethodCall(service, session, "org.freedesktop.portal.Session", "Close"));
    }
    card.hint(text);
    deleteLater();
  }
};

inline bool edit(QWidget *parent, const QString& path) {
  Editor dialog(parent, path);
  if (path.startsWith("macros/pad") && !QSettings().contains(path+"/steps")) {
    dialog.name->setText("数字键 " + path.right(1));
    QTimer::singleShot(0,&dialog,[&dialog]{dialog.findChild<QPushButton*>("recordMacro")->click();});
  }
  if (!dialog.exec()) return false;
  QSettings settings;
  settings.beginGroup(path);
  settings.setValue("title", dialog.name->text().trimmed());
  settings.setValue("steps", dialog.rows);
  settings.setValue("source", dialog.source->currentIndex());
  settings.setValue("repeat", dialog.repeat->value());
  settings.setValue("ignore", dialog.ignore->isChecked());
  return true;
}

inline void applyShortcutPlaceholder(QKeySequenceEdit *key) {
  if (auto *edit = key->findChild<QLineEdit*>()) {
    edit->setPlaceholderText("按下快捷键");
  }
}

inline void addRow(QVBoxLayout *v, QString id, bool live, std::function<void()> refresh = {}) {
  const QString path = "macros/" + id;
  ui::Card card(v, QSettings().value(path + "/title").toString());
  auto *key = card.add(new QKeySequenceEdit);
  card.title->setObjectName("macro-title-" + id);
  key->setMaximumSequenceLength(1);
  key->setClearButtonEnabled(true);
  applyShortcutPlaceholder(key);
  QObject::connect(key, &QKeySequenceEdit::editingFinished, key, [key] { applyShortcutPlaceholder(key); });
  QObject::connect(key, &QKeySequenceEdit::keySequenceChanged, key, [key] { applyShortcutPlaceholder(key); });
  key->setEnabled(live);
  auto *modify = card.add(new QPushButton("编辑"));
  auto *play = card.add(new QPushButton("播放"));
  auto *remove = card.add(new QPushButton("删除"));
  auto *action = new QAction(card.title->text(), card.box);
  action->setObjectName("llt-macro-" + id);
  if (live) {
    auto *accel = KGlobalAccel::self();
    accel->setShortcut(action, {});
    key->setKeySequence(accel->shortcut(action).value(0));
    auto bind = [=] {
      auto seq = key->keySequence();
      if (seq.isEmpty() || accel->shortcut(action).contains(seq) || KGlobalAccel::isGlobalShortcutAvailable(seq))
        accel->setShortcut(action, seq.isEmpty() ? QList<QKeySequence>{} : QList<QKeySequence>{seq},
                           KGlobalAccel::NoAutoloading);
      key->setKeySequence(accel->shortcut(action).value(0));
      card.hint(key->keySequence() != seq ? "快捷键不可用" : (seq.isEmpty() ? "已解绑" : "已绑定"));
    };
    QObject::connect(key,&QKeySequenceEdit::editingFinished,card.box,bind);
    if (id.startsWith("pad") && id.size()==4 && id.back().isDigit()) {
      auto *bindPad = card.add(new QPushButton("绑定小键盘 " + id.right(1)));
      QObject::connect(bindPad,&QPushButton::clicked,card.box,[=] {
        key->setKeySequence(QKeySequence(QKeyCombination(Qt::KeypadModifier,
                            Qt::Key(int(Qt::Key_0)+id.back().digitValue()))));
        bind();
      });
    }
  }
  QObject::connect(modify, &QPushButton::clicked, card.box, [=] {
    if (edit(card.box, path)) {
      card.title->setText(QSettings().value(path + "/title").toString());
      action->setText(card.title->text());
      if (refresh) refresh();
    }
  });
  QObject::connect(remove, &QPushButton::clicked, card.box, [=] {
    if (QMessageBox::question(card.box, "删除宏", "确定删除这个宏和快捷键？") != QMessageBox::Yes) return;
    if (live) KGlobalAccel::self()->removeAllShortcuts(action);
    QSettings().remove(path);
    if (refresh) refresh();
    card.box->deleteLater();
  });
  QObject::connect(action, &QAction::triggered, play, &QPushButton::click);
  QObject::connect(play, &QPushButton::clicked, card.box, [=] {
    if (auto *running = card.box->window()->findChild<Player*>()) {
      if (running->parent() == card.box) running->finish("已停止");
      else card.hint("请先停止其他宏");
      return;
    }
    if (!QSettings().value("macroEnabled",true).toBool()) return card.hint("请先启用宏");
    if (qApp->activeModalWidget()) return;
    auto *player = new Player(card, path);
    play->setText("停止");
    modify->setEnabled(false);
    remove->setEnabled(false);
    QObject::connect(player, &QObject::destroyed, play, [=] {
      play->setText("播放");
      modify->setEnabled(true);
      remove->setEnabled(true);
    });
    player->begin();
  });
}

inline void addCustom(QVBoxLayout *v, bool live) {
  auto *enabled = ui::Card(v, "启用", "宏需要 Lenovo Legion Toolkit 保持运行。").add(new ui::Toggle("启用宏"));
  enabled->setChecked(QSettings().value("macroEnabled", true).toBool());
  ui::Card backend(v, "全局输入后端 (Wayland/X11)", "正在检查守护进程 evdev / uinput 设备权限…");
  auto *refreshBackend = backend.add(new QPushButton("刷新状态"));
  auto updateBackend = [=](bool updateInterrupt = true, ui::Toggle* interruptToggle = nullptr) {
    const auto st = queryDaemonStatus();
    const QString evTxt = st.evdev_ok ? QString("evdev 录制就绪 (%1 设备)").arg(st.evdev_devices)
                                      : QString("evdev 不可用 (%1)").arg(st.evdev_error);
    const QString uiTxt = st.uinput_ok ? QString("uinput 回放就绪")
                                       : QString("uinput 不可用 (%1)").arg(st.uinput_error);
    backend.hint(evTxt + "  ·  " + uiTxt);
    if (updateInterrupt && interruptToggle) {
      interruptToggle->setEnabled(st.evdev_ok);
      interruptToggle->setToolTip(st.evdev_ok ? "播放期间按下其他键盘按键可立即停止"
                                              : "需要守护进程 evdev 权限；否则请再次按下绑定快捷键停止");
    }
    return st;
  };
  v->addSpacing(18);
  auto *area = new QWidget;
  v->addWidget(area);
  auto *body = new QHBoxLayout(area);
  body->setContentsMargins(0,0,0,0);
  body->setSpacing(42);
  auto *pad = new QGridLayout;
  pad->setSpacing(9);
  pad->setAlignment(Qt::AlignTop);
  body->addLayout(pad);
  auto *group = new QButtonGroup(area);
  for (int i = 0; i < 10; ++i) {
    auto *button = new QPushButton(QString::number(i));
    button->setFixedSize(54,54);
    button->setCheckable(true);
    button->setStyleSheet("QPushButton{min-height:54px;max-height:54px;font-size:20px;font-weight:600;padding:0;} QPushButton:checked{background:palette(highlight);color:palette(highlighted-text);}");
    group->addButton(button, i);
    pad->addWidget(button, i ? 2-(i-1)/3 : 3, i ? (i-1)%3 : 1);
  }
  auto *options = ui::column(nullptr, 9);
  body->addLayout(options,1);
  auto repeatCard = ui::Card(options, "重复");
  repeatCard.icon(37);
  auto *repeat = repeatCard.add(new QComboBox);
  repeat->addItem("不重复");
  for (int i=2;i<=10;++i) repeat->addItem(QString("重复 %1 次").arg(i));
  repeat->setMinimumWidth(166);
  auto ignoreCard = ui::Card(options, "忽略延迟");
  ignoreCard.icon(38);
  auto *ignore = ignoreCard.add(new ui::Toggle("忽略延迟"));
  auto interrupt = ui::Card(options, "按下其他键时中断");
  interrupt.icon(39);
  auto *interruptToggle = interrupt.add(new ui::Toggle("按下其他键时中断"));
  const auto initBackend = updateBackend(true, interruptToggle);
  QObject::connect(refreshBackend, &QPushButton::clicked, area, [=] {
    updateBackend(true, interruptToggle);
  });
  Q_UNUSED(initBackend);
  options->addSpacing(8);
  auto sourceCard = ui::Card(options, "录制选项");
  sourceCard.icon(7);
  auto *source = sourceCard.add(new QComboBox);
  source->addItems(sources);
  source->setMinimumWidth(166);
  auto *record = new QPushButton("录制");
  record->setObjectName("primary");
  record->setMinimumWidth(166);
  options->addSpacing(8);
  options->addWidget(record,0,Qt::AlignRight);
  auto path = [group]{return "macros/pad" + QString::number(group->checkedId());};
  auto load = [=] {
    QSettings s;
    QSignalBlocker blocker(ignore);
    while (repeat->count()>10) repeat->removeItem(10);
    int times=qBound(1,s.value(path()+"/repeat",1).toInt(),100);
    if (times>10) repeat->addItem(QString("重复 %1 次").arg(times),times);
    repeat->setCurrentIndex(qMin(times-1,10));
    source->setCurrentIndex(s.value(path()+"/source",0).toInt());
    for (auto *b : group->buttons()) {
      QString slotPath = "macros/pad" + QString::number(group->id(b));
      b->setText(QString::number(group->id(b)) + (s.contains(slotPath+"/steps") ? " •" : ""));
      b->setToolTip(s.value(slotPath+"/title").toString());
    }
    ignore->setChecked(s.value(path()+"/ignore",false).toBool());
    QSignalBlocker intrBlocker(interruptToggle);
    interruptToggle->setChecked(s.value(path()+"/interrupt",false).toBool());
    record->setText(s.contains(path()+"/steps") ? "编辑录制" : "录制");
  };
  QObject::connect(group,&QButtonGroup::idClicked,area,load);
  group->button(0)->click();
  QObject::connect(source,&QComboBox::activated,area,[=](int i){QSettings().setValue(path()+"/source",i);});
  QObject::connect(repeat,&QComboBox::activated,area,[=](int i){
    QSettings().setValue(path()+"/repeat", i<10 ? i+1 : repeat->itemData(i).toInt());
  });
  QObject::connect(ignore,&QCheckBox::toggled,area,[=](bool on){QSettings().setValue(path()+"/ignore",on);});
  QObject::connect(interruptToggle,&QCheckBox::toggled,area,[=](bool on){QSettings().setValue(path()+"/interrupt",on);});
  area->setEnabled(enabled->isChecked());
  QObject::connect(enabled,&QCheckBox::toggled,area,[=](bool on){
    QSettings().setValue("macroEnabled",on);
    area->setEnabled(on);
    if (!on) if (auto *p=area->window()->findChild<Player*>()) p->finish("已停止");
  });
  v->addSpacing(24);
  ui::Card header(v, "自定义宏", "快捷键编辑后自动绑定。回放需桌面授权，按同一快捷键可停止。");
  auto *create = header.add(new QPushButton("添加宏"));
  auto *list = ui::column();
  v->addLayout(list);
  QSettings settings;
  settings.beginGroup("macros");
  for (const auto& id : settings.childGroups())
    if (settings.contains(id+"/steps")) addRow(list, id, live, load);
  QObject::connect(record,&QPushButton::clicked,area,[=] {
    auto id = path().section('/',1);
    bool exists = QSettings().contains(path()+"/steps");
    if (edit(area,path())) {
      if (!exists) addRow(list,id,live,load);
      else if (auto *title=area->window()->findChild<QLabel*>("macro-title-"+id)) {
        auto name=QSettings().value(path()+"/title").toString();
        title->setText(name);
        if (auto *action=area->window()->findChild<QAction*>("llt-macro-"+id)) action->setText(name);
      }
    }
    load();
  });
  QObject::connect(create, &QPushButton::clicked, header.box, [=] {
    auto id = QUuid::createUuid().toString(QUuid::Id128);
    if (edit(header.box, "macros/" + id)) addRow(list, id, live);
  });
}
} // namespace macro_ui

inline bool macroSelfTest() {
  using macro_ui::parse;
  macro_ui::Editor editor(nullptr, "macroSelfTest");
  auto *record = editor.findChild<QPushButton*>("recordMacro");
  auto *buttons = editor.findChild<QDialogButtonBox*>();
  if (!record || !buttons) return false;
  editor.source->setCurrentIndex(2);
  auto *surface=editor.findChild<QLabel*>("macroSurface");
  if (!surface) return false;
  record->click();
  for (auto type : {QEvent::KeyPress, QEvent::KeyRelease}) {
    QKeyEvent event(type, Qt::Key_A, Qt::NoModifier, 38, 'a', 0, "a");
    QApplication::sendEvent(record, &event);
  }
  for (auto type : {QEvent::MouseButtonPress,QEvent::MouseButtonRelease}) {
    QMouseEvent event(type,QPointF(5,5),QPointF(5,5),Qt::LeftButton,
                      type==QEvent::MouseButtonPress ? Qt::LeftButton : Qt::NoButton,Qt::NoModifier);
    QApplication::sendEvent(surface,&event);
  }
  QWheelEvent wheel(QPointF(5,5),QPointF(5,5),QPoint(),QPoint(120,-120),Qt::NoButton,
                    Qt::NoModifier,Qt::NoScrollPhase,false);
  QApplication::sendEvent(surface,&wheel);
  for (int px : {5,12}) {
    QMouseEvent move(QEvent::MouseMove,QPointF(px,5),QPointF(px,5),Qt::NoButton,Qt::NoButton,Qt::NoModifier);
    QApplication::sendEvent(surface,&move);
  }
  record->click();
  buttons->button(QDialogButtonBox::Save)->click();
  auto recorded = parse(editor.rows);
  if (editor.result() != QDialog::Accepted || recorded.size() != 7 || recorded.first().code != 30 ||
      recorded.at(2).token()!=-272 || recorded.at(4).x!=1 || recorded.at(5).y!=1 || recorded.last().x!=7)
    return false;
  QVariantMap down{{"key", 30}, {"down", true}, {"delay", 0}};
  QVariantMap up{{"key", 30}, {"down", false}, {"delay", 55}};
  auto pair = parse({down, up});
  const auto encoded = llt::encode_macro_events(macro_ui::toIpcEvents(pair));
  const auto decoded = llt::decode_and_validate_macro_events(encoded);
  return pair.size() == 2 && pair.last().delay == 55 && parse({down}).isEmpty() &&
         parse({up, down}).isEmpty() && parse({down, down, up}).isEmpty() &&
         decoded.has_value() && decoded->size() == 2 && decoded->back().delay_ms == 55;
}


inline void addMacros(QVBoxLayout *v) {
  auto *hint = ui::label("录制一系列按键，并用绑定的快捷键调用它们。");
  hint->setWordWrap(true);
  v->addWidget(hint);
  const bool live = !QCoreApplication::arguments().contains("--self-test") &&
                    qEnvironmentVariable("XDG_CURRENT_DESKTOP").contains("KDE");
  v->addSpacing(16);
  macro_ui::addCustom(v, live);
  struct Binding { const char *title, *command; };
  constexpr Binding bindings[] = {
    {"安静模式", "mode quiet"}, {"均衡模式", "mode balanced"}, {"性能模式", "mode performance"},
    {"开启电池养护", "battery conservation on"}, {"关闭电池养护", "battery conservation off"},
    {"关闭键盘背光", "kbd off"}, {"键盘背光 · 低", "kbd low"}, {"键盘背光 · 高", "kbd high"}
  };
  for (auto [title, command] : bindings) {
    ui::Card card(v, title);
    auto *key = card.add(new QKeySequenceEdit);
    key->setMaximumSequenceLength(1);
    key->setClearButtonEnabled(true);
    macro_ui::applyShortcutPlaceholder(key);
    QObject::connect(key, &QKeySequenceEdit::editingFinished, key, [key] { macro_ui::applyShortcutPlaceholder(key); });
    QObject::connect(key, &QKeySequenceEdit::keySequenceChanged, key, [key] { macro_ui::applyShortcutPlaceholder(key); });
    auto *save = card.add(new QPushButton("保存"));
    if (!live) {
      card.box->setEnabled(false);
      continue;
    }
    const auto args = QString::fromLatin1(command).split(' ');
    auto *action = new QAction(title, card.box);
    action->setObjectName("llt-" + args.join('-'));
    auto *accel = KGlobalAccel::self();
    accel->setShortcut(action, {});
    key->setKeySequence(accel->shortcut(action).value(0));
    QObject::connect(save, &QPushButton::clicked, card.box, [=] {
      const auto seq = key->keySequence();
      const auto current = accel->shortcut(action);
      if (!seq.isEmpty() && !current.contains(seq) && !KGlobalAccel::isGlobalShortcutAvailable(seq)) {
        card.hint("该快捷键已被占用");
        return;
      }
      const QList<QKeySequence> keys = seq.isEmpty() ? QList<QKeySequence>{} : QList<QKeySequence>{seq};
      accel->setShortcut(action, keys, KGlobalAccel::NoAutoloading);
      const auto actual = accel->shortcut(action).value(0);
      key->setKeySequence(actual);
      card.hint(actual == seq ? (seq.isEmpty() ? "已解绑" : "已保存") : "KDE 未接受快捷键");
    });
    auto *proc = new QProcess(card.box);
    QObject::connect(action, &QAction::triggered, card.box, [=] {
      if (proc->state() == QProcess::NotRunning) proc->start("/usr/bin/llt", args);
    });
    QObject::connect(proc, &QProcess::errorOccurred, card.box, [=] { card.hint(proc->errorString()); });
    QObject::connect(proc, &QProcess::finished, card.box, [=](int rc, QProcess::ExitStatus status) {
      const bool ok = !rc && status == QProcess::NormalExit;
      const auto message = ok ? QString("已应用") : QString::fromUtf8(proc->readAllStandardError()).trimmed();
      card.hint(message.isEmpty() ? "操作失败" : message);
      if (auto *tray = card.box->window()->findChild<QSystemTrayIcon*>())
        tray->showMessage(action->text(), card.note->text());
    });
  }
}

inline void addUpdates(QVBoxLayout *v) {
  ui::Card fw(v, "固件更新", "通过 fwupd 查询本机可用的固件更新。");
  auto *check = fw.add(new QPushButton("检查更新"));
  auto path = QStandardPaths::findExecutable("fwupdmgr");
  if (path.isEmpty()) {
    check->setEnabled(false);
    fw.hint("未安装 fwupd，无法查询固件。");
  }
  auto *proc = new QProcess(fw.box);
  proc->setProcessChannelMode(QProcess::MergedChannels);
  QObject::connect(check, &QPushButton::clicked, fw.box, [=] {
    check->setEnabled(false);
    fw.hint("正在检查…");
    proc->start(path, {"get-updates", "--no-unreported-check", "--no-metadata-check"});
  });
  QObject::connect(proc, &QProcess::errorOccurred, fw.box, [=] {
    fw.hint(proc->errorString());
    check->setEnabled(true);
  });
  QObject::connect(proc, &QProcess::finished, fw.box, [=](int rc, QProcess::ExitStatus) {
    auto out = QString::fromUtf8(proc->readAll()).trimmed();
    fw.hint(out.isEmpty() ? (rc == 2 ? "暂无可用更新" : "未收到固件信息") : out);
    check->setEnabled(true);
  });
  ui::Card updates(v, "系统与驱动", "在 KDE Discover 查看并安装发行版提供的驱动和系统更新。");
  auto *open = updates.add(new QPushButton("打开更新"));
  auto discover = QStandardPaths::findExecutable("plasma-discover");
  if (discover.isEmpty()) {
    open->setEnabled(false);
    updates.hint("未安装 KDE Discover，请使用系统包管理器。");
  }
  QObject::connect(open, &QPushButton::clicked, updates.box, [=] {
    if (!QProcess::startDetached(discover, {"--mode", "Update"})) updates.hint("无法启动 Discover");
  });
}

#include "llt/types.hpp"
#include <QComboBox>
#include <QDialog>
#include <QDialogButtonBox>
#include <QFormLayout>
#include <QLineEdit>
#include <QListWidget>
#include <QSettings>
#include <QSpinBox>
#include <QTimeEdit>
#include <QTimer>

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QMenu>
#include <QInputDialog>

namespace automation {
enum Trigger { Manual, Startup, Plugged, Unplugged, Below, Above, Clock, MoreScreens, FewerScreens,
               Periodic, TimeRange, ProcessStart, ProcessExit, ModeChanged, HybridOn, HybridOff,
               Locked, Unlocked, Resume };
inline const QStringList triggers{"手动运行", "工具箱启动", "接通电源", "断开电源", "电量降至",
                                  "电量升至", "每天定时", "显示器数量增加", "显示器数量减少",
                                  "周期执行", "进入时间段", "进程启动", "进程退出", "切换到性能模式",
                                  "进入混合模式", "进入独显直连", "锁定屏幕", "解锁屏幕", "从睡眠恢复"};
inline const QStringList modeTitles{"安静", "均衡", "性能", "自定义", "极致"};
struct Step { const char *name, *command; };
inline constexpr Step steps[]{
    {"安静模式", "mode quiet"}, {"均衡模式", "mode balanced"}, {"性能模式", "mode performance"},
    {"极致模式", "mode extreme"}, {"自定义模式", "mode custom"},
    {"开启电池养护", "battery conservation on"}, {"关闭电池养护", "battery conservation off"},
    {"开启快速充电", "battery rapid-charge on"}, {"关闭快速充电", "battery rapid-charge off"},
    {"关闭键盘背光", "kbd off"}, {"键盘背光 · 低", "kbd low"}, {"键盘背光 · 高", "kbd high"},
    {"开启 Fn 锁", "set fn-lock on"}, {"关闭 Fn 锁", "set fn-lock off"},
    {"开启触摸板", "set touchpad on"}, {"关闭触摸板", "set touchpad off"},
    {"开启关机 USB 供电", "set usb-charging on"}, {"关闭关机 USB 供电", "set usb-charging off"},
    {"开启响应时间加速", "set overdrive on"}, {"关闭响应时间加速", "set overdrive off"},
    {"等待", "delay"}, {"显示主窗口", "show"}, {"显示通知", "notify"},
    {"扬声器静音", "wpctl set-mute @DEFAULT_AUDIO_SINK@ 1"},
    {"取消扬声器静音", "wpctl set-mute @DEFAULT_AUDIO_SINK@ 0"},
    {"麦克风静音", "wpctl set-mute @DEFAULT_AUDIO_SOURCE@ 1"},
    {"取消麦克风静音", "wpctl set-mute @DEFAULT_AUDIO_SOURCE@ 0"},
    {"扬声器音量", "volume"}, {"打开 Wi-Fi", "nmcli radio wifi on"},
    {"关闭 Wi-Fi", "nmcli radio wifi off"}, {"关闭显示器", "kscreen-doctor --dpms off"},
    {"打开显示器", "kscreen-doctor --dpms on"}, {"打开摄像头", "set camera on"},
    {"关闭摄像头", "set camera off"}, {"屏幕亮度", "brightness"}};

struct Sample {
  std::optional<bool> ac;
  int battery, screens;
  QTime clock;
  llt::PowerMode mode = llt::PowerMode::Unknown;
  std::optional<bool> hybrid{};
  std::optional<QSet<QString>> processes{};
};

inline bool matches(const QVariantMap &rule, const std::optional<Sample> &previous, const Sample &now) {
  const int kind = rule.value("trigger").toInt();
  if (!previous) return kind == Startup;
  const auto &old = *previous;
  const int pct = rule.value("battery").toInt();
  const QTime time = rule.value("time").toTime();
  switch (kind) {
    case Plugged: return old.ac == false && now.ac == true;
    case Unplugged: return old.ac == true && now.ac == false;
    case Below: return old.battery > pct && now.battery >= 0 && now.battery <= pct;
    case Above: return old.battery >= 0 && old.battery < pct && now.battery >= pct;
    case Clock: return old.clock != now.clock && time == now.clock;
    case MoreScreens: return now.screens > old.screens;
    case FewerScreens: return now.screens < old.screens;
    case Periodic: {
      int minutes = rule.value("minutes").toInt();
      return minutes > 0 && old.clock != now.clock && (now.clock.hour()*60 + now.clock.minute()) % minutes == 0;
    }
    case TimeRange: {
      QTime end = rule.value("end").toTime();
      auto within = [=](QTime t) {
        return time < end ? (t >= time && t < end) : (t >= time || t < end);
      };
      return !within(old.clock) && within(now.clock);
    }
    case ProcessStart:
    case ProcessExit: {
      if (!old.processes || !now.processes) return false;
      auto name = rule.value("process").toString();
      bool before = old.processes->contains(name), after = now.processes->contains(name);
      return before != after && after == (kind == ProcessStart);
    }
    case ModeChanged:
      return old.mode != llt::PowerMode::Unknown && now.mode != llt::PowerMode::Unknown &&
             now.mode != old.mode && int(now.mode) == rule.value("mode").toInt();
    case HybridOn: return old.hybrid == false && now.hybrid == true;
    case HybridOff: return old.hybrid == true && now.hybrid == false;
    default: return false;
  }
}

inline bool checkTriggers() {
  const Sample ac{true, 21, 1, QTime(8, 0)}, dc{false, 20, 2, QTime(8, 1)};
  const Sample missing{{}, -1, 1, QTime(8, 0)};
  QVariantMap rule{{"trigger", Below}, {"battery", 20}};
  if (!matches(rule, ac, dc) || matches(rule, dc, dc) || matches(rule, ac, missing)) return false;
  rule["trigger"] = Plugged;
  if (!matches(rule, dc, ac) || matches(rule, missing, ac) || matches(rule, {}, ac)) return false;
  rule["trigger"] = Clock;
  rule["time"] = dc.clock;
  if (!matches(rule, ac, dc) || matches(rule, dc, dc)) return false;
  Sample a=ac, b=dc;
  a.clock=QTime(21,59);
  b.clock=QTime(22,0);
  rule={{"trigger",TimeRange},{"time",b.clock},{"end",QTime(6,0)}};
  if (!matches(rule,a,b) || matches(rule,b,a)) return false;
  rule={{"trigger",Periodic},{"minutes",30}};
  if (!matches(rule,a,b) || matches(rule,b,b)) return false;
  a.processes=QSet<QString>{};
  b.processes=QSet<QString>{"demo"};
  rule={{"trigger",ProcessStart},{"process","demo"}};
  if (!matches(rule,a,b) || matches(rule,missing,b)) return false;
  rule["trigger"]=ProcessExit;
  if (!matches(rule,b,a) || matches(rule,b,missing)) return false;
  a.mode=llt::PowerMode::Balanced;
  b.mode=llt::PowerMode::Performance;
  rule={{"trigger",ModeChanged},{"mode",int(b.mode)}};
  if (!matches(rule,a,b) || matches(rule,b,b)) return false;
  a.hybrid=true;
  b.hybrid=false;
  rule["trigger"]=HybridOff;
  return matches(rule,a,b) && !matches(rule,missing,b);
}

class Rules final : public QObject {
  QSettings &settings;
  ui::Card header;
  QVBoxLayout *cards;
  ui::Toggle *master;
  QMenu *quick;
  QVariantList rules;
  std::optional<Sample> previous;
  QProcess process;
  std::optional<llt::PowerMode> pendingMode;
  struct Job { QString name; QStringList commands; };
  QList<Job> queue;

  void populate(int) {
    quick->clear();
    while (auto *item = cards->takeAt(0)) {
      if (item->widget()) item->widget()->deleteLater();
      delete item;
    }
    for (bool manual : {false,true}) {
      if (manual) {
        cards->addSpacing(20);
        cards->addWidget(ui::label("快捷操作","title"));
        cards->addWidget(ui::label("可从这里或系统托盘手动运行下列操作。"));
        cards->addSpacing(14);
      }
      for (int i=0;i<rules.size();++i) {
        auto rule=rules.at(i).toMap();
        int kind=rule.value("trigger").toInt();
        if ((kind==Manual)!=manual) continue;
        auto title=rule.value("name").toString();
        QString detail=QString("%1 个步骤").arg(rule.value("steps").toStringList().size());
        if (!manual) detail+="  ·  "+triggers.value(kind);
        if (kind == Above || kind == Below) detail += rule.value("battery").toString() + "%";
        if (kind == Clock) detail += rule.value("time").toTime().toString("HH:mm");
        if (kind == TimeRange) detail += " " + rule.value("time").toTime().toString("HH:mm") +
                                      " – " + rule.value("end").toTime().toString("HH:mm");
        if (kind == Periodic) detail += QString(" · 每 %1 分钟").arg(rule.value("minutes").toInt());
        if (kind == ProcessStart || kind == ProcessExit) detail += " · " + rule.value("process").toString();
        if (kind == ModeChanged) detail += " · " + modeTitles.value(rule.value("mode").toInt());
        if (!manual && !rule.value("enabled").toBool()) detail+="  ·  已停用";
        if (manual) quick->addAction(QString(title).replace("&","&&"),this,[this,rule]{ run(rule); });
        ui::Card card(cards,title,detail);
        auto *icon=ui::label(manual?"▷":"⤴");
        icon->setStyleSheet("font-size:22px;padding-right:10px;");
        card.row->insertWidget(0,icon);
        auto *expand=card.add(new QToolButton);
        expand->setArrowType(Qt::DownArrow);
        expand->setCheckable(true);
        expand->setAccessibleName("展开操作");
        auto *tools=new QWidget;
        cards->addWidget(tools);
        tools->hide();
        auto *line=new QHBoxLayout(tools);
        auto *summary=ui::label("", "sub");
        QStringList sequence;
        for (auto cmd : rule.value("steps").toStringList())
          for (auto step : steps)
            if (cmd.section(':',0,0)==step.command) sequence << step.name;
        summary->setText(sequence.join(" → "));
        summary->setWordWrap(true);
        line->addWidget(summary,1);
        auto button=[line,tools](QString text,auto fn){
          auto *b=new QPushButton(text);
          line->addWidget(b);
          QObject::connect(b,&QPushButton::clicked,tools,fn);
          return b;
        };
        for (int step : {-1, 1}) {
          int j = i + step;
          while (j >= 0 && j < rules.size() &&
                 (rules[j].toMap().value("trigger").toInt() == Manual) != manual) j += step;
          button(step < 0 ? "上移" : "下移", [this,i,j] {
            rules.swapItemsAt(i,j);
            save(j);
          })->setEnabled(j >= 0 && j < rules.size());
        }
        button("运行",[this,rule]{run(rule);});
        button("编辑",[this,i]{edit(i);});
        button("复制",[this,i]{
          auto copy=rules.at(i).toMap();
          copy["name"]=copy.value("name").toString()+" · 副本";
          copy["enabled"]=false;
          rules.insert(i+1,copy);
          save(i+1);
        });
        button("删除",[this,i]{rules.removeAt(i);save(i);});
        connect(expand,&QToolButton::toggled,tools,[=](bool open){
          tools->setVisible(open);
          expand->setArrowType(open?Qt::UpArrow:Qt::DownArrow);
        });
      }
      cards->addSpacing(8);
      auto *add=new QPushButton("添加新操作");
      add->setObjectName("primary");
      add->setMinimumWidth(134);
      cards->addWidget(add,0,Qt::AlignRight);
      connect(add,&QPushButton::clicked,this,[this,manual]{edit(-1,manual);});
    }
    quick->menuAction()->setVisible(!quick->isEmpty());
  }

  void save(int selected) {
    settings.setValue("automation/rules", rules);
    settings.sync();
    populate(selected);
    header.hint(settings.status() == QSettings::NoError ? "已保存，自动触发需要工具箱驻留。" : "设置写入失败");
  }

  void edit(int index, bool manual=false) {
    const auto rule = rules.value(index).toMap();
    QDialog dialog(header.box);
    dialog.setWindowTitle(index < 0 ? "添加规则" : "编辑规则");
    dialog.resize(440, 460);
    auto *form = new QFormLayout(&dialog);
    auto *name = new QLineEdit(rule.value("name").toString());
    name->setMaxLength(48);
    form->addRow("名称", name);
    auto *enabled = new QCheckBox("启用自动触发");
    enabled->setChecked(rule.value("enabled", true).toBool());
    form->addRow(enabled);
    auto *trigger = new QComboBox;
    trigger->addItems(triggers);
    trigger->setCurrentIndex(rule.value("trigger", int(manual ? Manual : Plugged)).toInt());
    form->addRow("触发条件", trigger);
    auto *battery = new QSpinBox;
    battery->setRange(0, 100);
    battery->setSuffix("%");
    battery->setValue(rule.value("battery", 20).toInt());
    form->addRow("电量", battery);
    auto *time = new QTimeEdit(rule.value("time", QTime(9, 0)).toTime());
    time->setDisplayFormat("HH:mm");
    form->addRow("本地时间", time);
    auto *end = new QTimeEdit(rule.value("end", QTime(18,0)).toTime());
    end->setDisplayFormat("HH:mm");
    form->addRow("结束时间",end);
    auto *period = new QSpinBox;
    period->setRange(1,1440);
    period->setSuffix(" 分钟");
    period->setValue(rule.value("minutes",30).toInt());
    form->addRow("间隔（从午夜起）",period);
    auto *program = new QLineEdit(rule.value("process").toString());
    program->setPlaceholderText("可执行文件名，例如 firefox");
    form->addRow("进程",program);
    auto *mode = new QComboBox;
    mode->addItems(modeTitles);
    mode->setCurrentIndex(rule.value("mode",1).toInt());
    form->addRow("模式",mode);
    auto showOptions = [=](int kind) {
      form->setRowVisible(enabled,kind!=Manual);
      form->setRowVisible(period,kind==Periodic);
      form->setRowVisible(end,kind==TimeRange);
      form->setRowVisible(program,kind==ProcessStart || kind==ProcessExit);
      form->setRowVisible(mode,kind==ModeChanged);
      form->setRowVisible(battery, kind == Below || kind == Above);
      form->setRowVisible(time, kind == Clock || kind == TimeRange);
    };
    connect(trigger, &QComboBox::currentIndexChanged, &dialog, showOptions);
    showOptions(trigger->currentIndex());

    auto *row = new QHBoxLayout;
    auto *choice = new QComboBox;
    for (auto step : steps) choice->addItem(step.name, QString::fromLatin1(step.command));
    auto *add = new QPushButton("添加动作");
    auto *remove = new QPushButton("移除");
    row->addWidget(choice, 1);
    row->addWidget(add);
    row->addWidget(remove);
    form->addRow(row);
    auto *list = new QListWidget;
    list->setDragDropMode(QAbstractItemView::InternalMove);
    form->addRow("执行顺序\n拖动排序", list);
    auto configure = [&](QListWidgetItem *item, QString command, bool ask) {
      auto key=command.section(':',0,0);
      auto argument=command.section(':',1);
      int i=choice->findData(key);
      if (i<0) return;
      auto title=choice->itemText(i);
      QString suffix;
      if (key=="delay" || key=="volume" || key=="brightness") {
        const bool delay=key=="delay";
        suffix=delay?" 秒":"%";
        int value=argument.isEmpty() ? (delay?1:50) : argument.toInt();
        if (ask) {
          bool ok=false;
          value=QInputDialog::getInt(&dialog,title,delay?"秒":"百分比",value,
                                     key=="volume"?0:1,delay?3600:100,1,&ok);
          if (!ok) return;
        }
        argument=QString::number(value);
      } else if (key=="notify" && ask) {
        bool ok=false;
        argument=QInputDialog::getText(&dialog,title,"通知内容",QLineEdit::Normal,argument,&ok).trimmed();
        if (!ok || argument.isEmpty()) return;
      }
      if (!item) item=new QListWidgetItem(list);
      item->setText(argument.isEmpty()?title:title+" · "+argument+suffix);
      item->setData(Qt::UserRole,argument.isEmpty()?key:key+":"+argument);
      list->setCurrentItem(item);
    };
    for (const auto &command : rule.value("steps").toStringList()) configure(nullptr,command,false);
    connect(add,&QPushButton::clicked,&dialog,[&]{ configure(nullptr,choice->currentData().toString(),true); });
    connect(list,&QListWidget::itemDoubleClicked,&dialog,[&](QListWidgetItem *item){
      configure(item,item->data(Qt::UserRole).toString(),true);
    });
    list->setToolTip("拖动调整顺序，双击修改动作参数");
    connect(remove, &QPushButton::clicked, &dialog, [=] { delete list->takeItem(list->currentRow()); });
    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Save | QDialogButtonBox::Cancel);
    form->addRow(buttons);
    auto validate = [=] {
      int kind=trigger->currentIndex();
      bool valid=!name->text().trimmed().isEmpty() && list->count()>0;
      if (kind==ProcessStart || kind==ProcessExit)
        valid &= !program->text().trimmed().isEmpty() && !program->text().contains('/');
      if (kind==TimeRange) valid &= time->time()!=end->time();
      buttons->button(QDialogButtonBox::Save)->setEnabled(valid);
    };
    connect(trigger,&QComboBox::currentIndexChanged,&dialog,validate);
    connect(time,&QTimeEdit::timeChanged,&dialog,validate);
    connect(end,&QTimeEdit::timeChanged,&dialog,validate);
    connect(program,&QLineEdit::textChanged,&dialog,validate);
    connect(name, &QLineEdit::textChanged, &dialog, validate);
    connect(list->model(), &QAbstractItemModel::rowsInserted, &dialog, validate);
    connect(list->model(), &QAbstractItemModel::rowsRemoved, &dialog, validate);
    validate();
    connect(buttons, &QDialogButtonBox::accepted, &dialog, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
    if (dialog.exec() != QDialog::Accepted) return;
    QStringList commands;
    for (int i = 0; i < list->count(); ++i) commands << list->item(i)->data(Qt::UserRole).toString();
    QVariantMap updated{{"name", name->text().trimmed()}, {"trigger", trigger->currentIndex()},
                        {"time", time->time()}, {"battery", battery->value()}, {"enabled", enabled->isChecked()},
                        {"process",program->text().trimmed()},{"minutes",period->value()},
                        {"mode",mode->currentIndex()},{"end",end->time()},{"steps", commands}};
    if (index < 0) {
      index = rules.size();
      rules.append(updated);
    } else rules[index] = updated;
    save(index);
  }

  void next(const QString &error = {}) {
    if (queue.isEmpty()) return;
    auto &job = queue.front();
    if (job.commands.isEmpty() || !error.isEmpty()) {
      header.hint(job.name + (error.isEmpty() ? " · 已执行" : " · " + error));
      queue.removeFirst();
      if (!queue.isEmpty()) next();
      return;
    }
    const auto spec = job.commands.takeFirst();
    const auto command = spec.section(':',0,0);
    const auto argument = spec.section(':',1);
    for (auto step : steps) {
      if (command != step.command) continue;
      header.hint(job.name + " · " + step.name);
      if (command == "show") {
        auto *window = header.box->window();
        window->showNormal();
        window->raise();
        window->activateWindow();
      }
      if (command == "notify") {
        auto *tray=header.box->window()->findChild<QSystemTrayIcon*>();
        if (!tray || !QSystemTrayIcon::supportsMessages()) return next("桌面通知不可用");
        tray->showMessage(job.name,argument);
      }
      if (command == "show" || command == "notify" || command == "delay") {
        int seconds=command=="delay" ? qBound(1,argument.toInt(),3600) : 0;
        QTimer::singleShot(seconds*1000,this,[this]{ next(); });
        return;
      }
      auto args=command.split(' ');
      QString program="llt";
      if (command=="volume") {
        program="wpctl";
        args={"set-volume","@DEFAULT_AUDIO_SINK@",QString::number(qBound(0,argument.toInt(),100))+"%"};
      } else if (command=="brightness") {
        program="brightnessctl";
        args={"--class=backlight","set",QString::number(qBound(1,argument.toInt(),100))+"%"};
      } else if (args.first()=="wpctl" || args.first()=="nmcli" || args.first()=="kscreen-doctor") {
        program=args.takeFirst();
      }
      const auto path="/usr/bin/"+program;
      if (!QFileInfo(path).isExecutable()) return next("未安装 "+program);
      if (command.startsWith("mode ")) pendingMode=llt::parse_power_mode(args.last().toStdString());
      process.start(path,args);
      return;
    }
    next("未知动作");
  }

  void run(const QVariantMap &rule) {
    queue.append(Job{rule.value("name").toString(), rule.value("steps").toStringList()});
    if (queue.size() == 1) next();
  }

 public:
  void dispatch(Trigger event) {
    if (!master->isChecked()) return;
    for (const auto &item : rules) {
      auto rule=item.toMap();
      if (rule.value("enabled").toBool() && rule.value("trigger").toInt()==event) run(rule);
    }
  }

  Rules(QVBoxLayout *v, QSettings &prefs, QMenu *menu, bool test)
      : QObject(v), settings(prefs), header(v,"启用","自动操作需要 Lenovo Legion Toolkit 保持运行。"),
        cards(ui::column(nullptr,9)), master(header.add(new ui::Toggle("自动操作"))),
        quick(menu->addMenu("快捷操作")), rules(settings.value("automation/rules").toList()) {
    master->setChecked(settings.value("automation/enabled",true).toBool());
    connect(master,&QCheckBox::toggled,this,[this](bool on){ settings.setValue("automation/enabled",on); });
    v->addSpacing(18);
    v->addLayout(cards);
    populate(0);
    if (!test) {
      // Bridge boolean D-Bus signals through a Qt slot without a custom QObject meta-object.
      auto *locked=new QAction(this);
      locked->setCheckable(true);
      connect(locked,&QAction::toggled,this,[this](bool value){ dispatch(value?Locked:Unlocked); });
      QDBusConnection::sessionBus().connect("org.freedesktop.ScreenSaver","/ScreenSaver",
          "org.freedesktop.ScreenSaver","ActiveChanged",locked,SLOT(setChecked(bool)));
      auto *sleeping=new QAction(this);
      sleeping->setCheckable(true);
      connect(sleeping,&QAction::toggled,this,[this](bool value){ if(!value) dispatch(Resume); });
      QDBusConnection::systemBus().connect("org.freedesktop.login1","/org/freedesktop/login1",
          "org.freedesktop.login1.Manager","PrepareForSleep",sleeping,SLOT(setChecked(bool)));
    }
    connect(&process, &QProcess::finished, this, [this](int rc, QProcess::ExitStatus status) {
      auto error = QString::fromUtf8(process.readAllStandardError()).trimmed();
      if (!rc && status == QProcess::NormalExit) next();
      else { pendingMode.reset(); next(error.isEmpty() ? QString("动作失败") : error); }
    });
    connect(&process, &QProcess::errorOccurred, this, [this](auto error) {
      if (error == QProcess::FailedToStart) { pendingMode.reset(); next(process.errorString()); }
    });
    v->addWidget(ui::label("系统服务", "group"));
  }

  void sample(const llt::SystemSnapshot &s) {
    const auto now = QTime::currentTime();
    Sample current{s.battery.ac_online, s.battery.capacity_pct, int(QGuiApplication::screens().size()),
                   QTime(now.hour(), now.minute()),s.power_mode,s.gpu.hybrid_mode};
    if (pendingMode && current.mode==*pendingMode) {
      // An automation action must not repeatedly trigger its own power-mode rules.
      if (previous) previous->mode=current.mode;
      pendingMode.reset();
    } else if (process.state()==QProcess::NotRunning) pendingMode.reset();
    if (master->isChecked()) {
      for (const auto &item : rules) {
        auto rule=item.toMap();
        int kind=rule.value("trigger").toInt();
        if (!rule.value("enabled").toBool() || (kind!=ProcessStart && kind!=ProcessExit)) continue;
        QDir proc(qEnvironmentVariable("LLT_PROC_ROOT","/proc"));
        auto pids=proc.entryList({"[0-9]*"},QDir::Dirs|QDir::NoDotAndDotDot,QDir::Unsorted);
        if (pids.isEmpty()) break;
        current.processes.emplace();
        for (const auto &pid : pids) {
          auto path=proc.filePath(pid+"/exe");
          QString target=QFile::symLinkTarget(path);
          if (!target.isEmpty()) current.processes->insert(QFileInfo(target).fileName());
        }
        break;
      }
    }
    for (const auto &item : rules) {
      auto rule = item.toMap();
      if (master->isChecked() && rule.value("enabled").toBool() && matches(rule, previous, current)) run(rule);
    }
    previous = current;
  }
};
}  // namespace automation

inline auto addSessionRules(QVBoxLayout *v, QSettings &settings, bool test, QMenu *menu) {
  auto *intro = ui::label("启用后，每当状态发生变化，工具箱会从上到下检查所有操作，执行符合当前条件的操作。");
  intro->setWordWrap(true);
  v->addWidget(intro);
  v->addSpacing(18);
  auto *rules = new automation::Rules(v, settings, menu, test);
  return [rules, test](const llt::SystemSnapshot &snapshot) {
    if (!test) rules->sample(snapshot);
  };
}
