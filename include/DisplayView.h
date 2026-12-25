#pragma once
#include <QBitArray>
#include <QByteArray>
#include <QImage>
#include <QMargins>
#include <QPointer>
#include <QString>
#include <QWidget>

class QLocalSocket;
class QLabel;
class QPushButton;
class QTimer;

// ---------------------------------------------------------------------------
// A sandbox box's virtual screen (python/display.py), on a GUI program's card: a small VNC
// client on the Unix socket the box's display is relayed out to. It draws the screen scaled to
// the card, and passes your mouse and keyboard to the program once you click it.
//
// Only VNC's plain parts: version 3.8, no authentication (the socket is only yours), 32-bit true
// colour, raw and copy-rect updates. Waits for the socket while the box starts.
// ---------------------------------------------------------------------------
class DisplayView : public QWidget {
    Q_OBJECT
public:
    explicit DisplayView(const QString &socketPath, QWidget *parent = nullptr);
    ~DisplayView() override;

    QString socketPath() const { return m_path; }
    bool connected() const { return m_stage == Stage::Normal; }
    QSize screenSize() const { return m_screen.size(); }
    QImage screen() const { return m_screen; }

    bool hasHeightForWidth() const override { return true; }
    int heightForWidth(int w) const override;
    QSize sizeHint() const override;

    // For tests: the framebuffer point a widget point maps to (-1, -1 outside it).
    QPoint toScreen(const QPointF &p) const;
    // Scaled up past its real size to fill the widget (on a card: yes; in the large view: no).
    void setUpscale(bool on) { m_upscale = on; update(); }
    // A large view (the larger view, or a detached window): while one of the same screen is up,
    // the card's small view pulls no updates.
    void setLarge(bool on) { m_large = on; }
    bool large() const { return m_large; }

signals:
    void stateChanged(const QString &text);   // "Waiting for the screen…", "Connected", "The screen closed"

protected:
    void paintEvent(QPaintEvent *) override;
    void mousePressEvent(QMouseEvent *e) override;
    void mouseReleaseEvent(QMouseEvent *e) override;
    void mouseMoveEvent(QMouseEvent *e) override;
    void wheelEvent(QWheelEvent *e) override;
    void keyPressEvent(QKeyEvent *e) override;
    void keyReleaseEvent(QKeyEvent *e) override;
    void focusOutEvent(QFocusEvent *e) override;
    void showEvent(QShowEvent *e) override;
    bool focusNextPrevChild(bool) override { return false; }   // Tab goes to the program

private:
    enum class Stage { Connecting, Version, Security, SecurityResult, ServerInit, Normal, Closed };
    void tryConnect();
    void onData();
    bool step();                     // handles one thing from the buffer; false when it needs more
    bool readUpdate();
    void requestUpdate(bool incremental);
    bool idle() const;               // nobody sees it: it pulls no updates
    void sendPointer(const QPointF &p, Qt::MouseButtons buttons, int extra = 0);
    void sendKey(quint32 keysym, bool down);
    static quint32 keysymFor(const QKeyEvent *e);
    QRectF target() const;           // where the screen is drawn in the widget
    void say(const QString &text);

    QString m_path;
    QLocalSocket *m_socket = nullptr;
    QTimer *m_retry = nullptr;
    QTimer *m_refresh = nullptr;
    QByteArray m_buf;
    Stage m_stage = Stage::Connecting;
    QImage m_screen;
    int m_tries = 0;
    bool m_waitingUpdate = false;
    // A FramebufferUpdate being read: how many rectangles are left.
    int m_rectsLeft = -1;
    QList<quint32> m_down;           // keys held, released on focus loss
    QString m_state;
    bool m_upscale = true;
    bool m_large = false;
    QBitArray m_rowsSeen;            // rows of the screen it has had at least once
    bool m_busy = false;             // frames coming fast: drawn without smoothing
    qint64 m_lastFrame = 0;
};

// The same screen, large: over the window (not a window of its own), scaled to fit and never past
// its real size, with its own connection to the display (the display is shared). Over the whole
// window, or beside the chat (the chat stays on the left, where you can read it and answer runs;
// drag the edge between them); and the window can go full screen with it. ✕ or Esc (when the
// screen itself doesn't have your keyboard) goes back, and out of full screen if it went in.
class DisplayOverlay : public QWidget {
    Q_OBJECT
public:
    static DisplayOverlay *open(QWidget *over, const QString &socketPath, const QString &title);
    DisplayView *view() const { return m_view; }
    bool beside() const { return m_beside; }
    void setBeside(bool on);
    void setFullScreen(bool on);

signals:
    void besideChanged(bool on);               // (and false when it closes)

protected:
    bool eventFilter(QObject *o, QEvent *e) override;
    void keyPressEvent(QKeyEvent *e) override;
    void paintEvent(QPaintEvent *) override;
    void closeEvent(QCloseEvent *e) override;
    void resizeEvent(QResizeEvent *e) override;

private:
    DisplayOverlay(QWidget *over, const QString &socketPath, const QString &title);
    void place();
    void fitBar();                             // narrow: no hint, then the buttons as icons

    DisplayView *m_view = nullptr;
    QWidget *m_edge = nullptr;                 // beside the chat: dragged to share the window
    QPushButton *m_besideButton = nullptr;
    QPushButton *m_fullButton = nullptr;
    QPushButton *m_backButton = nullptr;
    QPushButton *m_detachButton = nullptr;
    QLabel *m_hint = nullptr;
    QLabel *m_title = nullptr;
    bool m_beside = false;
    double m_share = 0.5;                      // beside the chat: how much of the window's width it takes
    bool m_madeFullScreen = false;             // it put the window in full screen (and takes it out)
    // Beside the chat, the window's content (its central widget) gives up the screen's width, so the
    // chat sits beside it rather than under it: its maximum width, put back after.
    QPointer<QWidget> m_reserved;
    int m_savedMax = QWIDGETSIZE_MAX;
    void reserve(int width);                   // 0: gives it all back
};

// The same screen in a window of its own, to put on another monitor: scaled to fit (up past its
// real size too), full screen on whichever monitor it is on, and where you put it last time. Closing
// it closes the view only: the program keeps running in the chat's box, its screen on its card.
class DisplayWindow : public QWidget {
    Q_OBJECT
public:
    static DisplayWindow *open(const QString &socketPath, const QString &title);
    DisplayView *view() const { return m_view; }

protected:
    void keyPressEvent(QKeyEvent *e) override;
    void closeEvent(QCloseEvent *e) override;
    void changeEvent(QEvent *e) override;

private:
    DisplayWindow(const QString &socketPath, const QString &title);
    void fitBar();
    DisplayView *m_view = nullptr;
    QPushButton *m_full = nullptr;
};
