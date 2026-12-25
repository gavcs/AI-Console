#include "DisplayView.h"

#include <QApplication>
#include <QHBoxLayout>
#include <QSettings>
#include <QKeyEvent>
#include <QLabel>
#include <QPushButton>
#include <QVBoxLayout>
#include <QLocalSocket>
#include <QMainWindow>
#include <QMouseEvent>
#include <QDateTime>
#include <QPainter>
#include <QTimer>
#include <QWheelEvent>
#include <QtEndian>

namespace {
constexpr int kMaxTries = 240;        // a box can take a while to start (half a second apart)

quint16 be16(const char *p) { return qFromBigEndian<quint16>(reinterpret_cast<const uchar *>(p)); }
quint32 be32(const char *p) { return qFromBigEndian<quint32>(reinterpret_cast<const uchar *>(p)); }

void put16(QByteArray &b, quint16 v) {
    b.append(char(v >> 8));
    b.append(char(v & 0xff));
}
void put32(QByteArray &b, quint32 v) {
    put16(b, quint16(v >> 16));
    put16(b, quint16(v & 0xffff));
}
} // namespace

DisplayView::DisplayView(const QString &socketPath, QWidget *parent) : QWidget(parent), m_path(socketPath) {
    setObjectName("displayView");
    setFocusPolicy(Qt::ClickFocus);
    setMouseTracking(true);
    setMinimumHeight(160);
    setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Preferred);
    setToolTip("The program's screen. Click it to use it with your mouse and keyboard.");
    m_retry = new QTimer(this);
    m_retry->setSingleShot(true);
    m_retry->setInterval(500);
    connect(m_retry, &QTimer::timeout, this, &DisplayView::tryConnect);
    m_refresh = new QTimer(this);
    m_refresh->setSingleShot(true);
    m_refresh->setInterval(66);                     // at most ~15 updates a second
    connect(m_refresh, &QTimer::timeout, this, [this] { requestUpdate(true); });
    say(QStringLiteral("Waiting for the screen…"));
    tryConnect();
}

DisplayView::~DisplayView() {
    if (m_socket)
        m_socket->abort();
}

void DisplayView::say(const QString &text) {
    if (text == m_state)
        return;
    m_state = text;
    emit stateChanged(text);
    update();
}

void DisplayView::tryConnect() {
    if (m_socket) {
        m_socket->abort();
        m_socket->deleteLater();
    }
    m_buf.clear();
    m_rectsLeft = -1;
    m_waitingUpdate = false;
    m_stage = Stage::Connecting;
    m_socket = new QLocalSocket(this);
    connect(m_socket, &QLocalSocket::connected, this, [this] { m_stage = Stage::Version; });
    connect(m_socket, &QLocalSocket::readyRead, this, &DisplayView::onData);
    connect(m_socket, &QLocalSocket::disconnected, this, [this] {
        if (m_stage == Stage::Normal) {
            m_stage = Stage::Closed;
            say(QStringLiteral("The screen closed"));
        } else if (m_stage != Stage::Closed && ++m_tries < kMaxTries) {
            m_retry->start();                         // the box's display isn't up yet
        }
    });
    connect(m_socket, &QLocalSocket::errorOccurred, this, [this](QLocalSocket::LocalSocketError) {
        if (m_stage == Stage::Connecting && ++m_tries < kMaxTries)
            m_retry->start();
        else if (m_stage == Stage::Connecting)
            say(QStringLiteral("The screen didn't start"));
    });
    m_socket->connectToServer(m_path);
}

void DisplayView::onData() {
    m_buf += m_socket->readAll();
    while (step()) {
    }
}

