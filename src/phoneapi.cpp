#include "phoneapi.h"

#include <QDateTime>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QRandomGenerator>
#include <QRegularExpression>
#include <QSet>

PhoneApi::PhoneApi(PhoneAuth *auth, PhoneHost *host) : m_auth(auth), m_host(host) {}

qint64 PhoneApi::now() const {
    return m_now ? m_now() : QDateTime::currentMSecsSinceEpoch();
}

void PhoneApi::setGate(bool open, const QString &host, int httpsPort, int localPort) {
    m_open = open && !host.isEmpty();
    m_host_ = host.toLower();
    m_httpsPort = httpsPort;
    m_localPort = localPort;
}

PhoneResponse PhoneApi::json(int status, const QJsonObject &body) const {
    PhoneResponse r;
    r.status = status;
    r.body = QJsonDocument(body).toJson(QJsonDocument::Compact);
    return r;
}

PhoneResponse PhoneApi::error(int status, const QString &message) const {
    return json(status, QJsonObject{{"error", message}});
}

QByteArray PhoneApi::staticFile(const QString &path, QByteArray *type) {
    static const QHash<QString, QPair<QString, QByteArray>> files{
        {"/", {":/phone/index.html", "text/html; charset=utf-8"}},
        {"/index.html", {":/phone/index.html", "text/html; charset=utf-8"}},
        {"/app.js", {":/phone/app.js", "text/javascript; charset=utf-8"}},
        {"/app.css", {":/phone/app.css", "text/css; charset=utf-8"}},
        {"/sw.js", {":/phone/sw.js", "text/javascript; charset=utf-8"}},
    };
    const auto it = files.constFind(path);
    if (it == files.constEnd())
        return {};
    *type = it->second;
    QFile f(it->first);
    if (!f.open(QIODevice::ReadOnly))
        return {};
    return f.readAll();
}

bool PhoneApi::limited(const QString &key, int perMinute) {
    const qint64 t = now();
    QList<qint64> &hits = m_hits[key];
    while (!hits.isEmpty() && t - hits.first() >= 60000)
        hits.removeFirst();
    if (hits.size() >= perMinute)
        return true;
    hits << t;
    return false;
}

QString PhoneApi::checkPost(const PhoneRequest &r) const {
    // Another site open in the phone's browser can't send these: the
    // Origin is the browser's, and a custom header needs CORS, which this
    // server never grants.
    const QString origin = QString::fromLatin1(r.headers.value("origin")).toLower();
    const QString expected = "https://" + m_host_ + (m_httpsPort == 443 ? QString() : ":" + QString::number(m_httpsPort));
    if (origin != expected)
        return QObject::tr("refused: the request didn't come from this page");
    if (r.headers.value("x-herdr-master") != "1")
        return QObject::tr("refused: the request didn't come from this page");
    if (!r.headers.value("content-type").startsWith("application/json"))
        return QObject::tr("refused: not JSON");
    return {};
}

PhoneAuth::Device *PhoneApi::device(const PhoneRequest &r) {
    const QByteArray cookies = r.headers.value("cookie");
    for (const QByteArray &part : cookies.split(';')) {
        const QByteArray c = part.trimmed();
        if (c.startsWith(kCookie + "="))
            return m_auth->find(c.mid(kCookie.size() + 1), now());
    }
    return nullptr;
}

