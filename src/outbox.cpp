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
    connect(&m_retry, &QTimer::timeout, this, [this] {
        m_blocked.clear();
        deliverNext();
    });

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
        int unreadable = 0;
        while (!file.atEnd()) {
            const QByteArray line = file.readLine().trimmed();
            if (line.isEmpty())
                continue;
            const QJsonObject o = QJsonDocument::fromJson(line).object();
            const QString id = o.value("id").toString();
            if (id.isEmpty()) {
                ++unreadable;
                continue;
            }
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
            e.target = o.value("target").toString();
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
                                                  a.value("text").toString(), strings(a.value("images")),
                                                  a.value("type").toString()};
                }
            } else if (!o.value("q").toString().isEmpty()) {
                // A v1 line answered one question.
                e.answers << Protocol::Answer{o.value("q").toString(), strings(o.value("answer")), e.text, {}, QString()};
                e.text.clear();
            }
            index.insert(id, m_entries.size());
            m_entries << e;
        }
        if (unreadable > 0)
            emit problem(tr("%n line(s) of %1 couldn't be read and were skipped (said on every start until the line is "
                            "removed): an answer typed while the disk was full may be missing, or one already "
                            "delivered may be sent again.", "", unreadable).arg(m_path));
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
    QByteArray line = QJsonDocument(object).toJson(QJsonDocument::Compact) + '\n';
    // A line cut short earlier (disk full) has no newline: start a new line,
    // or this one would be glued to the fragment and neither could be read.
    // If the end can't be checked, start a new line anyway: an empty line is
    // skipped on load, a glued one loses both.
    if (file.size() > 0) {
        QFile last(m_path);
        if (!(last.open(QIODevice::ReadOnly) && last.seek(last.size() - 1) && last.read(1) == "\n"))
            line.prepend('\n');
    }
    if (file.write(line) != line.size() || !file.flush()) {
        m_appendError = tr("Cannot write %1: %2").arg(m_path, file.errorString());
        return false;
    }
    // On disk before anything is sent, so a crash right after can't lose it.
    ::fsync(file.handle());
    m_appendError.clear();
    return true;
}

// Where a message goes now. A card's project may have changed master (or
// gone) since it was queued, so a card's lines are looked up again.
QString Outbox::targetOf(const OutboxEntry &e) const {
    if (!e.card.isEmpty() && m_resolve) {
        const QString now = m_resolve(e.card);
        return now.isEmpty() ? m_target : now;
    }
    return e.target.isEmpty() ? m_target : e.target;
}

QString Outbox::enqueue(OutboxEntry e) {
    e.id = QUuid::createUuid().toString(QUuid::WithoutBraces);
    e.at = now();
    e.delivered = false;
    e.error.clear();
    if (e.target.isEmpty() && !e.card.isEmpty() && m_resolve)
        e.target = m_resolve(e.card);
    if (e.target.isEmpty())
        e.target = m_target;

    auto nullable = [](const QString &value) {
        return value.isEmpty() ? QJsonValue(QJsonValue::Null) : QJsonValue(value);
    };
    QJsonObject o;
    o["id"] = e.id;
    o["at"] = e.at;
    o["card"] = nullable(e.card);
    o["target"] = e.target;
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
            if (!a.type.isEmpty())
                item["type"] = a.type;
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
    // Last: the line is on disk and delivery to master has started.
    emit appended(e);
    return e.id;
}

void Outbox::retryNow() {
    m_retry.stop();
    m_blocked.clear();
    deliverNext();
}

// One message at a time, oldest first, so master reads them in the order
// the user sent them.
void Outbox::deliverNext() {
    if (m_process.state() != QProcess::NotRunning || !m_inFlight.isEmpty())
        return;
    for (const auto &e : m_entries) {
        const QString target = targetOf(e);
        if (e.delivered || m_blocked.contains(target) || (m_held && target == m_target))
            continue;
        m_inFlight = e.id;
        m_timeout.start();
        m_process.start(m_program, {"agent", "prompt", target, e.message});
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
            // Only this target's failure is over; another's still shows.
            const QString was = targetOf(e);
            m_errors.remove(was);
            if (m_errors.isEmpty()) {
                m_lastError.clear();
                m_lastErrorTarget.clear();
            } else if (m_lastErrorTarget == was) {
                m_lastErrorTarget = m_errors.keys().first();
                m_lastError = m_errors.value(m_lastErrorTarget);
            }
        } else {
            e.error = error;
            m_lastError = error;
            m_lastErrorTarget = targetOf(e);
            m_errors.insert(m_lastErrorTarget, error);
            m_blocked.insert(m_lastErrorTarget);
        }
        break;
    }
    emit changed();
    if (!ok)
        m_retry.start();
    // After a failure too: the messages for other agents go on.
    deliverNext();
}

int Outbox::pendingCount() const {
    int n = 0;
    for (const auto &e : m_entries)
        n += e.delivered ? 0 : 1;
    return n;
}

bool Outbox::latestAnswer(const QString &card, const QString &question, Protocol::Answer *answer,
                          bool *delivered, int minIndex) const {
    for (int i = m_entries.size() - 1; i >= qMax(0, minIndex); --i) {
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

QString Outbox::questionState(const QString &card, const QString &question, int minIndex) const {
    bool delivered = false;
    if (!latestAnswer(card, question, nullptr, &delivered, minIndex))
        return {};
    return delivered ? "sent" : "pending";
}