bool DisplayView::step() {
    switch (m_stage) {
    case Stage::Version:
        if (m_buf.size() < 12)
            return false;
        if (!m_buf.startsWith("RFB 003.")) {
            m_stage = Stage::Closed;
            say(QStringLiteral("That isn't a VNC screen"));
            m_socket->abort();
            return false;
        }
        m_buf.remove(0, 12);
        m_socket->write("RFB 003.008\n");
        m_stage = Stage::Security;
        return true;
    case Stage::Security: {
        if (m_buf.isEmpty())
            return false;
        const int n = uchar(m_buf[0]);
        if (n == 0 || m_buf.size() < 1 + n)
            return n == 0 ? (m_socket->abort(), false) : false;   // (it closes with a reason)
        const QByteArray types = m_buf.mid(1, n);
        m_buf.remove(0, 1 + n);
        if (!types.contains(char(1))) {
            m_stage = Stage::Closed;
            say(QStringLiteral("The screen wants a password"));
            m_socket->abort();
            return false;
        }
        m_socket->write(QByteArray(1, char(1)));
        m_stage = Stage::SecurityResult;
        return true;
    }
    case Stage::SecurityResult:
        if (m_buf.size() < 4)
            return false;
        if (be32(m_buf.constData()) != 0) {
            m_stage = Stage::Closed;
            say(QStringLiteral("The screen refused the connection"));
            m_socket->abort();
            return false;
        }
        m_buf.remove(0, 4);
        m_socket->write(QByteArray(1, char(1)));       // ClientInit: shared
        m_stage = Stage::ServerInit;
        return true;
    case Stage::ServerInit: {
        if (m_buf.size() < 24)
            return false;
        const int nameLen = int(be32(m_buf.constData() + 20));
        if (m_buf.size() < 24 + nameLen)
            return false;
        const int w = be16(m_buf.constData()), h = be16(m_buf.constData() + 2);
        m_buf.remove(0, 24 + nameLen);
        m_screen = QImage(w, h, QImage::Format_RGB32);
        m_screen.fill(Qt::black);
        m_rowsSeen = QBitArray(h);
        // 32 bits a pixel, little-endian, red at 16, green at 8, blue at 0: QImage::Format_RGB32.
        QByteArray pf;
        pf.append(char(0)).append(3, char(0));
        pf.append(char(32)).append(char(24)).append(char(0)).append(char(1));
        put16(pf, 255);
        put16(pf, 255);
        put16(pf, 255);
        pf.append(char(16)).append(char(8)).append(char(0)).append(3, char(0));
        m_socket->write(pf);
        QByteArray enc;
        enc.append(char(2)).append(char(0));
        put16(enc, 2);
        put32(enc, 1);                                   // CopyRect
        put32(enc, 0);                                   // raw
        m_socket->write(enc);
        m_stage = Stage::Normal;
        m_tries = 0;
        say(QStringLiteral("Connected"));
        updateGeometry();
        requestUpdate(false);
        return true;
    }
    case Stage::Normal:
        return readUpdate();
    default:
        return false;
    }
}

bool DisplayView::readUpdate() {
    if (m_rectsLeft < 0) {
        if (m_buf.isEmpty())
            return false;
        const int kind = uchar(m_buf[0]);
        if (kind == 0) {                                 // FramebufferUpdate
            if (m_buf.size() < 4)
                return false;
            m_rectsLeft = be16(m_buf.constData() + 2);
            m_buf.remove(0, 4);
        } else if (kind == 1) {                          // SetColourMapEntries (not used in true colour)
            if (m_buf.size() < 6)
                return false;
            const int count = be16(m_buf.constData() + 4);
            if (m_buf.size() < 6 + count * 6)
                return false;
            m_buf.remove(0, 6 + count * 6);
            return true;
        } else if (kind == 2) {                          // Bell
            m_buf.remove(0, 1);
            return true;
        } else if (kind == 3) {                          // ServerCutText
            if (m_buf.size() < 8)
                return false;
            const int len = int(be32(m_buf.constData() + 4));
            if (m_buf.size() < 8 + len)
                return false;
            m_buf.remove(0, 8 + len);
            return true;
        } else {
            m_stage = Stage::Closed;
            say(QStringLiteral("The screen sent something this view doesn't know"));
            m_socket->abort();
            return false;
        }
    }
    while (m_rectsLeft > 0) {
        if (m_buf.size() < 12)
            return false;
        const char *p = m_buf.constData();
        const int x = be16(p), y = be16(p + 2), w = be16(p + 4), h = be16(p + 6);
        const qint32 enc = qint32(be32(p + 8));
        if (enc == 0) {
            const qint64 need = 12 + qint64(w) * h * 4;
            if (m_buf.size() < need)
                return false;
            const uchar *src = reinterpret_cast<const uchar *>(p + 12);
            for (int row = 0; row < h && y + row < m_screen.height(); ++row) {
                const int cols = qMin(w, m_screen.width() - x);
                if (cols > 0)
                    memcpy(m_screen.scanLine(y + row) + x * 4, src + qint64(row) * w * 4, size_t(cols) * 4);
                if (x == 0 && w >= m_screen.width())
                    m_rowsSeen.setBit(y + row);
            }
            m_buf.remove(0, int(need));
        } else if (enc == 1) {                           // CopyRect: from (sx, sy)
            if (m_buf.size() < 16)
                return false;
            const int sx = be16(p + 12), sy = be16(p + 14);
            const QImage part = m_screen.copy(sx, sy, w, h);
            QPainter painter(&m_screen);
            painter.drawImage(x, y, part);
            m_buf.remove(0, 16);
        } else {
            m_stage = Stage::Closed;
            say(QStringLiteral("The screen sent an update this view can't draw"));
            m_socket->abort();
            return false;
        }
        --m_rectsLeft;
    }
    m_rectsLeft = -1;
    m_waitingUpdate = false;
    const qint64 now = QDateTime::currentMSecsSinceEpoch();
    m_busy = now - m_lastFrame < 200;               // changing fast: drawn without smoothing
    m_lastFrame = now;
    update();
    m_refresh->start();
    return true;
}

