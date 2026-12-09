#include "decisions.h"

#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QJsonDocument>
#include <QJsonObject>
#include <QRegularExpression>
#include <QSaveFile>
#include <algorithm>

const QStringList Decisions::kPriorities{"blocker", "high", "normal", "low"};

namespace {
QDateTime parseTime(const QVariant &v) {
    const QString s = v.toString().trimmed();
    if (s.isEmpty())
        return {};
    QDateTime t = QDateTime::fromString(s, Qt::ISODateWithMs);
    if (!t.isValid())
        t = QDateTime::fromString(s, Qt::ISODate);
    return t;
}

int rank(const QString &priority) {
    const int i = Decisions::kPriorities.indexOf(priority);
    return i < 0 ? Decisions::kPriorities.size() : i;
}

QString sha16(const QByteArray &bytes) {
    return QString::fromLatin1(QCryptographicHash::hash(bytes, QCryptographicHash::Sha1).toHex().left(16));
}

const QRegularExpression &clockPattern() {
    static const QRegularExpression re("^([01][0-9]|2[0-3]):[0-5][0-9]$");
    return re;
}

QVariantMap readJson(const QString &path, QString *error) {
    QFile f(path);
    if (!f.exists())
        return {};
    if (!f.open(QIODevice::ReadOnly)) {
        if (error)
            *error = f.errorString();
        return {};
    }
    QJsonParseError pe;
    const QJsonDocument doc = QJsonDocument::fromJson(f.readAll(), &pe);
    if (pe.error != QJsonParseError::NoError || !doc.isObject()) {
        if (error)
            *error = pe.error != QJsonParseError::NoError ? pe.errorString() : QObject::tr("not a JSON object");
        return {};
    }
    return doc.object().toVariantMap();
}

bool writeJson(const QString &path, const QVariantMap &map, QString *error) {
    QDir().mkpath(QFileInfo(path).absolutePath());
    QSaveFile f(path);
    if (!f.open(QIODevice::WriteOnly)) {
        *error = f.errorString();
        return false;
    }
    f.write(QJsonDocument(QJsonObject::fromVariantMap(map)).toJson(QJsonDocument::Indented));
    if (!f.commit()) {
        *error = f.errorString();
        return false;
    }
    return true;
}
}  // namespace

QString Decisions::questionFingerprint(const QVariantMap &question) {
    QStringList parts{question.value("text").toString()};
    for (const auto &o : question.value("options").toList())
        parts << o.toMap().value("label").toString();
    return sha16(parts.join('\n').toUtf8());
}

QStringList Decisions::namedAgents(const QString &blocks, const QStringList &known) {
    QStringList found;
    if (blocks.isEmpty())
        return found;
    for (const QString &name : known) {
        if (name.isEmpty())
            continue;
        // Whole words only: "product" isn't named by "production".
        const QRegularExpression re("(?<![A-Za-z0-9_-])" + QRegularExpression::escape(name) + "(?![A-Za-z0-9_-])",
                                    QRegularExpression::CaseInsensitiveOption);
        if (re.match(blocks).hasMatch())
            found << name;
    }
    found.sort();
    return found;
}

bool Decisions::before(const QVariantMap &a, const QVariantMap &b) {
    const int ra = rank(a.value("priority").toString()), rb = rank(b.value("priority").toString());
    if (ra != rb)
        return ra < rb;
    const int ia = a.value("idle").toInt(), ib = b.value("idle").toInt();
    if (ia != ib)
        return ia > ib;
    const qint64 aa = a.value("ageSeconds").toLongLong(), ab = b.value("ageSeconds").toLongLong();
    if (aa != ab)
        return aa > ab;
    return a.value("key").toString() < b.value("key").toString();
}

