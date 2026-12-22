#include "hqclient.h"

#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QNetworkProxy>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QRegularExpression>
#include <QUrl>
#include <cerrno>
#include <cstring>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

namespace {
const char *kStatusRoute = "/plugin/v1/status";
const int kRequestTimeoutMs = 5000;
}  // namespace

HqClient::HqClient(const QString &tokenFile, QObject *parent) : QObject(parent), m_tokenFile(tokenFile) {
    m_tick.setInterval(60 * 1000);
    connect(&m_tick, &QTimer::timeout, this, &HqClient::tick);
}

HqClient::~HqClient() {
    // Late replies must find nobody to talk to.
    ++m_generation;
    m_tick.stop();
    m_net.reset();
}

bool HqClient::idle() const {
    return !m_net && !m_tick.isActive() && !m_busy && !m_statusBusy && m_queue.isEmpty() && !m_active;
}

QString HqClient::urlProblem(const QString &url) {
    // \z, not $: a trailing newline must not slip through.
    static const QRegularExpression loopback(
        QStringLiteral(R"(\Ahttp://(127\.0\.0\.1|localhost|\[::1\]):([0-9]{1,5})\z)"));
    const auto match = loopback.match(url);
    if (!match.hasMatch() || match.captured(2).toInt() > 65535 || match.captured(2).toInt() < 1)
        return tr("HQ URL must be loopback (http://127.0.0.1:<port>)");
    return {};
}

bool HqClient::readTokenFile(const QString &path, unsigned expectedUid, QByteArray *header, QString *why) {
    auto fail = [&](const QString &reason) {
        *why = reason;
        return false;
    };
    const QByteArray name = QFile::encodeName(path);
    struct stat before;
    if (::lstat(name.constData(), &before) != 0)
        return fail(errno == ENOENT ? tr("the file doesn't exist") : tr("can't be read (%1)").arg(QString::fromLocal8Bit(std::strerror(errno))));
    if (S_ISLNK(before.st_mode))
        return fail(tr("it is a symlink"));
    if (!S_ISREG(before.st_mode))
        return fail(tr("it is not a regular file"));
    auto rules = [&](const struct stat &st) -> QString {
        if (st.st_uid != expectedUid)
            return tr("it is not owned by you");
        const mode_t mode = st.st_mode & 07777;
        if (mode != 0600 && mode != 0400)
            return tr("its mode must be 600 or 400");
        if (st.st_nlink > 1)
            return tr("it has more than one hard link");
        return {};
    };
    if (const QString bad = rules(before); !bad.isEmpty())
        return fail(bad);

    // Open without following a link, and check it is still the file seen above.
    const int fd = ::open(name.constData(), O_RDONLY | O_NOFOLLOW | O_CLOEXEC | O_NONBLOCK);
    if (fd < 0)
        return fail(tr("can't be read (%1)").arg(QString::fromLocal8Bit(std::strerror(errno))));
    struct stat after;
    if (::fstat(fd, &after) != 0 || after.st_ino != before.st_ino || after.st_dev != before.st_dev) {
        ::close(fd);
        return fail(tr("it changed while being read"));
    }
    if (const QString bad = rules(after); !bad.isEmpty()) {  // the opened file itself
        ::close(fd);
        return fail(bad);
    }
    char buffer[4097];
    const ssize_t n = ::read(fd, buffer, sizeof buffer);
    ::close(fd);
    if (n < 0)
        return fail(tr("can't be read (%1)").arg(QString::fromLocal8Bit(std::strerror(errno))));
    QByteArray content(buffer, int(n));
    // Zero the stack copy of the secret.
    volatile char *wipe = buffer;
    for (size_t i = 0; i < sizeof buffer; ++i)
        wipe[i] = 0;
    if (content.size() > 4096)
        return fail(tr("it is not exactly one Authorization line"));
    if (content.endsWith('\n'))
        content.chop(1);
    static const QRegularExpression line(QStringLiteral(R"(\AAuthorization: Bearer ([\x21-\x7e]+)\z)"));
    const auto match = line.match(QString::fromLatin1(content));
    if (!match.hasMatch() || content.contains('\n') || content.contains('\r'))
        return fail(tr("it is not exactly one \"Authorization: Bearer ...\" line"));
    *header = "Bearer " + match.captured(1).toLatin1();
    return true;
}

void HqClient::say(const QString &key, const QString &text) {
    if (key == m_lastNotice)
        return;
    m_lastNotice = key;
    emit notice(text);
}

void HqClient::setState(const QString &state, const QString &error) {
    if (m_state == state && m_lastError == error)
        return;
    m_state = state;
    m_lastError = error;
    emit changed();
}

void HqClient::stopAll() {
    ++m_generation;  // replies in flight are ignored
    m_tick.stop();
    m_busy = false;
    m_statusBusy = false;
    m_net.reset();  // aborts what is still running
}

