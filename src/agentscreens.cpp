#include "agentscreens.h"
#include "herdrrun.h"

#include <QCryptographicHash>
#include <QDateTime>
#include <QRegularExpression>

namespace {
const int kSettleMs = 1500;
const QRegularExpression kRule(R"(^\s*[─━═]{3,})");
const QRegularExpression kOption(R"(^\s*(?:❯\s*)?(\d)\.\s+(.+?)\s*$)");
// Claude's spinner: a glyph, a word ending in "…", then (12s · ↓ 693 tokens · …).
const QRegularExpression kSpinner(R"(^\s*([✢✳✶✻✽·*∗])\s+(\S[^(]*?…)\s*(?:\((.*)\))?\s*$)");
const QRegularExpression kElapsed(R"(^\d+(?:\.\d+)?[hms](?:\s+\d+[ms])*$)");

QString clean(QString line) {
    // Box sides of a dialog frame.
    line.remove(QRegularExpression(R"(^\s*[│┃]\s?)"));
    line.remove(QRegularExpression(R"(\s?[│┃]\s*$)"));
    return line;
}
}

AgentScreens::AgentScreens(const QString &program, QObject *parent) : QObject(parent), m_program(program) {
    connect(&m_activityTimer, &QTimer::timeout, this, [this] {
        for (auto it = m_status.begin(); it != m_status.end(); ++it)
            if (it.value() == "working")
                enqueue({Job::Activity, it.key()});
    });
    connect(&m_promptTimer, &QTimer::timeout, this, [this] {
        for (auto it = m_status.begin(); it != m_status.end(); ++it)
            if (it.value() == "blocked")
                enqueue({Job::Prompt, it.key()});
    });
    connect(&m_peekTimer, &QTimer::timeout, this, [this] {
        if (!m_peekAgent.isEmpty())
            enqueue({Job::Peek, m_peekAgent});
    });
    setIntervals(5000, 3000, 2000);
}

void AgentScreens::setIntervals(int activityMs, int promptMs, int peekMs) {
    m_activityTimer.setInterval(activityMs);
    m_promptTimer.setInterval(promptMs);
    m_peekTimer.setInterval(peekMs);
}

AgentScreens::Prompt AgentScreens::parsePrompt(const QString &screen) {
    Prompt p;
    QStringList lines = screen.split('\n');
    while (!lines.isEmpty() && lines.last().trimmed().isEmpty())
        lines.removeLast();
    p.excerpt = lines.mid(qMax(0, int(lines.size()) - 25)).join('\n');
    p.fingerprint = QString::fromLatin1(QCryptographicHash::hash(p.excerpt.toUtf8(), QCryptographicHash::Sha1).toHex());
    // The question line of the last dialog on screen.
    int q = -1;
    for (int i = lines.size() - 1; i >= 0; --i) {
        const QString t = clean(lines[i]).trimmed();
        if (t.startsWith("Do you want to", Qt::CaseInsensitive) && t.endsWith('?')) {
            q = i;
            break;
        }
    }
    if (q < 0)
        return p;
    // Options directly below it: 1., 2., 3. in a row; a long one may wrap
    // onto a line or two before the next.
    int i = q + 1;
    for (; i < lines.size(); ++i) {
        const QString t = clean(lines[i]);
        const auto m = kOption.match(t);
        if (m.hasMatch() && m.captured(1).toInt() == p.options.size() + 1) {
            p.options << m.captured(1) + ". " + m.captured(2);
            continue;
        }
        if (p.options.isEmpty() || t.trimmed().isEmpty())
            break;
        bool wrapped = false;
        for (int k = i + 1; k < qMin(int(lines.size()), i + 3) && !wrapped; ++k)
            wrapped = kOption.match(clean(lines[k])).captured(1).toInt() == p.options.size() + 1;
        if (!wrapped)
            break;
        p.options.last() += " " + t.trimmed();
    }
    // The dialog must be what the screen ends with: after the options only
    // its footer, rules or the frame's bottom. An old, answered dialog
    // further up never counts.
    bool footer = false, bottom = true;
    for (; i < lines.size(); ++i) {
        const QString t = clean(lines[i]).trimmed();
        if (t.isEmpty() || kRule.match(lines[i]).hasMatch() || lines[i].contains("╰"))
            continue;
        if (t.contains("Esc to cancel", Qt::CaseInsensitive)) {
            footer = true;
            continue;
        }
        bottom = false;
    }
    // What it asks about: from the rule (or frame top) above, down to the
    // question. Not found on screen: it's cut off, and isn't answered here.
    int top = q - 1;
    while (top >= 0 && !kRule.match(lines[top]).hasMatch() && !lines[top].contains("╭"))
        --top;
    const bool whole = top >= 0;
    QStringList about;
    for (int i = top + 1; i < q; ++i)
        about << clean(lines[i]);
    while (!about.isEmpty() && about.first().trimmed().isEmpty())
        about.removeFirst();
    while (!about.isEmpty() && about.last().trimmed().isEmpty())
        about.removeLast();
    if (!about.isEmpty()) {
        p.title = about.takeFirst().trimmed();
        // Common indentation off, so a command reads as typed.
        int indent = 1000;
        for (const QString &l : about)
            if (!l.trimmed().isEmpty())
                indent = qMin(indent, int(l.size() - QString(l).remove(QRegularExpression("^\\s+")).size()));
        for (QString &l : about)
            l = l.mid(qMin(indent, int(l.size())));
        p.body = about.join('\n').trimmed();
    }
    p.question = clean(lines[q]).trimmed();
    // Approve only what Claude's own first option says: a plain "Yes".
    if (!p.options.isEmpty()) {
        const QString first = p.options.first().mid(3).trimmed();
        if (first.compare("Yes", Qt::CaseInsensitive) == 0)
            p.approveLabel = first;
    }
    // A dialog to answer: option 1 a plain Yes, and a way out (Esc or a No).
    bool no = false;
    for (const QString &o : p.options)
        no |= o.mid(3).startsWith("No", Qt::CaseInsensitive) || o.contains("(esc)", Qt::CaseInsensitive);
    p.found = p.options.size() >= 2 && !p.approveLabel.isEmpty() && (footer || no) && bottom && whole;
    // The fingerprint is the dialog itself (title, body, question, options),
    // so the spinner or a clock elsewhere on screen doesn't change it.
    p.fingerprint = QString::fromLatin1(QCryptographicHash::hash(
        (p.title + '\x1f' + p.body + '\x1f' + p.question + '\x1f' + p.options.join('\x1f')).toUtf8(),
        QCryptographicHash::Sha1).toHex());
    return p;
}

