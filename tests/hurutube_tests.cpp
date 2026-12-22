#include <QtTest>

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QTemporaryDir>

#include <functional>

#include "codec.h"
#include "config.h"
#include "cookies.h"
#include "channelsync.h"
#include "cookierefresh.h"
#include "feeds.h"
#include "history.h"
#include "player.h"
#include "restartprocess.h"
#include "resolves.h"
#include "search.h"
#include "subscriptions.h"
#include "theme.h"

// Captures warnings so a test can assert that a fix is quiet when it should be.
namespace {
QStringList g_warnings;
void captureWarnings(QtMsgType type, const QMessageLogContext &, const QString &message)
{
    if (type == QtWarningMsg)
        g_warnings.append(message);
}
}  // namespace

// Everything here is pure or file-local: the fixture payloads are real replies
// captured from YouTube and yt-dlp, so the parsers are tested against the shape
// the services actually send rather than against a hand-written idea of it.
class HurutubeTests : public QObject {
    Q_OBJECT

private slots:
    void searchRowsComeFromTheFixture();
    void shortsAreNeverListed();
    void shortsLinksAreRefused();
    void urlsAndIdsAreClassified();
    void durationTextRoundTrips();
    void flatListRowsFromYtdlp();
    void historyRemembersAndResumes();
    void historyResumeRule();
    void historyQuietWhenNothingMoved();
    void historySurvivesAWriteAndRead();
    void historyDropsEntriesItCannotUse();
    void cookiesAreCountedByName();
    void cookiesDescribeTellsTheTruth();
    void cookiesLadderHonoursExplicitConfig();
    void cookiesLadderDoesNotLetAVisitorFileShadowFirefox();
    void cookiesLadderInheritsAndEndsEmpty();
    void channelSyncReadsTheChannelList();
    void channelSyncCookieHeaderIsSessionOnly();
    void configNumberReader();
    void cookieRefreshUsesTheJarAge();
    void playerEndedEarlyIsACut();
    void restartReplacesARunningProcess();
    void restartStartsDirectlyWhenNothingIsRunning();
    void restartDoesNotWarnWhenItCanJustStart();
    void restartTellsItsCallerWhichProcessItStarted();
    void clientLadderIsQualityFirstAndEndsInAFetchableClient();
    void clientLadderPushesARefusedDefaultClientDown();
    void clientWallIsToldApartFromAVideoThatIsSimplyUnavailable();
    void codecConfigWordsAreRead();
    void autoplayFlagIsReadAndFallsBackToTheCallersDefault();
    void themePixelFamilyFallsBackWithoutAGui();
    void themeWatcherFollowsTheThemeFile();
    void codecAutoFollowsTheDriverNotTheModel();
    void codecOnlyDecodingEntrypointsCount();
    void codecSelectorAlwaysKeepsAWayToPlay();
    void codecCycleVisitsEveryChoiceAndReturns();
    void codecWordingMatchesTheDecision();
    void codecLegacyIntelDriverPrefersH264();
    void resolvesKeepFreshEntriesAcrossRuns();
    void resolvesDropExpiredEntriesOnLoad();
    void resolvesIgnoreACorruptFile();
    void resolvesCapWhatTheyKeepAndForgetOnDemand();
    void subscriptionsAddDedupeAndPersist();
    void subscriptionsLearnTheChannelName();
    void subscriptionsChannelIdsAreRecognised();
    void feedRowsComeFromTheRealReply();
    void feedListHidesUnfollowedChannels();
    void feedRefreshWalksTheChannelsOldestFirst();
    void feedCacheSurvivesARestart();
    void feedCacheKeepsAChannelThatNeverPosts();

private:
    static QByteArray fixture(const QString &name)
    {
        QFile file(fixturePath(name));
        if (!file.open(QIODevice::ReadOnly))
            return {};
        return file.readAll();
    }

    static QString fixturePath(const QString &name)
    {
        return QStringLiteral(HURUTUBE_FIXTURE_DIR "/") + name;
    }

    // A home directory the ladder can be driven against: every path it looks at
    // is relative to the home it is given, so the order can be exercised without
    // going near the real one.
    static void writeFile(const QString &path, const QString &contents)
    {
        QDir().mkpath(QFileInfo(path).absolutePath());
        QFile file(path);
        if (file.open(QIODevice::WriteOnly | QIODevice::Truncate))
            file.write(contents.toUtf8());
    }

    static void copyFixture(const QString &name, const QString &destination)
    {
        writeFile(destination, QString::fromUtf8(fixture(name)));
    }
};

void HurutubeTests::searchRowsComeFromTheFixture()
{
    const QByteArray payload = fixture(QStringLiteral("innertube-search.json"));
    QVERIFY(!payload.isEmpty());

    const QVariantList rows = Search::parseSearchResponse(payload);
    // The captured reply holds 17 videos; anything less means rows were dropped.
    QVERIFY2(rows.size() >= 15, qPrintable(QStringLiteral("only %1 rows").arg(rows.size())));

    for (const QVariant &value : rows) {
        const QVariantMap row = value.toMap();
        const QString id = row.value(QStringLiteral("id")).toString();
        QCOMPARE(id.size(), 11);
        QVERIFY(!row.value(QStringLiteral("title")).toString().isEmpty());
        QVERIFY(!row.value(QStringLiteral("channel")).toString().isEmpty());
        QVERIFY(row.value(QStringLiteral("url")).toString().endsWith(id));
        QVERIFY(row.value(QStringLiteral("thumbnail")).toString().contains(id));
        // The list needs seconds to draw a resume marker.
        QVERIFY(row.value(QStringLiteral("seconds")).toDouble() > 0);
    }
}

// The Shorts block, proven against a real reply: every Shorts item in the
// payload is looked up by id, and none of them may have become a row. This is
// the structural claim -- Shorts are not filtered out, they are never read.
void HurutubeTests::shortsAreNeverListed()
{
    // Captured from a query that is mostly Shorts: 12 videos, 30 Shorts.
    const QByteArray payload = fixture(QStringLiteral("innertube-search-shorts.json"));
    QVERIFY(!payload.isEmpty());

    const QJsonObject root = QJsonDocument::fromJson(payload).object();
    QSet<QString> shortsIds;
    std::function<void(const QJsonValue &)> walk = [&](const QJsonValue &value) {
        if (value.isObject()) {
            const QJsonObject object = value.toObject();
            for (auto it = object.constBegin(); it != object.constEnd(); ++it) {
                if (it.key() == QStringLiteral("shortsLockupViewModel")) {
                    const QString entity = it.value().toObject()
                                               .value(QStringLiteral("entityId"))
                                               .toString();
                    // "shorts-shelf-item-<videoId>"
                    if (entity.size() > 11)
                        shortsIds.insert(entity.right(11));
                }
                walk(it.value());
            }
        } else if (value.isArray()) {
            for (const QJsonValue &entry : value.toArray())
                walk(entry);
        }
    };
    walk(root);
    QVERIFY2(!shortsIds.isEmpty(), "the fixture should contain Shorts to prove the point");

    for (const QVariant &value : Search::parseSearchResponse(payload)) {
        const QString id = value.toMap().value(QStringLiteral("id")).toString();
        QVERIFY2(!shortsIds.contains(id), qPrintable(QStringLiteral("Short %1 was listed").arg(id)));
    }
}

void HurutubeTests::shortsLinksAreRefused()
{
    QCOMPARE(Search::classify(QStringLiteral("https://www.youtube.com/shorts/gWkXJYHG6Sw")),
             QStringLiteral("shorts"));
    QCOMPARE(Search::classify(QStringLiteral("youtube.com/shorts/gWkXJYHG6Sw")),
             QStringLiteral("shorts"));
    // A Shorts URL carries a real video id, so the refusal has to win over the
    // id patterns rather than fall through to them.
    QCOMPARE(Search::videoId(QStringLiteral("https://www.youtube.com/shorts/gWkXJYHG6Sw")),
             QStringLiteral("gWkXJYHG6Sw"));
    QCOMPARE(Search::classify(QStringLiteral("https://m.youtube.com/shorts/abc_-DEF123?feature=share")),
             QStringLiteral("shorts"));
}

void HurutubeTests::urlsAndIdsAreClassified()
{
    QCOMPARE(Search::classify(QStringLiteral("https://www.youtube.com/watch?v=aqz-KE-bpKQ")),
             QStringLiteral("video"));
    QCOMPARE(Search::classify(QStringLiteral("https://youtu.be/aqz-KE-bpKQ")), QStringLiteral("video"));
    QCOMPARE(Search::classify(QStringLiteral("aqz-KE-bpKQ")), QStringLiteral("video"));
    QCOMPARE(Search::classify(QStringLiteral("https://www.youtube.com/playlist?list=PLrAXtmErZgOeiKm4sgNOknGvNjby9efdf")),
             QStringLiteral("playlist"));
    QCOMPARE(Search::classify(QStringLiteral("https://www.youtube.com/@LinusTechTips")),
             QStringLiteral("channel"));
    QCOMPARE(Search::classify(QStringLiteral("https://www.youtube.com/channel/UCXuqSBlHAE6Xw-yeJAkLwmA")),
             QStringLiteral("channel"));
    QCOMPARE(Search::classify(QStringLiteral("kdenlive tutorial")), QStringLiteral("search"));
    QCOMPARE(Search::classify(QString()), QStringLiteral("unknown"));
    QCOMPARE(Search::videoId(QStringLiteral("https://www.youtube.com/watch?v=aqz-KE-bpKQ&t=42s")),
             QStringLiteral("aqz-KE-bpKQ"));
}

