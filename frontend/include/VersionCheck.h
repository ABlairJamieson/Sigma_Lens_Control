#pragma once
#include <QCryptographicHash>
#include <QFile>
#include <QJsonDocument>
#include <QJsonObject>
#include <QVersionNumber>

namespace VersionCheck {
inline QByteArray resource(const QString &name) {
  QFile file(":/versions/" + name);
  return file.open(QIODevice::ReadOnly) ? file.readAll() : QByteArray();
}
inline QString fingerprint(const QString &name) {
  const auto data = resource(name);
  return data.isEmpty() ? QString() : QString::fromLatin1(QCryptographicHash::hash(data, QCryptographicHash::Sha256).toHex());
}
inline QString bridge(const QJsonObject &info, const QString &script) {
  const auto state = info.value("state").toString();
  if (state == "stopped") return "stopped";
  const auto files = info.value("files").toObject();
  const auto installed = files.value(script).toString();
  const auto expected = fingerprint(script);
  if (installed.size() != 64 || expected.isEmpty()) return "unknown";
  if (installed != expected)
    return QString("check for update (%1 vs %2)").arg(installed.left(8), expected.left(8));
  if (script == "asi_bridge.py" && files.value("beagley_temperature.py").toString() != fingerprint("beagley_temperature.py"))
    return "temperature helper differs";
  if (state == "restart") return "restart needed";
  return state == "running" ? "current" : "unknown";
}
inline QString firmware(const QString &version) {
  const auto target = QJsonDocument::fromJson(resource("release")).object().value("version").toString();
  if (target.isEmpty()) return "release unknown";
  if (version == target) return version + " current";
  int end = 0;
  const auto actual = QVersionNumber::fromString(version, &end);
  if (actual.isNull() || end != version.size()) return "unknown (expected " + target + ")";
  if (actual < QVersionNumber::fromString(target)) return "update " + version + " → " + target;
  return version + " differs from " + target;
}
}
