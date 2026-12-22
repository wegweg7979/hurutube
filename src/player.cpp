#include "player.h"

#include "config.h"
#include "restartprocess.h"

#include <QCoreApplication>
#include <QDateTime>
#include <QDebug>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QDesktopServices>
#include <QJsonDocument>
#include <QJsonValue>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QStandardPaths>
#include <QUrl>

#include <csignal>
#include <unistd.h>

namespace {

// Observed property ids. mpv answers `observe_property` with the id we chose, so
// these numbers are the wire protocol between us and the engine.
enum PropertyId {
    IdTimePos = 1,
    IdDuration = 2,
    IdPause = 3,
    IdVolume = 4,
    IdMediaTitle = 5,
    IdIdleActive = 6,
    IdHwdec = 7,
    IdVideoParams = 8,
    IdVideoFormat = 9,
};

// A resolve that never returns must not hang playback forever. Generous on
// purpose: the slowest resolve measured here was 31 s, and timing out early would
// start mpv's own extraction -- the second extraction this design avoids.
constexpr int kPlayResolveTimeoutMs = 60000;

}  // namespace

Player::Player(QObject *parent, const QString &mpvBinary, const QString &socketPath)
    : QObject(parent),
      m_mpv(mpvBinary.isEmpty() ? QStringLiteral("mpv") : mpvBinary),
      m_socketPath(socketPath.isEmpty()
                       ? QStandardPaths::writableLocation(QStandardPaths::RuntimeLocation)
                             + QStringLiteral("/hurutube-mpv.sock")
                       : socketPath)
{
    connect(&m_socket, &QLocalSocket::connected, this, [this] {
        m_buffer.clear();
        m_observed = false;
        observe(IdTimePos, QStringLiteral("time-pos"));
        observe(IdDuration, QStringLiteral("duration"));
        observe(IdPause, QStringLiteral("pause"));
        observe(IdVolume, QStringLiteral("volume"));
        observe(IdMediaTitle, QStringLiteral("media-title"));
        observe(IdIdleActive, QStringLiteral("idle-active"));
        observe(IdHwdec, QStringLiteral("hwdec-current"));
        observe(IdVideoParams, QStringLiteral("video-params"));
        // "video-format" is the source codec ("av1", "vp9", "h264") and stays
        // readable even while decoding through VA-API, where video-params reports
        // the pixel format as "vaapi" instead.
        observe(IdVideoFormat, QStringLiteral("video-format"));
        // The arrow keys are the app's ten seconds, but while watching, the video
        // window has focus and mpv's own built-in bindings (five seconds) are the
        // ones that fire. `keybind` replaces a default rather than joining it --
        // measured with `keypress` against a throwaway engine: one press moved
        // exactly 10.3 s, not 15 -- so this makes both windows agree with the
        // transport buttons and the help. (mpv 0.41 has no --left/--right option;
        // `get_property input-bindings` still lists the shadowed default, which is
        // why the property is not the proof -- the seek is.)
        send({QStringLiteral("keybind"), QStringLiteral("LEFT"), QStringLiteral("seek -10")});
        send({QStringLiteral("keybind"), QStringLiteral("RIGHT"), QStringLiteral("seek 10")});
        m_observed = true;
        m_ready = true;
        emit stateChanged();
        flushPending();
    });
    connect(&m_socket, &QLocalSocket::readyRead, this, [this] {
        m_buffer.append(m_socket.readAll());
        int newline;
        while ((newline = m_buffer.indexOf('\n')) >= 0) {
            const QByteArray line = m_buffer.left(newline);
            m_buffer.remove(0, newline + 1);
            if (!line.trimmed().isEmpty())
                handleLine(line);
        }
    });
    connect(&m_socket, &QLocalSocket::disconnected, this, [this] {
        m_playing = false;
        m_paused = false;
        m_ready = false;
        emit stateChanged();
    });
    connect(&m_socket, &QLocalSocket::errorOccurred, this, [this](QLocalSocket::LocalSocketError error) {
        if (error == QLocalSocket::ServerNotFoundError || error == QLocalSocket::ConnectionRefusedError) {
            // The socket is not up yet (or mpv just restarted); retry quietly.
            m_reconnect.start(300);
            return;
        }
        setError(QStringLiteral("mpv socket: %1").arg(m_socket.errorString()));
    });

    // What this machine can decode, asked once -- asynchronously. It is the
    // driver's own answer (`vainfo`), which is what makes `codec = auto`
    // honest; with no answer the app restricts nothing and says so, rather
    // than inferring a generation. Synchronous here meant a hung vainfo
    // froze startup for its full timeout before the window could appear;
    // applyCapability() adopts the answer when it lands (and restarts the
    // engine if it changes the effective codec).
    connect(&m_vainfo, QOverload<int, QProcess::ExitStatus>::of(&QProcess::finished), this,
            [this](int, QProcess::ExitStatus status) {
                if (m_shuttingDown)
                    return;
                if (status == QProcess::NormalExit)
                    applyCapability(Codec::fromVainfo(
                        QString::fromUtf8(m_vainfo.readAllStandardOutput())));
                else
                    applyCapability(Codec::Capability{});
            });
    connect(&m_vainfo, &QProcess::errorOccurred, this, [this](QProcess::ProcessError error) {
        if (error == QProcess::FailedToStart && !m_shuttingDown)
            applyCapability(Codec::Capability{});
    });
    m_vainfo.start(QStringLiteral("vainfo"), {});

    // A crashed engine is restarted a bounded number of times (see
    // handleEngineExit): enough to ride out a transient, never a spin loop.
    m_engineRestart.setSingleShot(true);
    connect(&m_engineRestart, &QTimer::timeout, this, [this] {
        if (!m_shuttingDown && m_process.state() == QProcess::NotRunning)
            startEngine();
    });

    // A play waiting on a resolve that never lands falls back to mpv's own
    // extraction -- after killing ours, so there is never more than one.
    m_playTimeout.setSingleShot(true);
    connect(&m_playTimeout, &QTimer::timeout, this, &Player::fallBackToMpv);

    m_reconnect.setSingleShot(true);
    connect(&m_reconnect, &QTimer::timeout, this, &Player::connectSocket);

    // mpv's stderr is kept (rarely more than a line), because a rejected option
    // or a missing device makes it exit immediately and silently otherwise.
    m_process.setProcessChannelMode(QProcess::SeparateChannels);
    connect(&m_process, &QProcess::readyReadStandardError, this, [this] {
        m_engineError = m_process.readAllStandardError().trimmed();
    });
    connect(&m_process, QOverload<int, QProcess::ExitStatus>::of(&QProcess::finished), this,
            &Player::handleEngineExit);
    connect(&m_process, &QProcess::errorOccurred, this, [this](QProcess::ProcessError error) {
        if (error == QProcess::FailedToStart)
            setError(tr("could not start mpv (%1); is it installed?").arg(m_mpv));
    });

    // The background resolver: one at a time, always for the newest request.
    connect(&m_resolve, &QProcess::readyReadStandardOutput, this, [this] {
        m_resolveOutput += m_resolve.readAllStandardOutput();
    });
    // yt-dlp explains itself on stderr -- "Sign in to confirm you're not a bot",
    // "Requested format is not available" -- and that sentence is the only thing
    // that makes a failed resolve actionable. Kept for the give-up that follows.
    connect(&m_resolve, &QProcess::readyReadStandardError, this, [this] {
        m_resolveError = m_resolve.readAllStandardError().trimmed();
    });
    // One delayed second attempt at a resolve YouTube refused. Measured 2026-12-08:
    // a run of short videos stopped at 10:28 on a bot-check, and the app then sat
    // idle for three hours; the same video resolved on all four rungs 3 h later, and
    // these windows last seconds rather than minutes. Spent once per video, so a
    // genuinely dead video still stops the run instead of looping.
    m_resolveRetry.setSingleShot(true);
    connect(&m_resolveRetry, &QTimer::timeout, this, [this] {
        const QString url = m_currentUrl;
        if (url.isEmpty() || m_shuttingDown)
            return;
        qInfo().noquote() << "hurutube: trying" << url << "once more, after the refusal";
        forget(url);
        play(url, m_currentStart, m_currentTitle);
    });

    m_probeRetry.setSingleShot(true);
    connect(&m_probeRetry, &QTimer::timeout, this, [this] {
        if (m_shuttingDown || m_probeReply || !m_probeRetryAction)
            return;
        auto action = m_probeRetryAction;
        action();
    });

    connect(&m_resolve, QOverload<int, QProcess::ExitStatus>::of(&QProcess::finished), this,
            [this](int code, QProcess::ExitStatus status) {
                // Never while this object is being destroyed: the call comes from
                // ~QProcess's own wait, and everything it would touch is already
                // going or gone (see the disconnect in ~Player).
                if (m_shuttingDown)
                    return;
                const QByteArray output = m_resolveOutput;
                m_resolveOutput.clear();
                // The URL this process was STARTED for -- not the one the app wants
                // now. A presolve stopped because a row was clicked exits here, and
                // reporting that as the row's own answer is what measured out as a
                // burned cookie retry, a play dropped onto mpv's slow extraction, and
                // (on a clean exit) the old video's stream cached under the new URL.
                const QString url = m_resolveOwner;
                m_resolveOwner.clear();
                const bool discarded = m_discardedResolve;
                m_discardedResolve = false;
                if (url.isEmpty() || discarded)
                    return;
                // A newer request already owns the resolver: this answer is stale.
                if (!m_resolving.isEmpty() && m_resolving != url) {
                    resolveNextInQueue();
                    return;
                }
                const QStringList lines = QString::fromUtf8(output).split(QLatin1Char('\n'),
                                                                         Qt::SkipEmptyParts);
                if (status != QProcess::NormalExit || code != 0 || lines.isEmpty()) {
                    // A wall can belong to ONE client. Measured 2026-12-08: 27 of 27
                    // give-ups in an evening were "Sign in to confirm you're not a
                    // bot" on the default client, and tv_embedded was never asked --
                    // the ladder only walked when a client handed back a URL that
                    // then answered 403, never when the extraction itself failed.
                    const bool wall = clientWall(QString::fromUtf8(output) + m_resolveError);
                    if (wall) {
                        if (m_cookieRetryTried)
                            m_wallWhileSignedIn = true;
                        if (m_clientInFlight.isEmpty())
                            m_defaultRefusedAt = QDateTime::currentSecsSinceEpoch();
                        if (m_clientStep < m_ladder.size()) {
                            qInfo().noquote()
                                << "hurutube: client" << (m_clientInFlight.isEmpty()
                                                              ? QStringLiteral("default")
                                                              : m_clientInFlight)
                                << "hit the wall -- trying the next one";
                            startClient(url);
                            return;
                        }
                    }
                    // Every rung walled while signed in: ask anonymously, but only
                    // with the default client. Measured on c-UTow8uL9M: four more
                    // rungs anonymously, all walled, while mpv's own extraction had
                    // already played the video -- four wasted requests towards the
                    // next wall.
                    if (wall && m_cookieRetryTried && hasCookieSource()) {
                        m_cookieRetryTried = false;
                        m_ladder = QStringList{QString()};
                        m_clientStep = 0;
                        startClient(url);
                        return;
                    }
                    // The default resolve runs WITH the cookies when a source
                    // exists -- cookies are what defeat YouTube's throttle of
                    // anonymous streams (measured: a throttled node cuts the
                    // audio stream at ~1.6 MB while the signed session plays
                    // at full speed). One anonymous retry is kept because
                    // signing in is also what can make YouTube serve no
                    // formats at all to the clients yt-dlp uses (measured on
                    // this machine: 37 formats anonymously against 0 signed
                    // in), and a wrong guess must never make playback choose
                    // the dead path: cookies first, anonymous second, and if
                    // both fail the video falls to mpv's own extraction.
                    if (m_cookieRetryTried && hasCookieSource()) {
                        m_cookieRetryTried = false;
                        m_clientStep = 0;      // the whole ladder, anonymously this time
                        startClient(url);
                        return;
                    }
                    giveUpResolving(url);
                    return;
                }
                Resolves::Entry entry;
                entry.video = lines.first().trimmed();
                // A combined selector prints one URL: the video stream carries
                // its own audio, so there is nothing to attach.
                entry.audio = lines.size() > 1 ? lines.at(1).trimmed() : QString();
                entry.stamp = QDateTime::currentSecsSinceEpoch();
                entry.cookies = m_cookieRetryTried;
                if (entry.video.isEmpty()) {
                    // Not this client's video: the next rung may still have formats
                    // even when this one answers with nothing.
                    startClient(url);
                    return;
                }
                // Resolved is not playable: ask the URL itself before mpv sees it.
                probeResolved(url, entry);
            });
}

