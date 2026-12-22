#include "backend.h"
#include "models.h"
#include "herdrrun.h"

#include <QRegularExpression>
#include <QBuffer>
#include <QDateTime>
#include <QClipboard>
#include <QCoreApplication>
#include <QEvent>
#include <QDir>
#include <QGuiApplication>
#include <QImage>
#include <QImageReader>
#include <QMimeData>
#include <QUrl>
#include <QUuid>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonObject>
#include <QProcess>
#include <QStandardPaths>
#include <QSaveFile>

#include "protocol.h"

Backend::Backend(const BackendConfig &config, QObject *parent)
    : QObject(parent), m_config(config),
      m_outbox(config.stateDir + "/outbox.jsonl", config.program, config.target),
      m_cards(config.stateDir + "/cards"), m_herdr(config.socketPath, config.program),
      m_sessions(config.stateDir + "/closed.json", config.program,
                 config.claudeSessions.isEmpty() ? QDir::homePath() + "/.claude/sessions" : config.claudeSessions),
      m_workspaces(Workspaces::Config{
          config.program,
          config.claudeProjects.isEmpty() ? QDir::homePath() + "/.claude/projects" : config.claudeProjects,
          config.claudeSessions.isEmpty() ? QDir::homePath() + "/.claude/sessions" : config.claudeSessions,
          config.herdrSession.isEmpty() ? QDir::homePath() + "/.config/herdr/session.json" : config.herdrSession,
          config.teamFile}),
      m_background(config.program) {
    connect(&m_outbox, &Outbox::changed, this, [this] {
        ++m_revision;
        updateAnswered();
        emit outboxChanged();
    });
    // The HQ plugin only mirrors what the outbox has appended (it does
    // nothing at all while it is off).
    connect(&m_outbox, &Outbox::appended, &m_hq, &HqClient::mirror);
    connect(&m_outbox, &Outbox::problem, this, [this](const QString &message) {
        QTimer::singleShot(0, this, [this, message] { emit notice(message); });
    });
    // The card changed: a question master dropped is no longer answered.
    auto cardsChanged = [this] {
        if (updateAnswered()) {
            ++m_revision;
            emit outboxChanged();
        }
    };
    connect(&m_cards, &QAbstractItemModel::modelReset, this, cardsChanged);
    connect(&m_cards, &QAbstractItemModel::rowsInserted, this, cardsChanged);
    connect(&m_cards, &QAbstractItemModel::dataChanged, this, cardsChanged);
    connect(&m_hq, &HqClient::notice, this, &Backend::notice);
    connect(&m_sessions, &Sessions::changed, this, [this] {
        m_cards.setHidden(m_sessions.closedAgents());
        m_decisionsUpdate.start();  // closed agents leave the decisions
        QSet<QString> ids;
        for (const auto &e : m_sessions.entries())
            ids.insert(e.sessionId);
        m_workspaces.setExcluded(ids);
        ++m_sessionsRevision;
        emit sessionsChanged();
    });
    connect(&m_sessions, &Sessions::notice, this, &Backend::notice);
    // Master heard its card was dismissed: it hears it is back, in order.
    connect(&m_sessions, &Sessions::dismissedReturned, this, [this](const QString &agent) {
        OutboxEntry entry;
        entry.card = agent;
        entry.message = Protocol::actionMessage(agent, "restored");
        if (m_outbox.enqueue(entry).isEmpty())
            emit notice(tr("%1 couldn't be told: %2").arg(m_config.target, m_outbox.appendError()));
    });
    connect(&m_sessions, &Sessions::closed, this, [this](const QString &agent) {
        OutboxEntry entry;
        entry.card = agent;
        entry.message = Protocol::actionMessage(agent, "closed");
        entry.hqEvent = "closed";
        for (const auto &s : m_sessions.entries()) {  // newest first
            if (s.agent == agent) {
                entry.hqSession = s.sessionId;
                break;
            }
        }
        m_outbox.enqueue(entry);
        m_herdr.refresh();
        emit notice(tr("Closed %1; resume it from the side panel").arg(agent));
    });
    connect(&m_sessions, &Sessions::resumed, this, [this](const QString &agent) {
        OutboxEntry entry;
        entry.card = agent;
        entry.message = Protocol::actionMessage(agent, "resumed");
        m_outbox.enqueue(entry);
        m_herdr.refresh();
        emit notice(tr("Resumed %1").arg(agent));
    });
    connect(&m_sessions, &Sessions::startedFresh, this, [this](const QString &agent) {
        OutboxEntry entry;
        entry.card = agent;
        entry.message = Protocol::actionMessage(agent, "started_fresh");
        if (m_outbox.enqueue(entry).isEmpty())
            emit notice(tr("%1 couldn't be told: %2").arg(m_config.target, m_outbox.appendError()));
        m_herdr.refresh();
        emit notice(tr("Started %1 fresh").arg(agent));
    });
    connect(&m_sessions, &Sessions::failed, this, [this](const QString &, const QString &message) {
        emit notice(message);
    });
    connect(&m_sessions, &Sessions::closeFailed, this, [this](const QString &agent, const QString &message) {
        m_closeErrors.insert(agent, message);
        m_away.record(agent, "failed", tr("couldn't be closed"));
        OutboxEntry entry;
        entry.card = agent;
        entry.message = Protocol::actionMessage(agent, "close_failed");
        m_outbox.enqueue(entry);
        ++m_sessionsRevision;
        emit sessionsChanged();
        emit notice(message);
    });
    connect(&m_background, &BackgroundWatch::changed, this, [this] {
        m_cards.setBackground(m_background.counts());
    });
    // A card master writes for an agent herdr doesn't name (yet): look again.
    connect(&m_cards, &QAbstractItemModel::modelReset, this, &Backend::checkUnnamed);
    connect(&m_cards, &QAbstractItemModel::rowsInserted, this, &Backend::checkUnnamed);
    connect(&m_probe, &LinkProbe::changed, this, &Backend::linksChanged);
    connect(&m_opener, &Opener::notice, this, &Backend::notice);
    m_cards.setLabels(m_labels.all());
    m_keeper.setEnabled(m_config.resumeMaster);
    m_keeper.setTeamFile(m_config.teamFile);
    m_sessions.setTeamFile(m_config.teamFile);
    // A new user's first master (v0.12): started fresh in its own folder
    // once Claude Code is logged in and trusts that folder.
    if (m_setup.active()) {
        m_keeper.setFresh(m_config.setup.masterDir, m_config.freshPrompt);
        // Nothing goes to an agent named master before it's known to be the
        // app's own (queued messages from an earlier launch included).
        m_outbox.setHeld(m_keeper.holdsMessages());
        connect(&m_setup, &Setup::changed, this, [this] {
            m_keeper.setFreshReady(m_setup.ready());
            // herdr just installed (it was missing): its server is wanted now.
            if (m_setup.herdrFound() && !m_herdrSeen) {
                m_herdrSeen = true;
                QTimer::singleShot(4000, this, [this] {
                    if (serverDown())
                        startServer();
                });
            }
        });
        connect(&m_setup, &Setup::notice, this, &Backend::notice);
    }
    connect(&m_keeper, &MasterKeeper::started, this, [this] { m_herdr.refresh(); });
    connect(&m_keeper, &MasterKeeper::notice, this, &Backend::notice);
    connect(&m_keeper, &MasterKeeper::conflictChanged, this, [this] { m_outbox.setHeld(m_keeper.holdsMessages()); });
    // Only the app's own master is kept for resuming, not the shown project's.
    connect(&m_reply, &MasterReply::sessionSeen, this, [this](const QString &sid, const QString &cwd) {
        if (shownTarget() == m_config.target)
            m_keeper.remember(sid, cwd);
    });
    connect(&m_keeper, &MasterKeeper::resumed, this, [this] {
        OutboxEntry entry;
        entry.message = Protocol::masterResumedMessage();
        if (m_outbox.enqueue(entry).isEmpty())
            emit notice(tr("Master was resumed, but the outbox can't be written to tell it."));
        m_herdr.refresh();
    });
    m_serverWait.setSingleShot(true);
    m_serverWait.setInterval(15000);
    connect(&m_serverWait, &QTimer::timeout, this, [this] {
        if (!m_serverStarting)
            return;
        m_serverStarting = false;
        emit herdrChanged();
        emit notice(m_serverDirect ? tr("herdr server didn't come up. See %1").arg(m_config.stateDir + "/herdr-server.log")
                                   : tr("herdr server didn't come up. See: journalctl --user -u herdr-server"));
    });
    // Notifications (v0.8): looked at shortly after anything changes.
    // Stories (v0.11): which live agent works on which story.
    connect(&m_stories, &Stories::notice, this, &Backend::notice);
    // Tech watch (v0.14): a decision techwatch.py recorded goes to master;
    // one it refused is said, and nothing is sent.
    connect(&m_tech, &TechWatch::notice, this, &Backend::notice);
    connect(&m_research, &ResearchRun::notice, this, &Backend::notice);
    // Scout (v0.15): a triage scout.py recorded goes to master.
    connect(&m_scout, &Scout::notice, this, &Backend::notice);
    connect(&m_scout, &Scout::decided, this,
            [this](const QString &id, const QString &decision, const QString &note, bool ok, const QString &error) {
        if (!ok) {
            emit notice(tr("%1: nothing was sent to %2. %3").arg(id, m_config.target, error));
            return;
        }
        // Recorded: the note went with it (kept with the unsent decision if
        // the outbox couldn't take it), so the box is free for the next one.
        setDraft("scout#" + id, QString());
        if (queueScout(id, decision, note))
            emit notice(tr("%1 %2: sent to %3").arg(id, Scout::statusFor(decision), m_config.target));
    });
    // A note typed for a request decided since (here or elsewhere) goes.
    connect(&m_tech, &TechWatch::changed, this, [this] {
        for (const QString &id : m_tech.decidedIds())
            if (m_drafts.contains("tech#" + id))
                setDraft("tech#" + id, QString());
    });
    connect(&m_tech, &TechWatch::decided, this,
            [this](const QString &id, const QString &agent, const QString &decision, const QString &note, bool ok,
                   const QString &error) {
        if (!ok) {
            emit notice(tr("%1: nothing was sent to %2. %3").arg(id, m_config.target, error));
            return;
        }
        if (queueTech(id, agent, decision, note)) {
            // The note went with it: its box empties (only now).
            setDraft("tech#" + id, QString());
            emit notice(tr("%1 %2: sent to %3").arg(id, TechWatch::statusFor(decision), m_config.target));
        }
    });
    // The team (v0.13): each card shows its agent's role.
    connect(&m_team, &Team::notice, this, &Backend::notice);
    connect(&m_projects, &Projects::notice, this, &Backend::notice);
    // A board per project: cards and messages follow the project shown.
    m_outbox.setCardTarget([this](const QString &card) {
        const QString project = projectOf(card);
        if (project.isEmpty() || project == ownProject())
            return QString();
        return m_projects.masterOf(project);
    });
    connect(&m_projects, &Projects::changed, this, [this] {
        if (m_shownProject.isEmpty() || !std::any_of(m_projects.list().cbegin(), m_projects.list().cend(),
                [this](const QVariant &p) { return p.toMap().value("id").toString() == m_shownProject; }))
            m_shownProject = ownProject();
        applyProject();
        emit shownProjectChanged();
        emit herdrChanged();
    });
    m_shownProject = ownProject();
    applyProject();
    connect(&m_team, &Team::rolesChanged, this, [this] { m_cards.setTeam(m_team.byAgent()); });
    m_cards.setTeam(m_team.byAgent());
    m_stories.setUndelivered([this](const QString &id) {
        const QString message = Protocol::startStoryMessage(id);
        for (const OutboxEntry &e : m_outbox.entries())
            if (!e.delivered && e.message == message)
                return true;
        return false;
    });
    connect(&m_cards, &QAbstractItemModel::modelReset, this, &Backend::updateStoryAgents);
    connect(&m_cards, &QAbstractItemModel::dataChanged, this, &Backend::updateStoryAgents);
    connect(&m_cards, &QAbstractItemModel::rowsInserted, this, &Backend::updateStoryAgents);
    connect(&m_cards, &QAbstractItemModel::rowsRemoved, this, &Backend::updateStoryAgents);
    m_phone.setSaver([this] { return saveSettings(); });
    connect(&m_phone, &Phone::notice, this, &Backend::notice);
    loadSettings();
    m_notifier.setEnabled(m_notifyOn);
    m_notifyUpdate.setSingleShot(true);
    m_notifyUpdate.setInterval(300);
    connect(&m_notifyUpdate, &QTimer::timeout, this, [this] {
        // Cards come from disk at once; herdr's blocked agents only once it answers.
        m_notifier.update(notifyItems(), m_herdr.available());
    });
    auto later = [this] { m_notifyUpdate.start(); };
    connect(&m_cards, &QAbstractItemModel::modelReset, this, later);
    connect(&m_cards, &QAbstractItemModel::dataChanged, this, later);
    connect(&m_cards, &QAbstractItemModel::rowsInserted, this, later);
    connect(&m_cards, &QAbstractItemModel::rowsRemoved, this, later);
    connect(&m_outbox, &Outbox::changed, this, later);
    connect(&m_herdr, &HerdrLink::changed, this, later);
    connect(this, &Backend::labelsChanged, this, later);
    connect(&m_notifier, &Notifier::notice, this, &Backend::notice);
    // Decisions (v0.18): rebuilt shortly after anything they're made of changes.
    m_decisionsUpdate.setSingleShot(true);
    m_decisionsUpdate.setInterval(200);
    connect(&m_decisionsUpdate, &QTimer::timeout, this, &Backend::updateDecisions);
    auto decisionsLater = [this] { m_decisionsUpdate.start(); };
    connect(&m_cards, &QAbstractItemModel::modelReset, this, decisionsLater);
    connect(&m_cards, &QAbstractItemModel::dataChanged, this, decisionsLater);
    connect(&m_cards, &QAbstractItemModel::rowsInserted, this, decisionsLater);
    connect(&m_cards, &QAbstractItemModel::rowsRemoved, this, decisionsLater);
    connect(&m_outbox, &Outbox::changed, this, decisionsLater);
    connect(this, &Backend::outboxChanged, this, decisionsLater);
    connect(&m_herdr, &HerdrLink::changed, this, decisionsLater);
    connect(this, &Backend::labelsChanged, this, decisionsLater);
    connect(&m_tech, &TechWatch::changed, this, decisionsLater);
    connect(&m_scout, &Scout::changed, this, decisionsLater);
    connect(&m_team, &Team::rolesChanged, this, decisionsLater);
    connect(&m_decisions, &Decisions::refreshWanted, this, decisionsLater);
    connect(&m_notifier, &Notifier::answer, this,
            [this](const QString &agent, const QString &q, const QString &o, const QString &label) {
        // Not sent: the notification is gone, so show why in the window.
        if (!answerFromNotification(agent, q, o, label))
            showWindow(agent);
    });
    connect(&m_notifier, &Notifier::openInHerdr, this, &Backend::focusAgent);
    connect(&m_notifier, &Notifier::show, this, &Backend::showWindow);
    if (!m_notifier.loadError().isEmpty())
        QTimer::singleShot(0, this, [this] {
            emit notice(tr("%1 couldn't be read (%2): notifications shown before may be shown again.")
                            .arg(m_config.stateDir + "/notified.json", m_notifier.loadError()));
        });
    // v0.9: screens (activity, prompts, peek), costs, the away digest.
    connect(&m_screens, &AgentScreens::notice, this, &Backend::notice);
    connect(&m_keeper, &MasterKeeper::failed, this, [this](const QString &why) {
        m_away.record(m_config.replyAgent, "failed", why);
    });
    connect(&m_outbox, &Outbox::changed, this, [this] {
        const QString e = m_outbox.lastError();
        if (!e.isEmpty() && e != m_lastDeliveryError)
            m_away.record(m_config.target, "failed", tr("delivery failed: %1").arg(e));
        m_lastDeliveryError = e;
    });
    connect(&m_cards, &QAbstractItemModel::modelReset, this, &Backend::noteChanges);
    connect(&m_cards, &QAbstractItemModel::dataChanged, this, &Backend::noteChanges);
    connect(&m_cards, &QAbstractItemModel::rowsInserted, this, &Backend::noteChanges);
    m_away.waitingNow = [this] {
        QVariantList waiting;
        for (const NotifyItem &item : notifyItems())
            waiting.append(QVariantMap{{"agent", item.agent}, {"what", item.summary}});
        return waiting;
    };
    if (QCoreApplication::instance())
        QCoreApplication::instance()->installEventFilter(this);
    connect(&m_updater, &Updater::notice, this, &Backend::notice);
    connect(&m_releases, &Releases::notice, this, &Backend::notice);
    connect(&m_releases, &Releases::quitRequested, this, [this] {
        saveDrafts();
        QCoreApplication::quit();
    });
    connect(&m_updater, &Updater::quitRequested, this, [this] {
        saveDrafts();
        QCoreApplication::quit();
    });
    if (!m_labels.loadError().isEmpty())
        QTimer::singleShot(0, this, [this] {
            emit notice(tr("Card titles in %1 couldn't be read (%2); the next change keeps a copy as labels.json.bad.")
                            .arg(m_config.stateDir + "/labels.json", m_labels.loadError()));
        });
    m_opener.ensureConfig();
    connect(&m_herdr, &HerdrLink::changed, this, [this] {
        ++m_liveRevision;
        updateReplyAgent();
        m_keeper.setTopology(m_herdr.available(), m_herdr.agents(), m_herdr.workspaces(), m_herdr.panes());
        if (m_herdr.available() && m_serverStarting) {
            m_serverStarting = false;
            m_serverWait.stop();
            emit notice(tr("herdr server is running"));
        }
        m_sessions.setLive(m_herdr.agents(), m_herdr.available());
        m_cards.setLive(m_herdr.agents(), m_herdr.available());
        m_screens.setLive(m_herdr.agents(), m_herdr.available());
        m_team.setLive(m_herdr.agents(), m_herdr.available());
        m_costs.setAgents(m_herdr.paneNames(), m_herdr.available());
        noteChanges();
        m_workspaces.setTopology(m_herdr.workspaces(), m_herdr.panes(), m_herdr.paneNames(), m_herdr.available());
        updateProvisional();
        QHash<QString, QString> panes;
        const QHash<QString, QString> names = m_herdr.paneNames();
        for (auto it = names.begin(); it != names.end(); ++it)
            if (it.value() != m_config.target)
                panes.insert(it.value(), it.key());
        m_background.setAgents(panes);
        checkUnnamed();
        emit herdrChanged();
    });
    connect(&m_workspaces, &Workspaces::changed, this, [this] {
        ++m_workspacesRevision;
        emit workspacesChanged();
    });
    connect(&m_workspaces, &Workspaces::started, this,
            [this](const QString &agent, const QString &workspace, const QString &session, const QString &title,
                   const QString &label) {
                m_started.insert(agent, {{"label", label}, {"title", title}, {"resumed", !session.isEmpty()},
                                         {"at", QDateTime::currentMSecsSinceEpoch()}});
                OutboxEntry entry;
                entry.card = agent;
                entry.message = Protocol::startMessage(agent, session, workspace);
                entry.hqEvent = session.isEmpty() ? "started" : "resumed";
                entry.hqSession = session;
                entry.hqWorkspace = workspace;
                m_outbox.enqueue(entry);
                updateProvisional();
                m_herdr.refresh();
                emit notice(session.isEmpty() ? tr("Started %1 in %2").arg(agent, label)
                                              : tr("Resumed %1 in %2").arg(agent, label));
            });
    connect(&m_workspaces, &Workspaces::failed, this, [this](const QString &workspace, const QString &, const QString &message) {
        emit notice(tr("Could not start Claude in %1: %2").arg(m_workspaces.label(workspace), message));
    });
    m_draftSave.setSingleShot(true);
    m_draftSave.setInterval(400);
    connect(&m_draftSave, &QTimer::timeout, this, &Backend::saveDrafts);
    loadDrafts();
}

