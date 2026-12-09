#include "notifier.h"

#include <QDateTime>
#include <QDBusConnection>
#include <QDBusMessage>
#include <QDBusPendingCallWatcher>
#include <QDBusPendingReply>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QProcess>
#include <QSaveFile>

namespace {
const QString kService = QStringLiteral("org.freedesktop.Notifications");
const QString kPath = QStringLiteral("/org/freedesktop/Notifications");
}

DBusNotifySink::DBusNotifySink(QObject *parent) : NotifySink(parent) {
    auto bus = QDBusConnection::sessionBus();
    const bool ok = bus.connect(kService, kPath, kService, "ActionInvoked", this, SLOT(onAction(uint, QString)))
                    && bus.connect(kService, kPath, kService, "NotificationClosed", this, SLOT(onClosed(uint, uint)));
    bus.connect("org.freedesktop.DBus", "/org/freedesktop/DBus", "org.freedesktop.DBus", "NameOwnerChanged",
                this, SLOT(onOwner(QString, QString, QString)));
    if (!ok)
        QTimer::singleShot(0, this, [this] {
            emit problem(tr("Notification buttons won't work: the session bus refused to pass their clicks (%1).")
                             .arg(QDBusConnection::sessionBus().lastError().message()));
        });
}

void DBusNotifySink::onOwner(const QString &name, const QString &, const QString &) {
    if (name == kService)
        emit serverRestarted();
}

void DBusNotifySink::notify(const QString &summary, const QString &body, const QStringList &actions,
                            std::function<void(uint, const QString &)> done) {
    QDBusMessage call = QDBusMessage::createMethodCall(kService, kPath, kService, "Notify");
    const QVariantMap hints{{"desktop-entry", QStringLiteral("herdr-master")},
                            {"urgency", QVariant::fromValue(uchar(1))}};
    call << QStringLiteral("Herdr Master") << uint(0) << QStringLiteral("herdr-master") << summary << body
         << actions << hints << int(-1);
    auto *watcher = new QDBusPendingCallWatcher(QDBusConnection::sessionBus().asyncCall(call, 15000), this);
    connect(watcher, &QDBusPendingCallWatcher::finished, this, [watcher, done] {
        watcher->deleteLater();
        QDBusPendingReply<uint> reply = *watcher;
        if (reply.isError())
            done(0, reply.error().message());
        else
            done(reply.value(), {});
    });
}

void DBusNotifySink::close(uint id) {
    QDBusMessage call = QDBusMessage::createMethodCall(kService, kPath, kService, "CloseNotification");
    call << id;
    QDBusConnection::sessionBus().asyncCall(call);
}

void DBusNotifySink::doNotDisturb(std::function<void(bool)> done) {
    auto *p = new QProcess(this);
    auto *limit = new QTimer(p);
    limit->setSingleShot(true);
    connect(limit, &QTimer::timeout, p, &QProcess::kill);
    auto finished = std::make_shared<bool>(false);
    auto end = [p, done, finished](bool on) {
        if (*finished)
            return;
        *finished = true;
        p->deleteLater();
        done(on);
    };
    connect(p, &QProcess::finished, this, [this, p, end](int code, QProcess::ExitStatus status) {
        const QByteArray out = p->readAllStandardOutput().trimmed();
        // It's there but can't say: show anyway, and say so once.
        if (status != QProcess::NormalExit || code != 0 || (out != "on" && out != "off")) {
            const QString why = status != QProcess::NormalExit ? tr("it didn't answer in 2 s")
                                                                : tr("exit %1: %2").arg(code).arg(QString::fromUtf8(p->readAllStandardError()).trimmed());
            if (why != m_dndProblem)
                emit problem(tr("Do Not Disturb couldn't be checked (omarchy-shell notifications isDnd: %1); notifications are shown anyway.").arg(why));
            m_dndProblem = why;
        } else {
            m_dndProblem.clear();
        }
        end(out == "on");
    });
    // Not Omarchy (or its shell isn't up): no Do Not Disturb to respect.
    connect(p, &QProcess::errorOccurred, this, [end](QProcess::ProcessError e) {
        if (e == QProcess::FailedToStart)
            end(false);
    });
    limit->start(2000);
    p->start("omarchy-shell", {"notifications", "isDnd"});
}

void DBusNotifySink::onAction(uint id, const QString &action) { emit actionInvoked(id, action); }
void DBusNotifySink::onClosed(uint id, uint) { emit closed(id); }

// ---- Notifier

