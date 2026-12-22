// format_driver — checks how chat messages are drawn and copied
// (src/MessageView.cpp) and the macOS text shortcuts (include/TextKeys.h).
// Runs headless:  QT_QPA_PLATFORM=offscreen format_driver [--shot out.png]
// Prints PASS/FAIL lines; exit code 0 if all passed.

#include "temp_data.h"
#include "MessageView.h"
#include "Style.h"
#include "TextKeys.h"

#include <QApplication>
#include <QClipboard>
#include <QElapsedTimer>
#include <QKeyEvent>
#include <QMouseEvent>
#include <QPlainTextEdit>
#include <QScrollArea>
#include <QScrollBar>
#include <QTextBlock>
#include <QTextTable>
#include <QVBoxLayout>
#include <cstdio>

static int failures = 0;
static void check(bool ok, const char *what) {
    printf("  %s: %s\n", ok ? "PASS" : "FAIL", what);
    if (!ok)
        ++failures;
}

static void pump(int ms) {
    QElapsedTimer t;
    t.start();
    while (t.elapsed() < ms)
        QCoreApplication::processEvents(QEventLoop::AllEvents, 10);
}

static const char *kReply = R"(## Fixing the build

The failure comes from `getfqdn()` in the server. Here's the fix:

```python
class QuickServer(ThreadingHTTPServer):
    def server_bind(self):
        pass
```

Then:

1. Build it:
   ```bash
   make -j8
   ```
2. Run the tests.

> Quoted text.

| Step | Time |
|------|------|
| before | 35 s |

```
plain
```
)";

// The text of the first block whose text is `text`, or an invalid block.
static QTextBlock blockWith(QTextDocument *doc, const QString &text) {
    for (QTextBlock b = doc->begin(); b.isValid(); b = b.next())
        if (b.text() == text)
            return b;
    return {};
}