// Members are destroyed one by one; none may signal into a half-destroyed
// backend on the way out.
Backend::~Backend() {
    // A decision techwatch.py is recording still reaches the outbox (sent
    // on the next start if not now).
    m_tech.finishRunning(5000);
    m_scout.finishRunning(5000);
    disconnect(&m_outbox, nullptr, this, nullptr);
    disconnect(&m_herdr, nullptr, this, nullptr);
    disconnect(&m_cards, nullptr, this, nullptr);
    disconnect(&m_notifier, nullptr, this, nullptr);
    disconnect(&m_updater, nullptr, this, nullptr);
    disconnect(&m_screens, nullptr, this, nullptr);
    disconnect(&m_keeper, nullptr, this, nullptr);
    disconnect(&m_phone, nullptr, this, nullptr);
    if (QCoreApplication::instance())
        QCoreApplication::instance()->removeEventFilter(this);
    m_away.waitingNow = nullptr;
    disconnect(&m_sessions, nullptr, this, nullptr);
    disconnect(&m_workspaces, nullptr, this, nullptr);
    disconnect(&m_background, nullptr, this, nullptr);
}

void Backend::start() {
    m_sessions.load();
    m_outbox.load();
    m_herdr.start();
    m_phone.start();
    m_decisionsUpdate.start();
    if (m_setup.active()) {
        m_setup.installFiles();
        // A new user's herdr server isn't running yet: it's started (once)
        // when the check has found herdr and the first look says none answers.
        m_setup.check();
    }
}

QString Backend::masterStatus() const {
    return statusOf(shownTarget());
}

QString Backend::ownMasterStatus() const {
    return statusOf(m_config.target);
}

QVariantList Backend::pendingMessages() const {
    QVariantList list;
    for (const auto &e : m_outbox.entries()) {
        if (e.delivered)
            continue;
        list << QVariantMap{{"id", e.id}, {"at", e.at}, {"message", e.message}, {"error", e.error}};
    }
    return list;
}

