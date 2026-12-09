#pragma once

#include <QObject>
#include <QProcess>
#include <QString>

// Keeping the cookies file fresh without being asked.
//
// Why this exists: a session jar is a snapshot, and YouTube's session cookies
// rotate. Measured 2026-12-09, the app went from 403 on every anonymous retry to
// 206 on the same videos the moment a real session was supplied -- and the jar it
// was given had been written the day before. Red (KESHAVBHATT/red, ADR-006) re-exports
// the jar before EVERY yt-dlp run for exactly that reason; this app cannot, because
// it has no browser of its own to mirror, so the smallest honest version is: at
// startup, if the file is older than `cookies_refresh_days`, ask the helper the
// image installs to write a new one.
//
// The helper is `hurutube-refresh-cookies` (bin/refresh-cookies.sh in this repo):
// the distro's yt-dlp can read the login keyring, the standalone build the app calls
// for resolution cannot, so the export has to happen outside the app. This class
// only decides WHEN, and judges the result by the file, never by the exit code.
class CookieRefresh : public QObject {
    Q_OBJECT
    Q_PROPERTY(bool busy READ busy NOTIFY busyChanged)

public:
    explicit CookieRefresh(QObject *parent = nullptr);
    ~CookieRefresh() override;

    bool busy() const { return m_busy; }

    // Pure: is a jar exported at `exportedSecs` older than `days` at `nowSecs`?
    // `days <= 0` means "never refresh", and an absent stamp (exportedSecs <= 0) is
    // not this class's business -- the caller has no cookie source then.
    static bool isStale(qint64 exportedSecs, qint64 nowSecs, int days);

    // Where the export stamp lives: the jar's own mtime cannot be used, because
    // every resolve passes --cookies and yt-dlp REWRITES that file when it exits
    // (measured 2026-12-09: mtime moved on each run and the file shrank as expired
    // rows were dropped). The helper touches this file only after a real export.
    static QString stampPathFor(const QString &cookiesFile);

    // Where the helper is. HURUTUBE_REFRESH_COOKIES wins (tests, odd layouts), then
    // the packaged name, then the repo's own script for a build tree.
    static QString refresherPath();

    // Starts the export in the background. `source` is the browser spec the helper
    // should read (empty = the helper's own default); `message` in the reply says
    // what happened, in the status line's words.
    Q_INVOKABLE void run(const QString &cookiesFile, const QString &source, int days);

signals:
    void done(const QString &message, bool isError);
    void busyChanged();

private:
    void handleFinished(int exitCode, QProcess::ExitStatus status);
    void setBusy(bool busy);

    QProcess m_process;
    QString m_target;
    QString m_refresher;
    bool m_busy = false;
};
