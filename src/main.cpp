// hurutube — a small YouTube player: search, watch, and nothing that gets in
// the way. Video plays through mpv (VA-API), so the window is a browser and a
// remote control rather than a video surface.

#include <QCommandLineOption>
#include <QCommandLineParser>
#include <QDir>
#include <QFileInfo>
#include <QGuiApplication>
#include <QIcon>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLockFile>
#include <QProcess>
#include <QSocketNotifier>
#include <QStandardPaths>
#include <QQmlApplicationEngine>
#include <QQmlContext>
#include <QTextStream>
#include <QTimer>

#include <csignal>
#include <fcntl.h>
#include <functional>
#include <memory>
#include <unistd.h>

#ifndef HURUTUBE_VERSION
#define HURUTUBE_VERSION "0.1.19"
#endif

#include "codec.h"
#include "config.h"
#include "cookies.h"
#include "channelsync.h"
#include "cookierefresh.h"
#include "feeds.h"
#include "history.h"
#include "player.h"
#include "search.h"
#include "subscriptions.h"
#include "theme.h"

namespace {

// Which application class the run needs.
//
// A GUI application needs a platform plugin, and with no display it ABORTS
// before main() can print anything -- including for the headless commands. That
// was not theoretical: the packaged `hurutube --status` core-dumped in a
// container (no WAYLAND_DISPLAY, no X) while working perfectly in a terminal on
// the desktop, because a terminal there still has a session. The window needs
// QGuiApplication; everything else needs only QCoreApplication, so the class is
// chosen from the arguments before anything is constructed.
bool needsGui(int argc, char *argv[])
{
    for (int i = 1; i < argc; ++i) {
        const QString argument = QString::fromLocal8Bit(argv[i]);
        // --search prints and exits (it no longer needs --no-window to mean
        // that), in its --search=… and -s/… attached forms too.
        if (argument == QLatin1String("--no-window") || argument == QLatin1String("--status")
            || argument == QLatin1String("--history") || argument == QLatin1String("--help")
            || argument == QLatin1String("-h") || argument == QLatin1String("--version")
            || argument == QLatin1String("--search") || argument.startsWith(QStringLiteral("--search="))
            || argument == QLatin1String("-s")
            || (argument.startsWith(QStringLiteral("-s")) && argument.size() > 2
                && !argument.startsWith(QStringLiteral("--"))))
            return false;
    }
    return true;
}

// A SIGTERM (a session shutdown, or a script stopping the app) otherwise ends
// the process without running a single destructor, so the playback engine
// outlives the app still holding its IPC socket -- measured: two orphaned mpv
// processes after a few test runs. Quitting through the event loop instead lets
// Player's destructor stop the engine. (Player also clears leftovers at startup,
// because SIGKILL and a crash cannot be caught at all.)
//
// The handler itself may only touch async-signal-safe things, and
// QCoreApplication::quit() is not one of them (it takes locks and posts
// events). So the handler writes a byte to a self-pipe -- write() is safe --
// and a QSocketNotifier in main() turns that into quit() on the event loop,
// where it belongs.
int g_signalPipeWrite = -1;

void requestQuit(int)
{
    if (g_signalPipeWrite >= 0) {
        const char byte = 'q';
        const ssize_t ignored = ::write(g_signalPipeWrite, &byte, 1);
        (void)ignored;
    }
}

// Headless runs, so every path (network, parsing, refusal rules) can be driven
// from a shell and checked without a display. Exits 0 or 1 with the error on
// stderr -- the pattern the user's other apps use.
int runHeadless(Search &search, const std::function<void(Search &)> &launch, bool asJson)
{
    int exitCode = 1;
    QObject::connect(&search, &Search::resultsReady, &search,
                     [&](const QVariantList &entries, const QString &heading) {
                         if (asJson) {
                             QJsonArray array;
                             for (const QVariant &entry : entries)
                                 array.append(QJsonObject::fromVariantMap(entry.toMap()));
                             QJsonObject root;
                             root.insert(QStringLiteral("heading"), heading);
                             root.insert(QStringLiteral("entries"), array);
                             QTextStream(stdout) << QJsonDocument(root).toJson(QJsonDocument::Compact)
                                                 << Qt::endl;
                         } else {
                             QTextStream(stdout) << heading << Qt::endl;
                             for (const QVariant &entry : entries) {
                                 const QVariantMap row = entry.toMap();
                                 QTextStream(stdout)
                                     << row.value(QStringLiteral("id")).toString() << "  "
                                     << row.value(QStringLiteral("duration")).toString().leftJustified(8)
                                     << row.value(QStringLiteral("channel")).toString().leftJustified(24)
                                     << row.value(QStringLiteral("title")).toString() << Qt::endl;
                             }
                         }
                         exitCode = 0;
                         QCoreApplication::quit();
                     });
    QObject::connect(&search, &Search::videoReady, &search, [&](const QVariantMap &entry) {
        if (asJson)
            QTextStream(stdout) << QJsonDocument(QJsonObject::fromVariantMap(entry)).toJson(
                                       QJsonDocument::Compact)
                                << Qt::endl;
        else
            QTextStream(stdout) << entry.value(QStringLiteral("url")).toString() << Qt::endl;
        exitCode = 0;
        QCoreApplication::quit();
    });
    QObject::connect(&search, &Search::shortsRefused, &search, [&](const QString &id) {
        QTextStream(stderr) << "error: Shorts are blocked by design"
                            << (id.isEmpty() ? QString() : QStringLiteral(" (/shorts/%1)").arg(id))
                            << Qt::endl;
        exitCode = 1;
        QCoreApplication::quit();
    });
    QObject::connect(&search, &Search::failed, &search, [&](const QString &message) {
        QTextStream(stderr) << "error: " << message << Qt::endl;
        exitCode = 1;
        QCoreApplication::quit();
    });

    // Ask once the event loop is running, so the reply has somewhere to land.
    QTimer::singleShot(0, &search, [&search, &launch] { launch(search); });
    QCoreApplication::exec();
    return exitCode;
}

void printHistory(const History &history, bool asJson)
{
    const QVariantList entries = history.entries();
    if (asJson) {
        QJsonArray array;
        for (const QVariant &entry : entries)
            array.append(QJsonObject::fromVariantMap(entry.toMap()));
        QTextStream(stdout) << QJsonDocument(array).toJson(QJsonDocument::Compact) << Qt::endl;
        return;
    }
    if (entries.isEmpty())
        QTextStream(stdout) << "(nothing watched yet)" << Qt::endl;
    for (const QVariant &value : entries) {
        const QVariantMap row = value.toMap();
        QTextStream(stdout) << row.value(QStringLiteral("id")).toString() << "  "
                            << Search::formatDuration(row.value(QStringLiteral("position")).toDouble())
                                   .leftJustified(8)
                            << row.value(QStringLiteral("channel")).toString().leftJustified(24)
                            << row.value(QStringLiteral("title")).toString() << Qt::endl;
    }
}

// The codec the user asked for: `codec = ...` in config.toml, or HURUTUBE_CODEC
// for verification runs that must not edit that file -- it is read-only on purpose
// (config.h) because it also holds cookie settings.
Codec::Preference configuredCodec()
{
    const QByteArray fromEnv = qgetenv("HURUTUBE_CODEC");
    if (!fromEnv.isEmpty())
        return Codec::fromConfig(QString::fromLocal8Bit(fromEnv));
    return Codec::fromConfig(Config::read(QStringLiteral("codec")));
}

// What an agent needs to confirm hardware playback is possible on this machine,
// and what the app would actually use.
int printStatus(const QString &mpv, const QString &ytdlp)
{
    auto firstLine = [](const QString &program, const QStringList &arguments) {
        QProcess process;
        process.start(program, arguments);
        if (!process.waitForFinished(3000))
            return QStringLiteral("(no answer)");
        const QString output = QString::fromUtf8(process.readAllStandardOutput()).trimmed();
        return output.section(QLatin1Char('\n'), 0, 0);
    };
    const QString renderNode = [] {
        QDir dri(QStringLiteral("/dev/dri"));
        for (const QString &name : dri.entryList({QStringLiteral("renderD*")}, QDir::System))
            return QStringLiteral("/dev/dri/") + name;
        return QStringLiteral("(none)");
    }();

    QTextStream(stdout) << "mpv:        " << firstLine(mpv, {QStringLiteral("--version")}) << Qt::endl
                        << "yt-dlp:     " << firstLine(ytdlp, {QStringLiteral("--version")}) << Qt::endl
                        << "render:     " << renderNode << Qt::endl;

    // Which YouTube session the app would actually use. Printed because it is the
    // one setting that decides whether age-gated and members-only videos work --
    // and because "something was found" and "it is a session" are different
    // answers, which is the whole point of describing it from the file's contents.
    QString cookieKind;
    const QString cookieSource = Cookies::resolve(&cookieKind);
    QTextStream(stdout) << "cookies:    " << Cookies::describe(cookieSource, cookieKind) << Qt::endl;

    // The VA-API profiles that decide whether the streams YouTube serves can be
    // decoded on the GPU instead of the CPU -- and, from the same answer, the codec
    // this machine will be asked for. One probe, one parse (codec.cpp), so the
    // status line cannot disagree with what playback does.
    const Codec::Capability capability = Codec::probe();
    QStringList profiles;
    if (capability.h264)
        profiles << QStringLiteral("VAProfileH264High");
    if (capability.vp9)
        profiles << QStringLiteral("VAProfileVP9Profile0");
    if (capability.av1)
        profiles << QStringLiteral("VAProfileAV1Profile0");
    QTextStream(stdout) << "vaapi-vld:  "
                        << (profiles.isEmpty() ? QStringLiteral("(none found — software decode)")
                                               : profiles.join(QLatin1Char(' ')))
                        << Qt::endl;
    QTextStream(stdout) << "codec:      " << Codec::describe(configuredCodec(), capability)
                        << Qt::endl;
    QTextStream(stdout) << "note:       the app reports the codec it is really using in its "
                           "footer (hwdec-current), never an assumption"
                        << Qt::endl;
    return renderNode == QStringLiteral("(none)") ? 1 : 0;
}

}  // namespace

