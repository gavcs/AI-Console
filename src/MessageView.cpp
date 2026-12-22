#include "MessageView.h"

#include <QAbstractTextDocumentLayout>
#include <QApplication>
#include <QClipboard>
#include <QContextMenuEvent>
#include <QDesktopServices>
#include <QFontDatabase>
#include <QFontInfo>
#include <QMenu>
#include <QMimeData>
#include <QMouseEvent>
#include <QPainter>
#include <QScrollArea>
#include <QScrollBar>
#include <QTextBlock>
#include <QTextDocument>
#include <QTextDocumentFragment>
#include <QTextList>
#include <QTextTable>
#include <QToolTip>
#include <QWheelEvent>
#include <algorithm>
#include <cmath>

#include "Style.h"

namespace {
// Marks put on the document's formats by decorate().
const int kCodeIndex  = QTextFormat::UserProperty + 1;   // table format: the card of code block N
const int kCardHeader = QTextFormat::UserProperty + 2;   // block format: a card's header (not copied)
const int kSpacer     = QTextFormat::UserProperty + 3;   // block format: the gap around a card (not copied)

const int kQuoteIndent = 14;   // per level of quoting; the bar is in it

const QString kCopyScheme = QStringLiteral("aiconsole-copy");

QString cleanText(QString s) {
    s.replace(QChar::LineSeparator, QLatin1Char('\n'));
    s.replace(QChar::Nbsp, QLatin1Char(' '));
    return s;
}

bool isCodeBlock(const QTextBlock &b) {
    return b.blockFormat().hasProperty(QTextFormat::BlockCodeLanguage);
}

// The monospaced font for code: the system's, by name, so that it is one on
// every Mac (and in tests, where the system font may not be).
QFont monoFont(qreal pointSize) {
    QFont f;
    f.setFamilies({QStringLiteral("SF Mono"), QStringLiteral("Menlo"), QStringLiteral("Monaco"),
                   QStringLiteral("Courier New"), QFontDatabase::systemFont(QFontDatabase::FixedFont).family()});
    f.setStyleHint(QFont::TypeWriter);
    f.setFixedPitch(true);
    f.setPointSizeF(pointSize);
    return f;
}

// Text that Qt's Markdown importer set in its code font (`inline code`).
bool isMono(const QTextCharFormat &f) {
    static const QString importerMono = QFontDatabase::systemFont(QFontDatabase::FixedFont).family();
    return f.fontFixedPitch() || f.fontFamilies().toStringList().contains(importerMono) ||
           QFontInfo(f.font()).fixedPitch();
}

// Point size of the widget's font: the base for headings and code.
qreal basePointSize(const QWidget *w) {
    const qreal pt = QFontInfo(w->font()).pointSizeF();
    return pt > 0 ? pt : 13.0;
}

struct Run {
    int pos, len;
    QTextCharFormat fmt;
};

QList<Run> runsOf(const QTextBlock &b) {
    QList<Run> runs;
    for (auto it = b.begin(); !it.atEnd(); ++it) {
        const QTextFragment f = it.fragment();
        if (f.isValid())
            runs.append({f.position(), f.length(), f.charFormat()});
    }
    return runs;
}

void setFormat(QTextDocument *doc, const Run &r) {
    QTextCursor c(doc);
    c.setPosition(r.pos);
    c.setPosition(r.pos + r.len, QTextCursor::KeepAnchor);
    c.setCharFormat(r.fmt);
}
} // namespace