QVariantMap Decisions::groupItem(const QString &agent, const QString &group, const QVariantList &members) {
    // One decision: the most pressing member's priority, the oldest one's
    // age, every agent any of them keeps idle; each question answered on
    // its own.
    QVariantMap first = members.first().toMap();
    QString priority = "low";
    qint64 age = 0;
    QString askedAt;
    QStringList blocks, idle, fingerprints;
    for (const auto &v : members) {
        const QVariantMap m = v.toMap();
        if (rank(m.value("priority").toString()) < rank(priority))
            priority = m.value("priority").toString();
        if (m.value("ageSeconds").toLongLong() >= age) {
            age = m.value("ageSeconds").toLongLong();
            askedAt = m.value("askedAt").toString();
        }
        const QString b = m.value("blocks").toString();
        if (!b.isEmpty() && !blocks.contains(b))
            blocks << b;
        for (const QString &a : m.value("idleAgents").toStringList())
            if (!idle.contains(a))
                idle << a;
        fingerprints << m.value("fingerprint").toString();
    }
    return QVariantMap{{"key", "group:" + agent + "/" + group},
                       {"kind", "group"},
                       {"agent", agent},
                       {"label", first.value("label")},
                       {"emoji", first.value("emoji")},
                       {"text", group},
                       {"askedAt", askedAt},
                       {"ageSeconds", age},
                       {"priority", priority},
                       {"blocks", blocks.join("; ").left(300)},
                       {"idleAgents", idle},
                       {"idle", int(idle.size())},
                       {"recommended", QString()},
                       {"fingerprint", sha16(fingerprints.join('\n').toUtf8())},
                       {"card", agent},
                       {"group", group},
                       {"questions", members},
                       {"cardState", first.value("cardState")},
                       {"status", first.value("status")}};
}

