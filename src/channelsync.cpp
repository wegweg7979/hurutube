#include "channelsync.h"

#include <QDateTime>
#include <QFile>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QUrl>
#include <QVariantMap>

namespace {

// {"id":"UC…","title":"Name"} scanning. YouTube has shipped this payload as
// `"ytInitialData":{…}` and as `var ytInitialData = {…}`, so the parse starts from
// the marker that both share -- every channel row carries a `channelRenderer`.
constexpr auto kRow = "\"channelRenderer\":{\"channelId\":\"";
constexpr auto kSimpleTitle = "\"title\":{\"simpleText\":\"";
constexpr auto kRunTitle = "\"title\":{\"runs\":[{\"text\":\"";
constexpr int kTitleWindow = 700;   // how far past the id the title may sit

bool isIdChar(char c)
{
    return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9')
        || c == '-' || c == '_';
}

// The escapes YouTube actually uses in a title. Anything else is kept as written,
// which is the honest choice for a string this is only going to be displayed with.
QString readJsonString(const QByteArray &html, int start, int *end)
{
    QString out;
    for (int i = start; i < html.size(); ++i) {
        const char c = html.at(i);
        if (c == '"') {
            if (end)
                *end = i + 1;
            return out;
        }
        if (c != '\\') {
            out.append(QLatin1Char(c));
            continue;
        }
        if (++i >= html.size())
            break;
        const char esc = html.at(i);
        switch (esc) {
        case 'n': out.append(QLatin1Char('\n')); break;
        case 't': out.append(QLatin1Char('\t')); break;
        case 'u': {
            if (i + 4 >= html.size())
                return out;
            bool ok = false;
            const ushort code = html.mid(i + 1, 4).toUShort(&ok, 16);
            if (!ok)
                return out;
            out.append(QChar(code));
            i += 4;
            break;
        }
        default: out.append(QLatin1Char(esc)); break;
        }
    }
    if (end)
        *end = start;
    return out;
}

}  // namespace

ChannelSync::ChannelSync(QObject *parent)
    : QObject(parent)
{
}

ChannelSync::~ChannelSync()
{
    // A reply in flight is the same trap as a process here: the manager owns its
    // replies, so this disconnects and aborts and drops the pointer -- never
    // deleteLater(), which has no event loop left to honour it.
    if (m_reply) {
        m_reply->disconnect(this);
        m_reply->abort();
        m_reply = nullptr;
    }
}

QByteArray ChannelSync::cookieHeaderFor(const QString &cookiesFile, qint64 now)
{
    QFile file(cookiesFile);
    if (!file.open(QIODevice::ReadOnly | QIODevice::Text))
        return {};

    if (now == 0)
        now = QDateTime::currentSecsSinceEpoch();

    // Dot-boundary suffix: `evilyoutube.com` ends with "youtube.com" too,
    // and its cookies must not travel to YouTube in this header.
    const auto isGoogleDomain = [](QString domain) {
        if (domain.startsWith(QLatin1Char('.')))
            domain.remove(0, 1);
        return domain == QLatin1String("youtube.com") || domain.endsWith(QLatin1String(".youtube.com"))
               || domain == QLatin1String("google.com") || domain.endsWith(QLatin1String(".google.com"));
    };

    QByteArray header;
    QStringList seen;
    while (!file.atEnd()) {
        QString line = QString::fromUtf8(file.readLine());
        // `#HttpOnly_` rows are cookies, not comments -- and they are exactly the
        // ones a session lives in.
        if (line.startsWith(QLatin1String("#HttpOnly_")))
            line = line.mid(11);
        else if (line.startsWith(QLatin1Char('#')) || line.trimmed().isEmpty())
            continue;

        const QStringList fields = line.trimmed().split(QLatin1Char('\t'));
        if (fields.size() < 7)
            continue;
        if (!isGoogleDomain(fields.at(0)))
            continue;
        bool ok = false;
        const qint64 expiry = fields.at(4).toLongLong(&ok);
        if (ok && expiry > 0 && expiry < now)
            continue;  // expired: YouTube would answer the sign-in page
        const QString name = fields.at(5);
        if (name.isEmpty() || seen.contains(name))
            continue;
        seen << name;
        if (!header.isEmpty())
            header += "; ";
        header += name.toUtf8() + '=' + fields.at(6).toUtf8();
    }
    return header;
}