ChatMessageView::ChatMessageView(QWidget *parent) : QTextBrowser(parent) {
    setFrameShape(QFrame::NoFrame);
    setVerticalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    setHorizontalScrollBarPolicy(Qt::ScrollBarAsNeeded);   // wide code blocks / tables
    setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    setOpenLinks(false);                                    // links are handled in openLink()
    setWordWrapMode(QTextOption::WrapAtWordBoundaryOrAnywhere);
    viewport()->setAutoFillBackground(false);              // sit on the page's background
    document()->setDocumentMargin(2);
    document()->setIndentWidth(24);                         // lists: Qt's 40 px per level is a lot
    connect(this, &QTextBrowser::anchorClicked, this, &ChatMessageView::openLink);
    connect(document()->documentLayout(), &QAbstractTextDocumentLayout::documentSizeChanged, this,
            [this] { fitHeight(); });
    m_dragTimer.setInterval(30);
    connect(&m_dragTimer, &QTimer::timeout, this, &ChatMessageView::dragScroll);
}

void ChatMessageView::showMarkdown(const QString &markdown) {
    m_markdown = markdown;
    m_isMarkdown = true;
    render();
}

void ChatMessageView::showPlain(const QString &text) {
    m_markdown.clear();
    m_isMarkdown = false;
    m_codes.clear();
    setPlainText(text);
    fitHeight();
}

void ChatMessageView::dim() {
    QPalette p = palette();
    p.setColor(QPalette::Text, p.color(QPalette::PlaceholderText));
    setPalette(p);
}

void ChatMessageView::render() {
    m_rendering = true;
    // NoHTML: text such as <stdio.h> or <tool_call> is shown, not swallowed as a tag.
    document()->setMarkdown(m_markdown, QTextDocument::MarkdownFeatures(QTextDocument::MarkdownDialectGitHub |
                                                                       QTextDocument::MarkdownNoHTML));
    decorate();
    m_rendering = false;
    fitHeight();
}

