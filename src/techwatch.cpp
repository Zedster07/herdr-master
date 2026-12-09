#include "techwatch.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QCryptographicHash>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QRegularExpression>
#include <QUrl>
#include <algorithm>

#include "links.h"

const QStringList TechWatch::kStatuses{"proposed", "approved", "declined", "needs-info"};
const QStringList TechWatch::kDecisions{"approve", "decline", "needs-info"};

namespace {
const QRegularExpression kId("^T-\\d{1,6}$");
// A herdr agent name: no spaces, nothing that reads as markup.
const QRegularExpression kAgent("^[A-Za-z0-9][A-Za-z0-9_.-]{0,63}$");

QString text(const QJsonValue &v, int max) {
    QString s = v.isString() ? v.toString() : v.isDouble() ? QString::number(v.toDouble()) : QString();
    s = s.trimmed();
    return s.size() > max ? s.left(max - 1) + "…" : s;
}
}  // namespace

TechWatch::TechWatch(const Config &config, QObject *parent) : QObject(parent), m_config(config) {
    // techwatch.py writes atomically, an agent may add several at once: one
    // read once they're done.
    m_debounce.setSingleShot(true);
    m_debounce.setInterval(200);
    connect(&m_debounce, &QTimer::timeout, this, [this] {
        refresh();
        rearm();
    });
    connect(&m_watcher, &QFileSystemWatcher::directoryChanged, &m_debounce, qOverload<>(&QTimer::start));
    // While the view is open, also every few seconds: a watcher can miss
    // a folder that's made later, or a file rewritten in place.
    m_poll.setInterval(3000);
    connect(&m_poll, &QTimer::timeout, this, &TechWatch::refresh);
    m_fallback.setInterval(30000);
    connect(&m_fallback, &QTimer::timeout, this, &TechWatch::refresh);
    if (!m_config.folder.isEmpty()) {
        refresh();
        rearm();
    }
}

TechWatch::~TechWatch() {
    for (auto &r : m_running) {
        r.process->disconnect(this);
        r.process->kill();
        r.process->waitForFinished(1000);
    }
}

bool TechWatch::available() const {
    // The store alone (a request already there) is enough to show it; the
    // script alone too (master's set-up, nothing proposed yet).
    return canDecide() || !m_requests.isEmpty() || !m_problems.isEmpty();
}

QString TechWatch::whyNoDecisions() const {
    if (m_config.script.isEmpty() || !QFileInfo(m_config.script).isFile())
        return tr("Decisions need techwatch.py, which isn't at %1: the requests can be read, not decided.")
            .arg(m_config.script.isEmpty() ? tr("its usual place") : m_config.script);
    if (!m_config.storeMatches)
        return tr("Decisions are off in this run: its state folder isn't the one techwatch.py keeps requests in.");
    return QString();
}

int TechWatch::proposedCount() const {
    return int(std::count_if(m_requests.cbegin(), m_requests.cend(),
                             [](const QVariantMap &r) { return r.value("status") == "proposed"; }));
}

void TechWatch::setWatching(bool on) {
    if (on == m_poll.isActive())
        return;
    if (on) {
        refresh();
        m_poll.start();
    } else {
        m_poll.stop();
    }
    emit watchingChanged();
}

// The folder, or while it doesn't exist yet the nearest one above it.
void TechWatch::rearm() {
    if (!m_watcher.directories().isEmpty())
        m_watcher.removePaths(m_watcher.directories());
    QString dir = m_config.folder;
    while (!QFileInfo(dir).isDir() && dir != "/" && !dir.isEmpty())
        dir = QFileInfo(dir).absolutePath();
    const bool watched = QFileInfo(dir).isDir() && m_watcher.addPath(dir);
    if (!watched) {
        // Still noticed, more slowly (the badge mustn't go stale).
        qWarning("techwatch: can't watch %s; looking every 30 seconds instead", qPrintable(dir));
        m_fallback.start();
    } else {
        m_fallback.stop();
    }
}