// Stops posting and polling but leaves the network manager alone: it may be
// called from inside one of its replies' slots.
void HqClient::pauseAll() {
    ++m_generation;
    m_tick.stop();
    m_busy = false;
    m_statusBusy = false;
}

void HqClient::configure(bool enabled, const QString &url) {
    stopAll();
    if (url != m_url)
        m_queue.clear();  // posts made for another address are not sent to this one
    m_wanted = enabled;
    m_active = false;
    m_limited = false;
    m_lastNotice.clear();
    m_auth.clear();
    m_url = url;
    if (!enabled) {
        m_queue.clear();
        m_badge.clear();
        m_state = "off";
        m_lastError.clear();
        emit changed();
        return;
    }
    const QString problem = urlProblem(url);
    if (!problem.isEmpty()) {
        m_base.clear();
        m_state = "off";
        m_lastError = problem;
        emit changed();
        say("url", problem);
        return;
    }
    QByteArray header;
    QString why;
    if (!readTokenFile(m_tokenFile, ::geteuid(), &header, &why)) {
        m_state = "refused";
        m_lastError = tr("HQ token file %1: %2").arg(m_tokenFile, why);
        emit changed();
        say("token", m_lastError);
        return;
    }
    m_auth = header;
    m_base = url;
    m_net = std::make_unique<QNetworkAccessManager>();
    m_net->setProxy(QNetworkProxy::NoProxy);
    m_active = true;
    m_state = "offline";
    m_lastError = tr("not reached yet");
    m_tick.start();
    emit changed();
    refresh();
    pump();
}

QNetworkRequest HqClient::request(const QString &route) const {
    QNetworkRequest req(QUrl(m_base + route));
    req.setRawHeader("Authorization", m_auth);
    req.setHeader(QNetworkRequest::ContentTypeHeader, "application/json");
    req.setTransferTimeout(kRequestTimeoutMs);
    req.setAttribute(QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::ManualRedirectPolicy);
    return req;
}

void HqClient::mirror(const OutboxEntry &entry) {
    if (!m_active)
        return;
    QJsonObject o;
    Job job;
    if (!entry.hqEvent.isEmpty()) {
        o["kind"] = entry.hqEvent;
        if (!entry.card.isEmpty())
            o["card"] = entry.card;
        if (!entry.hqSession.isEmpty())
            o["session_id"] = entry.hqSession;
        if (!entry.hqWorkspace.isEmpty())
            o["workspace"] = entry.hqWorkspace;
        if (!entry.at.isEmpty())
            o["at"] = entry.at;
        job.route = "/plugin/v1/events";
    } else if (!entry.card.isEmpty() && !entry.answers.isEmpty()) {
        o["outbox_id"] = entry.id;
        o["card"] = entry.card;
        o["at"] = entry.at;
        QJsonArray answers;
        for (const auto &a : entry.answers) {
            QJsonObject item{{"q", a.question}, {"answer", QJsonArray::fromStringList(a.answer)}};
            if (!a.text.isEmpty())
                item["text"] = a.text;
            if (!a.type.isEmpty())
                item["type"] = a.type;
            answers.append(item);  // never the image paths
        }
        o["answers"] = answers;
        job.route = "/plugin/v1/answers";
    } else {
        return;  // a message HQ has no use for
    }
    job.body = QJsonDocument(o).toJson(QJsonDocument::Compact);
    // Something already waiting for a retry: this one waits behind it, so the
    // order is kept and a down HQ isn't tried once per message.
    const bool alone = m_queue.isEmpty();
    enqueue(job);
    if (alone)
        pump();
}

void HqClient::enqueue(const Job &job) {
    m_queue << job;
    while (m_queue.size() > kMaxQueue)
        m_queue.removeAt(m_busy ? 1 : 0);  // the oldest; the one in flight is not dropped
    emit changed();
}

void HqClient::pump() {
    if (!m_active || m_busy || m_queue.isEmpty() || paused())
        return;
    send(m_queue.first());
}

void HqClient::send(const Job &job) {
    m_busy = true;
    QNetworkReply *reply = m_net->post(request(job.route), job.body);
    const quint64 generation = m_generation;
    const QString route = job.route;
    connect(reply, &QNetworkReply::finished, this, [=] { onPostFinished(reply, generation, route); });
}

void HqClient::refresh() {
    if (!m_active || m_statusBusy || paused())
        return;
    m_statusBusy = true;
    QNetworkReply *reply = m_net->get(request(kStatusRoute));
    const quint64 generation = m_generation;
    connect(reply, &QNetworkReply::finished, this, [=] { onStatusFinished(reply, generation); });
}

void HqClient::tick() {
    if (!m_active)
        return;
    refresh();
    pump();
}

