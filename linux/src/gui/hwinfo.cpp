#include "llt/types.hpp"
#include "widgets.hpp"
#include <QDir>
#include <QFileInfo>
#include <QLockFile>
#include <QMessageBox>
#include <QProcess>
#include <QSettings>
#include <QStandardPaths>
#include <QTemporaryFile>
#include <QTimer>
#include <cmath>
#include <functional>
#include <unistd.h>

namespace {
// Same HKCU subtree and value types as HWiNFOIntegration.SetSensorValuesAsync.
const QString group =
    QStringLiteral("HKEY_CURRENT_USER\\Software\\HWiNFO64\\Sensors\\Custom\\Lenovo Legion Toolkit");
const QString header = QStringLiteral("Windows Registry Editor Version 5.00\r\n\r\n");
const QString clearGroup = "[-" + group + "]\r\n\r\n";

QString readings(const llt::SystemSnapshot& snapshot) {
  QString data;
  auto add = [&](QString key, QString name, QString value) {
    data += "[" + group + "\\" + key + "]\r\n\"Name\"=\"" + name + "\"\r\n\"Value\"=" + value + "\r\n\r\n";
  };
  bool cpu = false, gpu = false;
  int system = 0;
  for (const auto& fan : snapshot.thermals.fans) {
    if (fan.rpm < 0) continue;
    auto id = ui::str(fan.hwmon_name + " " + fan.label).toLower();
    QString value = QString("dword:%1").arg(fan.rpm, 8, 16, QChar('0'));
    if (!gpu && (id.contains("gpu") || id.contains("nvidia") || id.contains("nouveau"))) {
      add("Fan1", "GPU Fan", value);
      gpu = true;
    } else if (!cpu && id.contains("cpu")) {
      add("Fan0", "CPU Fan", value);
      cpu = true;
    } else {
      ++system;
      add(QString("Fan%1").arg(system + 1), QString("System Fan %1").arg(system), value);
    }
  }
  const auto& b = snapshot.battery;
  const auto temp = b.present && b.has_temp && std::isfinite(b.temp_celsius)
                        ? QString::number(b.temp_celsius, 'f', 1)
                        : QString{};
  add("Temp0", "Battery Temperature", "\"" + temp + "\"");
  return data;
}

QByteArray regFile(const QString& body) {
  // The Debian target is amd64. Wine reg import expects UTF-16LE with a BOM.
  const QString text = QChar(0xfeff) + header + body;
  return QByteArray(reinterpret_cast<const char*>(text.utf16()), text.size() * 2);
}

class Publisher final : public QObject {
  const QString prefix = QDir::cleanPath(qEnvironmentVariable("WINEPREFIX", QDir::homePath() + "/.wine"));
  const QString wine = QStandardPaths::findExecutable("wine");
  QLockFile lock{prefix + "/.legion-toolkit-hwinfo.lock"};
  ui::Card card;
  ui::Toggle* toggle;
  QSettings& settings;
  QProcess process;
  QTimer timeout;
  QTemporaryFile file{prefix + "/drive_c/llt-hwinfo-XXXXXX.reg"};
  QString sent, pending;
  bool dirty = false, clearing = false, stopping = false;

  bool valid() const {
    if (!getuid() || !geteuid() || !QDir::isAbsolutePath(prefix) || wine.isEmpty()) return false;
    const QFileInfo root(prefix), drive(prefix + "/drive_c"), user(prefix + "/user.reg"),
        system(prefix + "/system.reg");
    for (const auto& f : {root, drive, user, system})
      if (!f.exists() || f.ownerId() != geteuid() || f.isSymLink() ||
          (f.permissions() & (QFile::WriteGroup | QFile::WriteOther)))
        return false;
    return root.isDir() && drive.isDir() && drive.isWritable() && user.isFile() && system.isFile();
  }
  void fail(QString text) {
    sent.clear();
    toggle->setChecked(false);
    settings.remove("integrations/hwinfoPrefix");
    card.hint(text);
    if (lock.isLocked()) lock.unlock();
  }
  bool write(QString body) {
    if (!valid() || (!lock.isLocked() && !lock.tryLock(0))) return false;
    if (!file.open()) return false;
    auto bytes = regFile(body);
    bool ok = file.resize(0) && file.seek(0) && file.write(bytes) == bytes.size() && file.flush();
    file.close();
    if (!ok) return false;
    process.start(wine, {"reg.exe", "import", "C:\\" + QFileInfo(file.fileName()).fileName()});
    timeout.start(20000);
    return true;
  }
  void clear() {
    if (process.state() != QProcess::NotRunning || clearing) return;
    if (!dirty) {
      if (lock.isLocked()) lock.unlock();
      return;
    }
    clearing = true;
    toggle->setEnabled(false);
    if (!write(clearGroup)) complete(false);
  }
  void complete(bool ok) {
    timeout.stop();
    if (stopping) return;
    if (clearing) {
      clearing = false;
      toggle->setEnabled(true);
      dirty = !ok;
      sent.clear();
      if (lock.isLocked()) lock.unlock();
      card.hint(ok ? "已停止共享，已清除 Wine 中的工具箱分组。" : "无法确认已清除 Wine 中的工具箱分组。");
    } else if (!ok) {
      fail("Wine 登记失败，请检查前缀和 HWiNFO 自定义传感器。");
    } else {
      sent = pending;
      card.hint("已写入 Wine 当前用户注册表 · " + prefix);
      if (!toggle->isChecked()) clear();
    }
  }