Notifier::Notifier(NotifySink *sink, const QString &stateFile, QObject *parent)
    : QObject(parent), m_sink(sink), m_stateFile(stateFile) {
    m_burst.setSingleShot(true);
    m_dndPoll.setInterval(60000);
    connect(&m_burst, &QTimer::timeout, this, &Notifier::flush);
    connect(&m_dndPoll, &QTimer::timeout, this, [this] {
        // Do Not Disturb may be over: what's still waiting goes out together.
        QList<NotifyItem> held;
        for (const auto &i : m_held)
            if (m_notified.contains(i.key))
                held << i;
        m_held.clear();
        m_dndPoll.stop();
        if (held.isEmpty())
            return;
        m_queue = held + m_queue;
        flush();
    });
    m_retry.setSingleShot(true);
    connect(&m_retry, &QTimer::timeout, this, &Notifier::flush);
    load();
    if (!m_sink)
        return;
    connect(m_sink, &NotifySink::problem, this, &Notifier::notice);
    connect(m_sink, &NotifySink::serverRestarted, this, [this] {
        // Its ids start over: the ones kept here would match others' notifications.
        if (m_shown.isEmpty())
            return;
        m_shown.clear();
        save();
    });
    connect(m_sink, &NotifySink::closed, this, [this](uint id) {
        if (m_shown.remove(id))
            save();
    });
    connect(m_sink, &NotifySink::actionInvoked, this, [this](uint id, const QString &action) {
        if (!m_shown.contains(id))
            return;  // someone else's notification
        const QVariantMap shown = m_shown.value(id);
        const QVariantMap a = shown.value("actions").toMap().value(action).toMap();
        const QString agent = a.value("agent").toString();
        // A body click (or a server that has no buttons) shows the app.
        const QString type = a.isEmpty() ? QStringLiteral("show") : a.value("type").toString();
        forget(id);
        if (type == "answer")
            emit answer(agent, a.value("question").toString(), a.value("option").toString(), a.value("full").toString());
        else if (type == "herdr")
            emit openInHerdr(agent);
        else
            emit show(agent);
    });
}

void Notifier::update(const QList<NotifyItem> &items, bool blockedKnown) {
    QSet<QString> now;
    for (const auto &item : items)
        now.insert(item.key);
    bool changed = false;
    // Dealt with (answered, unblocked): forget it, take its notification back.
    for (auto it = m_notified.begin(); it != m_notified.end();) {
        const bool keep = now.contains(*it) || (!blockedKnown && it->startsWith("blocked:"));
        if (keep) {
            ++it;
            continue;
        }
        const QString gone = *it;
        it = m_notified.erase(it);
        changed = true;
        for (auto s = m_shown.begin(); s != m_shown.end();) {
            QStringList keys = s.value().value("keys").toStringList();
            if (keys.removeAll(gone) && keys.isEmpty()) {
                if (m_sink)
                    m_sink->close(s.key());
                s = m_shown.erase(s);
            } else {
                if (keys != s.value().value("keys").toStringList())
                    s.value()["keys"] = keys;
                ++s;
            }
        }
    }
    auto stale = [&](const NotifyItem &i) { return !now.contains(i.key); };
    m_queue.erase(std::remove_if(m_queue.begin(), m_queue.end(), stale), m_queue.end());
    m_held.erase(std::remove_if(m_held.begin(), m_held.end(), stale), m_held.end());
    for (const auto &item : items) {
        if (m_notified.contains(item.key))
            continue;
        m_notified.insert(item.key);
        changed = true;
        // Off, or the user is looking at the window: counted as told.
        if (m_sink && m_enabled && !m_suppressed)
            m_queue.append(item);
    }
    if (changed)
        save();
    if (!m_queue.isEmpty() && !m_burst.isActive() && !m_flushing)
        m_burst.start(m_burstMs);
}

void Notifier::flush() {
    if (m_queue.isEmpty() || !m_sink)
        return;
    // At most one notification per gap: the rest wait and go out together.
    const qint64 wait = m_lastSent + m_gap - QDateTime::currentMSecsSinceEpoch();
    if (m_lastSent > 0 && wait > 0) {
        m_burst.start(int(wait));
        return;
    }
    m_flushing = true;
    m_sink->doNotDisturb([this](bool dnd) { sendNow(dnd); });
}

