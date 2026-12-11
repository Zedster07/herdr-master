#include "protocol.h"

#include <QRegularExpression>

namespace Protocol {

QString quote(const QString &text) {
    QString escaped = text;
    escaped.replace('"', "\\\"");
    return '"' + escaped + '"';
}

QString answerMessage(const QString &card, const QString &question, const QStringList &answer,
                      const QString &text) {
    // answer= is always present so the fields stay in a fixed order; it is
    // empty when the user answered a text-only question or typed a note
    // without picking an option. text= appears only when non-empty.
    QString message = QString("[dashboard] card=%1 q=%2 answer=%3").arg(card, question, answer.join(','));
    // Notes are single-line (section 4); a pasted line break would split
    // the answer across two lines of a batch.
    const QString trimmed = QString(text).replace(QRegularExpression("[\\r\\n]+"), " ").trimmed();
    if (!trimmed.isEmpty())
        message += " text=" + quote(trimmed);
    return message;
}

QString actionMessage(const QString &card, const QString &action) {
    return QString("[dashboard] card=%1 action=%2").arg(card, action);
}

QString masterResumedMessage() {
    return "[dashboard] action=master_resumed";
}

QString startStoryMessage(const QString &story) {
    return "[dashboard] action=start_story story=" + story;
}

QString freshSessionMessage(const QString &card, const QString &model, bool userPicked, const QString &task) {
    return actionMessage(card, "fresh_session")
           + QString(" model=%1 picked=%2 task=%3").arg(model, userPicked ? "user" : "role", quote(task.simplified()));
}

QString techMessage(const QString &id, const QString &agent, const QString &decision, const QString &note) {
    const QString line = QString(note).replace(QRegularExpression("[\\r\\n\\t]+"), " ").trimmed();
    return QString("[dashboard] tech=%1 agent=%2 decision=%3 note=%4").arg(id, agent, decision, quote(line));
}

QString scoutMessage(const QString &id, const QString &decision, const QString &note) {
    const QString line = QString(note).replace(QRegularExpression("[\\r\\n\\t]+"), " ").trimmed();
    return QString("[dashboard] scout=%1 decision=%2 note=%3").arg(id, decision, quote(line));
}

QString renamedMessage(const QString &card, const QString &label) {
    return QString("[dashboard] card=%1 action=renamed label=%2").arg(card, quote(label));
}

QString generalMessage(const QString &text) {
    return "[dashboard] general: " + text.trimmed();
}

QString imageLine(const QString &path) {
    return "[dashboard] image=" + path;
}

QString batchMessage(const QString &card, const QList<Answer> &answers) {
    QStringList lines;
    for (const auto &a : answers) {
        lines << answerMessage(card, a.question, a.answer, a.text);
        for (const auto &image : a.images)
            lines << imageLine(image);
    }
    return lines.join('\n');
}

QString taskMessage(const QString &card, const QString &text, const QStringList &images) {
    QString body = text.trimmed();
    if (body.isEmpty())
        body = "(see the images)";
    return generalMessage(QString("task for %1: %2").arg(card, body), images);
}

QString generalMessage(const QString &text, const QStringList &images) {
    QStringList lines{generalMessage(text)};
    for (const auto &image : images)
        lines << imageLine(image);
    return lines.join('\n');
}

} // namespace Protocol

QString Protocol::startMessage(const QString &card, const QString &sessionId, const QString &workspaceId) {
    if (sessionId.isEmpty())
        return QString("[dashboard] card=%1 action=started workspace=%2").arg(card, workspaceId);
    return QString("[dashboard] card=%1 action=resumed session=%2 workspace=%3").arg(card, sessionId, workspaceId);
}