QVariantList Decisions::collect(const Inputs &in, QStringList *problems) {
    QVariantList out;
    QStringList known = in.live.keys();
    known.sort();
    const auto idleOf = [&](const QStringList &agents) {
        QStringList idle;
        if (!in.liveKnown)
            return idle;
        for (const QString &a : agents) {
            const QString s = in.live.value(a);
            if ((s == "idle" || s == "done") && !idle.contains(a))
                idle << a;
        }
        return idle;
    };
    const auto age = [&](const QDateTime &t) -> qint64 {
        return t.isValid() ? std::max<qint64>(0, t.secsTo(in.now)) : 0;
    };
    const auto note = [&](const QString &text) {
        if (problems && !problems->contains(text))
            problems->append(text);
    };

    for (const QVariantMap &card : in.cards) {
        const QString agent = card.value("agent").toString();
        if (agent.isEmpty() || in.closed.contains(agent))
            continue;  // a closed session's questions are never listed
        // Questions sharing a "group" on this card are one decision.
        QMap<QString, QVariantList> groups;
        QStringList groupOrder;
        const QString label = in.labels.value(agent, card.value("label").toString().isEmpty()
                                                         ? agent : card.value("label").toString());
        const QDateTime updated = parseTime(card.value("updated_at"));
        for (const auto &qv : card.value("questions").toList()) {
            const QVariantMap q = qv.toMap();
            const QString qid = q.value("id").toString();
            if (qid.isEmpty() || (in.answered && in.answered(agent, qid)))
                continue;
            QString priority = q.value("priority").toString();
            if (!kPriorities.contains(priority)) {
                if (q.contains("priority"))
                    note(tr("%1 / %2: priority “%3” isn't blocker, high, normal or low; taken as normal.")
                             .arg(agent, qid, q.value("priority").toString().left(30)));
                priority = "normal";
            }
            QDateTime asked = updated;
            if (q.contains("asked_at")) {
                const QDateTime t = parseTime(q.value("asked_at"));
                if (t.isValid())
                    asked = t;
                else
                    note(tr("%1 / %2: asked_at “%3” isn't a time; the card's time is used.")
                             .arg(agent, qid, q.value("asked_at").toString().left(40)));
            }
            const QString blocks = q.value("blocks").toString().simplified().left(300);
            QStringList agents{agent};
            for (const QString &n : namedAgents(blocks, known))
                if (!agents.contains(n))
                    agents << n;
            const QStringList idle = idleOf(agents);
            QVariantList options;
            QString recommended;
            for (const auto &ov : q.value("options").toList()) {
                const QVariantMap o = ov.toMap();
                const bool rec = o.value("recommended").toBool();
                options << QVariantMap{{"id", o.value("id").toString()}, {"label", o.value("label").toString()},
                                       {"recommended", rec}};
                if (rec && recommended.isEmpty())
                    recommended = o.value("label").toString();
            }
            const QString kind = q.value("kind").toString().isEmpty() ? QStringLiteral("single") : q.value("kind").toString();
            const QString group = q.value("group").toString().simplified();
            const QVariantMap item{{"key", "question:" + agent + "/" + qid},
                               {"kind", "question"},
                               {"agent", agent},
                               {"label", label},
                               {"emoji", in.emoji.value(agent)},
                               {"text", q.value("text").toString()},
                               {"askedAt", asked.isValid() ? asked.toString(Qt::ISODate) : QString()},
                               {"ageSeconds", age(asked)},
                               {"priority", priority},
                               {"blocks", blocks},
                               {"idleAgents", idle},
                               {"idle", int(idle.size())},
                               {"recommended", recommended},
                               {"fingerprint", questionFingerprint(q)},
                               {"card", agent},
                               {"questionId", qid},
                               {"questionKind", kind},
                               {"allowText", q.value("allow_text").toBool()},
                               {"options", options},
                               {"group", group},
                               {"cardState", card.value("state").toString()},
                               {"status", in.live.value(agent)}};
            if (group.isEmpty()) {
                out << item;
            } else {
                if (!groups.contains(group))
                    groupOrder << group;
                groups[group] << item;
            }
        }
        // A group stays one, down to its last open question: its key, and
        // so its snooze and its "told", don't change as questions are answered.
        for (const QString &group : std::as_const(groupOrder))
            out << groupItem(agent, group, groups.value(group));
    }

    for (const auto &rv : in.tech) {
        const QVariantMap r = rv.toMap();
        if (r.value("status").toString() != "proposed" || !r.value("phase").toString().isEmpty())
            continue;
        const QString id = r.value("id").toString();
        const QString agent = r.value("agent").toString();
        const QDateTime asked = parseTime(r.value("createdAt"));
        out << QVariantMap{{"key", "tech:" + id},
                           {"kind", "tech"},
                           {"agent", agent},
                           {"label", in.labels.value(agent, agent)},
                           {"emoji", r.value("emoji").toString().isEmpty() ? in.emoji.value(agent) : r.value("emoji").toString()},
                           {"text", r.value("title").toString()},
                           {"askedAt", asked.isValid() ? asked.toString(Qt::ISODate) : QString()},
                           {"ageSeconds", age(asked)},
                           {"priority", "normal"},
                           {"blocks", QString()},
                           {"idleAgents", QStringList()},
                           {"idle", 0},
                           {"recommended", QString()},
                           {"fingerprint", r.value("version").toString()},
                           {"id", id},
                           {"technology", r.value("technology").toString()},
                           {"current", r.value("current").toString()},
                           {"version", r.value("version").toString()},
                           {"status", in.live.value(agent)}};
    }

    for (const auto &ov : in.scout) {
        const QVariantMap o = ov.toMap();
        const QString status = o.value("status").toString();
        if ((status != "new" && status != "interested") || !o.value("phase").toString().isEmpty())
            continue;
        const QDate deadline = QDate::fromString(o.value("deadline").toString(), Qt::ISODate);
        if (!deadline.isValid())
            continue;
        const qint64 days = in.now.date().daysTo(deadline);
        if (days < 0 || days > kScoutDays)
            continue;
        const QString priority = days <= kScoutHighDays ? QStringLiteral("high") : QStringLiteral("normal");
        const QString id = o.value("id").toString();
        const QDateTime asked = parseTime(o.value("foundAt"));
        out << QVariantMap{{"key", "scout:" + id},
                           {"kind", "scout"},
                           {"agent", QStringLiteral("scout")},
                           {"label", in.labels.value("scout", "scout")},
                           {"emoji", in.emoji.value("scout")},
                           {"text", o.value("title").toString()},
                           {"askedAt", asked.isValid() ? asked.toString(Qt::ISODate) : QString()},
                           {"ageSeconds", age(asked)},
                           {"priority", priority},
                           {"blocks", QString()},
                           {"idleAgents", QStringList()},
                           {"idle", 0},
                           {"recommended", QString()},
                           {"fingerprint", o.value("version").toString()},
                           {"id", id},
                           {"deadline", deadline.toString(Qt::ISODate)},
                           {"daysLeft", days},
                           {"org", o.value("org").toString()},
                           {"scoutStatus", status},
                           {"version", o.value("version").toString()},
                           {"status", in.live.value("scout")}};
    }

    std::stable_sort(out.begin(), out.end(), [](const QVariant &a, const QVariant &b) {
        return before(a.toMap(), b.toMap());
    });
    return out;
}

