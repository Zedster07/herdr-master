#include "scout.h"

#include <QCryptographicHash>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLocale>
#include <QProcessEnvironment>
#include <QRegularExpression>
#include <QSaveFile>
#include <QThread>
#include <QUrl>
#include <algorithm>
#include <cerrno>
#include <fcntl.h>
#include <sys/file.h>
#include <unistd.h>

const QStringList Scout::kStatuses{"new", "interested", "applied", "dismissed", "done", "expired"};
const QStringList Scout::kDecisions{"interested", "applied", "dismiss", "done"};
const QStringList Scout::kKinds{"event", "competition", "accelerator", "grant", "investor",
                                "program", "perk", "call", "media", "other"};

namespace {
const QRegularExpression kId("^O-\\d{1,6}$");
const QRegularExpression kDate("^\\d{4}-\\d\\d-\\d\\d$");

QString text(const QJsonValue &v, int max) {
    QString s = v.isString() ? v.toString() : v.isDouble() ? QString::number(v.toDouble()) : QString();
    s = s.trimmed();
    return s.size() > max ? s.left(max - 1) + "…" : s;
}

// Where it takes place: English country names, "Online" for remote ones.
// Missing: none (shown as "Unknown"). A lone string is taken. Spelled as
// scout.py's norm_countries does (first letter capital), so a hand-edited
// "morocco" is the same chip as "Morocco". What can't be read is said in
// *why (the opportunity is still listed).
QStringList countryNames(const QJsonValue &v, QString *why) {
    QStringList out;
    if (!v.isUndefined() && !v.isNull() && !v.isArray() && !v.isString())
        *why = QObject::tr("countries isn't a list");
    const QJsonArray list = v.isArray() ? v.toArray() : v.isString() ? QJsonArray{v} : QJsonArray{};
    int skipped = 0;
    for (const QJsonValue &c : list) {
        if (!c.isString()) {
            ++skipped;
            continue;
        }
        QString name = c.toString().simplified();
        if (name.size() > 100) {
            ++skipped;
            continue;
        }
        if (name.compare("online", Qt::CaseInsensitive) == 0 || name.compare("remote", Qt::CaseInsensitive) == 0
            || name.compare("virtual", Qt::CaseInsensitive) == 0)
            name = QStringLiteral("Online");
        if (!name.isEmpty())
            name[0] = name[0].toUpper();
        if (!name.isEmpty() && !out.contains(name, Qt::CaseInsensitive))
            out << name;
    }
    if (skipped)
        *why = skipped == 1 ? QObject::tr("a country entry can't be read")
                            : QObject::tr("%1 country entries can't be read").arg(skipped);
    return out;
}

// The flag of an English country name, from Qt's own territory names
// (offline); 🌐 for Online; "" when the name isn't one Qt knows.
QString flag(const QString &name) {
    static QHash<QString, QString> cache;
    if (name == "Online")
        return QStringLiteral("🌐");
    const QString key = name.toLower();
    if (auto it = cache.constFind(key); it != cache.cend())
        return *it;
    static const QHash<QString, QString> aliases{{"usa", "united states"}, {"us", "united states"},
        {"uk", "united kingdom"}, {"uae", "united arab emirates"}, {"ivory coast", "côte d’ivoire"},
        {"cote d'ivoire", "côte d’ivoire"}, {"côte d'ivoire", "côte d’ivoire"}, {"drc", "congo - kinshasa"},
        {"democratic republic of the congo", "congo - kinshasa"}, {"republic of the congo", "congo - brazzaville"},
        {"czech republic", "czechia"}, {"turkey", "türkiye"}, {"bosnia and herzegovina", "bosnia & herzegovina"},
        {"trinidad and tobago", "trinidad & tobago"}, {"antigua and barbuda", "antigua & barbuda"},
        {"saint kitts and nevis", "st. kitts & nevis"}, {"saint lucia", "st. lucia"}, {"cabo verde", "cape verde"},
        {"hong kong", "hong kong sar china"}, {"macau", "macao sar china"}, {"macao", "macao sar china"},
        {"burma", "myanmar"}, {"palestine", "palestinian territories"}, {"russian federation", "russia"},
        {"republic of korea", "south korea"}, {"korea", "south korea"}};
    const QString want = aliases.value(key, key);
    QString out;
    for (int t = 1; t <= int(QLocale::LastTerritory) && out.isEmpty(); ++t) {
        const auto territory = QLocale::Territory(t);
        if (QLocale::territoryToString(territory).toLower() != want)
            continue;
        const QString code = QLocale::territoryToCode(territory);
        if (code.size() == 2 && code.at(0).isLetter() && code.at(1).isLetter())
            for (const QChar ch : code.toUpper())
                out += QString::fromUcs4(std::array<char32_t, 1>{char32_t(0x1F1E6 + (ch.unicode() - 'A'))}.data(), 1);
    }
    cache.insert(key, out);
    return out;
}

// YYYY-MM-DD, or "" (also the compact YYYYMMDD Python's fromisoformat takes).
QString date(const QJsonValue &v) {
    const QString s = v.toString().trimmed();
    if (kDate.match(s).hasMatch() && QDate::fromString(s, Qt::ISODate).isValid())
        return s;
    const QDate compact = QDate::fromString(s, "yyyyMMdd");
    return s.size() == 8 && compact.isValid() ? compact.toString(Qt::ISODate) : QString();
}

// What a date field holds when it isn't one the app reads ("" otherwise),
// so a real deadline is never shown as "no deadline".
QString unreadDate(const QJsonValue &v) {
    if (v.isNull() || v.isUndefined())
        return QString();
    const QString s = v.isString() ? v.toString().trimmed() : QString::fromUtf8(QJsonDocument(QJsonArray{v}).toJson(QJsonDocument::Compact)).mid(1).chopped(1);
    return !s.isEmpty() && date(v).isEmpty() ? s.left(40) : QString();
}

// A link that opens in the browser, or "" (only http and https).
QString webLink(const QJsonValue &v) {
    const QString s = text(v, 2000);
    return s.startsWith("https://", Qt::CaseInsensitive) || s.startsWith("http://", Qt::CaseInsensitive) ? s : QString();
}

// "2026-12-07T15:02:00Z" -> "16:02" (local), "5 Dec 16:02" on another day.
QString localTime(const QJsonValue &v) {
    const QDateTime t = QDateTime::fromString(v.toString(), Qt::ISODate).toLocalTime();
    if (!t.isValid())
        return QString();
    return t.date() == QDate::currentDate() ? t.toString("HH:mm") : QLocale().toString(t, "d MMM HH:mm");
}

// scout.py and scout-daily.py replace their files atomically, but a reader
// can still meet one mid-write (another tool, a copy): read again before
// calling it broken. bytes: what was read last.
QJsonDocument readJson(const QString &path, QString *why, QByteArray *bytes = nullptr) {
    for (int attempt = 0; attempt < 3; ++attempt) {
        if (attempt > 0)
            QThread::msleep(20);
        QFile f(path);
        if (!f.open(QIODevice::ReadOnly)) {
            if (why)
                *why = f.errorString();
            if (!f.exists())
                return QJsonDocument();
            continue;
        }
        const QByteArray data = f.readAll();
        QJsonParseError error;
        const QJsonDocument doc = QJsonDocument::fromJson(data, &error);
        if (bytes)
            *bytes = data;
        if (error.error == QJsonParseError::NoError && doc.isObject()) {
            if (why)
                why->clear();
            return doc;
        }
        if (why)
            *why = error.error != QJsonParseError::NoError ? error.errorString() : QStringLiteral("not an object");
    }
    return QJsonDocument();
}
}  // namespace

