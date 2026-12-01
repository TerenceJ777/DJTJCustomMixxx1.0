// [AI-generated begin] This file was written by an AI agent (Claude Code)
// at the request of the repository owner (see AGENTS.md).
#include "library/stemcreator/stemcreator.h"

#include <QApplication>
#include <QDir>
#include <QFileDialog>
#include <QFileInfo>
#include <QMainWindow>
#include <QMessageBox>
#include <QPushButton>
#include <QSignalBlocker>
#include <QStandardPaths>
#include <QTimer>
#include <algorithm>

#include "library/stemcreator/dlgstemcreator.h"
#include "library/trackcollection.h"
#include "library/trackcollectionmanager.h"
#include "library/trackset/crate/crate.h"
#include "moc_stemcreator.cpp"
#include "track/track.h"
#include "util/logger.h"

namespace {

const mixxx::Logger kLogger("StemCreator");

const QString kConfigGroup = QStringLiteral("[StemCreator]");
// Python interpreter that has Demucs installed. Empty = automatic.
const ConfigKey kPythonPathKey(kConfigGroup, QStringLiteral("PythonPath"));
// Folder for the created .stem.mp4 files. Empty = next to the original song.
const ConfigKey kOutputDirectoryKey(kConfigGroup, QStringLiteral("OutputDirectory"));
// Demucs model: htdemucs (default) or htdemucs_ft (~4x slower, a bit cleaner)
const ConfigKey kModelKey(kConfigGroup, QStringLiteral("Model"));
// Where the AI runs: auto (default), cpu, mps or cuda
const ConfigKey kDeviceKey(kConfigGroup, QStringLiteral("Device"));

const QString kDefaultModel = QStringLiteral("htdemucs");
const QString kDefaultDevice = QStringLiteral("auto");
const QString kScriptRelativePath = QStringLiteral("stem_creator/mixxx_stem_creator.py");
const QString kVenvRelativePath = QStringLiteral("stem_creator/venv");
const char* const kPythonOverrideEnvVar = "MIXXX_STEM_PYTHON";
const QString kStemFileSuffix = QStringLiteral(".stem.mp4");

// Exit codes of mixxx_stem_creator.py
constexpr int kExitOk = 0;
constexpr int kExitMissingPythonPackages = 2;
constexpr int kExitMissingTools = 3;
constexpr int kExitCancelled = 4;

// How long to wait for the engine to clean up after asking it to stop.
constexpr int kTerminateTimeoutMillis = 5000;

// GUI apps on macOS start with a minimal PATH. ffmpeg, MP4Box and Python
// are usually installed in one of these.
const QStringList kExtraSearchPaths = {
        QStringLiteral("/opt/homebrew/bin"),
        QStringLiteral("/usr/local/bin"),
        QStringLiteral("/opt/local/bin"),
};

bool isStemFile(const QString& path) {
    return path.endsWith(QStringLiteral(".stem.mp4"), Qt::CaseInsensitive) ||
            path.endsWith(QStringLiteral(".stem.m4a"), Qt::CaseInsensitive);
}

bool isExecutableFile(const QString& path) {
    if (path.isEmpty()) {
        return false;
    }
    const QFileInfo info(path);
    return info.isFile() && info.isExecutable();
}

QString configValueOr(const UserSettingsPointer& pConfig,
        const ConfigKey& key,
        const QString& defaultValue) {
    const QString value = pConfig->getValueString(key).trimmed();
    return value.isEmpty() ? defaultValue : value;
}

QWidget* findMainWindow() {
    const auto topLevelWidgets = QApplication::topLevelWidgets();
    for (QWidget* pWidget : topLevelWidgets) {
        if (qobject_cast<QMainWindow*>(pWidget)) {
            return pWidget;
        }
    }
    return nullptr;
}

} // namespace

const QString StemCreator::kStemsCrateName = QStringLiteral("STEMS");

