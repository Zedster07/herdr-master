#include "researchrun.h"

#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLocale>
#include <QRegularExpression>
#include <cerrno>
#include <fcntl.h>
#include <sys/file.h>
#include <unistd.h>

namespace {
// "2026-12-07T15:02:00Z" -> "16:02" (local; "5 Dec 16:02" on another
// day), or "" when it isn't a time.
QString localTime(const QJsonValue &v) {
    const QDateTime t = QDateTime::fromString(v.toString(), Qt::ISODate).toLocalTime();
    if (!t.isValid())
        return QString();
    return t.date() == QDate::currentDate() ? t.toString("HH:mm") : QLocale().toString(t, "d MMM HH:mm");
}

QStringList names(const QJsonValue &v) {
    QStringList out;
    for (const QJsonValue &n : v.toArray())
        if (n.isString() && !n.toString().isEmpty())
            out << n.toString().left(64);
    return out;
}
}  // namespace

ResearchRun::ResearchRun(const Config &config, QObject *parent) : QObject(parent), m_config(config) {
    m_debounce.setSingleShot(true);
    m_debounce.setInterval(150);
    connect(&m_debounce, &QTimer::timeout, this, [this] {
        refresh();
        rearm();
    });
    connect(&m_watcher, &QFileSystemWatcher::directoryChanged, &m_debounce, qOverload<>(&QTimer::start));
    // While a run goes on, also every few seconds (and so a run whose
    // script died is noticed).
    m_poll.setInterval(5000);
    connect(&m_poll, &QTimer::timeout, this, &ResearchRun::refresh);
    if (!m_config.folder.isEmpty()) {
        refresh();
        rearm();
    }
}

ResearchRun::~ResearchRun() {
    // The run outlives the app (it may wait hours for a busy agent): its
    // QProcess is let go, never destroyed, since that would kill it. It's
    // in its own session and writes to the log, not to us.
    if (m_process && m_process->state() != QProcess::NotRunning) {
        m_process->disconnect(this);
        m_process->setParent(nullptr);
    }
}

QString ResearchRun::whyNot() const {
    if (m_config.script.isEmpty() || !QFileInfo(m_config.script).isFile())
        return tr("Research runs need techwatch-daily.py, which isn't at %1.")
            .arg(m_config.script.isEmpty() ? tr("its usual place") : m_config.script);
    if (!m_config.storeMatches)
        return tr("Research runs are off in this run: its state folder isn't the one techwatch-daily.py uses.");
    return QString();
}

void ResearchRun::rearm() {
    if (!m_watcher.directories().isEmpty())
        m_watcher.removePaths(m_watcher.directories());
    QString dir = m_config.folder;
    while (!QFileInfo(dir).isDir() && dir != "/" && !dir.isEmpty())
        dir = QFileInfo(dir).absolutePath();
    if (QFileInfo(dir).isDir() && !m_watcher.addPath(dir))
        qWarning("research run: can't watch %s; progress shows every 5 seconds while a run goes on", qPrintable(dir));
}

