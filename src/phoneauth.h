#pragma once

#include <QDateTime>
#include <QHash>
#include <QList>
#include <QString>
#include <QVariantList>

// Paired phones and their device tokens (v0.10). A phone pairs with a
// one-time code shown as a QR code in the app (2 minutes, used once, dropped
// after 5 wrong tries) and gets a 256-bit random token in a cookie. Only the
// token's SHA-256 is kept, in phone-devices.json (0600), with the device's
// name and when it was last used. A token unused for 30 days stops working.
class PhoneAuth {
public:
    struct Device {
        QString id;        // short random id, for Revoke
        QString name;
        QByteArray hash;   // SHA-256 of the token, hex
        qint64 paired = 0, lastUsed = 0;  // ms since the epoch
        QByteArray csrf;   // per device, per run of the app (never saved)
    };
    static constexpr qint64 kTokenLifeMs = 30LL * 24 * 3600 * 1000;
    static constexpr qint64 kCodeLifeMs = 2 * 60 * 1000;
    static constexpr int kCodeTries = 5;

    explicit PhoneAuth(const QString &file);

    // Reads the file; false with error() if it exists but can't be used.
    bool load();
    QString error() const { return m_error; }
    bool broken() const { return m_broken; }  // the file is there but unusable: nothing is paired or saved
    QString file() const { return m_file; }

    // A fresh pairing code (replaces any earlier one).
    QString newCode(qint64 now = QDateTime::currentMSecsSinceEpoch());
    QString code() const { return m_code; }
    qint64 codeExpires() const { return m_codeExpires; }
    void cancelCode() { m_code.clear(); }
    // Trades a code for a device token. "" when refused, with *why set.
    QString pair(const QString &code, const QString &name, QString *why,
                 qint64 now = QDateTime::currentMSecsSinceEpoch());

    // The device a cookie token belongs to, or nullptr (unknown, revoked or
    // expired). Marks it used.
    Device *find(const QByteArray &token, qint64 now = QDateTime::currentMSecsSinceEpoch());
    bool revoke(const QString &id);
    bool forgetAll();
    QVariantList devices() const;  // [{id, name, paired, lastUsed}]
    int count() const { return m_devices.size(); }
    // Writes the file now (lastUsed is saved at most every 10 minutes).
    bool save();

    static QByteArray hashToken(const QByteArray &token);
    static bool sameBytes(const QByteArray &a, const QByteArray &b);  // constant time

private:
    QString m_file;
    QString m_error;
    bool m_broken = false;
    QList<Device> m_devices;
    QString m_code;
    qint64 m_codeExpires = 0;
    int m_codeFails = 0;
    qint64 m_lastSave = 0;
};