bool Backend::updateAnswered() {
    // A question master has dropped from its card is over: if the id comes
    // back it is a new question, and the old answer doesn't answer it.
    const auto &entries = m_outbox.entries();
    const QHash<QString, int> before = m_retired;
    QHash<QString, QSet<QString>> openIds;
    for (int i = 0; i < entries.size(); ++i) {
        const QString &cardName = entries[i].card;
        if (cardName.isEmpty())
            continue;
        if (!openIds.contains(cardName)) {
            QSet<QString> ids;
            const QVariantMap c = m_cards.card(cardName);
            if (!c.isEmpty()) {
                ids.insert(QString());  // marks "the card exists"
                for (const auto &q : c.value("questions").toList())
                    ids.insert(q.toMap().value("id").toString());
            }
            openIds.insert(cardName, ids);
        }
        const QSet<QString> &ids = openIds[cardName];
        if (!ids.contains(QString()))
            continue;  // no card to compare with: leave the answers alone
        for (const auto &a : entries[i].answers)
            if (!ids.contains(a.question))
                m_retired[cardName + "/" + a.question] = entries.size();
    }
    QSet<QString> keys;
    for (int i = 0; i < entries.size(); ++i)
        for (const auto &a : entries[i].answers) {
            const QString key = entries[i].card + "/" + a.question;
            if (i >= m_retired.value(key, 0))
                keys.insert(key);
        }
    keys.subtract(m_reopened);
    m_cards.setAnswered(keys);
    return m_retired != before;
}

QString Backend::questionState(const QString &card, const QString &question) const {
    if (m_reopened.contains(card + "/" + question))
        return {};
    return m_outbox.questionState(card, question, m_retired.value(card + "/" + question, 0));
}

QString Backend::answerSummary(const QString &card, const QString &question) const {
    Protocol::Answer a;
    if (!m_outbox.latestAnswer(card, question, &a, nullptr, m_retired.value(card + "/" + question, 0)))
        return {};
    QStringList parts;
    if (!a.answer.isEmpty())
        parts << a.answer.join(", ");
    if (!a.text.isEmpty())
        parts << "“" + a.text + "”";
    if (!a.images.isEmpty())
        parts << tr("%n images", "", a.images.size());
    return parts.join(" · ");
}

QVariantMap Backend::lastAnswer(const QString &card, const QString &question) const {
    Protocol::Answer a;
    if (!m_outbox.latestAnswer(card, question, &a, nullptr, m_retired.value(card + "/" + question, 0)))
        return {};
    return {{"answer", a.answer}, {"text", a.text}, {"images", a.images}};
}

void Backend::reopen(const QString &card, const QString &question) {
    m_reopened.insert(card + "/" + question);
    ++m_revision;
    updateAnswered();
    emit outboxChanged();
}

Protocol::Answer Backend::draftedAnswer(const QString &card, const QVariantMap &question) const {
    const QString key = card + "/" + question.value("id").toString();
    Protocol::Answer a;
    a.question = question.value("id").toString();
    // Picks are kept in the card's option order, whatever order they were
    // clicked in, and only ids the question still offers count.
    const QStringList picked = draft(key + "#sel").split(',', Qt::SkipEmptyParts);
    for (const auto &option : question.value("options").toList()) {
        const QString id = option.toMap().value("id").toString();
        if (picked.contains(id))
            a.answer << id;
    }
    a.text = draft(key).trimmed();
    a.images = images(key);
    // HQ plugin: the question's type travels with the answer, only while the
    // plugin is on (off: the outbox line is exactly as before). "event" is
    // the user's explicit "no type"; master never sees the type.
    if (m_hq.wanted()) {
        const QString picked = draft(key + "#type");
        a.type = picked == "event" ? QString()
                 : !picked.isEmpty() ? picked
                                     : question.value("type").toString();
    }
    return a;
}

int Backend::draftedCount(const QString &card) const {
    int n = 0;
    for (const auto &q : m_cards.card(card).value("questions").toList()) {
        const QVariantMap question = q.toMap();
        if (!questionState(card, question.value("id").toString()).isEmpty())
            continue;
        const Protocol::Answer a = draftedAnswer(card, question);
        n += a.answer.isEmpty() && a.text.isEmpty() && a.images.isEmpty() ? 0 : 1;
    }
    return n;
}

bool Backend::submitCard(const QString &card) {
    QList<Protocol::Answer> answers;
    for (const auto &q : m_cards.card(card).value("questions").toList()) {
        const QVariantMap question = q.toMap();
        if (!questionState(card, question.value("id").toString()).isEmpty())
            continue; // already sent and not reopened
        const Protocol::Answer a = draftedAnswer(card, question);
        if (a.answer.isEmpty() && a.text.isEmpty() && a.images.isEmpty())
            continue; // unanswered questions stay open for master
        answers << a;
    }
    return queueAnswers(card, answers);
}

bool Backend::queueAnswers(const QString &card, const QList<Protocol::Answer> &answers) {
    if (answers.isEmpty())
        return false;
    OutboxEntry entry;
    entry.card = card;
    entry.answers = answers;
    for (const auto &a : answers)
        entry.images << a.images;
    entry.message = Protocol::batchMessage(card, entry.answers);
    if (m_outbox.enqueue(entry).isEmpty())
        return false;
    for (const auto &a : entry.answers) {
        const QString key = card + "/" + a.question;
        m_reopened.remove(key);
        m_drafts.remove(key);
        m_drafts.remove(key + "#sel");
        m_drafts.remove(key + "#img");
        m_drafts.remove(key + "#type");
    }
    ++m_draftRevision;
    m_draftSave.start();
    updateAnswered();
    emit draftsChanged();
    return true;
}

void Backend::updateDecisions() {
    Decisions::Inputs in;
    for (int row = 0; row < m_cards.rowCount(); ++row) {
        const QString agent = m_cards.data(m_cards.index(row), CardModel::AgentRole).toString();
        const QVariantMap card = m_cards.card(agent);
        if (card.isEmpty())
            continue;  // a provisional card: no questions yet
        in.cards << card;
        in.labels.insert(agent, titleOf(agent, card.value("label").toString().isEmpty() ? agent : card.value("label").toString()));
    }
    in.live = m_herdr.agents();
    in.liveKnown = m_herdr.available();
    // As the cards list: a closed session whose agent runs again is back.
    in.closed = m_sessions.closedAgents();
    in.answered = [this](const QString &card, const QString &q) { return !questionState(card, q).isEmpty(); };
    for (auto it = in.live.begin(); it != in.live.end(); ++it) {
        const QString emoji = m_team.roleOf(it.key()).value("emoji").toString();
        if (!emoji.isEmpty())
            in.emoji.insert(it.key(), emoji);
    }
    for (const QVariantMap &card : std::as_const(in.cards)) {
        const QString agent = card.value("agent").toString();
        const QString emoji = m_team.roleOf(agent).value("emoji").toString();
        if (!emoji.isEmpty())
            in.emoji.insert(agent, emoji);
    }
    const QString scoutEmoji = m_team.roleOf("scout").value("emoji").toString();
    if (!scoutEmoji.isEmpty())
        in.emoji.insert("scout", scoutEmoji);
    for (const auto &g : m_tech.groups("proposed"))
        for (const auto &r : g.toMap().value("requests").toList())
            in.tech << r;
    in.scout = m_scout.list("open", QString());
    in.now = QDateTime::currentDateTime();
    m_decisions.setInputs(in);
    // What the reminder script can't read from the files (PROTOCOL.md 25).
    QStringList deciding;
    for (const auto &r : std::as_const(in.tech))
        if (!r.toMap().value("phase").toString().isEmpty())
            deciding << "tech:" + r.toMap().value("id").toString();
    for (const auto &o : std::as_const(in.scout))
        if (!o.toMap().value("phase").toString().isEmpty())
            deciding << "scout:" + o.toMap().value("id").toString();
    QStringList reopened(m_reopened.begin(), m_reopened.end());
    reopened.sort();
    m_decisions.writeAppState(deciding, reopened);
}

bool Backend::answerOne(const QString &agent, const QString &question) {
    const QVariantMap card = m_cards.card(agent);
    const QString title = titleOf(agent, card.value("label").toString().isEmpty() ? agent : card.value("label").toString());
    for (const auto &q : card.value("questions").toList()) {
        const QVariantMap qm = q.toMap();
        if (qm.value("id").toString() != question)
            continue;
        if (!questionState(agent, question).isEmpty()) {
            emit notice(tr("%1: that question was already answered; nothing more was sent.").arg(title));
            return false;
        }
        const Protocol::Answer a = draftedAnswer(agent, qm);
        if (a.answer.isEmpty() && a.text.isEmpty() && a.images.isEmpty()) {
            emit notice(tr("%1: pick an option or write an answer first.").arg(title));
            return false;
        }
        if (!queueAnswers(agent, {a})) {
            emit notice(tr("%1: the answer couldn't be queued: %2").arg(title, m_outbox.appendError()));
            return false;
        }
        emit notice(tr("Answered %1: sent to %2").arg(title, targetFor(agent)));
        return true;
    }
    emit notice(tr("%1: that question is no longer on the card; nothing was sent.").arg(title.isEmpty() ? agent : title));
    return false;
}

bool Backend::answerFromNotification(const QString &agent, const QString &question, const QString &option,
                                     const QString &label) {
    const QVariantMap card = m_cards.card(agent);
    const QString title = titleOf(agent, card.value("label").toString().isEmpty() ? agent : card.value("label").toString());
    for (const auto &q : card.value("questions").toList()) {
        const QVariantMap qm = q.toMap();
        if (qm.value("id").toString() != question)
            continue;
        if (!questionState(agent, question).isEmpty()) {
            emit notice(tr("%1: that question was already answered; nothing more was sent.").arg(title));
            return false;
        }
        for (const auto &o : qm.value("options").toList()) {
            const QVariantMap om = o.toMap();
            if (om.value("id").toString() != option)
                continue;
            if (!label.isEmpty() && om.value("label").toString() != label) {
                emit notice(tr("%1: that option now reads “%2”; nothing was sent. Answer on the card.")
                                .arg(title, om.value("label").toString()));
                return false;
            }
            // What Submit would send: this pick, with the note and images
            // drafted for the question.
            Protocol::Answer a = draftedAnswer(agent, qm);
            a.answer = QStringList{option};
            if (!queueAnswers(agent, {a})) {
                emit notice(tr("%1: the answer couldn't be queued: %2").arg(title, m_outbox.appendError()));
                return false;
            }
            emit notice(tr("Answered %1: %2").arg(title, om.value("label").toString()));
            return true;
        }
    }
    emit notice(tr("%1: that question or option is no longer on the card; nothing was sent.").arg(title));
    return false;
}

