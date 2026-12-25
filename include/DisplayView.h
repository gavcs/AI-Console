#pragma once
#include <QByteArray>
#include <QImage>
#include <QString>
#include <QWidget>

class QLocalSocket;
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
    bool focusNextPrevChild(bool) override { return false; }   // Tab goes to the program

private:
    enum class Stage { Connecting, Version, Security, SecurityResult, ServerInit, Normal, Closed };
    void tryConnect();
    void onData();
    bool step();                     // handles one thing from the buffer; false when it needs more
    bool readUpdate();
    void requestUpdate(bool incremental);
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
};