Scout::Scout(const Config &config, QObject *parent) : QObject(parent), m_config(config), m_today(QDate::currentDate()) {
    m_debounce.setSingleShot(true);
    m_debounce.setInterval(200);
    connect(&m_debounce, &QTimer::timeout, this, [this] {
        refresh();
        rearm();
    });
    connect(&m_watcher, &QFileSystemWatcher::directoryChanged, &m_debounce, qOverload<>(&QTimer::start));
    connect(&m_watcher, &QFileSystemWatcher::fileChanged, &m_debounce, qOverload<>(&QTimer::start));
    m_poll.setInterval(4000);
    connect(&m_poll, &QTimer::timeout, this, &Scout::refresh);
    m_fallback.setInterval(30000);
    connect(&m_fallback, &QTimer::timeout, this, &Scout::refresh);
    // Days left count down at midnight, whether or not a file changed.
    m_day.setInterval(60000);
    connect(&m_day, &QTimer::timeout, this, [this] {
        if (QDate::currentDate() == m_today)
            return;
        m_today = QDate::currentDate();
        ++m_revision;
        emit changed();
    });
    m_day.start();
    if (!m_config.folder.isEmpty()) {
        loadSeen();
        refresh();
        rearm();
    }
}

Scout::~Scout() {
    for (auto &r : m_running) {
        r.process->disconnect(this);
        r.process->kill();
        r.process->waitForFinished(1000);
    }
    // A scan waits (hours, maybe) for scout to be idle: let go, never killed.
    if (m_scanProcess && m_scanProcess->state() != QProcess::NotRunning) {
        m_scanProcess->disconnect(this);
        m_scanProcess->setParent(nullptr);
    }
}

bool Scout::available() const {
    return canDecide() || !m_opps.isEmpty() || !m_problems.isEmpty() || scanAvailable();
}

QString Scout::whyNoDecisions() const {
    if (m_config.script.isEmpty() || !QFileInfo(m_config.script).isFile())
        return tr("Decisions need scout.py, which isn't at %1: the opportunities can be read, not triaged.")
            .arg(m_config.script.isEmpty() ? tr("its usual place") : m_config.script);
    return QString();
}

QString Scout::scanWhyNot() const {
    if (m_config.dailyScript.isEmpty() || !QFileInfo(m_config.dailyScript).isFile())
        return tr("Scan now needs scout-daily.py, which isn't at %1.")
            .arg(m_config.dailyScript.isEmpty() ? tr("its usual place") : m_config.dailyScript);
    if (!m_config.scanStoreMatches)
        return tr("Scan now is off in this run: its state folder isn't the one scout-daily.py uses.");
    return QString();
}

