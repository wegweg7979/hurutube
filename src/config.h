#pragma once

#include <QString>

// hurutube's own settings: ~/.config/hurutube/config.toml, Omarchy-style flat
// `key = value` pairs with optional quotes.
//
// Read-only on purpose. The settings it holds are `cookies_file` and
// `cookies_from`, which are credentials-adjacent, so nothing here writes: a
// typo in a path must never be able to rewrite a line of that file.
namespace Config {

// ~/.config/hurutube/config.toml
QString path();

// The value for `key`, with surrounding quotes removed and any trailing comment
// dropped. Empty when the file or the key is missing. Never logs the value: this
// same file holds cookie settings.
QString read(const QString &key);

// The same read, against an arbitrary file -- used for another player's config,
// which is where a cookie setting can be inherited from when this app has none
// of its own.
QString readFrom(const QString &filePath, const QString &key);

// A true/false setting: `on`/`off`, `true`/`false`, `yes`/`no`, `1`/`0`, in any
// case. Anything else -- a missing key, a misspelling, a half-edited line --
// gives `fallback`, because a typo in a file nothing here can rewrite must never
// change what the app does (the rule codec.h applies to `codec`). `fallback` is
// what makes "absent" mean the default instead of "off".
bool flag(const QString &key, bool fallback);
bool flagFrom(const QString &filePath, const QString &key, bool fallback);

// A whole-number setting (`cookies_refresh_days = 7`). Anything that is not a
// number keeps `fallback`, for the same reason flagFrom does: this file cannot be
// rewritten, so a typo must not silently change behaviour. A NEGATIVE or 0 value is
// a number and is returned as written -- 0 is how "never refresh" is spelled.
int number(const QString &key, int fallback);
int numberFrom(const QString &filePath, const QString &key, int fallback);

}  // namespace Config
