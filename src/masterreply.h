#pragma once

#include <QDateTime>
#include <QFileSystemWatcher>
#include <QObject>
#include <QTimer>
#include <QVariantList>

// Master's last reply to the user (v0.6.6), read from its Claude transcript:
// the herdr agent named `agent` -> `herdr pane process-info` -> the claude
// pid -> <sessions>/<pid>.json -> <projects>/<cwd slug>/<sessionId>.jsonl.
// The reply is the last text block of the last finished turn. The file is
// many MB, so it is scanned backwards from the end once, then only what is
// appended is read. Read only; nothing is ever written there.
class MasterReply : public QObject {
    Q_OBJECT
    Q_PROPERTY(QString text READ text NOTIFY changed)
    Q_PROPERTY(QString time READ time NOTIFY changed)
    // The reply with its paths and URLs made links, as card briefings are.
    Q_PROPERTY(QString linked READ linked NOTIFY changed)
    // The reply as one line of plain text, for the collapsed header.
    Q_PROPERTY(QString preview READ preview NOTIFY changed)
    Q_PROPERTY(QVariantList links READ links NOTIFY changed)
    Q_PROPERTY(QString problem READ problem NOTIFY changed)
    Q_PROPERTY(QString transcript READ transcript NOTIFY changed)
    // The agent's herdr status (working, idle, …).
    Q_PROPERTY(QString status READ status NOTIFY changed)

public:
    MasterReply(const QString &program, const QString &sessionsDir, const QString &projectsDir,
                QObject *parent = nullptr);

    QString text() const { return m_text; }
    // "08:52", or a date and time if it isn't from today.
    QString time() const;
    QString preview() const { return m_preview; }
    QString linked() const { return m_linked; }
    QDateTime at() const { return m_at; }
    QVariantList links() const { return m_links; }
    // Why there is nothing to show ("" when all is well).
    QString problem() const { return m_problem; }
    QString transcript() const { return m_file; }
    QString status() const { return m_status; }

    // Where master runs and what it is doing, from herdr; "" pane if it
    // isn't running. Re-resolves when the pane changes, and re-reads when
    // master stops working.
    void setAgent(const QString &pane, const QString &status, bool herdrAvailable);
    // Whose reply this is, as the messages call it (the project shown).
    void setName(const QString &name);
    // Looks up the claude pid again (master restarted or was resumed).
    void resolve();
    void setDebounce(int ms) { m_debounce.setInterval(ms); }

    // The parser, for tests: feeds transcript lines in order.
    struct Parser {
        QString turnText, turnAt;  // the latest text of the turn in progress
        QString text, at;          // the last finished turn's reply
        bool feed(const QByteArray &line);  // true if the reply changed
    };

signals:
    void changed();
    // The session the agent runs right now (to resume it later).
    void sessionSeen(const QString &sessionId, const QString &cwd);

private:
    QString m_name = QStringLiteral("master");
    void setProblem(const QString &problem);
    void open(const QString &file);
    void readMore();
    void publish(const Parser &parser);

    QString m_program, m_sessionsDir, m_projectsDir;
    QString m_pane, m_status;
    qint64 m_pid = 0;
    bool m_resolving = false;
    QString m_file;
    qint64 m_offset = 0;
    QByteArray m_partial;
    Parser m_parser;
    QFileSystemWatcher m_watcher;
    QTimer m_debounce;
    QTimer m_recheck;

    QString m_text;
    QString m_preview;
    QString m_linked;
    QDateTime m_at;
    QVariantList m_links;
    QString m_problem;
};
