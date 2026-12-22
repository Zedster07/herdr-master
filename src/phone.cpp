#include "phone.h"

#include "backend.h"

#include <QDateTime>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QProcess>

Phone::Phone(Backend *backend, const Config &config, QObject *parent)
    : QObject(parent), m_backend(backend), m_config(config), m_auth(config.stateDir + "/phone-devices.json"),
      m_ts(config.tailscale), m_server([this](const PhoneRequest &r) {
          const QString code = m_auth.code();
          const PhoneResponse response = m_api.handle(r);
          // Wrong tries used the code up: the dialog mustn't keep showing it.
          if (!code.isEmpty() && m_auth.code().isEmpty() && !m_pairUrl.isEmpty()) {
              cancelPair();
              m_pairError = tr("That code was tried wrong too often and no longer works. Pair again.");
              emit pairingChanged();
          }
          return response;
      }) {
    m_ts.setPorts(m_config.port, m_config.httpsPort);
    connect(&m_ts, &TailscaleCheck::changed, this, &Phone::updateGate);
    m_pairExpiry.setSingleShot(true);
    connect(&m_pairExpiry, &QTimer::timeout, this, &Phone::cancelPair);
    if (!m_auth.load())
        QTimer::singleShot(0, this, [this] { emit notice(tr("Phone access: %1").arg(m_auth.error())); });
    // What an Approve / Deny from the phone came to, for the phone to show.
    connect(m_backend->screens(), &AgentScreens::answerResult, this,
            [this](const QString &agent, const QString &fingerprint, const QString &text) {
        m_promptResults.insert(agent, QJsonObject{{"at", QDateTime::currentMSecsSinceEpoch()}, {"text", text},
                                                  {"fingerprint", fingerprint}});
    });
}

Phone::~Phone() { m_server.close(); }

void Phone::load(const QJsonObject &o) {
    m_enabled = o["enabled"].toBool(false);
    m_freeText = o["freeText"].toBool(false);
    m_showReply = o["showReply"].toBool(true);
    m_approve = o["approve"].toBool(false);
    m_decide = o["decide"].toBool(false);
    m_logins.clear();
    for (const auto &v : o["allowedLogins"].toArray())
        if (!v.toString().trimmed().isEmpty())
            m_logins << v.toString().trimmed().toLower();
}

QJsonObject Phone::toJson() const {
    QJsonObject o{{"enabled", m_enabled}, {"freeText", m_freeText}, {"showReply", m_showReply}, {"approve", m_approve}, {"decide", m_decide}};
    if (!m_logins.isEmpty())
        o["allowedLogins"] = QJsonArray::fromStringList(m_logins);
    return o;
}

void Phone::start() {
    if (m_enabled && available())
        setEnabled(true);  // not listening yet, so this starts it
}

void Phone::checkNow() {
    if (m_enabled && !listening() && available()) {
        setEnabled(true);  // retries the listen, then checks
        return;
    }
    m_ts.check();
}

void Phone::saveSettings() {
    if (m_save)
        m_save();
}

void Phone::setEnabled(bool on) {
    if (on == m_enabled && (on == listening()))
        return;
    m_serverError.clear();
    if (on) {
        QString why;
        if (!m_server.listen(m_config.port, &why)) {
            m_serverError = why;
            m_enabled = true;  // kept: it tries again on the next start
            m_ts.stop();
            updateGate();
            emit notice(tr("Phone access couldn't start: %1").arg(why));
            saveSettings();
            emit changed();
            return;
        }
        m_enabled = true;
        m_ts.start(20000);  // Funnel or a logout is seen within 20 s
    } else {
        m_enabled = false;
        m_server.close();
        m_ts.stop();
        cancelPair();
    }
    updateGate();
    saveSettings();
    emit changed();
}

void Phone::setFreeText(bool on) {
    if (on == m_freeText)
        return;
    m_freeText = on;
    updateGate();
    saveSettings();
    emit changed();
}