StemCreator::StemCreator(QObject* pParent,
        UserSettingsPointer pConfig,
        TrackCollectionManager* pTrackCollectionManager)
        : QObject(pParent),
          m_pConfig(std::move(pConfig)),
          m_pTrackCollectionManager(pTrackCollectionManager),
          m_pProcess(make_parented<QProcess>(this)),
          m_state(State::Idle),
          m_setupAttempted(false),
          m_cancelRequested(false),
          m_processGeneration(0),
          m_createdCount(0) {
    m_pProcess->setProcessChannelMode(QProcess::SeparateChannels);
    connect(m_pProcess,
            &QProcess::readyReadStandardOutput,
            this,
            &StemCreator::slotReadyReadStandardOutput);
    connect(m_pProcess,
            &QProcess::readyReadStandardError,
            this,
            &StemCreator::slotReadyReadStandardError);
    connect(m_pProcess,
            &QProcess::finished,
            this,
            &StemCreator::slotProcessFinished);
    connect(m_pProcess,
            &QProcess::errorOccurred,
            this,
            &StemCreator::slotProcessErrorOccurred);
}

StemCreator::~StemCreator() {
    stop();
    delete m_pDialog;
}

void StemCreator::stop() {
    m_queue.clear();
    m_currentJob.reset();
    m_state = State::Idle;
    if (m_pProcess->state() == QProcess::NotRunning) {
        return;
    }
    kLogger.info() << "Stopping the STEM Creator engine";
    // We are shutting down: don't react to the process signals anymore.
    const QSignalBlocker blocker(m_pProcess.get());
    m_pProcess->terminate();
    if (!m_pProcess->waitForFinished(kTerminateTimeoutMillis)) {
        m_pProcess->kill();
        m_pProcess->waitForFinished(1000);
    }
}

void StemCreator::createStems(const QList<TrackRef>& trackRefs) {
    if (trackRefs.isEmpty()) {
        QMessageBox::information(dialogParent(),
                tr("Create STEM"),
                tr("First click one or more songs in the library to highlight "
                   "them, then press Create STEM again."));
        return;
    }

    QStringList skipped;
    int added = 0;
    for (const auto& trackRef : trackRefs) {
        const QString sourcePath = trackRef.getLocation();
        const QFileInfo sourceInfo(sourcePath);
        if (sourcePath.isEmpty() || !sourceInfo.isFile()) {
            skipped.append(tr("%1: file not found")
                            .arg(sourcePath.isEmpty() ? tr("(unknown)")
                                                      : sourceInfo.fileName()));
            continue;
        }
        if (isStemFile(sourcePath)) {
            skipped.append(tr("%1: is already a STEM file").arg(sourceInfo.fileName()));
            continue;
        }
        const auto isSameSource = [&sourcePath](const Job& job) {
            return job.sourcePath == sourcePath;
        };
        if ((m_currentJob && isSameSource(*m_currentJob)) ||
                std::any_of(m_queue.cbegin(), m_queue.cend(), isSameSource)) {
            skipped.append(tr("%1: is already being converted").arg(sourceInfo.fileName()));
            continue;
        }
        m_queue.append(Job{sourcePath,
                outputPathFor(sourcePath),
                sourceInfo.completeBaseName()});
        ++added;
    }

    if (added == 0) {
        QMessageBox::information(dialogParent(),
                tr("Create STEM"),
                tr("Nothing to do:") + QStringLiteral("\n\n") +
                        skipped.join(QChar('\n')));
        return;
    }

    if (m_state == State::Idle) {
        // Start a new batch
        m_createdCount = 0;
        m_failures.clear();
        m_setupAttempted = false;
        dialog()->clearLog();
        for (const auto& message : std::as_const(skipped)) {
            appendLog(tr("Skipped %1").arg(message));
        }
        showDialog();
        startNextJob();
    } else {
        for (const auto& message : std::as_const(skipped)) {
            appendLog(tr("Skipped %1").arg(message));
        }
        updateQueueInfo();
        showDialog();
    }
}

