// [AI-generated begin] This file was written by an AI agent (Claude Code)
// at the request of the repository owner (see AGENTS.md).
#pragma once

#include <QList>
#include <QObject>
#include <QPointer>
#include <QProcess>
#include <QString>
#include <QStringList>
#include <optional>

#include "preferences/usersettings.h"
#include "track/trackid.h"
#include "track/trackref.h"
#include "util/parented_ptr.h"

class DlgStemCreator;
class QWidget;
class TrackCollectionManager;

/// Creates Native Instruments STEM files (.stem.mp4) from library tracks.
///
/// This is the former standalone STEM_Separator app merged into Mixxx: the
/// AI separation (Demucs) and packaging is done by the Python engine
/// res/stem_creator/mixxx_stem_creator.py, which runs in a background
/// QProcess so Mixxx keeps running smoothly while a STEM is being created.
///
/// Only a single .stem.mp4 file is written per song (no separate per-stem
/// files). Every created STEM file is added to the library and to a crate
/// named "STEMS", which is created on demand.
///
/// Jobs are processed one at a time. A small progress window shows what is
/// happening and allows cancelling.
///
/// Settings (mixxx.cfg, all optional):
///   [StemCreator] PythonPath       Python with Demucs (default: automatic)
///   [StemCreator] OutputDirectory  folder for .stem.mp4 files
///                                  (default: next to the original song)
///   [StemCreator] Model            htdemucs (default) or htdemucs_ft
///   [StemCreator] Device           auto (default), cpu, mps or cuda
class StemCreator : public QObject {
    Q_OBJECT
  public:
    StemCreator(QObject* pParent,
            UserSettingsPointer pConfig,
            TrackCollectionManager* pTrackCollectionManager);
    ~StemCreator() override;

    /// Queue the given tracks for STEM creation. Tracks that are already
    /// STEM files or already queued are skipped.
    void createStems(const QList<TrackRef>& trackRefs);

    /// Cancel the current job and the whole queue without asking, e.g. on
    /// shutdown.
    void stop();

    static const QString kStemsCrateName;

  signals:
    /// Emitted for every STEM file that has been added to the library.
    void stemTrackAdded(TrackId trackId);

  private slots:
    void slotReadyReadStandardOutput();
    void slotReadyReadStandardError();
    void slotProcessFinished(int exitCode, QProcess::ExitStatus exitStatus);
    void slotProcessErrorOccurred(QProcess::ProcessError error);
    void slotCancel();

  private:
    struct Job {
        QString sourcePath;
        QString outputPath;
        QString displayName;
    };

    enum class State {
        Idle,
        // A question is shown to the user (e.g. whether to run the setup)
        WaitingForUser,
        SettingUp,
        Creating,
    };

    void startNextJob();
    void startCreating(const QString& enginePython);
    void startSetup(const QString& basePython);
    void startProcess(const QString& program, const QStringList& arguments);
    void finishQueue();
    void abortQueue(const QString& reason);

    /// Asks the user how to get a working Python + Demucs environment.
    /// Returns true if a setup or a new attempt has been started.
    bool askForEngine(const QString& problem);

    void handleOutputLine(const QString& line);
    void appendLog(const QString& text);
    bool importStemFile(const QString& stemFilePath);
    bool addToStemsCrate(TrackId trackId);
    void updateQueueInfo();

    DlgStemCreator* dialog();
    void showDialog();
    QWidget* dialogParent();

    QString resolveEnginePython() const;
    QString defaultVenvDir() const;
    QString defaultVenvPython() const;
    QString findBasePython() const;
    QString scriptPath() const;
    QString outputPathFor(const QString& sourcePath) const;
    QProcessEnvironment processEnvironment() const;

    const UserSettingsPointer m_pConfig;
    const QPointer<TrackCollectionManager> m_pTrackCollectionManager;

    parented_ptr<QProcess> m_pProcess;
    // Owned by Mixxx's main window (if any) so it stays on top of it.
    QPointer<DlgStemCreator> m_pDialog;

    State m_state;
    QList<Job> m_queue;
    std::optional<Job> m_currentJob;
    bool m_setupAttempted;
    bool m_cancelRequested;
    int m_processGeneration;

    QByteArray m_stdoutBuffer;
    QByteArray m_stderrBuffer;
    QString m_lastError;
    QString m_resultPath;
    QStringList m_failures;
    int m_createdCount;
};

// [AI-generated end]