void Phone::setShowReply(bool on) {
    if (on == m_showReply)
        return;
    m_showReply = on;
    updateGate();
    saveSettings();
    emit changed();
}

void Phone::setApprove(bool on) {
    if (on == m_approve)
        return;
    m_approve = on;
    updateGate();
    saveSettings();
    emit changed();
}

void Phone::setDecide(bool on) {
    if (on == m_decide)
        return;
    m_decide = on;
    updateGate();
    saveSettings();
    emit changed();
}

QStringList Phone::logins() const {
    if (!m_logins.isEmpty())
        return m_logins;
    const QString own = m_ts.result().login.trimmed().toLower();
    return own.isEmpty() ? QStringList() : QStringList{own};
}

void Phone::updateGate() {
    const bool was = m_api.open();
    PhoneScope scope;
    scope.freeText = m_freeText;
    scope.reply = m_showReply;
    scope.approve = m_approve;
    scope.decide = m_decide;
    scope.logins = logins();
    m_api.setScope(scope);
    m_api.setGate(m_enabled && listening() && m_ts.result().ok() && !scope.logins.isEmpty(), m_ts.result().host,
                  m_config.httpsPort, m_config.port);
    if (was && !m_api.open() && m_enabled && m_ts.result().funnel)
        emit notice(tr("Phone access stopped answering: Funnel is on for its port."));
    if (!m_api.open() && !m_auth.code().isEmpty()) {
        cancelPair();
        m_pairError = tr("Pairing stopped: %1").arg(status());
        emit pairingChanged();
    }
    emit changed();
}

QString Phone::status() const {
    if (!available())
        return tr("Needs qt6-httpserver: run sudo pacman -S qt6-httpserver, then rebuild the app.");
    if (!m_enabled)
        return tr("Off.");
    if (!m_serverError.isEmpty())
        return tr("Couldn't start: %1").arg(m_serverError);
    if (const QString p = m_ts.problem(); !p.isEmpty())
        return p;
    if (logins().isEmpty())
        return tr("No Tailscale login is allowed (this machine's login is unknown).");
    return tr("Reachable at %1 for %2.").arg(url(), logins().join(", "));
}

// --- pairing -------------------------------------------------------------

void Phone::pair() {
    m_pairError.clear();
    m_pairQr.clear();
    if (m_auth.broken()) {
        m_pairError = m_auth.error();
        emit pairingChanged();
        return;
    }
    if (!reachable() || url().isEmpty()) {
        m_pairError = tr("Phone access isn't reachable yet: %1").arg(status());
        emit pairingChanged();
        return;
    }
    const QString code = m_auth.newCode();
    // In the fragment, so it's never sent to a server or in a Referer.
    m_pairUrl = url() + "/#pair=" + code;
    m_pairExpiry.start(int(PhoneAuth::kCodeLifeMs));
    makeQr(m_pairUrl);
    emit pairingChanged();
}

void Phone::makeQr(const QString &text) {
    auto *p = new QProcess(this);
    const QString expected = m_auth.code();
    connect(p, &QProcess::finished, this, [this, p, expected](int code, QProcess::ExitStatus status) {
        p->deleteLater();
        if (m_auth.code() != expected || expected.isEmpty())
            return;  // cancelled or replaced meanwhile
        const QByteArray png = p->readAllStandardOutput();
        if (status != QProcess::NormalExit || code != 0 || !png.startsWith("\x89PNG")) {
            m_pairError = tr("The QR code couldn't be drawn (%1). Open the address below on the phone instead.")
                              .arg(QString::fromUtf8(p->readAllStandardError()).trimmed());
        } else {
            m_pairQr = "data:image/png;base64," + QString::fromLatin1(png.toBase64());
        }
        emit pairingChanged();
    });
    connect(p, &QProcess::errorOccurred, this, [this, p, expected](QProcess::ProcessError e) {
        if (e != QProcess::FailedToStart)
            return;
        p->deleteLater();
        if (m_auth.code() != expected)
            return;
        m_pairError = tr("The QR code needs qrencode (%1). Open the address below on the phone instead.")
                          .arg(p->errorString());
        emit pairingChanged();
    });
    auto *limit = new QTimer(p);
    limit->setSingleShot(true);
    connect(limit, &QTimer::timeout, p, &QProcess::kill);
    limit->start(5000);
    // The code goes in on stdin, not the command line (which others can read).
    p->start(m_config.qrencode, {"-t", "PNG", "-s", "8", "-m", "2", "-o", "-"});
    p->write(text.toUtf8());
    p->closeWriteChannel();
}