void ChatMessageView::decorate() {
    QTextDocument *doc = document();
    const style::Colors c = style::colors();
    const qreal base = basePointSize(this);
    const QFont mono = monoFont(base * 0.92);

    // Headings: Qt makes them very large; keep them a step or two above the text.
    for (QTextBlock b = doc->begin(); b.isValid(); b = b.next()) {
        const int level = b.blockFormat().headingLevel();
        if (level <= 0)
            continue;
        static const qreal scale[] = {1.0, 1.36, 1.22, 1.1, 1.0, 1.0, 1.0};
        for (Run r : runsOf(b)) {
            r.fmt.clearProperty(QTextFormat::FontSizeAdjustment);
            r.fmt.setFontPointSize(base * scale[qMin(level, 6)]);
            r.fmt.setFontWeight(QFont::DemiBold);
            setFormat(doc, r);
        }
        QTextBlockFormat bf = b.blockFormat();
        // Room above, so that a heading starts a section rather than ending the text before it.
        bf.setTopMargin(level <= 2 ? 18 : 14);
        bf.setBottomMargin(5);
        QTextCursor(b).setBlockFormat(bf);
    }

    // A short paragraph that is all bold is a heading in all but name (models
    // often write them so): give it a heading's room above.
    for (QTextBlock b = doc->begin(); b.isValid(); b = b.next()) {
        const QString text = b.text().trimmed();
        if (text.isEmpty() || text.size() > 100 || b.blockFormat().headingLevel() > 0 || b.textList() ||
            isCodeBlock(b) || QTextCursor(b).currentTable() || b.blockNumber() == 0)
            continue;
        const QList<Run> runs = runsOf(b);
        const bool allBold = std::all_of(runs.cbegin(), runs.cend(), [](const Run &r) {
            return r.fmt.fontWeight() >= QFont::DemiBold;
        });
        if (!allBold)
            continue;
        QTextBlockFormat bf = b.blockFormat();
        bf.setTopMargin(14);
        bf.setBottomMargin(4);
        QTextCursor(b).setBlockFormat(bf);
    }

    // Inline code: a tinted background, and a size that sits with the text.
    for (QTextBlock b = doc->begin(); b.isValid(); b = b.next()) {
        if (isCodeBlock(b))
            continue;
        for (Run r : runsOf(b)) {
            if (!isMono(r.fmt))
                continue;
            r.fmt.setFont(mono);
            r.fmt.setBackground(QColor(c.hover));
            setFormat(doc, r);
        }
    }

    // Tables from the Markdown: a light frame with lines between the rows (none
    // between the columns), a tinted, bold header row, and room in the cells.
    const QBrush rule(QColor(c.border));
    for (QTextFrame *f : doc->rootFrame()->childFrames()) {
        auto *t = qobject_cast<QTextTable *>(f);
        if (!t)
            continue;
        QTextTableFormat tf = t->format();
        tf.setBorder(0);                      // the cells draw the lines
        tf.setBorderCollapse(true);
        tf.setCellSpacing(0);
        tf.setCellPadding(0);
        tf.setTopMargin(4);
        tf.setBottomMargin(4);
        t->setFormat(tf);
        for (int row = 0; row < t->rows(); ++row) {
            for (int col = 0; col < t->columns(); ++col) {
                QTextTableCell cell = t->cellAt(row, col);
                if (row == 0) {
                    // After a quote, Qt starts the first cell with an empty line: drop it.
                    const QTextBlock first = doc->findBlock(cell.firstPosition());
                    if (first.text().isEmpty() && first.next().isValid() &&
                        first.next().position() <= cell.lastPosition())
                        QTextCursor(first).deleteChar();
                    // The header row is bold (Qt loses that for the first cell in the case above).
                    for (QTextBlock b = doc->findBlock(cell.firstPosition());
                         b.isValid() && b.position() <= cell.lastPosition(); b = b.next())
                        for (Run r : runsOf(b)) {
                            r.fmt.setFontWeight(QFont::DemiBold);
                            setFormat(doc, r);
                        }
                }
                QTextTableCellFormat cf = cell.format().toTableCellFormat();
                cf.setTopPadding(5);
                cf.setBottomPadding(5);
                cf.setLeftPadding(10);
                cf.setRightPadding(10);
                cf.setVerticalAlignment(QTextCharFormat::AlignMiddle);
                cf.setBorderBrush(rule);
                cf.setBorderStyle(QTextFrameFormat::BorderStyle_Solid);
                cf.setTopBorder(row == 0 ? 1 : 0);
                cf.setBottomBorder(1);
                cf.setLeftBorder(col == 0 ? 1 : 0);
                cf.setRightBorder(col == t->columns() - 1 ? 1 : 0);
                if (row == 0)
                    cf.setBackground(QColor(c.window));
                else
                    cf.clearBackground();
                cell.setFormat(cf);
            }
        }
    }

    // Code blocks: runs of consecutive code lines, each turned into a card.
    struct Group {
        int first, last;      // block numbers
    };
    QList<Group> groups;
    for (QTextBlock b = doc->begin(); b.isValid(); b = b.next()) {
        if (!isCodeBlock(b))
            continue;
        if (!groups.isEmpty() && groups.last().last == b.blockNumber() - 1)
            groups.last().last = b.blockNumber();
        else
            groups.append({b.blockNumber(), b.blockNumber()});
    }
    m_codes.clear();
    m_codes.resize(groups.size());

    QTextCharFormat spacerChars;
    spacerChars.setFontPointSize(3);
    QTextBlockFormat spacer;
    spacer.setProperty(kSpacer, true);

    // Last to first, so that the block numbers of the groups not done yet stay valid.
    for (int i = int(groups.size()) - 1; i >= 0; --i) {
        const QTextBlock first = doc->findBlockByNumber(groups[i].first);
        const QTextBlock last  = doc->findBlockByNumber(groups[i].last);
        const QTextBlockFormat firstFormat = first.blockFormat();
        const QString lang = firstFormat.stringProperty(QTextFormat::BlockCodeLanguage);
        QStringList lines;
        for (QTextBlock b = first; b.isValid() && b.blockNumber() <= groups[i].last; b = b.next())
            lines << cleanText(b.text());
        m_codes[i] = lines.join(QLatin1Char('\n'));
        // A code block inside a list item or a quote keeps its indent.
        const QTextList *list = first.textList();
        const qreal indent = (list ? list->format().indent() : firstFormat.indent()) * doc->indentWidth() +
                             firstFormat.leftMargin();

        QTextCursor cur(doc);
        cur.setPosition(first.position());
        cur.setPosition(last.position() + last.length() - 1, QTextCursor::KeepAnchor);
        cur.removeSelectedText();
        cur.setBlockFormat(spacer);
        cur.setBlockCharFormat(spacerChars);

        QTextTableFormat tf;
        tf.setProperty(kCodeIndex, i);
        tf.setBorder(0);                 // paintEvent() draws the card: a rounded box, no lines inside
        tf.setBorderCollapse(true);
        tf.setCellSpacing(0);
        tf.setCellPadding(0);
        tf.setLeftMargin(indent);
        tf.setTopMargin(4);
        tf.setBottomMargin(4);
        tf.setWidth(QTextLength(QTextLength::PercentageLength, 100));
        QTextTable *table = cur.insertTable(2, 2, tf);
        table->mergeCells(1, 0, 1, 2);

        // Header: the language on the left, Copy on the right.
        QTextTableCellFormat headerCell;
        headerCell.setTopPadding(6);
        headerCell.setBottomPadding(1);
        headerCell.setLeftPadding(12);
        headerCell.setRightPadding(12);
        table->cellAt(0, 0).setFormat(headerCell);
        table->cellAt(0, 1).setFormat(headerCell);
        QTextCharFormat label;
        label.setFontPointSize(base * 0.82);
        label.setForeground(QColor(c.subtle));
        QTextBlockFormat headerLeft;
        headerLeft.setProperty(kCardHeader, true);
        headerLeft.setNonBreakableLines(true);
        QTextCursor h = table->cellAt(0, 0).firstCursorPosition();
        h.setBlockFormat(headerLeft);
        h.insertText(lang.isEmpty() ? QStringLiteral("code") : lang, label);
        QTextBlockFormat headerRight = headerLeft;
        headerRight.setAlignment(Qt::AlignRight);
        h = table->cellAt(0, 1).firstCursorPosition();
        h.setBlockFormat(headerRight);
        QTextCharFormat link = label;
        link.setAnchor(true);
        link.setAnchorHref(kCopyScheme + QLatin1Char(':') + QString::number(i));
        link.setForeground(QColor(c.accent));
        link.setToolTip(QStringLiteral("Copy this code"));
        h.insertText(QStringLiteral("Copy"), link);

        // The code itself.
        QTextTableCellFormat bodyCell;
        bodyCell.setTopPadding(4);
        bodyCell.setBottomPadding(10);
        bodyCell.setLeftPadding(12);
        bodyCell.setRightPadding(12);
        QTextTableCell body = table->cellAt(1, 0);
        body.setFormat(bodyCell);
        // Long lines wrap (anywhere), so that the card and its Copy link stay in view.
        QTextBlockFormat codeLine;
        codeLine.setProperty(QTextFormat::BlockCodeLanguage, lang);
        QTextCharFormat code;
        code.setFont(mono);
        QTextCursor b = body.firstCursorPosition();
        b.setBlockFormat(codeLine);
        for (int n = 0; n < lines.size(); ++n) {
            if (n)
                b.insertBlock(codeLine, code);
            b.insertText(lines[n], code);
        }

        // The block after the card (where the code was) is a small gap too.
        const QTextBlock next = doc->findBlock(table->lastPosition() + 1);
        if (next.isValid() && next.text().isEmpty() && !next.blockFormat().hasProperty(kCardHeader)) {
            QTextCursor after(next);
            after.setBlockFormat(spacer);
            after.setBlockCharFormat(spacerChars);
        }
    }

    // Block quotes: Qt only indents them. Their text is dimmed here, and
    // paintEvent() draws a bar to their left.
    for (QTextBlock b = doc->begin(); b.isValid(); b = b.next()) {
        const int level = b.blockFormat().intProperty(QTextFormat::BlockQuoteLevel);
        if (level <= 0)
            continue;
        QTextBlockFormat bf = b.blockFormat();
        bf.setLeftMargin(kQuoteIndent * level);
        bf.setRightMargin(0);
        QTextCursor(b).setBlockFormat(bf);
        for (Run r : runsOf(b)) {
            r.fmt.setForeground(QColor(c.subtle));
            setFormat(doc, r);
        }
    }
}