PhoneResponse PhoneApi::handle(const PhoneRequest &r) {
    PhoneResponse response = [&]() -> PhoneResponse {
        // Closed (off, Tailscale logged out, not served, or Funnel on): no
        // one gets anything, not even the page.
        if (!m_open)
            return error(503, QObject::tr("Phone access is off on the desktop, or Tailscale isn't safe for it right now."));
        if (!r.fromLoopback)
            return error(403, QObject::tr("refused"));
        if (r.repeatedHeader)
            return error(400, QObject::tr("bad request"));
        // Only what tailscale serve forwards: its Host, or the local port.
        // Another name pointed at 127.0.0.1 (DNS rebinding) is refused.
        const QString host = QString::fromLatin1(r.headers.value("host")).toLower();
        const QString local = QString::number(m_localPort);
        if (host != m_host_ + ":" + QString::number(m_httpsPort) && host != m_host_
            && host != "127.0.0.1:" + local && host != "localhost:" + local)
            return error(403, QObject::tr("refused: unknown host"));
        // Who: a tailnet user on the allowlist. Tagged and shared-in
        // devices get no login header from Tailscale at all.
        const QString login = QString::fromUtf8(r.headers.value("tailscale-user-login")).trimmed().toLower();
        if (login.isEmpty() || !m_scope.logins.contains(login))
            return error(403, QObject::tr("refused: this Tailscale login isn't allowed"));
        if (r.body.size() > kMaxBody)
            return error(413, QObject::tr("too large"));

        if (r.method == "GET") {
            QByteArray type;
            const QByteArray file = staticFile(r.path, &type);
            if (file.isEmpty() && !type.isEmpty())
                return error(500, QObject::tr("the page is missing from this build"));
            if (!file.isEmpty()) {
                if (limited("static", 120))
                    return error(429, QObject::tr("too many requests; wait a minute"));
                PhoneResponse p;
                p.type = type;
                p.body = file;
                return p;
            }
        }

        if (r.method == "POST" && r.path == "/api/pair") {
            if (const QString why = checkPost(r); !why.isEmpty())
                return error(403, why);
            if (limited("pair", 10))
                return error(429, QObject::tr("too many tries; wait a minute"));
            const QJsonObject o = QJsonDocument::fromJson(r.body).object();
            QString why;
            const QString name = o["name"].toString().simplified().left(40);
            const QString token = m_auth->pair(o["code"].toString(), name, &why, now());
            if (token.isEmpty())
                return error(403, why);
            m_host->phonePaired(name.isEmpty() ? QObject::tr("Phone") : name);
            PhoneResponse p = json(200, QJsonObject{{"ok", true}});
            p.headers << qMakePair(QByteArray("Set-Cookie"),
                                   kCookie + "=" + token.toLatin1() + "; Path=/; Max-Age="
                                       + QByteArray::number(PhoneAuth::kTokenLifeMs / 1000)
                                       + "; Secure; HttpOnly; SameSite=Strict");
            return p;
        }

        // Everything below needs a paired device.
        const bool known = (r.method == "GET" && r.path == "/api/state")
                           || (r.method == "POST"
                               && (r.path == "/api/submit" || r.path == "/api/message" || r.path == "/api/prompt"
                                   || r.path == "/api/decide" || r.path == "/api/unpair"));
        if (!known)
            return error(404, QObject::tr("not found"));
        PhoneAuth::Device *d = device(r);
        if (!d)
            return error(401, QObject::tr("This phone isn't paired (or was revoked). Pair it again from the app."));
        if (d->csrf.isEmpty()) {
            QByteArray b(24, Qt::Uninitialized);
            QRandomGenerator::system()->fillRange(reinterpret_cast<quint32 *>(b.data()), 6);
            d->csrf = b.toBase64(QByteArray::Base64UrlEncoding | QByteArray::OmitTrailingEquals);
        }

        if (r.method == "GET") {
            if (limited("get/" + d->id, kGetsPerMinute))
                return error(429, QObject::tr("too many requests; wait a minute"));
            QJsonObject state = m_host->phoneState(m_scope.reply, m_scope.approve);
            state["csrf"] = QString::fromLatin1(d->csrf);
            state["device"] = d->name;
            state["scope"] = QJsonObject{{"freeText", m_scope.freeText}, {"reply", m_scope.reply},
                                         {"approve", m_scope.approve}, {"decide", m_scope.decide}};
            return json(200, state);
        }

        if (const QString why = checkPost(r); !why.isEmpty())
            return error(403, why);
        if (!PhoneAuth::sameBytes(r.headers.value("x-csrf-token"), d->csrf))
            return error(403, QObject::tr("This page is out of date (the app restarted?). It reloads; try again."));
        QJsonParseError pe;
        const QJsonObject o = QJsonDocument::fromJson(r.body, &pe).object();
        if (pe.error != QJsonParseError::NoError)
            return error(400, QObject::tr("bad request"));
        const QString requestId = o["requestId"].toString();
        static const QRegularExpression idPattern("^[A-Za-z0-9_-]{8,64}$");
        if (!idPattern.match(requestId).hasMatch())
            return error(400, QObject::tr("bad request"));
        // A double tap, or a request sent again: the first one's answer,
        // and nothing done twice.
        const qint64 t = now();
        for (auto it = m_done.begin(); it != m_done.end();)
            it = t - it->at > kReplayMs ? m_done.erase(it) : std::next(it);
        const QString replayKey = d->id + r.path + "/" + requestId;
        if (m_done.contains(replayKey))
            return m_done.value(replayKey).response;
        if (limited("post/" + d->id, kPostsPerMinute))
            return error(429, QObject::tr("too many answers in a minute; wait a little"));

        PhoneResponse result;
        const QString name = d->name;
        if (r.path == "/api/submit") {
            // One card's drafted answers, sent together as one batch.
            QList<PhoneAnswer> answers;
            bool bad = !o["answers"].isArray() || o["answers"].toArray().size() > kMaxAnswers;
            for (const auto &v : o["answers"].toArray()) {
                const QJsonObject a = v.toObject();
                PhoneAnswer in;
                in.question = a["question"].toString();
                for (const auto &x : a["options"].toArray())
                    in.options << x.toString();
                for (const auto &x : a["labels"].toArray())
                    in.labels << x.toString();
                in.text = a["text"].toString();
                bad = bad || in.question.isEmpty() || in.text.size() > kMaxText || in.options.size() > 50
                      || in.options.size() != in.labels.size();
                answers << in;
            }
            QSet<QString> seen;
            for (const PhoneAnswer &a : answers)
                seen.insert(a.question);
            if (bad)
                result = error(400, QObject::tr("bad request"));
            else if (seen.size() != answers.size())
                result = error(400, QObject::tr("The same question was sent twice; nothing was sent. Reload the page."));
            else if (const QString why = m_host->phoneSubmit(name, o["card"].toString(), answers); !why.isEmpty())
                result = error(409, why);
            else
                result = json(200, QJsonObject{{"ok", true}, {"sent", int(answers.size())}});
        } else if (r.path == "/api/message") {
            const QString text = o["text"].toString();
            if (!m_scope.freeText)
                result = error(403, QObject::tr("Messages to master from the phone are turned off in the app."));
            else if (text.size() > kMaxText)
                result = error(400, QObject::tr("bad request"));
            else if (const QString why = m_host->phoneMessage(name, text); !why.isEmpty())
                result = error(409, why);
            else
                result = json(200, QJsonObject{{"ok", true}});
        } else if (r.path == "/api/prompt") {
            const QString action = o["action"].toString();
            if (!m_scope.approve)
                result = error(403, QObject::tr("Approve / Deny from the phone is turned off in the app."));
            else if (action != "approve" && action != "deny")
                result = error(400, QObject::tr("bad request"));
            else if (const QString why = m_host->phonePrompt(name, o["agent"].toString(), o["fingerprint"].toString(),
                                                             action == "approve");
                     !why.isEmpty())
                result = error(409, why);
            else
                result = json(202, QJsonObject{{"ok", true}});
        } else if (r.path == "/api/decide") {
            // Only the decisions the phone offers: Approve / Decline a Tech
            // request (not "needs info"), and Interested / Applied / Dismiss
            // for a Scout opportunity. The version is required, so a request
            // changed since the phone showed it is refused.
            static const QStringList tech{"approve", "decline"}, scout{"interested", "applied", "dismiss"};
            const QString kind = o["kind"].toString(), decision = o["decision"].toString();
            const QString note = o["note"].toString(), version = o["version"].toString();
            if (!m_scope.decide)
                result = error(403, QObject::tr("Deciding Tech and Scout from the phone is turned off in the app."));
            else if ((kind == "tech" ? !tech.contains(decision) : kind == "scout" ? !scout.contains(decision) : true)
                     || o["id"].toString().isEmpty())
                result = error(400, QObject::tr("bad request"));
            else if (version.isEmpty())
                result = error(400, QObject::tr("The page didn't say which version it showed. Reload it and look again."));
            else if (note.size() > kMaxText)
                result = error(400, QObject::tr("The note is too long (at most %1 characters).").arg(kMaxText));
            else if (const QString why = m_host->phoneDecide(name, kind, o["id"].toString(), decision, note, version);
                     !why.isEmpty())
                result = error(409, why);
            else
                result = json(202, QJsonObject{{"ok", true}});
        } else {  // /api/unpair: this phone forgets itself
            const QString id = d->id;
            if (!m_auth->revoke(id))
                result = error(500, m_auth->error());
            else {
                m_host->phoneUnpaired(name);
                result = json(200, QJsonObject{{"ok", true}});
                result.headers << qMakePair(QByteArray("Set-Cookie"),
                                            kCookie + "=; Path=/; Max-Age=0; Secure; HttpOnly; SameSite=Strict");
            }
        }
        if (result.status < 500)  // a failure on our side may be retried
            m_done.insert(replayKey, {t, result});
        return result;
    }();

    // On every answer, whatever it is.
    QList<QPair<QByteArray, QByteArray>> security{
        {"Content-Security-Policy", "default-src 'self'; script-src 'self'; style-src 'self'; img-src 'self'; "
                                    "connect-src 'self'; object-src 'none'; base-uri 'none'; form-action 'none'; "
                                    "frame-ancestors 'none'"},
        {"X-Content-Type-Options", "nosniff"},
        {"X-Frame-Options", "DENY"},
        {"Referrer-Policy", "no-referrer"},
        {"Cache-Control", "no-store"},
        {"Cross-Origin-Opener-Policy", "same-origin"},
        {"Cross-Origin-Resource-Policy", "same-origin"},
    };
    response.headers = security + response.headers;
    return response;
}