void TechWatch::refresh() {
    QList<QVariantMap> requests;
    QStringList problems;
    const QDir dir(m_config.folder);
    // A folder that's there but can't be read isn't "nothing proposed".
    if (!m_config.folder.isEmpty() && dir.exists() && !QFileInfo(m_config.folder).isReadable())
        problems << tr("%1 can't be read.").arg(m_config.folder);
    const QStringList files = m_config.folder.isEmpty() ? QStringList()
                                                        : dir.entryList({"T-*.json"}, QDir::Files, QDir::Name);
    for (const QString &name : files) {
        QFile f(dir.filePath(name));
        if (!f.open(QIODevice::ReadOnly)) {
            problems << tr("%1 can't be read (%2).").arg(name, f.errorString());
            continue;
        }
        QJsonParseError error;
        const QByteArray bytes = f.readAll();
        const QJsonDocument doc = QJsonDocument::fromJson(bytes, &error);
        if (error.error != QJsonParseError::NoError || !doc.isObject()) {
            problems << tr("%1 isn't a request (%2).").arg(name, error.error != QJsonParseError::NoError ? error.errorString() : tr("not an object"));
            continue;
        }
        const QJsonObject o = doc.object();
        const QString id = o["id"].toString();
        const QString agent = o["agent"].toString();
        const QString status = o["status"].toString();
        QString why;
        if (!kId.match(id).hasMatch() || name != id + ".json")
            why = tr("its id isn't T-<number> matching the file name");
        else if (!kAgent.match(agent).hasMatch())
            why = tr("its agent isn't a plain name");
        else if (!kStatuses.contains(status))
            why = tr("unknown status \"%1\"").arg(status.left(30));
        else if (text(o["title"], 300).isEmpty() || text(o["technology"], 200).isEmpty())
            why = tr("no title or technology");
        if (!why.isEmpty()) {
            problems << tr("%1 is left out: %2.").arg(name, why);
            continue;
        }
        const auto readEvidence = [](const QJsonArray &list) {
            QVariantList evidence;
            for (const QJsonValue &e : list) {
                QString target = text(e, 2000);
                if (target.startsWith("file://"))
                    target = QUrl(target).toLocalFile();
                if (target.isEmpty())
                    continue;
                // A URL opens in the browser, a path the way card links do;
                // anything else (a relative path: relative to what?) is shown
                // as text.
                QString kind = "text";
                if (target.startsWith("http://") || target.startsWith("https://"))
                    kind = "url";
                else if (target.startsWith('/') || target == "~" || target.startsWith("~/"))
                    kind = Links::kindOf(target);
                evidence << QVariantMap{{"target", target}, {"kind", kind}};
            }
            return evidence;
        };
        const QVariantList evidence = readEvidence(o["evidence"].toArray());
        // Other agents backing it (techwatch.py support): {agent, at, note,
        // evidence}. Missing: none. An entry without a plain agent name is
        // said, not dropped silently.
        QVariantList supporters;
        const QJsonValue sv = o["supporters"];
        if (!sv.isUndefined() && !sv.isNull() && !sv.isArray())
            problems << tr("%1: supporters isn't a list; they aren't shown.").arg(name);
        int badSupporters = 0, repeated = 0;
        QStringList seen{agent};  // its own agent doesn't back it
        const auto wrongType = [](const QJsonValue &v, bool list) {
            return !v.isUndefined() && !v.isNull() && (list ? !v.isArray() : !v.isString());
        };
        for (const QJsonValue &s : sv.toArray()) {
            const QJsonObject so = s.toObject();
            const QString who = so["agent"].toString().trimmed();
            if (!s.isObject() || !kAgent.match(who).hasMatch() || wrongType(so["note"], false)
                || wrongType(so["at"], false) || wrongType(so["evidence"], true)) {
                ++badSupporters;
                continue;
            }
            if (seen.contains(who)) {
                ++repeated;
                continue;
            }
            seen << who;
            if (supporters.size() >= 50) {
                problems << tr("%1: more than 50 supporters; the first 50 are shown.").arg(name);
                break;
            }
            supporters << QVariantMap{{"agent", who}, {"at", text(so["at"], 40)}, {"note", text(so["note"], 3000)},
                                      {"evidence", readEvidence(so["evidence"].toArray())}};
        }
        if (repeated)
            problems << tr("%1: a supporter is listed twice, or is its own agent; shown once.").arg(name);
        if (badSupporters)
            problems << (badSupporters == 1 ? tr("%1: a supporter can't be read; the others are shown.").arg(name)
                                            : tr("%1: %2 supporters can't be read; the others are shown.").arg(name).arg(badSupporters));
        requests << QVariantMap{{"id", id},
                                {"agent", agent},
                                {"role", text(o["role"], 64)},
                                {"roleTitle", text(o["role_title"], 120)},
                                {"emoji", text(o["emoji"], 16)},
                                {"title", text(o["title"], 300)},
                                {"kind", text(o["kind"], 30)},
                                {"technology", text(o["technology"], 200)},
                                {"current", text(o["current"], 200)},
                                {"scope", text(o["scope"], 500)},
                                {"why", text(o["why"], 6000)},
                                {"benefit", text(o["benefit"], 6000)},
                                {"evidence", evidence},
                                {"maturity", text(o["maturity"], 2000)},
                                {"risk", text(o["risk"], 2000)},
                                {"effort", text(o["effort"], 10)},
                                {"status", status},
                                {"createdAt", text(o["created_at"], 40)},
                                {"decidedAt", text(o["decided_at"], 40)},
                                {"userNote", text(o["user_note"], 2000)},
                                {"supporters", supporters},
                                // Filed despite a similar request: why it's a different change.
                                {"distinctNote", text(o["distinct_note"], 2000)},
                                {"version", QString::fromLatin1(QCryptographicHash::hash(bytes, QCryptographicHash::Sha1).toHex().left(16))}};
    }
    // A decision the file now shows is done: no longer "sent".
    for (const QVariantMap &r : requests) {
        const QString id = r.value("id").toString();
        if (m_sent.contains(id) && m_sent.value(id) == r.value("status").toString())
            m_sent.remove(id);
    }
    // An error belongs to the request as it was: decided or changed since
    // (elsewhere), or gone, it no longer applies.
    for (auto it = m_errorStatus.begin(); it != m_errorStatus.end();) {
        const auto r = std::find_if(requests.cbegin(), requests.cend(),
                                    [&it](const QVariantMap &q) { return q.value("id") == it.key(); });
        if (!m_running.contains(it.key()) && (r == requests.cend() || r->value("status") != it.value())) {
            m_errors.remove(it.key());
            it = m_errorStatus.erase(it);
        } else {
            ++it;
        }
    }
    if (requests == m_requests && problems == m_problems)
        return;
    const bool wasAvailable = available();
    m_requests = requests;
    m_problems = problems;
    ++m_revision;
    emit changed();
    if (!wasAvailable && available())
        rearm();
}

