#pragma once
#include "widgets.hpp"
#include <KGlobalAccel>
#include <QAction>
#include <QKeySequenceEdit>
#include <QProcess>
#include <QStandardPaths>
#include <QSystemTrayIcon>
#include <QMessageBox>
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
#include <QLineEdit>
#include <QSet>
#include <QSettings>
#include <QSpinBox>
#include <QTableWidget>
#include <QTimer>
#include <QUuid>

namespace macro_ui {
struct Step {
  int code, delay;
  bool down;
  QString name;
};

inline QList<Step> parse(const QVariantList& rows) {
  QList<Step> steps;
  QSet<int> held;
  for (const auto& row : rows) {
    const auto m = row.toMap();
    Step s{m["key"].toInt(), m["delay"].toInt(), m["down"].toBool(), m["name"].toString()};
    if (s.code <= 0 || s.code > 767 || s.delay < 0 || s.delay > 60000 ||
        held.contains(s.code) == s.down) return {};
    if (s.down) held.insert(s.code);
    else held.remove(s.code);
    steps.append(s);
  }
  return held.isEmpty() ? steps : QList<Step>{};
}

class Editor final : public QDialog {
  QTableWidget *table = new QTableWidget(0, 3);
  QPushButton *record = new QPushButton("开始录制");
  QElapsedTimer clock;
  QLabel *info = ui::label("仅在此窗口录制按键，按 Esc 停止。双击延迟可修改。请勿录入密码。", "sub");

  void append(QVariantMap entry) {
    int i = table->rowCount();
    table->insertRow(i);
    auto *key = new QTableWidgetItem(entry["name"].toString());
    key->setData(Qt::UserRole, entry);
    auto *direction = new QTableWidgetItem(entry["down"].toBool() ? "按下" : "释放");
    for (auto *cell : {key, direction}) cell->setFlags(cell->flags() & ~Qt::ItemIsEditable);
    table->setItem(i, 0, key);
    table->setItem(i, 1, direction);
    table->setItem(i, 2, new QTableWidgetItem(QString::number(entry["delay"].toInt())));
    table->scrollToBottom();
  }