int Scout::newCount() const {
    return int(std::count_if(m_opps.cbegin(), m_opps.cend(),
                             [](const QVariantMap &o) { return o.value("status") == "new"; }));
}

void Scout::setWatching(bool on) {
    if (on == m_watching)
        return;
    m_watching = on;
    m_banner.clear();
    m_bannerIds.clear();
    if (on) {
        refresh();  // and the unread go to the banner
    }
    if (on || scanBusy())
        m_poll.start();
    else
        m_poll.stop();
    ++m_revision;
    emit changed();
}

// The folder and its opps folder (or the nearest ones above while they
// don't exist yet), and the files that grow or are rewritten in place.
void Scout::rearm() {
    if (!m_watcher.directories().isEmpty())
        m_watcher.removePaths(m_watcher.directories());
    if (!m_watcher.files().isEmpty())
        m_watcher.removePaths(m_watcher.files());
    bool watched = true;
    for (QString dir : {m_config.folder + "/opps", m_config.folder}) {
        while (!QFileInfo(dir).isDir() && dir != "/" && !dir.isEmpty())
            dir = QFileInfo(dir).absolutePath();
        if (QFileInfo(dir).isDir() && !m_watcher.directories().contains(dir))
            watched = m_watcher.addPath(dir) && watched;
    }
    // Appended to, not replaced: the folder doesn't change.
    if (QFileInfo::exists(m_config.folder + "/alerts.jsonl"))
        m_watcher.addPath(m_config.folder + "/alerts.jsonl");
    if (!watched) {
        qWarning("scout: can't watch the scout folder; looking every 30 seconds instead");
        m_fallback.start();
    } else {
        m_fallback.stop();
    }
}

void Scout::readOpps(QList<QVariantMap> *opps, QStringList *problems, bool *retry) const {
    const QDir dir(m_config.folder + "/opps");
    if (!dir.exists())
        return;
    if (!QFileInfo(dir.path()).isReadable()) {
        *problems << tr("%1 can't be read.").arg(dir.path());
        return;
    }
    for (const QString &name : dir.entryList({"O-*.json"}, QDir::Files, QDir::Name)) {
        QString why;
        QByteArray bytes;
        const QJsonDocument doc = readJson(dir.filePath(name), &why, &bytes);
        if (!doc.isObject()) {
            if (!QFileInfo::exists(dir.filePath(name)))
                continue;  // gone meanwhile
            *problems << tr("%1 can't be read (%2).").arg(name, why);
            *retry = true;
            // Shown as last read meanwhile (a file mid-replace isn't gone).
            const QString id = name.chopped(5);
            for (const QVariantMap &was : m_opps)
                if (was.value("id") == id)
                    opps->append(was);
            continue;
        }
        const QJsonObject o = doc.object();
        const QString id = o["id"].toString();
        const QString status = o["status"].toString();
        if (!kId.match(id).hasMatch() || name != id + ".json") {
            *problems << tr("%1 is left out: its id isn't O-<number> matching the file name.").arg(name);
            continue;
        }
        if (!kStatuses.contains(status)) {
            *problems << tr("%1 is left out: unknown status \"%2\".").arg(name, status.left(30));
            continue;
        }
        if (text(o["title"], 300).isEmpty()) {
            *problems << tr("%1 is left out: no title.").arg(name);
            continue;
        }
        QVariantList evidence;
        for (const QJsonValue &e : o["evidence"].toArray()) {
            const QString target = text(e, 2000);
            if (!target.isEmpty())
                evidence << QVariantMap{{"target", target}, {"url", !webLink(e).isEmpty()}};
        }
        const int fit = qBound(0, o["fit"].isDouble() ? o["fit"].toInt() : o["fit"].toString().trimmed().toInt(), 5);
        const QString badDates = QStringList{unreadDate(o["deadline"]).isEmpty() ? QString() : tr("deadline \"%1\"").arg(unreadDate(o["deadline"])),
                                             unreadDate(o["start"]).isEmpty() ? QString() : tr("start \"%1\"").arg(unreadDate(o["start"])),
                                             unreadDate(o["end"]).isEmpty() ? QString() : tr("end \"%1\"").arg(unreadDate(o["end"]))}
                                     .filter(QRegularExpression(".")).join(", ");
        const QString kind = text(o["kind"], 30);
        QString countriesWhy;
        const QStringList names = countryNames(o["countries"], &countriesWhy);
        if (!countriesWhy.isEmpty())
            *problems << tr("%1: %2; it's listed with the countries that could.").arg(name, countriesWhy);
        opps->append(QVariantMap{{"id", id},
                                 {"title", text(o["title"], 300)},
                                 {"kind", kind.isEmpty() ? QStringLiteral("other") : kind},
                                 {"org", text(o["org"], 200)},
                                 {"url", webLink(o["url"])},
                                 {"urlText", text(o["url"], 2000)},
                                 {"source", text(o["source"], 200)},
                                 {"summary", text(o["summary"], 6000)},
                                 {"why", text(o["why"], 6000)},
                                 {"fit", fit},
                                 {"deadline", date(o["deadline"])},
                                 // Dates that are there but can't be read: said on the row.
                                 {"badDates", badDates},
                                 {"start", date(o["start"])},
                                 {"end", date(o["end"])},
                                 {"location", text(o["location"], 200)},
                                 {"countries", names},
                                 {"flags", [&] { QStringList f; for (const QString &c : names) f << flag(c); return f; }()},
                                 {"cost", text(o["cost"], 200)},
                                 {"eligibility", text(o["eligibility"], 3000)},
                                 {"offer", text(o["offer"], 3000)},
                                 {"ask", text(o["ask"], 3000)},
                                 {"evidence", evidence},
                                 {"status", status},
                                 {"foundAt", text(o["found_at"], 40)},
                                 {"decidedAt", text(o["decided_at"], 40)},
                                 {"userNote", text(o["user_note"], 2000)},
                                 {"alerted", o["alerted"].toBool()},
                                 // false: the official page couldn't be read; the
                                 // lead rests on 2+ independent reports. Missing: true.
                                 {"verified", o["verified"].isBool() ? o["verified"].toBool() : true},
                                 {"version", QString::fromLatin1(QCryptographicHash::hash(bytes, QCryptographicHash::Sha1).toHex().left(16))}});
    }
}