QVariantMap TechWatch::withState(const QVariantMap &r) const {
    QVariantMap out = r;
    const QString id = r.value("id").toString();
    out["phase"] = phaseOf(id);
    out["error"] = m_errors.value(id);
    return out;
}

QString TechWatch::phaseOf(const QString &id) const {
    if (m_running.contains(id))
        return "deciding";
    return m_sent.contains(id) ? "sent" : QString();
}

QVariantList TechWatch::groups(const QString &filter, const QStringList &keep) const {
    QHash<QString, QList<QVariantMap>> by;
    for (const QVariantMap &r : m_requests) {
        const QString status = r.value("status").toString();
        const bool shown = filter == "all" || keep.contains(r.value("id").toString())
                           || (filter == "proposed" ? (status == "proposed" || status == "needs-info") : status == filter);
        if (shown)
            by[r.value("agent").toString()] << withState(r);
    }
    QStringList agents = by.keys();
    std::sort(agents.begin(), agents.end());
    QVariantList list;
    for (const QString &agent : agents) {
        QList<QVariantMap> rs = by.value(agent);
        // Newest first: ids count up.
        std::sort(rs.begin(), rs.end(), [](const QVariantMap &a, const QVariantMap &b) {
            return a.value("id").toString().mid(2).toInt() > b.value("id").toString().mid(2).toInt();
        });
        QVariantList requests;
        for (const auto &r : rs)
            requests << r;
        // The newest request names the role (a role can change hands).
        list << QVariantMap{{"agent", agent},
                            {"emoji", rs.first().value("emoji")},
                            {"roleTitle", rs.first().value("roleTitle")},
                            {"requests", requests}};
    }
    return list;
}

QString TechWatch::statusFor(const QString &decision) {
    if (decision == "approve")
        return "approved";
    if (decision == "decline")
        return "declined";
    return decision == "needs-info" ? "needs-info" : QString();
}

QString TechWatch::oneLine(const QString &text) {
    return QString(text).replace(QRegularExpression("[\\r\\n\\t]+"), " ").trimmed();
}

