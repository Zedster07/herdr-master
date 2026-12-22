#include "masterreply.h"

#include "herdrrun.h"
#include "links.h"
#include "sessions.h"
#include "workspaces.h"

#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QTextDocument>

MasterReply::MasterReply(const QString &program, const QString &sessionsDir, const QString &projectsDir,
                         QObject *parent)
    : QObject(parent), m_program(program), m_sessionsDir(sessionsDir), m_projectsDir(projectsDir) {
    m_debounce.setSingleShot(true);
    m_debounce.setInterval(300);
    connect(&m_debounce, &QTimer::timeout, this, &MasterReply::readMore);
    connect(&m_watcher, &QFileSystemWatcher::fileChanged, this, [this] { m_debounce.start(); });
    // A restarted or resumed master keeps its pane but gets a new pid.
    m_recheck.setInterval(30000);
    connect(&m_recheck, &QTimer::timeout, this, &MasterReply::resolve);
    m_recheck.start();
    m_problem = tr("Looking for %1's conversation…").arg(m_name);
}

QString MasterReply::time() const {
    if (!m_at.isValid())
        return {};
    const QDateTime local = m_at.toLocalTime();
    return local.date() == QDate::currentDate() ? local.toString("HH:mm") : local.toString("d MMM HH:mm");
}

// ---- parsing -----------------------------------------------------------------

bool MasterReply::Parser::feed(const QByteArray &line) {
    if (!line.contains("\"assistant\"") && !line.contains("\"user\""))
        return false;  // quick skip: snapshots, api requests, metadata
    const QJsonObject o = QJsonDocument::fromJson(line).object();
    if (o.isEmpty() || o["isSidechain"].toBool())
        return false;
    const QString type = o["type"].toString();
    const QJsonObject message = o["message"].toObject();
    if (type == "user") {
        // A real message from the user starts a new turn. Tool results,
        // meta lines and notifications don't.
        if (o["isMeta"].toBool() || o["origin"].toObject()["kind"].toString() != "human")
            return false;
        turnText.clear();
        turnAt.clear();
        return false;
    }
    if (type != "assistant")
        return false;
    for (const auto &item : message["content"].toArray()) {
        const QJsonObject c = item.toObject();
        if (c["type"].toString() == "text" && !c["text"].toString().trimmed().isEmpty()) {
            turnText = c["text"].toString();
            turnAt = o["timestamp"].toString();
        }
    }
    if (message["stop_reason"].toString() != "end_turn" || turnText.isEmpty())
        return false;
    if (turnText == text && turnAt == at)
        return false;
    text = turnText;
    at = turnAt;
    return true;
}

// ---- finding the transcript -------------------------------------------------

void MasterReply::setProblem(const QString &problem) {
    if (problem == m_problem)
        return;
    m_problem = problem;
    emit changed();
}

void MasterReply::setName(const QString &name) {
    if (name == m_name)
        return;
    m_name = name;
    // Another agent: its pane and reply are not the old ones.
    if (!m_file.isEmpty())
        m_watcher.removePath(m_file);
    m_file.clear();
    m_pane.clear();
    m_pid = 0;
    m_offset = 0;
    m_partial.clear();
    m_parser = Parser();
    m_text.clear();
    m_preview.clear();
    m_linked.clear();
    m_at = QDateTime();
    m_links.clear();
    emit changed();
}

void MasterReply::setAgent(const QString &pane, const QString &status, bool herdrAvailable) {
    const QString before = m_status;
    m_status = status;
    if (status != before)
        emit changed();
    if (!herdrAvailable && pane.isEmpty()) {
        setProblem(tr("herdr can't be reached, so %1's conversation can't be found.").arg(m_name));
        return;
    }
    if (pane.isEmpty()) {
        m_pane.clear();
        setProblem(tr("%1 isn't running in herdr.").arg(m_name));
        return;
    }
    if (pane != m_pane) {
        m_pane = pane;
        m_pid = 0;
        resolve();
    } else if (before == "working" && status != "working") {
        // Finished a turn: don't wait for the file watch.
        m_debounce.start();
    }
}

