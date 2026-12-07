#pragma once

#include <QHash>
#include <QNetworkAccessManager>
#include <QObject>
#include <QProcess>
#include <QString>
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

public:
    explicit Feeds(QObject *parent = nullptr, const QString &ytdlpBinary = {});
    ~Feeds() override;

    QVariantList videos() const { return m_videos; }
    bool busy() const;

    // How long a channel's feed is reused before it is fetched again. Opening the
    // pane more often than this costs nothing; R forces it.
    static constexpr int kTtlSeconds = 600;
    // A merged list nobody scrolls past; the store keeps every channel, the list
    // keeps what can be reached.
    static constexpr int kMaxVideos = 200;

    // One feed reply to the app's row maps. Static and pure, so it is tested
    // against the reply saved in tests/fixtures with no network at all.
    static QVariantList parse(const QByteArray &xml, const QString &channelId,
                              const QString &channelTitle, qint64 now = 0);
    static QString feedUrlFor(const QString &channelId);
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

    QNetworkAccessManager m_net;
    QHash<QString, Cached> m_cache;
    QStringList m_queue;
    int m_inFlight = 0;
    QVariantList m_videos;

    QString m_ytdlp;
    QProcess m_lookup;
    QByteArray m_lookupOutput;
};