void HurutubeTests::durationTextRoundTrips()
{
    QCOMPARE(Search::secondsFromText(QStringLiteral("23:56")), 1436.0);
    QCOMPARE(Search::secondsFromText(QStringLiteral("1:02:03")), 3723.0);
    QCOMPARE(Search::secondsFromText(QStringLiteral("0:07")), 7.0);
    QCOMPARE(Search::secondsFromText(QString()), 0.0);
    QCOMPARE(Search::secondsFromText(QStringLiteral("nonsense")), 0.0);
    QCOMPARE(Search::formatDuration(1436), QStringLiteral("23:56"));
    QCOMPARE(Search::formatDuration(3723), QStringLiteral("1:02:03"));
    QCOMPARE(Search::formatDuration(0), QString());
    QCOMPARE(Search::formatViews(1500000), QStringLiteral("1.5M views"));
    QCOMPARE(Search::formatViews(68000), QStringLiteral("68K views"));
    QCOMPARE(Search::formatViews(915), QStringLiteral("915 views"));
}

void HurutubeTests::flatListRowsFromYtdlp()
{
    const QByteArray payload = fixture(QStringLiteral("ytdlp-channel.json"));
    QVERIFY(!payload.isEmpty());

    const QVariantList rows = Search::parseFlatList(payload);
    QCOMPARE(rows.size(), 5);
    const QVariantMap first = rows.first().toMap();
    QCOMPARE(first.value(QStringLiteral("id")).toString(), QStringLiteral("qiLUvCt3k6g"));
    // yt-dlp gives numbers where the API gives text, and the list shows one
    // shape either way.
    QCOMPARE(first.value(QStringLiteral("duration")).toString(), QStringLiteral("1:09:42"));
    QVERIFY(first.value(QStringLiteral("seconds")).toDouble() > 4000);
    QCOMPARE(rows.at(3).toMap().value(QStringLiteral("views")).toString(), QStringLiteral("2.3M views"));
}

void HurutubeTests::historyRemembersAndResumes()
{
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    History history(directory.filePath(QStringLiteral("history.json")));

    QVariantMap row;
    row.insert(QStringLiteral("id"), QStringLiteral("aqz-KE-bpKQ"));
    row.insert(QStringLiteral("title"), QStringLiteral("Big Buck Bunny"));
    row.insert(QStringLiteral("channel"), QStringLiteral("Blender"));
    row.insert(QStringLiteral("seconds"), 634.0);
    history.remember(row);
    QCOMPARE(history.count(), 1);

    history.setPosition(QStringLiteral("aqz-KE-bpKQ"), 120.0, 634.0);
    QCOMPARE(history.positionFor(QStringLiteral("aqz-KE-bpKQ")), 120.0);

    // Remembering again moves it to the front and keeps the position.
    QVariantMap other;
    other.insert(QStringLiteral("id"), QStringLiteral("qiLUvCt3k6g"));
    other.insert(QStringLiteral("title"), QStringLiteral("Something else"));
    history.remember(other);
    QCOMPARE(history.count(), 2);
    history.remember(row);
    QCOMPARE(history.count(), 2);
    QCOMPARE(history.entries().first().toMap().value(QStringLiteral("id")).toString(),
             QStringLiteral("aqz-KE-bpKQ"));
    QCOMPARE(history.entries().first().toMap().value(QStringLiteral("position")).toDouble(), 120.0);
    // Opening it twice is what "watched 2 times" counts.
    QCOMPARE(history.entries().first().toMap().value(QStringLiteral("plays")).toInt(), 2);
    // The stored row carries a playable url even when the remembered row
    // had none (the pane plays from the stored entry).
    QCOMPARE(history.entries().first().toMap().value(QStringLiteral("url")).toString(),
             QStringLiteral("https://www.youtube.com/watch?v=aqz-KE-bpKQ"));

    history.remove(QStringLiteral("qiLUvCt3k6g"));
    QCOMPARE(history.count(), 1);
    history.clear();
    QCOMPARE(history.count(), 0);
}

void HurutubeTests::historyResumeRule()
{
    // Barely started: not worth resuming.
    QCOMPARE(History::resumePoint(3.0, 600.0), 0.0);
    // Past the end credits: it is finished, not resumable.
    QCOMPARE(History::resumePoint(590.0, 600.0), 0.0);
    QCOMPARE(History::resumePoint(120.0, 600.0), 120.0);
    // A live stream has no duration: any real position is worth keeping.
    QCOMPARE(History::resumePoint(300.0, 0.0), 300.0);

    QTemporaryDir directory;
    History history(directory.filePath(QStringLiteral("history.json")));
    QVariantMap row;
    row.insert(QStringLiteral("id"), QStringLiteral("aqz-KE-bpKQ"));
    row.insert(QStringLiteral("title"), QStringLiteral("Big Buck Bunny"));
    history.remember(row);
    // Two seconds in, and near the end: neither may become a resume point, or
    // the app would offer to continue a video the user has barely seen.
    history.setPosition(QStringLiteral("aqz-KE-bpKQ"), 2.0, 600.0);
    QCOMPARE(history.positionFor(QStringLiteral("aqz-KE-bpKQ")), 0.0);
    history.setPosition(QStringLiteral("aqz-KE-bpKQ"), 592.0, 600.0);
    QCOMPARE(history.positionFor(QStringLiteral("aqz-KE-bpKQ")), 0.0);
}

void HurutubeTests::historyQuietWhenNothingMoved()
{
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    History history(directory.filePath(QStringLiteral("history.json")));

    QVariantMap row;
    row.insert(QStringLiteral("id"), QStringLiteral("aqz-KE-bpKQ"));
    row.insert(QStringLiteral("title"), QStringLiteral("Big Buck Bunny"));
    row.insert(QStringLiteral("seconds"), 634.0);
    history.remember(row);
    history.setPosition(QStringLiteral("aqz-KE-bpKQ"), 300.0, 634.0);

    // The window writes the position every five seconds while a video plays -- and
    // while one is PAUSED, where it does not move. Those ticks must not rewrite the
    // file or re-emit changed() to every list bound to it.
    QSignalSpy spy(&history, &History::changed);
    history.setPosition(QStringLiteral("aqz-KE-bpKQ"), 300.0, 634.0);
    history.setPosition(QStringLiteral("aqz-KE-bpKQ"), 300.0, 634.0);
    QCOMPARE(spy.count(), 0);

    // A real move still lands, once.
    history.setPosition(QStringLiteral("aqz-KE-bpKQ"), 305.0, 634.0);
    QCOMPARE(spy.count(), 1);
    QCOMPARE(history.positionFor(QStringLiteral("aqz-KE-bpKQ")), 305.0);
}

void HurutubeTests::historySurvivesAWriteAndRead()
{
    QTemporaryDir directory;
    const QString path = directory.filePath(QStringLiteral("history.json"));

    {
        History history(path);
        QVariantMap row;
        row.insert(QStringLiteral("id"), QStringLiteral("aqz-KE-bpKQ"));
        row.insert(QStringLiteral("title"), QStringLiteral("Big Buck Bunny"));
        row.insert(QStringLiteral("channel"), QStringLiteral("Blender"));
        history.remember(row);
        history.setPosition(QStringLiteral("aqz-KE-bpKQ"), 300.0, 634.0);
    }

    History reopened(path);
    QCOMPARE(reopened.count(), 1);
    QCOMPARE(reopened.positionFor(QStringLiteral("aqz-KE-bpKQ")), 300.0);
    QCOMPARE(reopened.entries().first().toMap().value(QStringLiteral("title")).toString(),
             QStringLiteral("Big Buck Bunny"));

    // The file is written beside the target and renamed, and nothing is left
    // next to it from the write.
    QDir dir(directory.path());
    QCOMPARE(dir.entryList(QDir::Files).size(), 1);
}

void HurutubeTests::historyDropsEntriesItCannotUse()
{
    // An entry with no usable id can never be resumed, matched or removed.
    const QByteArray json = R"({"version":1,"entries":[
        {"id":"short","title":"not an id"},
        {"id":"aqz-KE-bpKQ","title":"kept","position":42}]})";
    const QVariantList entries = History::parse(json);
    QCOMPARE(entries.size(), 1);
    QCOMPARE(entries.first().toMap().value(QStringLiteral("title")).toString(),
             QStringLiteral("kept"));

    // And a file that is not JSON at all is treated as an empty history rather
    // than a reason to refuse to start.
    QCOMPARE(History::parse(QByteArray("not json")).size(), 0);
    QVERIFY(History::serialize(entries).contains("aqz-KE-bpKQ"));

    // An entry with no url (written by a build that did not keep one, or
    // hand-made) gets one rebuilt from its id: the history pane plays from
    // the stored row and refuses it without a url, which is what made pane
    // playback silently do nothing.
    QCOMPARE(entries.first().toMap().value(QStringLiteral("url")).toString(),
             QStringLiteral("https://www.youtube.com/watch?v=aqz-KE-bpKQ"));
}

