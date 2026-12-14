#pragma once
#include "widgets.hpp"
#include <KGlobalAccel>
#include <QAction>
#include <QKeySequenceEdit>
#include <QProcess>
#include <QStandardPaths>
#include <QSystemTrayIcon>

inline void addMacros(QVBoxLayout *v) {
  auto *hint = ui::label("通过 KDE 注册全局快捷键。工具箱驻留时生效，清空组合键并保存即可解绑。", "sub");
  hint->setWordWrap(true);
  v->addWidget(hint);
  const bool live = !QCoreApplication::arguments().contains("--self-test") &&
                    qEnvironmentVariable("XDG_CURRENT_DESKTOP").contains("KDE");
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
