#include "cardmodel.h"
#include "links.h"

#include <QJsonArray>

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonObject>
#include <algorithm>

CardModel::CardModel(const QString &folder, QObject *parent) : QAbstractListModel(parent), m_folder(folder) {
    m_debounce.setSingleShot(true);
    m_debounce.setInterval(120);
    connect(&m_watcher, &QFileSystemWatcher::directoryChanged, this, [this] { m_debounce.start(); });
    connect(&m_watcher, &QFileSystemWatcher::fileChanged, this, [this] { m_debounce.start(); });
    connect(&m_debounce, &QTimer::timeout, this, &CardModel::reload);
    reload();
}

int CardModel::stateRank(const QString &state) {
    static const QStringList order{"needs_you", "waiting", "working", "info", "done"};
    const int i = order.indexOf(state);
    return i < 0 ? order.size() : i;
}

void CardModel::rearm() {
    const auto paths = m_watcher.files() + m_watcher.directories();
    if (!paths.isEmpty())
        m_watcher.removePaths(paths);
    // Master renames *.tmp over the card, which shows up as a change of the
    // folder; the files are watched too for anyone editing in place. Until
    // the folder exists, watch the nearest ancestor so it's picked up.
    QString path = m_folder;
    while (!QFileInfo::exists(path) && path != "/")
        path = QFileInfo(path).absolutePath();
    m_watcher.addPath(path);
    if (path == m_folder) {
        for (const auto &f : QDir(m_folder).entryList({"*.json"}, QDir::Files))
            m_watcher.addPath(m_folder + "/" + f);
    }
}

void CardModel::reload() {
    rearm();
    const bool exists = QFileInfo(m_folder).isDir();
    QStringList errors;
    QList<QVariantMap> cards;
    if (exists) {
        const QStringList names = QDir(m_folder).entryList({"*.json"}, QDir::Files, QDir::Name);
        // A card whose file is gone has no last good version to fall back on:
        // a new file with that name that can't be read must not revive it.
        QSet<QString> present;
        for (const auto &name : names)
            present.insert(QFileInfo(name).completeBaseName());
        for (auto it = m_lastGood.begin(); it != m_lastGood.end();)
            it = present.contains(it.key()) ? std::next(it) : m_lastGood.erase(it);
        for (const auto &name : names) {
            const QString agentFromFile = QFileInfo(name).completeBaseName();
            QFile file(m_folder + "/" + name);
            QJsonParseError parseError;
            QJsonDocument doc;
            if (file.open(QIODevice::ReadOnly))
                doc = QJsonDocument::fromJson(file.readAll(), &parseError);
            if (!doc.isObject()) {
                // Keep showing the last good version rather than dropping a
                // card (and its open questions) over a bad write.
                errors << tr("%1: %2").arg(name, file.isOpen() ? parseError.errorString() : file.errorString());
                if (m_lastGood.contains(agentFromFile))
                    cards << m_lastGood.value(agentFromFile);
                continue;
            }
            QVariantMap card = doc.object().toVariantMap();
            if (card.value("agent").toString().isEmpty())
                card["agent"] = agentFromFile;
            // master gets the header bar, and a card only to ask the user
            // something: "Master's questions", at the top while it has any.
            // Only master.json is master's, whatever its agent field says.
            const bool isMaster = agentFromFile == "master";
            if (!isMaster && card.value("agent").toString() == "master") {
                errors << tr("%1: only master.json may speak for master").arg(name);
                continue;
            }
            // One file per agent (cards/<agent>.json): a card in another
            // agent's file would show twice and take the other's answers.
            if (!isMaster && card.value("agent").toString() != agentFromFile) {
                errors << tr("%1: the card is for “%2”, which belongs in %2.json")
                              .arg(name, card.value("agent").toString());
                continue;
            }
            if (isMaster) {
                card["agent"] = QStringLiteral("master");
                const QVariant questions = card.value("questions");
                if (questions.isValid() && !questions.isNull() && questions.typeId() != QMetaType::QVariantList)
                    errors << tr("%1: questions isn't a list").arg(name);
                if (questions.toList().isEmpty()) {
                    // Nothing asked: no card, and no old questions to fall back on.
                    m_lastGood.remove(agentFromFile);
                    continue;
                }
                card["label"] = tr("Master's questions");
                card["master"] = true;
                // Counted, notified and sent to the phone like any card that needs you.
                card["state"] = QStringLiteral("needs_you");
            }
            if (card.value("label").toString().isEmpty())
                card["label"] = card.value("agent");
            m_lastGood.insert(agentFromFile, card);
            cards << card;
        }
    } else {
        m_lastGood.clear();
    }

    m_loaded = cards;
    apply();

    const QString error = errors.join('\n');
    m_folderExists = exists;
    m_error = error;
    emit statusChanged();
}

int CardModel::rowCount(const QModelIndex &parent) const {
    return parent.isValid() ? 0 : m_cards.size();
}

