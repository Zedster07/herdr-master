#pragma once

#include <QString>
#include <QStringList>

// The exact message texts master parses (PROTOCOL.md section 2). Kept apart
// from everything else so the format is in one place and tested.
namespace Protocol {

// "text" with inner double quotes escaped as \" (and nothing else changed).
QString quote(const QString &text);

// [dashboard] card=gpu q=q-78-47 answer=yes text="also accept Alice"
QString answerMessage(const QString &card, const QString &question, const QStringList &answer,
                      const QString &text);

// [dashboard] card=gpu action=status
QString actionMessage(const QString &card, const QString &action);
// The user retitled a card: [dashboard] card=<agent> action=renamed label="<label>".
// Master was resumed by the dashboard (v0.7.0): [dashboard] action=master_resumed.
QString masterResumedMessage();
// Stories (v0.11): [dashboard] action=start_story story=S-0042
QString startStoryMessage(const QString &story);
// Fresh session (v0.22): [dashboard] card=<a> action=fresh_session model=<m> picked=role|user task="..."
QString freshSessionMessage(const QString &card, const QString &model, bool userPicked, const QString &task);
// Tech watch (v0.14): the user's decision on a request, after techwatch.py
// recorded it: [dashboard] tech=T-0001 agent=bugfix decision=approve note="..."
// (note always present, one line).
QString techMessage(const QString &id, const QString &agent, const QString &decision, const QString &note);
// Scout (v0.15, section 21): [dashboard] scout=<id> decision=<decision> note="<note>"
QString scoutMessage(const QString &id, const QString &decision, const QString &note);
QString renamedMessage(const QString &card, const QString &label);

// [dashboard] card=notes action=resumed session=<id> workspace=wE, or
// action=started workspace=wE for a new session (section 7).
QString startMessage(const QString &card, const QString &sessionId, const QString &workspaceId);

// [dashboard] general: <text>
QString generalMessage(const QString &text);
// A new task the user typed on one agent's card, as a general message
// master passes on: "[dashboard] general: task for <agent>: <text>".
QString taskMessage(const QString &card, const QString &text, const QStringList &images);

// [dashboard] image=/abs/path.png (section 5.2)
QString imageLine(const QString &path);

struct Answer {
    QString question;
    QStringList answer;
    QString text;
    QStringList images;
    QString type;  // HQ plugin: the question's type, only when the plugin is on; never sent to master
};

// One card's batch (section 5.1): an answer line per answered question, each
// followed by the image lines that belong to it, joined with newlines.
QString batchMessage(const QString &card, const QList<Answer> &answers);

// The general line followed by its image lines.
QString generalMessage(const QString &text, const QStringList &images);

} // namespace Protocol
