#pragma once
#include <QPoint>
#include <QStringList>
#include <QTextBrowser>
#include <QTimer>

class QScrollArea;

// A piece of text in the chat transcript: as tall as its content (the page
// scrolls, not the block), selectable, and able to show Markdown.
//
// Markdown is drawn by Qt's importer and then touched up (decorate()):
//  - each code block becomes a card: its language and a "Copy" link on top,
//    the code below in a monospaced font, unwrapped (a wide block scrolls
//    sideways);
//  - `inline code` gets a tinted background;
//  - headings are kept close to the text size, and tables get light borders.
// Copying a selection gives plain text, without the cards' headers; the
// context menu adds "Copy Code" (inside a card) and "Copy as Markdown".
//
// Dragging a selection past the top or bottom of the transcript scrolls it.
class ChatMessageView : public QTextBrowser {
public:
    explicit ChatMessageView(QWidget *parent = nullptr);

    void showMarkdown(const QString &markdown);
    void showPlain(const QString &text);
    void dim();   // secondary text: reasoning, tool activity

    // The code blocks of the Markdown shown, in order: what their Copy links copy.
    const QStringList &codeBlocks() const { return m_codes; }
    // The selection as plain text, as Copy puts it on the clipboard.
    QString selectedPlainText() const;
    // Copy a code block to the clipboard, as its Copy link does.
    void copyCode(int index);

protected:
    void resizeEvent(QResizeEvent *e) override;
    void wheelEvent(QWheelEvent *e) override;
    void mousePressEvent(QMouseEvent *e) override;
    void mouseMoveEvent(QMouseEvent *e) override;
    void mouseReleaseEvent(QMouseEvent *e) override;
    void contextMenuEvent(QContextMenuEvent *e) override;
    void changeEvent(QEvent *e) override;
    void paintEvent(QPaintEvent *e) override;
    QMimeData *createMimeDataFromSelection() const override;

private:
    void render();
    void decorate();
    void fitHeight();
    void openLink(const QUrl &url);
    void dragScroll();
    int codeIndexAt(const QPoint &viewportPos) const;
    QScrollArea *transcript() const;

    QString     m_markdown;
    bool        m_isMarkdown = false;
    bool        m_rendering  = false;
    QStringList m_codes;
    QTimer      m_dragTimer;     // scrolls the transcript while a selection is dragged past its edge
    bool        m_selecting = false;
    QPoint      m_dragGlobal;    // where the mouse is, in screen coordinates
};