  bool eventFilter(QObject *obj, QEvent *event) override {
    if (!record->isChecked()) return QDialog::eventFilter(obj, event);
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
      clock.invalidate();
      if (on) record->setFocus();
    });
    auto *remove = new QPushButton("删除行");
    auto *clear = new QPushButton("清空");
    tools->addWidget(remove);
    tools->addWidget(clear);
    connect(remove, &QPushButton::clicked, this, [this] { table->removeRow(table->currentRow()); });
    connect(clear, &QPushButton::clicked, this, [this] { table->setRowCount(0); });
    repeat->setRange(1, 100);
    repeat->setPrefix("重复 ");
    repeat->setSuffix(" 次");
    repeat->setValue(settings.value("repeat", 1).toInt());
    ignore->setChecked(settings.value("ignore").toBool());
    tools->addWidget(repeat);
    tools->addWidget(ignore);
    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Save | QDialogButtonBox::Cancel);
    layout->addWidget(buttons);
    connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);
    connect(buttons, &QDialogButtonBox::accepted, this, [this] {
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
  ui::Card card;
  QTimer timer;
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
  QDBusMessage eventMessage(int key, bool down) {
    return call("NotifyKeyboardKeycode", {handle(), QVariantMap{}, key, uint(down)});
  }
  void play() {
    const auto s = steps.at(position);
    if (s.down) held.insert(s.code);
    auto *watcher = new QDBusPendingCallWatcher(bus.asyncCall(eventMessage(s.code, s.down)), this);
    connect(watcher, &QDBusPendingCallWatcher::finished, this, [this, watcher, s] {
      QDBusPendingReply<> reply = *watcher;
      watcher->deleteLater();
      if (ended) return;
      if (reply.isError()) return finish(reply.error().message());
      if (!s.down) held.remove(s.code);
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
    if (rc) return finish("未获得键盘控制授权");
    if (stage == Create) {
      session = result.value("session_handle").toString();
      if (!session.startsWith("/org/freedesktop/portal/desktop/session/")) {
        session.clear();
        return finish("无效的桌面会话");
      }
      ask(Select, "SelectDevices", {handle()}, {{"types", 1u}});
    } else if (stage == Select) {
      ask(Start, "Start", {handle(), QString()});
    } else if (result.value("devices").toUInt() & 1u) {
      stage = Playing;
      card.hint("2 秒后向当前焦点窗口回放，请切换到目标窗口");
      timer.start(2000 + steps.first().delay);
    } else finish("桌面未授权键盘控制");
  }
 public:
  Player(ui::Card c, const QString& path) : QObject(c.box), card(c) {
    QSettings settings;
    settings.beginGroup(path);
    steps = parse(settings.value("steps").toList());
    repeat = qBound(1, settings.value("repeat").toInt(), 100);
    if (settings.value("ignore").toBool()) for (auto& s : steps) s.delay = 0;
    timer.setSingleShot(true);
    connect(&timer, &QTimer::timeout, this, [this] {
      if (stage == Playing) play();
      else finish("授权超时");
    });
    connect(qApp, &QCoreApplication::aboutToQuit, this, [this] { finish("已停止"); });
  }
  void begin() {
    if (steps.isEmpty()) return finish("宏数据无效");
    card.hint("请在桌面授权窗口中确认键盘控制");
    ask(Create, "CreateSession", {}, {{"session_handle_token", "llt_" + QUuid::createUuid().toString(QUuid::Id128)}});
  }
  void finish(QString text) {
    if (ended) return;
    ended = true;
    timer.stop();
    if (!request.isEmpty())
      bus.send(QDBusMessage::createMethodCall(service, request, "org.freedesktop.portal.Request", "Close"));
    if (!session.isEmpty()) {
      for (int key : std::as_const(held)) bus.send(eventMessage(key, false));
      bus.send(QDBusMessage::createMethodCall(service, session, "org.freedesktop.portal.Session", "Close"));
    }
    card.hint(text);
    deleteLater();
  }
};

inline bool edit(QWidget *parent, const QString& path) {
  Editor dialog(parent, path);
  if (!dialog.exec()) return false;
  QSettings settings;
  settings.beginGroup(path);
  settings.setValue("title", dialog.name->text().trimmed());
  settings.setValue("steps", dialog.rows);
  settings.setValue("repeat", dialog.repeat->value());
  settings.setValue("ignore", dialog.ignore->isChecked());
  return true;
}

inline void addRow(QVBoxLayout *v, QString id, bool live) {
  const QString path = "macros/" + id;
  ui::Card card(v, QSettings().value(path + "/title").toString());
  auto *key = card.add(new QKeySequenceEdit);
  key->setMaximumSequenceLength(1);
  key->setClearButtonEnabled(true);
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
    QObject::connect(key, &QKeySequenceEdit::editingFinished, card.box, [=] {
      auto seq = key->keySequence();
      if (seq.isEmpty() || accel->shortcut(action).contains(seq) || KGlobalAccel::isGlobalShortcutAvailable(seq))
        accel->setShortcut(action, seq.isEmpty() ? QList<QKeySequence>{} : QList<QKeySequence>{seq},
                           KGlobalAccel::NoAutoloading);
      key->setKeySequence(accel->shortcut(action).value(0));
      card.hint(key->keySequence() != seq ? "快捷键不可用" : (seq.isEmpty() ? "已解绑" : "已绑定"));
    });
  }
  QObject::connect(modify, &QPushButton::clicked, card.box, [=] {
    if (edit(card.box, path)) {
      card.title->setText(QSettings().value(path + "/title").toString());
      action->setText(card.title->text());
    }
  });
  QObject::connect(remove, &QPushButton::clicked, card.box, [=] {
    if (QMessageBox::question(card.box, "删除宏", "确定删除这个宏和快捷键？") != QMessageBox::Yes) return;
    if (live) KGlobalAccel::self()->removeAllShortcuts(action);
    QSettings().remove(path);
    card.box->deleteLater();
  });
  QObject::connect(action, &QAction::triggered, play, &QPushButton::click);
  QObject::connect(play, &QPushButton::clicked, card.box, [=] {
    if (auto *running = card.box->window()->findChild<Player*>()) {
      if (running->parent() == card.box) running->finish("已停止");
      else card.hint("请先停止其他宏");
      return;
    }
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
  ui::Card header(v, "自定义宏", "快捷键编辑后自动绑定。回放需桌面授权，按同一快捷键可停止。");
  auto *create = header.add(new QPushButton("添加宏"));
  auto *list = ui::column();
  v->addLayout(list);
  QSettings settings;
  settings.beginGroup("macros");
  for (const auto& id : settings.childGroups()) addRow(list, id, live);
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
  record->click();
  for (auto type : {QEvent::KeyPress, QEvent::KeyRelease}) {
    QKeyEvent event(type, Qt::Key_A, Qt::NoModifier, 38, 'a', 0, "a");
    QApplication::sendEvent(record, &event);
  }
  record->click();
  buttons->button(QDialogButtonBox::Save)->click();
  auto recorded = parse(editor.rows);
  if (editor.result() != QDialog::Accepted || recorded.size() != 2 || recorded.first().code != 30)
    return false;
  QVariantMap down{{"key", 30}, {"down", true}, {"delay", 0}};
  QVariantMap up{{"key", 30}, {"down", false}, {"delay", 55}};
  auto pair = parse({down, up});
  return pair.size() == 2 && pair.last().delay == 55 && parse({down}).isEmpty() &&
         parse({up, down}).isEmpty() && parse({down, down, up}).isEmpty();
}


inline void addMacros(QVBoxLayout *v) {
  auto *hint = ui::label("通过 KDE 注册全局快捷键。工具箱驻留时生效，清空组合键并保存即可解绑。", "sub");
  hint->setWordWrap(true);
  v->addWidget(hint);
  const bool live = !QCoreApplication::arguments().contains("--self-test") &&
                    qEnvironmentVariable("XDG_CURRENT_DESKTOP").contains("KDE");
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

namespace automation {
enum Trigger { Manual, Startup, Plugged, Unplugged, Below, Above, Clock, MoreScreens, FewerScreens };
inline const QStringList triggers{"手动运行", "工具箱启动", "接通电源", "断开电源", "电量降至",
                                  "电量升至", "每天定时", "显示器数量增加", "显示器数量减少"};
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
    {"等待 1 秒", "delay"}, {"显示主窗口", "show"}};

struct Sample {
  std::optional<bool> ac;
  int battery, screens;
  QTime clock;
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
  return matches(rule, ac, dc) && !matches(rule, dc, dc);
}

class Rules final : public QObject {
  QSettings &settings;
  ui::Card header;
  QComboBox *selector;
  QVariantList rules;
  std::optional<Sample> previous;
  QProcess process;
  struct Job { QString name; QStringList commands; };
  QList<Job> queue;

  void populate(int selected) {
    selector->clear();
    for (auto &item : rules) {
      auto rule = item.toMap();
      auto text = rule.value("name").toString();
      const int kind = rule.value("trigger").toInt();
      text += "  ·  " + triggers.value(kind);
      if (kind == Above || kind == Below) text += rule.value("battery").toString() + "%";
      if (kind == Clock) text += rule.value("time").toTime().toString("HH:mm");
      if (!rule.value("enabled").toBool()) text += "  ·  已停用";
      selector->addItem(text);
    }
    selector->setCurrentIndex(qMin(selected, selector->count() - 1));
  }

  void save(int selected) {
    settings.setValue("automation/rules", rules);
    settings.sync();
    populate(selected);
    header.hint(settings.status() == QSettings::NoError ? "已保存，自动触发需要工具箱驻留。" : "设置写入失败");
  }

  void edit(int index) {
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
    trigger->setCurrentIndex(rule.value("trigger", 0).toInt());
    form->addRow("触发条件", trigger);
    auto *battery = new QSpinBox;
    battery->setRange(0, 100);
    battery->setSuffix("%");
    battery->setValue(rule.value("battery", 20).toInt());
    form->addRow("电量", battery);
    auto *time = new QTimeEdit(rule.value("time", QTime(9, 0)).toTime());
    time->setDisplayFormat("HH:mm");
    form->addRow("本地时间", time);
    auto showOptions = [=](int kind) {
      form->setRowVisible(battery, kind == Below || kind == Above);
      form->setRowVisible(time, kind == Clock);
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
    auto append = [=](int i) {
      auto *item = new QListWidgetItem(choice->itemText(i), list);
      item->setData(Qt::UserRole, choice->itemData(i));
      list->setCurrentItem(item);
    };
    for (const auto &command : rule.value("steps").toStringList()) {
      const int i = choice->findData(command);
      if (i >= 0) append(i);
    }
    connect(add, &QPushButton::clicked, &dialog, [=] { append(choice->currentIndex()); });
    connect(remove, &QPushButton::clicked, &dialog, [=] { delete list->takeItem(list->currentRow()); });
    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Save | QDialogButtonBox::Cancel);
    form->addRow(buttons);
    auto validate = [=] {
      buttons->button(QDialogButtonBox::Save)->setEnabled(!name->text().trimmed().isEmpty() && list->count() > 0);
    };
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
                        {"steps", commands}};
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
    auto command = job.commands.takeFirst();
    for (auto step : steps) {
      if (command != step.command) continue;
      header.hint(job.name + " · " + step.name);
      if (command == "show") {
        auto *window = header.box->window();
        window->showNormal();
        window->raise();
        window->activateWindow();
      }
      if (command == "show" || command == "delay")
        QTimer::singleShot(command == "delay" ? 1000 : 0, this, [this] { next(); });
      else
        process.start("/usr/bin/llt", command.split(' '));
      return;
    }
    next("未知动作");
  }

  void run(const QVariantMap &rule) {
    queue.append(Job{rule.value("name").toString(), rule.value("steps").toStringList()});
    if (queue.size() == 1) next();
  }

 public:
  Rules(QVBoxLayout *v, QSettings &prefs)
      : QObject(v), settings(prefs), header(v, "自动化规则", "工具箱驻留时按刷新间隔检测，条件发生变化后依次执行。"),
        selector(new QComboBox), rules(settings.value("automation/rules").toList()) {
    auto *create = header.add(new QPushButton("添加规则"));
    connect(create, &QPushButton::clicked, this, [this] { edit(-1); });
    auto *row = new QHBoxLayout;
    v->addLayout(row);
    selector->setPlaceholderText("尚无规则");
    selector->setAccessibleName("自动化规则");
    row->addWidget(selector, 1);
    auto *start = new QPushButton("运行");
    auto *change = new QPushButton("编辑");
    auto *remove = new QPushButton("删除");
    for (auto *button : {start, change, remove}) {
      row->addWidget(button);
      button->setEnabled(false);
      connect(selector, &QComboBox::currentIndexChanged, button, [button](int i) { button->setEnabled(i >= 0); });
    }
    populate(0);
    connect(start, &QPushButton::clicked, this, [this] { run(rules.value(selector->currentIndex()).toMap()); });
    connect(change, &QPushButton::clicked, this, [this] { edit(selector->currentIndex()); });
    connect(remove, &QPushButton::clicked, this, [this] {
      int i = selector->currentIndex();
      rules.removeAt(i);
      save(i);
    });
    connect(&process, &QProcess::finished, this, [this](int rc, QProcess::ExitStatus status) {
      auto error = QString::fromUtf8(process.readAllStandardError()).trimmed();
      if (!rc && status == QProcess::NormalExit) next();
      else next(error.isEmpty() ? QString("动作失败") : error);
    });
    connect(&process, &QProcess::errorOccurred, this, [this](auto error) {
      if (error == QProcess::FailedToStart) next(process.errorString());
    });
    v->addWidget(ui::label("系统服务", "group"));
  }

  void sample(const llt::SystemSnapshot &s) {
    const auto now = QTime::currentTime();
    Sample current{s.battery.ac_online, s.battery.capacity_pct, int(QGuiApplication::screens().size()),
                   QTime(now.hour(), now.minute())};
    for (const auto &item : rules) {
      auto rule = item.toMap();
      if (rule.value("enabled").toBool() && matches(rule, previous, current)) run(rule);
    }
    previous = current;
  }
};
}  // namespace automation

inline auto addSessionRules(QVBoxLayout *v, QSettings &settings, bool test) {
  auto *rules = new automation::Rules(v, settings);
  return [rules, test](const llt::SystemSnapshot &snapshot) {
    if (!test) rules->sample(snapshot);
  };
}