void Scout::readAlerts(bool *retry, QStringList *problems) {
    QFile f(m_config.folder + "/alerts.jsonl");
    QList<Alert> alerts;
    if (f.exists() && !f.open(QIODevice::ReadOnly)) {
        *problems << tr("alerts.jsonl can't be read (%1): alerts aren't counted.").arg(f.errorString());
        return;  // the ones read before stay
    }
    if (f.isOpen()) {
        const QList<QByteArray> lines = f.readAll().split('\n');
        for (int i = 0; i < lines.size(); ++i) {
            const QByteArray line = lines.at(i).trimmed();
            if (line.isEmpty())
                continue;
            const QJsonObject o = QJsonDocument::fromJson(line).object();
            if (o.isEmpty()) {
                // The last line may still be being written: read it next time.
                if (i == lines.size() - 1)
                    *retry = true;
                else
                    qWarning("scout: alerts.jsonl line %d can't be read; skipped", i + 1);
                continue;
            }
            alerts << Alert{o["at"].toString(),
                            QVariantMap{{"at", localTime(o["at"])},
                                        {"id", text(o["id"], 20)},
                                        {"title", text(o["title"], 300)},
                                        {"reason", text(o["reason"], 300)},
                                        {"url", webLink(o["url"])}}};
        }
    }
    m_alerts = alerts;
}

void Scout::readScan(bool *retry, QStringList *problems) {
    QString why;
    const QJsonDocument doc = readJson(m_config.folder + "/scan.json", &why);
    if (!doc.isObject() && QFileInfo::exists(m_config.folder + "/scan.json")) {
        *problems << tr("scan.json can't be read (%1): the scan state shown may be old.").arg(why);
        *retry = true;
        return;  // the last one read stays
    }
    const QJsonObject o = doc.object();
    const QJsonObject m = o["manual"].toObject();
    QString state = m["state"].toString();
    if (!state.isEmpty() && state != "queued" && state != "sent" && state != "failed" && state != "gave-up") {
        qWarning("scout: unknown scan state \"%s\"", qPrintable(state.left(30)));
        state.clear();
    }
    const QString lastDate = date(o["last_date"]);
    m_scan = QVariantMap{{"lastDate", lastDate.isEmpty() ? QString() : QLocale().toString(QDate::fromString(lastDate, Qt::ISODate), "d MMM")},
                         {"lastSentAt", localTime(o["last_sent_at"])},
                         {"requestedAtRaw", m["requested_at"].toString()},
                         {"requestedAt", localTime(m["requested_at"])},
                         {"sentAt", localTime(m["sent_at"])},
                         {"error", text(m["error"], 600)},
                         // Why a queued scan waits, when the script only logged it
                         // (herdr couldn't be read): its last ERROR line since.
                         {"logError", state == "queued" ? lastLogError(m["requested_at"].toString()) : QString()}};
    m_scanState = state;
}

