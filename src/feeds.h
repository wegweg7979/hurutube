#pragma once

#include <QHash>
#include <QNetworkAccessManager>
#include <QObject>
#include <QProcess>
#include <QSet>
#include <QString>
#include <QTimer>
#include <QVariantList>

class QNetworkReply;

// New videos from the channels the user follows, read from YouTube's own Atom
// feeds (`feeds/videos.xml?channel_id=UC…`).
//
// Why feeds rather than the inner API: a feed needs no key, no cookies and no
// client version to rotate, and it is 27 KB per channel. It is a LIST source, not
// a stream source -- every row it produces is an ordinary watch URL, so playing one
// goes through the same resolve/probe/ladder path as a search result.
//
// What a feed cannot tell us, and therefore never invents: duration and live
// status. Those stay blank until the video is played (the resolve fills duration
// from the cache). Ordering is by the feed's own `published` time.
class Feeds : public QObject {
    Q_OBJECT
    Q_PROPERTY(QVariantList videos READ videos NOTIFY changed)
    Q_PROPERTY(bool busy READ busy NOTIFY busyChanged)
    // How many of the followed channels this app has a feed for: with a budget the
    // list is always a little behind the full set, and the status line says so.
    Q_PROPERTY(int channelsRead READ channelsRead NOTIFY changed)

public:
    // `cachePath` is injectable so the tests need no real state directory.
    explicit Feeds(QObject *parent = nullptr, const QString &ytdlpBinary = {},
                   const QString &cachePath = {});
    ~Feeds() override;

    QVariantList videos() const { return m_videos; }
    bool busy() const;
    int channelsRead() const { return m_cache.size(); }

    // How long a channel's feed is reused before it is fetched again. Opening the
    // pane more often than this costs nothing; R forces it.
    static constexpr int kTtlSeconds = 600;
    // A merged list nobody scrolls past; the store keeps every channel, the list
    // keeps what can be reached.
    static constexpr int kMaxVideos = 200;
    // How many feeds one ordinary open fetches. With a hundred subscriptions a full
    // sweep is 100 requests for a list that only shows the newest 200 videos, so the
    // budget walks the channels oldest-first instead: every open tops up a slice,
    // several opens cover everything, and R still forces a full sweep.
    static constexpr int kRefreshBudget = 12;

    // One feed reply to the app's row maps. Static and pure, so it is tested
    // against the reply saved in tests/fixtures with no network at all.
    // `feedName` (optional) receives the channel's own <title>, which a feed with no
    // entries still carries -- the only way a channel that never posts learns its
    // name.
    static QVariantList parse(const QByteArray &xml, const QString &channelId,
                              const QString &channelTitle, qint64 now = 0,
                              QString *feedName = nullptr);
    static QString feedUrlFor(const QString &channelId);
    // Which channels one refresh should fetch, oldest-checked first, capped at
    // `budget` (0 = no cap). Pure, so the budget rule is tested without a network.
    static QStringList pickForRefresh(const QVariantList &channels,
                                      const QHash<QString, qint64> &fetchedAt,
                                      bool force, int budget, qint64 now = 0);
    // The on-disk shape of the cache: { id: {fetched, title, rows:[…]} }.
    static QVariantMap parseCache(const QByteArray &json);
    static QByteArray serializeCache(const QVariantMap &channels);
    // The list a cache produces for a given set of followed channels: newest first
    // across channels, capped. Pure, so "an unfollowed channel stops being shown"
    // is testable without a network. An EMPTY `wanted` means the app has not been
    // told yet (startup, before the first refresh) and shows everything cached.
    static QVariantList merge(const QVariantMap &cache, const QSet<QString> &wanted,
                              int limit);
    // "3 hours ago" from a feed's ISO 8601 stamp. Pure.
    static QString relativeFrom(qint64 epoch, qint64 now = 0);

    // Fetches what is missing or stale, at most three at a time.
    Q_INVOKABLE void refresh(const QVariantList &channels, bool force = false);
    // Follows whatever the user typed: a channel id, a channel URL, or a handle
    // (@name / a bare name), which needs one yt-dlp lookup to learn its id.
    Q_INVOKABLE void addChannel(const QString &text);

signals:
    void changed();
    void busyChanged();
    void failed(const QString &message);
    void channelResolved(const QString &id, const QString &title);
    // A feed told us what its channel is called: the store may have been following
    // it by id alone.
    void titleLearned(const QString &id, const QString &title);

private:
    struct Cached {
        qint64 fetched = 0;
        QString title;
        QVariantList rows;
    };

    void fetchNext();
    void handleChannelReply(QNetworkReply *reply, const QString &channelId);
    void rebuild();
    void load();
    void save();

    QNetworkAccessManager m_net;
    QString m_path;
    QHash<QString, Cached> m_cache;
    // The channels being followed right now. The cache outlives a subscription --
    // re-following a channel shows its videos at once -- but the list only ever
    // shows channels that are still followed, or unfollowing one would leave its
    // videos behind until the cache expired.
    QSet<QString> m_wanted;
    QStringList m_queue;
    int m_inFlight = 0;
    QVariantList m_videos;

    QString m_ytdlp;
    QProcess m_lookup;
    // A lookup that never answers must not hold `busy` forever.
    QTimer m_lookupTimeout;
    QByteArray m_lookupOutput;
};