void Player::applyCapability(const Codec::Capability &capability)
{
    const QString before = formatSelector();
    m_capability = capability;
    emit codecChanged();
    if (formatSelector() != before) {
        // The probe changed what `auto` means: cached URLs were resolved
        // under the old selector, and the engine's command line carries the
        // old one. A resolve already in flight keeps the selector it was
        // launched with -- restarting it would cost the user a second
        // extraction for a wording change; its entry is simply not trusted
        // beyond this session's engine restart. (A no-op restart before
        // start(): restartRunningEngine defers to the first startEngine.)
        m_cache.clear();
        restartRunningEngine();
    }
}

void Player::start()
{
    m_started = true;
    startEngine();
}

Player::~Player()
{
    m_shuttingDown = true;
    // ~QProcess waits for the process it is destroying, and that wait EMITS
    // finished() -- which would run the resolver's handler against members this
    // destructor has already begun tearing down. Measured as "corrupted size vs.
    // prev_size" (and a core dump) whenever the app was quit while a video was
    // playing. Nothing these objects own has anything left to say, so the signal
    // paths go first.
    m_resolve.disconnect();
    m_process.disconnect();
    m_vainfo.disconnect();
    m_socket.disconnect();
    if (m_vainfo.state() != QProcess::NotRunning) {
        m_vainfo.kill();
        m_vainfo.waitForFinished(500);
    }
    if (m_probeReply) {
        // Abort and forget, but never deleteLater() here: at teardown that reply may
        // already be gone and no event loop is left to honour the call (measured:
        // SIGSEGV inside QObject::deleteLater from this very line). The manager owns
        // its replies.
        m_probeReply->disconnect(this);
        m_probeReply->abort();
        m_probeReply = nullptr;
    }
    if (m_resolve.state() != QProcess::NotRunning) {
        m_resolve.kill();
        m_resolve.waitForFinished(500);
    }
    if (m_process.state() != QProcess::NotRunning) {
        send({QStringLiteral("quit")});
        m_process.waitForFinished(500);
        if (m_process.state() != QProcess::NotRunning)
            m_process.kill();
    }
}

QString Player::formatSelector() const
{
    // Which codec, and why it is a preference at all, lives in codec.h. The short
    // version: this expression is handed both to mpv's own yt-dlp fallback and to
    // every resolve, so one place decides the codec for the whole app.
    return Codec::selector(Codec::effective(m_codec, m_capability), m_audioOnly);
}

void Player::setError(const QString &message)
{
    if (message == m_lastError)
        return;
    m_lastError = message;
    emit lastErrorChanged();
}

void Player::setCookieSource(const QString &cookiesFile, const QString &cookiesFromBrowser)
{
    const bool changed = cookiesFile != m_cookiesFile || cookiesFromBrowser != m_cookiesFromBrowser;
    m_cookiesFile = cookiesFile;
    m_cookiesFromBrowser = cookiesFromBrowser;
    // The cookie source is a command-line option, so it takes effect on the next
    // engine start rather than mid-flight.
    if (changed)
        restartRunningEngine();
}

