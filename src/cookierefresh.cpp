#include "cookierefresh.h"

#include "cookies.h"

#include <QCoreApplication>
#include <QDateTime>
#include <QDir>
#include <QFileInfo>

CookieRefresh::CookieRefresh(QObject *parent)
    : QObject(parent)
{
    m_process.setProgram(QStringLiteral("sh"));
    connect(&m_process, &QProcess::finished, this,
            [this](int exitCode, QProcess::ExitStatus status) { handleFinished(exitCode, status); });
    connect(&m_process, &QProcess::errorOccurred, this, [this](QProcess::ProcessError error) {
        if (error == QProcess::FailedToStart)
            handleFinished(-1, QProcess::CrashExit);
    });
}

CookieRefresh::~CookieRefresh()
{
    // The rule every process-owning class here follows: ~QProcess waits, and that
    // wait emits finished(), which would run the handler against members this
    // destructor has already begun tearing down. Disconnect first, then stop it.
    m_process.disconnect();
    if (m_process.state() != QProcess::NotRunning) {
        m_process.kill();
        m_process.waitForFinished(500);
    }
}

bool CookieRefresh::isStale(qint64 modifiedSecs, qint64 nowSecs, int days)
{
    if (days <= 0)
        return false;
    if (modifiedSecs <= 0)
        return false;
    if (nowSecs <= modifiedSecs)
        return false;
    return nowSecs - modifiedSecs >= qint64(days) * 24 * 60 * 60;
}

QString CookieRefresh::refresherPath()
{
    const QString fromEnv = qEnvironmentVariable("HURUTUBE_REFRESH_COOKIES");
    if (!fromEnv.isEmpty())
        return fromEnv;

    // What the package installs (rpm/hurutube.spec).
    const QString packaged = QStringLiteral("/usr/bin/hurutube-refresh-cookies");
    if (QFileInfo::exists(packaged))
        return packaged;

    // A build tree: build/hurutube -> ../bin/refresh-cookies.sh.
    const QDir appDir(QCoreApplication::applicationDirPath());
    const QString inTree = appDir.filePath(QStringLiteral("../bin/refresh-cookies.sh"));
    if (QFileInfo::exists(inTree))
        return QDir::cleanPath(inTree);

    return {};
}

void CookieRefresh::run(const QString &cookiesFile, const QString &source, int days)
{
    if (m_busy)
        return;
    if (cookiesFile.isEmpty()) {
        // Nothing to refresh: the source is a browser the app cannot write through.
        return;
    }

    const QFileInfo info(cookiesFile);
    const qint64 modified = info.exists() ? info.lastModified().toSecsSinceEpoch() : 0;
    const qint64 now = QDateTime::currentSecsSinceEpoch();
    if (!isStale(modified, now, days))
        return;

    m_refresher = refresherPath();
    if (m_refresher.isEmpty()) {
        emit done(tr("cookies are stale and no refresher is installed "
                     "(hurutube-refresh-cookies)"), true);
        return;
    }

    m_target = cookiesFile;
    setBusy(true);
    // The helper takes the browser spec as its first argument (empty = its own
    // default) and the destination from the environment, so the app never has to
    // know how the keyring is read.
    QProcessEnvironment env = QProcessEnvironment::systemEnvironment();
    env.insert(QStringLiteral("HURUTUBE_COOKIES_DEST"), cookiesFile);
    m_process.setProcessEnvironment(env);
    m_process.setArguments({m_refresher, source});
    m_process.start();
}

void CookieRefresh::handleFinished(int exitCode, QProcess::ExitStatus status)
{
    if (!m_busy)
        return;
    setBusy(false);

    const QByteArray output = m_process.readAllStandardError().trimmed();
    const QString said = QString::fromUtf8(output).trimmed().section(QLatin1Char('\n'), -1);

    // Judge by what landed, not by the exit code: the export is a side effect and
    // the helper's own yt-dlp usually exits non-zero afterwards.
    int cookies = 0;
    int sessions = 0;
    Cookies::count(m_target, &cookies, &sessions);
    const bool ok = status == QProcess::NormalExit && sessions > 0
                    && QFileInfo(m_target).lastModified().toSecsSinceEpoch()
                           > (QDateTime::currentSecsSinceEpoch()
                              - qint64(10 * 60));   // written in this run, not left over

    if (ok) {
        emit done(tr("cookies refreshed — %1 cookies, %2 of them a session")
                      .arg(cookies).arg(sessions), false);
        return;
    }
    emit done(tr("could not refresh the cookies%1")
                  .arg(said.isEmpty() ? QString() : QStringLiteral(": ") + said), true);
    qInfo().noquote() << "hurutube: cookie refresh failed, exit" << exitCode
                      << (said.isEmpty() ? QStringLiteral("(no output)") : said);
}

void CookieRefresh::setBusy(bool busy)
{
    if (busy == m_busy)
        return;
    m_busy = busy;
    emit busyChanged();
}
