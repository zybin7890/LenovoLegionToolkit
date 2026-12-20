#include "llt/controller.hpp"
#include "llt/ipc.hpp"
#include "widgets.hpp"

#include <QJsonDocument>
#include <QJsonObject>
#include <QSettings>
#include <QTimer>
#include <chrono>
#include <condition_variable>
#include <mutex>
#include <thread>

namespace {
using namespace std::chrono_literals;

bool modifierHeld(int mode, Qt::KeyboardModifiers keys) {
  return (mode == 1 && keys.testFlag(Qt::AltModifier)) ||
         (mode == 2 && (keys & (Qt::AltModifier | Qt::ControlModifier | Qt::ShiftModifier)));
}

// Mirrors SmartFnLockController: tracks modifier mask via daemon evdev globally on
// Wayland/X11 when available, falling back cleanly to Qt modifier polling otherwise.
class SmartFn final : public QObject {
  ui::Card card;
  QComboBox* mode;
  const bool wayland;
  bool daemonGlobal = false;
  QString description;
  llt::IpcClient ipc;
  QTimer poll;
  std::mutex mutex;
  std::condition_variable changed;
  bool held = false;
  bool stopping = false;
  unsigned revision = 0;
  std::thread worker;

  void setHeld(bool next) {
    std::lock_guard lock(mutex);
    if (held == next || stopping) return;
    held = next;
    ++revision;
    changed.notify_one();
  }

  void sample() {
    if (daemonGlobal) return;
    if (wayland && !QApplication::activeWindow()) return setHeld(false);
    setHeld(modifierHeld(mode->currentIndex(), QGuiApplication::queryKeyboardModifiers()));
  }

  void hint(QString message) {
    QMetaObject::invokeMethod(this, [this, message] { card.hint(message); }, Qt::QueuedConnection);
  }

  void applyDaemonMode(int index) {
    const auto resp = ipc.send_raw("SET_SMART_FN " + std::to_string(index));
    if (!resp) {
      daemonGlobal = false;
      card.hint("守护进程不可用，无法启用全局 Smart Fn：" + ui::str(resp.error()));
      return;
    }
    const auto doc = QJsonDocument::fromJson(QByteArray::fromStdString(*resp));
    const auto obj = doc.object();
    if (!obj.value("ok").toBool()) {
      daemonGlobal = false;
      card.hint("守护进程拒绝 Smart Fn 设置：" + obj.value("error").toString());
      return;
    }
    const bool avail = obj.value("evdev_available").toBool();
    const int devCount = obj.value("evdev_devices").toInt();
    if (index == 0) {
      card.hint(avail ? QString("已关闭（全局 evdev 就绪，检测到 %1 个键盘设备）。").arg(devCount)
                      : QString("已关闭（evdev 不可用：%1）。").arg(obj.value("evdev_error").toString()));
    } else if (avail) {
      card.hint(index == 3
                    ? QString("全局轻按 Alt 切换 Fn 锁已启用（守护进程 evdev，%1 个设备，Wayland/X11 均生效）。")
                          .arg(devCount)
                    : QString("全局按住 180 ms 临时关闭 Fn 锁已启用（守护进程 evdev，%1 个设备，Wayland/X11 均生效）。")
                          .arg(devCount));
    } else {
      card.hint(QString("守护进程未检测到可读键盘 evdev 设备（%1），请检查 /dev/input 权限。")
                    .arg(obj.value("evdev_error").toString()));
    }
  }

  void run() {
    llt::LegionController controller;
    llt::SysfsBackend sysfs;
    std::unique_lock lock(mutex);
    while (!stopping) {
      changed.wait(lock, [this] { return held || stopping; });
      if (stopping) break;
      const auto press = revision;
      auto released = [this, press] { return revision != press || stopping; };
      if (changed.wait_for(lock, 180ms, released)) continue;

      lock.unlock();
      auto original = sysfs.read_switches().fn_lock;
      lock.lock();
      if (released()) continue;
      if (!original.value_or(false)) {
        if (!original) hint("无法读取 Fn 锁状态，未更改设置。");
        changed.wait(lock, released);
        continue;
      }
      lock.unlock();
      auto result = controller.set_hardware_switch(llt::HardwareSwitch::FnLock, false);
      std::this_thread::sleep_for(150ms);
      auto current = sysfs.read_switches().fn_lock;
      // If a request timed out, read back before deciding who must restore it.
      const bool restore = result.has_value() || current == false;
      if (!result) hint("临时切换失败 · " + ui::str(result.error()));
      else if (current == false) hint("Fn 锁已临时关闭，松开修饰键后恢复。");
      else hint("未能确认 Fn 锁已关闭。");

      lock.lock();
      changed.wait(lock, released);
      if (!restore) continue;
      lock.unlock();
      if (sysfs.read_switches().fn_lock != true) {
        auto restored = controller.set_hardware_switch(llt::HardwareSwitch::FnLock, true);
        std::this_thread::sleep_for(150ms);
        if (!restored || sysfs.read_switches().fn_lock != true) {
          hint("未能确认已恢复，请检查 Fn 锁。");
          lock.lock();
          continue;
        }
      }
      hint(description);
      lock.lock();
    }
  }

