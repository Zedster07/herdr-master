#include "costs.h"
#include "herdrrun.h"
#include "sessions.h"
#include "workspaces.h"

#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonObject>
#include <QRegularExpression>
#include <QtConcurrent/QtConcurrentRun>

void Costs::Usage::add(const Usage &u) {
    input += u.input;
    output += u.output;
    write5m += u.write5m;
    write1h += u.write1h;
    read += u.read;
    cost += u.cost;
    unpriced += u.unpriced;
}

bool Costs::price(const QString &model, double *input, double *output, double *read) {
    // Anthropic's list prices (claude-api reference, cached 2026-11-03),
    // longest names first so "claude-opus-5-5" isn't taken for "claude-opus-5".
    struct P { const char *name; double in, out, read; };
    static const P prices[] = {
        {"claude-fable-5-2", 8, 40, 0.20},   {"claude-mythos-5-2", 8, 40, 0.20},
        {"claude-fable-5-1", 10, 50, 0.25},  {"claude-mythos-5-1", 10, 50, 0.25},
        {"claude-sonnet-5-5", 2, 10, 0.10},  {"claude-haiku-5-5", 0.10, 0.50, 0.01},
        {"claude-sonnet-4-6", 3, 15, 0.30},  {"claude-haiku-4-5", 1, 5, 0.10},
        {"claude-opus-5-5", 4, 20, 0.20},    {"claude-opus-4-8", 5, 25, 0.50},
        {"claude-opus-4-7", 5, 25, 0.50},    {"claude-opus-4-6", 5, 25, 0.50},
        {"claude-fable-5", 10, 50, 1.0},     {"claude-mythos-5", 10, 50, 1.0},
        {"claude-sonnet-5", 2, 10, 0.20},    {"claude-opus-5", 5, 25, 0.50},
    };
    // What may follow a name: nothing, a context tag ([1m]) or a date.
    static const QRegularExpression tail(R"(^(?:\[.*\]|-\d{8})?$)");
    for (const P &p : prices) {
        const QString name = QString::fromLatin1(p.name);
        if (model.startsWith(name) && tail.match(model.mid(name.size())).hasMatch()) {
            *input = p.in;
            *output = p.out;
            *read = p.read;
            return true;
        }
    }
    return false;
}

void Costs::readFile(const QString &path, File *file) {
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly)) {
        file->error = QObject::tr("can't read %1: %2").arg(path, f.errorString());
        return;
    }
    // Rewritten or cut (a new file under the same name): from the start.
    if (f.size() < file->offset)
        *file = File();
    if (!f.seek(file->offset)) {
        file->error = QObject::tr("can't read %1: %2").arg(path, f.errorString());
        return;
    }
    file->error.clear();
    QByteArray data = file->partial + f.readAll();
    file->offset = f.pos();
    const int end = data.lastIndexOf('\n');
    file->partial = end < 0 ? data : data.mid(end + 1);
    if (end < 0)
        return;
    data.truncate(end);
    for (const QByteArray &line : data.split('\n')) {
        if (!line.contains("\"usage\""))
            continue;
        QJsonParseError parseError;
        const QJsonObject o = QJsonDocument::fromJson(line, &parseError).object();
        if (parseError.error != QJsonParseError::NoError) {
            ++file->badLines;
            continue;
        }
        const QJsonObject message = o["message"].toObject();
        const QJsonObject usage = message["usage"].toObject();
        if (o["type"].toString() != "assistant" || usage.isEmpty())
            continue;
        // One message is written as several lines (a block each), each
        // with the same usage: count it once.
        const QString id = message["id"].toString() + "/" + o["requestId"].toString();
        if (!message["id"].toString().isEmpty() && file->seen.contains(id))
            continue;
        file->seen.insert(id);
        const QString model = message["model"].toString();
        if (model.startsWith('<'))
            continue;  // <synthetic>: no API call behind it
        Usage u;
        u.input = usage["input_tokens"].toInteger();
        u.output = usage["output_tokens"].toInteger();
        u.read = usage["cache_read_input_tokens"].toInteger();
        const QJsonObject creation = usage["cache_creation"].toObject();
        if (creation.contains("ephemeral_5m_input_tokens") || creation.contains("ephemeral_1h_input_tokens")) {
            u.write5m = creation["ephemeral_5m_input_tokens"].toInteger();
            u.write1h = creation["ephemeral_1h_input_tokens"].toInteger();
        } else {
            u.write5m = usage["cache_creation_input_tokens"].toInteger();
        }
        double in = 0, out = 0, rd = 0;
        if (price(model, &in, &out, &rd)) {
            u.cost = (u.input * in + u.output * out + u.read * rd + u.write5m * in * 1.25 + u.write1h * in * 2.0) / 1e6;
        } else {
            u.unpriced = u.tokens();
            file->unknownModels.insert(model.isEmpty() ? QStringLiteral("?") : model);
        }
        // No readable time: it counts for the session, and for today when
        // it was just written (the file is read as it grows).
        const QDateTime at = QDateTime::fromString(o["timestamp"].toString(), Qt::ISODateWithMs);
        const QDate day = at.isValid() ? at.toLocalTime().date() : QDate::currentDate();
        file->days[day].add(u);
        file->total.add(u);
    }
}