QVariantMap AgentScreens::parseActivity(const QString &screen) {
    const QStringList lines = screen.split('\n');
    for (int i = lines.size() - 1; i >= 0; --i) {
        const auto m = kSpinner.match(lines[i]);
        if (!m.hasMatch())
            continue;
        QString text = m.captured(1) + " " + m.captured(2).trimmed();
        QString elapsed;
        QStringList rest;
        for (QString part : m.captured(3).split(QRegularExpression(R"(\s*·\s*)"), Qt::SkipEmptyParts)) {
            part = part.trimmed();
            if (part.startsWith("esc to", Qt::CaseInsensitive) || part.startsWith("ctrl+", Qt::CaseInsensitive))
                continue;
            if (elapsed.isEmpty() && kElapsed.match(part).hasMatch())
                elapsed = part;
            else
                rest << part;
        }
        if (!rest.isEmpty())
            text += " · " + rest.join(" · ");
        return {{"text", text}, {"elapsed", elapsed}};
    }
    return {};
}

void AgentScreens::setLive(const QHash<QString, QString> &status, bool available) {
    const QHash<QString, QString> now = available ? status : QHash<QString, QString>();
    const qint64 t = QDateTime::currentMSecsSinceEpoch();
    bool dirty = false;
    for (auto it = now.begin(); it != now.end(); ++it) {
        const QString was = m_status.value(it.key());
        if (it.value() == "working" && was != "working")
            m_workingSince.insert(it.key(), t);
        if (it.value() == "working" && was != "working")
            enqueue({Job::Activity, it.key()});
        if (it.value() == "blocked" && was != "blocked")
            enqueue({Job::Prompt, it.key()});
    }
    // Gone from working / blocked: what was read of it no longer holds.
    for (auto it = m_status.begin(); it != m_status.end(); ++it) {
        const QString is = now.value(it.key());
        if (is != "working" && (m_activity.remove(it.key()) | m_workingSince.remove(it.key())))
            dirty = true;
        if (is != "working")
            m_activityFails.remove(it.key());
        if (is != "blocked" && (m_prompts.remove(it.key()) | m_promptError.remove(it.key())))
            dirty = true;
        if (is != "blocked") {
            m_answering.remove(it.key());
            m_answerTokens.remove(it.key());
        }
    }
    m_status = now;
    bool working = false, blocked = false;
    for (const QString &s : now) {
        working |= s == "working";
        blocked |= s == "blocked";
    }
    if (working && !m_activityTimer.isActive())
        m_activityTimer.start();
    else if (!working)
        m_activityTimer.stop();
    if (blocked && !m_promptTimer.isActive())
        m_promptTimer.start();
    else if (!blocked)
        m_promptTimer.stop();
    if (dirty) {
        ++m_revision;
        emit changed();
    }
}