int CardModel::openCount(const QVariantMap &card) const {
    const QString agent = card.value("agent").toString();
    int n = 0;
    for (const auto &q : card.value("questions").toList())
        n += m_answered.contains(agent + "/" + q.toMap().value("id").toString()) ? 0 : 1;
    return n;
}

int CardModel::needsYouCount() const {
    return std::count_if(m_cards.begin(), m_cards.end(),
                         [](const QVariantMap &c) { return c.value("state").toString() == "needs_you"; });
}

int CardModel::openTotal() const {
    int n = 0;
    for (const auto &c : m_cards)
        n += openCount(c);
    return n;
}

QVariant CardModel::data(const QModelIndex &index, int role) const {
    if (!index.isValid() || index.row() >= m_cards.size())
        return {};
    const QVariantMap &c = m_cards[index.row()];
    const QString agent = c.value("agent").toString();
    switch (role) {
    case AgentRole: return agent;
    case LabelRole: return m_labels.value(agent, c.value("label").toString());
    case DefaultLabelRole: return c.value("label");
    case TeamRoleRole: return m_team.value(agent);
    case TopicRole: return c.value("topic");
    case HeadlineRole: return c.value("headline");
    case BriefingRole: return Links::linkifyMarkdown(c.value("briefing").toString());
    case HeadlineRichRole: return Links::linkifyPlain(c.value("headline").toString());
    case LinksRole: {
        QStringList found;
        Links::linkifyPlain(c.value("headline").toString(), &found);
        Links::linkifyMarkdown(c.value("briefing").toString(), &found);
        return Links::chips(QJsonArray::fromVariantList(c.value("links").toList()), found);
    }
    case StateRole: return c.value("state");
    case UpdatedAtRole: return c.value("updated_at");
    case SeqRole: return c.value("seq");
    case QuestionsRole: return c.value("questions").toList();
    case ActionsRole: return c.value("actions").toList();
    case HistoryRole: return c.value("history").toList();
    case PaneRole: return c.value("pane_id");
    case LiveStatusRole: return m_liveKnown ? m_live.value(agent, "gone") : QString("unknown");
    case GoneRole: return m_liveKnown && !m_live.contains(agent);
    case OpenCountRole: return openCount(c);
    case ProvisionalRole: return c.value("provisional").toBool();
    case BackgroundRole: return m_backgroundCounts.value(agent);
    case SectionRole: {
        // Master's questions sit in "needs you" whatever master is doing.
        if (c.value("master").toBool())
            return QStringLiteral("needs");
        const bool gone = m_liveKnown && !m_live.contains(agent);
        return sectionOf(m_liveKnown ? m_live.value(agent, "gone") : QString("unknown"), gone,
                         m_backgroundCounts.value(agent), openCount(c));
    }
    }
    return {};
}

QHash<int, QByteArray> CardModel::roleNames() const {
    return {
        {AgentRole, "agent"},         {LabelRole, "label"},       {TopicRole, "topic"},
        {HeadlineRole, "headline"},   {BriefingRole, "briefing"}, {StateRole, "cardState"},
        {UpdatedAtRole, "updatedAt"}, {SeqRole, "seq"},           {QuestionsRole, "questions"},
        {ActionsRole, "actions"},     {HistoryRole, "history"},   {PaneRole, "paneId"},
        {LiveStatusRole, "liveStatus"}, {GoneRole, "gone"},       {OpenCountRole, "openCount"},
        {ProvisionalRole, "provisional"}, {BackgroundRole, "background"}, {SectionRole, "section"},
        {HeadlineRichRole, "headlineRich"}, {LinksRole, "links"}, {DefaultLabelRole, "defaultLabel"},
        {TeamRoleRole, "teamRole"},
    };
}

void CardModel::setLive(const QHash<QString, QString> &status, bool known) {
    if (status == m_live && known == m_liveKnown)
        return;
    m_live = status;
    m_liveKnown = known;
    if (!m_cards.isEmpty())
        emit dataChanged(index(0), index(m_cards.size() - 1));
}

void CardModel::setAnswered(const QSet<QString> &keys) {
    if (keys == m_answered)
        return;
    m_answered = keys;
    if (!m_cards.isEmpty())
        emit dataChanged(index(0), index(m_cards.size() - 1));
    emit statusChanged();
}

QVariantMap CardModel::card(const QString &agent) const {
    for (QVariantMap c : m_cards)
        if (c.value("agent").toString() == agent) {
            // The title shown is the one that goes on (closed panel, resume).
            if (m_labels.contains(agent))
                c["label"] = m_labels.value(agent);
            return c;
        }
    return {};
}

QString CardModel::defaultLabel(const QString &agent) const {
    for (const auto &c : m_cards)
        if (c.value("agent").toString() == agent)
            return c.value("label").toString().isEmpty() ? agent : c.value("label").toString();
    return agent;
}