Costs::Costs(const QString &program, const QString &sessionsDir, const QString &projectsDir, QObject *parent)
    : QObject(parent), m_program(program), m_sessionsDir(sessionsDir), m_projectsDir(projectsDir) {
    m_timer.setInterval(60000);
    connect(&m_timer, &QTimer::timeout, this, &Costs::refresh);
    connect(&m_watcher, &QFutureWatcher<void>::finished, this, [this] {
        m_reading = false;
        snapshot();
        if (m_again) {
            m_again = false;
            startRead();
        }
    });
}

void Costs::setAgents(const QHash<QString, QString> &paneNames, bool available) {
    if (!available)
        return;  // keep what's known while herdr is away
    QHash<QString, QString> panes;
    for (auto it = paneNames.begin(); it != paneNames.end(); ++it)
        if (!panes.contains(it.value()) || it.key() < panes.value(it.value()))
            panes.insert(it.value(), it.key());
    if (panes == m_panes)
        return;
    m_panes = panes;
    for (auto it = m_agentFiles.begin(); it != m_agentFiles.end();)
        it = panes.contains(it.key()) ? std::next(it) : m_agentFiles.erase(it);
    if (!m_timer.isActive())
        m_timer.start();
    refresh();
}

void Costs::refresh() {
    if (m_resolving > 0) {
        m_refreshAgain = true;  // agents changed meanwhile: look again after
        return;
    }
    m_resolving = m_panes.size();
    if (m_resolving == 0)
        return;
    for (auto it = m_panes.begin(); it != m_panes.end(); ++it) {
        const QString agent = it.key();
        HerdrRun::run(this, m_program, {"pane", "process-info", "--pane", it.value()}, 5000,
                      [this, agent](bool ok, const QJsonObject &result, const QString &error, const QByteArray &) {
            QStringList files;
            QString why;
            const qint64 pid = ok ? Sessions::claudePid(result) : 0;
            QString session, cwd;
            if (!ok)
                why = error;
            else if (pid <= 0)
                why = QStringLiteral("not claude");
            else if (!Sessions::readSession(m_sessionsDir, pid, &session, &cwd))
                why = tr("no session file for pid %1").arg(pid);
            if (why.isEmpty()) {
                const QString base = m_projectsDir + "/" + Workspaces::projectSlug(cwd) + "/" + session;
                if (QFileInfo::exists(base + ".jsonl"))
                    files << base + ".jsonl";
                // Subagents' own transcripts belong to the session too.
                for (const QFileInfo &f : QDir(base + "/subagents").entryInfoList({"*.jsonl"}, QDir::Files))
                    files << f.absoluteFilePath();
                if (files.isEmpty())
                    why = tr("no transcript at %1.jsonl").arg(base);
            }
            resolved(agent, files, why);
        });
    }
}

