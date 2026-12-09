#pragma once

#include <QDate>
#include <QFutureWatcher>
#include <QHash>
#include <QObject>
#include <QSet>
#include <QTimer>
#include <QVariantMap>
#include <memory>

// Tokens and an estimated cost per agent, from the usage fields of its
// Claude transcript (read-only): the session so far and today. Estimated
// at Anthropic's API list prices; a subscription bills differently.
class Costs : public QObject {
    Q_OBJECT
    Q_PROPERTY(int revision READ revision NOTIFY changed)
    Q_PROPERTY(double todayTotal READ todayTotal NOTIFY changed)
    Q_PROPERTY(qint64 todayTokens READ todayTokens NOTIFY changed)
    // Today's tokens of models without a known price: the total is short of them.
    Q_PROPERTY(qint64 todayUnpriced READ todayUnpriced NOTIFY changed)
public:
    struct Usage {
        qint64 input = 0, output = 0, write5m = 0, write1h = 0, read = 0;
        double cost = 0;           // priced tokens only
        qint64 unpriced = 0;       // tokens of models without a known price
        qint64 tokens() const { return input + output + write5m + write1h + read; }
        void add(const Usage &u);
    };
    // What has been read of one transcript file.
    struct File {
        qint64 offset = 0;
        QByteArray partial;            // an unfinished last line
        QSet<QString> seen;            // message ids counted (one per message)
        QHash<QDate, Usage> days;      // by local date
        Usage total;
        QSet<QString> unknownModels;
        QString error;                 // the last read failed: why
        int badLines = 0;              // usage lines that didn't parse
    };
    // USD per million tokens (input, output, cache read); writes are 1.25x
    // (5 min) and 2x (1 h) the input price. false for an unknown model.
    static bool price(const QString &model, double *input, double *output, double *read);
    // Reads what was appended to `path` since `file` (in place).
    static void readFile(const QString &path, File *file);

    Costs(const QString &program, const QString &sessionsDir, const QString &projectsDir, QObject *parent = nullptr);
    // pane_id -> agent name, as herdr has them.
    void setAgents(const QHash<QString, QString> &paneNames, bool available);
    void setInterval(int ms) { m_timer.setInterval(ms); }
    // Looks again now (tests; otherwise every minute).
    void refresh();

    int revision() const { return m_revision; }
    double todayTotal() const { return m_todayTotal; }
    qint64 todayTokens() const { return m_todayTokens; }
    qint64 todayUnpriced() const { return m_todayUnpriced; }
    // {todayCost, sessionCost, todayTokens, sessionTokens, unpriced, unknownModels, error}
    Q_INVOKABLE QVariantMap cost(const QString &agent) const { return m_snapshot.value(agent); }

signals:
    void changed();

private:
    void resolved(const QString &agent, const QStringList &files, const QString &error);
    void startRead();
    Usage sum(const QString &agent, bool today) const;
    // What QML sees: worked out once a read is done (never mid-read).
    void snapshot();
    QHash<QString, QVariantMap> m_snapshot;
    double m_todayTotal = 0;
    qint64 m_todayTokens = 0;
    qint64 m_todayUnpriced = 0;
    bool m_refreshAgain = false;

    QString m_program, m_sessionsDir, m_projectsDir;
    QHash<QString, QString> m_panes;          // agent -> pane
    QHash<QString, QStringList> m_agentFiles; // agent -> transcript files
    QHash<QString, QString> m_errors;
    QHash<QString, std::shared_ptr<File>> m_files;
    QFutureWatcher<void> m_watcher;
    bool m_reading = false;
    bool m_again = false;
    int m_resolving = 0;
    QTimer m_timer;
    int m_revision = 0;
};