int main(int argc, char *argv[])
{
    const bool gui = needsGui(argc, argv);
    std::unique_ptr<QCoreApplication> application(
        gui ? static_cast<QCoreApplication *>(new QGuiApplication(argc, argv))
            : static_cast<QCoreApplication *>(new QCoreApplication(argc, argv)));
    QCoreApplication &app = *application;
    app.setApplicationName(QStringLiteral("hurutube"));
    app.setApplicationVersion(QStringLiteral(HURUTUBE_VERSION));
    app.setOrganizationName(QStringLiteral("hurunagus"));

    // One window per user. The mpv IPC socket path is fixed, so a second
    // GUI instance would SIGTERM the first instance's engine (the stale-
    // engine sweep cannot tell them apart) and both would rewrite the same
    // state files last-writer-wins. Headless commands stay unlocked: they
    // only read, or search without touching the engine/socket.
    std::unique_ptr<QLockFile> instanceLock;
    if (gui) {
        const QString runtimeDir = QStandardPaths::writableLocation(QStandardPaths::RuntimeLocation);
        const QString lockPath =
            !runtimeDir.isEmpty()
                ? runtimeDir + QStringLiteral("/hurutube.lock")
                : QStandardPaths::writableLocation(QStandardPaths::GenericStateLocation)
                      + QStringLiteral("/hurutube/hurutube.lock");
        QDir().mkpath(QFileInfo(lockPath).absolutePath());
        instanceLock = std::make_unique<QLockFile>(lockPath);
        if (!instanceLock->tryLock(100)) {
            QTextStream(stderr) << "error: hurutube is already running" << Qt::endl;
            return 1;
        }
    }

    // SIGTERM/SIGINT -> quit through the event loop, via the self-pipe
    // described at requestQuit(). Installed before anything that cares.
    int signalPipe[2];
    std::unique_ptr<QSocketNotifier> signalNotifier;
    if (::pipe(signalPipe) == 0) {
        for (int fd : signalPipe) {
            ::fcntl(fd, F_SETFL, ::fcntl(fd, F_GETFL) | O_NONBLOCK);
            ::fcntl(fd, F_SETFD, ::fcntl(fd, F_GETFD) | FD_CLOEXEC);
        }
        g_signalPipeWrite = signalPipe[1];
        signalNotifier = std::make_unique<QSocketNotifier>(signalPipe[0], QSocketNotifier::Read,
                                                           &app);
        QObject::connect(signalNotifier.get(), &QSocketNotifier::activated, &app, [fd = signalPipe[0]] {
            char buffer[16];
            while (::read(fd, buffer, sizeof(buffer)) > 0) {
            }
            QCoreApplication::quit();
        });
        std::signal(SIGTERM, requestQuit);
        std::signal(SIGINT, requestQuit);
    }
    // The GUI-only bits: a display name, the Wayland app_id that ties this window
    // to hurutube.desktop, and the themed icon. All three need a QGuiApplication,
    // which a headless run deliberately does not have.
    if (auto *gui = qobject_cast<QGuiApplication *>(&app)) {
        gui->setApplicationDisplayName(QStringLiteral("hurutube"));
        gui->setDesktopFileName(QStringLiteral("hurutube"));
        gui->setWindowIcon(QIcon::fromTheme(QStringLiteral("hurutube")));
    }

    QCommandLineParser parser;
    parser.setApplicationDescription(
        QStringLiteral("A small YouTube player. Video plays in mpv; Shorts are refused."));
    parser.addHelpOption();
    parser.addVersionOption();
    QCommandLineOption searchOption({QStringLiteral("s"), QStringLiteral("search")},
                                    QStringLiteral("search and print the results"), QStringLiteral("query"));
    QCommandLineOption jsonOption(QStringLiteral("json"), QStringLiteral("with --search/--history: print JSON"));
    QCommandLineOption noWindowOption(QStringLiteral("no-window"),
                                      QStringLiteral("do not open the window"));
    QCommandLineOption historyOption(QStringLiteral("history"),
                                     QStringLiteral("print what has been watched, then exit"));
    QCommandLineOption statusOption(QStringLiteral("status"),
                                    QStringLiteral("print the playback stack on this machine, then exit"));
    QCommandLineOption audioOnlyOption(QStringLiteral("audio-only"),
                                       QStringLiteral("start in audio-only mode (no video window)"));
    parser.addOption(searchOption);
    parser.addOption(jsonOption);
    parser.addOption(noWindowOption);
    parser.addOption(historyOption);
    parser.addOption(statusOption);
    parser.addOption(audioOnlyOption);
    parser.addPositionalArgument(QStringLiteral("what"),
                                 QStringLiteral("a YouTube URL or id to play, a playlist/channel URL, "
                                                "or a search phrase"));
    parser.process(app);

    if (parser.isSet(statusOption))
        return printStatus(QStringLiteral("mpv"), QStringLiteral("yt-dlp"));

    History history;
    // Which channels are followed, and their feeds: the subscriptions pane reads
    // both, and neither touches the resolve path.
    Subscriptions subscriptions;
    Feeds feeds;
    // Reading the account's own channel list (once, on demand) so a hundred
    // subscriptions do not have to be typed in one at a time.
    ChannelSync channelSync;
    // Re-exports an aging session jar at startup, through the packaged helper.
    CookieRefresh cookieRefresh;
    // `--history` prints and exits whether or not --no-window is given: a flag
    // that silently does nothing when the window opens is worse than one that
    // does what it says.
    if (parser.isSet(historyOption)) {
        printHistory(history, parser.isSet(jsonOption));
        return 0;
    }

    Theme theme;
    Search youtube;
    Player player;

    // One cookie source, given to both engines: the inner API needs no cookies,
    // but yt-dlp does for restricted videos, and mpv resolves through yt-dlp when
    // it has to. Resolved rather than merely configured -- an explicit setting
    // wins, then a cookies file that really carries a session, then Firefox, then
    // another player's setting (cookies.h holds the order and the reasons). With
    // nothing found the app is an anonymous client, which is a working state and
    // not a failure: the window says which one it is instead of implying either.
    QString cookieKind;
    const QString cookieSource = Cookies::resolve(&cookieKind);
    const bool cookieIsFile = cookieKind == QStringLiteral("file");
    youtube.setCookies(cookieIsFile ? cookieSource : QString(),
                       cookieIsFile ? QString() : cookieSource);
    player.setCookieSource(cookieIsFile ? cookieSource : QString(),
                           cookieIsFile ? QString() : cookieSource);
    // Set before start(): the preference is part of the engine's command line, and
    // with the engine not yet running there is nothing to restart.
    player.setCodecPreference(configuredCodec());

    const QString query = parser.value(searchOption).trimmed();
    const bool asJson = parser.isSet(jsonOption);
    // --search means "print the results": headless on its own. (It used to
    // need --no-window too, and without it opened the GUI and ignored the
    // query -- the opposite of what its help text says.)
    if (!query.isEmpty()) {
        const QString wanted = query;
        return runHeadless(youtube, [wanted](Search &s) { s.open(wanted); }, asJson);
    }

    const QStringList positional = parser.positionalArguments();
    const QString argument = positional.isEmpty() ? QString() : positional.first();
    const QString kind = Search::classify(argument);
    const bool argumentIsSearch = !argument.isEmpty() && kind == QStringLiteral("search");

    if (!argument.isEmpty() && parser.isSet(noWindowOption)) {
        const QString wanted = argument;
        return runHeadless(youtube, [wanted](Search &s) { s.open(wanted); }, asJson);
    }

    QQmlApplicationEngine engine;
    engine.rootContext()->setContextProperty(QStringLiteral("theme"), &theme);
    engine.rootContext()->setContextProperty(QStringLiteral("player"), &player);
    engine.rootContext()->setContextProperty(QStringLiteral("youtube"), &youtube);
    engine.rootContext()->setContextProperty(QStringLiteral("history"), &history);
    engine.rootContext()->setContextProperty(QStringLiteral("subscriptions"), &subscriptions);
    engine.rootContext()->setContextProperty(QStringLiteral("feeds"), &feeds);
    engine.rootContext()->setContextProperty(QStringLiteral("channelSync"), &channelSync);
    // The cookies FILE, when that is what the source is: the only shape
    // ChannelSync can read (a browser's own store is the keyring's business).
    engine.rootContext()->setContextProperty(QStringLiteral("cookiesFile"),
                                             cookieIsFile ? cookieSource : QString());
    engine.rootContext()->setContextProperty(QStringLiteral("initialQuery"),
                                             argumentIsSearch ? argument : QString());
    engine.rootContext()->setContextProperty(QStringLiteral("initialUrl"),
                                             argumentIsSearch ? QString() : argument);
    engine.rootContext()->setContextProperty(QStringLiteral("startAudioOnly"),
                                             parser.isSet(audioOnlyOption));
    // What the cookie source can actually do, for the status line. A string, not a
    // live object: the config is read-only and the source cannot change while the
    // app runs, so there is nothing to notify about.
    engine.rootContext()->setContextProperty(QStringLiteral("cookieStatus"),
                                             Cookies::describe(cookieSource, cookieKind));
    // What codec will be asked for and why, from VA-API's answer rather than from a
    // guess about the machine's generation.
    engine.rootContext()->setContextProperty(QStringLiteral("codecStatus"),
                                             player.codecStatus());
    // Whether a video that ends starts the next row. Off by default -- an app that
    // keeps playing after you looked away is the wrong default on these boxes --
    // `autoplay = on` in config.toml turns it on every time the app starts, and N
    // (or the footer button) flips it for the session. Read here rather than in QML
    // because the file is C++'s to read.
    engine.rootContext()->setContextProperty(QStringLiteral("autoplayDefault"),
                                             Config::flag(QStringLiteral("autoplay"), false));
    engine.rootContext()->setContextProperty(QStringLiteral("cookieRefresh"), &cookieRefresh);

    // The engine comes up here, after the cookie source is set: setCookieSource()
    // restarts a *running* engine when the source changes, so starting it in the
    // constructor made that setter kill the engine it had just started (and the
    // restart was then skipped if mpv had not finished dying).
    player.start();

    // Loaded through the QML module, not by a qrc:/ URL: the module's files are
    // compiled at build time, which keeps a stale per-user QML cache from serving
    // the previous build's UI.
    engine.loadFromModule("hurutube", "Main");
    if (engine.rootObjects().isEmpty())
        return 1;

    // A session jar is a snapshot and session cookies rotate, so a jar older than
    // `cookies_refresh_days` (default 7, `0` = never) is re-exported at startup, in
    // the background, through the helper the package installs. Nothing waits on it:
    // a stale jar still resolves, it just resolves worse -- measured 2026-12-09, the
    // 403-vs-206 difference between an anonymous client and one holding a session.
    QObject::connect(&cookieRefresh, &CookieRefresh::done, &cookieRefresh, [](const QString &m, bool err) {
        qInfo().noquote() << (err ? "hurutube: cookie refresh failed:" : "hurutube: cookie refresh:")
                          << m;
    });
    if (cookieIsFile) {
        cookieRefresh.run(cookieSource, Config::read(QStringLiteral("cookies_from")),
                          Config::number(QStringLiteral("cookies_refresh_days"), 7));
    }

    return app.exec();
}
