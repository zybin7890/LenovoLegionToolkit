#include "widgets.hpp"
#include <QCryptographicHash>
#include <QDateTime>
#include <QDir>
#include <QFileDialog>
#include <QMessageBox>
#include <QRegularExpression>
#include <QSaveFile>
#include <QSettings>
#include <QTemporaryDir>
#include <QTime>
#include <optional>

bool validMacroBackup(const QVariantList&);
bool validActionBackup(const QString&);
bool validLampBackup(const QByteArray&);
namespace {
using Values = QMap<QString, QVariant>;
const QByteArray marker = "; Lenovo Legion Toolkit Debian v1 ";
constexpr int limit = 8 * 1024 * 1024;
bool localOnly(QString key) {
  static const QStringList keys{
      "power/boot",     "power/unplugged", "power/nightOwned",          "power/nightDate",
      "power/lastMode", "updates/last",    "integrations/hwinfoPrefix", "windowGeometry"};
  return keys.contains(key) || key.startsWith("gpu/");
}
bool valid(QString key, QVariant v) {
  static const QStringList flags{"compact",
                                 "dark",
                                 "remember",
                                 "macroEnabled",
                                 "minimizeTray",
                                 "lockSize",
                                 "onTop",
                                 "sensors",
                                 "tray",
                                 "automation/enabled",
                                 "power/night",
                                 "power/restore",
                                 "power/map",
                                 "power/resetCounter",
                                 "desktop/notifications",
                                 "desktop/osd",
                                 "desktop/log",
                                 "display/sync",
                                 "integrations/share"};
  static const QMap<QString, int> bounds{{"themeMode", 2},      {"accentMode", 2},      {"dim", 100},
                                         {"blur", 50},          {"stretch", 3},         {"seconds", 60},
                                         {"keys/smartFn", 3},   {"desktop/corner", 3},  {"updates/period", 3},
                                         {"updates/source", 1}, {"updates/channel", 2}, {"lighting/last", 6}};
  if (flags.contains(key)) return QStringList{"true", "false", "0", "1"}.contains(v.toString());
  if (bounds.contains(key)) {
    bool ok = false;
    int n = v.toInt(&ok);
    return ok && n >= ((key == "seconds" || key == "lighting/last") ? 1 : 0) && n <= bounds[key];
  }
  if (key == "power/start" || key == "power/end") return v.toTime().isValid();
  if (key == "accentColor") return QColor(v.toString()).isValid();
  if (key == "wallpaper") return v.toString().size() < 4096;
  if (key == "excludedHz") {
    for (auto s : v.toStringList())
      if (s.toInt() < 1 || s.toInt() > 2000) return false;
    return true;
  }
  if (key == "lighting/lampArray") return validLampBackup(v.toByteArray());
  if (key.startsWith("lighting/profile")) {
    auto colors = v.toStringList();
    if (colors.size() != 4) return false;
    for (auto c : colors)
      if (!QColor(c).isValid()) return false;
    return true;
  }
  if (key == "automation/rules") {
    if (v.metaType().id() != QMetaType::QVariantList) return false;
    for (auto row : v.toList()) {
      auto rule = row.toMap();
      for (const auto& command : rule.value("steps").toStringList())
        if (!validActionBackup(command)) return false;
      bool ok = false;
      int trigger = rule.value("trigger").toInt(&ok);
      if (!ok || trigger < 0 || trigger > 18 || rule.value("steps").toStringList().isEmpty() ||
          rule.value("name").toString().trimmed().isEmpty())
        return false;
    }
    return true;
  }
  if (key.startsWith("macros/")) {
    auto field = key.section('/', -1);
    if (field == "steps") return validMacroBackup(v.toList());
    if (field == "repeat") return v.toInt() >= 1 && v.toInt() <= 100;
    if (field == "source") return v.toInt() >= 0 && v.toInt() <= 2;
    return field == "title" || field == "ignore";
  }
  return false;
}

Values values(QSettings& config) {
  Values result;
  for (auto k : config.allKeys())
    if (!localOnly(k)) result.insert(k, config.value(k));
  return result;
}
bool writeFile(QString path, QByteArray bytes) {
  QSaveFile file(path);
  return file.open(QIODevice::WriteOnly) && file.setPermissions(QFile::ReadOwner | QFile::WriteOwner) &&
         file.write(bytes) == bytes.size() && file.commit();
}
QByteArray readFile(QString path) {
  QFile file(path);
  if (!file.open(QIODevice::ReadOnly) || file.size() > limit) return {};
  return file.read(limit + 1);
}
QByteArray ini(const Values& entries) {
  QTemporaryDir scratch;
  if (!scratch.isValid()) return {};
  QSettings settings(scratch.filePath("data.ini"), QSettings::IniFormat);
  for (auto it = entries.cbegin(); it != entries.cend(); ++it) settings.setValue(it.key(), it.value());
  settings.sync();
  if (settings.status() != QSettings::NoError) return {};
  return readFile(settings.fileName());
}
QByteArray pack(const Values& entries) {
  auto body = ini(entries);
  if (body.isEmpty() || body.size() + 128 > limit) return {};
  return marker + QCryptographicHash::hash(body, QCryptographicHash::Sha256).toHex() + '\n' + body;
}
std::optional<Values> parse(QByteArray bytes, bool legacy) {
  if (bytes.isEmpty() || bytes.size() > limit || bytes.contains('\0')) return {};
  if (bytes.startsWith(marker)) {
    auto index = bytes.indexOf('\n');
    if (index != marker.size() + 64) return {};
    auto body = bytes.mid(index + 1);
    if (bytes.mid(marker.size(), 64) != QCryptographicHash::hash(body, QCryptographicHash::Sha256).toHex())
      return {};
    bytes = body;
  } else if (!legacy || !bytes.startsWith('['))
    return {};
  QTemporaryDir tmp;
  if (!tmp.isValid() || !writeFile(tmp.filePath("data.ini"), bytes)) return {};
  QSettings incoming(tmp.filePath("data.ini"), QSettings::IniFormat);
  auto result = values(incoming);
  if (result.isEmpty() || incoming.status() != QSettings::NoError) return {};
  for (auto it = result.cbegin(); it != result.cend(); ++it)
    if (!valid(it.key(), it.value())) return {};
  return result;
}

enum class Outcome { Done, Failed, Restored, RecoveryRequired };
template <class Verify>
Outcome replaceFile(QString path, QString backup, const QByteArray& next, Verify verify) {
  if (next.isEmpty() || QFileInfo::exists(backup)) return Outcome::Failed;
  auto old = readFile(path);
  if (old.isEmpty() && QFileInfo(path).size() != 0) return Outcome::Failed;
  if (!writeFile(backup, old) || readFile(backup) != old || !writeFile(path, next)) return Outcome::Failed;
  if (verify(readFile(path), next)) return Outcome::Done;
  return writeFile(path, old) && readFile(path) == old ? Outcome::Restored : Outcome::RecoveryRequired;
}

QString summary(const Values& old, const Values& incoming) {
  int added = 0, removed = 0, changed = 0, macros = 0;
  for (auto k : incoming.keys()) {
    if (!old.contains(k))
      ++added;
    else if (old[k] != incoming[k])
      ++changed;
    if (k.startsWith("macros/") && k.endsWith("/steps")) ++macros;
  }
  for (auto k : old.keys())
    if (!incoming.contains(k)) ++removed;
  return QString("新增 %1 项　修改 %2 项　移除 %3 项\n自动化规则 %4 条　宏 %5 组")
      .arg(added)
      .arg(changed)
      .arg(removed)
      .arg(incoming.value("automation/rules").toList().size())
      .arg(macros);
}
}  // namespace