bool DisplayView::idle() const {
    // Nobody sees it: hidden (a folded card, a closed panel), or its window is minimised; or it is
    // a card's small view while the large view of the same screen is open.
    if (!isVisible() || (window() && window()->isMinimized()))
        return true;
    if (!m_large)
        for (QWidget *top : QApplication::topLevelWidgets())
            for (DisplayView *v : top->findChildren<DisplayView *>())
                if (v != this && v->large() && v->socketPath() == m_path && v->isVisible() &&
                    !v->window()->isMinimized())
                    return true;
    return false;
}

void DisplayView::requestUpdate(bool incremental) {
    if (m_stage != Stage::Normal || m_waitingUpdate || m_screen.isNull())
        return;
    // Until every row has come once (Xvnc can send the cursor's corner first), the whole screen.
    if (incremental && m_rowsSeen.count(true) < m_rowsSeen.size())
        incremental = false;
    if (incremental && idle()) {
        m_refresh->start(500);                     // looks again in a while; nothing is pulled meanwhile
        return;
    }
    m_refresh->setInterval(66);
    QByteArray b;
    b.append(char(3)).append(char(incremental ? 1 : 0));
    put16(b, 0);
    put16(b, 0);
    put16(b, quint16(m_screen.width()));
    put16(b, quint16(m_screen.height()));
    m_socket->write(b);
    m_waitingUpdate = true;
}

QRectF DisplayView::target() const {
    if (m_screen.isNull())
        return {};
    QSizeF s = m_screen.size();
    if (!m_upscale && s.width() <= width() && s.height() <= height()) {
        // It fits at its real size: drawn 1:1, sharp.
    } else {
        s.scale(size(), Qt::KeepAspectRatio);
    }
    return QRectF(QPointF((width() - s.width()) / 2, (height() - s.height()) / 2), s);
}

QPoint DisplayView::toScreen(const QPointF &p) const {
    const QRectF t = target();
    if (t.isEmpty() || !t.contains(p))
        return {-1, -1};
    return QPoint(int((p.x() - t.left()) * m_screen.width() / t.width()),
                  int((p.y() - t.top()) * m_screen.height() / t.height()));
}

int DisplayView::heightForWidth(int w) const {
    const QSize s = m_screen.isNull() ? QSize(1280, 800) : m_screen.size();
    return qMax(minimumHeight(), w * s.height() / qMax(1, s.width()));
}

QSize DisplayView::sizeHint() const { return QSize(640, heightForWidth(640)); }

void DisplayView::paintEvent(QPaintEvent *) {
    QPainter p(this);
    p.fillRect(rect(), QColor(16, 16, 18));
    if (m_stage == Stage::Normal || (!m_screen.isNull() && m_stage == Stage::Closed)) {
        p.setRenderHint(QPainter::SmoothPixmapTransform, !m_busy);
        p.drawImage(target(), m_screen);
        if (hasFocus()) {
            p.setPen(QPen(palette().highlight().color(), 2));
            p.drawRect(target().adjusted(1, 1, -1, -1));
        }
    }
    if (m_stage != Stage::Normal) {
        p.setPen(QColor(200, 200, 205));
        p.drawText(rect(), Qt::AlignCenter, m_state);
    }
}

