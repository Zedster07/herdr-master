#include "phoneauth.h"

#include <QCryptographicHash>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QObject>
#include <QRandomGenerator>
#include <QSaveFile>

static QByteArray randomBytes(int n) {
    QByteArray b(n, Qt::Uninitialized);
    // QRandomGenerator::system() reads the OS's secure source.
    QRandomGenerator::system()->fillRange(reinterpret_cast<quint32 *>(b.data()), n / 4);
    return b;
}

PhoneAuth::PhoneAuth(const QString &file) : m_file(file) {}

QByteArray PhoneAuth::hashToken(const QByteArray &token) {
    return QCryptographicHash::hash(token, QCryptographicHash::Sha256).toHex();
}

bool PhoneAuth::sameBytes(const QByteArray &a, const QByteArray &b) {
    if (a.size() != b.size())
        return false;
    unsigned char diff = 0;
    for (qsizetype i = 0; i < a.size(); ++i)
        diff |= static_cast<unsigned char>(a[i] ^ b[i]);
    return diff == 0;
}

bool PhoneAuth::load() {
    m_devices.clear();
    m_error.clear();
    m_broken = false;
    QFile f(m_file);
    if (!f.exists())
        return true;
    if (!f.open(QIODevice::ReadOnly)) {
        m_error = QObject::tr("%1 can't be read: %2").arg(m_file, f.errorString());
        m_broken = true;
        return false;
    }
    QJsonParseError e;
    const QJsonDocument doc = QJsonDocument::fromJson(f.readAll(), &e);
    if (e.error != QJsonParseError::NoError || !doc.isObject()) {
        m_error = QObject::tr("%1 isn't valid (%2); no phone is paired until it's fixed or removed")
                      .arg(m_file, e.error != QJsonParseError::NoError ? e.errorString() : QObject::tr("not an object"));
        m_broken = true;
        return false;
    }
    for (const auto &v : doc.object()["devices"].toArray()) {
        const QJsonObject o = v.toObject();
        Device d;
        d.id = o["id"].toString();
        d.name = o["name"].toString();
        d.hash = o["hash"].toString().toLatin1();
        d.paired = o["paired"].toVariant().toLongLong();
        d.lastUsed = o["lastUsed"].toVariant().toLongLong();
        if (d.id.isEmpty() || d.hash.size() != 64)
            continue;  // not something we wrote: never matches anything
        m_devices << d;
    }
    return true;
}

bool PhoneAuth::save() {
    if (m_broken)
        return false;  // never write over a file the user should look at
    QJsonArray list;
    for (const Device &d : m_devices)
        list.append(QJsonObject{{"id", d.id}, {"name", d.name}, {"hash", QString::fromLatin1(d.hash)},
                                {"paired", d.paired}, {"lastUsed", d.lastUsed}});
    QSaveFile out(m_file);
    if (!out.open(QIODevice::WriteOnly)) {
        m_error = QObject::tr("%1 can't be written: %2").arg(m_file, out.errorString());
        return false;
    }
    // Only this user may read it, before anything is in it.
    out.setPermissions(QFileDevice::ReadOwner | QFileDevice::WriteOwner);
    if (out.write(QJsonDocument(QJsonObject{{"devices", list}}).toJson()) < 0 || !out.commit()) {
        m_error = QObject::tr("%1 can't be written: %2").arg(m_file, out.errorString());
        return false;
    }
    m_error.clear();
    m_lastSave = QDateTime::currentMSecsSinceEpoch();
    return true;
}

QString PhoneAuth::newCode(qint64 now) {
    // 10 characters from a 32-letter alphabet without look-alikes: 50 bits,
    // and only 5 tries before the code is dropped.
    static const char alphabet[] = "ABCDEFGHJKMNPQRSTUVWXYZ23456789";
    static_assert(sizeof(alphabet) - 1 == 31 || sizeof(alphabet) - 1 == 32);
    m_code.clear();
    const QByteArray r = randomBytes(12);
    for (int i = 0; i < 10; ++i)
        m_code += QChar(alphabet[static_cast<unsigned char>(r[i]) % (sizeof(alphabet) - 1)]);
    m_codeExpires = now + kCodeLifeMs;
    m_codeFails = 0;
    return m_code;
}

QString PhoneAuth::pair(const QString &code, const QString &name, QString *why, qint64 now) {
    if (m_code.isEmpty() || now > m_codeExpires) {
        m_code.clear();
        *why = QObject::tr("No pairing code is open. Press Pair a phone in the app and scan the new code.");
        return {};
    }
    if (!sameBytes(code.trimmed().toUpper().toLatin1(), m_code.toLatin1())) {
        if (++m_codeFails >= kCodeTries)
            m_code.clear();
        *why = QObject::tr("That pairing code is wrong or used. Scan the code shown in the app again.");
        return {};
    }
    m_code.clear();  // used once
    const QByteArray token = randomBytes(32).toBase64(QByteArray::Base64UrlEncoding | QByteArray::OmitTrailingEquals);
    Device d;
    d.id = QString::fromLatin1(randomBytes(8).toHex());
    d.name = name.simplified().left(40);
    if (d.name.isEmpty())
        d.name = QObject::tr("Phone");
    d.hash = hashToken(token);
    d.paired = d.lastUsed = now;
    m_devices << d;
    if (!save()) {
        m_devices.removeLast();
        *why = m_error;
        return {};
    }
    return QString::fromLatin1(token);
}

PhoneAuth::Device *PhoneAuth::find(const QByteArray &token, qint64 now) {
    if (token.isEmpty())
        return nullptr;
    const QByteArray hash = hashToken(token);
    Device *found = nullptr;
    for (Device &d : m_devices)  // every entry, whatever matches
        if (sameBytes(d.hash, hash))
            found = &d;
    if (!found || now - found->lastUsed > kTokenLifeMs)
        return nullptr;
    found->lastUsed = now;
    if (now - m_lastSave > 10 * 60 * 1000)
        save();
    return found;
}

bool PhoneAuth::revoke(const QString &id) {
    for (int i = 0; i < m_devices.size(); ++i) {
        if (m_devices[i].id == id) {
            const Device gone = m_devices.takeAt(i);
            if (!save()) {
                m_devices.insert(i, gone);
                return false;
            }
            return true;
        }
    }
    return false;
}

bool PhoneAuth::forgetAll() {
    const QList<Device> before = m_devices;
    m_devices.clear();
    m_code.clear();
    if (!save()) {
        m_devices = before;
        return false;
    }
    return true;
}

QVariantList PhoneAuth::devices() const {
    QVariantList list;
    for (const Device &d : m_devices)
        list << QVariantMap{{"id", d.id}, {"name", d.name}, {"paired", d.paired}, {"lastUsed", d.lastUsed},
                            {"expired", QDateTime::currentMSecsSinceEpoch() - d.lastUsed > kTokenLifeMs}};
    return list;
}
