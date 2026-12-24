#include "PanelView.h"

#include <QCheckBox>
#include <QComboBox>
#include <QDoubleSpinBox>
#include <QFontDatabase>
#include <QFormLayout>
#include <QFrame>
#include <QGuiApplication>
#include <QClipboard>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QJsonArray>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QTableWidget>
#include <QToolButton>
#include <QTreeWidget>
#include <QUrl>
#include <QVBoxLayout>

namespace {
constexpr int kMaxDepth = 32;

QLabel *line(const QString &text, const char *object = nullptr) {
    auto *l = new QLabel(text);
    l->setTextFormat(Qt::PlainText);
    l->setWordWrap(true);
    l->setTextInteractionFlags(Qt::TextSelectableByMouse);
    if (object)
        l->setObjectName(object);
    return l;
}

QFont mono() { return QFontDatabase::systemFont(QFontDatabase::FixedFont); }

// A read-only block of monospaced text, as tall as its lines (up to a limit), with Copy.
QWidget *textBlock(const QString &title, const QString &text) {
    auto *box = new QFrame;
    box->setObjectName("panelCode");
    auto *v = new QVBoxLayout(box);
    v->setContentsMargins(0, 0, 0, 0);
    v->setSpacing(2);
    auto *head = new QHBoxLayout;
    if (!title.isEmpty())
        head->addWidget(line(title, "subtle"), 1);
    else
        head->addStretch(1);
    auto *copy = new QToolButton;
    copy->setText("Copy");
    copy->setAutoRaise(true);
    QObject::connect(copy, &QToolButton::clicked, copy, [text] { QGuiApplication::clipboard()->setText(text); });
    head->addWidget(copy);
    v->addLayout(head);
    auto *edit = new QPlainTextEdit(text);
    edit->setReadOnly(true);
    edit->setFont(mono());
    edit->setLineWrapMode(QPlainTextEdit::NoWrap);
    const int lines = qMin(int(text.count('\n')) + 2, 30);
    edit->setFixedHeight(QFontMetrics(edit->font()).lineSpacing() * lines + 12);
    v->addWidget(edit);
    return box;
}

// "00000010  48 65 6c 6c …  Hell…", 16 bytes a line.
QString hexDump(const QByteArray &bytes, qint64 offset) {
    QString out;
    for (qsizetype i = 0; i < bytes.size(); i += 16) {
        const QByteArray row = bytes.mid(i, 16);
        QString hex, ascii;
        for (qsizetype j = 0; j < 16; ++j) {
            if (j < row.size()) {
                hex += QStringLiteral("%1 ").arg(quint8(row[j]), 2, 16, QLatin1Char('0'));
                const char c = row[j];
                ascii += (c >= 0x20 && c < 0x7f) ? QChar(c) : QChar('.');
            } else {
                hex += QStringLiteral("   ");
            }
            if (j == 7)
                hex += ' ';
        }
        out += QStringLiteral("%1  %2 %3\n").arg(offset + i, 8, 16, QLatin1Char('0')).arg(hex, ascii);
    }
    return out;
}

QJsonValue fieldValue(QWidget *w) {
    if (auto *c = qobject_cast<QCheckBox *>(w))
        return c->isChecked();
    if (auto *s = qobject_cast<QDoubleSpinBox *>(w))
        return s->value();
    if (auto *b = qobject_cast<QComboBox *>(w))
        return b->currentText();
    if (auto *e = qobject_cast<QLineEdit *>(w))
        return e->text();
    return {};
}
} // namespace

PanelView::PanelView(QWidget *parent) : QWidget(parent) {
    m_layout = new QVBoxLayout(this);
    m_layout->setContentsMargins(0, 0, 0, 0);
    m_layout->setSpacing(6);
    m_layout->addStretch(1);
}

void PanelView::clear() {
    while (QLayoutItem *item = m_layout->takeAt(0)) {
        if (QWidget *w = item->widget())
            w->deleteLater();
        delete item;
    }
}

void PanelView::setMessage(const QString &text) {
    clear();
    m_content = {};
    m_layout->addWidget(line(text, "subtle"));
    m_layout->addStretch(1);
}

void PanelView::setContent(const QJsonObject &content) {
    clear();
    m_content = content;
    m_count = 0;
    if (content.isEmpty())
        m_layout->addWidget(line("(nothing to show)", "subtle"));
    else
        m_layout->addWidget(build(content, 0));
    if (m_count > kMaxWidgets)
        m_layout->addWidget(line(QStringLiteral("(only the first %1 parts of this panel are shown)").arg(kMaxWidgets),
                                 "subtle"));
    m_layout->addStretch(1);
}