void StemCreator::startNextJob() {
    m_currentJob.reset();
    m_state = State::Idle;

    while (!m_queue.isEmpty()) {
        Job job = m_queue.takeFirst();
        if (QFileInfo::exists(job.outputPath)) {
            // Already converted earlier: just make sure it's in the crate.
            appendLog(tr("A STEM file for \"%1\" already exists, adding it to the "
                         "%2 crate: %3")
                            .arg(job.displayName,
                                    kStemsCrateName,
                                    QDir::toNativeSeparators(job.outputPath)));
            if (importStemFile(job.outputPath)) {
                ++m_createdCount;
            } else {
                m_failures.append(QStringLiteral("%1: %2").arg(job.displayName, m_lastError));
            }
            continue;
        }
        m_currentJob = std::move(job);
        break;
    }

    if (!m_currentJob) {
        finishQueue();
        return;
    }

    if (!QFileInfo::exists(scriptPath())) {
        abortQueue(tr("The STEM Creator engine is missing: %1")
                        .arg(QDir::toNativeSeparators(scriptPath())));
        return;
    }

    const QString enginePython = resolveEnginePython();
    if (enginePython.isEmpty()) {
        if (!askForEngine(tr("The STEM Creator needs a one-time setup before it "
                             "can create STEM files."))) {
            abortQueue(tr("STEM creation cancelled: the STEM Creator is not set up yet."));
        }
        return;
    }
    startCreating(enginePython);
}

void StemCreator::startCreating(const QString& enginePython) {
    VERIFY_OR_DEBUG_ASSERT(m_currentJob) {
        startNextJob();
        return;
    }
    m_state = State::Creating;

    DlgStemCreator* pDialog = dialog();
    pDialog->setTitle(tr("Creating STEM: %1").arg(m_currentJob->displayName));
    pDialog->setStatus(tr("Starting ..."));
    pDialog->setProgress(0);
    pDialog->setBusy(true);
    updateQueueInfo();
    appendLog(QString());
    appendLog(QStringLiteral("==> %1").arg(QDir::toNativeSeparators(m_currentJob->sourcePath)));

    startProcess(enginePython,
            {scriptPath(),
                    m_currentJob->sourcePath,
                    QStringLiteral("-o"),
                    m_currentJob->outputPath,
                    QStringLiteral("--model"),
                    configValueOr(m_pConfig, kModelKey, kDefaultModel),
                    QStringLiteral("--device"),
                    configValueOr(m_pConfig, kDeviceKey, kDefaultDevice)});
}

void StemCreator::startSetup(const QString& basePython) {
    m_state = State::SettingUp;
    m_setupAttempted = true;

    DlgStemCreator* pDialog = dialog();
    pDialog->setTitle(tr("Setting up the STEM Creator (one time only)"));
    pDialog->setStatus(tr("Downloading the Demucs AI and PyTorch (about 1 GB). "
                          "This can take several minutes ..."));
    pDialog->setProgress(0);
    pDialog->setBusy(true);
    updateQueueInfo();
    showDialog();

    startProcess(basePython,
            {scriptPath(), QStringLiteral("--setup"), defaultVenvDir()});
}

void StemCreator::startProcess(const QString& program, const QStringList& arguments) {
    m_stdoutBuffer.clear();
    m_stderrBuffer.clear();
    m_lastError.clear();
    m_resultPath.clear();
    m_cancelRequested = false;
    ++m_processGeneration;

    kLogger.info() << "Starting" << program << arguments;
    appendLog(QStringLiteral("$ \"%1\" %2").arg(program, arguments.join(QChar(' '))));

    m_pProcess->setProcessEnvironment(processEnvironment());
    m_pProcess->setWorkingDirectory(QDir::tempPath());
    m_pProcess->start(program, arguments, QIODevice::ReadOnly);
}

void StemCreator::slotReadyReadStandardOutput() {
    m_stdoutBuffer += m_pProcess->readAllStandardOutput();
    qsizetype newline;
    while ((newline = m_stdoutBuffer.indexOf('\n')) >= 0) {
        QString line = QString::fromUtf8(m_stdoutBuffer.left(newline));
        m_stdoutBuffer.remove(0, newline + 1);
        if (line.endsWith(QChar('\r'))) {
            line.chop(1);
        }
        if (!line.trimmed().isEmpty()) {
            handleOutputLine(line);
        }
    }
}

void StemCreator::slotReadyReadStandardError() {
    // Warnings and diagnostics from Python/PyTorch: only shown in the log.
    m_stderrBuffer += m_pProcess->readAllStandardError();
    qsizetype newline;
    while ((newline = m_stderrBuffer.indexOf('\n')) >= 0) {
        const QString line = QString::fromUtf8(m_stderrBuffer.left(newline)).trimmed();
        m_stderrBuffer.remove(0, newline + 1);
        if (!line.isEmpty()) {
            appendLog(line);
        }
    }
}

