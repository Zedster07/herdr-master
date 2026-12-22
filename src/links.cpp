#include "links.h"

#include <QColor>
#include <QDir>
#include <QTextBlock>
#include <QTextCursor>
#include <QTextDocument>
#include <QTextFrame>
#include <QTextTable>
#include <QTextFragment>
#include <QFileInfo>
#include <QJsonObject>
#include <QNetworkReply>
#include <QRegularExpression>
#include <QUrl>

namespace {

// http(s) URLs up to whitespace or a character that ends them in prose.
const QRegularExpression kUrl(R"(https?://[^\s<>`'"\]\)]+)");
// Paths: ~/… or /…, not inside a word, a number (14/14) or another path.
const QRegularExpression kPath(R"((?<![\w/.~:\-])(?:~/|/)[\w.\-+@%=,~]+(?:/[\w.\-+@%=,~]*)*)");
// Punctuation that ends a sentence rather than the link.
const QRegularExpression kTrailing(R"([.,;:!?]+$)");

QString trimTrailing(QString s) {
    return s.remove(kTrailing);
}

// A /path with one segment (/exit, /tmp) is linked only if it exists, so
// slash commands stay text.
bool plausiblePath(const QString &p) {
    if (p.startsWith("~/"))
        return p.size() > 2;
    if (p.size() < 2)
        return false;
    const QString rest = p.mid(1);
    if (rest.contains('/') && !rest.endsWith('/'))
        return true;
    if (rest.endsWith('/') && rest.indexOf('/') < rest.size() - 1)
        return true;
    return QFileInfo::exists(p);
}

struct Hit {
    int start, length;
    QString target;
};

// Every URL and path in `text`, without overlaps, in order.
QList<Hit> scan(const QString &text) {
    QList<Hit> hits;
    auto taken = [&](int s, int e) {
        for (const Hit &h : hits)
            if (s < h.start + h.length && h.start < e)
                return true;
        return false;
    };
    for (auto it = kUrl.globalMatch(text); it.hasNext();) {
        const auto m = it.next();
        const QString t = trimTrailing(m.captured());
        if (t.size() > 8)
            hits.append({int(m.capturedStart()), int(t.size()), t});
    }
    for (auto it = kPath.globalMatch(text); it.hasNext();) {
        const auto m = it.next();
        const QString t = trimTrailing(m.captured());
        if (plausiblePath(t) && !taken(m.capturedStart(), m.capturedStart() + t.size()))
            hits.append({int(m.capturedStart()), int(t.size()), t});
    }
    std::sort(hits.begin(), hits.end(), [](const Hit &a, const Hit &b) { return a.start < b.start; });
    return hits;
}

// Text that stays text inside Markdown.
QString escapeMarkdown(const QString &s) {
    QString out;
    for (const QChar c : s) {
        if (c == '<')
            out += "&lt;";
        else if (QStringLiteral("\\*_[]`").contains(c))
            out += QString('\\') + c;
        else
            out += c;
    }
    return out;
}

QString linkifyText(const QString &text, QStringList *found) {
    // Markdown links already in the text are kept, with their target.
    static const QRegularExpression mdLink(R"(\[[^\]\n]*\]\([^)\s]*\))");
    static const QRegularExpression autoLink(R"(<(https?://[^>\s]+)>)");
    QString out;
    int pos = 0;
    auto plain = [&](const QString &chunk) {
        int at = 0;
        for (const Hit &h : scan(chunk)) {
            QString before = chunk.mid(at, h.start - at);
            out += before.replace('<', "&lt;");
            out += "[" + escapeMarkdown(h.target) + "](" + Links::href(h.target) + ")";
            if (found)
                *found << h.target;
            at = h.start + h.length;
        }
        out += chunk.mid(at).replace('<', "&lt;");
    };
    while (pos < text.size()) {
        const auto link = mdLink.match(text, pos);
        const auto angle = autoLink.match(text, pos);
        const bool useLink = link.hasMatch() && (!angle.hasMatch() || link.capturedStart() <= angle.capturedStart());
        const auto m = useLink ? link : angle;
        if (!m.hasMatch())
            break;
        plain(text.mid(pos, m.capturedStart() - pos));
        if (useLink) {
            out += m.captured();
        } else {
            const QString url = m.captured(1);
            out += "[" + escapeMarkdown(url) + "](" + Links::href(url) + ")";
            if (found)
                *found << url;
        }
        pos = m.capturedEnd();
    }
    plain(text.mid(pos));
    return out;
}

} // namespace

