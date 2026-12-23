#pragma once
#include <QKeyEvent>
#include <QMimeData>
#include <QPlainTextEdit>
#include <functional>
#include "MarkdownInput.h"

// The message box: grows from one line to eight as text is typed, Enter sends,
// Shift+Enter starts a new line.
class ChatInput : public QPlainTextEdit {
public:
    std::function<void()> onSubmit;

    ChatInput() {
        setObjectName("chatInput");
        setTabChangesFocus(true);
        setVerticalScrollBarPolicy(Qt::ScrollBarAsNeeded);
        connect(this, &QPlainTextEdit::textChanged, this, [this] { fit(); });
        fit();
    }

protected:
    // Tab is taken before keyPressEvent (it moves to the next control): a list item's comes here first.
    bool event(QEvent *e) override {
        if (e->type() == QEvent::KeyPress) {
            auto *k = static_cast<QKeyEvent *>(e);
            if ((k->key() == Qt::Key_Tab || k->key() == Qt::Key_Backtab) && mdinput::key(this, k)) {
                k->accept();
                return true;
            }
        }
        return QPlainTextEdit::event(e);
    }

    void keyPressEvent(QKeyEvent *e) override {
        const bool enter = e->key() == Qt::Key_Return || e->key() == Qt::Key_Enter;
        if (enter && !(e->modifiers() & Qt::ShiftModifier)) {
            if (onSubmit)
                onSubmit();
            return;
        }
        if (mdinput::key(this, e))                // lists, ⌘B / ⌘I (see MarkdownInput.h)
            return;
        QPlainTextEdit::keyPressEvent(e);
    }

    void insertFromMimeData(const QMimeData *source) override {
        const QString md = mdinput::pastedMarkdown(source);
        if (md.isEmpty())
            QPlainTextEdit::insertFromMimeData(source);
        else
            insertPlainText(md);
    }

    void resizeEvent(QResizeEvent *e) override {
        QPlainTextEdit::resizeEvent(e);
        fit();                                    // a narrower box wraps into more lines
    }

private:
    void fit() {
        // For a plain-text document the layout's height is its number of lines.
        const int lines = qBound(1, int(document()->size().height()), 8);
        const int h = lines * fontMetrics().lineSpacing() + 2 * int(document()->documentMargin()) + 22;
        if (h != minimumHeight() || h != maximumHeight())
            setFixedHeight(h);
    }
};