void DisplayView::sendPointer(const QPointF &pos, Qt::MouseButtons buttons, int extra) {
    if (m_stage != Stage::Normal)
        return;
    const QPoint at = toScreen(pos);
    if (at.x() < 0)
        return;
    int mask = extra;
    if (buttons & Qt::LeftButton)
        mask |= 1;
    if (buttons & Qt::MiddleButton)
        mask |= 2;
    if (buttons & Qt::RightButton)
        mask |= 4;
    QByteArray b;
    b.append(char(5)).append(char(mask));
    put16(b, quint16(at.x()));
    put16(b, quint16(at.y()));
    m_socket->write(b);
}

void DisplayView::mousePressEvent(QMouseEvent *e) {
    setFocus(Qt::MouseFocusReason);
    sendPointer(e->position(), e->buttons());
}
void DisplayView::mouseReleaseEvent(QMouseEvent *e) { sendPointer(e->position(), e->buttons()); }
void DisplayView::mouseMoveEvent(QMouseEvent *e) {
    if (hasFocus() || e->buttons())
        sendPointer(e->position(), e->buttons());
}

void DisplayView::wheelEvent(QWheelEvent *e) {
    if (!hasFocus()) {
        e->ignore();                                     // the transcript scrolls until you click in
        return;
    }
    const int dy = e->angleDelta().y();
    if (dy == 0)
        return;
    const int bit = dy > 0 ? 8 : 16;                     // buttons 4 and 5
    sendPointer(e->position(), e->buttons(), bit);
    sendPointer(e->position(), e->buttons());
}

quint32 DisplayView::keysymFor(const QKeyEvent *e) {
    switch (e->key()) {
    case Qt::Key_Backspace: return 0xff08;
    case Qt::Key_Tab: case Qt::Key_Backtab: return 0xff09;
    case Qt::Key_Return: case Qt::Key_Enter: return 0xff0d;
    case Qt::Key_Escape: return 0xff1b;
    case Qt::Key_Delete: return 0xffff;
    case Qt::Key_Home: return 0xff50;
    case Qt::Key_Left: return 0xff51;
    case Qt::Key_Up: return 0xff52;
    case Qt::Key_Right: return 0xff53;
    case Qt::Key_Down: return 0xff54;
    case Qt::Key_PageUp: return 0xff55;
    case Qt::Key_PageDown: return 0xff56;
    case Qt::Key_End: return 0xff57;
    case Qt::Key_Insert: return 0xff63;
    case Qt::Key_Shift: return 0xffe1;
    // On a Mac, Qt calls ⌘ Control and ⌃ Meta: both are Control to the program (Linux has no ⌘).
    case Qt::Key_Control: case Qt::Key_Meta: return 0xffe3;
    case Qt::Key_Alt: return 0xffe9;
    case Qt::Key_CapsLock: return 0xffe5;
    default: break;
    }
    if (e->key() >= Qt::Key_F1 && e->key() <= Qt::Key_F12)
        return 0xffbe + quint32(e->key() - Qt::Key_F1);
    // With Control held the text is a control character: send the key's letter instead.
    if (e->key() >= Qt::Key_A && e->key() <= Qt::Key_Z &&
        (e->modifiers() & (Qt::ControlModifier | Qt::MetaModifier)))
        return quint32((e->modifiers() & Qt::ShiftModifier) ? e->key() : e->key() + 32);
    const QString text = e->text();
    if (text.size() == 1 && text[0].unicode() >= 0x20) {
        const quint32 c = text[0].unicode();
        return c < 0x100 ? c : 0x01000000 | c;
    }
    if (e->key() >= 0x20 && e->key() < 0x7f)
        return quint32(e->key());
    return 0;
}

void DisplayView::sendKey(quint32 keysym, bool down) {
    if (m_stage != Stage::Normal || keysym == 0)
        return;
    QByteArray b;
    b.append(char(4)).append(char(down ? 1 : 0));
    put16(b, 0);
    put32(b, keysym);
    m_socket->write(b);
    if (down && !m_down.contains(keysym))
        m_down << keysym;
    else if (!down)
        m_down.removeAll(keysym);
}