void Scout::refresh() {
    const QString stateWas = m_scanState, errorWas = m_scanError;
    const QVariantMap scanWas = m_scan;
    const int alertsWas = int(m_alerts.size()), bannerWas = int(m_banner.size()), unreadWas = unreadCount();
    const bool startingWas = scanStarting();
    const int sentWas = int(m_sent.size());
    QList<QVariantMap> opps;
    QStringList problems;
    bool retry = false;
    if (!m_config.folder.isEmpty()) {
        readOpps(&opps, &problems, &retry);
        readAlerts(&retry, &problems);
        readScan(&retry, &problems);

        const bool ours = m_scanProcess && m_scanProcess->state() != QProcess::NotRunning;
        if (m_waitingForScan && !m_scan.value("requestedAtRaw").toString().isEmpty()
            && m_scan.value("requestedAtRaw").toString() != m_lastRequestedAt)
            m_waitingForScan = false;
        if (m_scanState == "queued") {
            if (!ours && !scanLockHeld())
                m_scanState = "stopped";  // its script is gone (a reboot)
        } else if (!ours && scanLockHeld()) {
            m_scanState = "locked";
        }
        // A later scan: an earlier start's error no longer applies.
        if (!m_scanError.isEmpty() && !m_waitingForScan && m_scan.value("requestedAtRaw").toString() != m_scanErrorAt
            && m_scanState != "" && m_scanState != "stopped" && m_scanState != "locked")
            m_scanError.clear();
        if (scanBusy() || ours || m_watching)
            m_poll.start();
        else
            m_poll.stop();
    }
    // A file mid-replace is read again shortly; one that stays broken
    // isn't read in a loop (the watcher and the poll still look).
    if (retry && m_retries < 5) {
        ++m_retries;
        m_debounce.start(500);
    } else if (!retry) {
        m_retries = 0;
    }
    if (!m_seenError.isEmpty())
        problems << m_seenError;
    // A scan that ended badly is said, also when the tab is closed.
    const bool wasGoing = stateWas == "queued" || stateWas == "locked" || startingWas;
    if (wasGoing && (m_scanState == "failed" || m_scanState == "gave-up") && m_scanError.isEmpty())
        emit notice(m_scanState == "failed" ? tr("The scout scan failed: %1").arg(m_scan.value("error").toString())
                                            : tr("The scout scan gave up: %1").arg(m_scan.value("error").toString()));
    // Decided and sent: "sent" until the file shows it, or (changed by
    // someone else meanwhile, or gone) for 10 seconds at most.
    for (auto it = m_sent.begin(); it != m_sent.end();) {
        const auto o = std::find_if(opps.cbegin(), opps.cend(), [&it](const QVariantMap &q) { return q.value("id") == it.key(); });
        if ((o != opps.cend() && o->value("status") == it.value().status) || it.value().at.elapsed() > 10000)
            it = m_sent.erase(it);
        else
            ++it;
    }
    for (auto it = m_errorStatus.begin(); it != m_errorStatus.end();) {
        const auto o = std::find_if(opps.cbegin(), opps.cend(), [&it](const QVariantMap &q) { return q.value("id") == it.key(); });
        if (!m_running.contains(it.key()) && (o == opps.cend() || o->value("status") != it.value())) {
            m_errors.remove(it.key());
            it = m_errorStatus.erase(it);
        } else {
            ++it;
        }
    }
    // The open tab: what arrives is seen, and shown in the banner.
    if (m_watching) {
        for (const Alert &a : unread()) {
            const QString key = a.at + "|" + a.shown.value("id").toString();
            if (!m_bannerIds.contains(key)) {
                m_bannerIds << key;
                m_banner.prepend(a.shown);  // newest first
            }
        }
        markSeen();
    }
    // Only when something changed: the list is rebuilt on each change
    // (a poll every few seconds mustn't take the focus from a note).
    if (opps == m_opps && problems == m_problems && sentWas == m_sent.size() && stateWas == m_scanState && errorWas == m_scanError
        && scanWas == m_scan && alertsWas == m_alerts.size() && bannerWas == m_banner.size()
        && unreadWas == unreadCount() && startingWas == scanStarting())
        return;
    const bool wasAvailable = available();
    m_opps = opps;
    m_problems = problems;
    ++m_revision;
    emit changed();
    if (!wasAvailable && available())
        rearm();
}

QList<Scout::Alert> Scout::unread() const {
    // alerts.jsonl only grows: what's after the lines seen. If it was cut
    // or replaced (the line seen isn't where it was), by time instead.
    if (m_seenCount > 0 && m_seenCount <= m_alerts.size() && m_alerts.at(m_seenCount - 1).at == m_seenAt)
        return m_alerts.mid(m_seenCount);
    QList<Alert> out;
    for (const Alert &a : m_alerts)
        if (a.at > m_seenAt)
            out << a;
    return out;
}

void Scout::markSeen() {
    if (m_alerts.isEmpty() || (m_seenCount == m_alerts.size() && m_seenAt == m_alerts.last().at))
        return;
    m_seenCount = int(m_alerts.size());
    m_seenAt = m_alerts.last().at;
    if (m_config.seenFile.isEmpty())
        return;
    QDir().mkpath(QFileInfo(m_config.seenFile).absolutePath());
    QSaveFile f(m_config.seenFile);
    const bool ok = f.open(QIODevice::WriteOnly)
                    && f.write(QJsonDocument(QJsonObject{{"alertsSeenAt", m_seenAt}, {"alertsSeen", m_seenCount}}).toJson()) > 0
                    && f.commit();
    // Said in the tab: else every alert is new again after a restart.
    m_seenError = ok ? QString() : tr("%1 can't be written (%2): the alerts seen are forgotten at the next start.")
                                       .arg(m_config.seenFile, f.errorString());
}

void Scout::loadSeen() {
    if (m_config.seenFile.isEmpty())
        return;
    QString why;
    const QJsonDocument doc = readJson(m_config.seenFile, &why);
    if (!doc.isObject() && QFileInfo::exists(m_config.seenFile))
        m_seenError = tr("%1 can't be read (%2): the alerts are counted as new.").arg(m_config.seenFile, why);
    const QJsonObject o = doc.object();
    m_seenAt = o["alertsSeenAt"].toString();
    m_seenCount = o["alertsSeen"].toInt();
}

void Scout::dismissBanner() {
    if (m_banner.isEmpty())
        return;
    m_banner.clear();
    ++m_revision;
    emit changed();
}