QString Backend::submitFromPhone(const QString &device, const QString &agent, const QList<PhoneAnswer> &answers) {
    const QVariantMap card = m_cards.card(agent);
    if (card.isEmpty())
        return tr("That card is gone.");
    if (answers.isEmpty())
        return tr("Pick an option or write an answer first.");
    const QString title = titleOf(agent, card.value("label").toString().isEmpty() ? agent : card.value("label").toString());
    // Every answer is checked before anything is queued: the batch goes out
    // whole, or not at all, as the card's Submit would send it.
    QHash<QString, Protocol::Answer> checked;
    for (const PhoneAnswer &in : answers) {
        if (checked.contains(in.question))
            return tr("bad request");
        QVariantMap qm;
        for (const auto &q : card.value("questions").toList())
            if (q.toMap().value("id").toString() == in.question)
                qm = q.toMap();
        const QString text = qm.value("text").toString();
        if (qm.isEmpty())
            return tr("A question is no longer on the card. Look again; nothing was sent.");
        if (!questionState(agent, in.question).isEmpty())
            return tr("“%1” was already answered; nothing was sent. Look again.").arg(text);
        const QString kind = qm.value("kind").toString().isEmpty() ? QStringLiteral("single") : qm.value("kind").toString();
        const bool textOk = kind == "text" || qm.value("allow_text").toBool();
        const QString note = in.text.trimmed();
        if (!note.isEmpty() && !textOk)
            return tr("“%1” takes no note.").arg(text);
        if (kind == "text" && !in.options.isEmpty())
            return tr("“%1” takes only text.").arg(text);
        if ((kind == "single" || kind == "confirm") && in.options.size() > 1)
            return tr("“%1” takes one option.").arg(text);
        if (in.options.isEmpty() && note.isEmpty())
            return tr("“%1” has nothing picked or written.").arg(text);
        if (in.options.size() != in.labels.size())
            return tr("bad request");
        // Every option the phone picked must still be there, in the same words.
        QStringList picked;
        for (const auto &o : qm.value("options").toList()) {
            const QVariantMap om = o.toMap();
            const int at = in.options.indexOf(om.value("id").toString());
            if (at < 0)
                continue;
            if (om.value("label").toString() != in.labels.at(at))
                return tr("“%1” changed (an option now reads “%2”); nothing was sent. Look again.")
                    .arg(text, om.value("label").toString());
            picked << om.value("id").toString();  // in the card's order
        }
        if (picked.size() != in.options.size())  // also catches an id sent twice
            return tr("“%1” changed (an option is gone); nothing was sent. Look again.").arg(text);
        Protocol::Answer a;
        a.question = in.question;
        a.answer = picked;
        a.text = note;
        checked.insert(in.question, a);
    }
    // In the card's question order, as the desktop's Submit batches them.
    // Exactly what the phone showed and sent: a draft on the desktop for
    // these questions is replaced, as Submit would.
    QList<Protocol::Answer> batch;
    for (const auto &q : card.value("questions").toList()) {
        const QString id = q.toMap().value("id").toString();
        if (checked.contains(id))
            batch << checked.value(id);
    }
    QStringList replaced;
    for (const Protocol::Answer &a : batch) {
        const QString key = agent + "/" + a.question;
        if (!draft(key).trimmed().isEmpty() || !draft(key + "#sel").isEmpty() || !images(key).isEmpty())
            replaced << a.question;
    }
    if (!queueAnswers(agent, batch))
        return tr("The answers couldn't be queued: %1").arg(m_outbox.appendError());
    emit notice(tr("Submitted from %1: %2 (%n answers)", "", batch.size()).arg(device, title));
    if (!replaced.isEmpty())
        emit notice(tr("%1: the phone's answers replaced what was drafted here for %2 (picks, notes or images not sent).")
                        .arg(title, replaced.join(", ")));
    return {};
}

QString Backend::messageFromPhone(const QString &device, const QString &text) {
    OutboxEntry entry;
    entry.text = text.trimmed();
    if (entry.text.isEmpty())
        return tr("Write something first.");
    entry.message = Protocol::generalMessage(entry.text, {});
    if (m_outbox.enqueue(entry).isEmpty())
        return tr("The message couldn't be queued: %1").arg(m_outbox.appendError());
    emit notice(tr("Message to %1 from %2 queued.").arg(m_config.target, device));
    return {};
}

QList<NotifyItem> Backend::notifyItems() const {
    QList<NotifyItem> items;
    QStringList agents(m_cards.fileAgents().begin(), m_cards.fileAgents().end());
    agents.sort();
    for (const QString &agent : agents) {
        const QVariantMap card = m_cards.card(agent);
        if (card.value("state").toString() != "needs_you")
            continue;
        const QString title = titleOf(agent, card.value("label").toString().isEmpty() ? agent : card.value("label").toString());
        QStringList ids;
        QList<QVariantMap> open;
        for (const auto &q : card.value("questions").toList()) {
            const QVariantMap qm = q.toMap();
            ids << qm.value("id").toString();
            if (questionState(agent, qm.value("id").toString()).isEmpty())
                open << qm;
        }
        // Every question answered: nothing left to ask the user about.
        if (!ids.isEmpty() && open.isEmpty())
            continue;
        NotifyItem item;
        // The same open questions (master rewriting the card) are the same
        // thing; once one is answered, the rest are news.
        QStringList openIds;
        for (const auto &q : open)
            openIds << q.value("id").toString();
        item.key = "card:" + agent + ":" + openIds.join(",");
        item.agent = agent;
        item.summary = agent == "master" ? tr("Master asks you") : tr("%1 needs you").arg(title);
        if (open.isEmpty()) {
            item.body = card.value("headline").toString();
        } else {
            const QVariantMap first = open.first();
            item.body = first.value("text").toString();
            if (open.size() > 1)
                item.body += "\n" + tr("(+%n more questions)", "", open.size() - 1);
            const QString kind = first.value("kind").toString().isEmpty() ? QStringLiteral("single") : first.value("kind").toString();
            if (kind == "single" || kind == "confirm")
                for (const auto &o : first.value("options").toList()) {
                    if (item.options.size() == 3)
                        break;
                    const QVariantMap om = o.toMap();
                    QString label = om.value("label").toString();
                    if (label.size() > 40)
                        label = label.left(39) + "…";
                    item.options << QVariantMap{{"question", first.value("id")}, {"option", om.value("id")},
                                                {"label", label}, {"full", om.value("label")}};
                }
        }
        items << item;
    }
    const QHash<QString, QString> live = m_herdr.agents();
    QStringList names = live.keys();
    names.sort();
    for (const QString &agent : names) {
        if (live.value(agent) != "blocked")
            continue;
        const QVariantMap card = m_cards.card(agent);
        const QString title = titleOf(agent, card.value("label").toString().isEmpty() ? agent : card.value("label").toString());
        NotifyItem item;
        item.key = "blocked:" + agent;
        item.agent = agent;
        item.summary = tr("%1 is blocked").arg(title);
        item.body = tr("It's waiting for an answer in its terminal.");
        item.herdrButton = true;
        items << item;
    }
    return items;
}

void Backend::noteChanges() {
    // Finished: working, then done or idle. Failed: gone while herdr is up,
    // without being closed from here.
    if (m_herdr.available()) {
        const QHash<QString, QString> now = m_herdr.agents();
        const QSet<QString> closed = m_sessions.closedAgents();
        for (auto it = m_lastStatus.begin(); it != m_lastStatus.end(); ++it) {
            const QString is = now.value(it.key());
            if (it.value() == "working" && (is == "done" || is == "idle"))
                m_away.record(it.key(), "finished");
            // Gone in the middle of work, and not closed from here: if it's
            // still gone in 20 s (not one odd poll), that's a failure. An
            // idle or done agent going away is a normal close.
            if (is.isEmpty() && (it.value() == "working" || it.value() == "blocked")
                && !closed.contains(it.key()) && m_sessions.busy(it.key()).isEmpty()) {
                const QString agent = it.key(), was = it.value();
                QTimer::singleShot(20000, this, [this, agent, was] {
                    if (m_herdr.available() && !m_herdr.agents().contains(agent)
                        && !m_sessions.closedAgents().contains(agent))
                        m_away.record(agent, "failed", was == "blocked" ? tr("gone from herdr while blocked")
                                                                        : tr("gone from herdr while working"));
                });
            }
        }
        m_lastStatus = now;
    }
    for (const QString &agent : m_cards.fileAgents()) {
        const QString state = m_cards.card(agent).value("state").toString();
        const QString was = m_lastCardState.value(agent);
        if (!was.isEmpty() && was != state && state == "done")
            m_away.record(agent, "finished");
        m_lastCardState.insert(agent, state);
    }
}

bool Backend::eventFilter(QObject *watched, QEvent *event) {
    switch (event->type()) {
    case QEvent::MouseButtonPress:
    case QEvent::KeyPress:
    case QEvent::Wheel:
    case QEvent::TouchBegin:
        m_away.touched();
        break;
    default:
        break;
    }
    return QObject::eventFilter(watched, event);
}

bool Backend::folderExists(const QString &folder) const {
    // A full path (or ~): master resolves a relative one from its own folder.
    const QString path = Links::expand(folder.trimmed());
    return QDir::isAbsolutePath(path) && QFileInfo(path).isDir();
}

QString Backend::roleModel(const QString &agent) const {
    return Models::forAgent(m_config.teamFile, agent);
}

QString Backend::freshSessionBlocker(const QString &agent) const {
    if (agent.isEmpty() || isMasterAgent(agent))
        return tr("%1 can't be restarted from a card.").arg(agent);
    if (!m_herdr.available())
        return tr("herdr can't be reached, so it isn't known what %1 is doing.").arg(agent);
    if (!m_sessions.busy(agent).isEmpty())
        return tr("%1 is being closed or started right now.").arg(agent);
    const QString status = m_herdr.agents().value(agent);
    if (!m_herdr.agents().contains(agent))
        return tr("%1 isn't running.").arg(agent);
    if (status == "working")
        return tr("%1 is working. Wait until it is done.").arg(agent);
    if (status == "blocked")
        return tr("%1 is waiting at a prompt. Answer it first.").arg(agent);
    if (status != "idle" && status != "done")
        return tr("herdr doesn't say what %1 is doing.").arg(agent);
    // Locks that can't be read might be this agent's.
    if (!m_locks.error().isEmpty())
        return tr("The locks can't be read: %1").arg(m_locks.error());
    for (const auto &l : m_locks.locks()) {
        const QVariantMap lock = l.toMap();
        if (!lock["expired"].toBool() && lock["owner"].toString().compare(agent, Qt::CaseInsensitive) == 0)
            return tr("%1 holds a lock: %2").arg(agent, lock["what"].toString());
    }
    // No answer is not "none running".
    if (!m_background.known(agent))
        return tr("Its background tasks haven't been checked yet. Try again in a moment.");
    if (const int n = m_background.counts().value(agent); n > 0)
        return tr("%1 has %n background task(s) running.", "", n).arg(agent);
    return {};
}

bool Backend::requestFreshSession(const QString &agent, const QString &task, const QString &model) {
    const QString what = task.simplified();
    if (what.isEmpty() || (!model.isEmpty() && !Models::userMayPick(model)))
        return false;
    // Looked at again now: the dialog may have been open a while.
    if (const QString why = freshSessionBlocker(agent); !why.isEmpty()) {
        emit notice(why);
        return false;
    }
    OutboxEntry entry;
    entry.text = "fresh session for " + agent + ": " + what;
    entry.message = Protocol::freshSessionMessage(agent, model.isEmpty() ? roleModel(agent) : model,
                                                  !model.isEmpty(), what);
    entry.target = targetFor(agent);
    if (m_outbox.enqueue(entry).isEmpty()) {
        emit notice(tr("The request couldn't be queued: %1").arg(m_outbox.appendError()));
        return false;
    }
    emit notice(tr("Queued for %1: a fresh session for %2").arg(targetFor(agent), agent));
    return true;
}