void HurutubeTests::cookiesAreCountedByName()
{
    // Both counts come from inside the file, and the `#HttpOnly_` rows are the
    // whole point: those are the real session cookies, so a reader that skips
    // every `#` line sees a signed-in export as an empty file.
    int cookies = 0;
    int sessions = 0;
    Cookies::count(fixturePath(QStringLiteral("cookies-visitor.txt")), &cookies, &sessions);
    QCOMPARE(cookies, 3);
    QCOMPARE(sessions, 0);

    Cookies::count(fixturePath(QStringLiteral("cookies-session.txt")), &cookies, &sessions);
    QCOMPARE(cookies, 4);
    QCOMPARE(sessions, 2);

    // A path that is not there is zero, not a crash and not a guess.
    Cookies::count(QStringLiteral("/nonexistent/cookies.txt"), &cookies, &sessions);
    QCOMPARE(cookies, 0);
    QCOMPARE(sessions, 0);

    // A session-named cookie from somebody else's domain proves nothing
    // about a YouTube sign-in (and `evilyoutube.com` is not YouTube).
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString foreign = dir.filePath(QStringLiteral("foreign.txt"));
    writeFile(foreign, QStringLiteral(
                           ".example.com\tTRUE\t/\tTRUE\t1799999999\tSID\tnot-youtube\n"
                           ".evilyoutube.com\tTRUE\t/\tTRUE\t1799999999\t__Secure-1PSID\tnot-youtube\n"
                           ".youtube.com\tTRUE\t/\tTRUE\t1799999999\tCONSENT\tyes\n"));
    Cookies::count(foreign, &cookies, &sessions);
    QCOMPARE(cookies, 3);
    QCOMPARE(sessions, 0);
}

void HurutubeTests::cookiesDescribeTellsTheTruth()
{
    // Anonymous is a working state, and it says so rather than implying breakage.
    QVERIFY(Cookies::describe(QString(), QString()).contains(QStringLiteral("anonymous")));

    // A browser is named and nothing more: nothing here reads a browser's
    // database, so this wording must not claim to know whether it holds a session.
    QCOMPARE(Cookies::describe(QStringLiteral("firefox"), QStringLiteral("browser")),
             QStringLiteral("browser cookies: firefox (sign-in not checked)"));

    // A file of visitor cookies must not read as signed in. That false claim is
    // exactly what this wording exists to prevent.
    const QString visitor =
        Cookies::describe(fixturePath(QStringLiteral("cookies-visitor.txt")), QStringLiteral("file"));
    QVERIFY(visitor.contains(QStringLiteral("no session")));
    QVERIFY(!visitor.startsWith(QStringLiteral("signed in")));

    // A real session says how many cookies and how many of them are the session.
    const QString live =
        Cookies::describe(fixturePath(QStringLiteral("cookies-session.txt")), QStringLiteral("file"));
    QVERIFY(live.startsWith(QStringLiteral("signed in")));
    QVERIFY(live.contains(QStringLiteral("4 cookies")));
    QVERIFY(live.contains(QStringLiteral("2 of them a session")));
}

void HurutubeTests::cookiesLadderHonoursExplicitConfig()
{
    QTemporaryDir home;
    QVERIFY(home.isValid());
    const QString config = home.path() + QStringLiteral("/.config/hurutube/config.toml");

    writeFile(config, QStringLiteral("cookies_from = \"brave\"\n"));
    QString kind;
    QCOMPARE(Cookies::resolve(&kind, home.path()), QStringLiteral("brave"));
    QCOMPARE(kind, QStringLiteral("browser"));

    // A named file wins over a named browser: it is the more specific instruction,
    // and the session check is for sources the app found by itself.
    const QString named = home.path() + QStringLiteral("/exported.txt");
    writeFile(config,
              QStringLiteral("cookies_from = \"brave\"\ncookies_file = \"%1\"\n").arg(named));
    QCOMPARE(Cookies::resolve(&kind, home.path()), named);
    QCOMPARE(kind, QStringLiteral("file"));
}

void HurutubeTests::cookiesLadderDoesNotLetAVisitorFileShadowFirefox()
{
    QTemporaryDir home;
    QVERIFY(home.isValid());
    const QString appCookies = home.path() + QStringLiteral("/.cache/hurutube/cookies.txt");

    // A cookies file is present but carries no session: it must not shadow a
    // browser that can actually serve a signed-in request.
    copyFixture(QStringLiteral("cookies-visitor.txt"), appCookies);
    writeFile(home.path() + QStringLiteral("/.mozilla/firefox/profiles.ini"),
              QStringLiteral("[Profile0]\nPath=abc.default\n"));
    QString kind;
    QCOMPARE(Cookies::resolve(&kind, home.path()), QStringLiteral("firefox"));
    QCOMPARE(kind, QStringLiteral("browser"));

    // Put a session in the same file and it wins: it is a working source, and
    // costs no browser lookup.
    copyFixture(QStringLiteral("cookies-session.txt"), appCookies);
    QCOMPARE(Cookies::resolve(&kind, home.path()), appCookies);
    QCOMPARE(kind, QStringLiteral("file"));
}

void HurutubeTests::cookiesLadderInheritsAndEndsEmpty()
{
    QTemporaryDir home;
    QVERIFY(home.isValid());

    // Nothing of its own: the sibling player's setting is inherited instead of
    // being asked for a second time.
    writeFile(home.path() + QStringLiteral("/.config/huruwave/config.toml"),
              QStringLiteral("cookies_from = \"firefox\"\n"));
    QString kind;
    QCOMPARE(Cookies::resolve(&kind, home.path()), QStringLiteral("firefox"));
    QCOMPARE(kind, QStringLiteral("browser"));

    // A home with nothing in it resolves to nothing -- and clears `kind`, so a
    // caller cannot mistake a stale value for a source that was found.
    QTemporaryDir bare;
    QVERIFY(bare.isValid());
    kind = QStringLiteral("stale");
    QVERIFY(Cookies::resolve(&kind, bare.path()).isEmpty());
    QVERIFY(kind.isEmpty());
}

// /feed/channels: the rows are `channelRenderer` objects inside ~1.9 MB of
// ytInitialData, which is why only the pairs are scanned out of it. The fixture is
// a real answer (three verbatim renderer objects, the surrounding page trimmed).
void HurutubeTests::channelSyncReadsTheChannelList()
{
    QFile file(fixturePath(QStringLiteral("feed-channels.html")));
    QVERIFY2(file.open(QIODevice::ReadOnly), qPrintable(file.fileName()));
    const QByteArray html = file.readAll();

    const QVariantList rows = ChannelSync::parse(html);
    QCOMPARE(rows.size(), 3);
    QCOMPARE(rows.at(0).toMap().value(QStringLiteral("id")).toString(),
             QStringLiteral("UCIg9-a8AotX34IQYtrhSElg"));
    QCOMPARE(rows.at(0).toMap().value(QStringLiteral("title")).toString(),
             QStringLiteral("2b-frnk"));
    QCOMPARE(rows.at(2).toMap().value(QStringLiteral("title")).toString(),
             QStringLiteral("3D Countryballs Animations"));

    // Every row is a channel id: nothing else can become a subscription.
    for (const QVariant &row : rows) {
        const QString id = row.toMap().value(QStringLiteral("id")).toString();
        QVERIFY(id.startsWith(QStringLiteral("UC")));
        QCOMPARE(id.size(), 24);
    }

    // A sign-in page is what an expired session gets instead of a list, and it must
    // not read as an account that follows nobody.
    QVERIFY(ChannelSync::parse(QByteArrayLiteral("<html><body>Sign in</body></html>")).isEmpty());
}

void HurutubeTests::channelSyncCookieHeaderIsSessionOnly()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString jar = dir.path() + QStringLiteral("/cookies.txt");
    const qint64 now = 1800000000;
    writeFile(jar, QStringLiteral(
                       "# Netscape HTTP Cookie File\n"
                       ".youtube.com\tTRUE\t/\tTRUE\t%1\tSID\tabc123\n"
                       "#HttpOnly_.youtube.com\tTRUE\t/\tTRUE\t%1\t__Secure-3PSID\tdef456\n"
                       ".google.com\tTRUE\t/\tTRUE\t%1\tCONSENT\tyes\n"
                       // Another site's cookie, and an expired YouTube one: neither
                       // may travel to YouTube.
                       ".example.com\tTRUE\t/\tTRUE\t%1\tNID\tother\n"
                       ".evilyoutube.com\tTRUE\t/\tTRUE\t%1\tEVIL\tother\n"
                       ".youtube.com\tTRUE\t/\tFALSE\t%2\tOLD\tgone\n"
                       "garbage line\n")
                       .arg(now + 3600).arg(now - 3600));

    const QByteArray header = ChannelSync::cookieHeaderFor(jar, now);
    QVERIFY(header.contains("SID=abc123"));
    // The session cookies are the HttpOnly ones, so that prefix must not be read
    // as a comment.
    QVERIFY(header.contains("__Secure-3PSID=def456"));
    QVERIFY(header.contains("CONSENT=yes"));
    QVERIFY(!header.contains("NID=other"));
    // A lookalike domain merely ending in "youtube.com" is not YouTube.
    QVERIFY(!header.contains("EVIL=other"));
    QVERIFY(!header.contains("OLD=gone"));

    // No file at all is "no header", which makes sync report an honest reason
    // instead of fetching the sign-in page.
    QVERIFY(ChannelSync::cookieHeaderFor(dir.path() + QStringLiteral("/absent.txt"), now).isEmpty());
}

