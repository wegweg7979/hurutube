#include "feeds.h"

#include "restartprocess.h"
#include "search.h"
#include "subscriptions.h"

#include <QDateTime>
#include <QJsonDocument>
#include <QJsonObject>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QUrl>
#include <QXmlStreamReader>

#include <algorithm>

namespace {

// Three at a time: enough that opening the pane fills quickly with a dozen
// channels, few enough that YouTube is never the bottleneck for anything else.
constexpr int kMaxInFlight = 3;
constexpr int kFeedTimeoutMs = 15000;

// A feed row is a watch URL like any other; the app resolves it itself.
constexpr int kIdLength = 11;

}  // namespace

Feeds::Feeds(QObject *parent, const QString &ytdlpBinary)
    : QObject(parent), m_ytdlp(ytdlpBinary.isEmpty() ? QStringLiteral("yt-dlp") : ytdlpBinary)
{
    // The one place yt-dlp is involved in subscriptions: a handle carries no
    // channel id, and a feed URL cannot be built without one.
    connect(&m_lookup, &QProcess::readyReadStandardOutput, this, [this] {
        m_lookupOutput += m_lookup.readAllStandardOutput();
    });
    connect(&m_lookup, QOverload<int, QProcess::ExitStatus>::of(&QProcess::finished), this,
            [this](int code, QProcess::ExitStatus status) {
                const QByteArray output = m_lookupOutput;
                m_lookupOutput.clear();
                emit busyChanged();
                if (status != QProcess::NormalExit || code != 0) {
                    emit failed(tr("could not look that channel up"));
                    return;
                }
                const QJsonObject root = QJsonDocument::fromJson(output).object();
                QString id = root.value(QStringLiteral("channel_id")).toString();
                if (id.isEmpty())
                    id = root.value(QStringLiteral("uploader_id")).toString();
                QString title = root.value(QStringLiteral("channel")).toString();
                if (title.isEmpty())
                    title = root.value(QStringLiteral("uploader")).toString();
                if (Subscriptions::channelIdFrom(id).isEmpty()) {
                    emit failed(tr("that does not name a channel"));
                    return;
                }
                emit channelResolved(Subscriptions::channelIdFrom(id), title);
            });
}

Feeds::~Feeds()
{
    // The same trap Player and Search carry: ~QProcess waits for the process it is
    // destroying and that wait emits finished(), whose handler would touch members
    // this destructor has already begun tearing down.
    m_lookup.disconnect();
    if (m_lookup.state() != QProcess::NotRunning) {
        m_lookup.kill();
        m_lookup.waitForFinished(500);
    }
}

bool Feeds::busy() const
{
    return m_inFlight > 0 || !m_queue.isEmpty() || m_lookup.state() != QProcess::NotRunning;
}

QString Feeds::feedUrlFor(const QString &channelId)
{
    return QStringLiteral("https://www.youtube.com/feeds/videos.xml?channel_id=%1").arg(channelId);
}

QString Feeds::relativeFrom(qint64 epoch, qint64 now)
{
    const qint64 reference = now > 0 ? now : QDateTime::currentSecsSinceEpoch();
    const qint64 seconds = reference - epoch;
    if (epoch <= 0)
        return {};
    if (seconds < 90)
        return tr("just now");
    const qint64 minutes = seconds / 60;
    if (minutes < 60)
        return tr("%1 min ago").arg(minutes);
    const qint64 hours = minutes / 60;
    if (hours < 24)
        return tr("%1 h ago").arg(hours);
    const qint64 days = hours / 24;
    if (days < 7)
        return tr("%1 d ago").arg(days);
    const qint64 weeks = days / 7;
    if (weeks < 5)
        return tr("%1 w ago").arg(weeks);
    return QDateTime::fromSecsSinceEpoch(epoch).toString(QStringLiteral("d MMM yyyy"));
}