Decisions::Decisions(const QString &remindersDir, QObject *parent) : QObject(parent), m_dir(remindersDir) {
    loadSettings();
    loadSnoozes();
    reloadState();
    if (!m_dir.isEmpty()) {
        QDir().mkpath(m_dir);
        m_watcher.addPath(m_dir);
        connect(&m_watcher, &QFileSystemWatcher::directoryChanged, this, [this] {
            // The script replaced state.json (or someone edited the settings).
            loadSettings();
            loadSnoozes();
            reloadState();
            resort();
        });
    }
    m_tick.setInterval(60000);
    connect(&m_tick, &QTimer::timeout, this, [this] {
        reloadState();
        resort();
        emit refreshWanted();
    });
    m_tick.start();
}

void Decisions::setInputs(const Inputs &in) {
    QStringList problems;
    QVariantList raw = collect(in, &problems);
    // What only drifts with time (or flickers) is left out, so the list
    // changes, and the inbox redraws, only when a decision does. The view
    // shows ages from askedAt.
    for (auto &v : raw) {
        QVariantMap m = v.toMap();
        m.remove("ageSeconds");
        m.remove("status");
        m.remove("cardState");  // the inbox doesn't show it; it would redraw on every flip
        if (m.contains("questions")) {
            QVariantList qs = m.value("questions").toList();
            for (auto &q : qs) {
                QVariantMap qm = q.toMap();
                qm.remove("ageSeconds");
                qm.remove("status");
                qm.remove("cardState");
                q = qm;
            }
            m["questions"] = qs;
        }
        v = m;
    }
    if (raw == m_raw && problems == m_problems)
        return;
    m_raw = raw;
    m_problems = problems;
    resort();
}

int Decisions::blockerCount() const {
    int n = 0;
    for (const auto &v : m_items)
        n += v.toMap().value("top").toBool() && v.toMap().value("priority").toString() == "blocker" ? 1 : 0;
    return n;
}

QString Decisions::agentOf(const QVariantMap &item) {
    // Who a decision counts under: its card's agent, the agent that filed the
    // Tech request, "scout"; a decision without one counts alone.
    const QString agent = item.value("agent").toString();
    return agent.isEmpty() ? QStringLiteral("\x01") + item.value("key").toString() : agent;
}

void Decisions::resort() {
    // The top 5: the most pressing decisions not snoozed and not low, at
    // most one per agent (its most pressing; fewer than 5 rather than a
    // second from one agent). The rest is "Later": the others, then the low
    // ones, then the snoozed ones. Each top item says how many more its agent has.
    const QDateTime t = now();
    QVariantList top, later, low, asleep;
    QSet<QString> agents;
    QHash<QString, int> perAgent;
    for (const auto &v : m_raw) {
        QVariantMap item = v.toMap();
        const QString agent = agentOf(item);
        ++perAgent[agent];
        const bool isSnoozed = snoozed(item, t);
        item["snoozed"] = isSnoozed ? snoozeOf(item.value("key").toString()) : QVariantMap();
        item["top"] = false;
        if (isSnoozed) {
            asleep << item;
        } else if (item.value("priority").toString() == "low") {
            low << item;
        } else if (top.size() < kTop && !agents.contains(agent)) {
            agents.insert(agent);
            item["top"] = true;
            top << item;
        } else {
            later << item;
        }
    }
    for (auto &v : top) {
        QVariantMap item = v.toMap();
        item["more"] = perAgent.value(agentOf(item)) - 1;
        v = item;
    }
    const QVariantList items = top + later + low + asleep;
    if (items == m_items)
        return;
    m_items = items;
    m_count = top.size();
    emit changed();
}

QString Decisions::settingsError() const {
    // A failed save stays said until a save works; what couldn't be read, while it can't.
    QStringList all;
    for (const QString &e : {m_saveError, m_settingsReadError, m_snoozeReadError})
        if (!e.isEmpty())
            all << e;
    return all.join('\n');
}

