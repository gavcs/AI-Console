#pragma once
#include <QApplication>
#include <QKeyEvent>
#include <QLineEdit>
#include <QObject>
#include <QPlainTextEdit>
#include <QTextCursor>
#include <QTextEdit>

// macOS text shortcuts that Qt's text fields lack, for every field in the app
// (installed on the application in main.cpp):
//   ⌘⌫          delete to the start of the line (Qt: nothing, or a word in a one-line field)
//   ⌘⌦ (fn⌘⌫)   delete to the end of the line
//   ⌥↑ / ⌥↓     to the start / end of the paragraph, and on to the previous /
//               next one when already there (Qt stops); with ⇧ they select
// Everything else (⌥←/→ by word, ⌘←/→ to the line's ends, ⌘↑/↓ to the text's
// ends, ⌥⌫ a word, ⌃A/⌃E/⌃K, ⌘Z/⇧⌘Z) Qt already does as macOS does.
class TextKeys : public QObject {
public:
    using QObject::QObject;

    // What a key press does in `w`, if it is one of the shortcuts above:
    // true when it was handled.
    static bool handle(QWidget *w, const QKeyEvent *e) {
#ifdef Q_OS_MACOS
        const Qt::KeyboardModifiers mods = e->modifiers() & ~Qt::KeypadModifier;
        const bool cmd = mods == Qt::ControlModifier;            // Qt calls ⌘ Control on macOS
        const bool alt = (mods & ~Qt::ShiftModifier) == Qt::AltModifier;
        const bool shift = mods & Qt::ShiftModifier;
        const int key = e->key();
        const bool deleteBack = cmd && key == Qt::Key_Backspace;
        const bool deleteFwd  = cmd && key == Qt::Key_Delete;
        const bool paragraph  = alt && (key == Qt::Key_Up || key == Qt::Key_Down);
        if (!deleteBack && !deleteFwd && !paragraph)
            return false;

        if (auto *le = qobject_cast<QLineEdit *>(w)) {
            if (paragraph || le->isReadOnly())
                return false;
            if (!le->hasSelectedText()) {
                if (deleteBack)
                    le->home(true);
                else
                    le->end(true);
            }
            le->del();
            return true;
        }

        QTextCursor c;
        bool readOnly = true;
        if (auto *pe = qobject_cast<QPlainTextEdit *>(w)) {
            c = pe->textCursor();
            readOnly = pe->isReadOnly();
        } else if (auto *te = qobject_cast<QTextEdit *>(w)) {
            c = te->textCursor();
            readOnly = te->isReadOnly();
        } else {
            return false;
        }
        if (readOnly)
            return false;   // nothing to delete, and no caret to move

        if (paragraph) {
            const QTextCursor::MoveMode mode = shift ? QTextCursor::KeepAnchor : QTextCursor::MoveAnchor;
            if (key == Qt::Key_Up) {
                if (c.atBlockStart())
                    c.movePosition(QTextCursor::PreviousBlock, mode);
                c.movePosition(QTextCursor::StartOfBlock, mode);
            } else {
                if (c.atBlockEnd())
                    c.movePosition(QTextCursor::NextBlock, mode);
                c.movePosition(QTextCursor::EndOfBlock, mode);
            }
        } else {
            if (!c.hasSelection()) {
                const QTextCursor::MoveOperation to = deleteBack ? QTextCursor::StartOfLine : QTextCursor::EndOfLine;
                c.movePosition(to, QTextCursor::KeepAnchor);
                if (!c.hasSelection())   // already at that end: join with the line before / after, as macOS does
                    c.movePosition(deleteBack ? QTextCursor::PreviousCharacter : QTextCursor::NextCharacter,
                                   QTextCursor::KeepAnchor);
            }
            c.removeSelectedText();
        }
        if (auto *pe = qobject_cast<QPlainTextEdit *>(w))
            pe->setTextCursor(c);
        else if (auto *te = qobject_cast<QTextEdit *>(w))
            te->setTextCursor(c);
        return true;
#else
        Q_UNUSED(w);
        Q_UNUSED(e);
        return false;
#endif
    }

protected:
    bool eventFilter(QObject *obj, QEvent *event) override {
        if (event->type() != QEvent::KeyPress || !obj->isWidgetType())
            return false;
        // Text edits get key events on themselves (their viewport is not focused).
        auto *w = static_cast<QWidget *>(obj);
        if (w != QApplication::focusWidget())
            return false;
        return handle(w, static_cast<QKeyEvent *>(event));
    }
};