void addBackupSettings(QVBoxLayout* layout, QSettings& settings, bool test) {
  ui::Card card(layout, "配置备份", "包括偏好、灯光、宏和自动化规则。仅导入可信备份。");
  auto* load = card.add(new QPushButton("导入"));
  auto* save = card.add(new QPushButton("导出"));
  load->setEnabled(!test);
  save->setEnabled(!test);
  QObject::connect(save, &QPushButton::clicked, save, [=, &settings] {
    auto path =
        QFileDialog::getSaveFileName(save, "导出配置", "LegionToolkit-backup.ini", "Legion Toolkit (*.ini)");
    if (path.isEmpty()) return;
    if (QFileInfo(path) == QFileInfo(settings.fileName()))
      return card.hint("请选择其他文件，不能覆盖正在使用的配置。");
    settings.sync();
    auto config = values(settings);
    if (config.isEmpty()) config.insert("themeMode", 0);
    auto data = pack(config);
    if (settings.status() != QSettings::NoError || !parse(data, false) || !writeFile(path, data) ||
        readFile(path) != data)
      return card.hint("配置导出或校验失败。");
    card.hint("已导出并校验  " + path);
  });
  QObject::connect(load, &QPushButton::clicked, load, [=, &settings] {
    auto path = QFileDialog::getOpenFileName(load, "导入配置", {}, "Legion Toolkit (*.ini *.conf *.bak)");
    if (path.isEmpty()) return;
    auto incoming = parse(readFile(path), !path.endsWith(".ini", Qt::CaseInsensitive));
    if (!incoming) return card.hint("无法导入，文件不属于 Legion Toolkit、内容损坏或版本不兼容。当前配置未变。");
    settings.sync();
    if (settings.value("power/nightOwned").toBool()) return card.hint("请先关闭隔夜充电并等待养护模式恢复。");
    auto backup = settings.fileName() + QDateTime::currentDateTime().toString(".yyyyMMdd-HHmmss-zzz") + ".bak";
    QMessageBox confirm(QMessageBox::Question, "预览导入", summary(values(settings), *incoming),
                        QMessageBox::Cancel, load);
    confirm.setTextFormat(Qt::PlainText);
    confirm.setInformativeText(
        "将替换本地偏好并退出。下次启动可能触发自动化和硬件策略。KDE "
        "快捷键、系统服务及设备专属状态不变。\n原配置备份到 " +
        backup);
    auto* apply = confirm.addButton("备份并导入", QMessageBox::AcceptRole);
    confirm.setDefaultButton(QMessageBox::Cancel);
    confirm.exec();
    if (confirm.clickedButton() != apply) return;
    settings.sync();
    if (settings.status() != QSettings::NoError || settings.value("power/nightOwned").toBool())
      return card.hint("当前配置暂时无法替换。");
    for (auto k : settings.allKeys())
      if (localOnly(k)) incoming->insert(k, settings.value(k));
    auto next = ini(*incoming);
    if (!parse(next, true)) return card.hint("预检失败，当前配置未变。");
    auto result =
        replaceFile(settings.fileName(), backup, next, [](const auto& a, const auto& b) { return a == b; });
    if (result == Outcome::Done) {
      settings.sync();
      QCoreApplication::quit();
    } else if (result == Outcome::RecoveryRequired)
      QMessageBox::critical(load, "未能自动恢复", "原配置备份位于 " + backup);
    else
      card.hint(result == Outcome::Restored ? "校验失败，已恢复原配置。" : "备份或写入失败，当前配置未变。");
  });
}