bool TechWatch::decide(const QString &id, const QString &decision, const QString &note, const QString &version,
                       QString *why) {
    // Said on the request too, not only in a passing toast.
    auto fail = [this, why, &id](const QString &text, bool onRequest = true) {
        if (why)
            *why = text;
        if (onRequest && kId.match(id).hasMatch()) {
            m_errors.insert(id, text);
            const auto r = std::find_if(m_requests.cbegin(), m_requests.cend(),
                                        [&id](const QVariantMap &q) { return q.value("id") == id; });
            m_errorStatus.insert(id, r == m_requests.cend() ? QString() : r->value("status").toString());
            emit changed();
        }
        return false;
    };
    if (!canDecide())
        return fail(whyNoDecisions());
    if (!kId.match(id).hasMatch() || !kDecisions.contains(decision))
        return fail(tr("Not a request or a decision: %1 %2.").arg(id.left(20), decision.left(20)), false);
    if (m_running.contains(id))
        return fail(tr("%1 is already being decided.").arg(id), false);
    // Decided and sent, the file not showing it yet: not twice.
    if (m_sent.contains(id))
        return fail(tr("%1 was already decided and sent; its file doesn't show it yet.").arg(id), false);
    // As the file is now, not as the view last saw it.
    refresh();
    const auto it = std::find_if(m_requests.cbegin(), m_requests.cend(),
                                 [&id](const QVariantMap &r) { return r.value("id") == id; });
    if (it == m_requests.cend())
        return fail(tr("%1 isn't in %2 any more.").arg(id, m_config.folder));
    const QString status = it->value("status").toString();
    if (status != "proposed" && status != "needs-info")
        return fail(tr("%1 was already decided (%2).").arg(id, status));
    if (!version.isEmpty() && it->value("version").toString() != version)
        return fail(tr("%1 was changed since it was shown: look at it again, then decide.").arg(id));
    const QString agent = it->value("agent").toString();
    const QString line = oneLine(note);
    if (decision == "needs-info" && line.isEmpty())
        return fail(tr("Say what you'd like to know about %1 in the note.").arg(id));

    auto *process = new QProcess(this);
    auto *timeout = new QTimer(process);
    timeout->setSingleShot(true);
    timeout->setInterval(kTimeoutMs);
    process->setProgram(m_config.python);
    // An argument list, no shell; --note= so a note starting with "-"
    // isn't read as an option.
    process->setArguments({m_config.script, "decide", id, decision, "--note=" + line});
    m_running.insert(id, Running{process, agent, decision, line, timeout});
    m_errors.remove(id);
    m_errorStatus.remove(id);
    m_sent.remove(id);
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
        // The last lines say what went wrong (a Python traceback ends there).
        if (err.size() > 600)
            err = "…" + err.right(599);
        if (timedOut && status != QProcess::NormalExit)
            err = tr("techwatch.py didn't finish in %n seconds", "", kTimeoutMs / 1000);
        else if (err.isEmpty())
            err = status == QProcess::NormalExit ? tr("techwatch.py stopped with code %1").arg(code) : tr("techwatch.py crashed");
        finished(id, false, err, status != QProcess::NormalExit);
    });
    timeout->start();
    process->start();
    emit changed();
    return true;
}

void TechWatch::finishRunning(int ms) {
    for (const QString &id : m_running.keys()) {
        QProcess *p = m_running.value(id).process;
        // finished() runs from here, so decided() is still emitted.
        if (p && !p->waitForFinished(ms))
            qWarning("techwatch: %s still deciding at quit; stopped", qPrintable(id));
    }
}

QStringList TechWatch::decidedIds() const {
    QStringList ids;
    for (const QVariantMap &r : m_requests)
        if (r.value("status") == "approved" || r.value("status") == "declined")
            ids << r.value("id").toString();
    return ids;
}

void TechWatch::finished(const QString &id, bool ok, const QString &error, bool stopped) {
    if (!m_running.contains(id))
        return;
    const Running run = m_running.take(id);
    run.process->deleteLater();
    QString err = error;
    if (ok) {
        m_sent.insert(id, statusFor(run.decision));
        m_errors.remove(id);
    } else {
        // Stopped after it had rewritten the request: say so, rather than
        // "not decided". A refusal it explained (already decided elsewhere)
        // is shown as it said it.
        refresh();
        for (const QVariantMap &r : m_requests)
            if (stopped && r.value("id") == id && r.value("status") == statusFor(run.decision))
                err = tr("%1 is %2 in its file, but techwatch.py didn't finish (%3), so its other steps "
                         "(the role file on approve) may not have run").arg(id, statusFor(run.decision), error);
        QString now;
        for (const QVariantMap &r : m_requests)
            if (r.value("id") == id)
                now = r.value("status").toString();
        m_errors.insert(id, err);
        m_errorStatus.insert(id, now);
    }
    emit decided(id, run.agent, run.decision, run.note, ok, err);
    ++m_revision;
    refresh();
    emit changed();
}