void Costs::resolved(const QString &agent, const QStringList &files, const QString &error) {
    if (m_panes.contains(agent)) {
        // Not (or no longer) Claude: nothing to count. Another failure keeps
        // what was found before, and says why it's not current.
        if (error == "not claude")
            m_agentFiles.remove(agent);
        else if (error.isEmpty())
            m_agentFiles.insert(agent, files);
        if (error.isEmpty())
            m_errors.remove(agent);
        else
            m_errors.insert(agent, error);
    }
    if (--m_resolving == 0) {
        startRead();
        if (m_refreshAgain) {
            m_refreshAgain = false;
            refresh();
        }
    }
}

void Costs::startRead() {
    if (m_reading) {
        m_again = true;
        return;
    }
    // Files no agent has any more are forgotten.
    QSet<QString> used;
    for (const QStringList &files : std::as_const(m_agentFiles))
        for (const QString &path : files)
            used.insert(path);
    for (auto it = m_files.begin(); it != m_files.end();)
        it = used.contains(it.key()) ? std::next(it) : m_files.erase(it);
    QList<QPair<QString, std::shared_ptr<File>>> work;
    for (const QStringList &files : std::as_const(m_agentFiles))
        for (const QString &path : files) {
            auto &file = m_files[path];
            if (!file)
                file = std::make_shared<File>();
            // Unchanged since the last read: nothing to do.
            if (QFileInfo(path).size() != file->offset || !file->error.isEmpty())
                work.append({path, file});
        }
    if (work.isEmpty()) {
        snapshot();
        return;
    }
    m_reading = true;
    // Big transcripts are read off the UI thread; these File objects are
    // touched by nothing else until it's done.
    m_watcher.setFuture(QtConcurrent::run([work] {
        for (const auto &[path, file] : work)
            readFile(path, file.get());
    }));
}

Costs::Usage Costs::sum(const QString &agent, bool today) const {
    Usage u;
    const QDate day = QDate::currentDate();
    for (const QString &path : m_agentFiles.value(agent)) {
        const auto file = m_files.value(path);
        if (!file)
            continue;
        u.add(today ? file->days.value(day) : file->total);
    }
    return u;
}

void Costs::snapshot() {
    m_snapshot.clear();
    m_todayTotal = 0;
    m_todayTokens = 0;
    m_todayUnpriced = 0;
    QSet<QString> agents(m_panes.keyBegin(), m_panes.keyEnd());
    for (const QString &agent : agents) {
        const QString error = m_errors.value(agent) == "not claude" ? QString() : m_errors.value(agent);
        if (!m_agentFiles.contains(agent)) {
            if (!error.isEmpty())
                m_snapshot.insert(agent, {{"error", error}});
            continue;
        }
        const Usage today = sum(agent, true), session = sum(agent, false);
        QStringList unknown;
        QString fileError;
        int bad = 0;
        for (const QString &path : m_agentFiles.value(agent))
            if (const auto f = m_files.value(path)) {
                unknown += QStringList(f->unknownModels.begin(), f->unknownModels.end());
                bad += f->badLines;
                if (fileError.isEmpty())
                    fileError = f->error;
            }
        unknown.removeDuplicates();
        QStringList problems;
        if (!error.isEmpty())
            problems << error;
        if (!fileError.isEmpty())
            problems << fileError;
        if (bad > 0)
            problems << tr("%n transcript lines couldn't be read", "", bad);
        m_snapshot.insert(agent, {{"todayCost", today.cost},
                                  {"sessionCost", session.cost},
                                  {"todayTokens", today.tokens()},
                                  {"sessionTokens", session.tokens()},
                                  {"unpriced", session.unpriced},
                                  {"unknownModels", unknown},
                                  {"error", problems.join("; ")}});
        m_todayTotal += today.cost;
        m_todayTokens += today.tokens();
        m_todayUnpriced += today.unpriced;
    }
    ++m_revision;
    emit changed();
}