// The preference is a command-line option for the engine and a filter for every
// resolve, so it cannot change mid-flight. The resolve cache is dropped with it:
// those direct URLs were chosen under the OLD selector, and reusing one would play
// exactly the codec the user just moved away from.
void Player::setCodecPreference(Codec::Preference preference)
{
    if (preference == m_codec)
        return;
    const QString before = formatSelector();
    m_codec = preference;
    if (formatSelector() == before) {
        // Same stream either way (auto on a H.264-only GPU against an explicit
        // H.264, for instance): only the wording in the footer changes.
        emit codecChanged();
        return;
    }
    m_cache.clear();
    restartRunningEngine();
    emit codecChanged();
}

void Player::cycleCodec()
{
    setCodecPreference(Codec::next(m_codec));
}

void Player::restartRunningEngine()
{
    if (m_process.state() == QProcess::NotRunning) {
        // Nothing running to restart. Before the first start() that is the
        // normal startup order (setters run first, start() last) and the
        // first startEngine picks the new setting up; after it, a down
        // engine is a crashed one, and leaving it down bricks playback --
        // the setter the user just used (V, cookie source) is the revival.
        if (m_started && !m_shuttingDown)
            startEngine();
        return;
    }

    m_process.closeWriteChannel();
    m_process.terminate();
    if (!m_process.waitForFinished(1500)) {
        // Start SIGKILLing only when SIGTERM was ignored.
        m_process.kill();
        if (!m_process.waitForFinished(2000)) {
            qWarning().noquote()
                << "hurutube: the playback engine would not exit; leaving it down rather "
                   "than starting a second one";
            return;
        }
    }
    startEngine();
}

bool Player::endedEarly(double position, double duration)
{
    if (duration <= 0)
        return false;   // nothing to compare against: a load failure names itself
    if (position <= 0)
        return false;   // never started -- that is a load failure too
    // A minute is the measured size of the gap (Red: media cut ~60 s in), and it is
    // generous enough that a video that ends two seconds early is still "finished".
    return position + 60.0 < duration;
}

void Player::startEngine()
{
    if (m_process.state() != QProcess::NotRunning) {
        // Named, because Qt's own "Process is already running" never says which
        // process it means -- and one of the six occurrences in the session this
        // was written for has never been accounted for.
        qWarning().noquote() << "hurutube: the playback engine is still running (state"
                             << int(m_process.state()) << "); not starting a second one";
        return;
    }

    stopStaleEngines();
    QFile::remove(m_socketPath);
    QDir().mkpath(QFileInfo(m_socketPath).absolutePath());

    QStringList args{
        QStringLiteral("--idle=yes"),
        QStringLiteral("--keep-open=no"),
        QStringLiteral("--no-terminal"),
        QStringLiteral("--really-quiet"),
        QStringLiteral("--input-ipc-server=%1").arg(m_socketPath),
        QStringLiteral("--volume=%1").arg(m_volume),
        // Video is what this app is for, and the user's own mpv.conf must not
        // redirect it into the terminal: an `vo=sixel` or `vo=tct` line there
        // (perfectly reasonable for a TUI player) would otherwise win and this
        // app would show no window at all. Command-line options beat the config
        // file, so these are stated explicitly rather than left to defaults.
        QStringLiteral("--vo=gpu-next"),
        QStringLiteral("--hwdec=vaapi"),
        QStringLiteral("--audio-display=no"),
        QStringLiteral("--save-position-on-quit=no"),
        // The app owns resume, so mpv's own watch-later database stays out of it.
        // NOT `--watch-later=no`: no such option exists (measured: mpv exits 1
        // without even creating the IPC socket), and the exit is silent, which is
        // why the engine's own stderr is reported below.
        QStringLiteral("--ytdl-format=%1").arg(formatSelector()),
    };

    // Test seam: HURUTUBE_AO=null / HURUTUBE_VO=null let playback be verified
    // without making a sound or a window (the app is often exercised while
    // somebody is using the machine). hwdec-current then reads "no", which is
    // what the seam is for -- the hardware claim is only ever made from a real
    // render path.
    const QByteArray audioOutput = qgetenv("HURUTUBE_AO");
    if (!audioOutput.isEmpty())
        args << QStringLiteral("--ao=%1").arg(QString::fromLocal8Bit(audioOutput));
    const QByteArray videoOutput = qgetenv("HURUTUBE_VO");
    if (!videoOutput.isEmpty())
        args << QStringLiteral("--vo=%1").arg(QString::fromLocal8Bit(videoOutput));

    // Test seam: HURUTUBE_MPV_VERBOSE=1 is how a failed load says WHY. The engine
    // is silent by construction (--really-quiet above), so an end-file with
    // reason=error arrives as "error" and nothing behind it -- which is what "it
    // will not play" looks like from outside. --msg-level replaces the quiet
    // level, and --log-file keeps the whole session (a refused segment, a dead
    // URL, a codec) where it can be read afterwards. A wrapper script as
    // mpvBinary cannot do this: --really-quiet is applied after it.
    if (qEnvironmentVariableIsSet("HURUTUBE_MPV_VERBOSE")) {
        const QString logPath = QDir(QStandardPaths::writableLocation(QStandardPaths::RuntimeLocation))
                                    .filePath(QStringLiteral("hurutube-mpv.log"));
        args << QStringLiteral("--msg-level=all=info")
             << QStringLiteral("--log-file=%1").arg(logPath);
        qInfo().noquote() << "hurutube: the engine is logging to" << logPath;
    }

    // mpv's own yt-dlp call is the last resort -- this app resolves URLs itself
    // and hands mpv a direct stream -- so it deliberately carries NO cookies. A
    // signed-in session is exactly what makes YouTube serve no formats at all to
    // these clients, and a fallback that cannot play is worse than an anonymous
    // one that can. Cookies reach a video through the app's own resolve, after an
    // anonymous attempt has failed, and then mpv gets a direct URL anyway.
    // Without a JS runtime YouTube extraction degrades to images only.
    // The client matters as much as the runtime: the default client's URLs are the
    // ones YouTube refuses to anything but yt-dlp (clientLadder()), so the last
    // resort asks the same client the app trusts instead of repeating the failure
    // that got it here.
    args << QStringLiteral("--ytdl-raw-options=%1")
                .arg(QStringLiteral("js-runtimes=node,extractor-args=youtube:player_client=web_embedded"));

    m_process.start(m_mpv, args);
    // Not waitForStarted(): a missing binary reports through
    // QProcess::errorOccurred (connected in the ctor), and the socket
    // reconnect timer below already retries until the IPC server is up --
    // a blocking wait here froze the UI whenever the start was slow.
    m_reconnect.start(100);
}

// An engine that starts and then exits can look exactly like an engine that is
// simply idle, so its own last words are kept and reported: that is the
// difference between "nothing plays" and knowing why.
//
// With video, the engine exits whenever the user closes mpv's window, or when
// we tell it to quit -- the normal ways to stop watching, not a fault, so the
// app treats a clean exit as the end of playback and starts a fresh idle engine
// for the next video. (A file reaching its end does NOT exit the engine:
// --idle=yes keeps it alive and idle, so the app advances the list instead.)
//
// What separates a normal close from a fault is the EXIT CODE, not stderr: a
// rejected option or a missing device makes mpv exit non-zero (and usually
// explain itself on stderr), while a user closing the window or a `quit` we
// sent exits zero. Stderr alone cannot be trusted for the decision, because mpv
// can drop a benign warning mid-session (a VA-API/avcodec note at some earlier
// load) that then survives to the next exit and would make a perfectly normal
// window-close read as a crash -- measured: the engine was left down and the
// app stopped playing until restart. So the Open/quit/exit-zero case always
// restarts the engine; only a non-zero or abnormal exit is reported and left
// down rather than restarted into a loop, and then stderr (or the exit code if
// it said nothing) is the reason.
void Player::handleEngineExit(int code, QProcess::ExitStatus status)
{
    if (m_shuttingDown)
        return;
    const QString said = QString::fromUtf8(m_engineError).trimmed();
    m_engineError.clear();
    m_ready = false;
    const bool wasPlaying = m_playing;
    const double lastPosition = m_position;
    const double lastDuration = m_duration;
    m_playing = false;
    m_paused = false;
    m_position = 0;
    m_duration = 0;
    m_emittedSecond = -1;
    emit positionChanged();
    emit durationChanged();
    emit stateChanged();

    const bool cleanClose = status == QProcess::NormalExit && code == 0;
    if (cleanClose) {
        m_engineRestartAttempts = 0;
        emit engineClosed(wasPlaying, lastPosition, lastDuration);
        startEngine();
        return;
    }
    const QString reason = said.isEmpty() ? tr("exit code %1").arg(code) : said;
    // A crash is not a close: restart a bounded number of times with a
    // growing delay (a GPU reset is transient; a bad option is not, and
    // either way the app must not spin respawning mpv). The budget resets
    // when the engine next loads something successfully. Past the budget
    // the engine stays down and
    // says so -- the next explicit play (or V) still tries again through
    // play()/restartRunningEngine().
    if (!m_shuttingDown && m_engineRestartAttempts < 3) {
        ++m_engineRestartAttempts;
        setError(tr("the playback engine (mpv) stopped: %1").arg(reason));
        m_engineRestart.start(400 * (1 << (m_engineRestartAttempts - 1)));
        return;
    }
    setError(tr("the playback engine (mpv) stopped: %1").arg(reason));
}

