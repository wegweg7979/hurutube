#pragma once

#include <QObject>
#include <QString>
#include <QVariantList>

// Which channels the app follows, and when the user last looked at them.
//
// A plain JSON file beside the history and the resolve cache
// (~/.local/state/hurutube/subscriptions.json), written atomically -- this one the
// user creates by subscribing, so unlike config.toml it is ours to write.
//
// It holds only what a feed URL needs: the channel id (a video feed is
// `feeds/videos.xml?channel_id=UC…`) and the title to show. Everything else comes
// from the feed itself, so there is no state to keep in sync.
class Subscriptions : public QObject {
    Q_OBJECT
    Q_PROPERTY(QVariantList entries READ entries NOTIFY changed)
    Q_PROPERTY(int count READ count NOTIFY changed)
    Q_PROPERTY(double lastLook READ lastLook NOTIFY changed)

public:
    // The path is injectable so the tests need no real home directory.
    explicit Subscriptions(const QString &filePath = {}, QObject *parent = nullptr);

    QVariantList entries() const { return m_entries; }
    int count() const { return m_entries.size(); }
    // When the user last opened the subscriptions pane. "New" is measured from
    // here, which is why looking is an event the store has to know about.
    double lastLook() const { return double(m_lastLook); }

    // Pure, so the file format is tested without touching a file.
    static QVariantList parse(const QByteArray &json);
    static QByteArray serialize(const QVariantList &entries, qint64 lastLook);
    // The channel id in everything the user can paste or type: a bare `UC…`, a
    // /channel/UC… URL, or a URL carrying ?channel_id=UC…. A handle (`@name`) has
    // no id in it and comes back empty -- that one needs a lookup (feeds.cpp).
    static QString channelIdFrom(const QString &text);

    Q_INVOKABLE bool contains(const QString &id) const;
    // Follows `id`. Returns false when the id is not a channel id, or when the
    // channel was already followed (an existing row keeps its title).
    Q_INVOKABLE bool add(const QString &id, const QString &title);
    // A feed names its own channel: this is how a subscription made from a bare id
    // stops showing that id. Silent when the title is unchanged.
    Q_INVOKABLE void setTitle(const QString &id, const QString &title);
    Q_INVOKABLE void remove(const QString &id);
    Q_INVOKABLE void clear();
    // Called when the pane closes: everything published before now stops being
    // new, which is what the next open will measure against.
    Q_INVOKABLE void markSeen();

signals:
    void changed();

private:
    void load();
    void save();

    QString m_path;
    QVariantList m_entries;
    qint64 m_lastLook = 0;
};