void DisplayView::keyPressEvent(QKeyEvent *e) { sendKey(keysymFor(e), true); }
void DisplayView::keyReleaseEvent(QKeyEvent *e) {
    if (!e->isAutoRepeat())
        sendKey(keysymFor(e), false);
}

void DisplayView::showEvent(QShowEvent *e) {
    QWidget::showEvent(e);
    if (m_stage == Stage::Normal && !m_waitingUpdate)
        requestUpdate(true);                       // seen again: up to date at once
}

void DisplayView::focusOutEvent(QFocusEvent *e) {
    for (quint32 k : QList<quint32>(m_down))           // nothing stays held down in the program
        sendKey(k, false);
    QWidget::focusOutEvent(e);
    update();
}

// ---- the large view ---------------------------------------------------------------------------

DisplayOverlay *DisplayOverlay::open(QWidget *over, const QString &socketPath, const QString &title) {
    QWidget *top = over ? over->window() : nullptr;
    if (!top)
        return nullptr;
    for (DisplayOverlay *old : top->findChildren<DisplayOverlay *>(QString(), Qt::FindDirectChildrenOnly))
        old->close();
    auto *o = new DisplayOverlay(top, socketPath, title);
    o->show();
    o->raise();
    o->m_view->setFocus(Qt::OtherFocusReason);
    return o;
}

DisplayOverlay::DisplayOverlay(QWidget *over, const QString &socketPath, const QString &title) : QWidget(over) {
    setObjectName("displayOverlay");
    setAttribute(Qt::WA_DeleteOnClose);
    over->installEventFilter(this);
    auto *name = new QLabel(title);
    name->setObjectName("displayOverlayTitle");
    name->setMinimumWidth(40);
    m_title = name;
    auto *hint = new QLabel("Click the screen to use it · Esc goes back when it isn't using your keyboard");
    hint->setObjectName("subtle");
    m_hint = hint;
    m_besideButton = new QPushButton("◧ Chat beside it");
    m_besideButton->setObjectName("displayOverlayBeside");
    m_besideButton->setCheckable(true);
    m_besideButton->setFocusPolicy(Qt::NoFocus);
    m_besideButton->setToolTip("Keeps the chat on the left, where you can read it and answer runs; drag the edge between them");
    connect(m_besideButton, &QPushButton::toggled, this, &DisplayOverlay::setBeside);
    m_fullButton = new QPushButton("⛶ Full screen");
    m_fullButton->setObjectName("displayOverlayFull");
    m_fullButton->setCheckable(true);
    m_fullButton->setFocusPolicy(Qt::NoFocus);
    connect(m_fullButton, &QPushButton::toggled, this, &DisplayOverlay::setFullScreen);
    m_detachButton = new QPushButton("⧉ Detach");
    m_detachButton->setObjectName("displayOverlayDetach");
    m_detachButton->setFocusPolicy(Qt::NoFocus);
    m_detachButton->setToolTip("A window of its own, to put on another monitor; the chat stays here");
    connect(m_detachButton, &QPushButton::clicked, this, [this, socketPath, title] {
        DisplayWindow::open(socketPath, title);
        close();
    });
    auto *back = new QPushButton("✕ Back to the chat");
    m_backButton = back;
    back->setObjectName("displayOverlayClose");
    back->setFocusPolicy(Qt::NoFocus);
    connect(back, &QPushButton::clicked, this, &QWidget::close);
    auto *bar = new QHBoxLayout;
    bar->addWidget(name);
    bar->addSpacing(12);
    bar->addWidget(hint, 1);
    bar->addWidget(m_besideButton);
    bar->addWidget(m_fullButton);
    bar->addWidget(m_detachButton);
    bar->addWidget(back);
    m_view = new DisplayView(socketPath);
    m_view->setUpscale(false);                       // as large as it really is, at most
    m_view->setLarge(true);
    m_view->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Expanding);
    auto *layout = new QVBoxLayout(this);
    layout->setContentsMargins(18, 14, 18, 18);
    layout->setSpacing(10);
    layout->addLayout(bar);
    layout->addWidget(m_view, 1);
    connect(m_view, &DisplayView::stateChanged, this, [this](const QString &state) {
        if (state == QLatin1String("The screen closed"))
            close();
    });
    auto *main = qobject_cast<QMainWindow *>(over);
    m_reserved = main && main->centralWidget() ? main->centralWidget() : nullptr;
    if (m_reserved)
        m_savedMax = m_reserved->maximumWidth();
    m_edge = new QWidget(this);
    m_edge->setObjectName("displayOverlayEdge");
    m_edge->setCursor(Qt::SplitHCursor);
    m_edge->setToolTip("Drag to give the chat or the screen more room");
    m_edge->installEventFilter(this);
    m_edge->hide();
    place();
}

