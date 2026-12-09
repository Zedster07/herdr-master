#include "outbox.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QUuid>
#include <unistd.h>

static QString now() {
    const QDateTime t = QDateTime::currentDateTime();
    return t.toOffsetFromUtc(t.offsetFromUtc()).toString(Qt::ISODate);
}

Outbox::Outbox(const QString &path, const QString &program, const QString &target, QObject *parent)
    : QObject(parent), m_path(path), m_program(program), m_target(target) {
    m_retry.setSingleShot(true);
    m_retry.setInterval(10000);
    connect(&m_retry, &QTimer::timeout, this, &Outbox::deliverNext);

    // A hung herdr call must not stall the queue forever.
    m_timeout.setSingleShot(true);
    m_timeout.setInterval(20000);
    connect(&m_timeout, &QTimer::timeout, this, [this] {
        if (m_process.state() != QProcess::NotRunning)
            m_process.kill();
    });

    m_process.setProcessChannelMode(QProcess::SeparateChannels);
    connect(&m_process, &QProcess::errorOccurred, this, [this](QProcess::ProcessError error) {
        // Only a failed start never reaches finished(); the rest report there.
        if (error == QProcess::FailedToStart)
            finish(false, tr("Could not run %1: %2").arg(m_program, m_process.errorString()));
    });
    connect(&m_process, &QProcess::finished, this, [this](int code, QProcess::ExitStatus status) {
        if (status == QProcess::NormalExit && code == 0) {
            finish(true, {});
            return;
        }
        // herdr prints {"error":{"code":..,"message":..}} on stdout.
        const QByteArray out = m_process.readAllStandardOutput();
        const QByteArray err = m_process.readAllStandardError();
        QString message = QJsonDocument::fromJson(out).object().value("error").toObject().value("message").toString();
        if (message.isEmpty())
            message = QString::fromUtf8(err.isEmpty() ? out : err).trimmed();
        if (status != QProcess::NormalExit)
            message = tr("herdr did not answer in time");
        if (message.isEmpty())
            message = tr("herdr exited with code %1").arg(code);
        finish(false, message);
    });
}

Outbox::~Outbox() {
    // A send cut short by quitting is not a result: stop listening first, so
    // nothing is reported to owners already being destroyed. The line stays
    // undelivered on disk and is sent again on the next start.
    m_timeout.stop();
    m_retry.stop();
    disconnect(&m_process, nullptr, this, nullptr);
    if (m_process.state() != QProcess::NotRunning) {
        m_process.kill();
        m_process.waitForFinished(1000);
    }
}

void Outbox::load() {
    m_entries.clear();
    QFile file(m_path);
    if (file.open(QIODevice::ReadOnly)) {
        QHash<QString, int> index;
        while (!file.atEnd()) {
            const QByteArray line = file.readLine().trimmed();
            if (line.isEmpty())
                continue;
            const QJsonObject o = QJsonDocument::fromJson(line).object();
            const QString id = o.value("id").toString();
            if (id.isEmpty())
                continue;
            if (index.contains(id)) {
                // A later line for the same id is a delivery mark.
                if (o.value("delivered").toBool())
                    m_entries[index[id]].delivered = true;
                continue;
            }
            if (!o.contains("message"))
                continue; // a mark whose original line is missing
            OutboxEntry e;
            e.id = id;
            e.at = o.value("at").toString();
            e.card = o.value("card").toString();
            e.text = o.value("text").toString();
            e.message = o.value("message").toString();
            e.delivered = o.value("delivered").toBool();
            for (const auto &image : o.value("images").toArray())
                e.images << image.toString();
            auto strings = [](const QJsonValue &value) {
                QStringList list;
                for (const auto &v : value.toArray())
                    list << v.toString();
                return list;
            };
            if (o.value("answers").isArray()) {
                for (const auto &v : o.value("answers").toArray()) {
                    const QJsonObject a = v.toObject();
                    e.answers << Protocol::Answer{a.value("q").toString(), strings(a.value("answer")),
                                                  a.value("text").toString(), strings(a.value("images"))};
                }
            } else if (!o.value("q").toString().isEmpty()) {
                // A v1 line answered one question.
                e.answers << Protocol::Answer{o.value("q").toString(), strings(o.value("answer")), e.text, {}};
                e.text.clear();
            }
            index.insert(id, m_entries.size());
            m_entries << e;
        }
    }
    emit changed();
    deliverNext();
}