// An engine that outlived the app keeps holding the IPC socket path, and the
// next start then talks to a process nobody is driving -- which reads as "the
// app stopped playing for no reason" with no error anywhere. Measured on this
// machine: two orphaned mpv processes after test runs, both of them hurutube's
// (a kill never runs the destructor that would have stopped them).
//
// Scoped to THIS socket path, and to a process whose program name is mpv: a
// stale engine belonging to another player of the user's is not ours to kill,
// and another app's socket path must never match here.
void Player::stopStaleEngines()
{
    const QByteArray needle = m_socketPath.toUtf8();
    const QDir proc(QStringLiteral("/proc"));
    const QStringList entries = proc.entryList(QDir::Dirs | QDir::NoDotAndDotDot);
    for (const QString &entry : entries) {
        bool numeric = false;
        const qint64 pid = entry.toLongLong(&numeric);
        if (!numeric || pid == QCoreApplication::applicationPid())
            continue;
        QFile cmdline(QStringLiteral("/proc/%1/cmdline").arg(pid));
        if (!cmdline.open(QIODevice::ReadOnly))
            continue;
        const QByteArray command = cmdline.readAll();
        if (!command.contains(needle))
            continue;
        // argv[0]'s basename has to be mpv; anything else that merely mentions
        // the path (a shell, a probe) is left alone.
        const QByteArray program = command.split('\0').value(0);
        if (!program.endsWith("/mpv") && program != QByteArrayLiteral("mpv"))
            continue;
        qInfo("hurutube: stopping a leftover engine (pid %lld)", static_cast<long long>(pid));
        ::kill(static_cast<pid_t>(pid), SIGTERM);
    }
}

// One line for the footer: the codec and the resolution the engine is really
// decoding, which is what makes a hardware-decode claim checkable rather than a
// claim.
void Player::updateVideoDescription()
{
    QString description;
    if (m_videoWidth > 0) {
        if (!m_videoFormat.isEmpty())
            description += m_videoFormat + QStringLiteral(" · ");
        description += QStringLiteral("%1×%2").arg(m_videoWidth).arg(m_videoHeight);
    }
    if (description != m_videoDescription) {
        m_videoDescription = description;
        emit videoChanged();
    }
}

void Player::connectSocket()
{
    if (m_socket.state() == QLocalSocket::ConnectedState)
        return;
    // No process, no socket to find: retrying every 300 ms against a
    // missing mpv (failed start) would spin uselessly forever. The next
    // startEngine() re-arms the reconnect timer.
    if (m_process.state() == QProcess::NotRunning)
        return;
    m_socket.connectToServer(m_socketPath);
}

void Player::observe(int id, const QString &property)
{
    send({QStringLiteral("observe_property"), id, property});
}

void Player::send(const QJsonArray &command, bool withRequestId)
{
    QJsonObject request;
    request.insert(QStringLiteral("command"), command);
    if (withRequestId)
        request.insert(QStringLiteral("request_id"), m_nextRequestId++);
    QByteArray line = QJsonDocument(request).toJson(QJsonDocument::Compact);
    line.append('\n');

    if (m_socket.state() != QLocalSocket::ConnectedState) {
        // Keeping the order matters: loadfile must not overtake set_property.
        m_pending.append(line);
        connectSocket();
        return;
    }
    m_socket.write(line);
    m_socket.flush();
}

void Player::flushPending()
{
    if (m_pending.isEmpty())
        return;
    for (const QByteArray &line : m_pending)
        m_socket.write(line);
    m_socket.flush();
    m_pending.clear();
}

void Player::presolve(const QString &url)
{
    if (url.isEmpty() || url.contains(QStringLiteral("googlevideo")))
        return;
    if (m_cache.fresh(url))
        return;
    if (m_resolving == url && m_resolve.state() != QProcess::NotRunning)
        return;
    // A play waiting on its OWN resolve outranks browsing: preempting it would
    // make the user wait for a row they did not choose, and the row they did
    // choose would pay for a second extraction.
    if (m_awaitingPlay && m_resolving == m_pendingPlay.url
        && m_resolve.state() != QProcess::NotRunning)
        return;
    startResolve(url, hasCookieSource());
}

void Player::presolveSoon(const QStringList &urls)
{
    m_presolveQueue.clear();
    for (const QString &url : urls) {
        if (url.isEmpty() || url.contains(QStringLiteral("googlevideo")))
            continue;
        m_presolveQueue.removeAll(url);
        if (m_cache.fresh(url))
            continue;
        m_presolveQueue.append(url);
    }
    // The first row is the one being looked at: start it now, and let the others
    // follow one at a time. Never in parallel -- extractions that overlap are
    // about 9x slower each (measured: 8 s alone, 73 s with three running).
    if (m_presolveQueue.isEmpty())
        return;
    const QString first = m_presolveQueue.takeFirst();
    presolve(first);
    if (m_resolving != first)
        m_presolveQueue.prepend(first);  // declined: a play is waiting on its own
}

void Player::resolveNextInQueue()
{
    // Never while a play is waiting: that resolve is the one that matters.
    if (m_awaitingPlay && m_resolve.state() != QProcess::NotRunning)
        return;
    while (!m_presolveQueue.isEmpty()) {
        const QString url = m_presolveQueue.takeFirst();
        if (m_cache.fresh(url) || url == m_resolving)
            continue;
        startResolve(url, hasCookieSource());
        return;
    }
}

// The one place a resolve is started. The helper stops an in-flight resolve and --
// if it cannot be reaped in time -- defers this start instead of dropping it,
// which would silently hand playback to mpv's own, much slower extraction.
void Player::startResolve(const QString &url, bool withCookies)
{
    // Cookies FIRST when a source exists (they defeat YouTube's throttle of
    // anonymous streams -- see resolveArguments()); the anonymous retry on
    // failure is the resolver-finished handler's job, and this flag is what
    // stops that fallback from retrying itself.
    m_cookieRetryTried = withCookies;
    m_clientStep = 0;
    // One ladder per request, so the rungs cannot shift under it while it walks.
    m_wallWhileSignedIn = false;   // this resolve's own history, not the last one's
    m_ladder = ladderFor(m_defaultRefusedAt > 0
                         && QDateTime::currentSecsSinceEpoch() - m_defaultRefusedAt
                                < kRefusalMemorySeconds);
    startClient(url);
}

// One rung of clientLadder(), and the only place yt-dlp is started for a resolve.
void Player::startClient(const QString &url)
{
    if (m_clientStep >= m_ladder.size()) {
        giveUpResolving(url);
        return;
    }
    const QString client = m_ladder.at(m_clientStep);
    m_clientInFlight = client;
    ++m_clientStep;

    // Stop the previous resolve BEFORE this request names itself: from here on
    // everything that old process says is about a request nobody is waiting for, so
    // its exit must not be read as this request's answer (see m_resolveOwner).
    if (m_resolve.state() != QProcess::NotRunning) {
        m_discardedResolve = true;
        m_resolve.terminate();
        if (!m_resolve.waitForFinished(400)) {
            m_resolve.kill();
            m_resolve.waitForFinished(1500);
        }
    }

    m_resolveOutput.clear();
    m_resolveError.clear();
    // One budget of probe retries per request (probeRetryOrRefuse), not per stage:
    // a manifest that will not answer does not deserve three more tries per segment.
    m_probeAttempts = 0;
    Restart::process(m_resolve, QStringLiteral("yt-dlp"), resolveArguments(url, m_cookieRetryTried, client),
                     QStringLiteral("the resolver"), 1500,
                     [this, url] {
                         m_resolveOwner = url;
                         m_resolving = url;
                     });
}