void Phone::cancelPair() {
    const bool had = !m_auth.code().isEmpty() || !m_pairQr.isEmpty() || !m_pairUrl.isEmpty();
    m_auth.cancelCode();
    m_pairExpiry.stop();
    m_pairQr.clear();
    m_pairUrl.clear();
    m_pairError.clear();
    if (had)
        emit pairingChanged();
}

bool Phone::revoke(const QString &id) {
    QString name;
    for (const auto &d : m_auth.devices())
        if (d.toMap().value("id").toString() == id)
            name = d.toMap().value("name").toString();
    if (!m_auth.revoke(id)) {
        emit notice(tr("Couldn't revoke that phone: %1").arg(m_auth.error().isEmpty() ? tr("not found") : m_auth.error()));
        return false;
    }
    log({{"what", "revoked"}, {"device", name}});
    emit notice(tr("Revoked %1: it can't reach the dashboard any more.").arg(name));
    emit changed();
    return true;
}

bool Phone::forgetAll() {
    cancelPair();
    if (!m_auth.forgetAll()) {
        emit notice(tr("Couldn't forget the phones: %1").arg(m_auth.error()));
        return false;
    }
    log({{"what", "forgot all"}});
    emit notice(tr("Every paired phone is forgotten."));
    emit changed();
    emit pairingChanged();
    return true;
}

void Phone::phonePaired(const QString &device) {
    cancelPair();
    log({{"what", "paired"}, {"device", device}});
    emit notice(tr("Paired: %1").arg(device));
    emit changed();
}

void Phone::phoneUnpaired(const QString &device) {
    log({{"what", "unpaired"}, {"device", device}});
    emit notice(tr("%1 unpaired itself.").arg(device));
    emit changed();
}

// --- what the phone sees and does ----------------------------------------

void Phone::log(const QJsonObject &entry) {
    // Who changed what from a phone; never the text of an answer.
    QJsonObject e = entry;
    e["at"] = QDateTime::currentDateTime().toString(Qt::ISODate);
    QFile f(m_config.stateDir + "/phone.log");
    const bool fresh = !f.exists();
    if (fresh && f.open(QIODevice::Append))
        f.close();
    if (fresh)
        f.setPermissions(QFileDevice::ReadOwner | QFileDevice::WriteOwner);
    if (!f.open(QIODevice::Append) || f.write(QJsonDocument(e).toJson(QJsonDocument::Compact) + "\n") < 0)
        emit notice(tr("phone.log couldn't be written: %1").arg(f.errorString()));
}

// Decisions recorded in their file that master couldn't be told of (the
// outbox refused them): the phone says so, as the desktop does, so nobody
// thinks master knows (v0.19).
static QJsonArray unsentList(const QHash<QString, QString> &unsent) {
    QJsonArray out;
    QStringList ids = unsent.keys();
    ids.sort();
    for (const QString &id : ids)
        out.append(QJsonObject{{"id", id}, {"error", unsent.value(id).left(300)}});
    return out;
}