void Notifier::sendNow(bool dnd) {
    m_flushing = false;
    const QList<NotifyItem> items = m_queue;
    m_queue.clear();
    if (items.isEmpty() || !m_enabled || m_suppressed)
        return;  // they stay on the cards
    if (dnd) {
        // Shown when Do Not Disturb ends, if still waiting then.
        m_held += items;
        m_dndPoll.start();
        return;
    }
    m_lastSent = QDateTime::currentMSecsSinceEpoch();
    QString summary, body;
    QStringList actions{"default", tr("Show")};
    QVariantMap map;
    QStringList keys;
    for (const auto &item : items)
        keys << item.key;
    if (items.size() == 1) {
        const NotifyItem &item = items.first();
        summary = item.summary;
        body = item.body.toHtmlEscaped();
        map["default"] = QVariantMap{{"type", "show"}, {"agent", item.agent}};
        int n = 0;
        for (const QVariantMap &o : item.options) {
            const QString action = QString("o%1").arg(++n);
            actions << action << o.value("label").toString();
            map[action] = QVariantMap{{"type", "answer"}, {"agent", item.agent},
                                      {"question", o.value("question")}, {"option", o.value("option")},
                                      {"full", o.value("full")}};
        }
        if (item.herdrButton) {
            actions << "herdr" << tr("Open in herdr");
            map["herdr"] = QVariantMap{{"type", "herdr"}, {"agent", item.agent}};
        }
    } else {
        summary = tr("%n agents need you", "", items.size());
        QStringList lines;
        for (const auto &item : items)
            lines << item.summary.toHtmlEscaped();
        body = lines.join("\n");
        map["default"] = QVariantMap{{"type", "show"}, {"agent", QString()}};
    }
    m_sink->notify(summary, body, actions, [this, keys, map, items](uint id, const QString &error) {
        if (id == 0) {
            emit notice(tr("A desktop notification couldn't be shown: %1").arg(error));
            retryLater(items);
            return;
        }
        m_failures = 0;
        // Dealt with while it was on its way: take it back at once.
        QStringList live;
        for (const QString &k : keys)
            if (m_notified.contains(k))
                live << k;
        if (live.isEmpty()) {
            m_sink->close(id);
            return;
        }
        m_shown.insert(id, QVariantMap{{"keys", live}, {"actions", map}, {"at", QDateTime::currentMSecsSinceEpoch()}});
        save();
    });
}

void Notifier::retryLater(const QList<NotifyItem> &items) {
    // The server may not be up yet (just after login): try again, then give
    // up and let them be notified again after a restart.
    if (++m_failures > 3) {
        for (const auto &i : items)
            m_notified.remove(i.key);
        m_failures = 0;
        save();
        return;
    }
    for (const auto &i : items)
        if (m_notified.contains(i.key))
            m_queue << i;
    m_lastSent = 0;
    m_retry.start(m_retryMs * m_failures);
}

void Notifier::forget(uint id) {
    if (m_shown.remove(id))
        save();
}

void Notifier::load() {
    QFile f(m_stateFile);
    if (!f.exists())
        return;
    if (!f.open(QIODevice::ReadOnly)) {
        m_loadError = f.errorString();
        return;
    }
    QJsonParseError error;
    const QJsonObject o = QJsonDocument::fromJson(f.readAll(), &error).object();
    if (error.error != QJsonParseError::NoError) {
        m_loadError = error.errorString();
        // Kept for a look before the next save replaces it.
        QFile::remove(m_stateFile + ".bad");
        QFile::copy(m_stateFile, m_stateFile + ".bad");
        return;
    }
    for (const auto &k : o["notified"].toArray())
        m_notified.insert(k.toString());
    const QJsonObject shown = o["shown"].toObject();
    // A day old: long closed, and its id may be someone else's by now.
    const qint64 old = QDateTime::currentMSecsSinceEpoch() - 24 * 3600 * 1000LL;
    for (auto it = shown.begin(); it != shown.end(); ++it)
        if (it.value().toObject()["at"].toVariant().toLongLong() > old)
            m_shown.insert(it.key().toUInt(), it.value().toObject().toVariantMap());
}

void Notifier::save() {
    QJsonObject shown;
    for (auto it = m_shown.begin(); it != m_shown.end(); ++it)
        shown.insert(QString::number(it.key()), QJsonObject::fromVariantMap(it.value()));
    QStringList keys(m_notified.begin(), m_notified.end());
    keys.sort();
    QSaveFile out(m_stateFile);
    if (!out.open(QIODevice::WriteOnly)
        || out.write(QJsonDocument(QJsonObject{{"notified", QJsonArray::fromStringList(keys)}, {"shown", shown}}).toJson()) < 0
        || !out.commit()) {
        // Once per kind of trouble: duplicates after a restart are the cost.
        if (out.errorString() != m_saveError)
            emit notice(tr("Which notifications were shown couldn't be saved in %1: %2").arg(m_stateFile, out.errorString()));
        m_saveError = out.errorString();
        return;
    }
    m_saveError.clear();
}