HqClient::Result HqClient::classify(QNetworkReply *reply, const QString &) const {
    Result r;
    r.status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
    if (r.status == 0) {
        r.kind = Kind::Down;
        r.error = reply->errorString();
        return r;
    }
    const QByteArray body = reply->readAll();
    const QJsonDocument doc = QJsonDocument::fromJson(body);
    r.json = doc.object();
    // HQ's own words, one line, short; never the body.
    QString why = r.json.value("error").toString().simplified();
    if (why.size() > 200)
        why = why.left(200);
    r.error = why;
    switch (r.status) {
    case 200:
        if (doc.isObject() && r.json.value("ok").toBool()) {
            r.kind = Kind::Ok;
        } else {
            r.kind = Kind::Server;  // not JSON, or no ok: as a 5xx
            r.error = tr("HQ's reply wasn't {\"ok\": true}");
        }
        break;
    case 401:
    case 403:
        r.kind = Kind::Refused;
        break;
    case 429:
        r.kind = Kind::Limited;
        break;
    case 400:
    case 404:
    case 409:
        r.kind = Kind::Drop;
        break;
    default:
        if (r.status >= 500 || r.status < 400) {  // 5xx; a redirect (not followed) or another 2xx
            r.kind = Kind::Server;
            r.error = tr("HQ answered %1").arg(r.status);
        } else {
            r.kind = Kind::Drop;  // another 4xx: the request is wrong
        }
    }
    return r;
}

void HqClient::rateLimited() {
    m_limited = true;
    m_pauseUntil = QDeadlineTimer(m_pauseMs);
    setState("online", tr("HQ's daily limit is reached: not posting for an hour (HQ reads answers back from the outbox)"));
    say("limit", tr("HQ's daily limit is reached; the app stops posting for an hour"));
}

void HqClient::onPostFinished(QNetworkReply *reply, quint64 generation, const QString &route) {
    reply->deleteLater();
    if (generation != m_generation)
        return;
    m_busy = false;
    const Result r = classify(reply, route);
    switch (r.kind) {
    case Kind::Ok:
        if (!m_queue.isEmpty())
            m_queue.removeFirst();
        m_lastNotice.clear();
        setState("online", {});
        emit changed();
        if (m_queue.isEmpty())
            refresh();  // the badge after a post
        else
            pump();
        break;
    case Kind::Down:
    case Kind::Server:
        // Kept, and tried again on the next tick. A job HQ answers with a
        // server fault five times running is dropped, so one bad payload
        // can't hold up everything behind it (HQ reads answers back anyway).
        if (r.kind == Kind::Server && !m_queue.isEmpty() && ++m_queue.first().serverFaults >= 5) {
            qWarning("HQ: dropping a post to %s after 5 server faults (%s)", qPrintable(route), qPrintable(r.error));
            m_queue.removeFirst();
        }
        setState("offline", r.error);
        break;
    case Kind::Drop: {
        if (!m_queue.isEmpty())
            m_queue.removeFirst();
        QString text = tr("%1 on %2").arg(r.status).arg(route);
        if (!r.error.isEmpty())
            text += ": " + r.error;
        if (r.status == 404)
            text = tr("this HQ has no %1 (an older HQ)").arg(route);
        if (r.status != 409) {
            qWarning("HQ: %s", qPrintable(text));
            say(QString::number(r.status) + route, tr("HQ: %1").arg(text));
            setState("online", text);
        } else {
            setState("online", m_lastError);
        }
        emit changed();
        pump();
        break;
    }
    case Kind::Refused:
        m_active = false;
        pauseAll();
        m_state = "refused";
        m_lastError = tr("HQ refused the app's token (%1)").arg(r.status);
        emit changed();
        say("refused", tr("HQ refused the app's token"));
        break;
    case Kind::Limited:
        rateLimited();
        break;
    }
}

void HqClient::onStatusFinished(QNetworkReply *reply, quint64 generation) {
    reply->deleteLater();
    if (generation != m_generation)
        return;
    m_statusBusy = false;
    const Result r = classify(reply, kStatusRoute);
    switch (r.kind) {
    case Kind::Ok:
        m_badge = r.json.value("badge").toObject().toVariantMap();
        m_state = "online";
        m_lastError.clear();
        emit changed();
        pump();  // HQ is there: anything waiting goes now
        break;
    case Kind::Down:
    case Kind::Server:
        setState("offline", r.error);
        break;
    case Kind::Drop: {
        QString text = r.status == 404 ? tr("this HQ has no %1 (an older HQ)").arg(kStatusRoute)
                                       : tr("%1 on %2: %3").arg(r.status).arg(kStatusRoute, r.error);
        setState("offline", text);
        say(QString::number(r.status) + kStatusRoute, tr("HQ: %1").arg(text));
        break;
    }
    case Kind::Refused:
        m_active = false;
        pauseAll();
        m_state = "refused";
        m_lastError = tr("HQ refused the app's token (%1)").arg(r.status);
        emit changed();
        say("refused", tr("HQ refused the app's token"));
        break;
    case Kind::Limited:
        rateLimited();
        break;
    }
}
