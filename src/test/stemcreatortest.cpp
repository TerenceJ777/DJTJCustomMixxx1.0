// [AI-generated begin] This file was written by an AI agent (Claude Code)
// at the request of the repository owner (see AGENTS.md).
#include <gtest/gtest.h>

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QSignalSpy>
#include <QTemporaryDir>

#include "library/stemcreator/stemcreator.h"
#include "library/trackset/crate/crate.h"
#include "sources/soundsourceproxy.h"
#include "test/librarytest.h"
#include "track/track.h"

namespace {

// Creating a STEM file runs the Demucs AI from a Python environment, which
// is not available on CI. The tests only run if one is found: either set
// MIXXX_STEM_PYTHON, or press "Create STEM" in Mixxx once and let it run the
// one-time setup.
QString findEnginePython() {
    const QString fromEnvironment = qEnvironmentVariable("MIXXX_STEM_PYTHON");
    if (QFileInfo(fromEnvironment).isExecutable()) {
        return fromEnvironment;
    }
#ifdef Q_OS_MACOS
    const QString venvPython = QDir::home().filePath(QStringLiteral(
            "Library/Application Support/Mixxx/stem_creator/venv/bin/python3"));
#else
    const QString venvPython = QDir::home().filePath(
            QStringLiteral(".mixxx/stem_creator/venv/bin/python3"));
#endif
    if (QFileInfo(venvPython).isExecutable()) {
        return venvPython;
    }
    return QString();
}

constexpr int kTimeoutMillis = 10 * 60 * 1000;

class StemCreatorTest : public LibraryTest {
  protected:
    void SetUp() override {
        m_enginePython = findEnginePython();
        if (m_enginePython.isEmpty()) {
            GTEST_SKIP() << "No STEM Creator Python environment available";
        }
        // SoundSource providers are registered by LibraryTest
        ASSERT_TRUE(m_musicDir.isValid());
        config()->set(ConfigKey("[StemCreator]", "PythonPath"),
                ConfigValue(m_enginePython));
    }

    QString copyTestSong(const QString& fileName) {
        const QString path = QDir(m_musicDir.path()).filePath(fileName);
        EXPECT_TRUE(QFile::copy(
                getTestDir().filePath(QStringLiteral("stems/stem01/sin_mainmix.wav")),
                path));
        return path;
    }

    QList<TrackId> stemsCrateTracks() const {
        Crate crate;
        if (!internalCollection()->crates().readCrateByName(
                    StemCreator::kStemsCrateName, &crate)) {
            return {};
        }
        QList<TrackId> trackIds;
        auto result = internalCollection()->crates().selectCrateTracksSorted(crate.getId());
        while (result.next()) {
            trackIds.append(result.trackId());
        }
        return trackIds;
    }

    QString m_enginePython;
    QTemporaryDir m_musicDir;
};

TEST_F(StemCreatorTest, CreatesOneStemFileAndAddsItToTheStemsCrate) {
    const QString sourcePath = copyTestSong(QStringLiteral("Test Song.wav"));
    EXPECT_TRUE(stemsCrateTracks().isEmpty());

    StemCreator stemCreator(nullptr, config(), trackCollectionManager());
    QSignalSpy addedSpy(&stemCreator, &StemCreator::stemTrackAdded);
    stemCreator.createStems({TrackRef::fromFilePath(sourcePath)});
    ASSERT_TRUE(addedSpy.wait(kTimeoutMillis));
    ASSERT_EQ(addedSpy.count(), 1);

    // Only a single .stem.mp4 is written, next to the original song. No
    // separate drums/bass/melody/vocals files are left behind.
    EXPECT_EQ(QDir(m_musicDir.path()).entryList(QDir::Files | QDir::NoDotAndDotDot, QDir::Name),
            QStringList({QStringLiteral("Test Song.stem.mp4"),
                    QStringLiteral("Test Song.wav")}));

    // The STEM file is in the library and in the STEMS crate
    const TrackId trackId = addedSpy.first().first().value<TrackId>();
    ASSERT_TRUE(trackId.isValid());
    EXPECT_EQ(stemsCrateTracks(), QList<TrackId>{trackId});

    // ...and Mixxx can play it as a STEM file with our 4 named stems
    const TrackPointer pTrack = trackCollectionManager()->getTrackById(trackId);
    ASSERT_TRUE(pTrack);
    EXPECT_TRUE(pTrack->getLocation().endsWith(QStringLiteral("Test Song.stem.mp4")));
    mixxx::AudioSource::OpenParams params;
    params.setChannelCount(mixxx::audio::ChannelCount(2));
    ASSERT_NE(SoundSourceProxy(pTrack).openAudioSource(params), nullptr);
    const auto stemInfo = pTrack->getStemInfo();
    ASSERT_EQ(stemInfo.size(), 4);
    EXPECT_EQ(stemInfo.at(0).getLabel(), QStringLiteral("Drums"));
    EXPECT_EQ(stemInfo.at(1).getLabel(), QStringLiteral("Bass"));
    EXPECT_EQ(stemInfo.at(2).getLabel(), QStringLiteral("Melody"));
    EXPECT_EQ(stemInfo.at(3).getLabel(), QStringLiteral("Vocals"));
}

TEST_F(StemCreatorTest, ReusesAnExistingStemFile) {
    const QString sourcePath = copyTestSong(QStringLiteral("Another Song.wav"));

    StemCreator stemCreator(nullptr, config(), trackCollectionManager());
    QSignalSpy addedSpy(&stemCreator, &StemCreator::stemTrackAdded);
    stemCreator.createStems({TrackRef::fromFilePath(sourcePath)});
    ASSERT_TRUE(addedSpy.wait(kTimeoutMillis));
    const QString stemPath = QDir(m_musicDir.path()).filePath(
            QStringLiteral("Another Song.stem.mp4"));
    const QDateTime created = QFileInfo(stemPath).lastModified();

    // Asking again doesn't run the AI again: the existing file is used
    // right away and stays in the crate only once.
    stemCreator.createStems({TrackRef::fromFilePath(sourcePath)});
    ASSERT_EQ(addedSpy.count(), 2);
    EXPECT_EQ(QFileInfo(stemPath).lastModified(), created);
    EXPECT_EQ(stemsCrateTracks().size(), 1);
}

} // namespace

// [AI-generated end]
