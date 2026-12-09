#pragma once

#include <QAbstractListModel>
#include <QFileSystemWatcher>
#include <QHash>
#include <QSet>
#include <QTimer>
#include <QVariantMap>

// One row per card file in the cards folder, which master owns and writes
// atomically. Watches the folder (never polls) and re-reads on change. Rows
// whose content didn't change are left alone so their delegates keep focus.
class CardModel : public QAbstractListModel {
    Q_OBJECT
    Q_PROPERTY(int count READ rowCount NOTIFY countChanged)
    Q_PROPERTY(bool folderExists READ folderExists NOTIFY statusChanged)
    Q_PROPERTY(QString folder READ folder CONSTANT)
    Q_PROPERTY(QString error READ error NOTIFY statusChanged)
    Q_PROPERTY(int needsYouCount READ needsYouCount NOTIFY statusChanged)
    Q_PROPERTY(int openTotal READ openTotal NOTIFY statusChanged)

public:
    enum Role {
        AgentRole = Qt::UserRole + 1,
        LabelRole,
        TopicRole,
        HeadlineRole,
        BriefingRole,
        StateRole,
        UpdatedAtRole,
        SeqRole,
        QuestionsRole,
        ActionsRole,
        HistoryRole,
        PaneRole,
        LiveStatusRole,
        GoneRole,
        OpenCountRole,
        ProvisionalRole,
        BackgroundRole,
        SectionRole,
        HeadlineRichRole,
        LinksRole,
        DefaultLabelRole,
        TeamRoleRole,
    };

    explicit CardModel(const QString &folder, QObject *parent = nullptr);

    int rowCount(const QModelIndex &parent = {}) const override;
    QVariant data(const QModelIndex &index, int role) const override;
    QHash<int, QByteArray> roleNames() const override;

    QString folder() const { return m_folder; }
    bool folderExists() const { return m_folderExists; }
    QString error() const { return m_error; }
    int needsYouCount() const;
    int openTotal() const;

    // Live agent status from herdr: name -> idle|working|blocked|done|unknown.
    // known is false while herdr can't be reached, so nothing shows as gone.
    void setLive(const QHash<QString, QString> &status, bool known);
    // Agents closed from the app (and not live): their cards leave the grid.
    void setHidden(const QSet<QString> &agents);
    // Cards for live agents master hasn't written a card for yet (PROTOCOL.md
    // section 7). A card file of the same agent always wins.
    void setProvisional(const QList<QVariantMap> &cards);
    // agent -> number of background shells (section 8).
    void setBackground(const QHash<QString, int> &counts);
    // Agents with a card file.
    QSet<QString> fileAgents() const;
    // Stories (v0.11): story id -> the live agent whose card names it
    // ("story": "S-0042"). Empty while herdr can't be reached.
    QHash<QString, QString> storyAgents() const;
    // "card/question" keys the user has answered (pending or sent).
    void setAnswered(const QSet<QString> &keys);

    void reload();
    // The card's full JSON, or an empty map.
    QVariantMap card(const QString &agent) const;
    // Titles the user gave (agent -> label); they win over the card's label.
    void setLabels(const QHash<QString, QString> &labels);
    // The card's own label (master's), or the agent name.
    QString defaultLabel(const QString &agent) const;
    // The team (v0.13): agent -> {emoji, title, dept}, shown under the label.
    void setTeam(const QHash<QString, QVariantMap> &roles);

    static int stateRank(const QString &state);
    // Briefing Markdown with "<" shown as text: Qt reads <word> as an HTML tag
    // and drops what follows. Code spans and fences are left as they are.
    static QString safeMarkdown(const QString &markdown);
    // needs, running (working or blocked), background (shells left running, not
    // gone) or idle: the row a card belongs in (v0.5).
    // needs (stopped and waiting for your answers) comes before the others.
    static QString sectionOf(const QString &liveStatus, bool gone, int background, int open = 0);

signals:
    void countChanged();
    void statusChanged();

private:
    QHash<QString, QString> m_labels;
    QHash<QString, QVariantMap> m_team;
    void rearm();
    void apply();
    int openCount(const QVariantMap &card) const;

    QString m_folder;
    bool m_folderExists = false;
    QString m_error;
    QList<QVariantMap> m_cards;   // shown, sorted
    QList<QVariantMap> m_loaded;  // every card read from disk
    QList<QVariantMap> m_provisional;
    QSet<QString> m_hidden;
    QHash<QString, QVariantMap> m_lastGood;
    QHash<QString, QString> m_live;
    bool m_liveKnown = false;
    QSet<QString> m_answered;
    QHash<QString, int> m_backgroundCounts;
    QFileSystemWatcher m_watcher;
    QTimer m_debounce;
};