void HurutubeTests::configNumberReader()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString file = dir.path() + QStringLiteral("/config.toml");

    writeFile(file, QStringLiteral("cookies_refresh_days = 7   # a comment\n"));
    QCOMPARE(Config::numberFrom(file, QStringLiteral("cookies_refresh_days"), 3), 7);

    // Absent, and a value that is not a number: both keep the caller's default,
    // because this file cannot be rewritten and a typo must not change behaviour.
    QCOMPARE(Config::numberFrom(file, QStringLiteral("absent"), 3), 3);
    writeFile(file, QStringLiteral("cookies_refresh_days = seven\n"));
    QCOMPARE(Config::numberFrom(file, QStringLiteral("cookies_refresh_days"), 3), 3);

    // 0 is a number and means "never refresh" -- not a missing key.
    writeFile(file, QStringLiteral("cookies_refresh_days = 0\n"));
    QCOMPARE(Config::numberFrom(file, QStringLiteral("cookies_refresh_days"), 3), 0);

    // A quoted value may contain `#`: the parser is structural, not a regex
    // that truncates at the first hash (which the old one did, despite its
    // comment claiming quoted hashes survived).
    writeFile(file, QStringLiteral("cookies_file = \"/tmp/a#b/cookies.txt\"  # mine\n"));
    QCOMPARE(Config::readFrom(file, QStringLiteral("cookies_file")),
             QStringLiteral("/tmp/a#b/cookies.txt"));

    // A bare value still ends at its trailing comment.
    writeFile(file, QStringLiteral("cookies_from = firefox # mine\n"));
    QCOMPARE(Config::readFrom(file, QStringLiteral("cookies_from")), QStringLiteral("firefox"));
}

void HurutubeTests::cookieRefreshUsesTheJarAge()
{
    const qint64 now = 1800000000;
    const qint64 day = 24 * 60 * 60;

    // The age is the EXPORT stamp's, not the jar's: yt-dlp rewrites the jar on every
    // resolve (--cookies), so its mtime records that the app ran, not that a session
    // was exported. Measured 2026-12-09; the stamp is the app's own contract with the
    // helper (bin/refresh-cookies.sh writes it after a real export).
    QCOMPARE(CookieRefresh::stampPathFor(QStringLiteral("/home/d/.cache/hurutube/cookies.txt")),
             QStringLiteral("/home/d/.cache/hurutube/cookies.txt.exported"));

    QVERIFY(!CookieRefresh::isStale(now - 2 * day, now, 7));
    QVERIFY(CookieRefresh::isStale(now - 8 * day, now, 7));
    // Exactly on the boundary counts as stale: the whole point is not to sit one
    // more session on a week-old export.
    QVERIFY(CookieRefresh::isStale(now - 7 * day, now, 7));

    // Never, when asked never; and an absent file is the caller's problem, not a
    // reason to shell out to a browser export.
    QVERIFY(!CookieRefresh::isStale(now - 365 * day, now, 0));
    QVERIFY(!CookieRefresh::isStale(now - 365 * day, now, -1));
    QVERIFY(!CookieRefresh::isStale(0, now, 7));
    // A jar stamped in the future (clock skew) must not spin the refresher.
    QVERIFY(!CookieRefresh::isStale(now + day, now, 7));
}

void HurutubeTests::playerEndedEarlyIsACut()
{
    // The measured shape: media stops about a minute in, whatever the length.
    QVERIFY(Player::endedEarly(60, 600));
    QVERIFY(Player::endedEarly(61.5, 213));
    // A video that ran out, and one that ended a couple of seconds short of the
    // reported duration, are finished videos.
    QVERIFY(!Player::endedEarly(600, 600));
    QVERIFY(!Player::endedEarly(598, 600));
    // Nothing known yet: that is a load failure, which names itself -- not a cut.
    QVERIFY(!Player::endedEarly(0, 600));
    QVERIFY(!Player::endedEarly(60, 0));
}

void HurutubeTests::restartReplacesARunningProcess()
{
    // The case presolve hits when you move through the list quickly: a resolve is
    // still running and must be replaced. Qt's own start() does nothing here --
    // it warns and drops the request -- so the helper stops the old one first.
    QProcess process;
    process.start(QStringLiteral("/usr/bin/sleep"), {QStringLiteral("30")});
    QVERIFY(process.waitForStarted(5000));
    QCOMPARE(process.state(), QProcess::Running);

    Restart::process(process, QStringLiteral("/usr/bin/echo"), {QStringLiteral("replacement")},
                     QStringLiteral("the test"));
    QTRY_COMPARE(process.state(), QProcess::Running);
    QVERIFY(process.waitForFinished(5000));
    QCOMPARE(process.exitCode(), 0);
    QVERIFY(QString::fromUtf8(process.readAllStandardOutput()).contains(QStringLiteral("replacement")));
}

void HurutubeTests::restartStartsDirectlyWhenNothingIsRunning()
{
    QProcess process;
    Restart::process(process, QStringLiteral("/usr/bin/echo"), {QStringLiteral("direct")},
                     QStringLiteral("the test"));
    QTRY_COMPARE(process.state(), QProcess::Running);
    QVERIFY(process.waitForFinished(5000));
    QCOMPARE(process.exitCode(), 0);
    QVERIFY(QString::fromUtf8(process.readAllStandardOutput()).contains(QStringLiteral("direct")));
}

void HurutubeTests::restartDoesNotWarnWhenItCanJustStart()
{
    // A recovery path that cries wolf is worse than Qt's own message, so the
    // ordinary case must be silent.
    g_warnings.clear();
    qInstallMessageHandler(captureWarnings);
    QProcess process;
    Restart::process(process, QStringLiteral("/usr/bin/echo"), {QStringLiteral("quiet")},
                     QStringLiteral("the test"));
    QVERIFY(process.waitForFinished(5000));
    qInstallMessageHandler(nullptr);
    QCOMPARE(g_warnings.size(), 0);
}

void HurutubeTests::restartTellsItsCallerWhichProcessItStarted()
{
    // A start can happen later than the call (the deferred path), and the caller has
    // to know WHICH request the process is now running for -- the URL it was started
    // with, not the one the app wanted a moment ago.
    QProcess process;
    int started = 0;
    Restart::process(process, QStringLiteral("/usr/bin/echo"), {QStringLiteral("hooked")},
                     QStringLiteral("the test"), 1500, [&started] { ++started; });
    QVERIFY(process.waitForFinished(5000));
    QCOMPARE(started, 1);
}

void HurutubeTests::clientLadderIsQualityFirstAndEndsInAFetchableClient()
{
    // The default client is the only one that hands out separate video and audio, so
    // it is tried first; the rest exist because YouTube refuses its URLs to anything
    // but yt-dlp (a successful resolve and a 403 in the engine looked exactly like
    // "it will not play"). The ladder must never be empty, or every play would fall
    // straight to mpv's own, much slower extraction.
    const QStringList ladder = Player::clientLadder();
    QVERIFY(ladder.size() >= 2);
    QVERIFY(ladder.first().isEmpty());                       // yt-dlp's default client
    QCOMPARE(ladder.at(1), QStringLiteral("tv_embedded"));    // 1080p progressive pair
    QCOMPARE(ladder.at(2), QStringLiteral("web_embedded"));   // 1080p, HLS
    QCOMPARE(ladder.last(), QStringLiteral("tv_simply"));     // 360p, the last resort
}

void HurutubeTests::codecConfigWordsAreRead()
{
    // config.toml is read-only, so a word the app does not understand can never be
    // corrected there -- and it must not be able to stop playback either.
    QCOMPARE(Codec::fromConfig(QStringLiteral("auto")), Codec::Preference::Auto);
    QCOMPARE(Codec::fromConfig(QStringLiteral("  AVC  ")), Codec::Preference::Avc);
    QCOMPARE(Codec::fromConfig(QStringLiteral("h264")), Codec::Preference::Avc);
    QCOMPARE(Codec::fromConfig(QStringLiteral("VP9")), Codec::Preference::Vp9);
    QCOMPARE(Codec::fromConfig(QStringLiteral("av1")), Codec::Preference::Av1);
    QCOMPARE(Codec::fromConfig(QString()), Codec::Preference::Auto);
    QCOMPARE(Codec::fromConfig(QStringLiteral("avc1")), Codec::Preference::Auto);  // not a word we defined
    QCOMPARE(Codec::fromConfig(QStringLiteral("hvec")), Codec::Preference::Auto);  // a misspelling
    QCOMPARE(Codec::name(Codec::Preference::Auto), QStringLiteral("auto"));
    QCOMPARE(Codec::name(Codec::Preference::Av1), QStringLiteral("av1"));
}

void HurutubeTests::codecAutoFollowsTheDriverNotTheModel()
{
    // The whole point of the feature: on a GPU that decodes H.264 and nothing newer,
    // `auto` must ask for H.264 instead of quietly handing mpv an AV1 stream to
    // decode on the CPU. Both fixtures are the driver's own answer -- one captured
    // here (Iris Xe), one reconstructed for a Haswell machine.
    const Codec::Capability haswell =
        Codec::fromVainfo(QString::fromUtf8(fixture(QStringLiteral("vainfo-haswell.txt"))));
    QVERIFY(haswell.h264);
    QVERIFY(!haswell.vp9);
    QVERIFY(!haswell.av1);
    QCOMPARE(haswell.driver, QStringLiteral("i965"));
    QCOMPARE(Codec::effective(Codec::Preference::Auto, haswell), Codec::Preference::Avc);

    const Codec::Capability iris =
        Codec::fromVainfo(QString::fromUtf8(fixture(QStringLiteral("vainfo-iris-xe.txt"))));
    QVERIFY(iris.h264);
    QVERIFY(iris.vp9);
    QVERIFY(iris.av1);
    QCOMPARE(iris.driver, QStringLiteral("iHD"));
    QCOMPARE(Codec::effective(Codec::Preference::Auto, iris), Codec::Preference::Auto);

    // No answer: restrict nothing, and do not pretend to know. This is the case the
    // app deliberately refuses to fill in from a CPU model number.
    const Codec::Capability unknown;
    QVERIFY(!unknown.any());
    QVERIFY(unknown.source.isEmpty());
    QCOMPARE(Codec::effective(Codec::Preference::Auto, unknown), Codec::Preference::Auto);

    // An explicit preference is the user's word, including where this GPU cannot
    // decode it in hardware -- overriding the app is allowed, being quiet about the
    // cost is not (the footer says "software").
    QCOMPARE(Codec::effective(Codec::Preference::Av1, haswell), Codec::Preference::Av1);
    QCOMPARE(Codec::effective(Codec::Preference::Vp9, unknown), Codec::Preference::Vp9);
}