void MasterReply::resolve() {
    if (m_pane.isEmpty() || m_resolving)
        return;
    m_resolving = true;
    const QString pane = m_pane;
    HerdrRun::run(this, m_program, {"pane", "process-info", "--pane", pane}, 10000,
                  [this, pane](bool ok, const QJsonObject &result, const QString &error, const QByteArray &) {
        m_resolving = false;
        if (pane != m_pane)
            return resolve();
        const qint64 pid = ok ? Sessions::claudePid(result) : 0;
        if (!ok) {
            setProblem(tr("Can't ask herdr about %1's pane: %2").arg(m_name, error));
            return;
        }
        if (pid == 0) {
            setProblem(tr("No Claude process in %1's pane %2.").arg(m_name, pane));
            return;
        }
        // Read every time: /clear or a resume can start a new transcript
        // under the same pid.
        QString sessionId, cwd;
        if (!Sessions::readSession(m_sessionsDir, pid, &sessionId, &cwd) || cwd.isEmpty()) {
            setProblem(tr("Master's Claude session (pid %1) isn't in %2.").arg(pid).arg(m_sessionsDir));
            return;
        }
        m_pid = pid;
        emit sessionSeen(sessionId, cwd);
        open(m_projectsDir + "/" + Workspaces::projectSlug(cwd) + "/" + sessionId + ".jsonl");
    });
}

// ---- reading ---------------------------------------------------------------

void MasterReply::open(const QString &file) {
    if (file == m_file)
        return readMore();
    if (!m_file.isEmpty())
        m_watcher.removePath(m_file);
    m_file = file;
    m_offset = 0;
    m_partial.clear();
    m_parser = Parser();
    // Another conversation: the old reply isn't its reply.
    m_text.clear();
    m_preview.clear();
    m_linked.clear();
    m_at = {};
    m_links.clear();

    QFile f(file);
    if (!f.open(QIODevice::ReadOnly)) {
        m_problem = tr("Master's conversation can't be read: %1 (%2)").arg(file, f.errorString());
        emit changed();
        return;
    }
    m_watcher.addPath(file);
    // From the end backwards, a bigger piece each time, until a finished
    // turn turns up, the whole file has been read, or 64 MB (the window
    // must not freeze reading a huge transcript with no reply).
    const qint64 size = f.size();
    const qint64 cap = 64ll << 20;
    for (qint64 chunk = 1 << 20;; chunk *= 4) {
        const qint64 from = qMax<qint64>(0, size - qMin(chunk, cap));
        QByteArray data;
        if (!f.seek(from) || (data = f.read(size - from)).size() != size - from) {
            m_problem = tr("Master's conversation can't be read: %1 (%2)").arg(file, f.errorString());
            emit changed();
            return;
        }
        if (from > 0)
            data = data.mid(data.indexOf('\n') + 1);  // a partial first line
        Parser parser;
        const QList<QByteArray> lines = data.split('\n');
        for (int i = 0; i + 1 < lines.size(); ++i)
            parser.feed(lines[i]);
        if (!parser.text.isEmpty() || from == 0 || chunk >= cap) {
            m_parser = parser;
            m_partial = lines.last();
            m_offset = size;
            break;
        }
    }
    publish(m_parser);
    if (m_text.isEmpty())
        m_problem = size > cap ? tr("No finished reply from %1 in the last 64 MB of %2.").arg(m_name, file)
                               : tr("Master hasn't finished a reply in this conversation yet.");
    emit changed();
}

void MasterReply::readMore() {
    if (m_file.isEmpty())
        return;
    QFile f(m_file);
    if (!f.open(QIODevice::ReadOnly)) {
        setProblem(tr("Master's conversation can't be read: %1 (%2)").arg(m_file, f.errorString()));
        return;
    }
    // Some editors and tools replace the file: watch it again.
    if (!m_watcher.files().contains(m_file))
        m_watcher.addPath(m_file);
    if (f.size() < m_offset) {  // rewritten from scratch
        const QString file = m_file;
        m_file.clear();
        return open(file);
    }
    f.seek(m_offset);
    QByteArray data = m_partial + f.readAll();
    m_offset = f.pos();
    const QList<QByteArray> lines = data.split('\n');
    m_partial = lines.last();
    bool changedReply = false;
    for (int i = 0; i + 1 < lines.size(); ++i)
        changedReply |= m_parser.feed(lines[i]);
    if (changedReply)
        publish(m_parser);
    else
        setProblem(m_text.isEmpty() ? tr("Master hasn't finished a reply in this conversation yet.") : QString());
}

void MasterReply::publish(const Parser &parser) {
    if (parser.text.isEmpty())
        return;
    m_text = parser.text;
    m_at = QDateTime::fromString(parser.at, Qt::ISODateWithMs);
    if (!m_at.isValid())
        m_at = QDateTime::fromString(parser.at, Qt::ISODate);
    QTextDocument doc;
    doc.setMarkdown(m_text);
    m_preview = doc.toPlainText().simplified();
    QStringList found;
    m_linked = Links::linkifyMarkdown(m_text, &found);
    m_links = Links::chips({}, found);
    m_problem.clear();
    emit changed();
}