bool Backend::requestNewAgent(const QString &job, const QString &folder, const QString &model) {
    if (!model.isEmpty() && !Models::userMayPick(model))
        return false;
    // One line each, as master reads it.
    const QString what = job.simplified();
    // One line for master: no line breaks or other control characters.
    QString where = folder.simplified();
    if (what.isEmpty())
        return false;
    if (where.isEmpty())
        where = QStringLiteral("~");
    if (!folderExists(where)) {
        emit notice(tr("There's no folder %1").arg(where));
        return false;
    }
    OutboxEntry entry;
    entry.text = "new agent: " + what + " in " + where;
    if (!model.isEmpty())
        entry.text += " [model: " + model + ", picked by the user]";
    entry.message = Protocol::generalMessage(entry.text);
    entry.target = shownTarget();
    if (m_outbox.enqueue(entry).isEmpty()) {
        emit notice(tr("The request couldn't be queued: %1").arg(m_outbox.appendError()));
        return false;
    }
    emit notice(tr("Queued for %1: a new agent in %2").arg(shownTarget(), where));
    return true;
}

void Backend::updateStoryAgents() {
    m_stories.setAgents(m_cards.storyAgents());
}

bool Backend::startStory(const QString &id) {
    m_stories.refresh();
    if (const QString why = m_stories.cantStart(id); !why.isEmpty()) {
        emit notice(why);
        return false;
    }
    OutboxEntry entry;
    entry.text = "start story " + id;
    entry.message = Protocol::startStoryMessage(id);
    entry.target = shownTarget();
    if (m_outbox.enqueue(entry).isEmpty()) {
        emit notice(tr("The request couldn't be queued: %1").arg(m_outbox.appendError()));
        return false;
    }
    m_stories.markStarting(id);
    emit notice(tr("Asked %1 to start an agent for %2").arg(shownTarget(), id));
    return true;
}

bool Backend::decideTech(const QString &id, const QString &decision, const QString &note, const QString &version) {
    QString why;
    if (!m_tech.decide(id, decision, note, version, &why)) {
        emit notice(why);
        return false;
    }
    return true;
}

QVariantList Backend::researchAgents() const {
    const auto roles = m_team.byAgent();
    QStringList agents = roles.keys();
    agents.removeAll("master");  // it coordinates; the script skips it too
    std::sort(agents.begin(), agents.end());
    QVariantList list;
    for (const QString &a : agents)
        list << QVariantMap{{"agent", a},
                            {"emoji", roles.value(a).value("emoji")},
                            {"title", roles.value(a).value("title")},
                            {"status", m_team.statusOf(a)}};
    return list;
}

bool Backend::startResearch(const QStringList &agents) {
    QStringList all;
    for (const QVariant &v : researchAgents())
        all << v.toMap().value("agent").toString();
    QStringList chosen;
    for (const QString &a : agents)
        if (all.contains(a) && !chosen.contains(a))
            chosen << a;
    if (!agents.isEmpty() && chosen.isEmpty()) {
        emit notice(tr("None of those agents has a team role."));
        return false;
    }
    if (agents.isEmpty())
        chosen = all;
    if (chosen.isEmpty()) {
        emit notice(tr("No agent has a team role, so there's nobody to ask."));
        return false;
    }
    QString why;
    if (!m_research.start(chosen, &why)) {
        emit notice(why);
        return false;
    }
    return true;
}

bool Backend::queueTech(const QString &id, const QString &agent, const QString &decision, const QString &note) {
    OutboxEntry entry;
    entry.text = QString("tech %1 %2").arg(id, decision);
    entry.message = Protocol::techMessage(id, agent, decision, note);
    if (m_outbox.enqueue(entry).isEmpty()) {
        // Recorded in the file but master doesn't know: kept on the request
        // with a way to send it again, not only said in a toast.
        const QString why = tr("%1 is %2 in its file, but %3 couldn't be told: %4")
                                .arg(id, TechWatch::statusFor(decision), m_config.target, m_outbox.appendError());
        m_techUnsent.insert(id, QVariantMap{{"agent", agent}, {"decision", decision}, {"note", note}, {"error", why}});
        emit notice(why);
        emit outboxChanged();
        return false;
    }
    const bool had = m_techUnsent.remove(id) > 0;
    if (had)
        emit outboxChanged();
    return true;
}

bool Backend::resendTech(const QString &id) {
    if (!m_techUnsent.contains(id))
        return false;
    const QVariantMap u = m_techUnsent.value(id);
    if (!queueTech(id, u.value("agent").toString(), u.value("decision").toString(), u.value("note").toString()))
        return false;
    setDraft("tech#" + id, QString());
    emit notice(tr("%1: sent to %2").arg(id, m_config.target));
    return true;
}

QString Backend::techDelivery(const QString &id, const QString &status) const {
    if (m_techUnsent.contains(id))
        return "unsent";
    const QString prefix = "[dashboard] tech=" + id + " ";
    const auto &entries = m_outbox.entries();
    for (auto it = entries.crbegin(); it != entries.crend(); ++it) {
        if (!it->message.startsWith(prefix))
            continue;
        if (!status.isEmpty()) {
            static const QRegularExpression decisionRe(" decision=([a-z-]+) ");
            const auto m = decisionRe.match(it->message);
            if (!m.hasMatch() || TechWatch::statusFor(m.captured(1)) != status)
                return QString();
        }
        return it->delivered ? "delivered" : "pending";
    }
    return QString();
}

bool Backend::decideScout(const QString &id, const QString &decision, const QString &note, const QString &version) {
    QString why;
    if (!m_scout.decide(id, decision, note, version, &why)) {
        emit notice(why);
        return false;
    }
    return true;
}

bool Backend::startScoutScan() {
    QString why;
    if (!m_scout.startScan(&why)) {
        emit notice(why);
        return false;
    }
    return true;
}

bool Backend::queueScout(const QString &id, const QString &decision, const QString &note) {
    OutboxEntry entry;
    entry.text = QString("scout %1 %2").arg(id, decision);
    entry.message = Protocol::scoutMessage(id, decision, note);
    if (m_outbox.enqueue(entry).isEmpty()) {
        const QString why = tr("%1 is %2 in its file, but %3 couldn't be told: %4")
                                .arg(id, Scout::statusFor(decision), m_config.target, m_outbox.appendError());
        m_scoutUnsent.insert(id, QVariantMap{{"decision", decision}, {"note", note}, {"error", why}});
        emit notice(why);
        emit outboxChanged();
        return false;
    }
    if (m_scoutUnsent.remove(id) > 0)
        emit outboxChanged();
    return true;
}

bool Backend::resendScout(const QString &id) {
    if (!m_scoutUnsent.contains(id))
        return false;
    const QVariantMap u = m_scoutUnsent.value(id);
    for (const QVariant &v : m_scout.list("all", QString()))
        if (v.toMap().value("id") == id && v.toMap().value("status") != Scout::statusFor(u.value("decision").toString())) {
            m_scoutUnsent.remove(id);
            emit outboxChanged();
            emit notice(tr("%1 changed since; that decision wasn't sent.").arg(id));
            return false;
        }
    if (!queueScout(id, u.value("decision").toString(), u.value("note").toString()))
        return false;
    emit notice(tr("%1: sent to %2").arg(id, m_config.target));
    return true;
}

QString Backend::scoutDelivery(const QString &id, const QString &status) const {
    // Unsent, while the file still shows that decision (not after the
    // expiry sweep or master changed it).
    if (m_scoutUnsent.contains(id))
        return status.isEmpty() || Scout::statusFor(m_scoutUnsent.value(id).value("decision").toString()) == status
                   ? QStringLiteral("unsent") : QString();
    const QString prefix = "[dashboard] scout=" + id + " ";
    const auto &entries = m_outbox.entries();
    for (auto it = entries.crbegin(); it != entries.crend(); ++it) {
        if (!it->message.startsWith(prefix))
            continue;
        if (!status.isEmpty()) {
            static const QRegularExpression decisionRe(" decision=([a-z-]+) ");
            const auto m = decisionRe.match(it->message);
            if (!m.hasMatch() || Scout::statusFor(m.captured(1)) != status)
                return QString();
        }
        return it->delivered ? "delivered" : "pending";
    }
    return QString();
}

void Backend::showWindow(const QString &agent) {
    emit raiseRequested(agent);
    // Wayland lets a window raise itself only with a token; Omarchy's
    // helper asks Hyprland instead (best effort: the window is there either way).
    if (m_config.notifySink)
        QProcess::startDetached("omarchy-hyprland-focus-app", {"^herdr-master$"});
}

void Backend::setNotifications(bool on) {
    if (on == m_notifyOn)
        return;
    m_notifyOn = on;
    m_notifier.setEnabled(on);
    emit settingsChanged();
    // Said only when kept; otherwise the notice says why it won't last.
    if (saveSettings())
        emit notice(on ? tr("Desktop notifications on") : tr("Desktop notifications off"));
}

void Backend::setWindowActive(bool on) {
    if (on == m_windowActive)
        return;
    m_windowActive = on;
    m_notifier.setSuppressed(on);
    emit windowActiveChanged();
}

void Backend::loadSettings() {
    QFile f(m_config.stateDir + "/settings.json");
    if (!f.exists())
        return;
    QString why;
    QJsonObject o;
    if (!f.open(QIODevice::ReadOnly)) {
        why = f.errorString();
    } else {
        QJsonParseError error;
        const QJsonDocument doc = QJsonDocument::fromJson(f.readAll(), &error);
        if (error.error != QJsonParseError::NoError)
            why = error.errorString();
        else if (!doc.isObject())
            why = tr("not a JSON object");
        o = doc.object();
    }
    if (!why.isEmpty()) {
        QFile::remove(f.fileName() + ".bad");
        QFile::copy(f.fileName(), f.fileName() + ".bad");
        QTimer::singleShot(0, this, [this, why] {
            emit notice(tr("Settings in %1 couldn't be read (%2); using the defaults (a copy is in settings.json.bad).")
                            .arg(m_config.stateDir + "/settings.json", why));
        });
        return;
    }
    m_notifyOn = o["notifications"].toBool(true);
    m_phone.load(o["phone"].toObject());
    // HQ plugin: a missing object is off, and off touches nothing.
    if (o["hq"].isObject()) {
        const QJsonObject hq = o["hq"].toObject();
        m_hqConfigured = true;
        m_hqEnabled = hq["enabled"].toBool(false);
        if (hq.contains("url"))
            m_hqUrl = hq["url"].toString();
        if (m_hqEnabled) {
            m_hq.configure(true, m_hqUrl);
            // Said once the window is listening.
            if (!m_hq.enabled() && !m_hq.lastError().isEmpty())
                QTimer::singleShot(0, this, [this] { emit notice(m_hq.lastError()); });
        }
    }
}

void Backend::setHq(bool on, const QString &url) {
    const QString clean = url.trimmed().isEmpty() ? QStringLiteral("http://127.0.0.1:7171") : url.trimmed();
    m_hqConfigured = true;
    m_hqEnabled = on;
    m_hqUrl = clean;
    m_hq.configure(on, clean);  // re-reads the token; says why if it can't
    emit settingsChanged();
    saveSettings();
}

