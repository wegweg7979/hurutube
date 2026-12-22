#include "feeds.h"

#include "restartprocess.h"
#include "search.h"
#include "subscriptions.h"

#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QSaveFile>
#include <QStandardPaths>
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

Feeds::Feeds(QObject *parent, const QString &ytdlpBinary, const QString &cachePath)
    : QObject(parent),
      m_path(cachePath.isEmpty()
                 // Beside history.json and subscriptions.json: the feeds are this
                 // app's own state, and keeping them means an open shows the last
                 // known list immediately instead of an empty window.
                 ? QStandardPaths::writableLocation(QStandardPaths::GenericStateLocation)
                       + QStringLiteral("/hurutube/feeds.json")
                 : cachePath),
      m_ytdlp(ytdlpBinary.isEmpty() ? QStringLiteral("yt-dlp") : ytdlpBinary)
{
    // The one place yt-dlp is involved in subscriptions: a handle carries no
    // channel id, and a feed URL cannot be built without one.
    connect(&m_lookup, &QProcess::readyReadStandardOutput, this, [this] {
        m_lookupOutput += m_lookup.readAllStandardOutput();
    });
    connect(&m_lookup, &QProcess::errorOccurred, this, [this](QProcess::ProcessError error) {
        if (error == QProcess::FailedToStart) {
            // No finished() follows a failed start: report it here rather
            // than leaving `busy` set until the timeout.
            m_lookupTimeout.stop();
            emit busyChanged();
            emit failed(tr("could not look that channel up"));
        }
    });
    m_lookupTimeout.setSingleShot(true);
    connect(&m_lookupTimeout, &QTimer::timeout, this, [this] {
        if (m_lookup.state() != QProcess::NotRunning)
            m_lookup.kill();   // its finished() reports the failure, once
        else {
            emit busyChanged();
            emit failed(tr("could not look that channel up"));
        }
    });
    connect(&m_lookup, QOverload<int, QProcess::ExitStatus>::of(&QProcess::finished), this,
            [this](int code, QProcess::ExitStatus status) {
                m_lookupTimeout.stop();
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
    load();
}

Feeds::~Feeds()
{
    // The same trap Player and Search carry: ~QProcess waits for the process it is
    // destroying and that wait emits finished(), whose handler would touch members
    // this destructor has already begun tearing down.
    m_lookup.disconnect();
    // The network half of the same trap, which this class used to miss:
    // in-flight replies are owned by m_net and still connected to `this`
    // while members are being destroyed, so a finished() delivered during
    // teardown would run handleChannelReply() on a partial object.
    for (QNetworkReply *reply : m_net.findChildren<QNetworkReply*>()) {
        reply->disconnect(this);
        reply->abort();
    }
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
                          const QString &channelTitle, qint64 now, QString *feedName)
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
        // The delegate *requires* `views` (VideoDelegate.qml): an entry with
        // no media:statistics must get the empty default here, or the row
        // fails to be created at all ("Required property views was not
        // initialized") -- the same shape the `seconds` fix in search.cpp
        // already hit once.
        if (!row.contains(QStringLiteral("views")))
            row.insert(QStringLiteral("views"), QString());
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
    if (feedName)
        *feedName = feedTitle;
    return rows;
}

void Feeds::refresh(const QVariantList &channels, bool force)
{
    // What is followed right now decides what the list may show (see rebuild()).
    // Subscriptions carry plain channel ids; anything else is not a channel.
    m_wanted.clear();
    for (const QVariant &channel : channels) {
        const QString id = Subscriptions::channelIdFrom(
            channel.toMap().value(QStringLiteral("id")).toString());
        if (!id.isEmpty())
            m_wanted.insert(id);
    }

    QHash<QString, qint64> fetchedAt;
    fetchedAt.reserve(m_cache.size());
    for (auto it = m_cache.constBegin(); it != m_cache.constEnd(); ++it)
        fetchedAt.insert(it.key(), it->fetched);

    // A forced refresh is the user asking for everything; an ordinary one is a
    // slice, oldest-checked first (see kRefreshBudget).
    m_queue = pickForRefresh(channels, fetchedAt, force, force ? 0 : kRefreshBudget);
    if (m_queue.isEmpty()) {
        rebuild();
        return;
    }
    emit busyChanged();
    fetchNext();
}

QStringList Feeds::pickForRefresh(const QVariantList &channels,
                                  const QHash<QString, qint64> &fetchedAt,
                                  bool force, int budget, qint64 now)
{
    const qint64 reference = now > 0 ? now : QDateTime::currentSecsSinceEpoch();
    QStringList stale;
    for (const QVariant &value : channels) {
        const QString id = value.toMap().value(QStringLiteral("id")).toString();
        if (id.isEmpty())
            continue;
        const qint64 at = fetchedAt.value(id, 0);
        // Fresh enough to reuse -- unless this is a forced sweep.
        if (!force && at > 0 && reference - at < kTtlSeconds)
            continue;
        stale.append(id);
    }
    // Never-fetched (0) first, then the least recently read: repeated opens cover
    // the whole set, and no channel can be starved by the budget.
    std::sort(stale.begin(), stale.end(), [&fetchedAt](const QString &a, const QString &b) {
        return fetchedAt.value(a, 0) < fetchedAt.value(b, 0);
    });
    if (budget > 0 && stale.size() > budget)
        stale = stale.mid(0, budget);
    return stale;
}

QVariantMap Feeds::parseCache(const QByteArray &json)
{
    const QJsonObject root = QJsonDocument::fromJson(json).object();
    return root.value(QStringLiteral("channels")).toObject().toVariantMap();
}

QByteArray Feeds::serializeCache(const QVariantMap &channels)
{
    QJsonObject root;
    root.insert(QStringLiteral("version"), 1);
    root.insert(QStringLiteral("channels"), QJsonObject::fromVariantMap(channels));
    return QJsonDocument(root).toJson(QJsonDocument::Compact);
}

void Feeds::load()
{
    QFile file(m_path);
    if (!file.exists() || !file.open(QIODevice::ReadOnly))
        return;
    const QVariantMap channels = parseCache(file.readAll());
    for (auto it = channels.constBegin(); it != channels.constEnd(); ++it) {
        const QVariantMap entry = it.value().toMap();
        Cached cached;
        cached.fetched = qint64(entry.value(QStringLiteral("fetched")).toDouble());
        cached.title = entry.value(QStringLiteral("title")).toString();
        for (const QVariant &row : entry.value(QStringLiteral("rows")).toList()) {
            QVariantMap map = row.toMap();
            // A row without an id or a URL cannot be played: drop it here rather
            // than hand the list something that does nothing.
            const QString rowId = map.value(QStringLiteral("id")).toString();
            if (rowId.size() != kIdLength)
                continue;
            // Backfill the delegate's required keys on rows cached by an
            // older build (views/url above): a missing required property
            // means the row is never created.
            if (!map.contains(QStringLiteral("views")))
                map.insert(QStringLiteral("views"), QString());
            if (map.value(QStringLiteral("url")).toString().isEmpty())
                map.insert(QStringLiteral("url"),
                           QStringLiteral("https://www.youtube.com/watch?v=%1").arg(rowId));
            cached.rows.append(map);
        }
        // Kept even when it has no rows: see the note in handleChannelReply.
        m_cache.insert(it.key(), cached);
    }
    if (!m_cache.isEmpty())
        rebuild();
}

void Feeds::save()
{
    if (m_path.isEmpty())
        return;
    QVariantMap channels;
    for (auto it = m_cache.constBegin(); it != m_cache.constEnd(); ++it) {
        QVariantMap entry;
        entry.insert(QStringLiteral("fetched"), double(it->fetched));
        entry.insert(QStringLiteral("title"), it->title);
        entry.insert(QStringLiteral("rows"), it->rows);
        channels.insert(it.key(), entry);
    }
    QDir().mkpath(QFileInfo(m_path).absolutePath());
    QSaveFile file(m_path);
    if (!file.open(QIODevice::WriteOnly)) {
        qWarning("feeds: cannot write %s", qPrintable(m_path));
        return;
    }
    file.write(serializeCache(channels));
    if (!file.commit())
        qWarning("feeds: cannot commit %s", qPrintable(m_path));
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
    QString name;
    const QVariantList rows = parse(body, channelId, cached.title, 0, &name);
    if (!rows.isEmpty())
        cached.rows = rows;
    if (!name.isEmpty() && cached.title != name) {
        cached.title = name;
        // The feed names itself: a channel followed by id alone gets a name here,
        // and the status line stops quoting a UC id at the user.
        emit titleLearned(channelId, name);
    }
    // Cached even with no rows: "read" is a fact about the fetch, not about the
    // channel having anything to list. A channel that never posts must keep its
    // stamp or it is re-fetched on every single open, at the budget's expense.
    m_cache.insert(channelId, cached);

    fetchNext();
    // One changed() per reply, not one wait for the slowest channel: a feed
    // timeout is 15 s, so holding the whole list back for the last answer is a
    // visible stall even though the earlier feeds are already in hand (the same
    // reason the status line counts channels read as they arrive).
    rebuild();
    if (m_inFlight == 0 && m_queue.isEmpty()) {
        // One write per refresh, not one per channel: the cache is the list that
        // will greet the next open.
        save();
    }
    emit busyChanged();
}

void Feeds::rebuild()
{
    // A cache-shaped view of m_cache, so merge() is one pure function the tests can
    // call with a made-up cache and the same code the app runs.
    QVariantMap byChannel;
    for (auto it = m_cache.constBegin(); it != m_cache.constEnd(); ++it) {
        QVariantMap entry;
        entry.insert(QStringLiteral("rows"), it->rows);
        byChannel.insert(it.key(), entry);
    }
    m_videos = merge(byChannel, m_wanted, kMaxVideos);
    emit changed();
}

QVariantList Feeds::merge(const QVariantMap &cache, const QSet<QString> &wanted, int limit)
{
    QVariantList merged;
    for (auto it = cache.constBegin(); it != cache.constEnd(); ++it) {
        // A cached channel that is no longer followed is not shown: its rows stay
        // in the cache (re-following is then instant) but not in the list.
        if (!wanted.isEmpty() && !wanted.contains(it.key()))
            continue;
        const QVariantMap entry = it.value().toMap();
        merged += entry.value(QStringLiteral("rows")).toList();
    }

    // Newest first across channels: the point of the list is what is new, and a
    // feed's own order is only per channel.
    std::sort(merged.begin(), merged.end(), [](const QVariant &a, const QVariant &b) {
        return a.toMap().value(QStringLiteral("publishedEpoch")).toDouble()
            > b.toMap().value(QStringLiteral("publishedEpoch")).toDouble();
    });
    while (limit > 0 && merged.size() > limit)
        merged.removeLast();
    return merged;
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
    m_lookupTimeout.start(30000);
    emit busyChanged();
}
