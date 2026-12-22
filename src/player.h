#pragma once

#include <QHash>
#include <QJsonObject>
#include <QLocalSocket>
#include <QNetworkAccessManager>
#include <QObject>
#include <QProcess>
#include <QString>
#include <QTimer>

#include <functional>

#include "codec.h"
#include "resolves.h"

// Video playback, driven through mpv's JSON IPC socket.
//
// mpv is the engine on purpose: it resolves YouTube URLs through yt-dlp itself,
// it decodes through VA-API, and Qt Multimedia could do neither without a lot of
// glue (and linking libav). VIDEO lives in mpv's own window, not inside this app:
// embedding libmpv would mean linking mpv-libs and sharing the Qt Quick scene
// graph's GL context, for a window the user watches full screen anyway.
//
// THE FAST PATH is pre-resolution. Measured on studiobox2: letting mpv resolve a
// URL itself took 17.5 s to first frame, because that is yt-dlp extracting
// formats inside the playback path. Resolving the same URL ahead of time with
// `yt-dlp -g` and handing mpv the two direct URLs through loadfile's per-file
// options reached a picture in 0.9 s (yt-dlp itself still costs ~12 s, but it
// runs while the user is still reading the list). Note which form works: setting
// the `audio-file` property BEFORE loadfile attaches NO audio at all; the option
// only takes effect as part of the loadfile call.
//
// A pre-resolved URL is a googlevideo URL that expires (hours, per IP). If one
// dies mid-flight, the entry is dropped from the cache and the same video is
// retried once through the plain YouTube URL, which is slow but always correct.
class Player : public QObject {
    Q_OBJECT
    Q_PROPERTY(bool playing READ playing NOTIFY stateChanged)
    Q_PROPERTY(bool paused READ paused NOTIFY stateChanged)
    Q_PROPERTY(double position READ position NOTIFY positionChanged)
    Q_PROPERTY(double duration READ duration NOTIFY durationChanged)
    Q_PROPERTY(int volume READ volume WRITE setVolume NOTIFY volumeChanged)
    Q_PROPERTY(QString mediaTitle READ mediaTitle NOTIFY mediaTitleChanged)
    Q_PROPERTY(QString lastError READ lastError NOTIFY lastErrorChanged)
    // What the engine is really decoding with: "vaapi" is hardware, anything
    // else is software, and the window says so rather than assuming.
    Q_PROPERTY(QString hwdec READ hwdec NOTIFY hwdecChanged)
    Q_PROPERTY(QString videoDescription READ videoDescription NOTIFY videoChanged)
    // True when this video needed the cookies to resolve -- an anonymous attempt
    // had already failed. Reported because "it only played signed in" is worth
    // knowing, and because claiming it from the configuration rather than from
    // what happened would be a guess.
    Q_PROPERTY(bool usedCookies READ usedCookies NOTIFY usedCookiesChanged)
    Q_PROPERTY(bool audioOnly READ audioOnly WRITE setAudioOnly NOTIFY audioOnlyChanged)
    Q_PROPERTY(bool ready READ ready NOTIFY stateChanged)
    // What codec will be asked for, and why -- from VA-API's own answer about this
    // machine, never from an assumption about its generation.
    Q_PROPERTY(QString codecStatus READ codecStatus NOTIFY codecChanged)
    // The same thing in a few words, for the footer.
    Q_PROPERTY(QString codecSummary READ codecSummary NOTIFY codecChanged)
    // True while a play is WAITING for its own resolve. The footer says so: a wait
    // the user can see is not the same as a hang.
    Q_PROPERTY(bool resolving READ resolving NOTIFY resolvingChanged)

public:
    explicit Player(QObject *parent = nullptr, const QString &mpvBinary = {},
                    const QString &socketPath = {});
    ~Player() override;

    bool playing() const { return m_playing; }
    bool paused() const { return m_paused; }
    double position() const { return m_position; }
    double duration() const { return m_duration; }
    int volume() const { return m_volume; }
    QString mediaTitle() const { return m_mediaTitle; }
    QString lastError() const { return m_lastError; }
    QString hwdec() const { return m_hwdec; }
    QString videoDescription() const { return m_videoDescription; }
    bool usedCookies() const { return m_usedCookies; }
    bool audioOnly() const { return m_audioOnly; }
    bool ready() const { return m_ready; }
    QString codecStatus() const { return Codec::describe(m_codec, m_capability); }
    QString codecSummary() const { return Codec::summary(m_codec, m_capability); }

