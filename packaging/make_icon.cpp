// make_icon — draw the app icon (":3", Style.h's logo in the default theme) at
// every size a macOS .icns holds, into an .iconset folder for iconutil.
//
//   make_icon <out.iconset>        (packaging/make_app.sh runs it)
#include <QDir>
#include <QGuiApplication>

#include "Style.h"

int main(int argc, char **argv) {
    qputenv("QT_QPA_PLATFORM", "offscreen");
    QGuiApplication app(argc, argv);
    if (argc < 2) {
        fprintf(stderr, "usage: make_icon <out.iconset>\n");
        return 2;
    }
    const QString out = QString::fromLocal8Bit(argv[1]);
    QDir().mkpath(out);
    const style::Colors &c = style::themes().first().light;
    for (int size : {16, 32, 128, 256, 512}) {
        for (int scale : {1, 2}) {
            const QString name = scale == 1 ? QStringLiteral("icon_%1x%1.png").arg(size)
                                            : QStringLiteral("icon_%1x%1@2x.png").arg(size);
            if (!style::logo(size * scale, c, true).save(out + "/" + name)) {
                fprintf(stderr, "make_icon: could not write %s\n", qPrintable(name));
                return 1;
            }
        }
    }
    return 0;
}