bool Scout::inCountries(const QVariantMap &opp, const QStringList &countries) {
    if (countries.isEmpty())
        return true;
    const QStringList own = opp.value("countries").toStringList();
    if (own.isEmpty())
        return countries.contains(kUnknownCountry);
    for (const QString &c : own)
        if (countries.contains(c))
            return true;
    return false;
}

QVariantList Scout::countryCounts(const QVariantList &opps) {
    QHash<QString, int> counts;
    QHash<QString, QString> flags;
    for (const QVariant &o : opps) {
        const QVariantMap m = o.toMap();
        const QStringList own = m.value("countries").toStringList();
        const QStringList ownFlags = m.value("flags").toStringList();
        if (own.isEmpty())
            ++counts[kUnknownCountry];
        for (int i = 0; i < own.size(); ++i) {
            ++counts[own[i]];
            flags.insert(own[i], ownFlags.value(i));
        }
    }
    QStringList names = counts.keys();
    // Algeria first, then A to Z, then Online, then Unknown.
    auto rank = [](const QString &n) { return n == "Algeria" ? 0 : n == "Online" ? 2 : n == kUnknownCountry ? 3 : 1; };
    std::sort(names.begin(), names.end(), [&](const QString &a, const QString &b) {
        if (rank(a) != rank(b))
            return rank(a) < rank(b);
        return QString::localeAwareCompare(a, b) < 0;
    });
    QVariantList out;
    for (const QString &n : names)
        out << QVariantMap{{"name", n}, {"count", counts.value(n)}, {"flag", flags.value(n)}};
    return out;
}

QVariantList Scout::countries(const QString &status, const QString &kind, const QStringList &keep) const {
    // Every country found in any opportunity is offered; counted within the
    // status and kind shown (so a country can read 0 there).
    QVariantList all;
    for (const QVariantMap &o : m_opps)
        all << o;
    QHash<QString, int> shown;
    for (const QVariant &c : countryCounts(list(status, kind, keep)))
        shown.insert(c.toMap().value("name").toString(), c.toMap().value("count").toInt());
    QVariantList out;
    for (const QVariant &c : countryCounts(all)) {
        QVariantMap m = c.toMap();
        m["count"] = shown.value(m.value("name").toString());
        out << m;
    }
    return out;
}

QVariantList Scout::list(const QString &status, const QString &kind, const QStringList &keep, const QStringList &countries) const {
    QList<QVariantMap> shown;
    const QDate today = QDate::currentDate();
    for (const QVariantMap &o : m_opps) {
        const QString s = o.value("status").toString();
        const bool byStatus = status == "all" || (status == "open" ? (s == "new" || s == "interested") : s == status);
        const bool byKind = kind.isEmpty() || o.value("kind") == kind;
        const bool kept = keep.contains(o.value("id").toString());
        if (!(byKind && inCountries(o, countries) && (byStatus || kept)))
            continue;
        QVariantMap out = o;
        const QString deadline = o.value("deadline").toString();
        out["daysLeft"] = deadline.isEmpty() ? QVariant() : QVariant(today.daysTo(QDate::fromString(deadline, Qt::ISODate)));
        const QString id = o.value("id").toString();
        out["phase"] = m_running.contains(id) ? QStringLiteral("deciding") : m_sent.contains(id) ? QStringLiteral("sent") : QString();
        out["error"] = m_errors.value(id);
        shown << out;
    }
    std::sort(shown.begin(), shown.end(), [](const QVariantMap &a, const QVariantMap &b) {
        const QString da = a.value("deadline").toString(), db = b.value("deadline").toString();
        if (da != db) {
            if (da.isEmpty() || db.isEmpty())
                return db.isEmpty();  // none last
            return da < db;
        }
        if (a.value("fit").toInt() != b.value("fit").toInt())
            return a.value("fit").toInt() > b.value("fit").toInt();
        return a.value("id").toString().mid(2).toInt() > b.value("id").toString().mid(2).toInt();
    });
    QVariantList list;
    for (const auto &o : shown)
        list << o;
    return list;
}

QStringList Scout::kinds() const {
    QStringList present;
    for (const QVariantMap &o : m_opps)
        if (!present.contains(o.value("kind").toString()))
            present << o.value("kind").toString();
    QStringList out;
    for (const QString &k : kKinds)
        if (present.contains(k))
            out << k;
    for (const QString &k : present)  // one scout.py doesn't know yet
        if (!out.contains(k))
            out << k;
    return out;
}

QString Scout::statusFor(const QString &decision) {
    if (decision == "dismiss")
        return "dismissed";
    return kDecisions.contains(decision) ? decision : QString();
}

QString Scout::oneLine(const QString &text) {
    return QString(text).replace(QRegularExpression("[\\r\\n\\t]+"), " ").trimmed();
}