QJsonObject Backend::settingsObject() const {
    QJsonObject o{{"notifications", m_notifyOn}, {"phone", m_phone.toJson()}};
    // Only the url and the switch: the token is never in settings.json.
    if (m_hqConfigured)
        o["hq"] = QJsonObject{{"enabled", m_hqEnabled}, {"url", m_hqUrl}};
    return o;
}

bool Backend::saveSettings() {
    QSaveFile out(m_config.stateDir + "/settings.json");
    if (!out.open(QIODevice::WriteOnly)
        || out.write(QJsonDocument(settingsObject()).toJson()) < 0
        || !out.commit()) {
        emit notice(tr("The setting couldn't be saved in %1 (%2): it's back to before after a restart.")
                        .arg(m_config.stateDir + "/settings.json", out.errorString()));
        return false;
    }
    return true;
}

bool Backend::runAction(const QString &card, const QString &action) {
    if (action == "open") {
        focusAgent(card);
        return true;
    }
    OutboxEntry entry;
    entry.card = card;
    entry.message = Protocol::actionMessage(card, action);
    return !m_outbox.enqueue(entry).isEmpty();
}

bool Backend::sendGeneral(const QString &text) {
    OutboxEntry entry;
    entry.text = text.trimmed();
    entry.images = images("general");
    if (entry.text.isEmpty() && entry.images.isEmpty())
        return false;
    entry.message = Protocol::generalMessage(entry.text, entry.images);
    entry.target = shownTarget();  // the master of the board shown
    if (m_outbox.enqueue(entry).isEmpty())
        return false;
    m_drafts.remove("general");
    m_drafts.remove("general#img");
    ++m_draftRevision;
    m_draftSave.start();
    emit draftsChanged();
    return true;
}

bool Backend::sendTask(const QString &card, const QString &text) {
    if (isMasterAgent(card)) {
        emit notice(tr("A task for %1 goes in the message box, not a card.").arg(card));
        return false;
    }
    const QString key = "task/" + card;
    OutboxEntry entry;
    entry.card = card;
    entry.text = text.trimmed();
    entry.images = images(key);
    if (card.isEmpty() || (entry.text.isEmpty() && entry.images.isEmpty()))
        return false;
    entry.message = Protocol::taskMessage(card, entry.text, entry.images);
    if (m_outbox.enqueue(entry).isEmpty())
        return false;
    m_drafts.remove(key);
    m_drafts.remove(key + "#img");
    ++m_draftRevision;
    m_draftSave.start();
    emit draftsChanged();
    emit notice(tr("Sent the task for %1 to master").arg(card));
    return true;
}

QStringList Backend::images(const QString &key) const {
    return draft(key + "#img").split('\n', Qt::SkipEmptyParts);
}

// Copies the bytes to <state>/attachments/<uuid>.<ext>, with the extension
// of the format the bytes really are. Anything that isn't an image is refused.
QString Backend::saveAttachment(const QByteArray &data, QString *error) {
    QBuffer buffer;
    buffer.setData(data);
    buffer.open(QIODevice::ReadOnly);
    QImageReader reader(&buffer);
    QString format = QString::fromLatin1(reader.format()).toLower();
    if (data.isEmpty() || format.isEmpty() || !reader.canRead()) {
        if (error)
            *error = tr("not an image Qt can read");
        return {};
    }
    if (data.size() > 25 * 1024 * 1024) {
        if (error)
            *error = tr("larger than 25 MB");
        return {};
    }
    if (format == "jpeg")
        format = "jpg";
    QDir().mkpath(attachmentsDir());
    const QString path = attachmentsDir() + "/" + QUuid::createUuid().toString(QUuid::WithoutBraces) + "." + format;
    QSaveFile file(path);
    if (!file.open(QIODevice::WriteOnly) || file.write(data) != data.size() || !file.commit()) {
        if (error)
            *error = tr("cannot write %1").arg(path);
        return {};
    }
    return QFileInfo(path).absoluteFilePath();
}

bool Backend::addImages(const QString &key, const QStringList &paths) {
    if (paths.isEmpty())
        return false;
    setDraft(key + "#img", (images(key) + paths).join('\n'));
    return true;
}

bool Backend::attachData(const QString &key, const QByteArray &data) {
    QString error;
    const QString path = saveAttachment(data, &error);
    if (path.isEmpty()) {
        emit notice(tr("Could not attach the image: %1").arg(error));
        return false;
    }
    return addImages(key, {path});
}

int Backend::attachUrls(const QString &key, const QVariantList &urls) {
    QStringList saved, refused;
    for (const auto &value : urls) {
        const QUrl url = value.toUrl().isValid() ? value.toUrl() : QUrl(value.toString());
        if (!url.isLocalFile()) {
            refused << url.toString();
            continue;
        }
        QFile file(url.toLocalFile());
        QString error;
        const QString path = file.open(QIODevice::ReadOnly) ? saveAttachment(file.readAll(), &error) : QString();
        if (path.isEmpty())
            refused << QFileInfo(file.fileName()).fileName();
        else
            saved << path;
    }
    if (!refused.isEmpty())
        emit notice(tr("Not attached (only local image files): %1").arg(refused.join(", ")));
    addImages(key, saved);
    return saved.size();
}

bool Backend::pasteImage(const QString &key) {
    // Qt's clipboard first: raw image bytes keep their format; a copied file
    // arrives as a URL list.
    if (const QMimeData *mime = QGuiApplication::clipboard()->mimeData()) {
        for (const QString &format : mime->formats()) {
            if (format.startsWith("image/")) {
                const QByteArray data = mime->data(format);
                if (!data.isEmpty())
                    return attachData(key, data);
            }
        }
        if (mime->hasImage()) {
            QByteArray data;
            QBuffer buffer(&data);
            buffer.open(QIODevice::WriteOnly);
            qvariant_cast<QImage>(mime->imageData()).save(&buffer, "PNG");
            return attachData(key, data);
        }
        if (mime->hasUrls()) {
            QVariantList urls;
            bool images = true;
            for (const QUrl &url : mime->urls()) {
                urls << url;
                images = images && url.isLocalFile() && QImageReader(url.toLocalFile()).canRead();
            }
            if (images && !urls.isEmpty())
                return attachUrls(key, urls) > 0;
        }
        if (mime->hasText())
            return false; // plain text: let the box paste it
    }

    // Then wl-paste, for when Qt sees nothing (no focus, or a clipboard owner
    // Qt can't talk to).
    QProcess list;
    list.start(m_config.wlPaste, {"--list-types"});
    if (!list.waitForFinished(2000) || list.exitCode() != 0)
        return false;
    const QStringList types = QString::fromUtf8(list.readAllStandardOutput()).split('\n', Qt::SkipEmptyParts);
    QString type;
    for (const QString preferred : {"image/png", "image/jpeg", "image/webp", "image/gif", "image/bmp"})
        if (types.contains(preferred)) {
            type = preferred;
            break;
        }
    if (type.isEmpty())
        return false;
    QProcess paste;
    paste.start(m_config.wlPaste, {"--no-newline", "--type", type});
    if (!paste.waitForFinished(5000) || paste.exitCode() != 0) {
        emit notice(tr("wl-paste could not read the clipboard image"));
        return true; // it was an image; don't paste it as text
    }
    attachData(key, paste.readAllStandardOutput());
    return true;
}

void Backend::removeImage(const QString &key, const QString &path) {
    QStringList list = images(key);
    if (!list.removeAll(path))
        return;
    setDraft(key + "#img", list.join('\n'));
    // Only our own unsent copy is deleted, never anything outside attachments/.
    if (QFileInfo(path).absolutePath() == QFileInfo(attachmentsDir()).absoluteFilePath())
        QFile::remove(path);
}

void Backend::focusAgent(const QString &agent) {
    auto *process = new QProcess(this);
    connect(process, &QProcess::finished, this, [this, process, agent](int code, QProcess::ExitStatus status) {
        if (status != QProcess::NormalExit || code != 0) {
            const QString message = QJsonDocument::fromJson(process->readAllStandardOutput())
                                        .object()["error"].toObject()["message"].toString();
            emit notice(tr("Could not open %1 in herdr: %2").arg(agent, message.isEmpty() ? tr("herdr failed") : message));
        }
        process->deleteLater();
    });
    connect(process, &QProcess::errorOccurred, this, [this, process](QProcess::ProcessError e) {
        if (e == QProcess::FailedToStart) {
            emit notice(tr("Could not run %1").arg(m_config.program));
            process->deleteLater();
        }
    });
    process->start(m_config.program, {"agent", "focus", agent});
}

void Backend::setDraft(const QString &key, const QString &value) {
    if (m_drafts.value(key).toString() == value)
        return;
    if (value.isEmpty())
        m_drafts.remove(key);
    else
        m_drafts.insert(key, value);
    ++m_draftRevision;
    m_draftSave.start();
    emit draftsChanged();
}

void Backend::loadDrafts() {
    const QString path = m_config.stateDir + "/dashboard-drafts.json";
    QFile file(path);
    if (!file.exists())
        return;
    if (!file.open(QIODevice::ReadOnly)) {
        // There but unreadable: keep it as it is, and don't save over it.
        m_draftsBad = true;
        const QString why = file.errorString();
        QTimer::singleShot(0, this, [this, path, why] {
            emit notice(tr("Your saved drafts in %1 couldn't be read (%2): they start empty, and new drafts aren't "
                           "saved until it's fixed or removed.").arg(path, why));
        });
        return;
    }
    const QByteArray bytes = file.readAll();
    QJsonParseError parse;
    const QJsonDocument doc = QJsonDocument::fromJson(bytes, &parse);
    if (doc.isObject() || bytes.trimmed().isEmpty()) {
        m_drafts = doc.object().toVariantMap();
        return;
    }
    // Unreadable: keep a copy before the next keystroke writes over it. If
    // the copy can't be made, the file itself is kept: drafts aren't saved.
    QFile::remove(path + ".bad");
    const bool copied = QFile::copy(path, path + ".bad");
    m_draftsBad = !copied;
    const QString why = parse.error != QJsonParseError::NoError ? parse.errorString() : tr("not a JSON object");
    QTimer::singleShot(0, this, [this, path, why, copied] {
        emit notice(copied ? tr("Your saved drafts in %1 couldn't be read (%2): they start empty, and a copy is in "
                                "dashboard-drafts.json.bad.").arg(path, why)
                           : tr("Your saved drafts in %1 couldn't be read (%2) or copied: they start empty, and new "
                                "drafts aren't saved until it's fixed or removed.").arg(path, why));
    });
}

void Backend::saveDrafts() {
    m_draftSave.stop();
    if (m_draftsBad)
        return;  // the file on disk couldn't be read: it stays as it is (said at start)
    QDir().mkpath(m_config.stateDir);
    QSaveFile file(m_config.stateDir + "/dashboard-drafts.json");
    if (!file.open(QIODevice::WriteOnly)
        || file.write(QJsonDocument(QJsonObject::fromVariantMap(m_drafts)).toJson()) < 0
        || !file.commit()) {
        // Said once per problem, not on every keystroke.
        const QString error = file.errorString();
        if (error != m_draftSaveError)
            emit notice(tr("Your drafts couldn't be saved in %1 (%2): what you type is kept only until the app closes.")
                            .arg(m_config.stateDir + "/dashboard-drafts.json", error));
        m_draftSaveError = error;
        return;
    }
    m_draftSaveError.clear();
}

