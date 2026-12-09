#pragma once

#include <QNetworkAccessManager>
#include <QObject>
#include <QString>
#include <QVariantList>

class QNetworkReply;

// The user's own subscription list, read once from YouTube's `/feed/channels`
// page with the signed-in session.
//
// Why this exists at all: hurutube's subscriptions are its own file, filled by
// hand (`S` on a row, or the popup's field). That is fine for a few channels and
// hopeless for a hundred, so this reads the list the account already has. It is
// deliberately ONE-WAY and add-only: nothing is ever unfollowed here, because the
// app's set and the account's set are allowed to differ (a channel unfollowed on
// YouTube keeps arriving from its public RSS feed, and only the popup's × is a
// statement that the user wants it gone).
//
// It needs a real session: `/feed/channels` answers the SIGN-IN page without one.
// A cookies FILE is the only source it can use -- the app has no way to read a
// browser's own store (see bin/refresh-cookies.sh).
class ChannelSync : public QObject {
    Q_OBJECT
    Q_PROPERTY(bool busy READ busy NOTIFY busyChanged)

public:
    explicit ChannelSync(QObject *parent = nullptr);
    ~ChannelSync() override;

    bool busy() const { return m_busy; }

    // `Cookie: …` from a Netscape cookies file: only the YouTube/Google domains,
    // nothing expired, one value per name. Empty when the file has no session,
    // which is what turns "sync" into an honest error instead of a sign-in page.
    static QByteArray cookieHeaderFor(const QString &cookiesFile, qint64 now = 0);
    // The channel rows in a `/feed/channels` page, as [{id, title}]. Pure and
    // static, so the shape of YouTube's answer is tested with no network.
    // Scanning rather than JSON-parsing is deliberate: the blob is ~1.5 MB and the
    // only thing wanted from it is the pair that sits together in every
    // `channelRenderer`.
    static QVariantList parse(const QByteArray &html);

    Q_INVOKABLE void sync(const QString &cookiesFile);

signals:
    void found(const QVariantList &channels);
    void failed(const QString &message);
    void busyChanged();

private:
    void handleReply(QNetworkReply *reply);
    void setBusy(bool busy);

    QNetworkAccessManager m_net;
    QNetworkReply *m_reply = nullptr;
    bool m_busy = false;
};