void Decisions::loadSettings() {
    const QString before = settingsError();
    QString error;
    QVariantMap s;
    if (!m_dir.isEmpty())
        s = readJson(m_dir + "/settings.json", &error);
    m_settingsReadError = error.isEmpty() ? QString()
        : tr("The reminder settings can't be read (%1); the defaults apply until they're changed here.").arg(error);
    QVariantMap clean{{"v", 1}, {"enabled", true}, {"interval_minutes", 60}, {"active_from", "09:00"}, {"active_to", "22:00"}};
    if (s.value("enabled").typeId() == QMetaType::Bool)
        clean["enabled"] = s.value("enabled").toBool();
    bool ok = false;
    const int minutes = s.value("interval_minutes").toInt(&ok);
    if (ok && minutes >= 15 && minutes <= 1440)
        clean["interval_minutes"] = minutes;
    for (const char *k : {"active_from", "active_to"})
        if (clockPattern().match(s.value(k).toString()).hasMatch())
            clean[k] = s.value(k).toString();
    if (clean != m_settings || settingsError() != before) {
        m_settings = clean;
        emit settingsChanged();
    }
}

bool Decisions::saveSettings() {
    if (m_dir.isEmpty())
        return false;
    QString error;
    if (!writeJson(m_dir + "/settings.json", m_settings, &error)) {
        m_saveError = tr("The reminder settings couldn't be saved: %1").arg(error);
        emit settingsChanged();
        return false;
    }
    m_saveError.clear();
    m_settingsReadError.clear();  // the file is good again
    emit settingsChanged();
    return true;
}

bool Decisions::changeSettings(const QVariantMap &change) {
    // Not saved: the view goes back to what the script still reads.
    const QVariantMap before = m_settings;
    for (auto it = change.begin(); it != change.end(); ++it)
        m_settings[it.key()] = it.value();
    if (saveSettings())
        return true;
    m_settings = before;
    emit settingsChanged();
    return false;
}

bool Decisions::setRemindersOn(bool on) {
    return changeSettings({{"enabled", on}});
}

bool Decisions::setIntervalMinutes(int minutes) {
    return changeSettings({{"interval_minutes", std::clamp(minutes, 15, 1440)}});
}

bool Decisions::setActiveHours(const QString &from, const QString &to) {
    if (!clockPattern().match(from).hasMatch() || !clockPattern().match(to).hasMatch()) {
        m_saveError = tr("Hours are written as HH:MM, from 00:00 to 23:59.");
        emit settingsChanged();
        return false;
    }
    return changeSettings({{"active_from", from}, {"active_to", to}});
}

void Decisions::loadSnoozes() {
    QString error;
    const QVariantMap s = m_dir.isEmpty() ? QVariantMap() : readJson(m_dir + "/snooze.json", &error);
    const QString said = m_snoozeReadError;
    m_snoozeReadError = error.isEmpty() ? QString()
        : tr("The snoozes can't be read (%1); nothing counts as snoozed until one is set here.").arg(error);
    if (error.isEmpty())
        m_snoozes = s.value("snoozes").toMap();
    if (m_snoozeReadError != said)
        emit settingsChanged();
}

bool Decisions::saveSnoozes() {
    if (m_dir.isEmpty())
        return false;
    // Ended ones go. A snooze until it changes stays while its decision is
    // open, and a week after it was set even when the decision is missing
    // (a card being rewritten, an agent closed for now).
    const QDateTime t = now();
    QSet<QString> open;
    for (const auto &v : m_raw)
        open.insert(v.toMap().value("key").toString());
    for (auto it = m_snoozes.begin(); it != m_snoozes.end();) {
        const QVariantMap s = it.value().toMap();
        const QDateTime at = parseTime(s.value("at"));
        const bool ended = s.value("mode").toString() == "change"
            ? !open.contains(it.key()) && (!at.isValid() || at.secsTo(t) > 7 * 86400)
            : parseTime(s.value("until")) <= t;
        it = ended ? m_snoozes.erase(it) : std::next(it);
    }
    QString error;
    if (!writeJson(m_dir + "/snooze.json", QVariantMap{{"v", 1}, {"snoozes", m_snoozes}}, &error)) {
        m_saveError = tr("The snooze couldn't be saved: %1").arg(error);
        emit settingsChanged();
        return false;
    }
    m_snoozeReadError.clear();
    if (!m_saveError.isEmpty()) {
        m_saveError.clear();
        emit settingsChanged();
    }
    return true;
}