bool Backend::closeAgent(const QString &agent, bool stopBackground) {
    // Master's card (its questions) never closes master.
    if (isMasterAgent(agent)) {
        emit notice(tr("%1 isn't closed from a card.").arg(agent));
        return false;
    }
    if (m_closeErrors.remove(agent)) {
        ++m_sessionsRevision;
        emit sessionsChanged();
    }
    // The card's own words go into the registry, for the side panel.
    return m_sessions.close(agent, m_cards.card(agent), stopBackground);
}

// ---- projects (PROTOCOL.md 30) ---------------------------------------------

// The project that runs in this app: its master is the app's target.
QString Backend::ownProject() const {
    for (const auto &p : m_projects.list())
        if (p.toMap().value("master").toString() == m_config.target)
            return p.toMap().value("id").toString();
    return {};
}

QString Backend::projectOf(const QString &agent) const {
    if (m_projects.list().isEmpty())
        return {};
    const QString own = ownProject();
    const QString claimed = m_projects.claimedBy(agent, own);
    return claimed.isEmpty() ? own : claimed;
}

bool Backend::isMasterAgent(const QString &agent) const {
    return agent == "master" || agent == m_config.target || m_projects.isMaster(agent);
}

QString Backend::statusOf(const QString &agent) const {
    return m_herdr.available() ? m_herdr.agents().value(agent, "gone") : QStringLiteral("offline");
}

QString Backend::targetFor(const QString &agent) const {
    const QString project = projectOf(agent);
    if (project.isEmpty() || project == ownProject())
        return m_config.target;
    const QString master = m_projects.masterOf(project);
    return master.isEmpty() ? m_config.target : master;
}

// The master of the board shown: what the message box and the reply panel talk to.
QString Backend::shownTarget() const {
    if (m_shownProject.isEmpty() || m_shownProject == ownProject())
        return m_config.target;
    const QString master = m_projects.masterOf(m_shownProject);
    return master.isEmpty() ? m_config.target : master;
}

void Backend::showProject(const QString &id) {
    QString shown = id;
    const bool known = std::any_of(m_projects.list().cbegin(), m_projects.list().cend(),
                                   [&](const QVariant &p) { return p.toMap().value("id").toString() == id; });
    if (!known)
        shown = ownProject();
    if (shown == m_shownProject)
        return;
    m_shownProject = shown;
    applyProject();
    emit shownProjectChanged();
}

// The boards show one project's agents; without projects, every card.
void Backend::applyProject() {
    std::function<bool(const QString &)> accept;
    if (!m_projects.list().isEmpty())
        accept = [this](const QString &agent) { return projectOf(agent) == m_shownProject; };
    for (SectionModel *row : {&m_needs, &m_running, &m_backgroundRow, &m_idle})
        row->setAccept(accept);
    updateReplyAgent();
}

void Backend::updateReplyAgent() {
    const QString name = shownTarget() == m_config.target ? m_config.replyAgent : shownTarget();
    QString replyPane;
    const QHash<QString, QString> paneNames = m_herdr.paneNames();
    for (auto it = paneNames.begin(); it != paneNames.end(); ++it)
        if (it.value() == name && (replyPane.isEmpty() || it.key() < replyPane))
            replyPane = it.key();  // the same one every time, if two share the name
    m_reply.setName(name);
    m_reply.setAgent(replyPane, m_herdr.agents().value(name), m_herdr.available());
}

int Backend::projectOpen(const QString &id) const {
    int n = 0;
    for (int i = 0; i < m_cards.rowCount(); ++i) {
        const QModelIndex row = m_cards.index(i);
        if (projectOf(row.data(CardModel::AgentRole).toString()) == id)
            n += row.data(CardModel::OpenCountRole).toInt();
    }
    return n;
}

QVariantMap Backend::agentCountsOf(const QString &id) const {
    int working = 0, blocked = 0, idle = 0;
    const QString master = id.isEmpty() ? m_config.target : m_projects.masterOf(id);
    const QHash<QString, QString> live = m_herdr.agents();
    for (auto it = live.begin(); it != live.end(); ++it) {
        if (it.key() == master || (id == ownProject() && (it.key() == "master" || it.key() == m_config.target)))
            continue;
        if (projectOf(it.key()) != id)
            continue;
        if (it.value() == "working")
            ++working;
        else if (it.value() == "blocked")
            ++blocked;
        else
            ++idle;
    }
    return {{"working", working}, {"blocked", blocked}, {"idle", idle}};
}

int Backend::openQuestions(const QString &agent) const {
    int n = 0;
    for (const auto &q : m_cards.card(agent).value("questions").toList())
        n += questionState(agent, q.toMap().value("id").toString()).isEmpty() ? 1 : 0;
    return n;
}

bool Backend::dismissCard(const QString &agent) {
    if (isMasterAgent(agent)) {
        emit notice(tr("%1 isn't closed from a card.").arg(agent));
        return false;
    }
    // Master is only told when it is still waiting for answers.
    const bool tell = openQuestions(agent) > 0;
    const QVariantMap card = m_cards.card(agent);
    QString why;
    if (!m_sessions.dismiss(agent, card, tell, &why)) {
        emit notice(tr("Not dismissed: %1").arg(why));
        return false;
    }
    if (tell) {
        OutboxEntry entry;
        entry.card = agent;
        entry.message = Protocol::actionMessage(agent, "dismissed");
        entry.hqEvent = "dismissed";
        if (m_outbox.enqueue(entry).isEmpty()) {
            // Not left half done: master would go on waiting for answers.
            bool told = false;
            if (!m_sessions.restore(agent, &told, &why))
                emit notice(tr("%1 is dismissed, but %2 wasn't told: %3").arg(agent, targetFor(agent), why));
            else
                emit notice(tr("Not dismissed: %1 couldn't be told: %2").arg(targetFor(agent), m_outbox.appendError()));
            return false;
        }
    }
    emit notice(tr("Dismissed %1; show it again from the side panel").arg(agent));
    return true;
}

bool Backend::restoreCard(const QString &agent) {
    bool told = false;
    QString why;
    DismissedCard before;
    for (const auto &d : m_sessions.dismissed())
        if (d.agent == agent)
            before = d;
    if (!m_sessions.restore(agent, &told, &why)) {
        emit notice(tr("Not shown again: %1").arg(why));
        return false;
    }
    if (told) {
        OutboxEntry entry;
        entry.card = agent;
        entry.message = Protocol::actionMessage(agent, "restored");
        entry.hqEvent = "restored";
        if (m_outbox.enqueue(entry).isEmpty()) {
            // Kept dismissed, so that master can still be told later.
            const QVariantMap card{{"label", before.label}, {"topic", before.topic}, {"headline", before.headline}};
            if (!m_sessions.dismiss(agent, card, true, &why))
                emit notice(tr("%1 is back, but %2 wasn't told: %3").arg(agent, targetFor(agent), why));
            else
                emit notice(tr("Not shown again: %1 couldn't be told: %2").arg(targetFor(agent), m_outbox.appendError()));
            return false;
        }
    }
    return true;
}

QVariantList Backend::dismissedCards() const {
    const QSet<QString> hidden = m_sessions.closedAgents();
    QVariantList list;
    for (const auto &d : m_sessions.dismissed())
        if (hidden.contains(d.agent))
            list << QVariantMap{{"agent", d.agent}, {"label", d.label}, {"topic", d.topic},
                                {"headline", d.headline}, {"dismissedAt", d.dismissedAt}};
    return list;
}

void Backend::dismissCloseError(const QString &agent) {
    if (m_closeErrors.remove(agent)) {
        ++m_sessionsRevision;
        emit sessionsChanged();
    }
}

bool Backend::resumeSession(const QString &sessionId) {
    for (const auto &s : m_sessions.visible())
        if (s.sessionId == sessionId)
            return m_sessions.resume(sessionId, m_labels.get(s.agent));
    return m_sessions.resume(sessionId);
}

bool Backend::startFreshSession(const QString &sessionId) {
    for (const auto &s : m_sessions.visible())
        if (s.sessionId == sessionId)
            return m_sessions.startFresh(sessionId, m_labels.get(s.agent));
    return false;
}

QVariantList Backend::closedSessions() const {
    QVariantList list;
    for (const auto &s : m_sessions.visible())
        list << QVariantMap{{"agent", s.agent},     {"label", s.label},         {"topic", s.topic},
                            {"headline", s.headline}, {"cwd", s.cwd},           {"sessionId", s.sessionId},
                            {"closedAt", s.closedAt}, {"error", s.error},       {"busy", m_sessions.busy(s.agent)},
                            {"done", m_cards.card(s.agent).value("state").toString() == "done"}};
    return list;
}

// Every live agent has a card: master's, or until master writes one, a
// provisional card built from what herdr and this app know (section 7).
void Backend::updateProvisional() {
    const QHash<QString, QString> live = m_herdr.agents();
    QHash<QString, QString> paneOf;
    const QHash<QString, QString> names = m_herdr.paneNames();
    for (auto it = names.begin(); it != names.end(); ++it)
        paneOf.insert(it.value(), it.key());
    // Forget what we started once herdr has had time to show it and doesn't.
    const qint64 now = QDateTime::currentMSecsSinceEpoch();
    for (auto it = m_started.begin(); it != m_started.end();) {
        if (m_herdr.available() && !live.contains(it.key()) && now - it.value().value("at").toLongLong() > 15000)
            it = m_started.erase(it);
        else
            ++it;
    }
    QSet<QString> agents(live.keyBegin(), live.keyEnd());
    for (auto it = m_started.begin(); it != m_started.end(); ++it)
        agents.insert(it.key());
    QStringList sorted(agents.begin(), agents.end());
    sorted.sort();
    QList<QVariantMap> cards;
    for (const QString &agent : sorted) {
        if (agent == m_config.target || agent == "master")
            continue;
        const QString pane = paneOf.value(agent);
        const QVariantMap started = m_started.value(agent);
        QString label = started.value("label").toString();
        if (label.isEmpty() && !pane.isEmpty())
            label = m_workspaces.label(m_workspaces.workspaceOfPane(pane));
        if (label.isEmpty())
            label = agent;
        QString topic = started.value("title").toString();
        if (topic.isEmpty())
            topic = m_workspaces.paneTitle(pane);
        const QString headline = started.isEmpty() ? tr("waiting for master's briefing")
                               : started.value("resumed").toBool() ? tr("resumed, waiting for master's briefing")
                                                                   : tr("started, waiting for master's briefing");
        cards << QVariantMap{{"agent", agent}, {"label", label}, {"topic", topic}, {"headline", headline},
                             {"state", "info"}, {"provisional", true}, {"pane_id", pane},
                             {"questions", QVariantList{}}, {"history", QVariantList{}},
                             {"actions", QVariantList{QVariantMap{{"id", "open"}, {"label", tr("Open in herdr")}}}}};
    }
    m_cards.setProvisional(cards);
}

QVariantList Backend::idleWorkspaces() const {
    QVariantList list;
    for (const auto &w : m_workspaces.idle()) {
        QStringList folders;
        for (const auto &p : w.panes)
            if (!folders.contains(p["cwd"].toString()))
                folders << p["cwd"].toString();
        list << QVariantMap{{"id", w.id}, {"label", w.label}, {"folders", folders},
                            {"paneCount", w.panes.size()}, {"busy", m_workspaces.busy(w.id)}};
    }
    return list;
}

