#pragma once

#include <QObject>
#include <functional>

#include "phoneapi.h"

// The HTTP side of phone access (v0.10): QHttpServer on 127.0.0.1 only,
// never another interface; `tailscale serve` is the only way in from the
// tailnet. Every request goes to the handler as a PhoneRequest. Built only
// when qt6-httpserver is installed (HAVE_HTTPSERVER); without it, listen()
// says so and phone access stays off.
class PhoneServer : public QObject {
    Q_OBJECT
public:
    using Handler = std::function<PhoneResponse(const PhoneRequest &)>;
    explicit PhoneServer(Handler handler, QObject *parent = nullptr);
    ~PhoneServer() override;

    static bool available();
    bool listen(int port, QString *why);
    void close();
    bool listening() const;

private:
    struct Impl;
    Impl *d;
};