QJsonObject Phone::phoneState(bool withReply, bool withPrompts) {
    CardModel *cards = m_backend->cards();
    QJsonArray list;
    for (int row = 0; row < cards->rowCount(); ++row) {
        const QModelIndex i = cards->index(row);
        const QString agent = cards->data(i, CardModel::AgentRole).toString();
        const QString status = cards->data(i, CardModel::LiveStatusRole).toString();
        const QVariantMap card = cards->card(agent);
        QJsonArray questions;
        for (const auto &q : cards->data(i, CardModel::QuestionsRole).toList()) {
            const QVariantMap qm = q.toMap();
            QJsonArray options;
            for (const auto &o : qm.value("options").toList()) {
                const QVariantMap om = o.toMap();
                options.append(QJsonObject{{"id", om.value("id").toString()}, {"label", om.value("label").toString()},
                                           {"recommended", om.value("recommended").toBool()}});
            }
            const QString id = qm.value("id").toString();
            questions.append(QJsonObject{
                {"id", id}, {"text", qm.value("text").toString()}, {"kind", qm.value("kind").toString().isEmpty() ? QStringLiteral("single") : qm.value("kind").toString()},
                {"allowText", qm.value("allow_text").toBool()}, {"options", options},
                {"state", m_backend->questionState(agent, id)}, {"summary", m_backend->answerSummary(agent, id)}});
        }
        QJsonObject c{{"agent", agent},
                      {"title", cards->data(i, CardModel::LabelRole).toString().isEmpty()
                                    ? agent : cards->data(i, CardModel::LabelRole).toString()},
                      {"state", cards->data(i, CardModel::StateRole).toString()},
                      {"status", status},
                      {"gone", cards->data(i, CardModel::GoneRole).toBool()},
                      {"topic", cards->data(i, CardModel::TopicRole).toString()},
                      {"headline", card.value("headline").toString()},
                      {"briefing", card.value("briefing").toString()},
                      {"updatedAt", card.value("updated_at").toString()},
                      {"questions", questions}};
        // The agent's role in the team (v0.13), when team.json names it.
        const QVariantMap role = cards->data(i, CardModel::TeamRoleRole).toMap();
        if (!role.isEmpty())
            c["role"] = QJsonObject::fromVariantMap(role);
        if (withPrompts && status == "blocked" && agent != "master" && agent != m_backend->target()) {
            const QVariantMap p = m_backend->screens()->prompt(agent);
            QJsonObject prompt = QJsonObject::fromVariantMap(p);
            // Said only under the prompt it was about (or while none is read).
            const QJsonObject result = m_promptResults.value(agent);
            if (!result.isEmpty() && QDateTime::currentMSecsSinceEpoch() - result["at"].toInteger() < 60000
                && (p.value("found").toBool() != true || p.value("fingerprint").toString() == result["fingerprint"].toString()))
                prompt["result"] = result["text"];
            c["prompt"] = prompt;
        } else if (status == "blocked" && agent != "master" && agent != m_backend->target()) {
            c["prompt"] = QJsonObject{{"hidden", true}};
        }
        list.append(c);
    }
    QJsonObject state{{"cards", list},
                      {"needsYou", cards->needsYouCount()},
                      {"pending", m_backend->pendingCount()},
                      {"herdr", m_backend->herdrAvailable()},
                      {"master", m_backend->ownMasterStatus()},
                      {"target", m_backend->target()},
                      {"now", QDateTime::currentDateTime().toString(Qt::ISODate)}};
    // The team (v0.13): the org chart, without the role files' paths
    // (they open on the computer, not the phone).
    if (m_backend->team()->available()) {
        QJsonArray depts;
        for (const auto &d : m_backend->team()->departments()) {
            const QVariantMap dm = d.toMap();
            QJsonArray roles;
            for (const auto &r : dm.value("roles").toList()) {
                const QVariantMap rm = r.toMap();
                roles.append(QJsonObject{{"emoji", rm.value("emoji").toString()}, {"title", rm.value("title").toString()},
                                         {"agent", rm.value("agent").toString()}, {"status", rm.value("status").toString()}});
            }
            depts.append(QJsonObject{{"dept", dm.value("dept").toString()}, {"roles", roles}});
        }
        state["team"] = depts;
    }
    // Tech (v0.16): the requests waiting for a decision, read-only (they're
    // decided on the desktop). Evidence: web links only; paths open on the
    // computer.
    auto webLinks = [](const QVariantList &evidence) {
        QJsonArray out;
        for (const auto &e : evidence) {
            const QVariantMap em = e.toMap();
            if (em.value("kind") == "url" || em.value("url").toBool())
                out.append(em.value("target").toString());
        }
        return out;
    };
    // Files the desktop couldn't read: said on the phone too, so a broken
    // store doesn't pass for an empty one.
    auto problems = [](const QStringList &list) {
        QJsonArray out;
        for (const QString &p : list.mid(0, 10))
            out.append(p.left(300));
        if (list.size() > 10)
            out.append(QObject::tr("…and %n more (see the desktop)", "", int(list.size() - 10)));
        return out;
    };
    if (m_backend->tech()->available()) {
        QJsonArray tech;
        for (const auto &g : m_backend->tech()->groups("proposed")) {
            const QVariantMap gm = g.toMap();
            for (const auto &r : gm.value("requests").toList()) {
                const QVariantMap rm = r.toMap();
                // Other agents backing it: emoji from the team, note, web links.
                QJsonArray supporters;
                for (const auto &s : rm.value("supporters").toList()) {
                    const QVariantMap sm = s.toMap();
                    const QString who = sm.value("agent").toString();
                    const QJsonArray web = webLinks(sm.value("evidence").toList());
                    supporters.append(QJsonObject{{"agent", who}, {"emoji", m_backend->team()->roleOf(who).value("emoji").toString()},
                                                  {"at", sm.value("at").toString()}, {"note", sm.value("note").toString()},
                                                  {"links", web}, {"moreEvidence", int(sm.value("evidence").toList().size() - web.size())}});
                }
                tech.append(QJsonObject{{"supporters", supporters}, {"distinctNote", rm.value("distinctNote").toString()},{"id", rm.value("id").toString()}, {"agent", gm.value("agent").toString()},
                                        {"emoji", gm.value("emoji").toString()}, {"title", rm.value("title").toString()},
                                        {"kind", rm.value("kind").toString()}, {"technology", rm.value("technology").toString()},
                                        {"current", rm.value("current").toString()}, {"effort", rm.value("effort").toString()},
                                        {"status", rm.value("status").toString()}, {"why", rm.value("why").toString()},
                                        {"benefit", rm.value("benefit").toString()}, {"maturity", rm.value("maturity").toString()},
                                        {"risk", rm.value("risk").toString()}, {"userNote", rm.value("userNote").toString()},
                                        // Being decided on the desktop, or its decision failed.
                                        {"phase", rm.value("phase").toString()}, {"error", rm.value("error").toString()},
                                        {"version", rm.value("version").toString()},
                                        {"links", webLinks(rm.value("evidence").toList())},
                                        {"moreEvidence", int(rm.value("evidence").toList().size() - webLinks(rm.value("evidence").toList()).size())}});
            }
        }
        state["tech"] = tech;
        // Why the phone can't decide, when the script is missing (v0.19).
        state["techCantDecide"] = m_backend->tech()->canDecide() ? QString() : m_backend->tech()->whyNoDecisions();
        state["techUnsent"] = unsentList(m_backend->unsentDecisions("tech"));
        state["techProblems"] = problems(m_backend->tech()->problems());
    }
    // Scout (v0.16): opportunities to triage and applied ones, soonest
    // deadline first; triaged from the phone only with the v0.19 opt-in.
    if (m_backend->scout()->available()) {
        QJsonArray scout;
        // Closed deadlines last, so the cap leaves out those first.
        QVariantList open, closed;
        for (const auto &o : m_backend->scout()->list("all", QString())) {
            const QString status = o.toMap().value("status").toString();
            if (status != "new" && status != "interested" && status != "applied")
                continue;
            const QVariant left = o.toMap().value("daysLeft");
            (!left.isNull() && left.toInt() < 0 ? closed : open) << o;
        }
        const int total = int(open.size() + closed.size());
        for (const auto &o : open + closed) {
            const QVariantMap om = o.toMap();
            if (scout.size() >= 100)
                break;
            QJsonObject j;
            for (const char *k : {"id", "title", "kind", "org", "url", "source", "summary", "why", "deadline", "start", "end",
                                  "badDates", "location", "cost", "eligibility", "offer", "ask", "status", "userNote"})
                j[k] = om.value(k).toString();
            j["fit"] = om.value("fit").toInt();
            j["verified"] = om.value("verified").toBool();
            j["daysLeft"] = om.value("daysLeft").isNull() ? QJsonValue() : QJsonValue(om.value("daysLeft").toInt());
            j["countries"] = QJsonArray::fromStringList(om.value("countries").toStringList());
            j["flags"] = QJsonArray::fromStringList(om.value("flags").toStringList());
            j["links"] = webLinks(om.value("evidence").toList());
            j["moreEvidence"] = int(om.value("evidence").toList().size() - j["links"].toArray().size());
            j["phase"] = om.value("phase").toString();
            j["error"] = om.value("error").toString();
            j["version"] = om.value("version").toString();
            scout.append(j);
        }
        state["scout"] = scout;
        state["scoutCantDecide"] = m_backend->scout()->canDecide() ? QString() : m_backend->scout()->whyNoDecisions();
        state["scoutUnsent"] = unsentList(m_backend->unsentDecisions("scout"));
        state["scoutTotal"] = total;
        // The Country filter: every country in what the phone lists (before the cap).
        state["scoutCountries"] = QJsonArray::fromVariantList(Scout::countryCounts(open + closed));
        state["scoutProblems"] = problems(m_backend->scout()->problems());
        state["scoutNew"] = m_backend->scout()->newCount();
    }
    // Decisions (v0.18): the inbox, in the desktop's order. Card questions
    // are answered from their card in this same state (the existing
    // /api/submit); Tech and Scout are decided in their tabs (v0.19 opt-in). Snoozes are shown, not set.
    {
        Decisions *d = m_backend->decisions();
        QJsonArray items;
        for (const auto &v : d->items()) {
            const QVariantMap m = v.toMap();
            QJsonObject j{{"key", m.value("key").toString()},
                          {"kind", m.value("kind").toString()},
                          {"agent", m.value("agent").toString()},
                          {"label", m.value("label").toString()},
                          {"emoji", m.value("emoji").toString()},
                          {"text", m.value("text").toString().left(2000)},
                          {"askedAt", m.value("askedAt").toString()},
                          {"priority", m.value("priority").toString()},
                          {"blocks", m.value("blocks").toString()},
                          {"idleAgents", QJsonArray::fromStringList(m.value("idleAgents").toStringList())},
                          {"recommended", m.value("recommended").toString()},
                          {"top", m.value("top").toBool()},
                          {"more", m.value("more").toInt()}};
            if (m.value("kind") == "group") {
                // Its questions, each answered from its card as any other.
                j["card"] = m.value("card").toString();
                QJsonArray ids;
                for (const auto &q : m.value("questions").toList())
                    ids.append(q.toMap().value("questionId").toString());
                j["questionIds"] = ids;
            } else if (m.value("kind") == "question") {
                j["card"] = m.value("card").toString();
                j["questionId"] = m.value("questionId").toString();
            } else {
                j["id"] = m.value("id").toString();
            }
            if (m.value("kind") == "scout") {
                j["deadline"] = m.value("deadline").toString();
                j["daysLeft"] = m.value("daysLeft").toInt();
            }
            const QVariantMap sn = m.value("snoozed").toMap();
            if (!sn.isEmpty())
                j["snoozed"] = QJsonObject{{"mode", sn.value("mode").toString()}, {"until", sn.value("until").toString()}};
            items.append(j);
        }
        state["decisions"] = items;
        state["decisionBlockers"] = d->blockerCount();
        state["decisionsTop"] = d->count();
        state["decisionsLater"] = d->laterCount();
        // The reminder script's last notice: the page turns a new one into
        // a browser notification (nothing goes through a push service).
        const QVariantMap notice = d->reminderState().value("lastNotice").toMap();
        if (!notice.value("id").toString().isEmpty())
            state["reminder"] = QJsonObject{{"id", notice.value("id").toString()}, {"at", notice.value("at").toString()},
                                            {"title", notice.value("title").toString()},
                                            {"body", notice.value("body").toString()}};
    }
    // Links (v0.18): what the phone can open over the tailnet, read-only.
    // A phone looking keeps the checks fresh (once a minute) for a while.
    {
        ActiveLinks *a = m_backend->activeLinks();
        a->touch();
        QJsonArray services;
        for (const auto &v : a->services()) {
            const QVariantMap m = v.toMap();
            QJsonObject j{{"name", m.value("name").toString()}, {"project", m.value("project").toString()},
                          {"port", m.value("port").toInt()}, {"scope", m.value("scope").toString()},
                          {"up", m.value("up").toString()}, {"tcpOnly", m.value("tcpOnly").toBool()},
                          {"http", m.value("http").isNull() ? QJsonValue() : QJsonValue(m.value("http").toBool())}};
            if (m.contains("tailnetUrl")) {
                j["tailnetUrl"] = m.value("tailnetUrl").toString();
                j["tailnetUp"] = m.value("tailnetUp").toString();
            }
            if (m.contains("servedUrl")) {
                j["servedUrl"] = m.value("servedUrl").toString();
                j["servedUp"] = m.value("servedUp").toString();
            }
            services.append(j);
        }
        QJsonArray peers;
        const QVariantMap t = a->tailnet();
        const QVariantMap self = t.value("self").toMap();
        if (t.value("ok").toBool())
            peers.append(QJsonObject{{"name", self.value("name").toString()}, {"dns", self.value("dns").toString()},
                                     {"online", self.value("online").toBool()}, {"os", self.value("os").toString()},
                                     {"self", true}});
        for (const auto &p : t.value("peers").toList()) {
            const QVariantMap pm = p.toMap();
            peers.append(QJsonObject{{"name", pm.value("name").toString()}, {"dns", pm.value("dns").toString()},
                                     {"online", pm.value("online").toBool()}, {"os", pm.value("os").toString()},
                                     {"lastSeen", pm.value("lastSeen").toString()}});
        }
        QJsonArray saved;
        for (const auto &v : a->links()) {
            const QVariantMap m = v.toMap();
            saved.append(QJsonObject{{"label", m.value("label").toString()}, {"url", m.value("url").toString()},
                                     {"group", m.value("group").toString()}, {"note", m.value("note").toString()},
                                     {"up", m.value("up").toString()}});
        }
        QStringList linkProblems = a->problems();
        if (!t.value("ok").toBool() || !t.value("error").toString().isEmpty())
            linkProblems.prepend(t.value("error").toString().isEmpty() ? tr("Tailscale status can't be read.") : t.value("error").toString());
        state["links"] = QJsonObject{{"services", services}, {"peers", peers}, {"saved", saved},
                                     {"checkedAt", a->checkedAt()}, {"problems", problems(linkProblems)}};
    }
    if (withReply) {
        MasterReply *r = m_backend->reply();
        state["reply"] = QJsonObject{{"text", r->text()}, {"time", r->time()}, {"problem", r->problem()}};
    }
    return state;
}