    // A stream that stops with more than a minute of media left did not finish.
    // Measured by other Qt clients (Red ADR-008, 2026-12-01) and consistent with
    // this app's own wall notes: YouTube attests the CLIENT before it keeps serving
    // media, and a client it stops trusting is cut off about a minute in -- a clean
    // end-file, not a 403 and not a dead link. Pure, so the rule is tested without an
    // engine.
    static bool endedEarly(double position, double duration);

    void setVolume(int volume);
    Q_INVOKABLE void setVolumeFromQml(int volume) { setVolume(volume); }

    void setCookieSource(const QString &cookiesFile, const QString &cookiesFromBrowser);
    Q_INVOKABLE void setCookieSourceQml(const QString &cookiesFile, const QString &cookiesFromBrowser)
    {
        setCookieSource(cookiesFile, cookiesFromBrowser);
    }

    // Haswell and Broadwell decode H.264 in hardware and nothing newer, so on
    // those machines the plain `bestvideo` (AV1 or VP9) silently decodes on the
    // CPU. `codec = auto` reads that from VA-API; an explicit preference overrides
    // it, and V in the window cycles it for the session. Nothing is written back
    // to config.toml, which is read-only on purpose (config.h).
    void setCodecPreference(Codec::Preference preference);
    Q_INVOKABLE void cycleCodec();
    Q_INVOKABLE QString codecName() const
    {
        return Codec::name(Codec::effective(m_codec, m_capability));
    }

    // The engine is started by the app, never by the constructor. main() sets the
    // cookie source first, and setCookieSource() terminates the engine when the
    // source changes -- so starting in the constructor meant every launch WITH a
    // cookie source killed the engine it had just started, and when mpv had not
    // finished dying inside the wait, the restart was skipped by the guard: the
    // app then had no engine at all (measured: a socket that refuses connections
    // while an mpv process still existed). Nothing needs an engine before the
    // window is loaded, so the start belongs here.
    void start();

    // `title` becomes mpv's window title, which for a direct stream URL would
    // otherwise be a googlevideo URL.
    Q_INVOKABLE void play(const QString &url, double startSeconds, const QString &title);
    // Resolve in the background so the slow half overlaps the browsing. Safe to
    // call on every selection change: an in-flight resolve for another URL is
    // abandoned -- unless a play is waiting on it.
    Q_INVOKABLE void presolve(const QString &url);
    // The same, for the rows the user is about to move to: they are resolved one
    // at a time, in order, because extractions that overlap are ~9x slower each
    // (measured: 8 s alone, 73 s with three running).
    Q_INVOKABLE void presolveSoon(const QStringList &urls);
    bool resolving() const { return m_awaitingPlay; }
    // Forget a cached resolve (the row is gone, or playback of it failed).
    Q_INVOKABLE void forget(const QString &url);

    Q_INVOKABLE void togglePause();
    Q_INVOKABLE void pause();
    Q_INVOKABLE void resume();
    Q_INVOKABLE void stop();