bool backupSelfTest() {
  QTemporaryDir dir;
  if (!dir.isValid()) return false;
  Values sample{
      {"themeMode", 2},
      {"keys/smartFn", 3},
      {"updates/channel", 2},
      {"excludedHz", QStringList{"60", "120"}},
      {"power/start", QTime(22, 15)},
      {"macros/pad0/steps", QVariantList{QVariantMap{{"key", 30}, {"down", true}}, QVariantMap{{"key", 30}, {"down", false}, {"delay", 15}}}},
      {"automation/rules",
       QVariantList{QVariantMap{{"name", "测试"}, {"trigger", 1}, {"steps", QStringList{"mode quiet"}}}}}};
  auto packed = pack(sample);
  auto restored = parse(packed, false);
  if (!restored || restored->value("themeMode").toInt() != 2 ||
      restored->value("keys/smartFn").toInt() != 3 ||
      restored->value("updates/channel").toInt() != 2 ||
      restored->value("power/start").toTime() != QTime(22, 15) ||
      restored->value("macros/pad0/steps") != sample["macros/pad0/steps"] ||
      restored->value("automation/rules") != sample["automation/rules"] || !parse(ini(sample), true) ||
      parse(packed + "!", false) || parse("[global]\ndpi=800\n", true) ||
      parse("[General]\nthemeMode=999\n", true))
    return false;
  auto path = dir.filePath("live.conf");
  if (!writeFile(path, "before")) return false;
  auto fail = [](const auto&, const auto&) { return false; };
  if (replaceFile(path, dir.filePath("before.bak"), packed, fail) != Outcome::Restored ||
      readFile(path) != "before")
    return false;
  return replaceFile(path, dir.filePath("missing/a.bak"), packed, fail) == Outcome::Failed &&
         readFile(path) == "before";
}