void StemCreator::handleOutputLine(const QString& line) {
    static const QString kProgress = QStringLiteral("PROGRESS ");
    static const QString kStatus = QStringLiteral("STATUS ");
    static const QString kError = QStringLiteral("ERROR ");
    static const QString kResult = QStringLiteral("RESULT ");

    if (line.startsWith(kProgress)) {
        bool ok = false;
        const double percent = line.mid(kProgress.size()).toDouble(&ok);
        if (ok) {
            dialog()->setProgress(percent);
        }
    } else if (line.startsWith(kStatus)) {
        const QString status = line.mid(kStatus.size());
        dialog()->setStatus(status);
        appendLog(status);
    } else if (line.startsWith(kError)) {
        m_lastError = line.mid(kError.size());
        appendLog(tr("Error: %1").arg(m_lastError));
    } else if (line.startsWith(kResult)) {
        m_resultPath = line.mid(kResult.size());
    } else {
        appendLog(line);
    }
}

void StemCreator::slotProcessFinished(int exitCode, QProcess::ExitStatus exitStatus) {
    // Process any output that arrived together with the exit
    slotReadyReadStandardOutput();
    slotReadyReadStandardError();
    if (!m_stdoutBuffer.trimmed().isEmpty()) {
        handleOutputLine(QString::fromUtf8(m_stdoutBuffer).trimmed());
    }
    m_stdoutBuffer.clear();

    const bool exitedNormally = exitStatus == QProcess::NormalExit;
    kLogger.info() << "Engine finished with exit code" << exitCode
                   << (exitedNormally ? "" : "(crashed)");

    if (m_cancelRequested || (exitedNormally && exitCode == kExitCancelled)) {
        abortQueue(tr("Cancelled."));
        return;
    }

    switch (m_state) {
    case State::SettingUp: {
        if (exitedNormally && exitCode == kExitOk) {
            appendLog(tr("The STEM Creator is set up."));
            QString enginePython = m_resultPath;
            if (isExecutableFile(enginePython)) {
                // Replace a previously chosen interpreter that didn't work
                m_pConfig->set(kPythonPathKey, ConfigValue(enginePython));
            } else {
                enginePython = resolveEnginePython();
            }
            if (!m_currentJob || enginePython.isEmpty()) {
                startNextJob();
                return;
            }
            startCreating(enginePython);
            return;
        }
        const QString reason = m_lastError.isEmpty()
                ? tr("The setup failed (exit code %1). See details.").arg(exitCode)
                : m_lastError;
        QMessageBox::warning(dialogParent(),
                tr("STEM Creator Setup"),
                tr("The STEM Creator could not be set up.") +
                        QStringLiteral("\n\n") + reason);
        abortQueue(reason);
        return;
    }
    case State::Creating: {
        VERIFY_OR_DEBUG_ASSERT(m_currentJob) {
            startNextJob();
            return;
        }
        if (exitedNormally && exitCode == kExitOk &&
                QFileInfo::exists(m_currentJob->outputPath)) {
            if (importStemFile(m_currentJob->outputPath)) {
                ++m_createdCount;
                appendLog(tr("Created %1 and added it to the %2 crate.")
                                .arg(QDir::toNativeSeparators(m_currentJob->outputPath),
                                        kStemsCrateName));
            } else {
                m_failures.append(QStringLiteral("%1: %2").arg(
                        m_currentJob->displayName, m_lastError));
            }
        } else if (exitedNormally && exitCode == kExitMissingPythonPackages) {
            // The Python environment is incomplete: offer to (re)run the setup
            // once, then retry this song.
            if (!m_setupAttempted && askForEngine(m_lastError)) {
                return;
            }
            abortQueue(m_lastError);
            return;
        } else if (exitedNormally && exitCode == kExitMissingTools) {
            QMessageBox::warning(dialogParent(),
                    tr("Create STEM"),
                    tr("ffmpeg and MP4Box are needed to create STEM files.") +
                            QStringLiteral("\n\n") +
                            tr("Install them by running this in the Terminal app:") +
                            QStringLiteral("\n\n    brew install ffmpeg gpac"));
            abortQueue(m_lastError);
            return;
        } else {
            const QString reason = m_lastError.isEmpty()
                    ? tr("failed (exit code %1), see details").arg(exitCode)
                    : m_lastError;
            m_failures.append(QStringLiteral("%1: %2").arg(m_currentJob->displayName, reason));
        }
        startNextJob();
        return;
    }
    case State::Idle:
    case State::WaitingForUser:
        return;
    }
}