 public:
  Publisher(QVBoxLayout* layout, QSettings& config, bool test)
      : QObject(layout->parentWidget()),
        card(layout, "HWiNFO64", "共享 CPU、GPU、系统风扇转速和电池温度。"),
        toggle(card.add(new ui::Toggle("HWiNFO64"))),
        settings(config) {
    card.icon(35);
    card.callout("ⓘ 更改此选项后可能需要重新启动 HWiNFO64。");
    if (test || qEnvironmentVariableIsSet("LLT_SYSFS_ROOT") || qEnvironmentVariableIsSet("LLT_SOCKET_PATH") ||
        !valid()) {
      toggle->setEnabled(false);
      card.hint("需要普通用户的现有 Wine 前缀和 wine 命令。");
      return;
    }
    auto env = QProcessEnvironment::systemEnvironment();
    env.insert("WINEPREFIX", prefix);
    process.setProcessEnvironment(env);
    process.setStandardErrorFile(QProcess::nullDevice());
    process.setStandardOutputFile(QProcess::nullDevice());
    toggle->setChecked(config.value("integrations/hwinfoPrefix").toString() == prefix);
    connect(toggle, &QCheckBox::clicked, this, [this](bool on) {
      if (!on) {
        settings.remove("integrations/hwinfoPrefix");
        clear();
        return;
      }
      toggle->setChecked(false);
      if (QMessageBox::question(card.box, "HWiNFO64",
                                "将通过 Wine 更新当前用户的 HWiNFO64 自定义传感器。将替换 Lenovo Legion Toolkit "
                                "分组，关闭或正常退出时清除此分组。继续吗？\n" +
                                    prefix,
                                QMessageBox::Yes | QMessageBox::No, QMessageBox::No) != QMessageBox::Yes)
        return;
      settings.setValue("integrations/hwinfoPrefix", prefix);
      toggle->setChecked(true);
      card.hint("等待传感器刷新。");
    });
    timeout.setSingleShot(true);
    connect(&timeout, &QTimer::timeout, &process, &QProcess::kill);
    connect(&process, &QProcess::errorOccurred, this, [this](QProcess::ProcessError e) {
      if (e == QProcess::FailedToStart) complete(false);
    });
    connect(&process, &QProcess::finished, this,
            [this](int code, QProcess::ExitStatus status) { complete(!code && status == QProcess::NormalExit); });
    connect(qApp, &QCoreApplication::aboutToQuit, this, [this] {
      if (!dirty || !lock.isLocked()) return;
      stopping = true;
      if (process.state() != QProcess::NotRunning && !process.waitForFinished(2000)) {
        process.kill();
        process.waitForFinished(500);
      }
      if (process.state() == QProcess::NotRunning && write(clearGroup)) process.waitForFinished(3000);
    });
  }
  void refresh(const llt::SystemSnapshot& snapshot) {
    if (!toggle->isChecked() || clearing || stopping || process.state() != QProcess::NotRunning) return;
    pending = readings(snapshot);
    if (sent == pending) return;
    bool reset = sent.isEmpty() || sent.count("\\Fan") != pending.count("\\Fan") ||
                 sent.contains("\\Fan0]") != pending.contains("\\Fan0]") ||
                 sent.contains("\\Fan1]") != pending.contains("\\Fan1]");
    if (write((reset ? clearGroup : QString{}) + pending))
      dirty = true;
    else
      fail("无法访问 Wine 前缀或已有工具箱实例正在共享。");
  }
};
}  // namespace

std::function<void(const llt::SystemSnapshot&)> addHwinfo(QVBoxLayout* layout, QSettings& settings, bool test) {
  auto* p = new Publisher(layout, settings, test);
  return [p](const llt::SystemSnapshot& snapshot) { p->refresh(snapshot); };
}

bool hwinfoSelfTest() {
  llt::SystemSnapshot snapshot;
  snapshot.battery.present = snapshot.battery.has_temp = true;
  snapshot.battery.temp_celsius = 32.5;
  for (auto name : {"GPU Fan", "CPU Fan", "PCH Fan"}) {
    llt::FanReading f;
    f.label = name;
    f.rpm = 1500;
    snapshot.thermals.fans.push_back(f);
  }
  auto data = readings(snapshot);
  return data.contains("\\Fan0]\r\n\"Name\"=\"CPU Fan\"") && data.contains("\\Fan1]\r\n\"Name\"=\"GPU Fan\"") &&
         data.contains("\\Fan2]\r\n\"Name\"=\"System Fan 1\"") && data.contains("\"Value\"=dword:000005dc") &&
         data.contains("\"Value\"=\"32.5\"") && regFile(data).startsWith(QByteArray::fromHex("fffe5700"));
}
