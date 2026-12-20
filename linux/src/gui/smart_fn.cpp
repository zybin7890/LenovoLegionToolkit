#include "llt/controller.hpp"
#include "widgets.hpp"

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

// Only query the current modifier mask. Never inspect key codes or record key events.
class SmartFn final : public QObject {
  ui::Card card;
  QComboBox* mode;
  const bool foregroundOnly;
  QString description;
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
    if (foregroundOnly && !QApplication::activeWindow()) return setHeld(false);
    setHeld(modifierHeld(mode->currentIndex(), QGuiApplication::queryKeyboardModifiers()));
  }

  void hint(QString message) {
    QMetaObject::invokeMethod(this, [this, message] { card.hint(message); }, Qt::QueuedConnection);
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
      : QObject(row.box), card(row), mode(row.add(new QComboBox)),
        foregroundOnly(QGuiApplication::platformName().startsWith("wayland")) {
    mode->addItems({"关闭", "Alt", "Alt、Ctrl 或 Shift"});
    mode->setMinimumWidth(176);
    mode->setCurrentIndex(qBound(0, settings.value("keys/smartFn", 0).toInt(), 2));
    if (test || qEnvironmentVariableIsSet("LLT_SYSFS_ROOT") || qEnvironmentVariableIsSet("LLT_PROC_ROOT") ||
        qEnvironmentVariableIsSet("LLT_SOCKET_PATH")) {
      mode->setEnabled(false);
      card.hint("隔离环境中不切换 Fn 锁。");
      return;
    }
    if (!foregroundOnly && QGuiApplication::platformName() != "xcb") {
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
    if (foregroundOnly) description += "Wayland 下仅在工具箱位于前台时生效。";
    card.hint(description);
    connect(&poll, &QTimer::timeout, this, &SmartFn::sample);
    connect(qApp, &QCoreApplication::aboutToQuit, this, &SmartFn::shutdown);
    connect(qApp, &QGuiApplication::applicationStateChanged, this, [this](Qt::ApplicationState state) {
      if (foregroundOnly && state != Qt::ApplicationActive) setHeld(false);
    });
    auto configure = [this](int index) {
      poll.stop();
      setHeld(false);
      if (!index) return;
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
         modifierHeld(2, Qt::AltModifier | Qt::ShiftModifier) && !modifierHeld(2, Qt::MetaModifier);
}