bool Scout::decide(const QString &id, const QString &decision, const QString &note, const QString &version, QString *why) {
    auto fail = [this, why, &id](const QString &text, bool onOpp = true) {
        if (why)
            *why = text;
        if (onOpp && kId.match(id).hasMatch()) {
            m_errors.insert(id, text);
            const auto o = std::find_if(m_opps.cbegin(), m_opps.cend(), [&id](const QVariantMap &q) { return q.value("id") == id; });
            m_errorStatus.insert(id, o == m_opps.cend() ? QString() : o->value("status").toString());
            ++m_revision;
            emit changed();
        }
        return false;
    };
    if (!canDecide())
        return fail(whyNoDecisions());
    if (!kId.match(id).hasMatch() || !kDecisions.contains(decision))
        return fail(tr("Not an opportunity or a decision: %1 %2.").arg(id.left(20), decision.left(20)), false);
    if (m_running.contains(id))
        return fail(tr("%1 is already being recorded.").arg(id), false);
    if (m_sent.contains(id))
        return fail(tr("%1 was just decided and sent; its file doesn't show it yet.").arg(id), false);
    refresh();
    const auto it = std::find_if(m_opps.cbegin(), m_opps.cend(), [&id](const QVariantMap &o) { return o.value("id") == id; });
    if (it == m_opps.cend())
        return fail(tr("%1 isn't in %2 any more.").arg(id, m_config.folder + "/opps"));
    if (it->value("status") == statusFor(decision))
        return fail(tr("%1 is already %2.").arg(id, statusFor(decision)));
    if (!version.isEmpty() && it->value("version").toString() != version)
        return fail(tr("%1 was changed since it was shown: look at it again, then decide.").arg(id));
    const QString line = oneLine(note);

    auto *process = new QProcess(this);
    auto *timeout = new QTimer(process);
    timeout->setSingleShot(true);
    timeout->setInterval(kTimeoutMs);
    process->setProgram(m_config.python);
    // An argument list, no shell; --note= so a note starting with "-"
    // isn't read as an option.
    process->setArguments({m_config.script, "decide", id, decision, "--note=" + line});
    QProcessEnvironment env = QProcessEnvironment::systemEnvironment();
    env.insert("SCOUT_STATE", m_config.folder);  // the store shown, always
    process->setProcessEnvironment(env);
    m_running.insert(id, Running{process, decision, line, timeout});
    m_errors.remove(id);
    m_errorStatus.remove(id);
    connect(timeout, &QTimer::timeout, process, [process] { process->kill(); });
    connect(process, &QProcess::errorOccurred, this, [this, id, process](QProcess::ProcessError error) {
        if (error == QProcess::FailedToStart)
            finished(id, false, tr("%1 couldn't be started: %2").arg(m_config.python, process->errorString()));
    });
    connect(process, &QProcess::finished, this, [this, id, process, timeout](int code, QProcess::ExitStatus status) {
        const bool timedOut = !timeout->isActive();
        timeout->stop();
        if (status == QProcess::NormalExit && code == 0) {
            finished(id, true, QString());
            return;
        }
        QString err = QString::fromUtf8(process->readAllStandardError()).trimmed();
        if (err.isEmpty())
            err = QString::fromUtf8(process->readAllStandardOutput()).trimmed();
        if (err.size() > 600)
            err = "…" + err.right(599);
        if (timedOut && status != QProcess::NormalExit)
            err = tr("scout.py didn't finish in %n seconds", "", kTimeoutMs / 1000);
        else if (err.isEmpty())
            err = status == QProcess::NormalExit ? tr("scout.py stopped with code %1").arg(code) : tr("scout.py crashed");
        finished(id, false, err);
    });
    timeout->start();
    process->start();
    ++m_revision;
    emit changed();
    return true;
}

void Scout::finishRunning(int ms) {
    for (const QString &id : m_running.keys()) {
        QProcess *p = m_running.value(id).process;
        if (p && !p->waitForFinished(ms))
            qWarning("scout: %s still being recorded at quit; stopped", qPrintable(id));
    }
}

void Scout::finished(const QString &id, bool ok, const QString &error) {
    if (!m_running.contains(id))
        return;
    const Running run = m_running.take(id);
    run.process->deleteLater();
    if (ok) {
        Sent sent{statusFor(run.decision), {}};
        sent.at.start();
        m_sent.insert(id, sent);
        QTimer::singleShot(10500, this, &Scout::refresh);
        m_errors.remove(id);
    } else {
        refresh();
        QString now;
        for (const QVariantMap &o : m_opps)
            if (o.value("id") == id)
                now = o.value("status").toString();
        m_errors.insert(id, error);
        m_errorStatus.insert(id, now);
    }
    emit decided(id, run.decision, run.note, ok, error);
    refresh();
    ++m_revision;  // its phase changed, whatever the files say
    emit changed();
}

// scout-daily.py --now holds .scan.lock (flock) while a scan is queued.
bool Scout::scanLockHeld() const {
    const int fd = ::open(QFile::encodeName(m_config.folder + "/.scan.lock").constData(), O_RDONLY | O_CLOEXEC);
    if (fd < 0)
        return false;
    bool held = false;
    if (::flock(fd, LOCK_SH | LOCK_NB) == 0)
        ::flock(fd, LOCK_UN);
    else
        held = errno == EWOULDBLOCK;
    ::close(fd);
    return held;
}

