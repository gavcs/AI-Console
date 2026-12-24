// runtime_driver — runs the RuntimeInstaller (src/Runtime.cpp) headless, for
// tests/runtime_checks.sh. It prints what happens, one line per event:
//
//   status <text>
//   progress <received> <total>        (only the first one)
//   finished ok | finished error <message>
//   pythonBin <path or empty>
//
// Usage:
//   runtime_driver install                    install, as the setup window would
//   runtime_driver cancel-on-progress         cancel as soon as data arrives
//   runtime_driver cancel-on-status <text>    cancel when a status line contains <text>
//   runtime_driver info                       print url/sha256/size/downloadable/pythonBin
//
// The exit code is 0 when finished(ok) was emitted, 1 when it failed, 2 on misuse.
#include "temp_data.h"
#include "Runtime.h"

#include <QCoreApplication>
#include <QTimer>
#include <cstdio>

static void out(const QString &line) {
    std::printf("%s\n", line.toUtf8().constData());
    std::fflush(stdout);
}

int main(int argc, char **argv) {
    useTempData();                        // never the user's own data (temp_data.h)
    QCoreApplication app(argc, argv);
    const QStringList args = app.arguments().mid(1);
    const QString mode = args.value(0);

    if (mode == QLatin1String("info")) {
        out(QStringLiteral("url %1").arg(runtime::url()));
        out(QStringLiteral("sha256 %1").arg(runtime::sha256()));
        out(QStringLiteral("size %1").arg(runtime::size()));
        out(QStringLiteral("downloadable %1").arg(runtime::downloadable() ? 1 : 0));
        out(QStringLiteral("pythonBin %1").arg(runtime::pythonBin()));
        out(QStringLiteral("installedSha256 %1").arg(runtime::installedSha256()));
        out(QStringLiteral("stale %1").arg(runtime::stale() ? 1 : 0));
        return 0;
    }
    if (mode != QLatin1String("install") && mode != QLatin1String("cancel-on-progress") &&
        mode != QLatin1String("cancel-on-status")) {
        std::fprintf(stderr, "usage: runtime_driver install|cancel-on-progress|cancel-on-status <text>|info\n");
        return 2;
    }
    const QString cancelOn = args.value(1);

    RuntimeInstaller installer;
    int finishedCount = 0;
    bool ok = false;
    bool sawProgress = false;

    QObject::connect(&installer, &RuntimeInstaller::status, [&](const QString &text) {
        out(QStringLiteral("status %1").arg(text));
        if (mode == QLatin1String("cancel-on-status") && !cancelOn.isEmpty() && text.contains(cancelOn)) {
            out(QStringLiteral("cancelling"));
            installer.cancel();
        }
    });
    QObject::connect(&installer, &RuntimeInstaller::progress, [&](qint64 received, qint64 total) {
        if (sawProgress)
            return;
        sawProgress = true;
        out(QStringLiteral("progress %1 %2").arg(received).arg(total));
        if (mode == QLatin1String("cancel-on-progress")) {
            out(QStringLiteral("cancelling"));
            installer.cancel();
        }
    });
    QObject::connect(&installer, &RuntimeInstaller::finished, [&](bool success, const QString &error) {
        ++finishedCount;
        ok = success;
        out(success ? QStringLiteral("finished ok") : QStringLiteral("finished error %1").arg(error));
        out(QStringLiteral("running %1").arg(installer.isRunning() ? 1 : 0));
        // Let anything queued (a second finished(), stray signals) show up before quitting.
        QTimer::singleShot(300, &app, &QCoreApplication::quit);
    });
    QTimer::singleShot(120 * 1000, &app, [&] {
        out(QStringLiteral("timeout"));
        app.exit(3);
    });

    installer.start();
    const int rc = app.exec();
    out(QStringLiteral("finishedCount %1").arg(finishedCount));
    out(QStringLiteral("pythonBin %1").arg(runtime::pythonBin()));
    if (rc == 3)
        return 3;
    return ok ? 0 : 1;
}