QVariantList Feeds::parse(const QByteArray &xml, const QString &channelId,
                          const QString &channelTitle, qint64 now)
{
    QString feedTitle = channelTitle;
    QVariantList rows;
    QXmlStreamReader reader(xml);
    QVariantMap row;
    bool inEntry = false;
    bool entryHasTitle = false;
    qint64 published = 0;

    auto finish = [&] {
        const QString id = row.value(QStringLiteral("id")).toString();
        if (id.size() != kIdLength)
            return;
        if (!entryHasTitle || row.value(QStringLiteral("title")).toString().isEmpty())
            row.insert(QStringLiteral("title"), id);
        row.insert(QStringLiteral("channel"), feedTitle);
        row.insert(QStringLiteral("channelId"), channelId);
        // A feed publishes neither: an honest gap beats a invented "0:00" or a
        // wrong LIVE badge.
        row.insert(QStringLiteral("duration"), QString());
        row.insert(QStringLiteral("seconds"), 0.0);
        row.insert(QStringLiteral("live"), false);
        row.insert(QStringLiteral("published"), relativeFrom(published, now));
        row.insert(QStringLiteral("publishedEpoch"), double(published));
        if (row.value(QStringLiteral("thumbnail")).toString().isEmpty()) {
            row.insert(QStringLiteral("thumbnail"),
                       QStringLiteral("https://i.ytimg.com/vi/%1/mqdefault.jpg").arg(id));
        }
        row.insert(QStringLiteral("url"), QStringLiteral("https://www.youtube.com/watch?v=%1").arg(id));
        rows.append(row);
    };

    while (!reader.atEnd()) {
        reader.readNext();
        if (reader.isStartElement()) {
            const QString name = reader.name().toString();
            if (!inEntry) {
                // <title> before the first entry is the channel's own name: the
                // feed knows it, so a subscription whose title never arrived gets
                // one the first time it is fetched.
                if (name == QLatin1String("title"))
                    feedTitle = reader.readElementText().trimmed();
                else if (name == QLatin1String("entry")) {
                    inEntry = true;
                    entryHasTitle = false;
                    published = 0;
                    row.clear();
                }
                continue;
            }
            if (name == QLatin1String("videoId")) {
                row.insert(QStringLiteral("id"), reader.readElementText().trimmed());
            } else if (name == QLatin1String("title")) {
                row.insert(QStringLiteral("title"), reader.readElementText().trimmed());
                entryHasTitle = true;
            } else if (name == QLatin1String("published")) {
                const QDateTime stamp = QDateTime::fromString(reader.readElementText().trimmed(),
                                                             Qt::ISODate);
                published = stamp.isValid() ? stamp.toSecsSinceEpoch() : 0;
            } else if (name == QLatin1String("thumbnail")) {
                // media:thumbnail carries the picture; the Atom <link> does not.
                const QString url = reader.attributes().value(QStringLiteral("url")).toString();
                if (!url.isEmpty())
                    row.insert(QStringLiteral("thumbnail"), url);
            } else if (name == QLatin1String("statistics")) {
                // media:statistics: the feed's only view count, and it is exact.
                bool ok = false;
                const double views = reader.attributes().value(QStringLiteral("views")).toDouble(&ok);
                if (ok) {
                    row.insert(QStringLiteral("viewCount"), views);
                    row.insert(QStringLiteral("views"), Search::formatViews(views));
                }
            }
        } else if (reader.isEndElement() && reader.name() == QLatin1String("entry")) {
            if (inEntry)
                finish();
            inEntry = false;
        }
    }
    return rows;
}

void Feeds::refresh(const QVariantList &channels, bool force)
{
    const qint64 now = QDateTime::currentSecsSinceEpoch();
    m_queue.clear();
    for (const QVariant &value : channels) {
        const QVariantMap channel = value.toMap();
        const QString id = channel.value(QStringLiteral("id")).toString();
        if (id.isEmpty())
            continue;
        const auto it = m_cache.constFind(id);
        if (!force && it != m_cache.constEnd() && now - it->fetched < kTtlSeconds)
            continue;
        m_queue.append(id);
    }
    if (m_queue.isEmpty()) {
        rebuild();
        return;
    }
    emit busyChanged();
    fetchNext();
}

