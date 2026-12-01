// [AI-generated begin] This file was written by an AI agent (Claude Code)
// at the request of the repository owner (see AGENTS.md).
#pragma once

#include <QDialog>

class QLabel;
class QPlainTextEdit;
class QProgressBar;
class QPushButton;

/// Small non-modal window that shows the progress of STEM creation.
/// Closing it only hides it; the work continues in the background.
class DlgStemCreator : public QDialog {
    Q_OBJECT
  public:
    explicit DlgStemCreator(QWidget* pParent = nullptr);
    ~DlgStemCreator() override = default;

    void setTitle(const QString& title);
    void setStatus(const QString& status);
    /// percent < 0 shows a "busy" bar without a known percentage
    void setProgress(double percent);
    void setQueueInfo(const QString& info);
    void appendLog(const QString& text);
    void clearLog();
    /// Busy: Cancel enabled. Not busy: Cancel disabled, progress complete.
    void setBusy(bool busy);

  signals:
    void cancelRequested();

  private slots:
    void slotToggleDetails();

  private:
    QLabel* m_pTitleLabel;
    QLabel* m_pStatusLabel;
    QProgressBar* m_pProgressBar;
    QLabel* m_pQueueLabel;
    QPlainTextEdit* m_pLog;
    QPushButton* m_pDetailsButton;
    QPushButton* m_pCancelButton;
    QPushButton* m_pCloseButton;
};

// [AI-generated end]
