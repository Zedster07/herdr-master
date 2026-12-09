#pragma once

#include <QDateTime>
#include <QHash>
#include <QObject>
#include <QSet>
#include <QStringList>
#include <QTimer>
#include <QVariantMap>

// What agents' terminals show, read with `herdr agent read` (read-only):
// - the live activity line of working agents (Claude's spinner line),
//   every few seconds;
// - the permission prompt of blocked agents, with Approve / Deny that send
//   the dialog's own keys, only on the user's click and only if the prompt
//   is still the one shown;
// - the last lines of one agent while its Peek drawer is open.
// One herdr call at a time, so this stays light.
class AgentScreens : public QObject {
    Q_OBJECT
    Q_PROPERTY(int revision READ revision NOTIFY changed)
    Q_PROPERTY(QString peekAgent READ peekAgent NOTIFY changed)
    Q_PROPERTY(QString peekText READ peekText NOTIFY changed)
    Q_PROPERTY(QString peekError READ peekError NOTIFY changed)
    // "recent" (history, while idle) or "visible" (the live screen: herdr
    // refuses history while the agent works).
    Q_PROPERTY(QString peekSource READ peekSource NOTIFY changed)
public:
    explicit AgentScreens(const QString &program, QObject *parent = nullptr);

    // A Claude Code permission dialog found on a screen.
    struct Prompt {
        bool found = false;      // a dialog the app knows how to answer
        QString title;           // e.g. "Bash command"
        QString body;            // what it asks about (the command, the file…)
        QString question;        // "Do you want to proceed?"
        QStringList options;     // "1. Yes", "2. Yes, and don't ask again…", "3. No…"
        QString approveLabel;    // option 1's words, if it's a plain "Yes"
        QString excerpt;         // the end of the screen, for anything else
        QString fingerprint;     // the same prompt reads the same
    };
    static Prompt parsePrompt(const QString &screen);
    // {text, elapsed} from Claude's spinner line, or {} if there's none.
    static QVariantMap parseActivity(const QString &screen);

    // agent -> live status; the timers follow who's working or blocked.
    void setLive(const QHash<QString, QString> &status, bool available);
    void setIntervals(int activityMs, int promptMs, int peekMs);

    int revision() const { return m_revision; }
    // {text, elapsed, since}: elapsed from the spinner, or since it started working.
    Q_INVOKABLE QVariantMap activity(const QString &agent) const;
    // {found, title, body, question, options, approveLabel, excerpt, fingerprint, busy, error}
    Q_INVOKABLE QVariantMap prompt(const QString &agent) const;
    // Sends the dialog's keys: "1" (Approve, option 1 "Yes") or Esc (Deny),
    // after reading the screen again: nothing is sent unless the prompt is
    // still the one with `fingerprint`. Reports through notice().
    Q_INVOKABLE void approve(const QString &agent, const QString &fingerprint);
    Q_INVOKABLE void deny(const QString &agent, const QString &fingerprint);

    QString peekAgent() const { return m_peekAgent; }
    QString peekText() const { return m_peekText; }
    QString peekError() const { return m_peekError; }
    QString peekSource() const { return m_peekSource; }
    // A herdr failure as a plain sentence (its message or code, never raw JSON).
    static QString plainError(const QJsonObject &reply, const QString &error);
    Q_INVOKABLE void openPeek(const QString &agent);
    Q_INVOKABLE void closePeek();

signals:
    void changed();
    void notice(const QString &message);
    // What an Approve / Deny came to (also sent as a notice).
    void answerResult(const QString &agent, const QString &fingerprint, const QString &message);

private:
    struct Job {
        enum Kind { Activity, Prompt, Peek } kind;
        QString agent;
    };
    void enqueue(const Job &job);
    void runNext();
    void readScreen(const Job &job, qint64 started, bool live);
    void answer(const QString &agent, const QString &fingerprint, bool yes);

    QString m_program;
    QHash<QString, QString> m_status;
    QHash<QString, qint64> m_workingSince;
    QHash<QString, QVariantMap> m_activity;
    QHash<QString, Prompt> m_prompts;
    QHash<QString, QString> m_promptError;
    QSet<QString> m_answering;
    QHash<QString, int> m_answerTokens;   // the answer in flight, per agent
    int m_answerToken = 0;
    QHash<QString, int> m_activityFails;
    QHash<QString, QPair<QString, qint64>> m_answered;  // fingerprint, when
    QList<Job> m_queue;
    bool m_running = false;
    QTimer m_activityTimer, m_promptTimer, m_peekTimer;
    QString m_peekAgent, m_peekText, m_peekError, m_peekSource;
    int m_revision = 0;
};
