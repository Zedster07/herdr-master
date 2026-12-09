#include "phoneserver.h"

#ifdef HAVE_HTTPSERVER
#include <QAbstractHttpServer>
#include <QHttpHeaders>
#include <QHttpServerRequest>
#include <QHttpServerResponder>
#include <QTcpServer>

namespace {
class Server : public QAbstractHttpServer {
public:
    explicit Server(PhoneServer::Handler handler) : m_handler(std::move(handler)) {}

protected:
    bool handleRequest(const QHttpServerRequest &request, QHttpServerResponder &responder) override {
        PhoneRequest r;
        switch (request.method()) {
        case QHttpServerRequest::Method::Get: r.method = "GET"; break;
        case QHttpServerRequest::Method::Post: r.method = "POST"; break;
        default: r.method = "OTHER"; break;
        }
        r.path = request.url().path();
        static const QList<QByteArray> once{"host", "cookie", "origin", "tailscale-user-login", "x-csrf-token",
                                            "x-herdr-master", "content-type"};
        for (const auto &[name, value] : request.headers().toListOfPairs()) {
            const QByteArray key = name.toLower();
            if (r.headers.contains(key) && once.contains(key))
                r.repeatedHeader = true;  // which one counts would be a guess: refused
            r.headers.insert(key, value);
        }
        r.body = request.body();
        r.fromLoopback = request.remoteAddress().isLoopback();
        const PhoneResponse out = m_handler(r);
        QHttpHeaders headers;
        bool ok = headers.append(QHttpHeaders::WellKnownHeader::ContentType, out.type);
        for (const auto &[name, value] : out.headers)
            ok = headers.append(name, value) && ok;
        if (!ok) {
            // A response without its CSP or cookie must not go out.
            qWarning("herdr-master phone: a response header was refused; answering 500");
            responder.write(QByteArray("{\"error\":\"internal error\"}"), "application/json",
                            QHttpServerResponder::StatusCode::InternalServerError);
            return true;
        }
        responder.write(out.body, headers, static_cast<QHttpServerResponder::StatusCode>(out.status));
        return true;
    }
    void missingHandler(const QHttpServerRequest &, QHttpServerResponder &responder) override {
        // Not reached: handleRequest answers everything.
        responder.write(QHttpServerResponder::StatusCode::NotFound);
    }

private:
    PhoneServer::Handler m_handler;
};
} // namespace

struct PhoneServer::Impl {
    Handler handler;
    Server *server = nullptr;
    QTcpServer *tcp = nullptr;
};

PhoneServer::PhoneServer(Handler handler, QObject *parent) : QObject(parent), d(new Impl{std::move(handler)}) {}

PhoneServer::~PhoneServer() {
    close();
    delete d;
}

bool PhoneServer::available() { return true; }

bool PhoneServer::listen(int port, QString *why) {
    close();
    d->server = new Server(d->handler);
    d->server->setParent(this);
    d->tcp = new QTcpServer(d->server);
    // Loopback only: tailscale serve forwards the tailnet's requests here.
    if (!d->tcp->listen(QHostAddress::LocalHost, quint16(port))) {
        *why = tr("127.0.0.1:%1 can't be used: %2").arg(port).arg(d->tcp->errorString());
        close();
        return false;
    }
    if (!d->server->bind(d->tcp)) {
        *why = tr("the HTTP server couldn't start on 127.0.0.1:%1").arg(port);
        close();
        return false;
    }
    return true;
}

void PhoneServer::close() {
    if (d->tcp)
        d->tcp->close();
    delete d->server;  // owns tcp
    d->server = nullptr;
    d->tcp = nullptr;
}

bool PhoneServer::listening() const { return d->tcp && d->tcp->isListening(); }

#else

struct PhoneServer::Impl {};

PhoneServer::PhoneServer(Handler, QObject *parent) : QObject(parent), d(new Impl) {}
PhoneServer::~PhoneServer() { delete d; }
bool PhoneServer::available() { return false; }
bool PhoneServer::listen(int, QString *why) {
    *why = tr("this build has no HTTP server: install qt6-httpserver (sudo pacman -S qt6-httpserver), then rebuild");
    return false;
}
void PhoneServer::close() {}
bool PhoneServer::listening() const { return false; }

#endif