void Decisions::writeAppState(const QStringList &deciding, const QStringList &reopened) {
    if (m_dir.isEmpty())
        return;
    // Rewritten when it changes, and every 5 minutes so the script knows the
    // app still runs (it ignores this file after 10).
    const QDateTime t = now();
    const QVariantMap content{{"deciding", deciding}, {"reopened", [&] {
        QVariantList list;
        for (const QString &k : reopened) {
            const int slash = k.indexOf('/');
            if (slash > 0)
                list << QVariant(QStringList{k.left(slash), k.mid(slash + 1)});
        }
        return list;
    }()}};
    if (content == m_appState && m_appStateAt.isValid() && m_appStateAt.secsTo(t) < 300)
        return;
    QVariantMap file = content;
    file["v"] = 1;
    file["at"] = t.toString(Qt::ISODate);
    QString error;
    if (!writeJson(m_dir + "/app.json", file, &error)) {
        qWarning("Decisions: reminders/app.json couldn't be written: %s", qPrintable(error));
        return;  // tried again on the next update
    }
    m_appState = content;
    m_appStateAt = t;
}

bool Decisions::snooze(const QString &key, const QString &mode) {
    QVariantMap item;
    for (const auto &v : m_raw)
        if (v.toMap().value("key").toString() == key)
            item = v.toMap();
    if (item.isEmpty() || !QStringList{"hour", "today", "change"}.contains(mode))
        return false;
    const QDateTime t = now();
    QVariantMap s{{"mode", mode}, {"at", t.toString(Qt::ISODate)}, {"fingerprint", item.value("fingerprint")}};
    if (mode == "hour")
        s["until"] = t.addSecs(3600).toString(Qt::ISODate);
    else if (mode == "today")
        s["until"] = QDateTime(t.date().addDays(1), QTime(0, 0), t.timeZone()).toString(Qt::ISODate);
    const QVariant before = m_snoozes.value(key);
    m_snoozes[key] = s;
    if (!saveSnoozes()) {
        if (before.isValid())
            m_snoozes[key] = before;
        else
            m_snoozes.remove(key);
        return false;
    }
    resort();
    return true;
}

bool Decisions::unsnooze(const QString &key) {
    if (!m_snoozes.contains(key))
        return false;
    const QVariant before = m_snoozes.take(key);
    if (!saveSnoozes()) {
        m_snoozes[key] = before;
        return false;
    }
    resort();
    return true;
}

QVariantMap Decisions::snoozeOf(const QString &key) const {
    for (const auto &v : m_raw) {
        const QVariantMap item = v.toMap();
        if (item.value("key").toString() == key)
            return snoozed(item, now()) ? QVariantMap{{"mode", m_snoozes.value(key).toMap().value("mode")},
                                                      {"until", m_snoozes.value(key).toMap().value("until")}}
                                        : QVariantMap();
    }
    return {};
}

bool Decisions::snoozed(const QVariantMap &item, const QDateTime &t) const {
    const QVariantMap s = m_snoozes.value(item.value("key").toString()).toMap();
    if (s.isEmpty())
        return false;
    if (s.value("mode").toString() == "change")
        return s.value("fingerprint").toString() == item.value("fingerprint").toString();
    const QDateTime until = parseTime(s.value("until"));
    return until.isValid() && t < until;
}

void Decisions::reloadState() {
    QVariantMap out;
    if (!m_dir.isEmpty()) {
        QString error;
        const QVariantMap s = readJson(m_dir + "/state.json", &error);
        if (!error.isEmpty()) {
            out["error"] = tr("The reminder script's state can't be read: %1").arg(error);
        } else if (s.isEmpty()) {
            out["missing"] = true;
        } else {
            const QDateTime last = parseTime(s.value("last_run"));
            out["lastRun"] = last.isValid() ? last.toLocalTime().toString("HH:mm") : QString();
            out["lastRunAt"] = s.value("last_run");
            // The timer runs every minute: ten without a run means it's off.
            out["stale"] = !last.isValid() || last.secsTo(now()) > 600;
            out["stalled"] = s.value("stalled").toBool();
            out["herdrOk"] = s.value("herdr_ok", true).toBool();
            out["error"] = s.value("error").toString();
            QVariantMap notice = s.value("last_notice").toMap();
            const QDateTime at = parseTime(notice.value("at"));
            if (at.isValid())
                notice["time"] = at.toLocalTime().toString(at.toLocalTime().date() == now().date() ? "HH:mm" : "d MMM HH:mm");
            out["lastNotice"] = notice;
        }
    }
    if (out != m_reminderState) {
        m_reminderState = out;
        emit reminderStateChanged();
    }
}
