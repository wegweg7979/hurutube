# hurutube.spec — a small YouTube player: search, watch, and no Shorts.
#
# hurutube (https://github.com/wegweg7979/hurutube, MIT) is a plain C++17
# CMake/Qt6 app: `bin/build` is the build, `pkgbuild/` the launcher entry and
# icon — the same shape as huruwave.spec and airgraph.spec in their own COPRs.
#
# COPR-safe: every dependency is a BuildRequires and the build needs no network.
# Playback happens in mpv, which resolves YouTube URLs through yt-dlp at
# *runtime*, which is why those are Requires and not BuildRequires.

# The release build produces no debug info, so an empty debuginfo subpackage
# would fail the build.
%global debug_package %{nil}

Name:           hurutube
Version:        0.1.19
Release:        1%{?dist}
Summary:        A small YouTube player: search, watch, and no Shorts

License:        MIT
URL:            https://github.com/wegweg7979/hurutube

# GitHub's tag archive unpacks to hurutube-<version>/. bin/spec-sources fetches
# it and rewrites hurutube.spec.sources with its sha256 — after the tag exists,
# which is why the hash is a step of its own and not part of the version bump.
Source0:        %{url}/archive/refs/tags/v%{version}/%{name}-%{version}.tar.gz

ExclusiveArch:  x86_64

BuildRequires:  cmake
BuildRequires:  gcc-c++
BuildRequires:  make
BuildRequires:  desktop-file-utils
# CMakeLists asks for Qt6 Core/Gui/Qml/Quick/QuickControls2/Network/Test. Qt Quick
# Controls — including the Material style the window sets — ships inside
# qt6-qtdeclarative on Fedora 44/45; there is no qt6-qtquickcontrols2 package any
# more. QtTest comes with qt6-qtbase-devel.
BuildRequires:  qt6-qtbase-devel
BuildRequires:  qt6-qtdeclarative-devel

# Runtime, not linked. mpv is the playback engine over its JSON IPC socket and it
# resolves YouTube URLs through yt-dlp itself, so both are hard requirements: the
# app is useless without them and neither is a build dependency. The Wayland
# platform plugin is not optional on a Hyprland-only image either.
Requires:       mpv
Requires:       yt-dlp
Requires:       qt6-qtbase
Requires:       qt6-qtdeclarative
Requires:       qt6-qtwayland

%description
hurutube searches YouTube, lists channels and playlists, and plays what you pick
in mpv — which decodes on the GPU through VA-API. The window itself is a browser
and a remote control; the video opens in mpv's own window, full screen when you
want it.

Shorts are blocked on purpose, and structurally: YouTube's own search API returns
Shorts in a renderer of their own, so they are never read into the list at all
rather than filtered out afterwards, and a /shorts/ link is refused instead of
played. Channel listings come from the /videos tab, which carries none either.