    // The wall's last rung: the browser the user already watches YouTube in. False
    // when there is nothing to open (no current and no recently refused URL).
    Q_INVOKABLE bool openInBrowser();
    Q_INVOKABLE void seekAbsolute(double seconds);
    Q_INVOKABLE void seekRelative(double seconds);
    Q_INVOKABLE void toggleFullscreen();
    void setAudioOnly(bool audioOnly);

signals:
    void stateChanged();
    void positionChanged();
    void durationChanged();
    void volumeChanged();
    void mediaTitleChanged();
    void lastErrorChanged();
    void hwdecChanged();
    void videoChanged();
    void usedCookiesChanged();
    void audioOnlyChanged();
    void codecChanged();
    void resolvingChanged();
    // Playback of the current entry ran to its end (reason=eof). What that means
    // is the window's decision: it starts the next row unless autoplay is off.
    void finished();
    // The engine exited because the user closed its window. `wasPlaying` says
    // whether that interrupted a video or just ended one, and the position and
    // duration ride along because this is the last moment they are known.
    void engineClosed(bool wasPlaying, double position, double duration);
    void started();
    // The background resolve finished: `ok` says whether a fast start is ready.
    void resolved(const QString &url, bool ok);

private:
    // The test asserts the ladder's shape: it is configuration, not state, so it
    // needs no public surface.
    friend class HurutubeTests;
    void startEngine();
    // Terminate a *running* engine and start a fresh one with the new command line.
    // The wait is not cosmetic: if mpv has not finished dying inside it,
    // startEngine() refuses to start a second one and the app is left with no
    // engine at all -- measured once, and the socket then refused connections while
    // an mpv process still existed. A process that outlives SIGTERM is killed
    // rather than waited on forever.
    void restartRunningEngine();
    void send(const QJsonArray &command, bool withRequestId = true);
    void flushPending();
    void handleLine(const QByteArray &line);
    void handleProperty(int id, const QJsonValue &value);
    void setError(const QString &message);
    // The end of a stream that was cut off: forget the URL, re-resolve once with
    // the session (identity is what was judged) and resume where it stopped.
    void handleCutShort();
    void observe(int id, const QString &property);
    void connectSocket();
    void handleEngineExit(int code, QProcess::ExitStatus status);
    // A VA-API probe answer landed (asynchronously): adopt it, and if it
    // changes the effective codec, drop the cache and restart the engine.
    void applyCapability(const Codec::Capability &capability);
    void updateVideoDescription();
    void stopStaleEngines();
    QString formatSelector() const;
    void replayWithoutCache(const QString &url, double start, const QString &title);
    // The one place a resolve is started, so play() and presolve() cannot drift.
    void startResolve(const QString &url, bool withCookies);
    // Load a resolved entry straight into the engine: the ~1 s path.
    void playResolved(const Resolves::Entry &entry);
    // Resolve the next queued row, unless a play is waiting for its own.
    void resolveNextInQueue();
    // Give up on our own resolve and let mpv extract it instead. Kills the
    // resolve FIRST, so this never becomes the two-extractions case it fixes.
    void fallBackToMpv();

    // yt-dlp's arguments for ONE resolve attempt. When a cookie source exists
    // the FIRST attempt uses it -- cookies defeat YouTube's throttle of
    // anonymous streams (a throttled node cut the audio stream at ~1.6 MB on
    // this machine while the signed session played at full speed). One
    // anonymous retry is kept because signing in can also make YouTube serve
    // no formats at all to the clients yt-dlp uses (measured: 37 formats
    // anonymously against 0 signed in), so cookies-first, anonymous-second is
    // never the dead path either way.
    //
    // `client` is one rung of clientLadder(); empty means yt-dlp's default
    // client. The client matters because the URL a resolve prints is not proof
    // it can be fetched: see clientLadder().
    QStringList resolveArguments(const QString &url, bool withCookies,
                                 const QString &client) const;

    // Which yt-dlp clients to try, in order, for ONE resolve. A resolved URL is a
    // claim, not a fact: YouTube refuses the default (web) client's media URLs to
    // anything that is not yt-dlp -- measured 2026-12-07, mpv, ffmpeg and curl all
    // got 403 with and without the session cookies, while yt-dlp's own downloader
    // fetched the same video at full speed -- so hurutube would resolve, hand mpv a
    // dead URL, and show nothing at all. The ladder is quality-first (the default
    // client still gives separate video+audio) and falls back to clients whose
    // URLs ARE fetchable: tv_embedded (progressive 1080p pair, measured playing in
    // mpv), web_embedded (1080p, often an HLS manifest -- the probe follows it to a
    // segment, because the manifest is served even when every segment is refused)
    // and tv_simply (360p, the last resort).
    static QStringList clientLadder();
    // The ladder in the order one resolve should try it: the default client first
    // while it works (it is the only rung with separate video+audio), and pushed
    // down while it is being refused. Pure, so the reordering is testable.
    static QStringList ladderFor(bool defaultRefusedRecently);