QVariantMap AgentScreens::activity(const QString &agent) const {
    QVariantMap a = m_activity.value(agent);
    if (m_workingSince.contains(agent))
        a["since"] = m_workingSince.value(agent);
    return a;
}

QVariantMap AgentScreens::prompt(const QString &agent) const {
    if (!m_prompts.contains(agent) && !m_promptError.contains(agent))
        return {};
    const Prompt p = m_prompts.value(agent);
    const bool failing = m_promptError.contains(agent);
    return {{"found", p.found && !failing},
            {"title", p.title},
            {"body", p.body},
            {"question", p.question},
            {"options", p.options},
            {"approveLabel", p.approveLabel},
            {"excerpt", p.excerpt},
            {"fingerprint", p.fingerprint},
            {"busy", m_answering.contains(agent)},
            {"error", m_promptError.value(agent)}};
}

void AgentScreens::approve(const QString &agent, const QString &fingerprint) { answer(agent, fingerprint, true); }
void AgentScreens::deny(const QString &agent, const QString &fingerprint) { answer(agent, fingerprint, false); }

void AgentScreens::answer(const QString &agent, const QString &fingerprint, bool yes) {
    if (m_answering.contains(agent) || m_status.value(agent) != "blocked")
        return;
    // Just answered this very prompt: a second click (or one on a screen
    // that hasn't redrawn yet) mustn't press again.
    const auto last = m_answered.value(agent);
    if (last.first == fingerprint && QDateTime::currentMSecsSinceEpoch() - last.second < 3000) {
        const QString message = tr("Already answered for %1; wait for its screen to update.").arg(agent);
        emit notice(message);
        emit answerResult(agent, fingerprint, message);
        return;
    }
    m_answering.insert(agent);
    const int token = ++m_answerToken;
    m_answerTokens.insert(agent, token);
    ++m_revision;
    emit changed();
    // Read again: the keys go only to the very prompt the user saw.
    HerdrRun::run(this, m_program, {"agent", "read", agent, "--source", "visible", "--lines", "60"}, 5000,
                  [=](bool ok, const QJsonObject &, const QString &error, const QByteArray &out) {
        auto done = [this, agent, token, fingerprint](const QString &message) {
            if (m_answerTokens.value(agent) == token) {
                m_answering.remove(agent);
                m_answerTokens.remove(agent);
            }
            ++m_revision;
            emit changed();
            if (!message.isEmpty()) {
                emit notice(message);
                emit answerResult(agent, fingerprint, message);
            }
        };
        // Unblocked meanwhile (setLive dropped this answer): nothing to answer.
        if (m_answerTokens.value(agent) != token || m_status.value(agent) != "blocked")
            return done(tr("Nothing was sent to %1: it isn't waiting at that prompt any more.").arg(agent));
        if (!ok)
            return done(tr("Nothing was sent to %1: its screen couldn't be read (%2).").arg(agent, error));
        const Prompt now = parsePrompt(QString::fromUtf8(out));
        if (!now.found || now.fingerprint != fingerprint) {
            m_prompts.insert(agent, now);
            return done(tr("Nothing was sent to %1: the prompt changed. Look again.").arg(agent));
        }
        // Option 1 is "Yes" (checked above); Esc is the dialog's own cancel.
        const QString key = yes ? QStringLiteral("1") : QStringLiteral("esc");
        HerdrRun::run(this, m_program, {"agent", "send-keys", agent, key}, 5000,
                      [=](bool sent, const QJsonObject &, const QString &sendError, const QByteArray &) {
            if (!sent)
                return done(tr("%1 didn't get the keys: %2").arg(agent, sendError));
            // Answered: what was shown is gone until the screen is read anew,
            // so a click can't land on a prompt the user hasn't seen.
            m_prompts.remove(agent);
            m_answered.insert(agent, {fingerprint, QDateTime::currentMSecsSinceEpoch()});
            done(yes ? tr("Approved for %1: %2").arg(agent, now.title.isEmpty() ? now.question : now.title)
                     : tr("Denied for %1 (Esc): %2").arg(agent, now.title.isEmpty() ? now.question : now.title));
            // Give Claude a moment to redraw before reading it again.
            QTimer::singleShot(kSettleMs, this, [this, agent] {
                if (m_status.value(agent) == "blocked")
                    enqueue({Job::Prompt, agent});
            });
        });
    });
}

void AgentScreens::openPeek(const QString &agent) {
    m_peekAgent = agent;
    m_peekText.clear();
    m_peekError.clear();
    m_peekSource.clear();
    ++m_revision;
    emit changed();
    enqueue({Job::Peek, agent});
    m_peekTimer.start();
}

void AgentScreens::closePeek() {
    m_peekTimer.stop();
    if (m_peekAgent.isEmpty())
        return;
    m_peekAgent.clear();
    m_peekText.clear();
    m_peekError.clear();
    m_peekSource.clear();
    ++m_revision;
    emit changed();
}