  void shutdown() {
    poll.stop();
    {
      std::lock_guard lock(mutex);
      stopping = true;
      changed.notify_one();
    }
    if (worker.joinable()) worker.join();
  }

 public:
  SmartFn(ui::Card row, QSettings& settings, bool test)
      : QObject(row.box),
        card(row),
        mode(row.add(new QComboBox)),
        wayland(QGuiApplication::platformName().startsWith("wayland")) {
    mode->addItems({"关闭", "Alt（按住）", "Alt、Ctrl 或 Shift（按住）", "轻按 Alt 切换"});
    mode->setMinimumWidth(210);
    mode->setCurrentIndex(qBound(0, settings.value("keys/smartFn", 0).toInt(), 3));
    if (test || qEnvironmentVariableIsSet("LLT_SYSFS_ROOT") || qEnvironmentVariableIsSet("LLT_PROC_ROOT") ||
        qEnvironmentVariableIsSet("LLT_SOCKET_PATH")) {
      mode->setEnabled(false);
      card.hint("隔离环境中不切换 Fn 锁。");
      return;
    }

    // Check whether the daemon exposes global evdev Smart Fn tracking (works on Wayland & X11).
    QString evdevReason;
    if (const auto status = ipc.send_raw("GET_SMART_FN"); status.has_value()) {
      const auto obj = QJsonDocument::fromJson(QByteArray::fromStdString(*status)).object();
      if (obj.value("ok").toBool()) {
        if (obj.value("evdev_available").toBool()) {
          daemonGlobal = true;
        } else {
          evdevReason = obj.value("evdev_error").toString();
        }
      }
    }

    if (daemonGlobal) {
      connect(qApp, &QCoreApplication::aboutToQuit, this, &SmartFn::shutdown);
      connect(mode, &QComboBox::currentIndexChanged, this, [this, &settings](int index) {
        settings.setValue("keys/smartFn", index);
        applyDaemonMode(index);
      });
      applyDaemonMode(mode->currentIndex());
      return;
    }

    // Fallback: Qt modifier polling (X11 global, Wayland foreground-only).
    if (!wayland && QGuiApplication::platformName() != "xcb") {
      mode->setEnabled(false);
      card.hint("当前桌面不支持查询修饰键。");
      return;
    }
    if (!llt::SysfsBackend().read_switches().fn_lock.has_value()) {
      mode->setEnabled(false);
      card.hint("未检测到可读取的 Fn 锁接口。");
      return;
    }
    description = "按住修饰键 180 毫秒后临时关闭 Fn 锁，松开后恢复。";
    if (wayland) {
      description += evdevReason.isEmpty()
                         ? "守护进程 evdev 不可用，Wayland 下仅在工具箱位于前台时生效。"
                         : QString("守护进程 evdev 不可用（%1），Wayland 下仅前台生效。").arg(evdevReason);
    }
    card.hint(description);
    connect(&poll, &QTimer::timeout, this, &SmartFn::sample);
    connect(qApp, &QCoreApplication::aboutToQuit, this, &SmartFn::shutdown);
    connect(qApp, &QGuiApplication::applicationStateChanged, this, [this](Qt::ApplicationState state) {
      if (wayland && state != Qt::ApplicationActive) setHeld(false);
    });
    auto configure = [this](int index) {
      poll.stop();
      setHeld(false);
      if (index == 0) return;
      if (index == 3) {
        card.hint("轻按 Alt 切换模式需要守护进程 evdev 权限。");
        return;
      }
      if (!worker.joinable()) worker = std::thread(&SmartFn::run, this);
      poll.start(25);
    };
    connect(mode, &QComboBox::currentIndexChanged, this, [configure, &settings](int index) {
      settings.setValue("keys/smartFn", index);
      configure(index);
    });
    configure(mode->currentIndex());
  }

  ~SmartFn() override { shutdown(); }
};
}  // namespace

void addSmartFn(QVBoxLayout* page, QSettings& settings, bool test) {
  ui::Card row(page, "智能 Fn 锁定");
  row.icon(2);
  new SmartFn(row, settings, test);
}

bool smartFnSelfTest() {
  return !modifierHeld(0, Qt::AltModifier) && modifierHeld(1, Qt::AltModifier) &&
         !modifierHeld(1, Qt::ControlModifier | Qt::ShiftModifier) &&
         modifierHeld(2, Qt::ControlModifier) && modifierHeld(2, Qt::ShiftModifier) &&
         modifierHeld(2, Qt::AltModifier | Qt::ShiftModifier) && !modifierHeld(2, Qt::MetaModifier) &&
         llt::is_valid_smart_fn_mode(0) && llt::is_valid_smart_fn_mode(3) &&
         !llt::is_valid_smart_fn_mode(4);
}
