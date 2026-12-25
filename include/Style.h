#pragma once
#include <QApplication>
#include <QColor>
#include <QDir>
#include <QEvent>
#include <QFont>
#include <QGuiApplication>
#include <QIcon>
#include <QLabel>
#include <QLinearGradient>
#include <QPainter>
#include <QPainterPath>
#include <QPalette>
#include <QPixmap>
#include <QString>
#include <QStyleHints>

#include "Settings.h"

// ---------------------------------------------------------------------------
// The app-wide look: a palette and a stylesheet built from one theme (Settings
// > Appearance), in its light or dark version: whichever macOS uses, or the
// one chosen there. Widgets opt into the special cases by object name
// (setObjectName), listed next to each rule below; nothing else in the app sets
// colours, apart from the status dots.
//
// The app's logo, ":3", is drawn here too, in the theme's colours: the sidebar,
// the window and Dock icon, and (by packaging/make_icon.cpp) the app's icon file.
// ---------------------------------------------------------------------------

namespace style {

struct Colors {
    const char *window, *sidebar, *card, *border, *text, *subtle, *accent, *accentHover,
               *input, *bubble, *log, *hover, *selected, *notice, *noticeBorder, *onAccent;
};

struct Theme {
    const char *id;
    const char *name;
    Colors light, dark;
};

// The first one is the default.
inline const QList<Theme> &themes() {
    static const QList<Theme> list = {
        {"indigo", "Indigo",
         {"#f4f5f8", "#e9ebf0", "#ffffff", "#d8dce4", "#1c2028", "#6c7482", "#4a67e8", "#3c57d0",
          "#ffffff", "#e4e9ff", "#f8f9fb", "#dfe3ea", "#d5dcfa", "#fff6dd", "#e6cf8a", "#ffffff"},
         {"#1a1c21", "#141619", "#23262d", "#363b46", "#e4e7ec", "#8f97a5", "#7089ff", "#8499ff",
          "#1d2026", "#2b3457", "#16181c", "#2a2e37", "#2f3a66", "#3a3320", "#6b5c2a", "#ffffff"}},
        {"graphite", "Graphite",
         {"#f5f5f4", "#ebebea", "#ffffff", "#d9d9d6", "#1d1d1f", "#6e6e73", "#2c2c2e", "#000000",
          "#ffffff", "#ececec", "#f9f9f8", "#e3e3e1", "#dcdcda", "#fff6dd", "#e6cf8a", "#ffffff"},
         {"#1c1c1e", "#151516", "#262628", "#3a3a3c", "#ececee", "#98989d", "#e5e5e7", "#ffffff",
          "#1f1f21", "#333336", "#171718", "#2f2f32", "#3a3a3d", "#3a3320", "#6b5c2a", "#1c1c1e"}},
        {"forest", "Forest",
         {"#f4f6f2", "#e8ede4", "#ffffff", "#d5ddd0", "#1b241d", "#64705e", "#2f7d4f", "#276a42",
          "#ffffff", "#e1efe4", "#f8faf6", "#dfe7da", "#cfe3d4", "#fff6dd", "#e6cf8a", "#ffffff"},
         {"#171c19", "#121613", "#1f2622", "#33403a", "#e2e9e3", "#8fa094", "#5fbf86", "#75cf98",
          "#1a201c", "#24382c", "#141815", "#27302a", "#2c4636", "#3a3320", "#6b5c2a", "#0f1a13"}},
        {"ocean", "Ocean",
         {"#f2f6f7", "#e4ecee", "#ffffff", "#d0dde0", "#162326", "#5f7479", "#0f7f8c", "#0b6a75",
          "#ffffff", "#dcf0f2", "#f7fafb", "#dbe6e8", "#c6e4e8", "#fff6dd", "#e6cf8a", "#ffffff"},
         {"#141b1d", "#0f1517", "#1c2528", "#2f3d41", "#dfe9eb", "#8aa0a5", "#3cc3cf", "#5fd2dc",
          "#172023", "#1f3a3e", "#11171a", "#243034", "#24474c", "#3a3320", "#6b5c2a", "#0b1a1c"}},
        {"ember", "Ember",
         {"#faf6f2", "#f1ebe4", "#fffdfb", "#e5dbd0", "#2a1f18", "#80705f", "#c9581f", "#b04a17",
          "#fffdfb", "#fbe6d9", "#fcf9f6", "#efe5da", "#f6d9c6", "#fff6dd", "#e6cf8a", "#ffffff"},
         {"#1e1916", "#171310", "#27201c", "#3f342d", "#efe6df", "#a3948a", "#f08a52", "#f5a072",
          "#221c18", "#3d2a20", "#19150f", "#312822", "#4a3123", "#3a3320", "#6b5c2a", "#1e1410"}},
        {"rose", "Rose",
         {"#faf5f7", "#f2e8ec", "#ffffff", "#e8d7de", "#2a1a21", "#846672", "#c13d6a", "#a8325a",
          "#ffffff", "#f8e1ea", "#fcf8fa", "#f0e2e8", "#f3d3df", "#fff6dd", "#e6cf8a", "#ffffff"},
         {"#1d1619", "#161114", "#261d21", "#3f3036", "#f0e4e9", "#a88e99", "#f0729c", "#f48fb1",
          "#211a1d", "#40242f", "#181215", "#31252a", "#4a2a37", "#3a3320", "#6b5c2a", "#2a0f19"}},
    };
    return list;
}

inline const Theme &theme(const QString &id) {
    for (const Theme &t : themes())
        if (id == QLatin1String(t.id))
            return t;
    return themes().first();
}

// Appearance: "system" (follow macOS), "light" or "dark".
inline QStringList appearances() { return {QStringLiteral("system"), QStringLiteral("light"), QStringLiteral("dark")}; }

// The theme and appearance shown right now: the saved ones, or the ones being
// tried out in the Settings dialog.
struct Shown {
    QString theme, appearance;
};
inline Shown &shown() {
    static Shown s{settings::current().theme, settings::current().appearance};
    return s;
}

inline bool isDark() {
    if (shown().appearance == QLatin1String("dark"))
        return true;
    if (shown().appearance == QLatin1String("light"))
        return false;
    return QGuiApplication::styleHints()->colorScheme() == Qt::ColorScheme::Dark;
}

inline Colors colors() {
    const Theme &t = theme(shown().theme);
    return isDark() ? t.dark : t.light;
}

// Colour for dimmed HTML text inside labels (rich text does not see the stylesheet).
inline QString subtleColor() { return QString::fromLatin1(colors().subtle); }

// Small images a stylesheet can only take from a file (the tick in a ticked
// checkbox, the combo box arrow): drawn at 2x and kept in the app's cache
// folder, one file per colour.
inline QString glyphFile(const char *name, const QString &color) {
    const QString file = paths::cacheDir() + QStringLiteral("/%1_%2.png").arg(QLatin1String(name), QString(color).remove('#'));
    if (QFile::exists(file))
        return file;
    QPixmap pm(28, 28);                           // shown at 14 px
    pm.fill(Qt::transparent);
    QPainter p(&pm);
    p.setRenderHint(QPainter::Antialiasing);
    p.setPen(QPen(QColor(color), 3.6, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
    if (qstrcmp(name, "check") == 0) {
        p.drawPolyline(QPolygonF{{6.5, 14.5}, {12, 20}, {21.5, 8.5}});
    } else if (qstrcmp(name, "sidebar") == 0) {   // a window with a pane on its left
        p.setPen(QPen(QColor(color), 2.4, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
        p.drawRoundedRect(QRectF(3, 5, 22, 18), 4, 4);
        p.drawLine(QPointF(11, 5), QPointF(11, 23));
    } else                                        // "chevron": a down arrow
        p.drawPolyline(QPolygonF{{8, 11}, {14, 17}, {20, 11}});
    p.end();
    pm.save(file);
    return file;
}

// ---- the logo ---------------------------------------------------------------
// ":3" on a rounded square in the accent colour. `iconGrid` leaves the margin
// macOS app icons have around their tile (the Dock and the .icns file).
inline QPixmap logo(int size, const Colors &c, bool iconGrid = false) {
    QPixmap pm(size, size);
    pm.fill(Qt::transparent);
    QPainter p(&pm);
    p.setRenderHint(QPainter::Antialiasing);
    p.setRenderHint(QPainter::TextAntialiasing);
    const qreal inset = iconGrid ? size * 100.0 / 1024.0 : 0;
    const QRectF tile(inset, inset, size - 2 * inset, size - 2 * inset);
    const qreal radius = tile.width() * 0.225;
    if (iconGrid) {                               // a soft shadow under the tile, as macOS icons have
        for (int i = 6; i >= 1; --i) {
            QColor shade(0, 0, 0, 7);
            p.setPen(Qt::NoPen);
            p.setBrush(shade);
            const qreal grow = tile.width() * 0.006 * i;
            p.drawRoundedRect(tile.adjusted(-grow, -grow + tile.width() * 0.012, grow, grow + tile.width() * 0.018),
                              radius + grow, radius + grow);
        }
    }
    QLinearGradient fill(tile.topLeft(), tile.bottomRight());
    fill.setColorAt(0, QColor(c.accent).lighter(112));
    fill.setColorAt(1, QColor(c.accentHover));
    p.setPen(Qt::NoPen);
    p.setBrush(fill);
    p.drawRoundedRect(tile, radius, radius);
    // A faint highlight along the top edge, so the tile does not look flat.
    QLinearGradient sheen(tile.topLeft(), tile.bottomLeft());
    sheen.setColorAt(0, QColor(255, 255, 255, 46));
    sheen.setColorAt(0.5, QColor(255, 255, 255, 0));
    p.setBrush(sheen);
    p.drawRoundedRect(tile, radius, radius);

    QFont font(QStringLiteral("Helvetica Neue"));
    font.setStyleHint(QFont::SansSerif);
    font.setWeight(QFont::Bold);
    font.setPixelSize(qMax(6, int(tile.height() * 0.50)));
    p.setFont(font);
    p.setPen(QColor(c.onAccent));
    // Centred on the glyphs themselves, not the font's line box.
    const QString text = QStringLiteral(":3");
    QPainterPath path;
    path.addText(0, 0, font, text);
    const QRectF ink = path.boundingRect();
    p.translate(tile.center() - ink.center());
    p.fillPath(path, QColor(c.onAccent));
    p.end();
    return pm;
}

// The sidebar's logo: redrawn when the theme changes.
class LogoLabel : public QLabel {
public:
    explicit LogoLabel(int size, QWidget *parent = nullptr) : QLabel(parent), m_size(size) {
        setFixedSize(size, size);
        redraw();
    }

protected:
    void changeEvent(QEvent *e) override {
        if (e->type() == QEvent::PaletteChange || e->type() == QEvent::StyleChange)
            redraw();
        QLabel::changeEvent(e);
    }

private:
    void redraw() {
        const qreal dpr = devicePixelRatioF();
        QPixmap pm = logo(int(m_size * dpr), colors());
        pm.setDevicePixelRatio(dpr);
        setPixmap(pm);
    }
    int m_size;
};

// ---- stylesheet and palette -----------------------------------------------------
inline QString sheet(const Colors &c) {
    QString s = QStringLiteral(R"(
QWidget { font-size: 13px; }
QMainWindow, QStackedWidget, QDialog { background: %window; }
QToolTip { background: %card; color: %text; border: 1px solid %border; border-radius: 6px; padding: 5px 7px; }

/* sidebar (MainWindow): #sidebar, #appTitle, the session list #sessions */
#sidebar { background: %sidebar; border-right: 1px solid %border; }
QToolButton#sidebarToggle { border: none; background: transparent; border-radius: 6px; padding: 3px; }
QToolButton#sidebarToggle:hover, QToolButton#railButton:hover { background: %hover; }
QToolButton#railButton { border: none; background: transparent; border-radius: 6px; padding: 4px; font-size: 16px; color: %text; }
QToolButton#railChat { border: 1px solid %border; background: %card; border-radius: 8px; color: %text;
                       font-size: 11px; font-weight: 600; }
QToolButton#railChat:hover { background: %hover; }
QToolButton#railChat:checked { background: %selected; border-color: %accent; }
QFrame#railLine { background: %border; }
#appTitle { font-size: 15px; font-weight: 700; }
QListWidget#sessions { background: transparent; border: none; outline: 0; }
QListWidget#sessions::item { padding: 7px 10px; margin: 1px 0; border-radius: 8px; color: %text; }
QListWidget#sessions::item:hover { background: %hover; }
QListWidget#sessions::item:selected { background: %selected; color: %text; }

/* cards */
QGroupBox { background: %card; border: 1px solid %border; border-radius: 12px;
            margin-top: 26px; padding: 12px 14px 14px 14px; font-weight: 600; }
QGroupBox::title { subcontrol-origin: margin; subcontrol-position: top left; left: 6px; top: 5px; color: %subtle; }
QGroupBox QWidget { font-weight: normal; }
#pageTitle { font-size: 22px; font-weight: 700; }
QLabel#intro { font-size: 14px; line-height: 140%; }
#pageHeader { font-size: 14px; }
#subtle, QStatusBar, QStatusBar QLabel { color: %subtle; }
QStatusBar { background: %window; border-top: 1px solid %border; }
QStatusBar::item { border: none; }
/* #notice: something the user should fix (start page) */
QLabel#notice { background: %notice; border: 1px solid %noticeBorder; border-radius: 10px; padding: 10px 13px; }

/* buttons: #primary is the one main action of a page, flat ones are links */
QPushButton { background: %card; color: %text; border: 1px solid %border; border-radius: 7px;
              padding: 5px 14px; min-height: 18px; }
QPushButton:hover { border-color: %accent; }
QPushButton:pressed { background: %hover; }
QPushButton:focus { outline: none; }
QPushButton:disabled { color: %subtle; background: transparent; }
QPushButton#primary, QPushButton:default { background: %accent; color: %onAccent; border-color: %accent; }
QPushButton#primary { font-weight: 600; }
QPushButton#primary:hover, QPushButton:default:hover { background: %accentHover; border-color: %accentHover; }
QPushButton#primary:disabled, QPushButton:default:disabled { background: %border; border-color: %border; color: %subtle; }
QPushButton:flat { background: transparent; border: none; color: %accent; padding: 5px 6px; }
QPushButton:flat:hover { text-decoration: underline; }
QToolButton { border: none; background: transparent; color: %subtle; padding: 2px 4px; border-radius: 4px; }
QToolButton:hover { background: %hover; color: %text; }

/* radio buttons and checkboxes: drawn here so they read the same in every theme */
QRadioButton, QCheckBox { spacing: 7px; color: %text; }
QRadioButton:disabled, QCheckBox:disabled { color: %subtle; }
QRadioButton::indicator, QCheckBox::indicator { width: 14px; height: 14px; border: 1px solid %subtle; background: %input; }
QRadioButton::indicator { border-radius: 8px; }
QCheckBox::indicator { border-radius: 4px; }
QRadioButton::indicator:hover, QCheckBox::indicator:hover { border-color: %accent; }
QRadioButton::indicator:checked { border: 5px solid %accent; width: 6px; height: 6px; background: %onAccent; }
QCheckBox::indicator:checked { background: %accent; border-color: %accent; image: url("%check"); }
QRadioButton::indicator:disabled, QCheckBox::indicator:disabled { border-color: %border; }
QRadioButton::indicator:checked:disabled { border-color: %subtle; }
QCheckBox::indicator:checked:disabled { background: %subtle; border-color: %subtle; }

/* text inputs; process output and the chat's agent log are #log */
QLineEdit, QPlainTextEdit, QSpinBox { background: %input; color: %text; border: 1px solid %border; border-radius: 7px;
                                      padding: 5px 8px; selection-background-color: %accent; selection-color: %onAccent; }
QLineEdit:focus, QPlainTextEdit:focus, QSpinBox:focus { border-color: %accent; }
QLineEdit:disabled, QPlainTextEdit:disabled, QSpinBox:disabled { color: %subtle; background: %window; }
QPlainTextEdit#chatInput { padding: 6px 10px; border-radius: 12px; font-size: 14px; }
QLineEdit#sessionFilter { border-radius: 8px; padding: 4px 8px; }
QPlainTextEdit#log { background: %log; color: %subtle; font-family: Menlo, Monaco, monospace; font-size: 11px;
                     border-radius: 10px; }

/* drop-down lists */
QComboBox { background: %input; color: %text; border: 1px solid %border; border-radius: 7px;
            padding: 4px 26px 4px 8px; min-height: 20px; }
QComboBox:hover, QComboBox:focus, QComboBox:on { border-color: %accent; }
QComboBox:disabled { color: %subtle; background: %window; }
QComboBox::drop-down { subcontrol-origin: padding; subcontrol-position: center right; width: 22px; border: none; }
QComboBox::down-arrow { image: url("%chevron"); width: 12px; height: 12px; }
QComboBox QAbstractItemView { background: %card; color: %text; border: 1px solid %border; border-radius: 8px;
                              padding: 4px; outline: 0; selection-background-color: %accent; selection-color: %onAccent; }
QComboBox QLineEdit { border: none; padding: 0; background: transparent; }

/* menus */
QMenu { background: %card; color: %text; border: 1px solid %border; border-radius: 8px; padding: 4px; }
QMenu::item { padding: 5px 18px 5px 12px; border-radius: 5px; }
QMenu::item:selected { background: %accent; color: %onAccent; }
QMenu::item:disabled { color: %subtle; }
QMenu::separator { height: 1px; background: %border; margin: 4px 6px; }

/* tabs (the MCP server dialog) */
QTabWidget::pane { border: 1px solid %border; border-radius: 10px; background: %card; top: -1px; }
QTabBar::tab { background: transparent; color: %subtle; padding: 6px 14px; border: none;
               border-bottom: 2px solid transparent; margin-right: 2px; }
QTabBar::tab:selected { color: %text; border-bottom-color: %accent; font-weight: 600; }
QTabBar::tab:hover:!selected { color: %text; }

/* other lists */
QListWidget { background: %input; color: %text; border: 1px solid %border; border-radius: 8px; outline: 0; }
QListWidget::item:selected { background: %selected; color: %text; }

/* chat transcript: #transcript (scroll area), #transcriptColumn, #speaker, #userBubble, #note */
QScrollArea#transcript { background: %card; border: 1px solid %border; border-radius: 12px; }
#transcriptColumn { background: %card; }
QLabel#speaker, QLabel#workTitle { color: %subtle; font-size: 11px; font-weight: 700; }
QFrame#userBubble { background: %bubble; border-radius: 12px; }
QTextBrowser { background: transparent; border: none; }
QTextBrowser#note { font-family: Menlo, Monaco, monospace; font-size: 11px; }
QToolButton#showMore { color: %accent; font-size: 11px; padding: 0 2px; border: none; background: transparent; }
/* the model's work, apart from its answers: #workChip (its line in the transcript), #workPanel */
QToolButton#workChip { color: %subtle; font-size: 12px; background: transparent; border: 1px solid %border;
                       border-radius: 10px; padding: 3px 10px; margin: 2px 0 4px 0; }
QToolButton#workChip:hover { background: %hover; color: %text; }
/* the chat's panel on the right: #sidePanel, its tabs #panelTab, its pages */
QFrame#sidePanel { background: %card; border: 1px solid %border; border-radius: 12px; }
QScrollArea#workPage, #workColumn, QScrollArea#panelPage, #panelColumn { background: %card; border: none; }
QToolButton#panelTab { color: %subtle; background: transparent; border: none; border-radius: 7px; padding: 4px 8px; }
QToolButton#panelTab:hover { background: %hover; color: %text; }
QToolButton#panelTab:checked { background: %selected; color: %text; font-weight: 600; }
QFrame#runCard { background: %card; border: 1px solid %border; border-radius: 10px; }
QFrame#runCardWaiting { background: %notice; border: 1px solid %noticeBorder; border-radius: 10px; }
QLabel#runStatus { color: %subtle; }
QToolButton#runToggle { color: %subtle; border: none; background: transparent; padding: 0 2px; font-size: 14px; }
QToolButton#runToggle:hover { color: %text; }
QLabel#runStatus[failed="true"] { color: %text; font-weight: 600; }
QPushButton#dangerBadge { background: %notice; border: 1px solid %noticeBorder; border-radius: 8px; padding: 4px 10px; font-weight: 600; }
QPushButton#dangerBadge:hover { border-color: %accent; }
QFrame#approvalInChat { background: %notice; border: 1px solid %noticeBorder; border-radius: 10px; }
QLabel#approvalInChatTitle { font-weight: 600; }
QLabel#approvalInChatCode { background: %card; border: 1px solid %border; border-radius: 6px; padding: 6px 8px; }
QPushButton#approvalChip { background: transparent; border: none; color: %accent; padding: 5px 6px; }
QPushButton#approvalChip:hover { text-decoration: underline; }
QWidget#displayOverlay QLabel#displayOverlayTitle { font-weight: 600; }
QPushButton#displayOverlayBeside:checked, QPushButton#displayOverlayFull:checked { background: %selected; border-color: %accent; }
QLabel#approvalWarning { font-weight: 600; }
QLabel#approvalState { font-weight: 600; }
QLabel#ranWith { color: %subtle; }
QLabel#runNote { font-style: italic; }
QLabel#alwaysAsks { color: %subtle; font-style: italic; }
QFrame#jobBox { background: %window; border: 1px solid %border; border-radius: 8px; }
QFrame#jobBox QLabel#jobCard { background: transparent; border: none; padding: 0; }
QFrame#jobBox QPushButton:flat { padding: 2px 4px; }
QPushButton#jobsChip { background: %card; border: 1px solid %border; border-radius: 8px; padding: 6px 12px; text-align: left; color: %text; }
QPushButton#jobsChip:hover { border-color: %accent; }
QLabel#jobTime { color: %subtle; }
QLabel#jobCard, QLabel#workerCard { background: %window; border: 1px solid %border; border-radius: 8px; padding: 6px 8px; }
QLabel#workerCard { background: transparent; border: none; padding: 4px 0 0 0; }
QToolButton#addWorker { color: %accent; background: transparent; border: 1px dashed %border; border-radius: 7px;
                        padding: 3px 10px; }
QToolButton#addWorker:hover { background: %hover; }
QToolButton#addWorker::menu-indicator { image: none; width: 0; }
QProgressBar#usageBar { background: %hover; border: none; border-radius: 3px; }
QProgressBar#usageBar::chunk { background: %accent; border-radius: 3px; }
QLabel#workPrompt { font-weight: 600; padding: 2px 0 6px 0; }
QToolButton#workToggle, QToolButton#chatView { color: %text; background: transparent; border: 1px solid %border;
                                               border-radius: 7px; padding: 3px 10px; }
QToolButton#chatView { padding-right: 18px; }
QToolButton#chatView::menu-indicator { subcontrol-origin: padding; subcontrol-position: center right; right: 6px; }
QToolButton#workToggle:hover, QToolButton#chatView:hover { background: %hover; }
QToolButton#workToggle:checked { background: %selected; border-color: %accent; }
QToolButton#showMore:hover { text-decoration: underline; }
QFrame#chip { background: %hover; border-radius: 8px; }

/* the effort scale (EffortScale): #effortSlider and the level's name #effortName; chat model picker #chatModel */
QSlider#effortSlider { min-height: 22px; }
QSlider#effortSlider::groove:horizontal { height: 4px; background: %border; border-radius: 2px; }
QSlider#effortSlider::sub-page:horizontal { background: %accent; border-radius: 2px; }
QSlider#effortSlider::handle:horizontal { width: 14px; height: 14px; margin: -6px 0; border-radius: 8px;
                                          background: %card; border: 2px solid %accent; }
QSlider#effortSlider::handle:horizontal:hover { background: %accent; }
QSlider#effortSlider::sub-page:horizontal:disabled { background: %subtle; }
QSlider#effortSlider::handle:horizontal:disabled { border-color: %subtle; background: %window; }
QLabel#effortName { font-weight: 600; }
QLabel#effortName:disabled { color: %subtle; }
QComboBox#chatModel { min-width: 190px; }

/* the theme previews in Settings (#themeSwatch) */
QPushButton#themeSwatch { padding: 4px 10px; border-radius: 8px; }
QPushButton#themeSwatch:checked { border: 2px solid %accent; }

QSplitter::handle { background: transparent; }
QScrollBar:vertical { background: transparent; width: 10px; margin: 2px; }
QScrollBar::handle:vertical { background: %border; border-radius: 3px; min-height: 30px; }
QScrollBar::handle:vertical:hover { background: %subtle; }
QScrollBar:horizontal { background: transparent; height: 10px; margin: 2px; }
QScrollBar::handle:horizontal { background: %border; border-radius: 3px; min-width: 30px; }
QScrollBar::handle:horizontal:hover { background: %subtle; }
QScrollBar::add-line, QScrollBar::sub-line { width: 0; height: 0; }
QScrollBar::add-page, QScrollBar::sub-page { background: transparent; }
)");
    const std::pair<const char *, const char *> tokens[] = {
        {"%window", c.window}, {"%sidebar", c.sidebar}, {"%card", c.card}, {"%border", c.border},
        {"%text", c.text}, {"%subtle", c.subtle}, {"%accentHover", c.accentHover}, {"%accent", c.accent},
        {"%input", c.input}, {"%bubble", c.bubble}, {"%log", c.log}, {"%hover", c.hover}, {"%selected", c.selected},
        {"%noticeBorder", c.noticeBorder}, {"%notice", c.notice}, {"%onAccent", c.onAccent}};
    s.replace(QLatin1String("%check"), glyphFile("check", QLatin1String(c.onAccent)));
    s.replace(QLatin1String("%chevron"), glyphFile("chevron", QLatin1String(c.subtle)));
    for (const auto &[token, value] : tokens)
        s.replace(QLatin1String(token), QLatin1String(value));
    return s;
}