void ChatMessageView::paintEvent(QPaintEvent *e) {
    const QPointF offset(-horizontalScrollBar()->value(), -verticalScrollBar()->value());
    if (m_isMarkdown) {
        // Code cards, under their text: a rounded box in the code colour, with a hairline edge.
        QPainter p(viewport());
        p.setRenderHint(QPainter::Antialiasing);
        const style::Colors &c = style::colors();
        for (QTextFrame *f : document()->rootFrame()->childFrames()) {
            auto *table = qobject_cast<QTextTable *>(f);
            if (!table || !table->format().hasProperty(kCodeIndex))
                continue;
            // Around where its text is drawn: the language label, the end of Copy, the last code line.
            const QRect head = cursorRect(table->cellAt(0, 0).firstCursorPosition());
            const QRect copy = cursorRect(table->cellAt(0, 1).lastCursorPosition());
            const QRect last = cursorRect(table->cellAt(1, 0).lastCursorPosition());
            const QRectF r(QPointF(head.left() - 10.5, head.top() - 5.5),
                           QPointF(std::max(copy.right(), last.right()) + 10.5, last.bottom() + 8.5));
            p.setPen(QPen(QColor(c.border), 1));
            p.setBrush(QColor(c.log));
            p.drawRoundedRect(r, 8, 8);
        }
    }
    QTextBrowser::paintEvent(e);
    if (!m_isMarkdown)
        return;
    // The bar to the left of each quoted block (consecutive ones join up).
    QPainter p(viewport());
    const QColor bar(style::colors().border);
    QAbstractTextDocumentLayout *layout = document()->documentLayout();
    for (QTextBlock b = document()->begin(); b.isValid(); b = b.next()) {
        const QTextBlockFormat bf = b.blockFormat();
        const int level = bf.intProperty(QTextFormat::BlockQuoteLevel);
        if (level <= 0)
            continue;
        const QRectF r = layout->blockBoundingRect(b).translated(offset);
        for (int l = 0; l < level; ++l)
            p.fillRect(QRectF(r.left() + kQuoteIndent * l + 1, r.top(), 3, r.height()), bar);
    }
}