QStringList Player::clientLadder()
{
    // Quality first: the default client is the only rung that hands out separate
    // video and audio, so a video whose URLs ARE fetchable plays as well as it ever
    // did. tv_embedded is next because it is the best measured rung that still gives
    // a progressive 1080p pair (measured 2026-12-08: itag 399/616 + audio 251,
    // 200/206 to curl and playing in mpv), then web_embedded, whose URLs are HLS
    // manifests and whose segments YouTube may refuse even while the manifest
    // answers (the probe follows a manifest to its first segment for that reason),
    // and tv_simply last (360p).
    return {QString(), QStringLiteral("tv_embedded"), QStringLiteral("web_embedded"),
            QStringLiteral("tv_simply")};
}

bool Player::clientWall(const QString &resolverText)
{
    // The real strings, from this machine's journal: yt-dlp's own hint text is
    // included because it is the same refusal with a suggestion attached.
    static const QStringList walls{
        QStringLiteral("Sign in to confirm you"),
        QStringLiteral("not a bot"),
        QStringLiteral("--cookies-from-browser"),
        QStringLiteral("HTTP Error 429"),
        QStringLiteral("Too Many Requests"),
        QStringLiteral("The following content is not available on this app"),
        QStringLiteral("player response"),
        // nsig failing is that client's problem, not the video's: another rung
        // usually hands out the full format list. Seen on this machine as
        // "nsig extraction failed: Some formats may be missing".
        QStringLiteral("nsig extraction failed"),
    };
    for (const QString &wall : walls) {
        if (resolverText.contains(wall, Qt::CaseInsensitive))
            return true;
    }
    return false;
}

QStringList Player::ladderFor(bool defaultRefusedRecently)
{
    QStringList ladder = clientLadder();
    if (!defaultRefusedRecently)
        return ladder;
    // Only the default client can be the reason: rotate it to the end, so the
    // known-fetchable client is tried first and the wasted extraction is skipped.
    // The default stays last as the last resort rather than disappearing.
    ladder.move(0, ladder.size() - 1);
    return ladder;
}

namespace {
// Is this URL a playlist rather than a media stream? YouTube serves HLS from
// manifest.googlevideo.com; the extension covers any other form.
bool isHlsPlaylist(const QString &url)
{
    return url.contains(QLatin1String("manifest.googlevideo.com"))
        || url.contains(QLatin1String(".m3u8"));
}
}  // namespace

// One request that answers "can anything but yt-dlp actually fetch this?" HEAD, so
// nothing is downloaded: a fetcher that will be refused is refused at the headers.
// An HLS playlist is the exception -- the manifest is the one part of that stream
// YouTube does serve, so it is fetched and its FIRST SEGMENT asked for instead
// (probePlaylist()).
void Player::probeResolved(const QString &url, const Resolves::Entry &entry)
{
    if (m_probeReply) {
        m_probeReply->abort();
        m_probeReply->deleteLater();
        m_probeReply = nullptr;
    }
    m_probeUrl = url;
    m_probeEntry = entry;
    m_probeClient = m_clientInFlight;
    m_probeRetryAction = [this, url] { probeResolved(url, m_probeEntry); };

    QNetworkRequest request{QUrl(entry.video)};
    // Bounded: a probe must never be the reason a play waits, and the play timeout
    // behind it is 60 s.
    request.setTransferTimeout(4000);
    QNetworkReply *reply = m_probe.head(request);
    m_probeReply = reply;
    connect(reply, &QNetworkReply::finished, this, [this, reply] {
        if (reply != m_probeReply) {   // superseded or aborted: its answer is stale
            reply->deleteLater();
            return;
        }
        m_probeReply = nullptr;
        reply->deleteLater();
        const int status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
        const QString url = m_probeUrl;
        // A probe the app abandoned itself (a newer request took the resolver over)
        // says nothing about the stream: no rung is charged for it and it is not
        // logged as a refusal, which it never was.
        if (reply->error() == QNetworkReply::OperationCanceledError)
            return;
        if (status == 200 || status == 206 || status == 302 || status == 303) {
            if (isHlsPlaylist(m_probeEntry.video)) {
                probePlaylist(url);    // a manifest is only half an answer
                return;
            }
            if (m_probeClient.isEmpty())
                m_defaultRefusedAt = 0;    // the default client is healthy again
            acceptResolved(m_probeEntry);
            return;
        }
        probeRetryOrRefuse(url, status > 0 ? QString::number(status) : reply->errorString(),
                           status == 0 || status == 401 || status == 403 || status == 429);
    });
}

// A playlist that answers 200 is not a stream. Measured 2026-12-08: web_embedded's
// manifest answered 200/206 while every one of its 39 segments answered 403, and
// mpv then ended the load two seconds in with "avformat_open_input() failed" --
// exactly the "resolved fine and showed nothing" this ladder exists to prevent.
// So the playlist is fetched (60 KB, once per resolve) and its first segment asked
// for; that segment is the thing mpv will really open.
void Player::probePlaylist(const QString &url)
{
    QNetworkRequest request{QUrl(m_probeEntry.video)};
    request.setTransferTimeout(4000);
    QNetworkReply *reply = m_probe.get(request);
    m_probeReply = reply;
    connect(reply, &QNetworkReply::finished, this, [this, reply, url] {
        if (reply != m_probeReply) {
            reply->deleteLater();
            return;
        }
        m_probeReply = nullptr;
        if (reply->error() == QNetworkReply::OperationCanceledError) {
            reply->deleteLater();
            return;
        }
        const int status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
        const QString why = status > 0 ? QString::number(status) : reply->errorString();
        // YouTube's playlists carry absolute segment URLs. A relative one is
        // refused rather than resolved against a guessed base URL.
        QString segment;
        const QString body = QString::fromUtf8(reply->readAll());
        reply->deleteLater();
        const QStringList lines = body.split(QLatin1Char('\n'));
        for (const QString &line : lines) {
            const QString trimmed = line.trimmed();
            if (trimmed.startsWith(QLatin1String("http"))) {
                segment = trimmed;
                break;
            }
        }
        if (status != 200 && status != 206) {
            probeRetryOrRefuse(url, why,
                               status == 0 || status == 401 || status == 403 || status == 429);
            return;
        }
        if (segment.isEmpty()) {
            refuseRung(url, QStringLiteral("a playlist with no absolute segment"));
            return;
        }
        m_probeRetryAction = [this, url, segment] { probeSegment(url, segment); };
        probeSegment(url, segment);
    });
}

// The last link: the segment itself has to answer, or this rung is a manifest over
// nothing and mpv would die on it a second later.
void Player::probeSegment(const QString &url, const QString &segment)
{
    QNetworkRequest request{QUrl(segment)};
    request.setTransferTimeout(4000);
    QNetworkReply *reply = m_probe.head(request);
    m_probeReply = reply;
    connect(reply, &QNetworkReply::finished, this, [this, reply, url] {
        if (reply != m_probeReply) {
            reply->deleteLater();
            return;
        }
        m_probeReply = nullptr;
        reply->deleteLater();
        const int status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
        if (reply->error() == QNetworkReply::OperationCanceledError)
            return;
        if (status == 200 || status == 206 || status == 302 || status == 303) {
            if (m_probeClient.isEmpty())
                m_defaultRefusedAt = 0;    // the default client is healthy again
            acceptResolved(m_probeEntry);
            return;
        }
        probeRetryOrRefuse(url, status > 0 ? QString::number(status) : reply->errorString(),
                           status == 0 || status == 401 || status == 403 || status == 429);
    });
}

