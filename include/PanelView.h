#pragma once
#include <QJsonObject>
#include <QJsonValue>
#include <QWidget>
#include <functional>

class QVBoxLayout;

// A tooltip that shows a plugin's text as it is (Qt would take some text for rich text).
inline QString plainTip(const QString &text) {
    return text.isEmpty() ? QString() : QStringLiteral("<qt>%1</qt>").arg(text.toHtmlEscaped().replace('\n', "<br>"));
}

// A menu entry's text as it is (& would make the next letter its shortcut).
inline QString plainMenuText(QString text) { return text.replace('&', QLatin1String("&&")); }
class QLayout;

// A plugin's panel, drawn with the app's own widgets from the tree of widgets its program sends
// (docs/plugin-protocol.md, section 5): columns and rows, text, links, code, hex, lists, tables,
// trees, buttons and forms. Nothing a plugin sends runs: it is only described. Clicking something
// that has an `action` calls onAction; a link calls onLink (which asks you before opening it).
class PanelView : public QWidget {
public:
    explicit PanelView(QWidget *parent = nullptr);

    void setContent(const QJsonObject &content);
    void setMessage(const QString &text);      // a line in place of content ("starting…", an error)
    QJsonObject content() const { return m_content; }

    std::function<void(const QString &action, const QJsonValue &value, const QJsonObject &form)> onAction;
    std::function<void(const QString &url)> onLink;

    static constexpr int kMaxWidgets = 5000;

private:
    QWidget *build(const QJsonObject &w, int depth);
    void clear();

    QVBoxLayout *m_layout = nullptr;
    QJsonObject  m_content;
    int          m_count = 0;
};