// The script holds .run.lock (flock) for the whole run.
bool ResearchRun::lockHeld() const {
    const int fd = ::open(QFile::encodeName(m_config.folder + "/.run.lock").constData(), O_RDONLY | O_CLOEXEC);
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

void ResearchRun::refresh() {
    QVariantMap run;
    QString state;
    QFile f(m_config.folder + "/run.json");
    if (f.open(QIODevice::ReadOnly)) {
        QJsonParseError error;
        const QJsonObject o = QJsonDocument::fromJson(f.readAll(), &error).object();
        if (error.error != QJsonParseError::NoError)
            qWarning("research run: %s can't be read (%s)", qPrintable(f.fileName()), qPrintable(error.errorString()));
        state = o["state"].toString();
        if (!o.isEmpty()) {
            QVariantList sent;
            for (const QJsonValue &s : o["sent"].toArray())
                sent << QVariantMap{{"agent", s["agent"].toString().left(64)}, {"at", localTime(s["at"])}};
            const QStringList requested = names(o["requested"]);
            run = QVariantMap{{"id", o["id"].toString().left(40)},
                              {"startedAt", localTime(o["started_at"])},
                              {"endedAt", localTime(o["ended_at"])},
                              {"requested", requested},
                              {"queued", names(o["queued"])},
                              {"sent", sent},
                              {"gone", names(o["gone"])},
                              {"failed", names(o["failed"])}};
            // Prompts that failed: agent -> {reason, attempts, at}.
            QVariantMap errors;
            const QJsonObject errs = o["errors"].toObject();
            for (auto it = errs.begin(); it != errs.end(); ++it) {
                const QJsonObject e = it.value().toObject();
                QString reason = e["reason"].toString().simplified();
                if (reason.isEmpty())
                    reason = tr("unknown");
                if (reason.size() > 160)
                    reason = reason.left(159) + "…";
                errors.insert(it.key().left(64), QVariantMap{{"reason", reason},
                                                             {"attempts", e["attempts"].toInt()},
                                                             {"at", localTime(e["at"])}});
            }
            run["errors"] = errors;
            // Chosen here but not asked: the script only asks agents with a
            // role in its team.json, which can differ from the app's.
            if (o["id"].toString() == m_ourRunId) {
                QStringList notAsked;
                for (const QString &a : m_chosen)
                    if (!requested.contains(a))
                        notAsked << a;
                run["notAsked"] = notAsked;
            }
        }
        if (state != "running" && state != "done" && state != "gave-up") {
            if (!state.isEmpty())
                qWarning("research run: unknown state \"%s\" in run.json", qPrintable(state.left(30)));
            state.clear();
        }
    }
    const bool ours = m_process && m_process->state() != QProcess::NotRunning;
    if (m_waitingForRun && !run.value("id").toString().isEmpty() && run.value("id").toString() != m_lastRunId) {
        m_waitingForRun = false;
        m_ourRunId = run.value("id").toString();
        // Now that its run.json is there, the "not asked" list can be made.
        if (!m_chosen.isEmpty()) {
            QStringList notAsked;
            for (const QString &a : m_chosen)
                if (!run.value("requested").toStringList().contains(a))
                    notAsked << a;
            run["notAsked"] = notAsked;
        }
    }
    if (state == "running") {
        // Says running, but its script is gone (nothing holds the lock): it
        // stopped without finishing; a new run can start.
        if (!ours && !lockHeld())
            state = "stopped";
    } else if (!ours && lockHeld()) {
        // A run holds the lock (started elsewhere, or its run.json not
        // written yet or unreadable): it's going, its progress unknown.
        state = "locked";
    }
    // A new run, or one going: an earlier start's error no longer applies.
    if (!m_error.isEmpty() && !m_waitingForRun && run.value("id").toString() != m_errorRunId
        && (state == "running" || state == "done" || state == "gave-up"))
        m_error.clear();
    const bool changedNow = run != m_run || state != m_state;
    m_run = run;
    m_state = state;
    // Looked at every few seconds while a run goes on (or ours runs), so a
    // run that dies without a word is still noticed.
    if (busy() || ours)
        m_poll.start();
    else
        m_poll.stop();
    if (changedNow)
        emit changed();
}

QString ResearchRun::logSince(qint64 offset) const {
    QFile f(m_config.folder + "/daily.log");
    if (!f.open(QIODevice::ReadOnly) || !f.seek(qMin(offset, f.size())))
        return QString();
    const QStringList lines = QString::fromUtf8(f.readAll()).split('\n', Qt::SkipEmptyParts);
    // The script's own log lines start with a time; what it printed when it
    // failed (a refusal, a traceback) doesn't, and may be buried among
    // them (the hourly timer writes there too).
    static const QRegularExpression stamped("^\\d{4}-\\d\\d-\\d\\d \\d\\d:\\d\\d:\\d\\d ");
    QStringList said;
    for (const QString &l : lines)
        if (!stamped.match(l).hasMatch())
            said << l;
    QString text = (said.isEmpty() ? lines : said).join('\n').trimmed();
    if (text.size() > 600)
        text = "…" + text.right(599);
    return text;
}

bool ResearchRun::start(const QStringList &agents, QString *why) {
    auto fail = [this, why](const QString &text) {
        if (why)
            *why = text;
        // A click while a run goes on is only told (the progress stays shown).
        if (!busy()) {
            setError(text);
            emit changed();
        }
        return false;
    };
    if (!available())
        return fail(whyNot());
    refresh();
    if (busy() || lockHeld())
        return fail(tr("A research run is already in progress."));
    for (const QString &a : agents)
        if (a.isEmpty() || a.contains(',') || a.startsWith('-') || a.contains(QRegularExpression("\\s")))
            return fail(tr("\"%1\" can't be passed to techwatch-daily.py as an agent name.").arg(a.left(40)));
    if (!QDir().mkpath(m_config.folder))
        return fail(tr("%1 can't be made.").arg(m_config.folder));
    m_lastRunId = m_run.value("id").toString();
    m_logOffset = QFileInfo(m_config.folder + "/daily.log").size();
    m_error.clear();
    m_chosen = agents;
    m_ourRunId.clear();

    // Always the agents shown and ticked: the script's own list could hold
    // others the user never saw.
    QStringList args{m_config.script, "--now"};
    if (!agents.isEmpty())
        args << "--agents" << agents.join(',');
    if (m_config.maxHours >= 0)
        args << "--max-hours" << QString::number(m_config.maxHours);
    auto *process = new QProcess(this);
    process->setProgram(m_config.python);
    process->setArguments(args);
    // Its own session (setsid), no terminal, output to its log: it runs on
    // after the app quits.
    process->setUnixProcessParameters(QProcess::UnixProcessFlag::CreateNewSession
                                      | QProcess::UnixProcessFlag::CloseFileDescriptors
                                      | QProcess::UnixProcessFlag::IgnoreSigPipe);
    process->setStandardInputFile(QProcess::nullDevice());
    process->setStandardOutputFile(m_config.folder + "/daily.log", QIODevice::Append);
    process->setStandardErrorFile(m_config.folder + "/daily.log", QIODevice::Append);
    m_process = process;
    m_waitingForRun = true;
    connect(process, &QProcess::errorOccurred, this, [this, process](QProcess::ProcessError e) {
        if (e != QProcess::FailedToStart)
            return;
        setError(tr("The research run didn't start: %1").arg(process->errorString()));
        m_waitingForRun = false;
        process->deleteLater();
        if (!m_inStart)  // else start() returns it
            emit notice(m_error);
        refresh();
        emit changed();
    });
    connect(process, &QProcess::finished, this, [this, process](int code, QProcess::ExitStatus status) {
        refresh();  // its run.json may be there, not yet seen
        const bool started = !m_waitingForRun;
        m_waitingForRun = false;
        process->deleteLater();
        if (status == QProcess::NormalExit && code == 3) {
            setError(tr("A research run is already in progress."));
        } else if (status != QProcess::NormalExit || code != 0) {
            QString said = logSince(m_logOffset);
            if (said.isEmpty())
                said = status == QProcess::NormalExit ? tr("exit code %1").arg(code) : tr("it crashed");
            setError(started ? tr("The research run stopped: %1").arg(said)
                             : tr("The research run didn't start: %1").arg(said));
        }
        if (!m_error.isEmpty())
            emit notice(m_error);
        refresh();
        emit changed();
    });
    m_inStart = true;
    process->start();
    m_inStart = false;
    if (process->state() == QProcess::NotRunning && !m_error.isEmpty()) {
        if (why)
            *why = m_error;
        emit changed();
        return false;
    }
    m_poll.start();
    emit changed();
    return true;
}

void ResearchRun::setError(const QString &text) {
    m_error = text;
    // The run shown when it went wrong: a later one clears it.
    m_errorRunId = m_run.value("id").toString();
}