    // Is this yt-dlp failure a wall that belongs to ONE client (or to being signed
    // in at all), rather than a fact about the video? Only those are worth another
    // rung; "Video unavailable" or "Private video" would burn four extractions to
    // learn the same thing four times.
    static bool clientWall(const QString &resolverText);
    // How long a refusal of the default client outlives the video it was measured
    // on: long enough to save the wasted extraction, short enough to notice when
    // YouTube lets go again.
    static constexpr int kRefusalMemorySeconds = 600;

    // Starts the resolve of `url` at the first rung with the cookies state given.
    void startClient(const QString &url);
    // One HEAD request: is this URL actually fetchable? A refusal moves the resolve
    // to the next rung instead of to a dead player, and a refusal of the DEFAULT
    // client is remembered for a while: if YouTube is saying no to rung 0 for every
    // video (measured: 35 of 35 in five minutes), starting there again next time
    // only buys a wasted extraction.
    void probeResolved(const QString &url, const Resolves::Entry &entry);
    // A resolved HLS manifest: fetch the playlist and ask its first segment, because
    // the manifest itself is served even when every segment under it is refused
    // (measured: 200 on the manifest, 403 on all 39 segments, and mpv then died two
    // seconds in -- which is what "it will not play" looked like).
    void probePlaylist(const QString &url);
    // The segment the playlist named: the thing mpv would really open.
    void probeSegment(const QString &url, const QString &segment);
    // This rung's URL cannot be fetched: charge it, remember a default-client
    // refusal, and walk to the next rung.
    void refuseRung(const QString &url, const QString &why);
    // A refusal with retries left: ask the SAME url again a second later, because a
    // freshly minted URL is often not servable yet (see the measurement in
    // player.cpp). Only a refusal that survives the budget charges the rung.
    void probeRetryOrRefuse(const QString &url, const QString &why, bool retryable);
    // The probe said yes: cache it, and start it if a play is waiting.
    void acceptResolved(const Resolves::Entry &entry);
    // Out of rungs (and of the anonymous retry): hand the URL to mpv.
    void giveUpResolving(const QString &url);

    bool hasCookieSource() const
    {
        return !m_cookiesFile.isEmpty() || !m_cookiesFromBrowser.isEmpty();
    }
    void setUsedCookies(bool used);

    QString m_mpv;
    QString m_socketPath;
    QString m_cookiesFile;
    QString m_cookiesFromBrowser;
    QProcess m_process;
    QLocalSocket m_socket;
    QByteArray m_buffer;
    // Commands issued before the socket is up (a URL passed on the command line
    // is played immediately, long before mpv has finished starting) are queued
    // here instead of being written into a closed device and lost.
    QList<QByteArray> m_pending;
    QTimer m_reconnect;
    int m_nextRequestId = 100;
    bool m_observed = false;
    bool m_ready = false;
    bool m_shuttingDown = false;
    // True once start() has been called: a setter that restarts the engine
    // must not START one before that (main sets cookie/codec first, and an
    // engine started by the setter is the 0.1.3 bug all over again), but
    // after it, a down engine is revived instead of left down.
    bool m_started = false;
    // Bounded restarts after a non-clean engine exit (see handleEngineExit).
    int m_engineRestartAttempts = 0;
    QTimer m_engineRestart;
    // The one-shot vainfo probe, asynchronous: see the ctor.
    QProcess m_vainfo;
    QByteArray m_engineError;