void HurutubeTests::codecOnlyDecodingEntrypointsCount()
{
    // Haswell advertises H.264 for encoding as well as decoding. Reading "I can
    // encode this" as "I can decode this" would have the app claim a hardware path
    // that is not there.
    const Codec::Capability encodingOnly = Codec::fromVainfo(QStringLiteral(
        "      VAProfileH264High               : VAEntrypointEncSlice\n"
        "      VAProfileH264Main               : VAEntrypointEncSlice\n"
        "      VAProfileH264High               : VAEntrypointFEI\n"
        "      VAProfileVP9Profile0            : VAEntrypointEncSlice\n"));
    QVERIFY(!encodingOnly.any());
    QCOMPARE(Codec::effective(Codec::Preference::Auto, encodingOnly), Codec::Preference::Auto);
}

void HurutubeTests::codecSelectorAlwaysKeepsAWayToPlay()
{
    // A codec preference is a preference, never a demand: plenty of videos have no
    // stream in the wanted codec, and one must still play. Every expression ends in
    // the unfiltered fallback.
    const QString fallback = QStringLiteral("bestvideo[height<=1080]+bestaudio/best[height<=1080]");
    for (const Codec::Preference preference :
         {Codec::Preference::Auto, Codec::Preference::Avc, Codec::Preference::Vp9,
          Codec::Preference::Av1}) {
        const QString expression = Codec::selector(preference, false);
        QVERIFY2(expression.endsWith(fallback), qPrintable(expression));
        QCOMPARE(Codec::selector(preference, true), QStringLiteral("bestaudio/best"));
    }

    // The filters themselves, verbatim as measured against a real video: the plain
    // selection there resolves to av01 (399), H.264 to avc1.64002A (299) and VP9 to
    // vp9 (303). The regex forms are deliberate: `^vp0?9` also covers the `vp09.*`
    // spelling a future extraction may use.
    QVERIFY(Codec::selector(Codec::Preference::Avc, false).contains(QStringLiteral("vcodec~=\"^avc\"")));
    QVERIFY(Codec::selector(Codec::Preference::Vp9, false).contains(QStringLiteral("vcodec~=\"^vp0?9\"")));
    QVERIFY(Codec::selector(Codec::Preference::Av1, false).contains(QStringLiteral("vcodec~=\"^av0?1\"")));
    QVERIFY(!Codec::selector(Codec::Preference::Auto, false).contains(QStringLiteral("vcodec")));
}

void HurutubeTests::codecCycleVisitsEveryChoiceAndReturns()
{
    Codec::Preference preference = Codec::Preference::Auto;
    QStringList seen;
    for (int step = 0; step < 4; ++step) {
        preference = Codec::next(preference);
        seen << Codec::name(preference);
    }
    QCOMPARE(seen.join(QLatin1Char(' ')), QStringLiteral("avc vp9 av1 auto"));
}

void HurutubeTests::codecWordingMatchesTheDecision()
{
    const Codec::Capability haswell =
        Codec::fromVainfo(QString::fromUtf8(fixture(QStringLiteral("vainfo-haswell.txt"))));
    const Codec::Capability iris =
        Codec::fromVainfo(QString::fromUtf8(fixture(QStringLiteral("vainfo-iris-xe.txt"))));

    // The footer, in a few words.
    QCOMPARE(Codec::summary(Codec::Preference::Auto, haswell), QStringLiteral("auto → H.264"));
    QCOMPARE(Codec::summary(Codec::Preference::Avc, iris), QStringLiteral("H.264"));
    QCOMPARE(Codec::summary(Codec::Preference::Auto, iris), QStringLiteral("auto"));
    QCOMPARE(Codec::summary(Codec::Preference::Auto, Codec::Capability{}), QStringLiteral("auto"));
    // Forcing software is allowed, and said out loud rather than discovered as
    // dropped frames.
    QCOMPARE(Codec::summary(Codec::Preference::Av1, haswell), QStringLiteral("AV1 (software)"));

    // --status, with the reason.
    QVERIFY(Codec::describe(Codec::Preference::Auto, haswell).contains(QStringLiteral("CPU")));
    QVERIFY(Codec::describe(Codec::Preference::Auto, haswell).contains(QStringLiteral("H.264")));
    QVERIFY(Codec::describe(Codec::Preference::Auto, iris).contains(QStringLiteral("nothing to restrict")));
    QVERIFY(Codec::describe(Codec::Preference::Avc, iris).contains(QStringLiteral("asked for")));
    QVERIFY(Codec::describe(Codec::Preference::Av1, haswell).contains(QStringLiteral("decode on the CPU")));
    QVERIFY(Codec::describe(Codec::Preference::Auto, Codec::Capability{}).contains(QStringLiteral("no answer")));
}

void HurutubeTests::codecLegacyIntelDriverPrefersH264()
{
    // A pre-Skylake Intel GPU whose driver DOES advertise VP9. The VP9 the legacy
    // i965 driver offers those parts is hybrid -- part of the work stays on the CPU
    // -- so H.264 (fully accelerated there) is the better answer, which is what the
    // user reported for their Devil's Canyon. Without this rule the app would see
    // "VP9 available" and quietly hand the GPU a half-software stream.
    const Codec::Capability legacy =
        Codec::fromVainfo(QString::fromUtf8(fixture(QStringLiteral("vainfo-i965-vp9.txt"))));
    QCOMPARE(legacy.driver, QStringLiteral("i965"));
    QVERIFY(legacy.h264);
    QVERIFY(legacy.vp9);   // advertised, and still not what auto picks
    QVERIFY(!legacy.av1);
    QCOMPARE(Codec::effective(Codec::Preference::Auto, legacy), Codec::Preference::Avc);
    QVERIFY(Codec::selector(Codec::effective(Codec::Preference::Auto, legacy), false)
                .contains(QStringLiteral("vcodec~=\"^avc\"")));
    QCOMPARE(Codec::summary(Codec::Preference::Auto, legacy), QStringLiteral("auto → H.264"));

    // The reason printed must not claim the driver lacks VP9 -- it does not; it
    // just does not accelerate all of it. That distinction is the whole point.
    const QString why = Codec::describe(Codec::Preference::Auto, legacy);
    QVERIFY(why.contains(QStringLiteral("i965")));
    QVERIFY(why.contains(QStringLiteral("partly")));

    // Asking for VP9 anyway is allowed, and then said out loud as partial.
    QCOMPARE(Codec::effective(Codec::Preference::Vp9, legacy), Codec::Preference::Vp9);
    QVERIFY(Codec::describe(Codec::Preference::Vp9, legacy).contains(QStringLiteral("partly")));

    // And a modern driver must not be caught by that rule: iHD means full VP9/AV1,
    // so auto stays unrestricted.
    const Codec::Capability modern =
        Codec::fromVainfo(QString::fromUtf8(fixture(QStringLiteral("vainfo-iris-xe.txt"))));
    QCOMPARE(modern.driver, QStringLiteral("iHD"));
    QCOMPARE(Codec::effective(Codec::Preference::Auto, modern), Codec::Preference::Auto);

    // The same rule against the REAL payload from the user's Devil's Canyon, which
    // advertises no VP9 at all. H.264 again, but for the other stated reason: the
    // message must say the driver does not offer the newer codecs, not that it
    // accelerates them partly -- those are different machines and different reasons.
    const Codec::Capability canyon =
        Codec::fromVainfo(QString::fromUtf8(fixture(QStringLiteral("vainfo-devil-canyon.txt"))));
    QCOMPARE(canyon.driver, QStringLiteral("i965"));
    QVERIFY(canyon.h264);
    QVERIFY(!canyon.vp9);
    QVERIFY(!canyon.av1);
    QCOMPARE(Codec::effective(Codec::Preference::Auto, canyon), Codec::Preference::Avc);
    QCOMPARE(Codec::summary(Codec::Preference::Auto, canyon), QStringLiteral("auto → H.264"));
    const QString canyonWhy = Codec::describe(Codec::Preference::Auto, canyon);
    QVERIFY(canyonWhy.contains(QStringLiteral("H.264 only")));
    QVERIFY(!canyonWhy.contains(QStringLiteral("partly")));
}

