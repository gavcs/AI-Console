#include "UpdateBar.h"

#include <QDesktopServices>
#include <QDialog>
#include <QDialogButtonBox>
#include <QHBoxLayout>
#include <QLabel>
#include <QPushButton>
#include <QTextBrowser>
#include <QToolButton>
#include <QUrl>
#include <QVBoxLayout>

#include "AppUpdate.h"
#include "Settings.h"

UpdateBar::UpdateBar(QWidget *parent) : QFrame(parent) {
    setObjectName("updateBar");
    m_text = new QLabel;
    m_text->setObjectName("updateText");
    m_text->setTextFormat(Qt::PlainText);            // it can carry an error from the network
    m_text->setWordWrap(true);
    m_notes = new QPushButton("What's new");
    m_notes->setObjectName("updateNotes");
    m_main = new QPushButton;
    m_main->setObjectName("updateMain");
    m_cancel = new QPushButton("Cancel");
    m_cancel->setObjectName("updateCancel");
    m_page = new QPushButton("Download it yourself");
    m_page->setObjectName("updatePage");
    m_close = new QToolButton;
    m_close->setObjectName("updateClose");
    m_close->setText(QStringLiteral("✕"));
    m_close->setToolTip("Later");
    m_close->setAutoRaise(true);

    auto *row = new QHBoxLayout(this);
    row->setContentsMargins(12, 6, 8, 6);
    row->addWidget(m_text, 1);
    for (QWidget *w : {static_cast<QWidget *>(m_notes), static_cast<QWidget *>(m_page),
                       static_cast<QWidget *>(m_cancel), static_cast<QWidget *>(m_main), static_cast<QWidget *>(m_close)})
        row->addWidget(w);

    AppUpdater &u = AppUpdater::instance();
    connect(&u, &AppUpdater::changed, this, [this] {
        m_dismissed = false;
        m_note.clear();
        refresh();
    });
    connect(&u, &AppUpdater::progress, this, [this](qint64 got, qint64 total) {
        const AppUpdater &u = AppUpdater::instance();
        if (u.state() != AppUpdater::State::Downloading)
            return;
        m_text->setText(total > 0 ? QStringLiteral("Downloading QwO %1: %2 of %3 MB")
                                        .arg(u.release().version).arg(got >> 20).arg(qMax<qint64>(1, total >> 20))
                                  : QStringLiteral("Downloading QwO %1: %2 MB").arg(u.release().version).arg(got >> 20));
    });
    connect(m_notes, &QPushButton::clicked, this, &UpdateBar::showNotes);
    connect(m_cancel, &QPushButton::clicked, &u, &AppUpdater::cancel);
    connect(m_page, &QPushButton::clicked, this, [] {
        const QString page = AppUpdater::instance().release().page;
        QDesktopServices::openUrl(QUrl(page.isEmpty() ? appupdate::releasesPage() : page));
    });
    connect(m_main, &QPushButton::clicked, this, [this] {
        AppUpdater &u = AppUpdater::instance();
        if (u.state() == AppUpdater::State::Ready)
            u.install(true);
        else if (u.state() == AppUpdater::State::Failed && !u.release().valid())
            u.check(true);
        else
            u.download();
        refresh();
    });
    connect(m_close, &QToolButton::clicked, this, [this] {
        m_dismissed = true;
        m_note.clear();
        refresh();
    });
    refresh();
}

void UpdateBar::say(const QString &text) {
    m_note = text;
    m_dismissed = false;
    refresh();
}

void UpdateBar::refresh() {
    using S = AppUpdater::State;
    const AppUpdater &u = AppUpdater::instance();
    const QString v = u.release().version;
    QString text, main;
    bool notes = false, cancel = false, page = false;
    switch (u.state()) {
    case S::Idle:
        break;
    case S::Checking:
        if (u.manual()) {
            text = QStringLiteral("Looking for a newer QwO…");
            cancel = true;
        }
        break;
    case S::UpToDate:
        if (u.manual())
            text = QStringLiteral("QwO %1 is the newest version.").arg(QStringLiteral(AI_CONSOLE_VERSION));
        break;
    case S::Available:
        text = QStringLiteral("QwO %1 is out.").arg(v);
        notes = !u.release().notes.isEmpty();
        main = QStringLiteral("Update");
        break;
    case S::Downloading:
        text = QStringLiteral("Downloading QwO %1…").arg(v);
        cancel = true;
        break;
    case S::Preparing:
        text = QStringLiteral("Checking QwO %1…").arg(v);
        cancel = true;
        break;
    case S::Ready:
        text = QStringLiteral("QwO %1 is ready. It goes in place when you quit, or now:").arg(v);
        notes = !u.release().notes.isEmpty();
        main = QStringLiteral("Restart now");
        break;
    case S::Failed:
        // A daily check that couldn't reach GitHub isn't worth a line; anything you asked for is.
        if (u.manual() || u.release().valid()) {
            text = QStringLiteral("Couldn't update QwO: %1.").arg(u.error());
            main = QStringLiteral("Try again");
            page = true;
        }
        break;
    }
    if (!m_note.isEmpty() && text.isEmpty())
        text = m_note;
    m_text->setText(text);
    m_notes->setVisible(notes);
    m_main->setVisible(!main.isEmpty());
    m_main->setText(main);
    m_cancel->setVisible(cancel);
    m_page->setVisible(page);
    setVisible(!text.isEmpty() && !m_dismissed);
}

void UpdateBar::showNotes() {
    const appupdate::Release r = AppUpdater::instance().release();
    QDialog d(this);
    d.setWindowTitle(QStringLiteral("What's new in QwO %1").arg(r.version));
    d.resize(620, 520);
    auto *browser = new QTextBrowser;
    browser->setObjectName("updateNotesText");
    browser->setOpenExternalLinks(true);
    // GitHub's Markdown, with HTML tags taken out and anything left shown as text rather than run.
    browser->document()->setMarkdown(appupdate::readableNotes(r.notes), QTextDocument::MarkdownFeatures(QTextDocument::MarkdownDialectGitHub) |
                                                           QTextDocument::MarkdownNoHTML);
    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Close);
    QPushButton *open = buttons->addButton("Open on GitHub", QDialogButtonBox::ActionRole);
    connect(open, &QPushButton::clicked, &d, [r] { QDesktopServices::openUrl(QUrl(r.page.isEmpty() ? appupdate::releasesPage() : r.page)); });
    connect(buttons, &QDialogButtonBox::rejected, &d, &QDialog::reject);
    auto *v = new QVBoxLayout(&d);
    v->addWidget(browser, 1);
    v->addWidget(buttons);
    d.exec();
}
