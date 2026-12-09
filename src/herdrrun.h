#pragma once

#include <QJsonObject>
#include <QObject>
#include <QStringList>
#include <functional>

// Runs one herdr command in the background. ok means exit 0 and no "error"
// key (herdr reports some failures with exit 0); `result` is the JSON
// "result", `output` the raw stdout (for commands that print text).
namespace HerdrRun {
using Done = std::function<void(bool ok, const QJsonObject &result, const QString &error, const QByteArray &output)>;
void run(QObject *owner, const QString &program, const QStringList &args, int timeout, Done done);
}
