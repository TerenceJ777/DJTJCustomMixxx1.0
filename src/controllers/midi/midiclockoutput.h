// [AI-generated begin] This file was written by an AI agent (Claude Code)
#pragma once

#include <QList>
#include <QObject>
#include <QString>
#include <QStringList>
#include <atomic>
#include <memory>
#include <mutex>
#include <thread>

#include "preferences/usersettings.h"

class ControlObject;
class ControlPotmeter;
class ControlPushButton;

/// Sends MIDI Timing Clock (0xF8, 24 ticks per quarter note) to one or more
/// CoreMIDI destinations (e.g. a Behringer TD-3 over USB, or the IAC Driver
/// to feed Ableton Live), phase-locked to the Mixxx sync leader or a chosen
/// deck.
///
/// The clock runs continuously while enabled, so external sequencers can be
/// started from their own play button at any time. MIDI Start/Stop is only
/// sent to destinations that opt in, and only when requested via the
/// [MidiClock],start / stop / transport_toggle controls. Start is always
/// quantized to the next beat.
///
/// Timing: a dedicated high priority thread polls the source's bpm and
/// beat_distance controls, runs a small phase-locked loop and schedules each
/// tick ahead of time with an exact CoreMIDI host timestamp, so tick timing
/// does not depend on thread wake-up jitter.
///
/// Controls (group [MidiClock]):
///  - enabled           toggle, persistent
///  - source            0 = sync leader ([InternalClock]), 1..4 = deck, persistent
///  - offset_ms         clock offset in ms (-250..250), persistent. Positive
///                      values delay the clock.
///  - start / stop      send MIDI Start (on the next beat) / Stop to the
///                      destinations that have Start/Stop enabled
///  - transport_toggle  start if stopped, stop if running
///  - transport_running 1 while a Start has been sent and no Stop since
///  - reload_outputs    re-read the destination list from the config
class MidiClockOutput : public QObject {
    Q_OBJECT
  public:
    struct OutputConfig {
        QString name;
        bool sendTransport = false;
    };

    static const QString kGroup;
    static const ConfigKey kOutputsConfigKey;
    static constexpr int kMaxDeckSource = 4;

    explicit MidiClockOutput(UserSettingsPointer pConfig);
    ~MidiClockOutput() override;

    /// Display names of all CoreMIDI destinations currently present.
    static QStringList availableDestinations();
    static QList<OutputConfig> readOutputs(const UserSettingsPointer& pConfig);
    static void writeOutputs(const UserSettingsPointer& pConfig,
            const QList<OutputConfig>& outputs);

  private:
    struct Impl;

    void reloadOutputs();
    void run();

    UserSettingsPointer m_pConfig;

    std::unique_ptr<ControlPushButton> m_pEnabled;
    std::unique_ptr<ControlObject> m_pSource;
    std::unique_ptr<ControlPotmeter> m_pOffsetMs;
    std::unique_ptr<ControlPushButton> m_pStart;
    std::unique_ptr<ControlPushButton> m_pStop;
    std::unique_ptr<ControlPushButton> m_pTransportToggle;
    std::unique_ptr<ControlObject> m_pTransportRunning;
    std::unique_ptr<ControlPushButton> m_pReloadOutputs;

    std::unique_ptr<Impl> m_pImpl;

    std::mutex m_outputsMutex;
    QList<OutputConfig> m_outputs; // guarded by m_outputsMutex
    std::atomic<bool> m_outputsDirty;

    std::atomic<bool> m_startRequested;
    std::atomic<bool> m_stopRequested;
    std::atomic<bool> m_transportRunning;
    std::atomic<bool> m_running;
    std::thread m_thread;
};
// [AI-generated end]