void DisplayOverlay::place() {
    auto *top = parentWidget();
    if (!top)
        return;
    const QRect all = top->rect();
    if (!m_beside) {
        reserve(0);
        setGeometry(all);
        m_edge->hide();
        return;
    }
    // The chat keeps what it needs (at least 520 px): the screen takes the rest of its share.
    const int chatNeeds = qMax(520, m_reserved ? qMax(m_reserved->minimumWidth(), m_reserved->minimumSizeHint().width()) : 0);
    const int w = qBound(360, int(all.width() * m_share), qMax(360, all.width() - chatNeeds));
    reserve(w);
    setGeometry(all.width() - w, 0, w, all.height());
    m_edge->setGeometry(0, 0, 8, height());
    m_edge->show();
    m_edge->raise();
}

void DisplayOverlay::reserve(int width) {
    // A maximum width, not a margin: a margin adds to the content's minimum size, so the window
    // would grow to make room (and the screen, a share of it, with it), past the display's edge.
    if (!m_reserved || !parentWidget())
        return;
    const int max = width > 0 ? qMax(1, parentWidget()->width() - width) : m_savedMax;
    if (m_reserved->maximumWidth() != max)
        m_reserved->setMaximumWidth(max);
}

void DisplayOverlay::setBeside(bool on) {
    const bool changed = m_beside != on;
    m_beside = on;
    if (m_besideButton->isChecked() != on)
        m_besideButton->setChecked(on);
    place();
    update();
    if (changed)
        emit besideChanged(on);
}

void DisplayOverlay::setFullScreen(bool on) {
    QWidget *top = parentWidget() ? parentWidget()->window() : nullptr;
    if (!top)
        return;
    if (m_fullButton->isChecked() != on)
        m_fullButton->setChecked(on);
    if (on && !top->isFullScreen()) {
        top->showFullScreen();
        m_madeFullScreen = true;
    } else if (!on && top->isFullScreen() && m_madeFullScreen) {
        top->showNormal();
        m_madeFullScreen = false;
    }
    fitBar();
}

void DisplayOverlay::resizeEvent(QResizeEvent *e) {
    QWidget::resizeEvent(e);
    fitBar();
}

void DisplayOverlay::fitBar() {
    const bool roomForHint = width() >= 1100, words = width() >= 720;
    m_hint->setVisible(roomForHint);
    m_hint->setToolTip(m_hint->text());
    const bool full = m_fullButton->isChecked();
    m_besideButton->setText(words ? QStringLiteral("◧ Chat beside it") : QStringLiteral("◧"));
    m_fullButton->setText(words ? (full ? QStringLiteral("Exit full screen") : QStringLiteral("⛶ Full screen"))
                                : QStringLiteral("⛶"));
    m_fullButton->setToolTip(full ? QStringLiteral("Exit full screen") : QStringLiteral("Full screen"));
    m_backButton->setText(words ? QStringLiteral("✕ Back to the chat") : QStringLiteral("✕"));
    m_detachButton->setText(words ? QStringLiteral("⧉ Detach") : QStringLiteral("⧉"));
    m_backButton->setToolTip(QStringLiteral("Back to the chat (Esc)"));
}

bool DisplayOverlay::eventFilter(QObject *o, QEvent *e) {
    if (o == parent() && e->type() == QEvent::Resize)
        place();
    if (o == m_edge) {
        static int grabX = 0;
        if (e->type() == QEvent::MouseButtonPress) {
            grabX = int(static_cast<QMouseEvent *>(e)->globalPosition().x());
            return true;
        }
        if (e->type() == QEvent::MouseMove && (static_cast<QMouseEvent *>(e)->buttons() & Qt::LeftButton)) {
            const int x = int(static_cast<QMouseEvent *>(e)->globalPosition().x());
            const int total = qMax(1, parentWidget()->width());
            m_share = qBound(0.3, (width() - (x - grabX)) / double(total), 0.85);
            grabX = x;
            place();
            return true;
        }
    }
    return QWidget::eventFilter(o, e);
}