QString Scout::lastLogError(const QString &requestedAt) const {
    const QDateTime since = QDateTime::fromString(requestedAt, Qt::ISODate).toLocalTime();
    QFile f(m_config.folder + "/scan.log");
    if (!since.isValid() || !f.open(QIODevice::ReadOnly))
        return QString();
    f.seek(qMax<qint64>(0, f.size() - 8192));
    const QStringList lines = QString::fromUtf8(f.readAll()).split('\n', Qt::SkipEmptyParts);
    for (auto it = lines.crbegin(); it != lines.crend(); ++it) {
        const QDateTime at = QDateTime::fromString(it->left(19), "yyyy-MM-dd HH:mm:ss");
        if (!at.isValid())
            continue;
        if (at < since.addSecs(-1))
            break;
        const int e = it->indexOf("ERROR ");
        if (e >= 0)
            return it->mid(e + 6).left(300);
    }
    return QString();
}

QString Scout::scanLogSince(qint64 offset) const {
    QFile f(m_config.folder + "/scan.log");
    if (!f.open(QIODevice::ReadOnly) || !f.seek(qMin(offset, f.size())))
        return QString();
    const QStringList lines = QString::fromUtf8(f.readAll()).split('\n', Qt::SkipEmptyParts);
    // Its own log lines start with a time; what it printed when it failed
    // (a refusal, a traceback) doesn't.
    static const QRegularExpression stamped("^\\d{4}-\\d\\d-\\d\\d \\d\\d:\\d\\d:\\d\\d ");
    QStringList said;
    for (const QString &l : lines)
        if (!stamped.match(l).hasMatch())
            said << l;
    QString out = (said.isEmpty() ? lines : said).join('\n').trimmed();
    if (out.size() > 600)
        out = "…" + out.right(599);
    return out;
}

bool Scout::startScan(QString *why) {
    auto fail = [this, why](const QString &text) {
        if (why)
            *why = text;
        if (!scanBusy()) {
            m_scanError = text;
            m_scanErrorAt = m_scan.value("requestedAtRaw").toString();
            ++m_revision;
            emit changed();
        }
        return false;
    };
    if (!scanAvailable())
        return fail(scanWhyNot());
    refresh();
    if (scanBusy() || scanLockHeld())
        return fail(tr("A scan is already queued."));
    if (!QDir().mkpath(m_config.folder))
        return fail(tr("%1 can't be made.").arg(m_config.folder));
    m_lastRequestedAt = m_scan.value("requestedAtRaw").toString();
    m_logOffset = QFileInfo(m_config.folder + "/scan.log").size();
    m_scanError.clear();

    QStringList args{m_config.dailyScript, "--now"};
    if (m_config.maxHours >= 0)
        args << "--max-hours" << QString::number(m_config.maxHours);
    auto *process = new QProcess(this);
    process->setProgram(m_config.python);
    process->setArguments(args);
    // Its own session, no terminal, output to its log: it waits on after
    // the app quits.
    process->setUnixProcessParameters(QProcess::UnixProcessFlag::CreateNewSession
                                      | QProcess::UnixProcessFlag::CloseFileDescriptors
                                      | QProcess::UnixProcessFlag::IgnoreSigPipe);
    process->setStandardInputFile(QProcess::nullDevice());
    process->setStandardOutputFile(m_config.folder + "/scan.log", QIODevice::Append);
    process->setStandardErrorFile(m_config.folder + "/scan.log", QIODevice::Append);
    m_scanProcess = process;
    m_waitingForScan = true;
    m_scanInStart = true;
    connect(process, &QProcess::errorOccurred, this, [this, process](QProcess::ProcessError e) {
        if (e != QProcess::FailedToStart)
            return;
        m_scanError = tr("The scan didn't start: %1").arg(process->errorString());
        m_scanErrorAt = m_scan.value("requestedAtRaw").toString();
        m_waitingForScan = false;
        process->deleteLater();
        if (!m_scanInStart)  // else startScan() returns it
            emit notice(m_scanError);
        refresh();
        ++m_revision;  // changed before refresh() looked: said here
        emit changed();
    });
    connect(process, &QProcess::finished, this, [this, process](int code, QProcess::ExitStatus status) {
        refresh();  // scan.json as it left it
        const bool started = !m_waitingForScan;
        m_waitingForScan = false;
        process->deleteLater();
        QString err;
        if (status == QProcess::NormalExit && code == 3) {
            err = tr("A scan is already queued.");
        } else if (status != QProcess::NormalExit || code != 0) {
            QString said = scanLogSince(m_logOffset);
            if (said.isEmpty())
                said = status == QProcess::NormalExit ? tr("exit code %1").arg(code) : tr("it crashed");
            err = started ? tr("The scan stopped: %1").arg(said) : tr("The scan didn't start: %1").arg(said);
        }
        if (!err.isEmpty()) {
            m_scanError = err;
            m_scanErrorAt = m_scan.value("requestedAtRaw").toString();
            emit notice(err);
        }
        refresh();
        ++m_revision;
        emit changed();
    });
    process->start();
    m_scanInStart = false;
    if (process->state() == QProcess::NotRunning && !m_scanError.isEmpty()) {
        if (why)
            *why = m_scanError;
        ++m_revision;
        emit changed();
        return false;
    }
    m_poll.start();
    ++m_revision;
    emit changed();
    return true;
}
