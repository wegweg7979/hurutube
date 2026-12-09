#include "config.h"

#include <QDir>
#include <QFile>
#include <QRegularExpression>

namespace Config {

QString path()
{
    return QDir::homePath() + QStringLiteral("/.config/hurutube/config.toml");
}

QString read(const QString &key)
{
    return readFrom(path(), key);
}

QString readFrom(const QString &filePath, const QString &key)
{
    QFile file(filePath);
    if (!file.open(QIODevice::ReadOnly | QIODevice::Text))
        return {};

    // `key = value`, optionally quoted, optionally followed by a comment. A value
    // that needs a `#` inside it must be quoted, which is how a cookies file path
    // containing a hash survives.
    const QRegularExpression re(QStringLiteral(R"re(^\s*%1\s*=\s*(.*?)\s*(?:#.*)?$)re")
                                    .arg(QRegularExpression::escape(key)));
    while (!file.atEnd()) {
        const auto match = re.match(QString::fromUtf8(file.readLine()));
        if (!match.hasMatch())
            continue;
        QString value = match.captured(1).trimmed();
        if (value.size() >= 2 && value.startsWith(QLatin1Char('"')) && value.endsWith(QLatin1Char('"')))
            value = value.mid(1, value.size() - 2);
        return value;
    }
    return {};
}

bool flag(const QString &key, bool fallback)
{
    return flagFrom(path(), key, fallback);
}

bool flagFrom(const QString &filePath, const QString &key, bool fallback)
{
    const QString value = readFrom(filePath, key).toLower();
    if (value == QLatin1String("on") || value == QLatin1String("true")
        || value == QLatin1String("yes") || value == QLatin1String("1"))
        return true;
    if (value == QLatin1String("off") || value == QLatin1String("false")
        || value == QLatin1String("no") || value == QLatin1String("0"))
        return false;
    return fallback;
}

int number(const QString &key, int fallback)
{
    return numberFrom(path(), key, fallback);
}

int numberFrom(const QString &filePath, const QString &key, int fallback)
{
    const QString value = readFrom(filePath, key);
    if (value.isEmpty())
        return fallback;
    bool ok = false;
    const int parsed = value.toInt(&ok);
    return ok ? parsed : fallback;
}

}  // namespace Config