// Why a refused probe is retried before it costs the rung: a URL minted seconds ago
// is often not servable YET. Measured 2026-12-08, 6 of 6 videos answered on the same
// URL within four tries (403 403 403 200); the one-shot probe threw every one of
// those away and played 360p -- the "deferred to 360p". 404/410 are never retried:
// those URLs are not coming back.
void Player::probeRetryOrRefuse(const QString &url, const QString &why, bool retryable)
{
    if (retryable && m_probeAttempts < kProbeAttempts && !m_shuttingDown
        && m_resolving == m_probeUrl) {
        ++m_probeAttempts;
        qInfo().noquote() << "hurutube: the probe got" << why << "-- asking again in"
                          << (kProbeRetryMs / 1000) << "s";
        m_probeRetry.start(kProbeRetryMs);
        return;
    }
    refuseRung(url, why);
}

// This rung's URL is dead for anything but yt-dlp: walk down the ladder instead of
// handing mpv a stream it can never open (which is exactly what "it will not play"
// looked like -- a successful resolve and a 403 in the engine). A refusal of the
// DEFAULT client is a fact about YouTube, not about this video, so it is remembered
// for a while: measured, 35 refusals of rung 0 in five minutes, every one of them
// costing a full extraction before the working client was tried.
void Player::refuseRung(const QString &url, const QString &why)
{
    if (!m_resolving.isEmpty() && m_resolving != url)
        return;                        // a newer request owns the resolver now
    qInfo().noquote() << "hurutube: client"
                      << (m_probeClient.isEmpty() ? QStringLiteral("default") : m_probeClient)
                      << "gave a URL that answers" << why
                      << "-- trying the next one";
    if (m_probeClient.isEmpty())
        m_defaultRefusedAt = QDateTime::currentSecsSinceEpoch();
    startClient(url);
}

// The probe said yes: cache it, and start it if a play is waiting on it.
void Player::acceptResolved(const Resolves::Entry &entry)
{
    const QString url = m_probeUrl;
    m_probeUrl.clear();
    if (!m_resolving.isEmpty() && m_resolving != url) {
        resolveNextInQueue();
        return;
    }
    m_resolving.clear();
    m_cache.insert(url, entry);
    m_lastResolveError.clear();   // that failure belongs to a resolve that is over
    if (m_awaitingPlay && m_pendingPlay.url == url) {
        // The row the user is waiting for is ready: start it from the
        // direct URL now. This is the ~1 s path, and the reason the
        // app never lets mpv extract the same video alongside us.
        m_playTimeout.stop();
        m_awaitingPlay = false;
        m_pendingPlay = {};
        emit resolvingChanged();
        playResolved(entry);
    }
    emit resolved(url, true);
    resolveNextInQueue();
}

// Out of clients and out of the anonymous retry: mpv gets the plain URL, but only
// after our own resolve is gone, or this becomes the two-extractions case the whole
// design exists to avoid.
void Player::giveUpResolving(const QString &url)
{
    // The resolver's own last words, for the failure that follows: without them the
    // footer can only say "no reason given" (measured 2026-12-08: yt-dlp had said
    // "Sign in to confirm you're not a bot" and nothing recorded it).
    const QStringList said = m_resolveError.split(QLatin1Char('\n'), Qt::SkipEmptyParts);
    m_lastResolveError = said.isEmpty() ? QString() : said.first().trimmed();
    // Every rung walked and every one refused: that is not a dead video, it is a
    // challenged session, and the footer is the only place the user can be told
    // what to do about it. Only when cookies were in play -- anonymously the same
    // text means the IP, which cookies cannot fix.
    if (m_wallWhileSignedIn && clientWall(m_lastResolveError)) {
        m_lastResolveError += QStringLiteral(
            " — every client refused, signed in and out: YouTube is challenging this "
            "client, so press W to play it in your browser");
    }
    qInfo().noquote() << "hurutube: the resolver gave up on" << url
                      << (m_lastResolveError.isEmpty() ? QStringLiteral("(no reason given)")
                                                       : m_lastResolveError)
                      << "| last client:" << (m_clientInFlight.isEmpty()
                                                  ? QStringLiteral("default")
                                                  : m_clientInFlight)
                      << "| cookies:" << m_cookieRetryTried;
    if (m_resolving == url)
        m_resolving.clear();
    if (m_awaitingPlay && m_pendingPlay.url == url)
        fallBackToMpv();
    emit resolved(url, false);
    resolveNextInQueue();
}

QStringList Player::resolveArguments(const QString &url, bool withCookies,
                                     const QString &client) const
{
    QStringList arguments{QStringLiteral("-g"), QStringLiteral("--no-warnings"),
                          QStringLiteral("-f"), formatSelector()};
    // Per-extractor settings live in ONE argument: yt-dlp takes them as a single
    // `;`-separated list, so two `--extractor-args youtube:…` flags would have the
    // second replace the first instead of adding to it.
    //
    // `fetch_pot=always` only means anything when a PO-token provider is installed
    // (a local minter plus its yt-dlp plugin); with none, yt-dlp reports the
    // provider unavailable and carries on. It is opt-in (`fetch_pot = on` in
    // config.toml) because a token is not a fix by itself: measured 2026-12-09,
    // 7 of 8 videos fetched anonymously with tokens and 7 of 8 without, while the
    // same videos went from 403 to 206 the moment a real session was supplied.
    QStringList youtubeArgs;
    if (!client.isEmpty())
        youtubeArgs << QStringLiteral("player_client=%1").arg(client);
    if (Config::flag(QStringLiteral("fetch_pot"), false))
        youtubeArgs << QStringLiteral("fetch_pot=always");
    if (!youtubeArgs.isEmpty())
        arguments << QStringLiteral("--extractor-args")
                  << QStringLiteral("youtube:%1").arg(youtubeArgs.join(QLatin1Char(';')));
    if (withCookies) {
        if (!m_cookiesFile.isEmpty())
            arguments << QStringLiteral("--cookies") << m_cookiesFile;
        if (!m_cookiesFromBrowser.isEmpty())
            arguments << QStringLiteral("--cookies-from-browser") << m_cookiesFromBrowser;
    }
    arguments << url;
    return arguments;
}

void Player::setUsedCookies(bool used)
{
    if (used == m_usedCookies)
        return;
    m_usedCookies = used;
    emit usedCookiesChanged();
}

// The wall has no in-app answer, and that is measured, not assumed: on 2026-12-08
// this IP was challenged in an embed served from a loopback origin, in a fresh
// anonymous QtWebEngine profile on the first-party watch page, and by yt-dlp on every
// client ladder rung -- while the signed-in browser played the same video, because a
// Google session cannot even be created from an insecure or embedded browser ("this
// browser or app may not be secure"). So the last rung is the user's own browser.
bool Player::openInBrowser()
{
    QString url = m_currentUrl;
    if (url.isEmpty())
        url = m_resolveRetryFor;
    if (url.isEmpty())
        return false;
    if (!url.startsWith(QLatin1String("http")))
        url = QStringLiteral("https://www.youtube.com/watch?v=%1").arg(url);
    return QDesktopServices::openUrl(QUrl(url));
}

void Player::forget(const QString &url)
{
    m_cache.forget(url);
}

