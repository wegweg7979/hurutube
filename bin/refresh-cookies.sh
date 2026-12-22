#!/bin/bash
set -euo pipefail

# The jar holds live session cookies. umask 077 from the start, so the file
# yt-dlp creates below (after the mktemp file is removed) is born 0600
# rather than briefly world-readable while it is counted and moved.
umask 077

# Refresh the cookies file hurutube reads (~/.cache/hurutube/cookies.txt) from the
# browser that is actually signed in.
#
# Why this is a script and not something the app does: hurutube reads a Netscape
# cookie FILE and hands it to yt-dlp with --cookies. It cannot read a Chromium
# profile itself -- those cookies are encrypted with the login keyring, and the
# standalone yt-dlp the app calls is built without `secretstorage`, so
# `--cookies-from-browser brave` fails there with "secretstorage not available".
# The distro's own yt-dlp HAS secretstorage, so it reads the keyring once, writes
# the jar, and the standalone binary resolves with that jar afterwards.
#
# A session is what stops YouTube answering 403 to the media URL: measured
# 2026-12-09, two videos refused anonymously on every retry fetched 206 the moment
# this file carried real SID cookies.
#
# Usage:
#   bin/refresh-cookies.sh                          # Brave-Origin, the default here
#   bin/refresh-cookies.sh firefox                  # the browser yt-dlp calls it
#   bin/refresh-cookies.sh "brave+gnomekeyring:$HOME/.config/BraveSoftware/Brave-Origin/Default"
#   HURUTUBE_COOKIES_DEST=/tmp/ck.txt bin/refresh-cookies.sh
#
# Refreshing while hurutube runs is fine: the next resolve reads the new file.

dest="${HURUTUBE_COOKIES_DEST:-$HOME/.cache/hurutube/cookies.txt}"
source_spec="${1:-brave+gnomekeyring:$HOME/.config/BraveSoftware/Brave-Origin/Default}"

# yt-dlp with secretstorage. The rpm is asked for by absolute path so `mise` shims
# and ~/.local/bin cannot answer instead; anything else falls back to $PATH.
reader=""
for candidate in "${HURUTUBE_YTDLP:-}" /usr/bin/yt-dlp yt-dlp; do
    [ -n "$candidate" ] || continue
    command -v "$candidate" >/dev/null 2>&1 || continue
    reader="$candidate"
    break
done
[ -n "$reader" ] || { echo "refresh-cookies: no yt-dlp found" >&2; exit 1; }

tmp="$(mktemp --suffix=.txt)"
# yt-dlp READS --cookies before it writes it, so an existing empty file is refused
# ("does not look like a Netscape format cookies file"). The path must not exist.
rm -f "$tmp"
trap 'rm -f "$tmp"' EXIT

# The keyring lives behind the session bus; without this the reader answers
# "Environment variable DBUS_SESSION_BUS_ADDRESS is unset".
export DBUS_SESSION_BUS_ADDRESS="${DBUS_SESSION_BUS_ADDRESS:-unix:path=/run/user/$(id -u)/bus}"

# The export is a side effect of asking yt-dlp to use the browser: --cookies writes
# the jar before extraction is attempted. It usually exits non-zero anyway (an older
# yt-dlp then fails to extract the probe video -- "No video formats found"), so the
# result is judged by what landed in the file, not by the exit code.
"$reader" --cookies-from-browser "$source_spec" --cookies "$tmp" \
    --skip-download --simulate "https://www.youtube.com/watch?v=jNQXAC9IVRw" \
    >/dev/null 2>&1 || true

[ -s "$tmp" ] || { echo "refresh-cookies: $reader wrote nothing for '$source_spec'" >&2; exit 1; }

# Count by NAME, never by value: what matters is whether a session cookie is in
# there, because a visitor-only jar reads as "signed in" while every restricted
# video still fails.
total=0
session=0
session_names=" SID SSID HSID SAPISID __Secure-1PSID __Secure-3PSID "
while IFS=$'\t' read -r _domain _flag _path _secure _expiry name _value; do
    case "$name" in ''|\#*) continue ;; esac
    total=$((total + 1))
    case "$session_names" in *" $name "*) session=$((session + 1)) ;; esac
done < <(grep -v '^# ' "$tmp" || true)

if [ "$session" -eq 0 ]; then
    echo "refresh-cookies: $total cookies, none of them a session — is '$source_spec' signed in?" >&2
    exit 1
fi

mkdir -p "$(dirname "$dest")"
chmod 600 "$tmp"
mv -f "$tmp" "$dest"
trap - EXIT
# A stamp of its own, because the jar's own mtime is useless as an age: every
# resolve the app makes passes --cookies, and yt-dlp REWRITES that file when it
# exits (measured: mtime moves and the file shrinks as expired rows are dropped).
# This file is touched only by a real export, so it is what "how old is this
# session" means.
date +%s > "$dest.exported" 2>/dev/null || true
chmod 600 "$dest.exported" 2>/dev/null || true
echo "refresh-cookies: $dest — $total cookies, $session of them a session"