void HurutubeTests::resolvesKeepFreshEntriesAcrossRuns()
{
    // The point of the file: a resolve costs 7-31 s and playing a resolved URL
    // costs about 1 s, so the cache has to outlive the process. This is what makes
    // a replay from history -- or the first click after a restart -- instant.
    QTemporaryDir dir;
    const QString path = dir.filePath(QStringLiteral("resolves.json"));
    const QString url = QStringLiteral("https://www.youtube.com/watch?v=aqz-KE-bpKQ");

    {
        Resolves cache(path);
        Resolves::Entry entry;
        entry.video = QStringLiteral("https://rr1---sn-x.googlevideo.com/videoplayback?itag=137");
        entry.audio = QStringLiteral("https://rr1---sn-x.googlevideo.com/videoplayback?itag=251");
        entry.stamp = QDateTime::currentSecsSinceEpoch();
        cache.insert(url, entry);
        QCOMPARE(cache.count(), 1);
    }

    Resolves reopened(path);
    Resolves::Entry out;
    QVERIFY(reopened.fresh(url, &out));
    QCOMPARE(out.video,
             QStringLiteral("https://rr1---sn-x.googlevideo.com/videoplayback?itag=137"));
    QVERIFY(out.audio.endsWith(QStringLiteral("itag=251")));
    QVERIFY(!out.cookies);
    // A URL nobody resolved is not invented.
    QVERIFY(!reopened.fresh(QStringLiteral("https://www.youtube.com/watch?v=none")));

    // An entry with no video URL is not worth keeping: fresh() must not claim it.
    Resolves::Entry empty;
    empty.stamp = QDateTime::currentSecsSinceEpoch();
    reopened.insert(QStringLiteral("https://www.youtube.com/watch?v=empty"), empty);
    QVERIFY(!reopened.fresh(QStringLiteral("https://www.youtube.com/watch?v=empty")));

    // A stamp far in the future (clock skew, a hand-edited file) must not
    // read as fresh forever.
    Resolves::Entry future;
    future.video = QStringLiteral("https://gv/future");
    future.stamp = QDateTime::currentSecsSinceEpoch() + 10 * Resolves::kTtlSeconds;
    reopened.insert(QStringLiteral("https://www.youtube.com/watch?v=future"), future);
    QVERIFY(!reopened.fresh(QStringLiteral("https://www.youtube.com/watch?v=future")));
}

