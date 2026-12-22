#include "locks.h"

#include <QDateTime>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>

namespace {
// ISO 8601, with an offset or Z, or local time without one.
qint64 parseTime(const QString &s) {
    QDateTime t = QDateTime::fromString(s, Qt::ISODateWithMs);
    if (!t.isValid())
        t = QDateTime::fromString(s, Qt::ISODate);
    return t.isValid() ? t.toMSecsSinceEpoch() : -1;
}
}

Locks::Locks(const QString &file, QObject *parent) : QObject(parent), m_file(file) {
    // The writer replaces the file (write beside, rename): give it a moment.
    m_settle.setSingleShot(true);
    m_settle.setInterval(100);
    connect(&m_settle, &QTimer::timeout, this, &Locks::reload);
    connect(&m_watcher, &QFileSystemWatcher::fileChanged, &m_settle, qOverload<>(&QTimer::start));
    connect(&m_watcher, &QFileSystemWatcher::directoryChanged, &m_settle, qOverload<>(&QTimer::start));
    m_expiry.setSingleShot(true);
    connect(&m_expiry, &QTimer::timeout, this, &Locks::reload);
    reload();
}

void Locks::watch() {
    const QString dir = QFileInfo(m_file).absolutePath();
    if (QFileInfo(dir).isDir() && !m_watcher.directories().contains(dir))
        m_watcher.addPath(dir);
    // A replaced file is a new file: watch it again each time.
    if (QFileInfo::exists(m_file) && !m_watcher.files().contains(m_file))
        m_watcher.addPath(m_file);
}

void Locks::reload() {
    watch();
    QVariantList locks;
    QString error;
    bool fileBad = false;
    QFile f(m_file);
    if (f.exists()) {
        if (!f.open(QIODevice::ReadOnly)) {
            error = tr("%1 can't be read: %2").arg(m_file, f.errorString());
            fileBad = true;
        } else {
            const QByteArray data = f.readAll();
            QJsonParseError parse;
            const QJsonDocument doc = QJsonDocument::fromJson(data, &parse);
            QJsonArray list;
            if (data.trimmed().isEmpty())
                ;  // cleared
            else if (parse.error != QJsonParseError::NoError)
            {
                error = tr("%1 isn't valid JSON (the locks shown are from before): %2").arg(m_file, parse.errorString());
                fileBad = true;
            }
            else if (doc.isArray())
                list = doc.array();
            else if (doc.object()["locks"].isArray())
                list = doc.object()["locks"].toArray();
            else
            {
                error = tr("%1 has no list of locks (the locks shown are from before)").arg(m_file);
                fileBad = true;
            }
            const qint64 now = QDateTime::currentMSecsSinceEpoch();
            qint64 nextEnd = -1;
            QStringList bad;
            for (const auto &v : list) {
                const QJsonObject o = v.toObject();
                const QString what = o["what"].toString().trimmed();
                const qint64 until = parseTime(o["until"].toString());
                if (what.isEmpty() || until < 0) {
                    bad << (o["id"].toString().isEmpty() ? QStringLiteral("?") : o["id"].toString());
                    continue;
                }
                const bool expired = until <= now;
                if (expired && now - until > kShowEnded)
                    continue;
                if (!expired && (nextEnd < 0 || until < nextEnd))
                    nextEnd = until;
                if (expired && (nextEnd < 0 || until + kShowEnded < nextEnd))
                    nextEnd = until + kShowEnded;
                locks.append(QVariantMap{{"id", o["id"].toString()},
                                         {"owner", o["owner"].toString()},
                                         {"what", what},
                                         {"until", until},
                                         {"created", parseTime(o["created_at"].toString())},
                                         {"expired", expired}});
            }
            if (!bad.isEmpty() && error.isEmpty())
                error = tr("Locks without a “what” or a valid “until” in %1 were left out: %2").arg(m_file, bad.join(", "));
            std::sort(locks.begin(), locks.end(), [](const QVariant &a, const QVariant &b) {
                const QVariantMap x = a.toMap(), y = b.toMap();
                if (x["expired"].toBool() != y["expired"].toBool())
                    return !x["expired"].toBool();
                return x["expired"].toBool() ? x["until"].toLongLong() > y["until"].toLongLong()
                                             : x["until"].toLongLong() < y["until"].toLongLong();
            });
            if (nextEnd > 0)
                m_expiry.start(int(qBound(qint64(50), nextEnd - now + 50, qint64(3600 * 1000))));
            else
                m_expiry.stop();
        }
    } else {
        m_expiry.stop();
    }
    // A file that can't be read as a whole: the locks shown so far stay,
    // with the error under them, rather than vanishing mid-run.
    if (fileBad) {
        // The locks shown so far stay, but they still end on time: work out
        // "expired" and the next timer from them again.
        const qint64 now = QDateTime::currentMSecsSinceEpoch();
        qint64 nextEnd = -1;
        locks.clear();
        for (const auto &v : m_locks) {
            QVariantMap lock = v.toMap();
            const qint64 until = lock["until"].toLongLong();
            const bool expired = until <= now;
            if (expired && now - until > kShowEnded)
                continue;
            lock["expired"] = expired;
            const qint64 end = expired ? until + kShowEnded : until;
            if (nextEnd < 0 || end < nextEnd)
                nextEnd = end;
            locks.append(lock);
        }
        if (nextEnd > 0)
            m_expiry.start(int(qBound(qint64(50), nextEnd - now + 50, qint64(3600 * 1000))));
        else
            m_expiry.stop();
    }
    if (locks == m_locks && error == m_error)
        return;
    m_locks = locks;
    m_error = error;
    emit changed();
}