void Player::play(const QString &url, double startSeconds, const QString &title)
{
    if (url.isEmpty())
        return;
    // An engine that is down (crashed past its restart budget, or not yet
    // revived) is started by the explicit act of playing -- otherwise the
    // commands below queue into m_pending forever, as they did when a
    // crash left the engine down with no way back but an app restart.
    if (!m_shuttingDown && m_process.state() == QProcess::NotRunning) {
        m_started = true;
        startEngine();
    }
    // A pending "try once more" belongs to the video it was scheduled for: a new
    // play must not be yanked back to the old row ten seconds later. The timer's own
    // call comes back with the same URL, so its grace survives.
    m_resolveRetry.stop();
    if (url != m_currentUrl)
        m_resolveRetryFor.clear();
    m_position = 0;
    // A new video's first report is a change even if it lands on the same second
    // the last one ended on.
    m_emittedSecond = -1;
    m_duration = 0;
    m_retried = false;
    m_currentUrl = url;
    m_currentTitle = title.isEmpty() ? url : title;
    m_currentStart = startSeconds > 5 ? startSeconds : 0;
    m_mediaTitle = m_currentTitle;
    emit positionChanged();
    emit durationChanged();
    emit mediaTitleChanged();

    Resolves::Entry entry;
    if (m_cache.fresh(url, &entry)) {
        // A fresh entry plays now -- which also cancels any play still
        // waiting on the previous row's resolve. Without this, that stale
        // pending play lands later (acceptResolved, or the 60 s timeout's
        // fallBackToMpv) and hijacks this video with the old row's stream.
        m_playTimeout.stop();
        if (m_awaitingPlay) {
            m_awaitingPlay = false;
            m_pendingPlay = {};
            emit resolvingChanged();
        }
        setUsedCookies(entry.cookies);
        playResolved(entry);
        return;
    }

    // No fresh direct URL. Resolve it OURSELVES and wait, rather than handing mpv
    // the plain URL: mpv would then extract the same video while our own resolve
    // for this row is still in flight, and two extractions of one video throttle
    // each other. Measured: our resolve alone 7.0 s, mpv's alone 13.4 s, the two
    // together 23.5 s -- and 73 s each with three in flight. One at a time.
    m_pendingPlay = {url};
    if (!m_awaitingPlay) {
        m_awaitingPlay = true;
        emit resolvingChanged();
    }
    m_playTimeout.start(kPlayResolveTimeoutMs);
    if (m_resolving == url && (m_resolve.state() != QProcess::NotRunning || m_probeReply))
        return;            // already on its way: just wait for it
    startResolve(url, hasCookieSource());   // otherwise this row wins the race
}

// Load a resolved entry straight into the engine: the ~1 s path. m_currentUrl,
// m_currentStart and m_currentTitle belong to the play this was resolved for, and
// are still current when it lands -- play() sets them on every call, so a late
// resolve for a row the user has moved away from cannot start the wrong video.
void Player::playResolved(const Resolves::Entry &entry)
{
    QJsonObject options;
    if (!m_currentTitle.isEmpty())
        options.insert(QStringLiteral("force-media-title"), m_currentTitle);
    // The value has to be a STRING: mpv's per-file options object rejects a JSON
    // number for a time-valued option with `invalid parameter` (measured against
    // mpv 0.41: {"start":40} fails, {"start":"40"} works), and the whole loadfile
    // then does nothing at all.
    if (m_currentStart > 0)
        options.insert(QStringLiteral("start"), QString::number(m_currentStart, 'f', 3));
    if (!entry.audio.isEmpty())
        options.insert(QStringLiteral("audio-file"), entry.audio);
    // From what actually happened, not from what is configured.
    setUsedCookies(entry.cookies);
    m_mediaTitle = m_currentTitle;
    // `replace` so the new entry starts immediately instead of being appended to
    // an idle playlist; the app's own list is the source of order.
    send({QStringLiteral("loadfile"), entry.video, QStringLiteral("replace"), -1, options});
    send({QStringLiteral("set_property"), QStringLiteral("pause"), false});
}

// The last resort: let mpv extract the URL itself. It is not faster than our own
// resolve (13.4 s against 7-13 s), so it happens only when ours has failed or run
// out of time -- and the resolve is killed FIRST, because the point of all this is
// that two extractions never run together.
void Player::fallBackToMpv()
{
    if (m_probeReply) {
        m_probeReply->abort();
        m_probeReply->deleteLater();
        m_probeReply = nullptr;
    }
    if (m_resolve.state() != QProcess::NotRunning) {
        m_discardedResolve = true;
        m_resolve.kill();
        m_resolve.waitForFinished(2000);
    }
    m_resolving.clear();
    m_resolveOwner.clear();
    m_playTimeout.stop();
    const bool wasAwaiting = m_awaitingPlay;
    const QString url = m_pendingPlay.url;
    m_awaitingPlay = false;
    m_pendingPlay = {};
    if (wasAwaiting)
        emit resolvingChanged();
    if (!url.isEmpty())
        replayWithoutCache(url, m_currentStart, m_currentTitle);
    resolveNextInQueue();
}

// A stream that stops with more than a minute of media left did not finish, and the
// URL was being served a second earlier -- so this is not a dead link. What changed
// is what YouTube thinks of the CLIENT: Red measured the same on QtWebEngine (ADR-008,
// 2026-12-01) -- a fingerprint the server stops trusting gets media cut about a
// minute in, on 5 of 12 sessions, as a CLEAN end-file that looks like a finished video.
// So: drop the cached URL, ask again WITH the session (identity is what was judged)
// and resume where it stopped rather than from the top.
void Player::handleCutShort()
{
    const QString url = m_currentUrl;
    const double stoppedAt = m_position;
    qInfo().noquote() << "hurutube: the stream stopped at"
                      << QString::number(stoppedAt, 'f', 1) << "of"
                      << QString::number(m_duration, 'f', 1)
                      << "s -- an attestation cut, not a finished video | host:"
                      << QUrl(url).host() << "| retried:" << m_retried;
    if (url.isEmpty())
        return;

    // It stopped mid-file: the URL is dead for us whatever the cause was.
    forget(url);

    if (m_retried || m_shuttingDown) {
        m_playing = false;
        emit stateChanged();
        setError(tr("YouTube stopped sending the stream after %1 s — that is the player "
                    "attestation check, not a broken link. Press W to play it in the "
                    "browser.").arg(QString::number(stoppedAt, 'f', 0)));
        return;
    }

    m_retried = true;
    m_currentStart = stoppedAt > 5 ? stoppedAt : m_currentStart;
    m_position = 0;
    emit positionChanged();
    m_pendingPlay = {url};
    if (!m_awaitingPlay) {
        m_awaitingPlay = true;
        emit resolvingChanged();
    }
    m_playTimeout.start(kPlayResolveTimeoutMs);
    startResolve(url, hasCookieSource());
}

void Player::replayWithoutCache(const QString &url, double start, const QString &title)
{
    // The pre-resolved URL expired between the resolve and the play (or died
    // mid-flight). Drop it and let mpv resolve through yt-dlp itself: slower,
    // but it cannot be stale.
    forget(url);
    m_retried = true;
    QJsonObject options;
    if (!title.isEmpty())
        options.insert(QStringLiteral("force-media-title"), title);
    // String, not number -- see the note in play().
    if (start > 5)
        options.insert(QStringLiteral("start"), QString::number(start, 'f', 3));
    send({QStringLiteral("loadfile"), url, QStringLiteral("replace"), -1, options});
    send({QStringLiteral("set_property"), QStringLiteral("pause"), false});
}

void Player::togglePause()
{
    send({QStringLiteral("cycle"), QStringLiteral("pause")});
}

void Player::pause()
{
    send({QStringLiteral("set_property"), QStringLiteral("pause"), true});
}

void Player::resume()
{
    send({QStringLiteral("set_property"), QStringLiteral("pause"), false});
}

void Player::stop()
{
    // A play still waiting for its resolve must not begin after the user stopped:
    // the resolve would otherwise land a moment later and start playing on its own.
    m_playTimeout.stop();
    if (m_awaitingPlay) {
        m_awaitingPlay = false;
        m_pendingPlay = {};
        emit resolvingChanged();
    }
    send({QStringLiteral("stop")});
    m_position = 0;
    m_emittedSecond = -1;
    m_playing = false;
    m_paused = false;
    emit positionChanged();
    emit stateChanged();
}

void Player::seekAbsolute(double seconds)
{
    send({QStringLiteral("seek"), seconds, QStringLiteral("absolute")});
}

void Player::seekRelative(double seconds)
{
    send({QStringLiteral("seek"), seconds, QStringLiteral("relative")});
}

void Player::toggleFullscreen()
{
    send({QStringLiteral("cycle"), QStringLiteral("fullscreen")});
}

void Player::setVolume(int volume)
{
    volume = qBound(0, volume, 130);
    if (volume == m_volume)
        return;
    m_volume = volume;
    send({QStringLiteral("set_property"), QStringLiteral("volume"), m_volume});
    emit volumeChanged();
}