void HurutubeTests::resolvesDropExpiredEntriesOnLoad()
{
    // The file outlives the URLs in it: googlevideo ties them to the client address
    // and a timestamp, so an old one is worse than none -- it fails mid-play.
    QTemporaryDir dir;
    const QString path = dir.filePath(QStringLiteral("resolves.json"));
    const qint64 stale = QDateTime::currentSecsSinceEpoch() - Resolves::kTtlSeconds - 60;
    const qint64 fresh = QDateTime::currentSecsSinceEpoch();
    QFile file(path);
    QVERIFY(file.open(QIODevice::WriteOnly));
    file.write(QStringLiteral(R"({"https://www.youtube.com/watch?v=a":{"video":"https://gv/v","stamp":%1},)")
                   .arg(stale).toUtf8());
    file.write(QStringLiteral(R"("https://www.youtube.com/watch?v=b":{"video":"https://gv/w","stamp":%2}})")
                   .arg(fresh).toUtf8());
    file.close();

    Resolves cache(path);
    QCOMPARE(cache.count(), 1);
    QVERIFY(!cache.fresh(QStringLiteral("https://www.youtube.com/watch?v=a")));
    QVERIFY(cache.fresh(QStringLiteral("https://www.youtube.com/watch?v=b")));
}

void HurutubeTests::resolvesIgnoreACorruptFile()
{
    // A truncated or half-written file must cost one resolve, not a crash.
    QTemporaryDir dir;
    const QString path = dir.filePath(QStringLiteral("resolves.json"));
    QFile file(path);
    QVERIFY(file.open(QIODevice::WriteOnly));
    file.write("{ this is not json");
    file.close();

    Resolves cache(path);
    QCOMPARE(cache.count(), 0);
    QVERIFY(!cache.fresh(QStringLiteral("https://www.youtube.com/watch?v=a")));

    // And it is still usable afterwards, replacing the damaged file.
    Resolves::Entry entry;
    entry.video = QStringLiteral("https://gv/v");
    entry.stamp = QDateTime::currentSecsSinceEpoch();
    cache.insert(QStringLiteral("https://www.youtube.com/watch?v=a"), entry);
    Resolves reopened(path);
    QVERIFY(reopened.fresh(QStringLiteral("https://www.youtube.com/watch?v=a")));
}

void HurutubeTests::resolvesCapWhatTheyKeepAndForgetOnDemand()
{
    QTemporaryDir dir;
    const QString path = dir.filePath(QStringLiteral("resolves.json"));
    const qint64 now = QDateTime::currentSecsSinceEpoch();
    Resolves cache(path);
    for (int i = 0; i < Resolves::kMaxEntries + 5; ++i) {
        Resolves::Entry entry;
        entry.video = QStringLiteral("https://gv/%1").arg(i);
        entry.stamp = now + i;  // ascending, so newest-versus-oldest is provable
        cache.insert(QStringLiteral("https://www.youtube.com/watch?v=%1").arg(i), entry);
    }

    // The cap applies in memory too, not only on disk: inserting past it
    // prunes the oldest rather than growing for the life of the process.
    QCOMPARE(cache.count(), Resolves::kMaxEntries);

    Resolves reopened(path);
    QCOMPARE(reopened.count(), Resolves::kMaxEntries);
    // The cap keeps the NEWEST and drops the oldest, like history's.
    QVERIFY(reopened.fresh(QStringLiteral("https://www.youtube.com/watch?v=%1")
                               .arg(Resolves::kMaxEntries + 4)));
    QVERIFY(!reopened.fresh(QStringLiteral("https://www.youtube.com/watch?v=0")));

    // forget() drops it from memory AND from the file.
    reopened.forget(QStringLiteral("https://www.youtube.com/watch?v=%1")
                        .arg(Resolves::kMaxEntries + 4));
    Resolves again(path);
    QVERIFY(!again.fresh(QStringLiteral("https://www.youtube.com/watch?v=%1")
                             .arg(Resolves::kMaxEntries + 4)));
}

// Autoplay is an optional key, and what its absence means is the CALLER's fallback:
// the app asks for false (off), a machine that wants it says `autoplay = on`. The
// fallback is explicit because `read()` alone cannot tell "not set" from "set to
// off", and a typo in a file the app never writes must not silently change
// behaviour.
void HurutubeTests::autoplayFlagIsReadAndFallsBackToTheCallersDefault()
{
    QTemporaryDir home;
    QVERIFY(home.isValid());
    const QString config = home.path() + QStringLiteral("/config.toml");

    // No file at all: the fallback stands, whichever the caller asked for.
    QCOMPARE(Config::flagFrom(config, QStringLiteral("autoplay"), false), false);
    QCOMPARE(Config::flagFrom(config, QStringLiteral("autoplay"), true), true);

    writeFile(config, QStringLiteral("autoplay = false\n"));
    QCOMPARE(Config::flagFrom(config, QStringLiteral("autoplay"), true), false);

    // Quoted, capitals and a trailing comment all still count.
    writeFile(config, QStringLiteral("autoplay = \"Off\"   # not while working\n"));
    QCOMPARE(Config::flagFrom(config, QStringLiteral("autoplay"), true), false);

    writeFile(config, QStringLiteral("autoplay = on\n"));
    QCOMPARE(Config::flagFrom(config, QStringLiteral("autoplay"), false), true);

    // A misspelling is not a word this app defined: the caller's default stands.
    writeFile(config, QStringLiteral("autoplay = ture\n"));
    QCOMPARE(Config::flagFrom(config, QStringLiteral("autoplay"), true), true);
    QCOMPARE(Config::flagFrom(config, QStringLiteral("autoplay"), false), false);

    // A key that merely starts with the same letters never answers for it.
    writeFile(config, QStringLiteral("autoplay_later = false\nautoplay = yes\n"));
    QCOMPARE(Config::flagFrom(config, QStringLiteral("autoplay"), false), true);
}

// The header's flavour words ask for HuruPixel. A build published from the COPR
// lands on machines that do not have that face, and the tests themselves run
// under a plain QCoreApplication -- which is the headless case: no font database,
// so the shell font has to come back rather than an empty family that would leave
// the label to Qt's own fallback.
void HurutubeTests::themePixelFamilyFallsBackWithoutAGui()
{
    const QString fallback = QStringLiteral("JetBrainsMono Nerd Font");
    QCOMPARE(Theme::pixelFamily(fallback), fallback);
}

// Regression: the watcher armed its paths and the debounce was wired to
// reload(), but nothing connected the watcher to the debounce -- so a theme
// switch was never seen until the next app start. Drive the real Theme
// against a temp theme dir and rewrite colors.toml underneath it.
void HurutubeTests::themeWatcherFollowsTheThemeFile()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString stateDir = dir.filePath(QStringLiteral("state"));
    const QString currentDir = stateDir + QStringLiteral("/current/theme");
    writeFile(currentDir + QStringLiteral("/colors.toml"),
              QStringLiteral("accent = \"#ff0000\"\n"));

    Theme theme(currentDir, stateDir, nullptr, QStringLiteral("/usr/bin/true"));
    QCOMPARE(theme.accent(), QStringLiteral("#ff0000"));

    QSignalSpy spy(&theme, &Theme::changed);
    writeFile(currentDir + QStringLiteral("/colors.toml"),
              QStringLiteral("accent = \"#00ff00\"\n"));
    QVERIFY(spy.wait(3000));
    QCOMPARE(theme.accent(), QStringLiteral("#00ff00"));
}

// Subscription state is the user's own: it is written by the app, so the file has
// to survive a restart, keep its order, and never carry the same channel twice.
void HurutubeTests::subscriptionsAddDedupeAndPersist()
{
    QTemporaryDir home;
    QVERIFY(home.isValid());
    const QString path = home.path() + QStringLiteral("/subscriptions.json");
    const QString first = QStringLiteral("UCQeRaTukNYft1_6AZPACnog");
    const QString second = QStringLiteral("UC2xGfNqG3kK6b2rzPqAvN7w");

    {
        Subscriptions store(path);
        QVERIFY(store.add(first, QStringLiteral("Asmongold TV")));
        // Following the same channel twice is a no-op, not a second row.
        QVERIFY(!store.add(first, QStringLiteral("Asmongold TV (again)")));
        QVERIFY(store.add(second, QString()));
        // Something that is not a channel id cannot build a feed URL.
        QVERIFY(!store.add(QStringLiteral("not-a-channel"), QString()));
        QCOMPARE(store.count(), 2);
        QVERIFY(store.contains(first));
        store.markSeen();
        QVERIFY(store.lastLook() > 0);
    }

    // A second process reads it back: order kept (newest first), stamp kept.
    Subscriptions reloaded(path);
    QCOMPARE(reloaded.count(), 2);
    QCOMPARE(reloaded.entries().at(0).toMap().value(QStringLiteral("id")).toString(), second);
    QCOMPARE(reloaded.entries().at(1).toMap().value(QStringLiteral("title")).toString(),
             QStringLiteral("Asmongold TV"));
    QVERIFY(reloaded.lastLook() > 0);

    reloaded.remove(second);
    QCOMPARE(reloaded.count(), 1);

    // A corrupt file is not worth refusing to start over.
    QFile broken(path);
    QVERIFY(broken.open(QIODevice::WriteOnly));
    broken.write("{ this is not json");
    broken.close();
    Subscriptions survived(path);
    QCOMPARE(survived.count(), 0);
}

void HurutubeTests::subscriptionsLearnTheChannelName()
{
    // Following a bare id is legitimate (a feed URL carries one), so the row starts
    // nameless -- and the feed's own <title> is what fills it in later.
    QTemporaryDir home;
    QVERIFY(home.isValid());
    const QString path = home.path() + QStringLiteral("/subscriptions.json");
    const QString id = QStringLiteral("UCQeRaTukNYft1_6AZPACnog");

    Subscriptions store(path);
    QVERIFY(store.add(id, QString()));
    QCOMPARE(store.entries().at(0).toMap().value(QStringLiteral("title")).toString(), QString());

    store.setTitle(id, QStringLiteral("Asmongold TV"));
    QCOMPARE(store.entries().at(0).toMap().value(QStringLiteral("title")).toString(),
             QStringLiteral("Asmongold TV"));

    // An empty answer never wipes a known name.
    store.setTitle(id, QString());
    QCOMPARE(store.entries().at(0).toMap().value(QStringLiteral("title")).toString(),
             QStringLiteral("Asmongold TV"));

    Subscriptions reloaded(path);
    QCOMPARE(reloaded.entries().at(0).toMap().value(QStringLiteral("title")).toString(),
             QStringLiteral("Asmongold TV"));
}

// What a channel id looks like in everything a user can paste: a feed URL carries
// ?channel_id=, a channel page carries /channel/, and a bare id is already one. A
// handle carries no id at all and has to be looked up (feeds.cpp).
void HurutubeTests::subscriptionsChannelIdsAreRecognised()
{
    const QString id = QStringLiteral("UCQeRaTukNYft1_6AZPACnog");
    QCOMPARE(Subscriptions::channelIdFrom(id), id);
    QCOMPARE(Subscriptions::channelIdFrom(QStringLiteral("  %1 ").arg(id)), id);
    QCOMPARE(Subscriptions::channelIdFrom(
                 QStringLiteral("https://www.youtube.com/feeds/videos.xml?channel_id=%1").arg(id)), id);
    QCOMPARE(Subscriptions::channelIdFrom(
                 QStringLiteral("https://www.youtube.com/channel/%1/videos").arg(id)), id);
    QCOMPARE(Subscriptions::channelIdFrom(QStringLiteral("https://www.youtube.com/@Asmongold")),
             QString());
    QCOMPARE(Subscriptions::channelIdFrom(QStringLiteral("https://www.youtube.com/watch?v=OdjOdxEkZEU")),
             QString());
    QCOMPARE(Subscriptions::channelIdFrom(QString()), QString());
    // Shape alone is not enough: "UC" + any 22 punctuation marks is not a
    // channel id, bare or in a query, and must not be persisted as one.
    QCOMPARE(Subscriptions::channelIdFrom(QStringLiteral("UC......................")), QString());
    QCOMPARE(Subscriptions::channelIdFrom(
                 QStringLiteral("https://www.youtube.com/feeds/videos.xml?channel_id=UC......................")),
             QString());
}

// Unfollowing a channel must take its videos out of the list at once. The cache
// keeps them (re-following is then instant), so the list is built from the cache
// MINUS the channels that are no longer followed -- which is what this pins down.
void HurutubeTests::feedListHidesUnfollowedChannels()
{
    const QString kept = QStringLiteral("UCkept00000000000000000");
    const QString dropped = QStringLiteral("UCdrop00000000000000000");

    auto channel = [](double epoch, const QString &id) {
        QVariantMap row;
        row.insert(QStringLiteral("id"), id);
        row.insert(QStringLiteral("title"), id);
        row.insert(QStringLiteral("publishedEpoch"), epoch);
        QVariantMap entry;
        entry.insert(QStringLiteral("rows"), QVariantList{row});
        return entry;
    };

    QVariantMap cache;
    cache.insert(kept, channel(2000, QStringLiteral("new")));
    cache.insert(dropped, channel(3000, QStringLiteral("newest")));

    // Nothing followed yet: the startup case shows everything cached.
    QCOMPARE(Feeds::merge(cache, {}, 200).size(), 2);

    // One channel followed: only its videos, newest first.
    const QVariantList only = Feeds::merge(cache, {kept}, 200);
    QCOMPARE(only.size(), 1);
    QCOMPARE(only.at(0).toMap().value(QStringLiteral("id")).toString(), QStringLiteral("new"));

    // The cap still applies after filtering.
    QCOMPARE(Feeds::merge(cache, {}, 1).size(), 1);
}

// The reply is a real one (tests/fixtures/youtube-feed.xml, captured from
// feeds/videos.xml), so the parser is tested against what YouTube actually sends.
// The feed has no duration and no live flag: the rows must leave those honest
// rather than invent them.
void HurutubeTests::feedRowsComeFromTheRealReply()
{
    const QString channelId = QStringLiteral("UCQeRaTukNYft1_6AZPACnog");
    const qint64 now = 1796665000;   // fixed, so "3 h ago" is testable
    const QVariantList rows = Feeds::parse(fixture(QStringLiteral("youtube-feed.xml")),
                                           channelId, QString(), now);
    QCOMPARE(rows.size(), 3);

    const QVariantMap first = rows.at(0).toMap();
    QCOMPARE(first.value(QStringLiteral("id")).toString(), QStringLiteral("OdjOdxEkZEU"));
    QCOMPARE(first.value(QStringLiteral("title")).toString(),
             QStringLiteral("What the hell is going on.."));
    // The feed names the channel itself, so a subscription whose title was never
    // known gets one on its first fetch.
    QCOMPARE(first.value(QStringLiteral("channel")).toString(), QStringLiteral("Asmongold TV"));
    QCOMPARE(first.value(QStringLiteral("channelId")).toString(), channelId);
    QVERIFY(first.value(QStringLiteral("duration")).toString().isEmpty());
    QCOMPARE(first.value(QStringLiteral("seconds")).toDouble(), 0.0);
    QCOMPARE(first.value(QStringLiteral("live")).toBool(), false);
    QVERIFY(first.value(QStringLiteral("viewCount")).toDouble() > 0);
    QVERIFY(first.value(QStringLiteral("views")).toString().contains(QStringLiteral("views")));
    QVERIFY(first.value(QStringLiteral("published")).toString().endsWith(QStringLiteral("ago")));
    QVERIFY(first.value(QStringLiteral("thumbnail")).toString().startsWith(QStringLiteral("https://")));
    QCOMPARE(first.value(QStringLiteral("url")).toString(),
             QStringLiteral("https://www.youtube.com/watch?v=OdjOdxEkZEU"));

    // Newest first is the pane's job, but the stamps have to make that possible.
    QVERIFY(first.value(QStringLiteral("publishedEpoch")).toDouble()
            >= rows.at(1).toMap().value(QStringLiteral("publishedEpoch")).toDouble());

    // The relative wording is time-relative, so it is measured, not assumed.
    QCOMPARE(Feeds::relativeFrom(now - 30, now), QStringLiteral("just now"));
    QCOMPARE(Feeds::relativeFrom(now - 600, now), QStringLiteral("10 min ago"));
    QCOMPARE(Feeds::relativeFrom(now - 3 * 3600, now), QStringLiteral("3 h ago"));
    QCOMPARE(Feeds::relativeFrom(now - 2 * 86400, now), QStringLiteral("2 d ago"));

    // An entry with no media:statistics still gets a `views` key (empty):
    // the delegate requires the property, and without the default the row
    // would not be created at all.
    const QByteArray noStats =
        "<?xml version=\"1.0\" encoding=\"UTF-8\"?>"
        "<feed xmlns:yt=\"http://www.youtube.com/xml/schemas/2015\" xmlns=\"http://www.w3.org/2005/Atom\">"
        "<title>Chan</title>"
        "<entry><yt:videoId>OdjOdxEkZEU</yt:videoId><title>No stats</title>"
        "<published>2026-12-01T00:00:00+00:00</published></entry></feed>";
    const QVariantList bare = Feeds::parse(noStats, channelId, QString(), now);
    QCOMPARE(bare.size(), 1);
    QVERIFY(bare.first().toMap().contains(QStringLiteral("views")));
    QCOMPARE(bare.first().toMap().value(QStringLiteral("views")).toString(), QString());
}

// With a hundred subscriptions a full sweep is a hundred requests for a list that
// shows the newest 200 videos. The budget walks the channels oldest-checked first,
// so repeated opens cover the whole set and no channel is starved.
void HurutubeTests::feedRefreshWalksTheChannelsOldestFirst()
{
    const qint64 now = 1800000000;
    QVariantList channels;
    for (int i = 0; i < 20; ++i) {
        QVariantMap channel;
        channel.insert(QStringLiteral("id"), QStringLiteral("UC%1").arg(i, 22, 10, QLatin1Char('0')));
        channels.append(channel);
    }
    // Channel 3 was read a minute ago, channel 4 half an hour ago, the rest never.
    QHash<QString, qint64> fetchedAt;
    fetchedAt.insert(QStringLiteral("UC%1").arg(3, 22, 10, QLatin1Char('0')), now - 60);
    fetchedAt.insert(QStringLiteral("UC%1").arg(4, 22, 10, QLatin1Char('0')), now - 1800);

    const QStringList picked = Feeds::pickForRefresh(channels, fetchedAt, false, 3, now);
    QCOMPARE(picked.size(), 3);
    // Never-fetched channels come first -- their order among themselves is
    // whatever the sort produces, so the test asserts the property, not the ids --
    // and a channel read a minute ago is fresh enough to leave alone this time.
    for (const QString &id : picked)
        QCOMPARE(fetchedAt.value(id, 0), 0);
    QVERIFY(!picked.contains(QStringLiteral("UC%1").arg(3, 22, 10, QLatin1Char('0'))));

    // Next open: those three are stamped now, so the slice moves on to the ones
    // still unread (they are all still ahead of the half-hour-old channel).
    for (const QString &id : picked)
        fetchedAt.insert(id, now);
    const QStringList next = Feeds::pickForRefresh(channels, fetchedAt, false, 3, now);
    for (const QString &id : picked)
        QVERIFY(!next.contains(id));

    // Without a cap the order is the rule on show: every never-read channel first,
    // the half-hour-old one last, and the minute-old one not at all.
    const QStringList all = Feeds::pickForRefresh(channels, fetchedAt, false, 0, now);
    QCOMPARE(all.size(), 16);   // 20 minus the four now fresh (three just read, one a minute old)
    QCOMPARE(all.last(), QStringLiteral("UC%1").arg(4, 22, 10, QLatin1Char('0')));
    QVERIFY(!all.contains(QStringLiteral("UC%1").arg(3, 22, 10, QLatin1Char('0'))));

    // A forced sweep ignores both freshness and the budget.
    QCOMPARE(Feeds::pickForRefresh(channels, fetchedAt, true, 0, now).size(), 20);
}

// The cache is the list the next open greets you with, so it has to survive a
// restart -- and a row without an id is not worth carrying.
void HurutubeTests::feedCacheSurvivesARestart()
{
    QTemporaryDir home;
    QVERIFY(home.isValid());
    const QString path = home.path() + QStringLiteral("/feeds.json");

    QVariantMap row;
    row.insert(QStringLiteral("id"), QStringLiteral("OdjOdxEkZEU"));
    row.insert(QStringLiteral("title"), QStringLiteral("What the hell is going on.."));
    row.insert(QStringLiteral("url"), QStringLiteral("https://www.youtube.com/watch?v=OdjOdxEkZEU"));
    QVariantMap broken;
    broken.insert(QStringLiteral("title"), QStringLiteral("no id, no row"));

    QVariantMap channels;
    QVariantMap entry;
    entry.insert(QStringLiteral("fetched"), double(1796665000));
    entry.insert(QStringLiteral("title"), QStringLiteral("Asmongold TV"));
    entry.insert(QStringLiteral("rows"), QVariantList{row, broken});
    channels.insert(QStringLiteral("UCQeRaTukNYft1_6AZPACnog"), entry);

    const QVariantMap parsed = Feeds::parseCache(Feeds::serializeCache(channels));
    QCOMPARE(parsed.size(), 1);
    QCOMPARE(parsed.value(QStringLiteral("UCQeRaTukNYft1_6AZPACnog")).toMap()
                 .value(QStringLiteral("rows")).toList().size(), 2);

    QFile file(path);
    QVERIFY(file.open(QIODevice::WriteOnly));
    file.write(Feeds::serializeCache(channels));
    file.close();

    Feeds feeds(nullptr, QString(), path);
    QCOMPARE(feeds.channelsRead(), 1);
    QCOMPARE(feeds.videos().size(), 1);   // the id-less row was dropped
    QCOMPARE(feeds.videos().at(0).toMap().value(QStringLiteral("id")).toString(),
             QStringLiteral("OdjOdxEkZEU"));
}

// A channel whose feed has no videos still counts as read: dropping it would spend
// a slot of the refresh budget on it at every single open.
void HurutubeTests::feedCacheKeepsAChannelThatNeverPosts()
{
    const QByteArray emptyFeed =
        "<?xml version=\"1.0\" encoding=\"UTF-8\"?>"
        "<feed xmlns:yt=\"http://www.youtube.com/xml/schemas/2015\" xmlns=\"http://www.w3.org/2005/Atom\">"
        "<id>yt:channel:2UsbIAQ2Ol0wkqfYbX_iWQ</id><title>Curtains of Silence</title></feed>";
    QString name;
    QVERIFY(Feeds::parse(emptyFeed, QStringLiteral("UC2UsbIAQ2Ol0wkqfYbX_iWQ"), QString(), 0, &name).isEmpty());
    // The name arrives even when there is nothing to list.
    QCOMPARE(name, QStringLiteral("Curtains of Silence"));

    QTemporaryDir home;
    QVERIFY(home.isValid());
    const QString path = home.path() + QStringLiteral("/feeds.json");

    QVariantMap entry;
    entry.insert(QStringLiteral("fetched"), double(1796665000));
    entry.insert(QStringLiteral("title"), name);
    entry.insert(QStringLiteral("rows"), QVariantList{});
    QVariantMap channels;
    channels.insert(QStringLiteral("UC2UsbIAQ2Ol0wkqfYbX_iWQ"), entry);
    QFile file(path);
    QVERIFY(file.open(QIODevice::WriteOnly));
    file.write(Feeds::serializeCache(channels));
    file.close();

    Feeds feeds(nullptr, QString(), path);
    QCOMPARE(feeds.channelsRead(), 1);      // read, and therefore not re-picked
    QCOMPARE(feeds.videos().size(), 0);     // but nothing to show
}

// The default client is the only rung with separate video+audio, so it leads --
// until YouTube is refusing it, at which point starting there again is a wasted
// extraction per video. It goes to the back, not away: still the last resort.
void HurutubeTests::clientLadderPushesARefusedDefaultClientDown()
{
    const QStringList healthy = Player::ladderFor(false);
    QCOMPARE(healthy.first(), QString());                      // default client leads
    QCOMPARE(healthy.at(1), QStringLiteral("tv_embedded"));
    QCOMPARE(healthy.at(2), QStringLiteral("web_embedded"));

    const QStringList refused = Player::ladderFor(true);
    QCOMPARE(refused.first(), QStringLiteral("tv_embedded"));
    QCOMPARE(refused.last(), QString());                        // still present
    QCOMPARE(refused.size(), healthy.size());                   // nothing lost
    QCOMPARE(refused.at(1), QStringLiteral("web_embedded"));
    QCOMPARE(refused.at(2), QStringLiteral("tv_simply"));
}

// The exact strings from this machine's journal, plus the ones that must NOT send
// the ladder walking: four extractions to learn that a private video is private is
// four extra requests towards the next wall.
void HurutubeTests::clientWallIsToldApartFromAVideoThatIsSimplyUnavailable()
{
    const QString bot = QStringLiteral(
        "ERROR: [youtube] c-UTow8uL9M: Sign in to confirm you\u2019re not a bot. This helps "
        "protect our community. Use --cookies-from-browser or --cookies for the "
        "authentication.");
    QVERIFY(Player::clientWall(bot));

    QVERIFY(Player::clientWall(QStringLiteral(
        "ERROR: [youtube] abc: Unable to download webpage: HTTP Error 429: Too Many Requests")));
    QVERIFY(Player::clientWall(QStringLiteral(
        "WARNING: [youtube] abc: nsig extraction failed: Some formats may be missing")));

    QVERIFY(!Player::clientWall(QStringLiteral("ERROR: [youtube] abc: Video unavailable")));
    QVERIFY(!Player::clientWall(QStringLiteral("ERROR: [youtube] abc: Private video. Sign in "
                                               "if you've been granted access to this video")));
    QVERIFY(!Player::clientWall(QString()));
}

QTEST_GUILESS_MAIN(HurutubeTests)




#include "hurutube_tests.moc"
