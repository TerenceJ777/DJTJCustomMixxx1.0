// [AI-generated begin] This file was written by an AI agent (Claude Code)
// at the request of the repository owner (see AGENTS.md).
#include "library/stemcreator/dlgstemcreator.h"

#include <QFont>
#include <QHBoxLayout>
#include <QLabel>
#include <QPlainTextEdit>
#include <QProgressBar>
#include <QPushButton>
#include <QScrollBar>
#include <QVBoxLayout>

#include "moc_dlgstemcreator.cpp"

namespace {
constexpr int kMaxLogLines = 2000;
} // namespace

DlgStemCreator::DlgStemCreator(QWidget* pParent)
        : QDialog(pParent),
          m_pTitleLabel(new QLabel(this)),
          m_pStatusLabel(new QLabel(this)),
          m_pProgressBar(new QProgressBar(this)),
          m_pQueueLabel(new QLabel(this)),
          m_pLog(new QPlainTextEdit(this)),
          m_pDetailsButton(new QPushButton(tr("Show Details"), this)),
          m_pCancelButton(new QPushButton(tr("Cancel"), this)),
          m_pCloseButton(new QPushButton(tr("Hide"), this)) {
    setWindowTitle(tr("STEM Creator"));
    setModal(false);
    // Don't steal the keyboard focus from the library/decks when a job starts
    setAttribute(Qt::WA_ShowWithoutActivating);
    setMinimumWidth(460);

    QFont titleFont = m_pTitleLabel->font();
    titleFont.setBold(true);
    titleFont.setPointSizeF(titleFont.pointSizeF() * 1.15);
    m_pTitleLabel->setFont(titleFont);
    m_pTitleLabel->setWordWrap(true);
    m_pTitleLabel->setTextInteractionFlags(Qt::TextSelectableByMouse);

    m_pStatusLabel->setWordWrap(true);
    m_pQueueLabel->setWordWrap(true);

    m_pProgressBar->setRange(0, 1000);
    m_pProgressBar->setValue(0);
    m_pProgressBar->setTextVisible(true);

    m_pLog->setReadOnly(true);
    m_pLog->setMaximumBlockCount(kMaxLogLines);
    m_pLog->setLineWrapMode(QPlainTextEdit::NoWrap);
    m_pLog->setMinimumHeight(160);
    QFont logFont(QStringLiteral("Menlo"));
    logFont.setStyleHint(QFont::Monospace);
    logFont.setPointSizeF(m_pLog->font().pointSizeF() * 0.9);
    m_pLog->setFont(logFont);
    m_pLog->hide();

    auto* pButtonLayout = new QHBoxLayout();
    pButtonLayout->addWidget(m_pDetailsButton);
    pButtonLayout->addStretch(1);
    pButtonLayout->addWidget(m_pCancelButton);
    pButtonLayout->addWidget(m_pCloseButton);

    auto* pLayout = new QVBoxLayout(this);
    pLayout->addWidget(m_pTitleLabel);
    pLayout->addWidget(m_pStatusLabel);
    pLayout->addWidget(m_pProgressBar);
    pLayout->addWidget(m_pQueueLabel);
    pLayout->addWidget(m_pLog, 1);
    pLayout->addLayout(pButtonLayout);

    m_pCloseButton->setDefault(true);

    connect(m_pDetailsButton,
            &QPushButton::clicked,
            this,
            &DlgStemCreator::slotToggleDetails);
    connect(m_pCancelButton,
            &QPushButton::clicked,
            this,
            &DlgStemCreator::cancelRequested);
    connect(m_pCloseButton,
            &QPushButton::clicked,
            this,
            &QDialog::hide);
}

void DlgStemCreator::setTitle(const QString& title) {
    m_pTitleLabel->setText(title);
}

void DlgStemCreator::setStatus(const QString& status) {
    m_pStatusLabel->setText(status);
}

void DlgStemCreator::setProgress(double percent) {
    if (percent < 0) {
        // Indeterminate "busy" indicator
        m_pProgressBar->setRange(0, 0);
        return;
    }
    if (m_pProgressBar->maximum() == 0) {
        m_pProgressBar->setRange(0, 1000);
    }
    m_pProgressBar->setValue(static_cast<int>(qBound(0.0, percent, 100.0) * 10));
}

void DlgStemCreator::setQueueInfo(const QString& info) {
    m_pQueueLabel->setText(info);
    m_pQueueLabel->setVisible(!info.isEmpty());
}

void DlgStemCreator::appendLog(const QString& text) {
    QScrollBar* pScrollBar = m_pLog->verticalScrollBar();
    const bool atBottom = pScrollBar->value() == pScrollBar->maximum();
    m_pLog->appendPlainText(text);
    if (atBottom) {
        pScrollBar->setValue(pScrollBar->maximum());
    }
}

void DlgStemCreator::clearLog() {
    m_pLog->clear();
}

void DlgStemCreator::setBusy(bool busy) {
    m_pCancelButton->setEnabled(busy);
    m_pCloseButton->setText(busy ? tr("Hide") : tr("Close"));
    if (!busy) {
        setProgress(100);
    }
}

void DlgStemCreator::slotToggleDetails() {
    const bool show = !m_pLog->isVisible();
    m_pLog->setVisible(show);
    m_pDetailsButton->setText(show ? tr("Hide Details") : tr("Show Details"));
    adjustSize();
}

// [AI-generated end]