void Player::setAudioOnly(bool audioOnly)
{
    if (audioOnly == m_audioOnly)
        return;
    m_audioOnly = audioOnly;
    // Mid-flight this only has to hide the video stream, and mpv stops decoding
    // it once `vid` is "no" -- so the current video keeps playing instead of
    // being cut off, which is what restarting the engine here would do. The
    // format selector still decides what a LATER play downloads, and it is read
    // when the entry is pre-resolved.
    send({QStringLiteral("set_property"), QStringLiteral("vid"),
          audioOnly ? QStringLiteral("no") : QStringLiteral("auto")});
    emit audioOnlyChanged();
}

void Player::handleProperty(int id, const QJsonValue &value)
{
    switch (id) {
    case IdTimePos:
        if (value.isDouble()) {
            m_position = value.toDouble();
            // MPV reports time-pos once per frame (measured: 61 a second on a 60 fps
            // video). The only consumer is the transport clock, which prints whole
            // seconds, so emitting every report re-lays-out that text sixty times a
            // second to show the same number. The full-precision value is still
            // kept: the history write and the resume point use it.
            const int second = int(m_position);
            if (second != m_emittedSecond) {
                m_emittedSecond = second;
                emit positionChanged();
            }
        }
        break;
    case IdDuration:
        if (value.isDouble()) {
            m_duration = value.toDouble();
            emit durationChanged();
        }
        break;
    case IdPause:
        if (value.isBool() && value.toBool() != m_paused) {
            m_paused = value.toBool();
            emit stateChanged();
        }
        break;
    case IdVolume:
        if (value.isDouble()) {
            const int volume = static_cast<int>(value.toDouble());
            if (volume != m_volume) {
                m_volume = volume;
                emit volumeChanged();
            }
        }
        break;
    case IdMediaTitle:
        if (value.isString() && value.toString() != m_mediaTitle) {
            m_mediaTitle = value.toString();
            emit mediaTitleChanged();
        }
        break;
    case IdHwdec:
        if (value.isString() && value.toString() != m_hwdec) {
            m_hwdec = value.toString();
            emit hwdecChanged();
        }
        break;
    case IdVideoParams: {
        const QJsonObject params = value.toObject();
        const int width = params.value(QStringLiteral("w")).toInt();
        const int height = params.value(QStringLiteral("h")).toInt();
        if (width != m_videoWidth || height != m_videoHeight) {
            m_videoWidth = width;
            m_videoHeight = height;
            updateVideoDescription();
        }
        break;
    }
    case IdVideoFormat:
        if (value.isString()) {
            const QString format = value.toString().toUpper();
            if (format != m_videoFormat) {
                m_videoFormat = format;
                updateVideoDescription();
            }
        }
        break;
    case IdIdleActive:
        if (value.isBool()) {
            const bool playing = !value.toBool();
            if (playing != m_playing) {
                m_playing = playing;
                emit stateChanged();
                if (playing) {
                    // The engine loaded something successfully: it has
                    // earned back its crash-restart budget. (Resetting it
                    // at socket-connect instead would let a crash-loop
                    // that dies before loading anything restart forever.)
                    m_engineRestartAttempts = 0;
                    emit started();
                }
            }
        }
        break;
    default:
        break;
    }
}

void Player::handleLine(const QByteArray &line)
{
    const QJsonObject event = QJsonDocument::fromJson(line).object();
    const QString name = event.value(QStringLiteral("event")).toString();

    if (name == QStringLiteral("property-change")) {
        const QString property = event.value(QStringLiteral("name")).toString();
        const QJsonValue value = event.value(QStringLiteral("data"));
        // Map the property name back to the id we registered, so a reply to a
        // different observer ordering cannot land in the wrong slot.
        if (property == QStringLiteral("time-pos"))
            handleProperty(IdTimePos, value);
        else if (property == QStringLiteral("duration"))
            handleProperty(IdDuration, value);
        else if (property == QStringLiteral("pause"))
            handleProperty(IdPause, value);
        else if (property == QStringLiteral("volume"))
            handleProperty(IdVolume, value);
        else if (property == QStringLiteral("media-title"))
            handleProperty(IdMediaTitle, value);
        else if (property == QStringLiteral("hwdec-current"))
            handleProperty(IdHwdec, value);
        else if (property == QStringLiteral("video-params"))
            handleProperty(IdVideoParams, value);
        else if (property == QStringLiteral("video-format"))
            handleProperty(IdVideoFormat, value);
        else if (property == QStringLiteral("idle-active"))
            handleProperty(IdIdleActive, value);
        return;
    }

    if (name == QStringLiteral("end-file")) {
        const QString reason = event.value(QStringLiteral("reason")).toString();
        if (reason == QStringLiteral("eof")) {
            // A clean end is NOT the same as a finished video: an attestation cut
            // arrives as eof too (measured on other Qt clients -- Red ADR-008).
            if (endedEarly(m_position, m_duration)) {
                handleCutShort();
                return;
            }
            emit finished();
            return;
        }
        if (reason == QStringLiteral("error")) {
            // The engine's own words are the only thing that names the cause: mpv
            // puts "loading failed"/"error" in the event, and whatever it wrote to
            // stderr survives here (a refused segment, a dead URL, a codec). Logged
            // for EVERY failed load, including the one that triggers the retry
            // below, so the first (real) reason is never swallowed.
            QString said = event.value(QStringLiteral("error")).toString();
            if (said.isEmpty())
                said = QString::fromUtf8(m_engineError).trimmed();
            m_engineError.clear();
            // mpv can fail a plain watch URL without a word, because its own yt-dlp
            // never prints what it objected to. Our resolver's last words are the
            // only reason left, and they name the cause exactly ("Sign in to confirm
            // you're not a bot") instead of leaving "no reason given".
            if (said.isEmpty())
                said = m_lastResolveError;
            qInfo().noquote() << "hurutube: the engine ended the stream as an error"
                              << (said.isEmpty() ? QStringLiteral("(no reason given)") : said)
                              << "| host:" << QUrl(m_currentUrl).host()
                              << "| pos:" << m_position << "of" << m_duration
                              << "| retried:" << m_retried;
            // A dead pre-resolved URL is the likeliest cause, and it is worth
            // one slow retry rather than an error the user cannot act on.
            if (!m_retried && !m_currentUrl.isEmpty()) {
                replayWithoutCache(m_currentUrl, m_currentStart, m_currentTitle);
                return;
            }
            // Both attempts failed. If YouTube is refusing to resolve this video at
            // all -- the bot-check window -- that is usually over in seconds, so one
            // delayed resolve is worth trying before the run stops: measured, one
            // such window left a whole run idle for three hours, and the same video
            // resolved on every rung minutes later. Spent once per video.
            if (!m_currentUrl.isEmpty() && m_resolveRetryFor != m_currentUrl
                && !m_shuttingDown) {
                m_resolveRetryFor = m_currentUrl;
                qInfo().noquote() << "hurutube: the resolve itself failed; trying once more in"
                                  << (kResolveRetryMs / 1000) << "s";
                m_resolveRetry.start(kResolveRetryMs);
                m_playing = false;
                emit stateChanged();
                return;
            }
            // Say what went wrong rather than looking like a finished video.
            if (endedEarly(m_position, m_duration)) {
                setError(tr("YouTube stopped sending the stream after %1 s — that is the "
                            "player attestation check, not a broken link. Press W to play "
                            "it in the browser.")
                             .arg(QString::number(m_position, 'f', 0)));
            } else {
                setError(tr("mpv could not play that video%1")
                             .arg(said.isEmpty() ? QString() : QStringLiteral(": ") + said));
            }
            m_playing = false;
            emit stateChanged();
        }
        return;
    }

    if (name.isEmpty()) {
        // A reply to one of our commands.
        const QJsonValue error = event.value(QStringLiteral("error"));
        if (error.isString() && error.toString() != QStringLiteral("success"))
            setError(QStringLiteral("mpv: %1").arg(error.toString()));
    }
}