void DisplayOverlay::keyPressEvent(QKeyEvent *e) {
    if (e->key() == Qt::Key_Escape) {             // (the screen keeps Esc while it has the keyboard)
        close();
        return;
    }
    QWidget::keyPressEvent(e);
}

void DisplayOverlay::closeEvent(QCloseEvent *e) {
    setFullScreen(false);                          // only if it went in for this
    reserve(0);                                    // the chat gets its room back
    if (m_beside)
        emit besideChanged(false);
    QWidget::closeEvent(e);
}

void DisplayOverlay::paintEvent(QPaintEvent *) {
    QPainter p(this);
    p.fillRect(rect(), QColor(10, 10, 12, 245));
    if (m_beside) {
        p.fillRect(QRect(0, 0, 8, height()), palette().mid());
    }
}

// ---- the detached window ----------------------------------------------------------------------

DisplayWindow *DisplayWindow::open(const QString &socketPath, const QString &title) {
    for (QWidget *top : QApplication::topLevelWidgets())
        if (auto *w = qobject_cast<DisplayWindow *>(top); w && w->m_view->socketPath() == socketPath) {
            w->showNormal();
            w->raise();
            w->activateWindow();
            return w;
        }
    auto *w = new DisplayWindow(socketPath, title);
    w->show();
    w->raise();
    w->activateWindow();
    return w;
}

DisplayWindow::DisplayWindow(const QString &socketPath, const QString &title) : QWidget(nullptr, Qt::Window) {
    setObjectName("displayWindow");
    setAttribute(Qt::WA_DeleteOnClose);
    setAttribute(Qt::WA_QuitOnClose, false);         // QwO quits with its main window, this one or not
    setWindowTitle(QStringLiteral("QwO — ") + title);
    auto *name = new QLabel(title);
    name->setObjectName("displayOverlayTitle");
    auto *hint = new QLabel("Click the screen to use it · the program keeps running when you close this window");
    hint->setObjectName("subtle");
    m_full = new QPushButton("⛶ Full screen");
    m_full->setObjectName("displayWindowFull");
    m_full->setFocusPolicy(Qt::NoFocus);
    m_full->setToolTip("Full screen on the monitor this window is on (Esc goes back)");
    connect(m_full, &QPushButton::clicked, this, [this] { isFullScreen() ? showNormal() : showFullScreen(); });
    auto *bar = new QHBoxLayout;
    bar->addWidget(name);
    bar->addSpacing(12);
    bar->addWidget(hint, 1);
    bar->addWidget(m_full);
    m_view = new DisplayView(socketPath);
    m_view->setLarge(true);
    m_view->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Expanding);
    auto *layout = new QVBoxLayout(this);
    layout->setContentsMargins(12, 10, 12, 12);
    layout->setSpacing(8);
    layout->addLayout(bar);
    layout->addWidget(m_view, 1);
    connect(m_view, &DisplayView::stateChanged, this, [this](const QString &state) {
        if (state == QLatin1String("The screen closed"))
            close();
    });
    // Where you put it last time (another monitor, say); at first, the screen's real size.
    if (!restoreGeometry(QSettings().value("display/window").toByteArray()))
        resize(1280 + 24, 800 + 60);
    m_view->setFocus(Qt::OtherFocusReason);
}

void DisplayWindow::keyPressEvent(QKeyEvent *e) {
    if (e->key() == Qt::Key_Escape && isFullScreen()) {   // (the screen keeps Esc while it has the keyboard)
        showNormal();
        return;
    }
    QWidget::keyPressEvent(e);
}

void DisplayWindow::changeEvent(QEvent *e) {
    if (e->type() == QEvent::WindowStateChange)
        m_full->setText(isFullScreen() ? QStringLiteral("Exit full screen") : QStringLiteral("⛶ Full screen"));
    QWidget::changeEvent(e);
}

void DisplayWindow::closeEvent(QCloseEvent *e) {
    if (!isFullScreen())
        QSettings().setValue("display/window", saveGeometry());
    QWidget::closeEvent(e);
}