void ChatMessageView::fitHeight() {
    if (m_rendering)
        return;
    int h = int(std::ceil(document()->size().height())) + 2 * frameWidth();
    if (horizontalScrollBar()->maximum() > 0)
        h += horizontalScrollBar()->sizeHint().height();
    // Compare with the height we asked for, not height(): the layout may
    // not have applied the previous request yet.
    if (h != minimumHeight() || h != maximumHeight())
        setFixedHeight(h);
}

void ChatMessageView::resizeEvent(QResizeEvent *e) {
    QTextBrowser::resizeEvent(e);
    fitHeight();
}

// Vertical scrolling belongs to the page; only sideways scrolling of an
// over-wide block is handled here.
void ChatMessageView::wheelEvent(QWheelEvent *e) {
    const QPoint d = e->angleDelta();
    if (std::abs(d.x()) > std::abs(d.y()) && horizontalScrollBar()->maximum() > 0)
        QTextBrowser::wheelEvent(e);
    else
        e->ignore();
}

void ChatMessageView::changeEvent(QEvent *e) {
    QTextBrowser::changeEvent(e);
    // The cards and inline code are coloured from the theme: draw them again
    // when it changes.
    if ((e->type() == QEvent::StyleChange || e->type() == QEvent::PaletteChange) && m_isMarkdown && !m_rendering)
        render();
}

