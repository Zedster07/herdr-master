#include "herdrrun.h"

#include <QJsonDocument>
#include <QProcess>
#include <QTimer>
#include <memory>

void HerdrRun::run(QObject *owner, const QString &program, const QStringList &args, int timeout, Done done) {
    auto *process = new QProcess(owner);
    auto *timer = new QTimer(process);
    timer->setSingleShot(true);
    QObject::connect(timer, &QTimer::timeout, process, &QProcess::kill);
    auto finished = std::make_shared<bool>(false);
    auto complete = [process, done, finished](bool ok, const QJsonObject &result, const QString &error,
                                              const QByteArray &output) {
        if (*finished)
            return;
        *finished = true;
        process->deleteLater();
        done(ok, result, error, output);
    };
    QObject::connect(process, &QProcess::errorOccurred, owner, [process, complete, program](QProcess::ProcessError e) {
        if (e == QProcess::FailedToStart)
            complete(false, {}, QObject::tr("could not run %1: %2").arg(program, process->errorString()), {});
    });
    QObject::connect(process, &QProcess::finished, owner, [process, complete, args](int code, QProcess::ExitStatus status) {
        const QByteArray out = process->readAllStandardOutput();
        QJsonObject json = QJsonDocument::fromJson(out).object();
        const QByteArray err = process->readAllStandardError();
        // herdr prints a refusal as JSON on stderr: read it, so callers get
        // its code and a plain message, never the raw JSON.
        // Only on a failure, and only a real {"error": {...}}: a success stays one.
        if (code != 0 && !json.value("error").isObject()) {
            const QJsonObject e = QJsonDocument::fromJson(err.trimmed()).object();
            if (e.value("error").isObject())
                json = e;
        }
        // value(), not []: [] on a non-const object would add an "error" key.
        QString error = json.value("error").toObject().value("message").toString();
        if (status != QProcess::NormalExit) {
            complete(false, json, QObject::tr("herdr %1 timed out").arg(args.mid(0, 2).join(' ')), out);
        } else if (code != 0 || json.contains("error")) {
            if (error.isEmpty() && !err.trimmed().startsWith('{'))
                error = QString::fromUtf8(err).trimmed().left(300);
            if (error.isEmpty())
                error = QObject::tr("herdr %1 failed").arg(args.mid(0, 2).join(' '));
            complete(false, json, error, out);
        } else {
            complete(true, json.value("result").toObject(), {}, out);
        }
    });
    timer->start(timeout);
    process->start(program, args);
}