Everything else is deliberately absent — no download button, no thumbnail cache,
no Shorts. What was watched is remembered locally with its position, so the next
play resumes where you stopped. Channels can be followed in the app's own list
(public feeds; the account's subscriptions can be synced in, add-only), and
every path is also reachable from a shell (`hurutube --search …`, `--history`,
`--status`).

%prep
%autosetup -n %{name}-%{version}

%build
%cmake -DCMAKE_BUILD_TYPE=Release
%cmake_build

%install
install -D -m 0755 %{_vpath_builddir}/hurutube %{buildroot}%{_bindir}/hurutube
# The cookie refresher the app calls at startup: the distro's yt-dlp can read the
# login keyring, so the export cannot happen inside the app.
install -D -m 0755 bin/refresh-cookies.sh %{buildroot}%{_bindir}/hurutube-refresh-cookies
install -D -m 0644 pkgbuild/hurutube.svg \
  %{buildroot}%{_datadir}/icons/hicolor/scalable/apps/hurutube.svg
install -D -m 0644 pkgbuild/hurutube.desktop \
  %{buildroot}%{_datadir}/applications/hurutube.desktop

%check
desktop-file-validate %{buildroot}%{_datadir}/applications/hurutube.desktop
# Offscreen, no display, no audio device and no network — CMakeLists already pins
# QT_QPA_PLATFORM=offscreen on the test — so a release that fails its own tests
# does not publish.
%ctest

%files
%license LICENSE
%doc README.md
%{_bindir}/hurutube
%{_bindir}/hurutube-refresh-cookies
%{_datadir}/icons/hicolor/scalable/apps/hurutube.svg
%{_datadir}/applications/hurutube.desktop

%changelog
* Tue Dec 22 2026 wegweg7979 <diode-crumble-0h@icloud.com> - 0.1.19-1
- A review pass over the whole app, verified with build + tests (52 passed).
  The vainfo probe is now asynchronous -- it used to block startup for its
  full timeout when the driver was slow, and the answer is adopted when it
  lands, restarting the engine only if the effective codec changes. A crashed
  mpv engine restarts a bounded 3 times with backoff (budget reset on the
  first successful load), and a down engine revives on the next play instead
  of leaving playback dead until an app restart. A cache-fresh play cancels
  any play still waiting on the previous row's resolve, so a stale pending
  play can no longer hijack the video. Resolves now try cookies FIRST (they
  defeat YouTube's anonymous throttle) with the anonymous retry as fallback.
  One GUI instance per user (lock file in the runtime dir), SIGTERM/SIGINT
  quit through the event loop via a self-pipe, --version wired to the CMake
  project version, and --search is headless on its own.
- Search and feed listings no longer hold `busy` forever: a yt-dlp that
  cannot start or never finishes is reported and bounded (60s/30s), the
  blocking waitForStarted on the UI thread is gone, network requests carry
  15s transfer timeouts, and an empty search on stale API credentials retries
  once with fresh ones before concluding there are no results.
- The theme watcher was armed but never connected to its debounce, so a theme
  switch was only seen at the next app start; the hyprctl rounding poll is
  now asynchronous, and Theme's destructor disconnects its process first.
- Cookie handling is domain-safe: dot-boundary checks mean evilyoutube.com
  is not YouTube, in both the sync header and the session counting. The
  config parser is structural, so a quoted cookies_file value may contain
  '#'. Channel ids are charset-validated bare and in queries. Cached feed
  and history rows get their required views/url backfilled. The resolves
  cache cap now applies in memory too, and a future stamp no longer reads
  as fresh forever. ChannelSync frees its superseded replies.
- Every single-key shortcut now stands down while typing in ANY field (the
  Channels popup's follow field used to quit the app on Q and seek on the
  arrows), the history clear-confirm disarms when the pane closes, and the
  cookie jar is born 0600. cmake --install lays down the same four files as
  the spec. README and spec description rewritten to describe subscriptions,
  sync, and the headless modes.
* Wed Dec 09 2026 wegweg7979 <diode-crumble-0h@icloud.com> - 0.1.18-1
- The cookie refresh added in 0.1.17 was inert, and testing it on a real install
  showed why: yt-dlp REWRITES the file passed with --cookies when it exits (measured:
  the mtime moved and the file shrank as expired rows were dropped). Every resolve
  the app made advanced the jar's timestamp, so "older than cookies_refresh_days"
  effectively never came true while the app was in use.
- The helper now writes <jar>.exported after a real export, and the app ages the
  session by that stamp; an install from before the stamp falls back to the jar's age
  once. Verified both ways: a jar aged 30 days with a fresh stamp is left alone, a
  stamp aged 9 days is refreshed (214 cookies, 24 session).
- hurutube_tests 51 passed.
* Wed Dec 09 2026 wegweg7979 <diode-crumble-0h@icloud.com> - 0.1.17-1
- A stream that stops with more than a minute of media left is no longer treated
  as a finished video. Measured on other Qt clients (Red ADR-008, 2026-12-01):
  YouTube attests the CLIENT before it keeps serving media, and a client it stops
  trusting is cut off ~60 s in as a CLEAN end-file -- no 403, no dead link. The app
  now recognises that shape, drops the cached URL, re-resolves once WITH the session
  (identity is what was judged) and resumes where it stopped instead of at the top;
  if the second stream is cut too, the footer says it is the attestation check and
  points at W rather than looking like a video that ended.
- The session jar now refreshes itself. Session cookies rotate, and a jar handed to
  the app had gone a day stale; measured 2026-12-09, a real session was the
  difference between 403 on every anonymous retry and 206 on the same videos. At
  startup, if the jar is older than cookies_refresh_days (default 7, 0 = never), the
  app runs the packaged hurutube-refresh-cookies helper in the background and says
  what it got in the status line. The helper is the distro's yt-dlp reading the login
  keyring, which the standalone binary the app resolves with cannot do.
- Verified on this machine: a jar aged to 8 days was re-exported at startup (224
  cookies, 24 of them session) and the status line said so.
- hurutube_tests 51 passed.
* Wed Dec 09 2026 wegweg7979 <diode-crumble-0h@icloud.com> - 0.1.16-1
- The channel popup can read the account's own subscription list: Sync from YouTube
  fetches /feed/channels with the session and adds the channels this app does not
  follow yet. Add-only and one-way by design -- a channel unfollowed here keeps
  arriving from its public feed, so only the pill's x unfollows anything. Measured
  against the real account: 95 rows.
- The cookie status line no longer implies a sign-in it cannot see. A browser named
  by config.toml or found by the ladder used to print "browser cookies: firefox",
  which reads as signed in while nothing in the app reads a browser's own store;
  it now says the sign-in is not checked.
- bin/refresh-cookies.sh exports the session from the browser that is signed in. The
  distro's yt-dlp can read the keyring, the standalone build this app calls cannot,
  so the export happens once and the app resolves with --cookies afterwards.
  Measured 2026-12-09: two videos whose media URL answered 403 on every anonymous
  retry fetched 206 with a session jar, at the same minute.
- fetch_pot=always is available behind fetch_pot = on in config.toml, in the same
  --extractor-args as the client (yt-dlp takes per-extractor settings as one
  ;-separated list). It is off by default: with the PO token provider installed the
  result measured 7 of 8 videos either way, and a real session was what moved the
  same videos from 403 to 206.
- hurutube_tests 48 passed.
* Tue Dec 08 2026 wegweg7979 <diode-crumble-0h@icloud.com> - 0.1.15-1
- W opens the video in the browser, and a wall give-up says so. The wall is a property
  of the CLIENT, not of the video: measured 2026-12-08 on this machine, the same video
  was challenged in an official embed served from a loopback origin, in a fresh
  anonymous QtWebEngine profile on the first-party watch page, and by yt-dlp on every
  ladder rung -- while the signed-in browser played it. The one client YouTube trusts
  here is the browser, so it is the last rung.
- An embedded player cannot carry the session at all: Google refuses sign-in from an
  insecure origin ("browser insecure") and, from a QtWebEngine profile, answers that
  the browser or app may not be secure. That is why the footer now points at W instead
  of telling the user to export fresh cookies.
- hurutube_tests 46 passed.
* Tue Dec 08 2026 wegweg7979 <diode-crumble-0h@icloud.com> - 0.1.14-1
- The resolver walks its client ladder when the EXTRACTION fails, not only when a
  client hands back a URL that then answers 403. Measured over one evening: 27 of 27
  give-ups were "Sign in to confirm you're not a bot" on the default client, and
  tv_embedded was never asked -- the whole ladder existed for the other failure.
- A bot wall on the default client is remembered like a refused URL is, so later
  resolves in the same window start at tv_embedded instead of paying for the
  extraction that will refuse them.
- When every rung walls while signed in, the anonymous retry now asks the default
  client once instead of walking all four again: measured on c-UTow8uL9M, four extra
  extractions, all walled, while mpv's own extraction had already played the video.
- A give-up that was a wall while cookies were in play now says so in the footer:
  "every client refused, signed in and out: YouTube is challenging this session, so
  export fresh cookies from a private window". The reasons that are facts about the
  video (Video unavailable, Private video) do not walk the ladder at all.
- hurutube_tests 46 passed.
* Tue Dec 08 2026 wegweg7979 <diode-crumble-0h@icloud.com> - 0.1.13-1
- The channels popup is placed and sized against the window it opens in, not against
  its own content. A content-driven height (948 px under a 62 px header) is a popup
  Qt cannot place where it was asked to: measured, it clamped the popup to y=-452,
  above the top of the screen, and the y computed with mapToItem read 0 because that
  binding never re-evaluated after the button was laid out.
- It now opens at the header's own height, its right edge on the window's (16 px in
  from it), and its height is the room between the header and the status line -- so
  it hangs over the list and never over the transport's buttons. Measured on a
  1896x1016 window: popup 390x864 at (1490, 66), bottom 930 with the transport
  starting at 938, pill strip 686 px tall scrolling 1114 px of pills.
- Popup.availableHeight is a FINAL property of its own; the measurement this window
  passes in is windowRoom, because a QML property of the same name fails the whole
  component with "Cannot override FINAL property".
* Tue Dec 08 2026 wegweg7979 <diode-crumble-0h@icloud.com> - 0.1.12-1
- The separate subscriptions screen is gone. It was a full-window overlay that
  never took active focus, so the window's list kept the keyboard and its own hover
  handlers kept lighting rows behind the pane: Up/Down/Enter acted on the list
  underneath, hover highlighted it, and a double click played whatever row happened
  to be at those coordinates ("the wrong video"). The videos a channel posts are
  already the main list ("New from your channels"), so the only thing that needed a
  surface of its own was the SET of channels -- that is now a popup anchored to the
  header's Channels button (Ctrl+S), holding the follow field, one pill per channel
  with its own ×, and Refetch. It dismisses on click-away or Esc and covers nothing,
  so the list keeps working while it is open.
- Unfollowing from the keyboard: Delete on a highlighted row drops that row's
  channel, and its videos leave the list at once. The cached rows stay, so
  re-following the channel refetches nothing.
- The pill strip is capped at 200 px and scrolls. This machine follows 99 channels;
  a Flow of 99 pills is a 1400 px panel, and a popup taller than its window is not
  a popup.
* Tue Dec 08 2026 wegweg7979 <diode-crumble-0h@icloud.com> - 0.1.11-1
- A refused media URL is retried before the rung is charged. YouTube's refusal to
  the non-yt-dlp clients is usually "not yet", not "no": measured, 6 of 6 videos
  answered on the SAME url within four tries (403 403 403 200), so probing once and
  walking down the client ladder is what played 360p for videos that had a 1080p
  stream a second away. The probe now re-asks the same URL up to 3 times, ~1 s
  apart, on 401/403/429/network errors only - one retry budget per request, not per
  stage - and only 404/410 still charge the rung immediately.
- A manifest is followed to a segment before it counts as playable. Measured:
  web_embedded's HLS manifest answered HEAD 200 with ALL 39 of its segments
  answering 403, so the old single-HEAD probe passed it, mpv ended the load 2 s in
  with "avformat_open_input() failed", and the journal showed a successful resolve.
  The probe now GETs a playlist and HEADs its first segment, and tv_embedded sits
  ahead of web_embedded in the ladder (itag 399/616 + audio 251, playing in mpv).
- A resolve failure says why. yt-dlp names the cause on stderr ("Sign in to confirm
  you're not a bot", "This video is unavailable") and nothing was reading it, so the
  footer said "no reason given" while the answer was right there. The cause is now
  journaled with the last client and the cookies flag, shown in the footer, used as
  the end-file error fallback, and followed by ONE re-resolve 10 s later before the
  run stops - one bot-check window otherwise stopped a whole autoplay run.
- The mpv end-file error is logged for every failed load, with the host and whether
  the load was a retry; before, the engine was silent by construction
  (--really-quiet) and an end-file with reason=error said nothing.
- The subscriptions list opens from the header ("Channels (N)") and each channel is
  a pill with its own ×, so opening it and unfollowing never depend on knowing a key
  or on a channel having posted something. Unfollowing drops that channel's rows
  from the list immediately; the cached rows stay, so re-following refetches nothing.
* Mon Dec 07 2026 wegweg7979 <diode-crumble-0h@icloud.com> - 0.1.10-1
- Every network request owns its own answer. A second search -- two quick Enters,
  or a search while the API credentials were still being fetched -- overwrote the
  one reply pointer both handlers read, so one reply was killed unread (measured:
  one of two searches silently produced nothing) and the other leaked; a handler
  could also read a pointer that was already null. The older request is now
  aborted and forgotten, its handler can no longer run, and the newest question
  wins: measured, two different searches give exactly one answer, under the newer
  heading. A channel or playlist listing stopped by the next one had the same
  shape one level down -- its exit was reported as the new request's failure
  ("could not list Channel videos", then the 60 rows it was about to produce) --
  so the process now records which listing it was started for, the rule player.cpp
  already applies to resolves.
- Quitting while a search was in flight no longer crashes. ~Search aborted its
  reply and called deleteLater() from the destructor, the exact call ~Player was
  rewritten to avoid: measured SIGSEGV inside QObject::deleteLater from
  Search::~Search, core dumped, on the first instance. It disconnects, aborts and
  drops the pointer now.
- The transport clock is updated once a second instead of once a frame. mpv
  reports time-pos per frame (measured 61 a second on a 60 fps video) and every
  one was parsed and re-emitted to the window for a clock that prints whole
  seconds; measured 61.3 reports/s at the socket against 1.03 emits/s in the
  window. The full-precision position is still what history records.
- history.json is not rewritten for a position that has not moved. The window
  saves the position every five seconds, and a paused video kept rewriting the
  file -- and re-emitting changed() to every list bound to it -- for as long as it
  stayed open.
- The home list fills in as the feeds land, one update per reply, instead of once
  at the end of the batch: with a 15 s feed timeout the old shape held the whole
  list back for the slowest channel. Measured over 12 real subscriptions: 12
  updates in 350 ms, 15 to 174 videos, one cache write. Because that makes the
  refill run per reply, it keeps the selected row and the scroll position instead
  of pulling the list back to the top.
* Thu Dec 03 2026 wegweg7979 <diode-crumble-0h@icloud.com> - 0.1.9-1
- Autoplay is a toggle instead of a rule. A video that reached its end always
  started the next row with no way to stop it; now N, or the footer's Autoplay
  button, turns that off for the session, and `autoplay = false` in
  config.toml makes off the startup state. The key is optional and read-only
  like `codec` (config.toml also holds cookie settings), so an absent,
  misspelled or half-edited line keeps the default rather than quietly queueing
  a session. With it off the status line says the video finished, because an
  idle window after a video ends is otherwise indistinguishable from a hang.
- The header's cycling flavour words are set in HuruPixel, the hurunagus pixel
  face, at 16px -- the face's stems are eighths of an em, so 16 draws them a
  solid 2px where the rest of the header's 12px would grey the line out on half
  pixels. The family is resolved from the font database at startup and falls
  back to the shell font where the face is not installed, so a COPR install on
  another machine still reads normally.
* Wed Dec 02 2026 wegweg7979 <diode-crumble-0h@icloud.com> - 0.1.8-1
- The wordmark no longer drifts across the header. It trailed a search field
  that absorbed the row's slack, so its position followed the cycling flavour
  line's changing length every 4.2 s -- the branding slid left and right while
  the phrases ticked over. The field now has a fixed (fractional) width and a
  flexible spacer takes the slack, so the wordmark stays put at the end of the
  search and the flavour line sits beside the help button, both steady.
* Wed Nov 25 2026 wegweg7979 <diode-crumble-0h@icloud.com> - 0.1.6-1
- Loading no longer depends on the app racing itself. With no cached direct URL,
  playing handed mpv the plain YouTube URL while our own background resolve for the
  same row was still running: two full extractions of one video, throttling each
  other. Measured in the app: 60.9 s to a first picture with three yt-dlp processes
  alive at once; now 8.8 s with one extraction, and 1.1 s when the URL is cached.
- Resolved direct URLs are kept in ~/.local/state/hurutube/resolves.json
  (90-minute TTL, capped at 200, written atomically, cleared when the codec
  preference changes because those URLs belong to a codec), so a replay -- or the
  first play after a restart -- skips the resolve entirely.
- The row being viewed and the next two are resolved in the background, one at a
  time: three concurrent extractions measured 73 s each against 8 s alone.
- The footer reports "resolving..." while a play waits for its resolve, and
  stopping playback cancels a pending play rather than letting it start late.
* Wed Nov 25 2026 wegweg7979 <diode-crumble-0h@icloud.com> - 0.1.5-1
- The help screen carries the wordmark, compiled into the binary as a resource
  rather than read from a file beside it, so it cannot go missing in packaging.
- `auto` no longer takes the legacy Intel driver (i965) at its word: that driver
  serves pre-Skylake parts where an advertised VP9 decode is hybrid -- part of the
  work stays on the CPU -- so fully hardware H.264 is chosen instead. The two
  reasons are stated separately in --status and the footer: "only partly
  accelerated" when the newer codec is advertised, "decodes H.264 only" when it is
  not. Driver-derived, never a CPU-model table; iHD (Skylake and later) is
  untouched.
- Verified against real payloads: a capture from a Devil's Canyon (i5-4690K, i965,
  no VP9/AV1 advertised at all) and a constructed i965-with-VP9 one. 27 tests.
* Wed Nov 25 2026 wegweg7979 <diode-crumble-0h@icloud.com> - 0.1.4-1
- Ask for a codec this machine can actually decode. `codec = auto|avc|vp9|av1` in
  config.toml, and V cycles it for the session. `auto` is decided from VA-API's own
  profile list: a GPU that decodes H.264 and nothing newer (Haswell, Broadwell) now
  asks YouTube for H.264 instead of being handed AV1/VP9 to decode on the CPU --
  which looks like working playback while it drops frames. With no answer from the
  driver nothing is restricted and the app says so rather than guessing from a CPU
  model or a PCI id. Nothing is written back to config.toml (read-only on purpose).
- A codec preference is never a demand: every format expression ends in an
  unfiltered fallback, so a video with no stream in the wanted codec still plays.
- `--status` prints which codec will be asked for and why; the window footer shows
  it tersely, and "software" when a preference cannot be decoded in hardware here.
- A running engine that ignores SIGTERM is now killed rather than waited on, when
  the cookie source or the codec preference changes -- otherwise the app was left
  with no engine at all (measured once: a socket refusing connections while an mpv
  process still existed).
* Wed Nov 25 2026 wegweg7979 <diode-crumble-0h@icloud.com> - 0.1.3-1
- The list answers the mouse: a single click moves the selection, and a double
  click plays the row under the cursor. The previous double-click handler could
  never fire at all -- its MouseArea accepted no buttons -- and it played the
  highlighted row rather than the clicked one.
- `Space` acts on what is pointed at: when the highlighted row is not the video
  that is playing it starts that row, and when it is, it pauses or resumes. Before,
  Space paused whenever any file was loaded, so pressing it on another row paused
  the video that was already running.
- The playback engine is started AFTER the cookie source is set. setCookieSource()
  terminates a running engine when the source changes, and the engine used to start
  in the constructor -- so on a machine where a cookie source resolves (Firefox
  here), every launch killed the engine it had just started, and when mpv had not
  finished dying inside the wait the restart was skipped, leaving the app with an
  IPC socket that accepted no connections. Nothing needs an engine before the
  window is loaded, so the headless commands no longer start one either.
* Wed Nov 25 2026 wegweg7979 <diode-crumble-0h@icloud.com> - 0.1.2-1
- The YouTube session is now resolved rather than merely configured: an explicit
  `cookies_file` or `cookies_from`, then a cookies file that really carries a
  session, then Firefox, then another player's setting -- and the window and
  `--status` say what it can actually do ("signed in -- cookie file, 24 cookies,
  6 of them a session" against "no cookies -- anonymous search only").
- Cookies stay a FALLBACK, never the default, on measurement: a signed-in session
  offers fewer formats and a lower bitrate at every resolution (2160p 27987 to
  17174 kbps, 1080p 4534 to 816), the same throughput on the same stream, and
  about 3.5 s longer before playback starts. The "Premium" 1080p stream is not
  cookie-gated either -- the app's own selector picks it anonymously.
- Space plays the highlighted row as well as pausing and resuming it, and the
  arrow keys are ten seconds in the video window too: mpv's built-in bindings are
  five seconds and are the ones that fire while a video is up.
- A helper process that will not die no longer drops the request. Qt's `start()`
  on a process still reading Running does nothing but warn, which silently cost
  the pre-resolve (playback fell back to mpv's own extraction) or a listing;
  the request is now deferred until the process is really gone, and refusals are
  reported with a name.
* Tue Nov 24 2026 wegweg7979 <diode-crumble-0h@icloud.com> - 0.1.1-1
- The headless commands (`--status`, `--history`, `--search … --no-window`) no
  longer abort without a display. They constructed a QGuiApplication, which needs
  a platform plugin and core-dumps when there is none, so the packaged
  `hurutube --status` died in a container while working perfectly in a terminal
  on the desktop -- a terminal there still has a session, which is what hid it.
  The application class is now chosen from the arguments: the window needs
  QGuiApplication, everything else only QCoreApplication.
- `--history` prints and exits on its own, instead of silently doing nothing
  unless it was paired with --no-window.
* Tue Nov 24 2026 wegweg7979 <diode-crumble-0h@icloud.com> - 0.1.0-1
- First release: search through YouTube's inner API (sub-second, and Shorts are
  never read into the list because they arrive in their own renderer), channel
  and playlist listings through yt-dlp, and playback through mpv with VA-API
  hardware decode — measured on studiobox2, AV1 1080p decoded on the GPU.
- The selected row is pre-resolved, so playback starts in about a second instead
  of the ~18s a cold resolve inside the playback path costs.
- Resume with position, an audio-only mode, a watched list (Ctrl+H) and the
  headless commands for scripts and agents.