// ---- links and copying --------------------------------------------------------

void ChatMessageView::openLink(const QUrl &url) {
    if (url.scheme() == kCopyScheme) {
        copyCode(url.path().toInt());
        return;
    }
    QDesktopServices::openUrl(url);
}

void ChatMessageView::copyCode(int index) {
    if (index < 0 || index >= m_codes.size())
        return;
    QApplication::clipboard()->setText(m_codes.at(index));
    QToolTip::showText(QCursor::pos(), QStringLiteral("Copied"), this);
}

QString ChatMessageView::selectedPlainText() const {
    const QTextCursor sel = textCursor();
    if (!sel.hasSelection())
        return {};
    const int start = sel.selectionStart(), end = sel.selectionEnd();
    // Each block becomes a piece; pieces of one code block, one list or one
    // table row go on consecutive lines (a row's cells separated by tabs),
    // anything else gets a blank line between, as paragraphs do in Markdown.
    enum Kind { Paragraph, CodeLine, ListItem, Cell };
    struct Piece {
        QString text;
        Kind kind;
        const void *group;
        int row;
    };
    QList<Piece> pieces;
    for (QTextBlock b = document()->findBlock(start); b.isValid() && b.position() <= end; b = b.next()) {
        const QTextBlockFormat bf = b.blockFormat();
        if (bf.hasProperty(kCardHeader) || bf.hasProperty(kSpacer))
            continue;
        const int from = qMax(start, b.position()) - b.position();
        const int to = qMin(end, b.position() + b.length() - 1) - b.position();
        QString text = b.text().mid(from, qMax(0, to - from));
        Piece piece{text, Paragraph, nullptr, 0};
        QTextTable *table = QTextCursor(b).currentTable();
        if (table && table->format().hasProperty(kCodeIndex)) {
            piece.kind = CodeLine;
            piece.group = table;
        } else if (QTextList *list = b.textList()) {
            piece.kind = ListItem;
            if (from == 0) {   // a list item starts as it would in Markdown, so a copied list stays one
                const QString indent(2 * qMax(0, list->format().indent() - 1), QLatin1Char(' '));
                const QTextListFormat::Style st = list->format().style();
                const bool numbered = st == QTextListFormat::ListDecimal || st == QTextListFormat::ListLowerAlpha ||
                                      st == QTextListFormat::ListUpperAlpha || st == QTextListFormat::ListLowerRoman ||
                                      st == QTextListFormat::ListUpperRoman;
                piece.text = indent + (numbered ? list->itemText(b) : QStringLiteral("-")) + QLatin1Char(' ') + text;
            }
        } else if (table) {
            piece.kind = Cell;
            piece.group = table;
            piece.row = table->cellAt(b.position()).row();
        }
        if (piece.kind == Paragraph && piece.text.isEmpty())
            continue;
        pieces.append(piece);
    }
    QString out;
    for (int i = 0; i < pieces.size(); ++i) {
        if (i) {
            const Piece &a = pieces[i - 1], &p = pieces[i];
            if (a.kind == Cell && p.kind == Cell && a.group == p.group)
                out += a.row == p.row ? QStringLiteral("\t") : QStringLiteral("\n");
            else if ((a.kind == CodeLine && p.kind == CodeLine && a.group == p.group) ||
                     (a.kind == ListItem && p.kind == ListItem))
                out += QLatin1Char('\n');
            else
                out += QStringLiteral("\n\n");
        }
        out += pieces[i].text;
    }
    return cleanText(out);
}

QMimeData *ChatMessageView::createMimeDataFromSelection() const {
    auto *mime = new QMimeData;
    mime->setText(selectedPlainText());
    return mime;
}

