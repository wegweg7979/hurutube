#include "config.h"

#include <QDir>
#include <QFile>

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

    // `key = value`, optionally quoted, optionally followed by a comment.
    // Parsed structurally rather than by one regex: a quoted value may
    // contain `#` (a cookies path with a hash in it), which the old
    // `key\s*=\s*(.*?)\s*(?:#.*)?$` pattern truncated at the first `#`
    // despite its own comment claiming quoted hashes survived.
    while (!file.atEnd()) {
        QString line = QString::fromUtf8(file.readLine());
        // Leading space, then the key must follow exactly (so a longer key
        // that merely starts with this one never answers for it), then `=`.
        line = line.trimmed();
        if (line.isEmpty() || line.startsWith(QLatin1Char('#')) || !line.startsWith(key))
            continue;
        QString rest = line.mid(key.size()).trimmed();
        if (!rest.startsWith(QLatin1Char('=')))
            continue;
        rest = rest.mid(1).trimmed();

        if (!rest.isEmpty() && rest.at(0) == QLatin1Char('"')) {
            // Quoted: read to the closing quote (\" and \\ are escapes);
            // anything after it -- a comment, typically -- is not the value.
            QString value;
            for (int i = 1; i < rest.size(); ++i) {
                const QChar c = rest.at(i);
                if (c == QLatin1Char('\\') && i + 1 < rest.size()) {
                    const QChar next = rest.at(++i);
                    if (next == QLatin1Char('"') || next == QLatin1Char('\\'))
                        value += next;
                    else
                        value += QLatin1Char('\\') + next;
                    continue;
                }
                if (c == QLatin1Char('"'))
                    return value;
                value += c;
            }
            return value;   // unterminated quote: take what there is
        }

        // Bare value: a `#` starts the trailing comment.
        const int hash = rest.indexOf(QLatin1Char('#'));
        return (hash >= 0 ? rest.left(hash) : rest).trimmed();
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