QVariantList ChannelSync::parse(const QByteArray &html)
{
    QVariantList channels;
    QStringList seen;
    int at = 0;
    while ((at = html.indexOf(kRow, at)) >= 0) {
        at += int(qstrlen(kRow));

        // `UC` + 22 characters is a channel id; anything else is a payload this
        // does not understand, and inventing a row from it would be worse.
        int end = at;
        while (end < html.size() && isIdChar(html.at(end)) && end - at < 24)
            ++end;
        const QByteArray id = html.mid(at, end - at);
        if (!id.startsWith("UC") || id.size() != 24) {
            at = end;
            continue;
        }

        QString title;
        const int windowEnd = qMin(html.size(), end + kTitleWindow);
        int simple = html.indexOf(kSimpleTitle, end);
        if (simple >= 0 && simple < windowEnd)
            title = readJsonString(html, simple + int(qstrlen(kSimpleTitle)), nullptr);
        else {
            int runs = html.indexOf(kRunTitle, end);
            if (runs >= 0 && runs < windowEnd)
                title = readJsonString(html, runs + int(qstrlen(kRunTitle)), nullptr);
        }

        const QString channelId = QString::fromLatin1(id);
        if (!seen.contains(channelId)) {
            seen << channelId;
            channels << QVariantMap{{QStringLiteral("id"), channelId},
                                    {QStringLiteral("title"), title}};
        }
        at = end;
    }
    return channels;
}

void ChannelSync::sync(const QString &cookiesFile)
{
    if (m_busy)
        return;

    const QByteArray cookies = cookieHeaderFor(cookiesFile);
    if (cookies.isEmpty()) {
        emit failed(tr("Sync needs a signed-in cookies file — export one with "
                       "bin/refresh-cookies.sh"));
        return;
    }

    QNetworkRequest request(QUrl(QStringLiteral("https://www.youtube.com/feed/channels")));
    // A plain desktop UA: the page's structure (which is all that is read here) is
    // the same one the browser gets, and a bot-shaped UA gets a consent page.
    request.setHeader(QNetworkRequest::UserAgentHeader,
                      QStringLiteral("Mozilla/5.0 (X11; Linux x86_64) AppleWebKit/537.36 "
                                     "(KHTML, like Gecko) Chrome/141.0.0.0 Safari/537.36"));
    request.setRawHeader("Cookie", cookies);
    request.setRawHeader("Accept-Language", "en-US,en;q=0.9");
    request.setRawHeader("Accept", "text/html,application/xhtml+xml");
    request.setTransferTimeout(20000);
    request.setAttribute(QNetworkRequest::RedirectPolicyAttribute,
                         QNetworkRequest::NoLessSafeRedirectPolicy);

    setBusy(true);
    QNetworkReply *reply = m_net.get(request);
    m_reply = reply;
    connect(reply, &QNetworkReply::finished, this, [this, reply] { handleReply(reply); });
}

void ChannelSync::handleReply(QNetworkReply *reply)
{
    // A superseded reply must not answer for the new request -- but it is
    // still this manager's reply to free (every other reply handler in the
    // app deletes its own; this one leaked one per sync).
    if (reply != m_reply) {
        reply->deleteLater();
        return;
    }
    m_reply = nullptr;
    reply->disconnect(this);
    // Deferred deletion: the body/status/error are read below, synchronously,
    // before the event loop can delete it.
    reply->deleteLater();

    const QByteArray body = reply->readAll();
    const QNetworkReply::NetworkError error = reply->error();
    const QString errorText = reply->errorString();
    const int status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
    setBusy(false);

    if (error != QNetworkReply::NoError) {
        emit failed(tr("could not read your channels (%1)").arg(errorText));
        return;
    }
    if (status != 200) {
        emit failed(tr("YouTube answered %1 for the channel list").arg(status));
        return;
    }

    const QVariantList channels = parse(body);
    if (channels.isEmpty()) {
        // A signed-out page is a sign-in form, not an empty list: say that rather
        // than "0 channels", which reads like the account follows nobody.
        emit failed(tr("no channels in the answer — the cookies file is probably "
                       "signed out"));
        return;
    }
    emit found(channels);
}

void ChannelSync::setBusy(bool busy)
{
    if (busy == m_busy)
        return;
    m_busy = busy;
    emit busyChanged();
}