int ChatMessageView::codeIndexAt(const QPoint &viewportPos) const {
    const QTextCursor c = cursorForPosition(viewportPos);
    if (QTextTable *t = c.currentTable(); t && t->format().hasProperty(kCodeIndex))
        return t->format().intProperty(kCodeIndex);
    return -1;
}

void ChatMessageView::contextMenuEvent(QContextMenuEvent *e) {
    QMenu *menu = createStandardContextMenu(e->pos());
    QAction *firstAction = menu->actions().value(0);
    const int code = codeIndexAt(e->pos());
    if (code >= 0) {
        auto *copy = new QAction(QStringLiteral("Copy Code"), menu);
        connect(copy, &QAction::triggered, this, [this, code] { copyCode(code); });
        menu->insertAction(firstAction, copy);
    }
    if (m_isMarkdown) {
        auto *md = new QAction(QStringLiteral("Copy as Markdown"), menu);
        md->setToolTip(QStringLiteral("Copy this whole reply, formatting included"));
        connect(md, &QAction::triggered, this, [this] { QApplication::clipboard()->setText(m_markdown); });
        menu->insertAction(firstAction, md);
    }
    if (firstAction && (code >= 0 || m_isMarkdown))
        menu->insertSeparator(firstAction);
    menu->exec(e->globalPos());
    delete menu;
}

// ---- dragging a selection past the edge of the transcript ---------------------

QScrollArea *ChatMessageView::transcript() const {
    for (QWidget *w = parentWidget(); w; w = w->parentWidget())
        if (auto *area = qobject_cast<QScrollArea *>(w))
            return area;
    return nullptr;
}

void ChatMessageView::mousePressEvent(QMouseEvent *e) {
    m_selecting = e->button() == Qt::LeftButton;
    QTextBrowser::mousePressEvent(e);
}

void ChatMessageView::mouseMoveEvent(QMouseEvent *e) {
    QTextBrowser::mouseMoveEvent(e);
    if (!m_selecting || !(e->buttons() & Qt::LeftButton))
        return;
    m_dragGlobal = e->globalPosition().toPoint();
    QScrollArea *area = transcript();
    if (!area)
        return;
    const QPoint p = area->viewport()->mapFromGlobal(m_dragGlobal);
    const bool outside = p.y() < 0 || p.y() >= area->viewport()->height();
    if (outside && !m_dragTimer.isActive())
        m_dragTimer.start();
    else if (!outside)
        m_dragTimer.stop();
}

void ChatMessageView::mouseReleaseEvent(QMouseEvent *e) {
    m_selecting = false;
    m_dragTimer.stop();
    QTextBrowser::mouseReleaseEvent(e);
}

void ChatMessageView::dragScroll() {
    QScrollArea *area = transcript();
    if (!area || !m_selecting) {
        m_dragTimer.stop();
        return;
    }
    const QPoint p = area->viewport()->mapFromGlobal(m_dragGlobal);
    const int h = area->viewport()->height();
    const int past = p.y() < 0 ? p.y() : p.y() >= h ? p.y() - h + 1 : 0;
    if (!past) {
        m_dragTimer.stop();
        return;
    }
    // Faster the further past the edge the mouse is.
    const int step = qBound(4, std::abs(past) / 2, 60) * (past < 0 ? -1 : 1);
    QScrollBar *bar = area->verticalScrollBar();
    const int before = bar->value();
    bar->setValue(before + step);
    if (bar->value() == before)
        return;
    // The text moved under the mouse: extend the selection to where it is now.
    const QPoint local = viewport()->mapFromGlobal(m_dragGlobal);
    QMouseEvent move(QEvent::MouseMove, QPointF(local), QPointF(m_dragGlobal), Qt::NoButton, Qt::LeftButton,
                     Qt::NoModifier);
    QTextBrowser::mouseMoveEvent(&move);
}
