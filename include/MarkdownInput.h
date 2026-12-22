#pragma once
#include <QKeyEvent>
#include <QMimeData>
#include <QPlainTextEdit>
#include <QRegularExpression>
#include <QTextBlock>
#include <QTextCursor>
#include <QTextDocument>

// Markdown while you type a message, as in a notes app (the message is sent as
// Markdown, and models read it so):
//   ⇧⏎ in a list item   the next item: "2. " after "1. ", "- " after "- ",
//                       "- [ ] " after a checkbox; on an empty item it ends the
//                       list instead. Numbers after it are renumbered.
//   Tab / ⇧Tab          on list items (or the selected lines): indent / outdent
//                       them; a numbered item moved in or out is numbered
//                       anew. Elsewhere Tab moves on to the next control.
//   ⌘B / ⌘I             **bold** / *italic* around the selection (or an empty
//                       pair to type into)
//   paste               a list copied from a web page or another app keeps its
//                       numbers and bullets (as Markdown), instead of losing them.
namespace mdinput {

struct Item {
    bool    valid = false;
    QString indent;        // leading spaces
    bool    numbered = false;
    int     number = 0;
    QChar   delim;         // '.' or ')' after a number; '-', '*' or '+' for a bullet
    QString box;           // "[ ] " / "[x] ": a checkbox item
    QString text;          // what follows the marker
    int     markerEnd = 0; // where the text starts in the line
};

inline Item parse(const QString &line) {
    static const QRegularExpression re(QStringLiteral("^( *)(?:(\\d{1,9})([.)])|([-*+]))( +)(\\[[ xX]\\] +)?(.*)$"));
    const QRegularExpressionMatch m = re.match(line);
    Item it;
    if (!m.hasMatch())
        return it;
    it.valid    = true;
    it.indent   = m.captured(1);
    it.numbered = m.capturedLength(2) > 0;
    it.number   = m.captured(2).toInt();
    it.delim    = it.numbered ? m.captured(3).at(0) : m.captured(4).at(0);
    it.box      = m.captured(6);
    it.text     = m.captured(7);
    it.markerEnd = int(m.capturedStart(7));
    return it;
}

inline QString marker(const Item &it, int number) {
    const QString box = it.box.isEmpty() ? QString() : QStringLiteral("[ ] ");
    return it.indent + (it.numbered ? QString::number(number) + it.delim : QString(it.delim)) + ' ' + box;
}

// Renumber the numbered list at `indent` that `block` is in: from its first
// item's number, one up for each item at that indent; deeper lines are its
// items' own and are skipped. It ends at a line that is neither.
inline void renumber(QTextCursor &c, QTextBlock block, const QString &indent) {
    const auto inList = [&indent](const QTextBlock &b) {
        const Item it = parse(b.text());
        if (it.valid && it.indent.size() > indent.size())
            return 1;                          // a deeper item: part of this list
        if (it.valid && it.numbered && it.indent == indent)
            return 2;
        if (!it.valid && b.text().startsWith(indent + ' ') && !b.text().trimmed().isEmpty())
            return 1;                          // an item's continued text
        return 0;
    };
    QTextBlock first = block;
    for (QTextBlock b = block.previous(); b.isValid() && inList(b); b = b.previous())
        if (inList(b) == 2)
            first = b;
    int n = parse(first.text()).number;
    for (QTextBlock b = first; b.isValid() && inList(b); b = b.next()) {
        if (inList(b) != 2)
            continue;
        const Item it = parse(b.text());
        if (it.number != n) {
            const QString old = QString::number(it.number);
            c.setPosition(b.position() + int(it.indent.size()));
            c.setPosition(b.position() + int(it.indent.size() + old.size()), QTextCursor::KeepAnchor);
            c.insertText(QString::number(n));
        }
        ++n;
    }
}

// ⇧⏎. False: not in a list item (a plain new line, as usual).
inline bool newLine(QPlainTextEdit *edit) {
    QTextCursor c = edit->textCursor();
    if (c.hasSelection())
        return false;
    const QTextBlock block = c.block();
    const Item it = parse(block.text());
    if (!it.valid || c.positionInBlock() < it.markerEnd)
        return false;
    c.beginEditBlock();
    if (it.text.trimmed().isEmpty()) {
        // An empty item: end the list (an indented one goes one level out).
        c.setPosition(block.position());
        c.setPosition(block.position() + block.length() - 1, QTextCursor::KeepAnchor);
        c.insertText(QString());
    } else {
        c.insertText(QStringLiteral("\n") + marker(it, it.number + 1));
        if (it.numbered)
            renumber(c, c.block(), it.indent);
        c.setPosition(c.block().position() + int(marker(it, it.number + 1).size()));
    }
    c.endEditBlock();
    edit->setTextCursor(c);
    return true;
}

// Tab / ⇧Tab. False: no list item there (Tab then moves on, as usual).
inline bool indent(QPlainTextEdit *edit, bool out) {
    QTextCursor c = edit->textCursor();
    QTextBlock first = edit->document()->findBlock(c.selectionStart());
    const QTextBlock last = edit->document()->findBlock(c.selectionEnd());
    bool any = false;
    for (QTextBlock b = first; b.isValid(); b = b.next()) {
        any |= parse(b.text()).valid;
        if (b == last)
            break;
    }
    if (!any)
        return false;
    const int fromEnd = c.block().position() + c.block().length() - 1 - c.position();   // kept: where it was in the text
    const int keepBlock = c.blockNumber();
    c.beginEditBlock();
    QList<QPair<int, QString>> touched;    // (block number, its new indent) of the numbered items moved
    for (QTextBlock b = first; b.isValid(); b = b.next()) {
        const Item it = parse(b.text());
        if (it.valid) {
            // In by the width of the item above's marker (so it lines up under its text), out by one level.
            int width = 2;
            for (QTextBlock p = b.previous(); p.isValid(); p = p.previous()) {
                const Item above = parse(p.text());
                if (above.valid && above.indent.size() <= it.indent.size()) {
                    width = above.markerEnd - int(above.indent.size()) - int(above.box.size());
                    break;
                }
            }
            QString newIndent = it.indent;
            if (!out)
                newIndent += QString(width, ' ');
            else
                newIndent.chop(std::min<qsizetype>(newIndent.size(), width));
            if (newIndent != it.indent) {
                c.setPosition(b.position());
                c.setPosition(b.position() + int(it.indent.size()), QTextCursor::KeepAnchor);
                c.insertText(newIndent);
                if (it.numbered) {
                    // First of a new sub-list: 1. Moved out: numbered with the list it joins.
                    const QString old = QString::number(it.number);
                    c.setPosition(b.position() + int(newIndent.size()));
                    c.setPosition(b.position() + int(newIndent.size() + old.size()), QTextCursor::KeepAnchor);
                    c.insertText(QStringLiteral("1"));
                    touched.append({b.blockNumber(), newIndent});
                    touched.append({b.blockNumber(), it.indent});   // and the list it left
                }
            }
        }
        if (b == last)
            break;
    }
    for (const auto &t : std::as_const(touched))
        renumber(c, edit->document()->findBlockByNumber(t.first), t.second);
    c.endEditBlock();
    // The cursor stays on its line, at the same place in the text (not inside the marker).
    const QTextBlock now = edit->document()->findBlockByNumber(keepBlock);
    const Item after = parse(now.text());
    const int end = now.position() + now.length() - 1;
    QTextCursor back(now);
    back.setPosition(std::max(end - fromEnd, now.position() + (after.valid ? after.markerEnd : 0)));
    edit->setTextCursor(back);
    return true;
}

// ⌘B / ⌘I: `mark` around the selection, or a pair to type into.
inline void wrap(QPlainTextEdit *edit, const QString &mark) {
    QTextCursor c = edit->textCursor();
    const QString text = c.selectedText();
    c.beginEditBlock();
    c.insertText(mark + text + mark);
    c.endEditBlock();
    if (text.isEmpty())
        c.setPosition(c.position() - int(mark.size()));
    edit->setTextCursor(c);
}

// Pasted rich text with a list in it: as Markdown, so its numbers and bullets
// stay. Empty: paste it as usual.
inline QString pastedMarkdown(const QMimeData *src) {
    if (!src || !src->hasHtml())
        return {};
    const QString html = src->html();
    static const QRegularExpression list(QStringLiteral("<(ol|ul)\\b"), QRegularExpression::CaseInsensitiveOption);
    if (!list.match(html).hasMatch())
        return {};
    QTextDocument doc;
    doc.setHtml(html);
    QString md = doc.toMarkdown(QTextDocument::MarkdownDialectGitHub).trimmed();
    md.replace(QStringLiteral("\n\n\n"), QStringLiteral("\n\n"));
    // Qt writes "1.  one": one space after a marker, as people type it.
    static const QRegularExpression gap(QStringLiteral("^( *(?:\\d+[.)]|[-*+])) {2,}"),
                                        QRegularExpression::MultilineOption);
    md.replace(gap, QStringLiteral("\\1 "));
    return md;
}

// The keys above, for a message box. True when the key was handled.
inline bool key(QPlainTextEdit *edit, QKeyEvent *e) {
    const Qt::KeyboardModifiers mods = e->modifiers() & ~Qt::KeypadModifier;
    const int k = e->key();
    if ((k == Qt::Key_Return || k == Qt::Key_Enter) && mods == Qt::ShiftModifier)
        return newLine(edit);
    if (k == Qt::Key_Tab && mods == Qt::NoModifier)
        return indent(edit, false);
    if (k == Qt::Key_Backtab || (k == Qt::Key_Tab && mods == Qt::ShiftModifier))
        return indent(edit, true);
    if (mods == Qt::ControlModifier && k == Qt::Key_B) {   // (Qt calls ⌘ Control on macOS)
        wrap(edit, QStringLiteral("**"));
        return true;
    }
    if (mods == Qt::ControlModifier && k == Qt::Key_I) {
        wrap(edit, QStringLiteral("*"));
        return true;
    }
    return false;
}

} // namespace mdinput