QString Links::expand(const QString &target) {
    if (target == "~")
        return QDir::homePath();
    if (target.startsWith("~/"))
        return QDir::homePath() + target.mid(1);
    return target;
}

QString Links::kindOf(const QString &target) {
    if (target.startsWith("http://") || target.startsWith("https://"))
        return "url";
    return QFileInfo(expand(target)).isDir() ? "dir" : "file";
}

bool Links::isLocalUrl(const QString &url) {
    const QUrl u(url);
    if (u.scheme() != "http" && u.scheme() != "https")
        return false;
    const QString host = u.host();
    return host == "localhost" || host == "127.0.0.1" || host == "::1" || host == "0.0.0.0"
           || host.endsWith(".localhost");
}

QString Links::href(const QString &target) {
    return "open:" + QString::fromLatin1(QUrl::toPercentEncoding(target));
}

QString Links::fromHref(const QString &href) {
    if (!href.startsWith("open:"))
        return {};
    return QUrl::fromPercentEncoding(href.mid(5).toLatin1());
}

QString Links::linkifyMarkdown(const QString &markdown, QStringList *found) {
    QString out;
    out.reserve(markdown.size() + 64);
    const int n = markdown.size();
    int textStart = 0;
    for (int i = 0; i < n;) {
        if (markdown[i] != '`') {
            ++i;
            continue;
        }
        int run = 0;
        while (i + run < n && markdown[i + run] == '`')
            ++run;
        const QString fence(run, '`');
        int close = markdown.indexOf(fence, i + run);
        // Only a run of exactly the same length closes the span.
        while (close >= 0 && close + run < n && markdown[close + run] == '`')
            close = markdown.indexOf(fence, close + run + 1);
        if (close < 0) {
            i += run;
            continue;
        }
        out += linkifyText(markdown.mid(textStart, i - textStart), found);
        const QString inner = markdown.mid(i + run, close - i - run);
        const QString code = inner.trimmed();
        const auto hits = run < 3 ? scan(code) : QList<Hit>{};
        if (hits.size() == 1 && hits.first().start == 0 && hits.first().length == code.size()) {
            // `~/Work/x` alone in a code span: a link that still looks like code.
            out += "[" + fence + inner + fence + "](" + href(code) + ")";
            if (found)
                *found << code;
        } else {
            out += markdown.mid(i, close + run - i);
        }
        i = close + run;
        textStart = i;
    }
    out += linkifyText(markdown.mid(textStart), found);
    return out;
}