QString Phone::phoneSubmit(const QString &device, const QString &card, const QList<PhoneAnswer> &answers) {
    const QString why = m_backend->submitFromPhone(device, card, answers);
    if (why.isEmpty()) {
        QJsonArray list;
        for (const PhoneAnswer &a : answers)
            list.append(QJsonObject{{"question", a.question}, {"options", QJsonArray::fromStringList(a.options)},
                                    {"note", !a.text.trimmed().isEmpty()}});
        log({{"what", "submit"}, {"device", device}, {"card", card}, {"answers", list}});
    } else {
        QJsonArray questions;
        for (const PhoneAnswer &a : answers)
            questions.append(a.question);
        log({{"what", "submit refused"}, {"device", device}, {"card", card}, {"questions", questions}, {"why", why}});
    }
    return why;
}

QString Phone::phoneMessage(const QString &device, const QString &text) {
    const QString why = m_backend->messageFromPhone(device, text);
    if (why.isEmpty())
        log({{"what", "message"}, {"device", device}});
    return why;
}

QString Phone::phonePrompt(const QString &device, const QString &agent, const QString &fingerprint, bool yes) {
    if (agent == "master" || agent == m_backend->target())
        return tr("Master's prompts aren't answered from the phone.");
    AgentScreens *screens = m_backend->screens();
    const QVariantMap p = screens->prompt(agent);
    // The phone must have seen this very prompt; AgentScreens then reads the
    // screen once more before pressing anything.
    if (p.value("found").toBool() != true || fingerprint.isEmpty() || p.value("fingerprint").toString() != fingerprint)
        return tr("That prompt changed or is gone. Look again.");
    if (p.value("busy").toBool())
        return tr("An answer to that prompt is already being checked.");
    m_promptResults.remove(agent);
    if (yes)
        screens->approve(agent, fingerprint);
    else
        screens->deny(agent, fingerprint);
    log({{"what", yes ? "approve" : "deny"}, {"device", device}, {"card", agent},
         {"prompt", p.value("title").toString()}});
    emit notice(tr("%1 from %2 for %3: checking the prompt again first…")
                    .arg(yes ? tr("Approve") : tr("Deny"), device, agent));
    return {};
}

