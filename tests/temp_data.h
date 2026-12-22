// temp_data.h — keeps a test driver away from the user's own data.
//
// The drivers write settings, MCP server lists, sessions and the like, and
// some steps delete what they wrote. run_tests.sh points AI_CONSOLE_DATA_DIR
// and AI_CONSOLE_HISTORY_DIR at a temp folder; a driver started any other way
// (by hand, say) would otherwise use the app's real data folder. So each
// driver calls useTempData() first: whatever is not set goes to a fresh temp
// folder of its own, removed when the driver ends.
#pragma once

#include <QDir>
#include <QTemporaryDir>
#include <cstdio>

inline void useTempData() {
    static QTemporaryDir dir(QDir::tempPath() + QStringLiteral("/ai-console-test-XXXXXX"));
    const bool data = qEnvironmentVariableIsEmpty("AI_CONSOLE_DATA_DIR");
    const bool history = qEnvironmentVariableIsEmpty("AI_CONSOLE_HISTORY_DIR");
    if (!data && !history)
        return;
    if (!dir.isValid()) {
        fprintf(stderr, "test driver: no temp folder for its data, so it will not run\n");
        std::exit(2);
    }
    if (data)
        qputenv("AI_CONSOLE_DATA_DIR", (dir.path() + QStringLiteral("/data")).toUtf8());
    if (history)
        qputenv("AI_CONSOLE_HISTORY_DIR", (dir.path() + QStringLiteral("/history")).toUtf8());
    QDir().mkpath(dir.path() + QStringLiteral("/data"));
    QDir().mkpath(dir.path() + QStringLiteral("/history"));
}