void CardModel::setLabels(const QHash<QString, QString> &labels) {
    if (labels == m_labels)
        return;
    m_labels = labels;
    if (!m_cards.isEmpty())
        emit dataChanged(index(0), index(m_cards.size() - 1), {LabelRole});
}

void CardModel::setTeam(const QHash<QString, QVariantMap> &roles) {
    if (roles == m_team)
        return;
    m_team = roles;
    if (!m_cards.isEmpty())
        emit dataChanged(index(0), index(m_cards.size() - 1), {TeamRoleRole});
}

void CardModel::setProvisional(const QList<QVariantMap> &cards) {
    if (cards == m_provisional)
        return;
    m_provisional = cards;
    apply();
    emit statusChanged();
}

void CardModel::setBackground(const QHash<QString, int> &counts) {
    if (counts == m_backgroundCounts)
        return;
    m_backgroundCounts = counts;
    if (!m_cards.isEmpty())
        emit dataChanged(index(0), index(m_cards.size() - 1));
}

QString CardModel::safeMarkdown(const QString &markdown) {
    QString out;
    out.reserve(markdown.size() + 16);
    const int n = markdown.size();
    for (int i = 0; i < n;) {
        if (markdown[i] == '`') {
            int run = 0;
            while (i + run < n && markdown[i + run] == '`')
                ++run;
            const QString fence(run, '`');
            int close = markdown.indexOf(fence, i + run);
            // Only a run of exactly the same length closes the span.
            while (close >= 0 && close + run < n && markdown[close + run] == '`')
                close = markdown.indexOf(fence, close + run + 1);
            if (close < 0) {
                out += fence;
                i += run;
                continue;
            }
            out += markdown.mid(i, close + run - i);
            i = close + run;
            continue;
        }
        if (markdown[i] == '<')
            out += "&lt;";
        else
            out += markdown[i];
        ++i;
    }
    return out;
}

QString CardModel::sectionOf(const QString &liveStatus, bool gone, int background, int open) {
    const bool running = !gone && (liveStatus == "working" || liveStatus == "blocked");
    if (running)
        return "running";
    if (open > 0)
        return "needs";
    if (gone)
        return "idle";
    return background > 0 ? "background" : "idle";
}

QSet<QString> CardModel::fileAgents() const {
    QSet<QString> agents;
    for (const auto &c : m_loaded)
        agents.insert(c.value("agent").toString());
    return agents;
}

QHash<QString, QString> CardModel::storyAgents() const {
    QHash<QString, QString> out;
    if (!m_liveKnown)
        return out;
    for (const auto &c : m_loaded) {
        const QString story = c.value("story").toString().trimmed().toUpper();
        const QString agent = c.value("agent").toString();
        if (story.isEmpty() || !m_live.contains(agent))
            continue;
        // Two agents on one story: the first by name, so it doesn't flicker.
        if (!out.contains(story) || agent < out.value(story))
            out.insert(story, agent);
    }
    return out;
}

void CardModel::setHidden(const QSet<QString> &agents) {
    if (agents == m_hidden)
        return;
    m_hidden = agents;
    apply();
    emit statusChanged();
}

// Filters out hidden agents, sorts, and updates the view: rows that only
// changed content are updated in place so their delegates keep focus.
void CardModel::apply() {
    QList<QVariantMap> cards;
    for (const auto &c : m_loaded)
        if (!m_hidden.contains(c.value("agent").toString()))
            cards << c;
    const QSet<QString> files = fileAgents();
    for (const auto &c : m_provisional) {
        const QString agent = c.value("agent").toString();
        if (!files.contains(agent) && !m_hidden.contains(agent) && agent != "master")
            cards << c;
    }
    std::stable_sort(cards.begin(), cards.end(), [](const QVariantMap &a, const QVariantMap &b) {
        const bool ma = a.value("master").toBool(), mb = b.value("master").toBool();
        if (ma != mb)
            return ma;  // master's questions first
        const int ra = stateRank(a.value("state").toString()), rb = stateRank(b.value("state").toString());
        if (ra != rb)
            return ra < rb;
        const QString ua = a.value("updated_at").toString(), ub = b.value("updated_at").toString();
        if (ua != ub)
            return ua > ub;
        return a.value("agent").toString() < b.value("agent").toString();
    });

    auto agents = [](const QList<QVariantMap> &list) {
        QStringList names;
        for (const auto &c : list)
            names << c.value("agent").toString();
        return names;
    };
    if (agents(cards) == agents(m_cards)) {
        for (int i = 0; i < cards.size(); ++i) {
            if (cards[i] != m_cards[i]) {
                m_cards[i] = cards[i];
                emit dataChanged(index(i), index(i));
            }
        }
    } else {
        const int before = m_cards.size();
        beginResetModel();
        m_cards = cards;
        endResetModel();
        if (before != m_cards.size())
            emit countChanged();
    }

}