inline QPalette palette(const Colors &c) {
    QPalette p;
    const QColor text(c.text), subtle(c.subtle);
    p.setColor(QPalette::Window, QColor(c.window));
    p.setColor(QPalette::WindowText, text);
    p.setColor(QPalette::Base, QColor(c.input));
    p.setColor(QPalette::AlternateBase, QColor(c.card));
    p.setColor(QPalette::Text, text);
    p.setColor(QPalette::Button, QColor(c.card));
    p.setColor(QPalette::ButtonText, text);
    p.setColor(QPalette::ToolTipBase, QColor(c.card));
    p.setColor(QPalette::ToolTipText, text);
    p.setColor(QPalette::PlaceholderText, subtle);
    p.setColor(QPalette::Highlight, QColor(c.accent));
    p.setColor(QPalette::HighlightedText, QColor(c.onAccent));
    p.setColor(QPalette::Link, QColor(c.accent));
    p.setColor(QPalette::Mid, QColor(c.border));
    for (QPalette::ColorRole role : {QPalette::WindowText, QPalette::Text, QPalette::ButtonText})
        p.setColor(QPalette::Disabled, role, subtle);
    return p;
}

// Paint the app in the theme and appearance in shown().
inline void repaint() {
    auto *app = qobject_cast<QApplication *>(QCoreApplication::instance());
    if (!app)
        return;
    const Colors c = colors();
    app->setPalette(palette(c));
    app->setStyleSheet(sheet(c));
    QIcon icon;
    for (int size : {32, 64, 128, 256, 512})
        icon.addPixmap(logo(size, c, true));
    app->setWindowIcon(icon);                    // the window and, while the app runs, its Dock icon
}

