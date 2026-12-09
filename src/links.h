#pragma once

#include <QHash>
#include <QJsonArray>
#include <QNetworkAccessManager>
#include <QObject>
#include <QSet>
#include <QStringList>
#include <QTimer>
#include <QVariantList>

// Links on cards (PROTOCOL.md section 10): the card's `links` array, plus
// absolute paths, ~/ paths and http(s) URLs found in its briefing and
// headline, which become clickable in the text too. Nothing is ever opened
// without a click, and commands are only copied.
namespace Links {
// ~/x -> /home/<user>/x.
QString expand(const QString &target);
// url (http/https), dir or file (by what is on disk; file if missing).
QString kindOf(const QString &target);
bool isLocalUrl(const QString &url);
// Hrefs used in the text: "open:<percent-encoded target>".
QString href(const QString &target);
QString fromHref(const QString &href);

// The briefing as Markdown with paths and URLs made links, and "<" shown as
// text (Qt reads <word> as an HTML tag). Code spans stay as they are, unless
// one holds nothing but a path or URL. `found` gets the targets, in order.
QString linkifyMarkdown(const QString &markdown, QStringList *found = nullptr);
// Linkified Markdown as rich text with links in `linkColor`: Qt draws
// Markdown links in a fixed blue that ignores Text.linkColor. The page font
// is left out so the Text's own font applies.
QString markdownHtml(const QString &linkifiedMarkdown, const QString &linkColor);
// Plain text (the headline) as StyledText with the same links.
QString linkifyPlain(const QString &text, QStringList *found = nullptr);

// The chips: the card's links, then what the text mentions that they don't
// already. Each is {label, target, kind, path, exists, local}.
QVariantList chips(const QJsonArray &links, const QStringList &found);
}

// Up/down for localhost URLs that are on screen: a HEAD (or GET) that
// answers within 1 s means up. Checked when first shown and every 30 s.
class LinkProbe : public QObject {
    Q_OBJECT
    Q_PROPERTY(int revision READ revision NOTIFY changed)

public:
    explicit LinkProbe(QObject *parent = nullptr);
    void watch(const QString &url, bool on);
    // "up", "down" or "" (not checked yet).
    QString state(const QString &url) const { return m_state.value(url); }
    int revision() const { return m_revision; }
    void setInterval(int ms) { m_timer.setInterval(ms); }

signals:
    void changed();

private:
    void check(const QString &url);
    void set(const QString &url, const QString &state);

    QNetworkAccessManager m_net;
    QTimer m_timer;
    QHash<QString, int> m_watchers;
    QHash<QString, QString> m_state;
    QSet<QString> m_pending;
    int m_revision = 0;
};