int main(int argc, char **argv) {
    useTempData();                        // never the user's own data (temp_data.h)
    QApplication app(argc, argv);
    style::apply(app);
    QString shot;
    for (int i = 1; i + 1 < argc; ++i)
        if (QString::fromLocal8Bit(argv[i]) == "--shot")
            shot = QString::fromLocal8Bit(argv[i + 1]);

    QScrollArea area;
    area.setObjectName("transcript");
    area.setWidgetResizable(true);
    auto *column = new QWidget;
    auto *layout = new QVBoxLayout(column);
    auto *view = new ChatMessageView;
    auto *tall = new ChatMessageView;     // for dragging a selection past the bottom
    layout->addWidget(view);
    layout->addWidget(tall);
    layout->addStretch(1);
    area.setWidget(column);
    area.resize(600, 500);
    area.show();
    view->showMarkdown(QString::fromUtf8(kReply));
    QStringList paragraphs;
    for (int i = 0; i < 80; ++i)
        paragraphs << QStringLiteral("Paragraph %1.").arg(i);
    tall->showMarkdown(paragraphs.join("\n\n"));
    pump(100);
    QTextDocument *doc = view->document();

    printf("== code blocks ==\n");
    check(view->codeBlocks() == QStringList({"class QuickServer(ThreadingHTTPServer):\n    def server_bind(self):\n        pass",
                                             "make -j8", "plain"}),
          "three code blocks, one inside a list item, each whole");
    int cards = 0;
    for (QTextFrame *f : doc->rootFrame()->childFrames())
        if (auto *t = qobject_cast<QTextTable *>(f); t && t->rows() == 2 && t->cellAt(0, 1).firstCursorPosition().block().text() == "Copy")
            ++cards;
    check(cards == 3 && blockWith(doc, "python").isValid() && blockWith(doc, "bash").isValid() && blockWith(doc, "code").isValid(),
          "each is a card headed by its language (or \"code\") and Copy");
    const QTextBlock code = blockWith(doc, "        pass");
    check(code.isValid() && QFontInfo(code.begin().fragment().charFormat().font()).fixedPitch(), "code is in a monospaced font");
    QApplication::clipboard()->clear();
    emit view->anchorClicked(QUrl("aiconsole-copy:1"));
    check(QApplication::clipboard()->text() == "make -j8", "Copy puts that block's code on the clipboard");

    printf("== other Markdown ==\n");
    bool tinted = false;
    for (QTextBlock b = doc->begin(); b.isValid(); b = b.next())
        for (auto it = b.begin(); !it.atEnd(); ++it)
            if (it.fragment().text() == "getfqdn()")
                tinted = it.fragment().charFormat().background().style() != Qt::NoBrush;
    check(tinted, "inline code has a background");
    const QTextBlock heading = blockWith(doc, "Fixing the build");
    const qreal base = QFontInfo(view->font()).pointSizeF();
    const qreal headingSize = heading.isValid() ? QFontInfo(heading.begin().fragment().charFormat().font()).pointSizeF() : 0;
    check(headingSize > base && headingSize < base * 1.5, "a heading is a little larger than the text, not huge");
    const QTextBlock step = blockWith(doc, "Step");
    check(step.isValid() && step.previous().text() != "" && step.begin().fragment().charFormat().fontWeight() > QFont::Normal,
          "a table after a quote: its first header cell is not pushed down, and is bold");

    printf("== copying ==\n");
    view->selectAll();
    const QString copied = view->selectedPlainText();
    check(!copied.contains("python\n") && !copied.contains("Copy"), "a copied selection leaves out the cards' headers");
    check(copied.contains("Here's the fix:\n\nclass QuickServer") && copied.contains("1. Build it:\n\nmake -j8\n\n2. Run the tests."),
          "paragraphs, code and list items keep their line breaks");
    check(copied.contains("Step\tTime\nbefore\t35 s"), "a table is copied row by row");
    QApplication::clipboard()->clear();
    view->copy();
    check(QApplication::clipboard()->text() == copied, "Copy (⌘C) copies that text");

    printf("== dragging a selection ==\n");
    QScrollBar *bar = area.verticalScrollBar();
    bar->setValue(0);
    pump(50);
    QWidget *vp = tall->viewport();
    const QPoint start(20, 5);
    QMouseEvent press(QEvent::MouseButtonPress, QPointF(start), QPointF(vp->mapToGlobal(start)), Qt::LeftButton,
                      Qt::LeftButton, Qt::NoModifier);
    QApplication::sendEvent(vp, &press);
    const QPoint below = area.viewport()->mapToGlobal(QPoint(40, area.viewport()->height() + 60));
    QMouseEvent move(QEvent::MouseMove, QPointF(vp->mapFromGlobal(below)), QPointF(below), Qt::NoButton, Qt::LeftButton,
                     Qt::NoModifier);
    QApplication::sendEvent(vp, &move);
    pump(400);
    const int scrolled = bar->value();
    QMouseEvent release(QEvent::MouseButtonRelease, QPointF(vp->mapFromGlobal(below)), QPointF(below), Qt::LeftButton,
                        Qt::NoButton, Qt::NoModifier);
    QApplication::sendEvent(vp, &release);
    pump(100);
    check(scrolled > 0, "holding the mouse below the transcript scrolls it");
    check(tall->textCursor().selectedText().contains("Paragraph 12"), "and the selection follows");
    check(bar->value() == scrolled, "scrolling stops when the button is released");

    printf("== macOS text shortcuts ==\n");
#ifdef Q_OS_MACOS
    QPlainTextEdit edit;
    edit.setPlainText("first line\nsecond line");
    edit.moveCursor(QTextCursor::End);
    auto press_ = [&edit](int key, Qt::KeyboardModifiers mods) {
        QKeyEvent e(QEvent::KeyPress, key, mods);
        return TextKeys::handle(&edit, &e);
    };
    check(press_(Qt::Key_Backspace, Qt::ControlModifier) && edit.toPlainText() == "first line\n",
          "⌘⌫ deletes to the start of the line");
    check(press_(Qt::Key_Backspace, Qt::ControlModifier) && edit.toPlainText() == "first line",
          "⌘⌫ at the start of a line joins it to the one before");
    edit.setPlainText("one two three");
    QTextCursor c = edit.textCursor();
    c.setPosition(4);
    edit.setTextCursor(c);
    check(press_(Qt::Key_Delete, Qt::ControlModifier) && edit.toPlainText() == "one ", "⌘⌦ deletes to the end of the line");
    edit.setPlainText("para one\npara two");
    c = edit.textCursor();
    c.setPosition(9);   // start of "para two"
    edit.setTextCursor(c);
    check(press_(Qt::Key_Up, Qt::AltModifier) && edit.textCursor().position() == 0,
          "⌥↑ at the start of a paragraph goes to the one before");
    check(press_(Qt::Key_Down, Qt::AltModifier | Qt::ShiftModifier) && edit.textCursor().selectedText() == "para one",
          "⇧⌥↓ selects to the end of the paragraph");
    check(!press_(Qt::Key_Left, Qt::AltModifier), "other keys are left to Qt");
    QLineEdit line("some text");
    QKeyEvent cmdBack(QEvent::KeyPress, Qt::Key_Backspace, Qt::ControlModifier);
    check(TextKeys::handle(&line, &cmdBack) && line.text().isEmpty(), "⌘⌫ in a one-line field clears to its start");
#else
    printf("  (not macOS: skipped)\n");
#endif

    if (!shot.isEmpty()) {
        bar->setValue(0);
        pump(50);
        area.grab().save(shot);
    }
    printf("format checks: %s\n", failures ? "FAILED" : "all passed");
    return failures ? 1 : 0;
}