QWidget *PanelView::build(const QJsonObject &w, int depth) {
    if (++m_count > kMaxWidgets || depth > kMaxDepth)
        return new QWidget;
    const QString type = w["type"].toString();
    const QString action = w["action"].toString();
    const auto act = [this](const QString &a, const QJsonValue &value, const QJsonObject &form = {}) {
        if (!a.isEmpty() && onAction)
            onAction(a, value, form);
    };

    if (type == QLatin1String("column") || type == QLatin1String("row")) {
        auto *box = new QWidget;
        QBoxLayout *l = type == QLatin1String("row") ? static_cast<QBoxLayout *>(new QHBoxLayout(box))
                                                     : static_cast<QBoxLayout *>(new QVBoxLayout(box));
        l->setContentsMargins(0, 0, 0, 0);
        l->setSpacing(6);
        for (const QJsonValue &c : w["children"].toArray()) {
            if (m_count > kMaxWidgets)
                break;
            l->addWidget(build(c.toObject(), depth + 1));
        }
        if (type == QLatin1String("row"))
            l->addStretch(1);
        return box;
    }
    if (type == QLatin1String("text")) {
        const QString style = w["style"].toString(QStringLiteral("body"));
        const QString text = w["text"].toString();
        QLabel *l = line(style == QLatin1String("warning") ? QStringLiteral("⚠ ") + text : text,
                         style == QLatin1String("subtle") ? "subtle" : nullptr);
        if (style == QLatin1String("title")) {
            QFont f = l->font();
            f.setWeight(QFont::DemiBold);
            f.setPointSizeF(f.pointSizeF() * 1.15);
            l->setFont(f);
        } else if (style == QLatin1String("mono")) {
            l->setFont(mono());
        } else if (style == QLatin1String("error") || style == QLatin1String("warning")) {
            l->setObjectName("panelWarning");
            l->setStyleSheet(style == QLatin1String("error") ? QStringLiteral("color: #d64545;") : QString());
        }
        return l;
    }
    if (type == QLatin1String("link")) {
        auto *b = new QPushButton(w["text"].toString(w["url"].toString()) + QStringLiteral(" ↗"));
        b->setFlat(true);
        b->setCursor(Qt::PointingHandCursor);
        b->setToolTip(plainTip(w["url"].toString()));
        const QString url = w["url"].toString();
        connect(b, &QPushButton::clicked, this, [this, url] {
            if (onLink && QUrl(url).scheme() == QLatin1String("https"))
                onLink(url);
        });
        return b;
    }
    if (type == QLatin1String("code"))
        return textBlock(w["title"].toString(w["language"].toString()), w["text"].toString());
    if (type == QLatin1String("hex")) {
        const QByteArray bytes = QByteArray::fromBase64(w["base64"].toString().toLatin1()).left(64 * 1024);
        return textBlock(w["title"].toString(), hexDump(bytes, w["offset"].toVariant().toLongLong()));
    }
    if (type == QLatin1String("list")) {
        auto *list = new QListWidget;
        list->setObjectName("panelList");
        m_count += int(w["items"].toArray().size());
        const QString selected = w["selected"].toString();
        for (const QJsonValue &v : w["items"].toArray()) {
            const QString detail = v["detail"].toString();
            auto *item = new QListWidgetItem(v["text"].toString() + (detail.isEmpty() ? QString() : "\n" + detail), list);
            item->setData(Qt::UserRole, v["id"].toVariant());
            item->setToolTip(plainTip(detail));
            if (!selected.isEmpty() && v["id"].toString() == selected)
                list->setCurrentItem(item);
        }
        // As tall as its items (up to a limit): a short list doesn't leave a box of empty space.
        const int rowHeight = list->count() ? qMax(18, list->sizeHintForRow(0)) : 24;
        list->setFixedHeight(qBound(rowHeight + 8, rowHeight * int(list->count()) + 8, 320));
        connect(list, &QListWidget::itemClicked, this, [act, action](QListWidgetItem *item) {
            act(action, QJsonValue::fromVariant(item->data(Qt::UserRole)));
        });
        return list;
    }
    if (type == QLatin1String("table")) {
        const QJsonArray columns = w["columns"].toArray().size() > 50 ? QJsonArray() : w["columns"].toArray();
        QJsonArray rows = w["rows"].toArray();
        // At most 50 000 cells (and the panel's widget limit counts them): a table can't hold the app up.
        const qsizetype maxRows = columns.isEmpty() ? 0 : qMin<qsizetype>(50000 / columns.size(), kMaxWidgets * 10);
        while (rows.size() > maxRows)
            rows.removeLast();
        m_count += int(rows.size() * columns.size() / 10);
        auto *table = new QTableWidget(int(rows.size()), int(columns.size()));
        table->setObjectName("panelTable");
        QStringList headers;
        for (const QJsonValue &c : columns)
            headers << c.toString();
        table->setHorizontalHeaderLabels(headers);
        table->verticalHeader()->hide();
        table->setEditTriggers(QAbstractItemView::NoEditTriggers);
        table->setSelectionBehavior(QAbstractItemView::SelectRows);
        table->horizontalHeader()->setStretchLastSection(true);
        for (int r = 0; r < rows.size(); ++r) {
            const QJsonArray cells = rows.at(r)["cells"].toArray();
            for (int c = 0; c < columns.size(); ++c) {
                auto *item = new QTableWidgetItem(cells.at(c).toVariant().toString());
                item->setData(Qt::UserRole, rows.at(r)["id"].toVariant());
                table->setItem(r, c, item);
            }
        }
        table->resizeColumnsToContents();
        const int rowHeight = rows.isEmpty() ? 24 : qMax(18, table->verticalHeader()->defaultSectionSize());
        table->setFixedHeight(qBound(rowHeight + 34, rowHeight * int(rows.size()) + table->horizontalHeader()->sizeHint().height() + 6, 360));
        connect(table, &QTableWidget::cellClicked, this, [act, action, table](int r, int) {
            if (QTableWidgetItem *item = table->item(r, 0))
                act(action, QJsonValue::fromVariant(item->data(Qt::UserRole)));
        });
        return table;
    }
    if (type == QLatin1String("tree")) {
        auto *tree = new QTreeWidget;
        tree->setObjectName("panelTree");
        tree->setHeaderHidden(true);
        std::function<void(QTreeWidgetItem *, const QJsonArray &, int)> add = [&](QTreeWidgetItem *parent,
                                                                                   const QJsonArray &items, int d) {
            for (const QJsonValue &v : items) {
                if (++m_count > kMaxWidgets || d > kMaxDepth)
                    return;
                auto *item = parent ? new QTreeWidgetItem(parent) : new QTreeWidgetItem(tree);
                item->setText(0, v["text"].toString());
                item->setData(0, Qt::UserRole, v["id"].toVariant());
                add(item, v["children"].toArray(), d + 1);
            }
        };
        add(nullptr, w["items"].toArray(), 0);
        tree->setMinimumHeight(220);
        connect(tree, &QTreeWidget::itemClicked, this, [act, action](QTreeWidgetItem *item, int) {
            act(action, QJsonValue::fromVariant(item->data(0, Qt::UserRole)));
        });
        return tree;
    }
    if (type == QLatin1String("button")) {
        auto *b = new QPushButton(w["text"].toString());
        const QJsonValue value = w["value"];
        connect(b, &QPushButton::clicked, this, [act, action, value] { act(action, value); });
        return b;
    }
    if (type == QLatin1String("form")) {
        auto *box = new QWidget;
        auto *form = new QFormLayout(box);
        form->setContentsMargins(0, 0, 0, 0);
        QList<std::pair<QString, QWidget *>> fields;
        for (const QJsonValue &f : w["fields"].toArray()) {
            const QString ft = f["type"].toString(), fid = f["id"].toString();
            const QJsonValue value = f.toObject().contains("value") ? f["value"] : f["default"];
            QWidget *input = nullptr;
            if (ft == QLatin1String("checkbox")) {
                auto *c = new QCheckBox;
                c->setChecked(value.toBool());
                input = c;
            } else if (ft == QLatin1String("number")) {
                auto *n = new QDoubleSpinBox;
                n->setDecimals(f["decimals"].toInt(0));
                n->setRange(f.toObject().contains("min") ? f["min"].toDouble() : -1e12,
                            f.toObject().contains("max") ? f["max"].toDouble() : 1e12);
                n->setValue(value.toDouble());
                input = n;
            } else if (ft == QLatin1String("choice")) {
                auto *c = new QComboBox;
                for (const QJsonValue &ch : f["choices"].toArray())
                    c->addItem(ch.toString());
                c->setCurrentText(value.toString());
                input = c;
            } else {
                auto *e = new QLineEdit(value.toString());
                if (ft == QLatin1String("secret"))
                    e->setEchoMode(QLineEdit::Password);
                e->setPlaceholderText(f["placeholder"].toString());
                input = e;
            }
            input->setObjectName(QStringLiteral("field-") + fid);
            form->addRow(line(f["label"].toString().left(80)), input);
            fields.append({fid, input});
        }
        const QJsonObject submit = w["submit"].toObject();
        auto *go = new QPushButton(submit["text"].toString(QStringLiteral("OK")));
        const QString submitAction = submit["action"].toString(), formId = w["id"].toString();
        connect(go, &QPushButton::clicked, this, [act, submitAction, fields, formId] {
            QJsonObject values;
            for (const auto &[fid, input] : fields)
                values[fid] = fieldValue(input);
            act(submitAction, formId, values);
        });
        form->addRow(QString(), go);
        return box;
    }
    if (type == QLatin1String("separator")) {
        auto *f = new QFrame;
        f->setFrameShape(QFrame::HLine);
        f->setObjectName("panelSeparator");
        return f;
    }
    return line(QStringLiteral("(a part of this panel this version of AI Console can't show: %1)").arg(type), "subtle");
}