void StemCreator::slotProcessErrorOccurred(QProcess::ProcessError error) {
    kLogger.warning() << "Engine process error" << error << m_pProcess->errorString();
    if (error != QProcess::FailedToStart) {
        // All other errors are followed by finished()
        return;
    }
    const QString reason = tr("Could not start %1: %2")
                                   .arg(QDir::toNativeSeparators(m_pProcess->program()),
                                           m_pProcess->errorString());
    appendLog(reason);
    if (m_state == State::Creating && !m_setupAttempted && askForEngine(reason)) {
        return;
    }
    abortQueue(reason);
}

void StemCreator::slotCancel() {
    m_queue.clear();
    if (m_pProcess->state() == QProcess::NotRunning) {
        abortQueue(tr("Cancelled."));
        return;
    }
    m_cancelRequested = true;
    dialog()->setStatus(tr("Cancelling ..."));
    // Ask the engine to stop so it can clean up its temporary files...
    m_pProcess->terminate();
    // ...and force it if it doesn't react.
    const int generation = m_processGeneration;
    QTimer::singleShot(kTerminateTimeoutMillis, this, [this, generation]() {
        if (generation == m_processGeneration &&
                m_pProcess->state() != QProcess::NotRunning) {
            m_pProcess->kill();
        }
    });
}

void StemCreator::finishQueue() {
    m_state = State::Idle;
    m_currentJob.reset();

    DlgStemCreator* pDialog = dialog();
    pDialog->setBusy(false);
    pDialog->setQueueInfo(QString());

    if (m_failures.isEmpty()) {
        pDialog->setTitle(m_createdCount == 1
                        ? tr("STEM created")
                        : tr("%1 STEM files created").arg(m_createdCount));
        pDialog->setStatus(tr("Find it in the \"%1\" crate.").arg(kStemsCrateName));
        return;
    }

    pDialog->setTitle(tr("%1 created, %2 failed").arg(m_createdCount).arg(m_failures.size()));
    pDialog->setStatus(m_failures.join(QChar('\n')));
    for (const auto& failure : std::as_const(m_failures)) {
        appendLog(tr("Failed: %1").arg(failure));
    }
    showDialog();
}

void StemCreator::abortQueue(const QString& reason) {
    m_queue.clear();
    m_currentJob.reset();
    m_state = State::Idle;
    m_cancelRequested = false;

    DlgStemCreator* pDialog = dialog();
    pDialog->setBusy(false);
    pDialog->setQueueInfo(QString());
    pDialog->setTitle(m_createdCount > 0
                    ? tr("Stopped after creating %1 STEM file(s)").arg(m_createdCount)
                    : tr("STEM creation stopped"));
    pDialog->setStatus(reason);
    appendLog(reason);
}

