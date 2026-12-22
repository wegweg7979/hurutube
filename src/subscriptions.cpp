#include "subscriptions.h"

#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QRegularExpression>
#include <QSaveFile>
#include <QStandardPaths>
#include <QUrl>
#include <QUrlQuery>

namespace {

// A channel id is "UC" plus 22 characters. Stated once, so the store, the feed
// reader and the tests cannot disagree about what an id is.
constexpr int kChannelIdLength = 24;

}  // namespace

Subscriptions::Subscriptions(const QString &filePath, QObject *parent)
    : QObject(parent),
      m_path(filePath.isEmpty()
                 // GenericStateLocation, like history.json: flat under the app
                 // name, not under an organization directory.
                 ? QStandardPaths::writableLocation(QStandardPaths::GenericStateLocation)
                       + QStringLiteral("/hurutube/subscriptions.json")
                 : filePath)
{
    load();
}

QVariantList Subscriptions::parse(const QByteArray &json)
{
    const QJsonObject root = QJsonDocument::fromJson(json).object();
    const QJsonArray array = root.value(QStringLiteral("entries")).toArray();
    QVariantList entries;
    for (const QJsonValue &value : array) {
        const QVariantMap row = value.toObject().toVariantMap();
        // A row whose id is not a channel id cannot build a feed URL: drop it
        // rather than carry an entry nothing can use.
        if (channelIdFrom(row.value(QStringLiteral("id")).toString()).isEmpty())
            continue;
        entries.append(row);
    }
    return entries;
}

QByteArray Subscriptions::serialize(const QVariantList &entries, qint64 lastLook)
{
    QJsonArray array;
    for (const QVariant &value : entries)
        array.append(QJsonObject::fromVariantMap(value.toMap()));
    QJsonObject root;
    root.insert(QStringLiteral("version"), 1);
    root.insert(QStringLiteral("lastLook"), double(lastLook));
    root.insert(QStringLiteral("entries"), array);
    return QJsonDocument(root).toJson(QJsonDocument::Indented);
}

QString Subscriptions::channelIdFrom(const QString &text)
{
    const QString trimmed = text.trimmed();
    // Charset as well as shape: the regex path below has always checked it,
    // and without it here "UC" + any 22 punctuation marks passed as a
    // channel id and got persisted as a subscription nothing could fetch.
    const auto isChannelId = [](const QString &candidate) {
        if (candidate.size() != kChannelIdLength || !candidate.startsWith(QStringLiteral("UC")))
            return false;
        for (const QChar c : candidate) {
            const ushort u = c.unicode();
            const bool letter = (u >= 'A' && u <= 'Z') || (u >= 'a' && u <= 'z');
            const bool digit = u >= '0' && u <= '9';
            if (!letter && !digit && c != QLatin1Char('-') && c != QLatin1Char('_'))
                return false;
        }
        return true;
    };
    if (isChannelId(trimmed))
        return trimmed;

    // ?channel_id=UC… is what a feed URL and many share links carry, and
    // /channel/UC… is what a channel page uses. Both are a channel id in plain
    // sight, so neither needs a lookup.
    const QString id = QUrlQuery(QUrl(trimmed).query()).queryItemValue(QStringLiteral("channel_id"));
    if (isChannelId(id))
        return id;

    static const QRegularExpression pathId(QStringLiteral(R"(/channel/(UC[A-Za-z0-9_-]{22}))"));
    const QRegularExpressionMatch match = pathId.match(trimmed);
    if (match.hasMatch())
        return match.captured(1);
    return {};
}

void Subscriptions::load()
{
    QFile file(m_path);
    if (!file.exists() || !file.open(QIODevice::ReadOnly)) {
        // Nothing to follow yet is a working state, not a failure.
        return;
    }
    const QByteArray json = file.readAll();
    m_entries = parse(json);
    m_lastLook = qint64(QJsonDocument::fromJson(json).object()
                            .value(QStringLiteral("lastLook"))
                            .toDouble());
    emit changed();
}

void Subscriptions::save()
{
    QDir().mkpath(QFileInfo(m_path).absolutePath());
    // QSaveFile writes beside the target and renames: an interrupted write leaves
    // the previous list intact instead of half a file.
    QSaveFile file(m_path);
    if (!file.open(QIODevice::WriteOnly)) {
        qWarning("subscriptions: cannot write %s", qPrintable(m_path));
        return;
    }
    file.write(serialize(m_entries, m_lastLook));
    if (!file.commit())
        qWarning("subscriptions: cannot commit %s", qPrintable(m_path));
}

bool Subscriptions::contains(const QString &id) const
{
    for (const QVariant &value : m_entries) {
        if (value.toMap().value(QStringLiteral("id")).toString() == id)
            return true;
    }
    return false;
}

bool Subscriptions::add(const QString &id, const QString &title)
{
    const QString channelId = channelIdFrom(id);
    if (channelId.isEmpty() || contains(channelId))
        return false;

    QVariantMap entry;
    entry.insert(QStringLiteral("id"), channelId);
    // A title may arrive later (the feed names itself); an empty one is still a
    // usable subscription, so the row shows the id until the first refresh.
    entry.insert(QStringLiteral("title"), title.trimmed());
    entry.insert(QStringLiteral("added"), double(QDateTime::currentSecsSinceEpoch()));
    m_entries.prepend(entry);
    save();
    emit changed();
    return true;
}

void Subscriptions::setTitle(const QString &id, const QString &title)
{
    const QString learned = title.trimmed();
    if (learned.isEmpty())
        return;
    for (int i = 0; i < m_entries.size(); ++i) {
        QVariantMap entry = m_entries.at(i).toMap();
        if (entry.value(QStringLiteral("id")).toString() != id)
            continue;
        if (entry.value(QStringLiteral("title")).toString() == learned)
            return;
        entry.insert(QStringLiteral("title"), learned);
        m_entries[i] = entry;
        save();
        emit changed();
        return;
    }
}

void Subscriptions::remove(const QString &id)
{
    for (int i = 0; i < m_entries.size(); ++i) {
        if (m_entries.at(i).toMap().value(QStringLiteral("id")).toString() != id)
            continue;
        m_entries.removeAt(i);
        save();
        emit changed();
        return;
    }
}

void Subscriptions::clear()
{
    if (m_entries.isEmpty())
        return;
    m_entries.clear();
    save();
    emit changed();
}

void Subscriptions::markSeen()
{
    const qint64 now = QDateTime::currentSecsSinceEpoch();
    if (now == m_lastLook)
        return;
    m_lastLook = now;
    save();
    emit changed();
}