QVariantMap Backend::workspaceSessions(const QString &workspaceId, int limit) {
    int total = 0;
    QVariantList items;
    const QString busy = m_workspaces.busy(workspaceId);
    for (const auto &s : m_workspaces.sessions(workspaceId, limit, &total))
        items << QVariantMap{{"sessionId", s.id}, {"title", s.title}, {"folder", s.folder},
                             {"modified", s.modified.toString(Qt::ISODate)},
                             {"error", m_workspaces.error(workspaceId, s.id)}, {"busy", busy == s.id}};
    return {{"total", total}, {"items", items}, {"home", m_workspaces.homeFolder(workspaceId)},
            {"newBusy", busy == "new"}, {"newError", m_workspaces.error(workspaceId, {})}, {"anyBusy", !busy.isEmpty()}};
}

bool Backend::startSession(const QString &workspaceId, const QString &sessionId) {
    QSet<QString> taken = m_cards.fileAgents();
    for (const auto &e : m_sessions.entries())
        taken.insert(e.agent);
    const QHash<QString, QString> live = m_herdr.agents();
    for (auto it = live.begin(); it != live.end(); ++it)
        taken.insert(it.key());
    for (auto it = m_started.begin(); it != m_started.end(); ++it)
        taken.insert(it.key());
    taken.insert(m_config.target);
    taken.insert("master");
    return m_workspaces.start(workspaceId, sessionId, taken);
}

QString Backend::homePath() const {
    return QDir::homePath();
}

void Backend::checkUnnamed() {
    if (!m_herdr.available())
        return;
    QSet<QString> unnamed = m_cards.fileAgents();
    for (const QString &agent : m_herdr.agents().keys())
        unnamed.remove(agent);
    // Only when a new one shows up, so a card of an agent that is really gone
    // doesn't run `agent list` again and again.
    const bool fresh = !(unnamed - m_unnamed).isEmpty();
    m_unnamed = unnamed;
    if (fresh)
        m_herdr.checkNames();
}

bool Backend::shiftHeld() const {
    // The modifiers of the last input event (the click itself), not a fresh
    // query to the platform, which can miss a Shift held while clicking.
    return QGuiApplication::keyboardModifiers() & Qt::ShiftModifier;
}

bool Backend::openLink(const QString &target, const QString &kind, bool folder) {
    const QString t = target.trimmed();
    if (t.isEmpty())
        return false;
    if (kind == "command") {
        QGuiApplication::clipboard()->setText(t);
        emit notice(tr("Copied: %1").arg(t.size() > 60 ? t.left(57) + "…" : t));
        return true;
    }
    QString what;
    if (kind == "url") {
        const QUrl url(t);
        if (url.scheme() != "http" && url.scheme() != "https") {
            emit notice(tr("Only http and https links open: %1").arg(t));
            return false;
        }
        what = url.toString();
    } else {
        QString path = Links::expand(t);
        if (!QFileInfo::exists(path)) {
            emit notice(tr("Not found: %1").arg(path));
            return false;
        }
        // Shift on a file: its "shift+.ext" program if there is one (edit
        // Markdown), else its folder.
        if (folder && !QFileInfo(path).isDir()) {
            if (!m_opener.commandFor(path, true).isEmpty()) {
                m_opener.open(path, true, true);
                return true;
            }
            path = QFileInfo(path).absolutePath();
        }
        what = path;
    }
    // Files by extension (openers.json), the rest with xdg-open; failures
    // come back as a notice.
    m_opener.open(what, kind != "url" && !QFileInfo(what).isDir());
    return true;
}

bool Backend::openHref(const QString &href) {
    QString target = Links::fromHref(href);
    if (target.isEmpty())
        target = href;
    const QString kind = Links::kindOf(target);
    return openLink(target, kind, kind == "file" && shiftHeld());
}

// Where the opener's per-click status files go: the runtime dir (tmpfs,
// emptied at logout), else the user's own cache folder. Never a guessable
// folder in the shared /tmp, which another user could prepare with links.
QString Backend::openStatusDir() {
    const QString runtime = qEnvironmentVariable("XDG_RUNTIME_DIR");
    if (!runtime.isEmpty() && QFileInfo(runtime).isDir())
        return runtime + "/herdr-master/open-status";
    QString cache = qEnvironmentVariable("XDG_CACHE_HOME");
    if (cache.isEmpty())
        cache = QDir::homePath() + "/.cache";
    return cache + "/herdr-master/open-status";
}

bool Backend::renameCard(const QString &agent, const QString &title) {
    if (isMasterAgent(agent)) {
        emit notice(tr("%1 isn't renamed from a card.").arg(agent));
        return false;
    }
    const QString label = Labels::clean(title);
    if (label.isEmpty()) {
        emit notice(tr("A title can't be empty. To go back to master's title, use Reset."));
        return false;
    }
    // Master's own title is no custom title: the card keeps following master.
    return applyTitle(agent, label == m_cards.defaultLabel(agent) ? QString() : label);
}

bool Backend::resetTitle(const QString &agent) {
    if (isMasterAgent(agent))
        return false;  // never renamed from a card, so nothing to reset
    return applyTitle(agent, QString());
}

bool Backend::applyTitle(const QString &agent, const QString &label) {
    if (agent.isEmpty() || m_cards.card(agent).isEmpty()) {
        emit notice(tr("%1 has no card any more, so its title wasn't changed.").arg(agent));
        return false;
    }
    const QString before = m_labels.get(agent).isEmpty() ? m_cards.defaultLabel(agent) : m_labels.get(agent);
    QString error;
    if (!m_labels.set(agent, label, &error)) {
        emit notice(tr("The title couldn't be saved: %1").arg(error));
        return false;
    }
    m_cards.setLabels(m_labels.all());
    ++m_labelsRevision;
    emit labelsChanged();
    const QString shown = label.isEmpty() ? m_cards.defaultLabel(agent) : label;
    if (shown == before)
        return true;

    // Master keeps its briefings in step.
    OutboxEntry entry;
    entry.card = agent;
    entry.message = Protocol::renamedMessage(agent, shown);
    if (m_outbox.enqueue(entry).isEmpty())
        emit notice(tr("Title saved, but master couldn't be told: the outbox can't be written."));

    // herdr's workspace gets the same name, when it is this agent's alone.
    QString pane;
    int agentsThere = 0;
    const QHash<QString, QString> names = m_herdr.paneNames();
    for (auto it = names.begin(); it != names.end(); ++it)
        if (it.value() == agent)
            pane = it.key();
    const QString workspace = pane.isEmpty() ? QString() : m_workspaces.workspaceOfPane(pane);
    for (auto it = names.begin(); it != names.end(); ++it)
        if (!workspace.isEmpty() && m_workspaces.workspaceOfPane(it.key()) == workspace)
            ++agentsThere;
    if (workspace.isEmpty() && !m_herdr.available()) {
        emit notice(tr("Title saved. herdr can't be reached, so %1's workspace wasn't renamed.").arg(agent));
        return true;
    }
    if (workspace.isEmpty()) {
        emit notice(tr("Title saved. %1 isn't running in herdr, so no workspace was renamed; it gets the title when resumed.")
                        .arg(agent));
        return true;
    }
    if (agentsThere > 1) {
        emit notice(tr("Title saved. herdr's workspace %1 also holds other agents, so it keeps its name.").arg(workspace));
        return true;
    }
    renameWorkspace(workspace, agent, shown);
    return true;
}

void Backend::renameWorkspace(const QString &workspace, const QString &agent, const QString &label) {
    if (m_renaming.contains(workspace)) {
        m_renaming[workspace] = label;
        return;
    }
    m_renaming.insert(workspace, QString());
    HerdrRun::run(this, m_config.program, {"workspace", "rename", workspace, label}, 10000,
                  [this, workspace, agent, label](bool ok, const QJsonObject &, const QString &error, const QByteArray &) {
        const QString next = m_renaming.take(workspace);
        if (!ok)
            emit notice(tr("Title saved, but herdr's workspace for %1 wasn't renamed: %2").arg(agent, error));
        else
            m_herdr.refresh();  // the idle panel shows herdr's workspace names
        if (!next.isEmpty() && next != label)
            renameWorkspace(workspace, agent, next);
    });
}

void Backend::copyText(const QString &text) {
    QGuiApplication::clipboard()->setText(text);
}

void Backend::startServer() {
    if (m_serverStarting || !serverDown())
        return;  // only when no server answers: never a second one
    m_serverStarting = true;
    m_serverDirect = false;
    emit herdrChanged();
    emit notice(tr("Starting herdr server…"));
    m_serverWait.start();
    // The user service first (it does nothing if a server already runs).
    auto *systemctl = new QProcess(this);
    auto *limit = new QTimer(systemctl);
    limit->setSingleShot(true);
    connect(limit, &QTimer::timeout, systemctl, &QProcess::kill);
    auto done = std::make_shared<bool>(false);
    auto finish = [this, systemctl, done](int code, bool ran) {
        if (*done)
            return;
        *done = true;
        systemctl->deleteLater();
        // Late: herdr is back, or the wait is over. Nothing more to start.
        if (!m_serverStarting || m_herdr.available())
            return m_herdr.connectNow();
        if (ran && code == 0)
            return m_herdr.connectNow();
        const QString why = !ran ? tr("systemctl not found")
                                 : QString::fromUtf8(systemctl->readAllStandardError()).trimmed().section('\n', 0, 0);
        // No unit (or no systemd): herdr itself, detached, its output logged.
        const QString herdr = QStandardPaths::findExecutable(m_config.program).isEmpty() && !QFileInfo(m_config.program).isExecutable()
                                  ? QString() : m_config.program;
        const QString log = m_config.stateDir + "/herdr-server.log";
        QProcess direct;
        direct.setProgram("setsid");
        direct.setArguments({herdr, "server"});
        direct.setStandardOutputFile(log, QIODevice::Append);
        direct.setStandardErrorFile(log, QIODevice::Append);
        if (herdr.isEmpty() || !direct.startDetached()) {
            m_serverStarting = false;
            m_serverWait.stop();
            emit herdrChanged();
            emit notice(tr("herdr server couldn't be started: %1, and %2 can't be run.")
                            .arg(why.isEmpty() ? tr("systemctl exit %1").arg(code) : why, m_config.program));
            return;
        }
        m_serverDirect = true;
        emit notice(tr("herdr-server.service didn't start (%1); started `herdr server` directly (log: %2).")
                        .arg(why.isEmpty() ? tr("exit %1").arg(code) : why, log));
        m_herdr.connectNow();
    };
    connect(systemctl, &QProcess::finished, this, [finish](int code, QProcess::ExitStatus status) {
        finish(status == QProcess::NormalExit ? code : -1, true);
    });
    connect(systemctl, &QProcess::errorOccurred, this, [finish](QProcess::ProcessError e) {
        if (e == QProcess::FailedToStart)
            finish(127, false);
    });
    limit->start(10000);
    systemctl->start(m_config.systemctl, {"--user", "start", "herdr-server.service"});
}