    QProcess m_resolve;
    QByteArray m_resolveOutput;
    // The URL the app is currently working on, and the URL the RUNNING process was
    // started for. They differ for as long as it takes to stop a previous resolve:
    // a presolve killed because a row was clicked must not have its exit delivered
    // as that row's answer (measured consequence: the cookie retry burned for
    // nothing and the play dropped onto mpv's slow extraction; on a clean exit the
    // same mix-up would cache the old video's stream under the new URL).
    QString m_resolving;
    QString m_resolveOwner;
    // Set while the app itself stops a resolve: its exit says nothing about the
    // request that is now waiting, so it is not an answer to anything.
    bool m_discardedResolve = false;
    // Which rung of clientLadder() the resolve in flight is on, the ladder it
    // actually walks, the rung that produced the URL being probed, and when the
    // default client was last refused (0 = not refused).
    int m_clientStep = 0;
    QStringList m_ladder;
    QString m_clientInFlight;
    qint64 m_defaultRefusedAt = 0;
    // The fetchability check between a resolve and a play (see clientLadder()).
    QNetworkAccessManager m_probe;
    QNetworkReply *m_probeReply = nullptr;
    QString m_probeUrl;
    // A refused probe is retried on the SAME url before the rung is charged: a URL
    // minted seconds ago is often not servable yet (measured 403 403 403 200), and
    // giving up on the first refusal is what played 360p for a 1080p video.
    QTimer m_probeRetry;
    std::function<void()> m_probeRetryAction;
    int m_probeAttempts = 0;
    static constexpr int kProbeAttempts = 3;
    static constexpr int kProbeRetryMs = 1000;
    // Which rung produced the URL under the probe: only the default client's
    // refusals are worth remembering (see kRefusalMemorySeconds).
    QString m_probeClient;
    Resolves::Entry m_probeEntry;
    // Direct URLs, now kept across runs: a fresh entry turns a 7-31 s resolve into
    // a 1 s start, and history replays are the common case (resolves.cpp).
    Resolves m_cache;
    // A play that is waiting for the resolve of its own URL. This is what stops
    // the app extracting the same video twice at once (measured: 23.5 s against
    // 7 s for one extraction): mpv is only handed the plain URL if our own
    // resolve FAILS, and then only after it has been killed.
    struct PendingPlay {
        QString url;
    } m_pendingPlay;
    bool m_awaitingPlay = false;
    // Rows to resolve after the current one, one at a time and in order.
    QStringList m_presolveQueue;
    // Safety net: a resolve that never returns must not hang playback forever.
    QTimer m_playTimeout;
    // The entry currently loaded, so a failed direct URL can be retried the slow
    // way exactly once.
    QString m_currentUrl;
    QString m_currentTitle;
    double m_currentStart = 0;
    bool m_retried = false;
    // The resolver's own words, kept from the give-up to the failure that follows:
    // yt-dlp names the cause ("Sign in to confirm you're not a bot") and nothing else
    // does -- mpv fails a plain watch URL without saying anything.
    QString m_resolveError;
    QString m_lastResolveError;
    // One delayed second attempt at a resolve YouTube refused outright (the
    // bot-check window lasts seconds). Spent once per video, so a dead video still
    // stops the run instead of looping.
    QTimer m_resolveRetry;
    QString m_resolveRetryFor;
    static constexpr int kResolveRetryMs = 10000;
    // True when the resolve in flight ran WITH the cookies. It is what tells
    // the failure path "try anonymous now" (when a source exists) and what gets
    // stamped into the cached entry so the app reports which session actually
    // played -- a cookie-first video whose anonymous retry succeeded reads as
    // anonymous, and one that only played signed in reads as signed in.
    bool m_cookieRetryTried = false;
    // A wall seen while the session's cookies were in use, for THIS resolve: the
    // give-up message needs it after the anonymous retry has already cleared
    // m_cookieRetryTried.
    bool m_wallWhileSignedIn = false;

    bool m_playing = false;
    bool m_paused = false;
    bool m_audioOnly = false;
    double m_position = 0;
    double m_duration = 0;
    // The whole second last handed to the window. mpv reports time-pos once per
    // frame, and the only thing that shows it is the transport clock, which prints
    // whole seconds -- so the emit is coalesced onto the visible second instead of
    // the frame (-1 = nothing emitted yet, so the first report after a start always
    // goes out).
    int m_emittedSecond = -1;
    int m_volume = 100;
    QString m_mediaTitle;
    QString m_lastError;
    QString m_hwdec;
    // What this machine can decode in hardware, asked once at startup, plus the
    // preference in force. Together they decide the yt-dlp format expression.
    Codec::Preference m_codec = Codec::Preference::Auto;
    Codec::Capability m_capability;
    bool m_usedCookies = false;
    QString m_videoDescription;
    QString m_videoFormat;
    int m_videoWidth = 0;
    int m_videoHeight = 0;
};