// Show a theme and appearance (the Settings dialog tries them out with this;
// pass the saved ones to go back).
inline void show(const QString &themeId, const QString &appearance) {
    shown() = {themeId, appearance};
    const Qt::ColorScheme scheme = appearance == QLatin1String("light") ? Qt::ColorScheme::Light
                                 : appearance == QLatin1String("dark")  ? Qt::ColorScheme::Dark
                                                                        : Qt::ColorScheme::Unknown;
    // Also makes the window's title bar and the native dialogs match; when it
    // changes the scheme, colorSchemeChanged repaints the app (connected in apply()).
    const Qt::ColorScheme before = QGuiApplication::styleHints()->colorScheme();
    QGuiApplication::styleHints()->setColorScheme(scheme);
    if (QGuiApplication::styleHints()->colorScheme() == before)
        repaint();
}

// Show the saved theme and appearance.
inline void showSaved() { show(settings::current().theme, settings::current().appearance); }

// Call once after creating the QApplication. Follows light/dark changes.
inline void apply(QApplication &app) {
    app.setStyle(QStringLiteral("Fusion"));   // the one style that draws the same everywhere and takes a palette
    QObject::connect(QGuiApplication::styleHints(), &QStyleHints::colorSchemeChanged, &app, [] { repaint(); });
    showSaved();
}

} // namespace style