void Feeds::fetchNext()
{
    while (m_inFlight < kMaxInFlight && !m_queue.isEmpty()) {
        const QString channelId = m_queue.takeFirst();
        QNetworkRequest request{QUrl(feedUrlFor(channelId))};
        request.setTransferTimeout(kFeedTimeoutMs);
        QNetworkReply *reply = m_net.get(request);
        ++m_inFlight;
        connect(reply, &QNetworkReply::finished, this,
                [this, reply, channelId] { handleChannelReply(reply, channelId); });
    }
}

void Feeds::handleChannelReply(QNetworkReply *reply, const QString &channelId)
{
    reply->deleteLater();
    --m_inFlight;

    Cached cached = m_cache.value(channelId);
    if (reply->error() != QNetworkReply::NoError) {
        // A feed that cannot be read keeps whatever was cached: a stale list is a
        // better answer than an empty one, and the status line says why.
        emit failed(tr("could not read a channel feed (%1)").arg(reply->errorString()));
        fetchNext();
        if (!busy()) {
            rebuild();
            emit busyChanged();
        }
        return;
    }

    const QByteArray body = reply->readAll();
    cached.fetched = QDateTime::currentSecsSinceEpoch();
    const QVariantList rows = parse(body, channelId, cached.title);
    if (!rows.isEmpty()) {
        const QString name = rows.first().toMap().value(QStringLiteral("channel")).toString();
        cached.rows = rows;
        if (cached.title != name) {
            cached.title = name;
            // The feed names itself: a channel followed by id alone gets a name
            // here, and the status line stops quoting a UC id at the user.
            if (!name.isEmpty())
                emit titleLearned(channelId, name);
        }
    }
    m_cache.insert(channelId, cached);

    fetchNext();
    if (m_inFlight == 0 && m_queue.isEmpty()) {
        rebuild();
        emit busyChanged();
    }
}

void Feeds::rebuild()
{
    QVariantList merged;
    for (auto it = m_cache.constBegin(); it != m_cache.constEnd(); ++it)
        merged += it->rows;

    // Newest first across channels: the point of the list is what is new, and a
    // feed's own order is only per channel.
    std::sort(merged.begin(), merged.end(), [](const QVariant &a, const QVariant &b) {
        return a.toMap().value(QStringLiteral("publishedEpoch")).toDouble()
            > b.toMap().value(QStringLiteral("publishedEpoch")).toDouble();
    });
    while (merged.size() > kMaxVideos)
        merged.removeLast();

    m_videos = merged;
    emit changed();
}

void Feeds::addChannel(const QString &text)
{
    const QString id = Subscriptions::channelIdFrom(text);
    if (!id.isEmpty()) {
        emit channelResolved(id, QString());
        return;
    }

    QString url = text.trimmed();
    if (url.isEmpty())
        return;
    if (url.startsWith(QLatin1Char('@')))
        url = QStringLiteral("https://www.youtube.com/") + url;
    else if (!url.startsWith(QStringLiteral("http")))
        url = QStringLiteral("https://www.youtube.com/@") + url;

    // One listing reply is all it takes: the channel's id sits in it. Cookies are
    // irrelevant here (a public channel page), so none are passed.
    m_lookupOutput.clear();
    Restart::process(m_lookup, m_ytdlp,
                     {QStringLiteral("--flat-playlist"), QStringLiteral("--playlist-end"),
                      QStringLiteral("1"), QStringLiteral("-J"), QStringLiteral("--no-warnings"),
                      url},
                     QStringLiteral("the channel lookup"));
    emit busyChanged();
}