void AgentScreens::enqueue(const Job &job) {
    for (const Job &j : m_queue)
        if (j.kind == job.kind && j.agent == job.agent)
            return;
    m_queue.append(job);
    if (!m_running)
        runNext();
}

QString AgentScreens::plainError(const QJsonObject &reply, const QString &error) {
    // A sentence for the user: herdr's message, never its JSON.
    const QString code = reply["error"].toObject()["code"].toString();
    if (code == "agent_not_idle")
        return tr("herdr won't show its screen while it works; try again in a moment.");
    if (code == "agent_not_found" || code == "not_found")
        return tr("herdr doesn't know this agent any more.");
    QString message = error.trimmed();
    if (message.startsWith('{') || message.isEmpty())
        return code.isEmpty() ? tr("herdr couldn't read it.") : tr("herdr couldn't read it (%1).").arg(code);
    return message.left(300);
}

void AgentScreens::runNext() {
    if (m_queue.isEmpty()) {
        m_running = false;
        return;
    }
    m_running = true;
    const Job job = m_queue.takeFirst();
    const qint64 started = QDateTime::currentMSecsSinceEpoch();
    // Peek: the recent history while the agent is idle; herdr only lets the
    // visible screen be read while it works.
    const bool live = job.kind != Job::Peek || m_status.value(job.agent) == "working";
    readScreen(job, started, live);
}

void AgentScreens::readScreen(const Job &job, qint64 started, bool live) {
    const QStringList args = job.kind == Job::Peek && !live
        ? QStringList{"agent", "read", job.agent, "--source", "recent", "--lines", "40"}
        : QStringList{"agent", "read", job.agent, "--source", "visible", "--lines", "60"};
    HerdrRun::run(this, m_program, args, 5000,
                  [this, job, started, live](bool ok, const QJsonObject &reply, const QString &rawError, const QByteArray &out) {
        // It started working since: its visible screen instead (status not yet caught up).
        if (job.kind == Job::Peek && !ok && !live && reply["error"].toObject()["code"].toString() == "agent_not_idle") {
            readScreen(job, started, true);
            return;
        }
        const QString error = plainError(reply, rawError);
        const QString screen = QString::fromUtf8(out);
        if (job.kind == Job::Activity) {
            // Not working any more by now: keep nothing.
            if (!ok && m_status.value(job.agent) == "working") {
                // Not readable twice running: say so rather than show an old line.
                if (++m_activityFails[job.agent] >= 2) {
                    const QVariantMap a{{"text", tr("Can't read its screen: %1").arg(error)}, {"stale", true}};
                    if (a != m_activity.value(job.agent)) {
                        m_activity.insert(job.agent, a);
                        ++m_revision;
                        emit changed();
                    }
                }
            }
            if (ok && m_status.value(job.agent) == "working") {
                m_activityFails.remove(job.agent);
                const QVariantMap a = parseActivity(screen);
                if (a != m_activity.value(job.agent)) {
                    m_activity.insert(job.agent, a);
                    ++m_revision;
                    emit changed();
                }
            }
        } else if (job.kind == Job::Prompt) {
            // Read before (or right after) keys went out: it may show the
            // answered prompt still, so it doesn't count.
            const auto last = m_answered.value(job.agent);
            const bool beforeAnswer = last.second > 0 && started < last.second + kSettleMs;
            if (m_status.value(job.agent) == "blocked" && !beforeAnswer && !m_answering.contains(job.agent)) {
                const QString was = m_promptError.value(job.agent);
                if (ok) {
                    const Prompt p = parsePrompt(screen);
                    m_promptError.remove(job.agent);
                    if (p.fingerprint != m_prompts.value(job.agent).fingerprint || p.excerpt != m_prompts.value(job.agent).excerpt
                        || !was.isEmpty() || !m_prompts.contains(job.agent)) {
                        m_prompts.insert(job.agent, p);
                        ++m_revision;
                        emit changed();
                    }
                } else if (tr("Its screen couldn't be read: %1").arg(error) != was) {
                    m_promptError.insert(job.agent, tr("Its screen couldn't be read: %1").arg(error));
                    ++m_revision;
                    emit changed();
                }
            }
        } else if (job.agent == m_peekAgent) {
            const QString text = ok ? screen : QString();
            const QString err = ok ? QString() : error;
            const QString source = live ? QStringLiteral("visible") : QStringLiteral("recent");
            if (text != m_peekText || err != m_peekError || (ok && source != m_peekSource)) {
                // A failed read keeps the last lines, with the error above them.
                if (ok) {
                    m_peekText = text;
                    m_peekSource = source;
                }
                m_peekError = err;
                ++m_revision;
                emit changed();
            }
        }
        runNext();
    });
}