bool StemCreator::askForEngine(const QString& problem) {
    // While the question is open, new requests (e.g. from a controller) only
    // join the queue instead of starting another batch.
    m_state = State::WaitingForUser;

    QMessageBox box(dialogParent());
    box.setIcon(QMessageBox::Question);
    box.setWindowTitle(tr("STEM Creator Setup"));
    box.setText(problem);
    box.setInformativeText(
            tr("Mixxx can set it up for you now. This downloads the Demucs AI and "
               "PyTorch (about 1 GB) into:\n%1\n\n"
               "Needs Python 3.10 or newer, plus ffmpeg and MP4Box "
               "(brew install ffmpeg gpac).\n\n"
               "If you already have a Python with Demucs installed, choose it "
               "instead.")
                    .arg(QDir::toNativeSeparators(defaultVenvDir())));
    QPushButton* pSetupButton = box.addButton(tr("Set Up Now"), QMessageBox::AcceptRole);
    QPushButton* pChooseButton = box.addButton(tr("Choose Python ..."), QMessageBox::ActionRole);
    box.addButton(QMessageBox::Cancel);
    box.setDefaultButton(pSetupButton);
    box.exec();

    if (box.clickedButton() == pSetupButton) {
        const QString basePython = findBasePython();
        if (basePython.isEmpty()) {
            QMessageBox::warning(dialogParent(),
                    tr("STEM Creator Setup"),
                    tr("Python 3.10 or newer was not found.\n\n"
                       "Install it from python.org or with Homebrew "
                       "(brew install python), then try again."));
            return false;
        }
        startSetup(basePython);
        return true;
    }
    if (box.clickedButton() == pChooseButton) {
        // Tip: press Cmd+Shift+. in the macOS file dialog to show hidden
        // folders like .venv
        const QString pythonPath = QFileDialog::getOpenFileName(dialogParent(),
                tr("Choose a Python interpreter that has Demucs installed"),
                QDir::homePath());
        if (pythonPath.isEmpty()) {
            return false;
        }
        m_pConfig->set(kPythonPathKey, ConfigValue(pythonPath));
        // A new interpreter deserves a new chance to offer the setup.
        m_setupAttempted = false;
        if (!m_currentJob) {
            startNextJob();
            return true;
        }
        startCreating(pythonPath);
        return true;
    }
    return false;
}

bool StemCreator::importStemFile(const QString& stemFilePath) {
    if (!m_pTrackCollectionManager) {
        m_lastError = tr("The library is not available.");
        return false;
    }
    const TrackPointer pTrack = m_pTrackCollectionManager->getOrAddTrack(
            TrackRef::fromFilePath(stemFilePath));
    if (!pTrack || !pTrack->getId().isValid()) {
        m_lastError = tr("Could not add %1 to the library.")
                              .arg(QDir::toNativeSeparators(stemFilePath));
        kLogger.warning() << m_lastError;
        return false;
    }
    const TrackId trackId = pTrack->getId();
    // Show it again if a previous STEM file with this name was hidden
    m_pTrackCollectionManager->unhideTracks({trackId});
    if (!addToStemsCrate(trackId)) {
        m_lastError = tr("Could not add the STEM file to the %1 crate.").arg(kStemsCrateName);
        return false;
    }
    emit stemTrackAdded(trackId);
    return true;
}

bool StemCreator::addToStemsCrate(TrackId trackId) {
    TrackCollection* pCollection = m_pTrackCollectionManager->internalCollection();
    VERIFY_OR_DEBUG_ASSERT(pCollection) {
        return false;
    }
    Crate crate;
    CrateId crateId;
    if (pCollection->crates().readCrateByName(kStemsCrateName, &crate)) {
        crateId = crate.getId();
    } else {
        crate.setName(kStemsCrateName);
        if (!pCollection->insertCrate(crate, &crateId)) {
            kLogger.warning() << "Failed to create the crate" << kStemsCrateName;
            return false;
        }
        kLogger.info() << "Created the crate" << kStemsCrateName;
    }
    return pCollection->addCrateTracks(crateId, QList<TrackId>{trackId});
}

void StemCreator::appendLog(const QString& text) {
    dialog()->appendLog(text);
}

void StemCreator::updateQueueInfo() {
    const auto waiting = m_queue.size();
    dialog()->setQueueInfo(waiting > 0
                    ? tr("%1 more song(s) waiting").arg(waiting)
                    : QString());
}

DlgStemCreator* StemCreator::dialog() {
    if (!m_pDialog) {
        m_pDialog = new DlgStemCreator(findMainWindow());
        connect(m_pDialog,
                &DlgStemCreator::cancelRequested,
                this,
                &StemCreator::slotCancel);
    }
    return m_pDialog;
}

void StemCreator::showDialog() {
    DlgStemCreator* pDialog = dialog();
    pDialog->show();
    pDialog->raise();
}

QWidget* StemCreator::dialogParent() {
    if (m_pDialog && m_pDialog->isVisible()) {
        return m_pDialog;
    }
    return findMainWindow();
}

QString StemCreator::resolveEnginePython() const {
    const QString configured = m_pConfig->getValueString(kPythonPathKey).trimmed();
    if (isExecutableFile(configured)) {
        return configured;
    }
    const QString fromEnvironment = qEnvironmentVariable(kPythonOverrideEnvVar).trimmed();
    if (isExecutableFile(fromEnvironment)) {
        return fromEnvironment;
    }
    const QString venvPython = defaultVenvPython();
    if (isExecutableFile(venvPython)) {
        return venvPython;
    }
    return QString();
}

