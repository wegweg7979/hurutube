# hurutube

![hurutube](assets/hurutube-wordmark.png)

A small YouTube player: search, watch, no Shorts, no subscriptions feed imposed
on you, no algorithm. The video plays in mpv with GPU decode (VA-API); the
hurutube window is a browser and a remote control.

Shorts are blocked structurally, not filtered after the fact: search reads
YouTube's inner API, where Shorts arrive in their own renderer and are never
read into the list, channel listings come from the `/videos` tab, and a pasted
`/shorts/…` link is refused outright.

## What it needs at runtime

- **Qt 6** (Core, Gui, Qml, Quick, QuickControls2, Network)
- **mpv** — the playback engine, driven over its JSON IPC socket
- **yt-dlp** — resolves stream URLs ahead of playback (and lists channels)
- `vainfo` (optional) — tells the app which codecs your GPU can decode in
  hardware, so `codec = auto` can ask YouTube for a stream the GPU can
  actually decode

On Fedora: `dnf install mpv yt-dlp qt6-qtbase qt6-qtdeclarative qt6-qtwayland`
(the distro yt-dlp is also what the cookie refresher uses; see below).

## Building

```sh
# Fedora: cmake gcc-c++ qt6-qtbase-devel qt6-qtdeclarative-devel
./bin/build          # configure + build into build/
./bin/test           # build, then run the test suite offscreen
cmake --install build --prefix /usr/local   # optional
```

## Using it

- Type a search phrase, a video/channel/playlist URL, a bare video id, or an
  `@handle`. Enter plays the highlighted row; Space plays/pauses; arrows seek
  10 s. Press `?` in the window for the full key list.
- Playback is pre-resolved in the background (the highlighted row and the two
  after it, one at a time), so most plays start from a direct stream URL in
  about a second rather than paying for a fresh extraction in mpv.
- `S` follows the channel behind the highlighted row; `Ctrl+S` (or the
  Channels button) opens the channel popup — follow/unfollow any channel,
  refetch feeds, or **Sync from YouTube** to add-only import the channels your
  account follows. The app then opens on "New from your channels".
- `Ctrl+H` is your watch history with resume positions. `W` opens the current
  video in your browser (the way past YouTube's bot wall). `V` cycles the
  codec preference for the session; `N` toggles autoplay-next.

Headless, for scripts:

```sh
hurutube --search "kdenlive tutorial"        # text results (--json for JSON)
hurutube --search cats --json
hurutube --history                           # what you have watched
hurutube --status                            # mpv/yt-dlp/VA-API/codec/cookies
hurutube "https://www.youtube.com/watch?v=…" # open a link directly
hurutube --no-window <phrase-or-link>        # same, positionally
```

(`--search`/`--history`/`--status`/`--help`/`--version` never need a display.)

## Configuration

`~/.config/hurutube/config.toml` — flat `key = value` lines, read-only to the
app (it never writes this file). All keys are optional:

| Key | Values | Meaning |
|---|---|---|
| `codec` | `auto` (default), `avc`, `vp9`, `av1` | Which codec to ask YouTube for. `auto` follows what VA-API says this GPU decodes (H.264 where that's the only hardware path); anything unrecognised means `auto`. |
| `autoplay` | `on`/`off` (default off) | Whether a finished video starts the next row. Unknown/misspelled keeps the default. |
| `cookies_file` | path | A Netscape cookies file to resolve with (`--cookies`). |
| `cookies_from` | browser spec | A browser to read cookies from (`--cookies-from-browser`). |
| `cookies_refresh_days` | number (default 7, `0` = never) | Re-export the cookies file at startup when its export stamp is older than this. |
| `fetch_pot` | `on`/`off` (default off) | Ask yt-dlp for a PO token (`fetch_pot=always`); only useful with a token provider installed. |

Resolving precedence when nothing is named: a cookies file that actually
carries a session (`~/.cache/hurutube/cookies.txt`), then Firefox, then that
file anyway, then another player's `cookies_from`. With nothing found the app
is an anonymous client — `--status` and the window's status line always say
which session (if any) is really in use. Anonymous works; age-gated and
members-only videos will not.

To write/refresh the cookies file from the browser you are signed in to (the
distro yt-dlp can read the keyring; the app itself resolves with the file):

```sh
bin/refresh-cookies.sh            # Brave-Origin on this image; see the script
bin/refresh-cookies.sh firefox
```

State lives beside itself under `~/.local/state/hurutube/`
(`history.json`, `resolves.json`, `subscriptions.json`, `feeds.json`), written
atomically.

## Notes

- The packaged build is `rpm/hurutube.spec` (COPR). `bin/spec-sources`
  re-pins the tarball hash after a version bump/tag.
- Tests are fixture-driven (`tests/fixtures/` holds real captured payloads)
  and run offline: `./bin/test`.