QString Phone::phoneDecide(const QString &device, const QString &kind, const QString &id, const QString &decision,
                           const QString &note, const QString &version) {
    // The desktop's own path: the script records it, then Backend sends
    // master the same [dashboard] line as a click on the desktop.
    QString why;
    QString label;
    if (kind == "tech") {
        label = decision == "approve" ? tr("Approve") : tr("Decline");
        if (!m_backend->tech()->decide(id, decision, note, version, &why))
            return why;
    } else {
        // As the desktop: not Interested once its deadline has passed
        // (the next scan would mark it expired again).
        for (const QVariant &v : m_backend->scout()->list("all", QString())) {
            const QVariantMap o = v.toMap();
            if (o.value("id") != id)
                continue;
            const QVariant left = o.value("daysLeft");
            if (decision == "interested"
                && (o.value("status") == "expired" || (!o.value("deadline").toString().isEmpty() && !left.isNull() && left.toInt() < 0)))
                return tr("%1's deadline has passed: the next scan would mark it expired again.").arg(id);
        }
        label = decision == "interested" ? tr("Interested") : decision == "applied" ? tr("Applied") : tr("Dismiss");
        if (!m_backend->scout()->decide(id, decision, note, version, &why))
            return why;
    }
    log({{"what", kind + " " + decision}, {"device", device}, {"card", id}, {"note", !note.trimmed().isEmpty()}});
    emit notice(tr("%1 on %2 from %3: recording it, then telling master…").arg(label, id, device));
    // A note typed at the desk for it goes once it's decided; it wasn't
    // what was sent, so that is said rather than lost quietly.
    const QString desk = m_backend->draft(kind + "#" + id).trimmed();
    if (!desk.isEmpty() && desk != note.trimmed())
        emit notice(tr("Your note at the desk for %1 wasn't sent: %2 decided it from the phone. It said: %3")
                        .arg(id, device, desk.left(300)));
    return {};
}