bool Outbox::appendLine(const QJsonObject &object) {
    QDir().mkpath(QFileInfo(m_path).absolutePath());
    QFile file(m_path);
    if (!file.open(QIODevice::WriteOnly | QIODevice::Append)) {
        m_appendError = tr("Cannot write %1: %2").arg(m_path, file.errorString());
        return false;
    }
    const QByteArray line = QJsonDocument(object).toJson(QJsonDocument::Compact) + '\n';
    if (file.write(line) != line.size() || !file.flush()) {
        m_appendError = tr("Cannot write %1: %2").arg(m_path, file.errorString());
        return false;
    }
    // On disk before anything is sent, so a crash right after can't lose it.
    ::fsync(file.handle());
    m_appendError.clear();
    return true;
}

QString Outbox::enqueue(OutboxEntry e) {
    e.id = QUuid::createUuid().toString(QUuid::WithoutBraces);
    e.at = now();
    e.delivered = false;
    e.error.clear();

    auto nullable = [](const QString &value) {
        return value.isEmpty() ? QJsonValue(QJsonValue::Null) : QJsonValue(value);
    };
    QJsonObject o;
    o["id"] = e.id;
    o["at"] = e.at;
    o["card"] = nullable(e.card);
    // A batch carries its answers in "answers" (5.1); the v1 per-question
    // fields stay present, empty, so older readers still parse the line.
    o["q"] = QJsonValue(QJsonValue::Null);
    o["answer"] = QJsonArray();
    o["text"] = e.text;
    if (!e.answers.isEmpty()) {
        QJsonArray answers;
        for (const auto &a : e.answers) {
            QJsonObject item{{"q", a.question}, {"answer", QJsonArray::fromStringList(a.answer)}, {"text", a.text}};
            if (!a.images.isEmpty())
                item["images"] = QJsonArray::fromStringList(a.images);
            answers.append(item);
        }
        o["answers"] = answers;
    }
    o["images"] = QJsonArray::fromStringList(e.images);
    o["message"] = e.message;
    o["delivered"] = false;
    o["error"] = QJsonValue(QJsonValue::Null);
    if (!appendLine(o)) {
        emit changed();
        return {};
    }
    m_entries << e;
    emit changed();
    // Something new to say is a good moment to try again right away, rather
    // than waiting out a retry delay left from an earlier failure.
    retryNow();
    return e.id;
}

void Outbox::retryNow() {
    m_retry.stop();
    deliverNext();
}

// One message at a time, oldest first, so master reads them in the order
// the user sent them.
void Outbox::deliverNext() {
    if (m_held || m_process.state() != QProcess::NotRunning || !m_inFlight.isEmpty())
        return;
    for (const auto &e : m_entries) {
        if (e.delivered)
            continue;
        m_inFlight = e.id;
        m_timeout.start();
        m_process.start(m_program, {"agent", "prompt", m_target, e.message});
        emit changed();
        return;
    }
}

void Outbox::finish(bool ok, const QString &error) {
    m_timeout.stop();
    const QString id = m_inFlight;
    m_inFlight.clear();
    for (auto &e : m_entries) {
        if (e.id != id)
            continue;
        if (ok) {
            QJsonObject mark;
            mark["id"] = id;
            mark["delivered"] = true;
            mark["at"] = now();
            // If the mark can't be written the message was still delivered;
            // it would be sent again after a restart, which beats losing it.
            appendLine(mark);
            e.delivered = true;
            e.error.clear();
            m_lastError.clear();
        } else {
            e.error = error;
            m_lastError = error;
        }
        break;
    }
    emit changed();
    if (ok)
        deliverNext();
    else
        m_retry.start();
}

int Outbox::pendingCount() const {
    int n = 0;
    for (const auto &e : m_entries)
        n += e.delivered ? 0 : 1;
    return n;
}

bool Outbox::latestAnswer(const QString &card, const QString &question, Protocol::Answer *answer,
                          bool *delivered) const {
    for (int i = m_entries.size() - 1; i >= 0; --i) {
        const OutboxEntry &e = m_entries[i];
        if (e.card != card)
            continue;
        for (const auto &a : e.answers) {
            if (a.question != question)
                continue;
            if (answer)
                *answer = a;
            if (delivered)
                *delivered = e.delivered;
            return true;
        }
    }
    return false;
}

QString Outbox::questionState(const QString &card, const QString &question) const {
    bool delivered = false;
    if (!latestAnswer(card, question, nullptr, &delivered))
        return {};
    return delivered ? "sent" : "pending";
}