QString Links::markdownHtml(const QString &markdown, const QString &linkColor) {
    QTextDocument doc;
    // Inline HTML is shown as text: an <img> in a card can't fetch anything
    // (a read beacon), and the text after a tag isn't dropped.
    doc.setMarkdown(markdown, QTextDocument::MarkdownFeatures(QTextDocument::MarkdownDialectGitHub
                                                              | QTextDocument::MarkdownNoHTML));
    QTextCharFormat link;
    link.setForeground(QColor(linkColor));
    link.setFontUnderline(true);
    QList<QPair<int, int>> anchors;
    for (QTextBlock b = doc.begin(); b.isValid(); b = b.next())
        for (auto it = b.begin(); !it.atEnd(); ++it)
            if (it.fragment().charFormat().isAnchor())
                anchors.append({it.fragment().position(), it.fragment().length()});
    for (const auto &[pos, length] : anchors) {
        QTextCursor cursor(&doc);
        cursor.setPosition(pos);
        cursor.setPosition(pos + length, QTextCursor::KeepAnchor);
        cursor.mergeCharFormat(link);
    }
    // Tables (in master's replies): roomy cells and a thin, quiet grid.
    for (QTextFrame::iterator it = doc.rootFrame()->begin(); !it.atEnd(); ++it)
        if (auto *table = qobject_cast<QTextTable *>(it.currentFrame())) {
            QTextTableFormat format = table->format();
            format.setCellPadding(5);
            format.setCellSpacing(0);
            format.setBorder(1);
            format.setBorderCollapse(true);
            format.setBorderBrush(QColor(127, 127, 127, 110));
            table->setFormat(format);
        }
    static const QRegularExpression bodyStyle(R"(<body style="[^"]*">)");
    return doc.toHtml().replace(bodyStyle, "<body>");
}

QString Links::linkifyPlain(const QString &text, QStringList *found) {
    QString out;
    int at = 0;
    for (const Hit &h : scan(text)) {
        out += text.mid(at, h.start - at).toHtmlEscaped();
        out += "<a href=\"" + href(h.target).toHtmlEscaped() + "\">" + h.target.toHtmlEscaped() + "</a>";
        if (found)
            *found << h.target;
        at = h.start + h.length;
    }
    out += text.mid(at).toHtmlEscaped();
    return out;
}

QVariantList Links::chips(const QJsonArray &links, const QStringList &found) {
    QVariantList list;
    QSet<QString> seen;
    auto key = [](const QString &t) {
        QString k = expand(t.trimmed());
        while (k.size() > 1 && k.endsWith('/'))
            k.chop(1);
        return k;
    };
    auto add = [&](QString label, const QString &target, QString kind) {
        if (target.trimmed().isEmpty())
            return;
        const QString k = kind == "command" ? "$ " + target : key(target);
        if (seen.contains(k))
            return;
        seen.insert(k);
        if (kind != "file" && kind != "dir" && kind != "url" && kind != "command")
            kind = kindOf(target);
        const QString path = (kind == "file" || kind == "dir") ? expand(target.trimmed()) : QString();
        if (label.isEmpty()) {
            if (kind == "url" || kind == "command") {
                label = target;
            } else {
                QString trimmed = path;
                while (trimmed.size() > 1 && trimmed.endsWith('/'))
                    trimmed.chop(1);
                label = QFileInfo(trimmed).fileName();
                if (label.isEmpty())
                    label = target;
            }
        }
        list.append(QVariantMap{
            {"label", label},
            {"target", target.trimmed()},
            {"kind", kind},
            {"path", path},
            {"exists", path.isEmpty() || QFileInfo::exists(path)},
            {"local", kind == "url" && isLocalUrl(target)},
        });
    };
    for (const auto &v : links) {
        const QJsonObject o = v.toObject();
        add(o["label"].toString(), o["target"].toString(), o["kind"].toString());
    }
    for (const QString &t : found)
        add({}, t, kindOf(t));
    return list;
}

LinkProbe::LinkProbe(QObject *parent) : QObject(parent) {
    m_timer.setInterval(30000);
    connect(&m_timer, &QTimer::timeout, this, [this] {
        for (auto it = m_watchers.begin(); it != m_watchers.end(); ++it)
            check(it.key());
    });
}

void LinkProbe::watch(const QString &url, bool on) {
    if (!Links::isLocalUrl(url))
        return;
    int &count = m_watchers[url];
    count += on ? 1 : -1;
    if (count <= 0) {
        m_watchers.remove(url);
        if (m_watchers.isEmpty())
            m_timer.stop();
        return;
    }
    if (on && count == 1)
        check(url);
    if (!m_timer.isActive())
        m_timer.start();
}

void LinkProbe::check(const QString &url) {
    if (m_pending.contains(url))
        return;
    m_pending.insert(url);
    QNetworkRequest request{QUrl(url)};
    request.setTransferTimeout(1000);
    request.setAttribute(QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::ManualRedirectPolicy);
    // HEAD first; a server that refuses HEAD still answered, so it is up.
    QNetworkReply *reply = m_net.head(request);
    connect(reply, &QNetworkReply::finished, this, [this, reply, url] {
        reply->deleteLater();
        m_pending.remove(url);
        const int status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
        set(url, status > 0 ? "up" : "down");
    });
}

void LinkProbe::set(const QString &url, const QString &state) {
    if (m_state.value(url) == state)
        return;
    m_state.insert(url, state);
    ++m_revision;
    emit changed();
}
