#include <QApplication>
#include <QSocketNotifier>
#include <QTimer>
#include "MainWindow.h"
#include "Settings.h"
#include "Style.h"
#include "TextKeys.h"
#include "Plugins.h"

#ifdef Q_OS_UNIX
#include <csignal>
#include <initializer_list>
#include <unistd.h>

// Ctrl-C in the terminal the app was started from, `kill`, or the terminal
// closing: quit the ordinary way, so that what the app started is stopped
// (MainWindow::shutdown) instead of being left behind. A signal handler may
// only do very little, so it writes a byte to a pipe the event loop watches.
static int quitPipe[2] = {-1, -1};

static void onQuitSignal(int) {
    const char byte = 1;
    if (::write(quitPipe[1], &byte, 1) < 0) {
        // nothing to be done about it here
    }
}

static void quitOnSignals(QApplication &app) {
    if (::pipe(quitPipe) != 0)
        return;
    auto *watch = new QSocketNotifier(quitPipe[0], QSocketNotifier::Read, &app);
    QObject::connect(watch, &QSocketNotifier::activated, &app, [] {
        char byte;
        if (::read(quitPipe[0], &byte, 1) > 0)
            QCoreApplication::quit();
    });
    for (int sig : {SIGINT, SIGTERM, SIGHUP})
        std::signal(sig, onQuitSignal);
}
#else
static void quitOnSignals(QApplication &) {}
#endif

int main(int argc, char *argv[]) {
    QApplication app(argc, argv);
    paths::setIdentity();                     // where QSettings and the data folder are (Paths.h)
    QGuiApplication::setApplicationDisplayName("AI Console");
    QCoreApplication::setApplicationVersion(AI_CONSOLE_VERSION);
    paths::migrateOldData();                  // before anything reads the settings

    style::apply(app);
    app.installEventFilter(new TextKeys(&app));   // macOS text shortcuts Qt lacks
    quitOnSignals(app);

    plugins::all(true);     // read every installed plugin's files once: later checks compare with this
    MainWindow window;
    window.show();
    if (!settings::current().setupDone)       // the first start: choose providers, fetch what is needed
        QTimer::singleShot(0, &window, &MainWindow::runSetup);

    return app.exec();
}