QString StemCreator::defaultVenvDir() const {
    return QDir(m_pConfig->getSettingsPath()).filePath(kVenvRelativePath);
}

QString StemCreator::defaultVenvPython() const {
#ifdef Q_OS_WIN
    return QDir(defaultVenvDir()).filePath(QStringLiteral("Scripts/python.exe"));
#else
    return QDir(defaultVenvDir()).filePath(QStringLiteral("bin/python3"));
#endif
}

QString StemCreator::findBasePython() const {
    QStringList candidates;
#ifdef Q_OS_WIN
    candidates.append(QStandardPaths::findExecutable(QStringLiteral("python")));
#else
    candidates.append(QStringLiteral("/opt/homebrew/bin/python3"));
    candidates.append(QStringLiteral("/usr/local/bin/python3"));
    candidates.append(QStringLiteral(
            "/Library/Frameworks/Python.framework/Versions/Current/bin/python3"));
    candidates.append(QStandardPaths::findExecutable(QStringLiteral("python3")));
    candidates.append(QStandardPaths::findExecutable(
            QStringLiteral("python3"), kExtraSearchPaths));
    candidates.append(QStringLiteral("/usr/bin/python3"));
#endif
    candidates.removeAll(QString());
    candidates.removeDuplicates();

    for (const auto& candidate : std::as_const(candidates)) {
        if (!isExecutableFile(candidate)) {
            continue;
        }
        QProcess probe;
        probe.setProcessEnvironment(processEnvironment());
        probe.start(candidate,
                {QStringLiteral("-c"),
                        QStringLiteral("import sys; sys.exit(0 if "
                                       "sys.version_info >= (3, 10) else 1)")});
        if (probe.waitForFinished(15000) &&
                probe.exitStatus() == QProcess::NormalExit &&
                probe.exitCode() == 0) {
            kLogger.info() << "Using" << candidate << "for the STEM Creator setup";
            return candidate;
        }
        kLogger.info() << "Skipping" << candidate << "(not Python 3.10+)";
    }
    return QString();
}

QString StemCreator::scriptPath() const {
    return QDir(m_pConfig->getResourcePath()).filePath(kScriptRelativePath);
}

QString StemCreator::outputPathFor(const QString& sourcePath) const {
    const QFileInfo sourceInfo(sourcePath);
    QString directory = m_pConfig->getValueString(kOutputDirectoryKey).trimmed();
    if (directory.isEmpty()) {
        // Default: right next to the original song
        directory = sourceInfo.absolutePath();
        if (!QFileInfo(directory).isWritable()) {
            directory = QDir(QStandardPaths::writableLocation(
                                     QStandardPaths::MusicLocation))
                                .filePath(kStemsCrateName);
        }
    }
    return QDir(directory).filePath(sourceInfo.completeBaseName() + kStemFileSuffix);
}

QProcessEnvironment StemCreator::processEnvironment() const {
    QProcessEnvironment environment = QProcessEnvironment::systemEnvironment();
    QStringList path = environment.value(QStringLiteral("PATH"))
                               .split(QDir::listSeparator(), Qt::SkipEmptyParts);
    for (const auto& extraPath : kExtraSearchPaths) {
        if (!path.contains(extraPath) && QFileInfo(extraPath).isDir()) {
            path.append(extraPath);
        }
    }
    environment.insert(QStringLiteral("PATH"), path.join(QDir::listSeparator()));
    environment.insert(QStringLiteral("PYTHONUNBUFFERED"), QStringLiteral("1"));
    environment.insert(QStringLiteral("PYTHONIOENCODING"), QStringLiteral("utf-8"));
    // Let PyTorch use the CPU for the few operations the Apple GPU can't do.
    environment.insert(QStringLiteral("PYTORCH_ENABLE_MPS_FALLBACK"), QStringLiteral("1"));
    // Don't let a Python setup from elsewhere interfere with the engine.
    environment.remove(QStringLiteral("PYTHONHOME"));
    environment.remove(QStringLiteral("PYTHONPATH"));
    return environment;
}

// [AI-generated end]
