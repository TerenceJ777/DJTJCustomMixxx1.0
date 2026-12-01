// [AI-generated begin] This file was written by an AI agent (Claude Code)
#include "controllers/midi/midiclockoutput.h"

#include <CoreFoundation/CoreFoundation.h>
#include <CoreMIDI/CoreMIDI.h>
#include <mach/mach_time.h>
#include <pthread.h>

#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <algorithm>
#include <chrono>
#include <cmath>
#include <vector>

#include "control/controlobject.h"
#include "control/controlpotmeter.h"
#include "control/controlpushbutton.h"
#include "control/pollingcontrolproxy.h"
#include "moc_midiclockoutput.cpp"
#include "util/logger.h"

// MIDIPacketList / MIDISend are deprecated in favour of the MIDI 2.0
// MIDIEventList API, but remain fully functional and are far simpler for
// sending single system real-time bytes.
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wdeprecated-declarations"

const QString MidiClockOutput::kGroup = QStringLiteral("[MidiClock]");
const ConfigKey MidiClockOutput::kOutputsConfigKey =
        ConfigKey(QStringLiteral("[MidiClock]"), QStringLiteral("outputs"));

namespace {

const mixxx::Logger kLogger("MidiClockOutput");

const QString kInternalClockGroup = QStringLiteral("[InternalClock]");
const QString kAppGroup = QStringLiteral("[App]");

constexpr Byte kMidiTimingClock = 0xF8;
constexpr Byte kMidiStart = 0xFA;
constexpr Byte kMidiStop = 0xFC;

constexpr int kTicksPerBeat = 24;

constexpr double kNanosPerMilli = 1e6;
constexpr double kNanosPerMinute = 60e9;

/// How far ahead ticks are handed to CoreMIDI. CoreMIDI delivers them at
/// their exact timestamp, so this only needs to cover thread wake-up jitter.
constexpr double kLookaheadNs = 8 * kNanosPerMilli;
constexpr auto kLoopPeriod = std::chrono::microseconds(1000);
/// How often destinations are looked up again (handles hot-plugging).
constexpr double kResolveIntervalNs = 1000 * kNanosPerMilli;

constexpr double kMinBpm = 20.0;
constexpr double kMaxBpm = 400.0;
constexpr double kDefaultBpm = 120.0;

/// Phase errors larger than this (in beats) are corrected immediately
/// instead of by gently bending the tempo.
constexpr double kHardResyncBeats = 0.15;
/// Maximum relative tempo deviation used for gentle phase correction.
constexpr double kMaxSoftCorrection = 0.03;
/// Tempo correction per beat of phase error. 1.0 corrects an error within
/// roughly one beat.
constexpr double kCorrectionGain = 1.0;
/// Exponential smoothing factor for phase error samples (callback jitter).
constexpr double kErrorSmoothing = 0.2;
/// Spacing of catch-up ticks after a hard resync where the clock was behind.
constexpr double kBurstSpacingNs = 2 * kNanosPerMilli;
/// Minimum spacing between any two ticks.
constexpr double kMinTickGapNs = 1 * kNanosPerMilli;
/// MIDI Start is sent this long before the first clock tick of the beat.
constexpr double kStartLeadNs = 1 * kNanosPerMilli;

/// Wraps to [0, 1)
inline double wrapUnit(double x) {
    return x - std::floor(x);
}

/// Wraps to [-0.5, 0.5)
inline double wrapHalf(double x) {
    return x - std::floor(x + 0.5);
}

class HostClock {
  public:
    HostClock() {
        mach_timebase_info(&m_timebase);
    }
    double nowNs() const {
        return toNs(mach_absolute_time());
    }
    double toNs(uint64_t hostTime) const {
        return static_cast<double>(hostTime) * m_timebase.numer / m_timebase.denom;
    }
    MIDITimeStamp toHostTime(double ns) const {
        if (ns <= 0) {
            return 0;
        }
        return static_cast<MIDITimeStamp>(ns * m_timebase.denom / m_timebase.numer);
    }

  private:
    mach_timebase_info_data_t m_timebase;
};

QString endpointDisplayName(MIDIEndpointRef endpoint) {
    CFStringRef cfName = nullptr;
    if (MIDIObjectGetStringProperty(endpoint, kMIDIPropertyDisplayName, &cfName) != noErr ||
            !cfName) {
        if (MIDIObjectGetStringProperty(endpoint, kMIDIPropertyName, &cfName) != noErr ||
                !cfName) {
            return QString();
        }
    }
    QString name = QString::fromCFString(cfName);
    CFRelease(cfName);
    return name;
}

struct ResolvedDestination {
    MIDIEndpointRef endpoint;
    bool sendTransport;
};

/// State of the clock generator. Only touched by the clock thread.
struct ClockState {
    bool locked = false;
    /// Index (0..23) of the next tick that has not been handed to CoreMIDI
    /// yet. Index 0 falls exactly on the beat.
    int nextIndex = 0;
    /// Host time (ns) of that tick.
    double nextTickNs = 0.0;
    double lastSentNs = 0.0;
    double bpm = kDefaultBpm;
    /// Smoothed phase error in beats, positive = clock is behind.
    double smoothedError = 0.0;
    /// Relative tempo correction, positive = clock runs faster.
    double correction = 0.0;
    /// Catch-up ticks still to be sent after a hard resync.
    int burstRemaining = 0;
    double postBurstNs = 0.0;
    double lastBeatDistance = -1.0;

    double beatNs() const {
        return kNanosPerMinute / bpm;
    }
    double baseTickNs() const {
        return beatNs() / kTicksPerBeat;
    }
    double tickNs() const {
        return baseTickNs() * (1.0 - correction);
    }
    /// Phase (in beats, [0, 1)) that the clock emits at host time t.
    double phaseAt(double t) const {
        const double ticks = nextIndex - (nextTickNs - t) / tickNs();
        return wrapUnit(ticks / kTicksPerBeat);
    }

    void resetCorrection() {
        smoothedError = 0.0;
        correction = 0.0;
    }

    /// Fresh start without regard to previously sent ticks.
    void relock(double nowNs, double phaseNow) {
        resetCorrection();
        burstRemaining = 0;
        const double p = wrapUnit(phaseNow) * kTicksPerBeat;
        const int k = static_cast<int>(std::floor(p)) + 1;
        nextIndex = k % kTicksPerBeat;
        nextTickNs = std::max(nowNs + (k - p) * baseTickNs(), lastSentNs + kMinTickGapNs);
        locked = true;
    }

    /// Jump to a new phase while keeping the tick count consistent, so a
    /// receiver that counts ticks stays aligned to the beat: if the clock is
    /// behind, the missing ticks are sent as a quick burst, if it is ahead,
    /// ticks are held back.
    void retime(double nowNs, double phaseNow) {
        resetCorrection();
        const double p = wrapUnit(phaseNow) * kTicksPerBeat;
        double delta = p - nextIndex;
        // Wrap into [-12, 12)
        delta -= kTicksPerBeat * std::floor((delta + kTicksPerBeat / 2.0) / kTicksPerBeat);
        if (delta >= 0) {
            const int overdue = static_cast<int>(std::floor(delta)) + 1;
            burstRemaining = overdue;
            nextTickNs = std::max(nowNs, lastSentNs + kBurstSpacingNs);
            postBurstNs = nowNs + (overdue - delta) * baseTickNs();
        } else {
            burstRemaining = 0;
            nextTickNs = std::max(nowNs - delta * baseTickNs(), lastSentNs + kMinTickGapNs);
        }
    }
};

} // namespace

struct MidiClockOutput::Impl {
    HostClock clock;
    MIDIClientRef client = 0;
    MIDIPortRef port = 0;

    void send(const std::vector<ResolvedDestination>& destinations,
            Byte status,
            double timeNs,
            bool transportOnly) const {
        if (!port) {
            return;
        }
        Byte buffer[64];
        auto* pPacketList = reinterpret_cast<MIDIPacketList*>(buffer);
        MIDIPacket* pPacket = MIDIPacketListInit(pPacketList);
        pPacket = MIDIPacketListAdd(pPacketList,
                sizeof(buffer),
                pPacket,
                clock.toHostTime(timeNs),
                1,
                &status);
        if (!pPacket) {
            return;
        }
        for (const auto& destination : destinations) {
            if (transportOnly && !destination.sendTransport) {
                continue;
            }
            MIDISend(port, destination.endpoint, pPacketList);
        }
    }
};

MidiClockOutput::MidiClockOutput(UserSettingsPointer pConfig)
        : m_pConfig(pConfig),
          m_pImpl(std::make_unique<Impl>()),
          m_outputsDirty(true),
          m_startRequested(false),
          m_stopRequested(false),
          m_transportRunning(false),
          m_running(true) {
    m_pEnabled = std::make_unique<ControlPushButton>(ConfigKey(kGroup, "enabled"), true);
    m_pEnabled->setButtonMode(mixxx::control::ButtonMode::Toggle);

    m_pSource = std::make_unique<ControlObject>(
            ConfigKey(kGroup, "source"), true, false, true, 0.0);

    m_pOffsetMs = std::make_unique<ControlPotmeter>(
            ConfigKey(kGroup, "offset_ms"), -250.0, 250.0, false, true, false, true, 0.0);

    m_pStart = std::make_unique<ControlPushButton>(ConfigKey(kGroup, "start"));
    connect(m_pStart.get(),
            &ControlObject::valueChanged,
            this,
            [this](double value) {
                if (value > 0) {
                    m_startRequested = true;
                }
            },
            Qt::DirectConnection);

    m_pStop = std::make_unique<ControlPushButton>(ConfigKey(kGroup, "stop"));
    connect(m_pStop.get(),
            &ControlObject::valueChanged,
            this,
            [this](double value) {
                if (value > 0) {
                    m_stopRequested = true;
                }
            },
            Qt::DirectConnection);

    m_pTransportToggle = std::make_unique<ControlPushButton>(
            ConfigKey(kGroup, "transport_toggle"));
    connect(m_pTransportToggle.get(),
            &ControlObject::valueChanged,
            this,
            [this](double value) {
                if (value <= 0) {
                    return;
                }
                if (m_transportRunning || m_startRequested) {
                    m_startRequested = false;
                    m_stopRequested = true;
                } else {
                    m_startRequested = true;
                }
            },
            Qt::DirectConnection);

    m_pTransportRunning = std::make_unique<ControlObject>(
            ConfigKey(kGroup, "transport_running"));
    m_pTransportRunning->setReadOnly();

    m_pReloadOutputs = std::make_unique<ControlPushButton>(ConfigKey(kGroup, "reload_outputs"));
    connect(m_pReloadOutputs.get(),
            &ControlObject::valueChanged,
            this,
            [this](double value) {
                if (value > 0) {
                    reloadOutputs();
                }
            },
            Qt::DirectConnection);

    reloadOutputs();

    // Create the CoreMIDI client on the main thread so that it is attached to
    // a thread with a run loop. MIDISend() itself is thread safe.
    OSStatus status = MIDIClientCreate(
            CFSTR("Mixxx MIDI Clock"), nullptr, nullptr, &m_pImpl->client);
    if (status != noErr) {
        kLogger.warning() << "MIDIClientCreate failed with status" << status;
    } else {
        status = MIDIOutputPortCreate(
                m_pImpl->client, CFSTR("Mixxx MIDI Clock Out"), &m_pImpl->port);
        if (status != noErr) {
            kLogger.warning() << "MIDIOutputPortCreate failed with status" << status;
            m_pImpl->port = 0;
        }
    }

    m_thread = std::thread(&MidiClockOutput::run, this);
}

MidiClockOutput::~MidiClockOutput() {
    m_running = false;
    if (m_thread.joinable()) {
        m_thread.join();
    }
    if (m_pImpl->port) {
        MIDIPortDispose(m_pImpl->port);
    }
    if (m_pImpl->client) {
        MIDIClientDispose(m_pImpl->client);
    }
}

// static
QStringList MidiClockOutput::availableDestinations() {
    QStringList names;
    const ItemCount count = MIDIGetNumberOfDestinations();
    for (ItemCount i = 0; i < count; ++i) {
        const QString name = endpointDisplayName(MIDIGetDestination(i));
        if (!name.isEmpty() && !names.contains(name)) {
            names.append(name);
        }
    }
    return names;
}

// static
QList<MidiClockOutput::OutputConfig> MidiClockOutput::readOutputs(
        const UserSettingsPointer& pConfig) {
    QList<OutputConfig> outputs;
    const QString json = pConfig->getValueString(kOutputsConfigKey);
    const QJsonArray array = QJsonDocument::fromJson(json.toUtf8()).array();
    for (const auto& value : array) {
        const QJsonObject object = value.toObject();
        OutputConfig output;
        output.name = object.value(QStringLiteral("name")).toString();
        output.sendTransport = object.value(QStringLiteral("transport")).toBool();
        if (!output.name.isEmpty()) {
            outputs.append(output);
        }
    }
    return outputs;
}

// static
void MidiClockOutput::writeOutputs(const UserSettingsPointer& pConfig,
        const QList<OutputConfig>& outputs) {
    QJsonArray array;
    for (const auto& output : outputs) {
        QJsonObject object;
        object.insert(QStringLiteral("name"), output.name);
        object.insert(QStringLiteral("transport"), output.sendTransport);
        array.append(object);
    }
    pConfig->setValue(kOutputsConfigKey,
            QString::fromUtf8(QJsonDocument(array).toJson(QJsonDocument::Compact)));
}

void MidiClockOutput::reloadOutputs() {
    QList<OutputConfig> outputs = readOutputs(m_pConfig);
    {
        std::lock_guard<std::mutex> lock(m_outputsMutex);
        m_outputs = std::move(outputs);
    }
    m_outputsDirty = true;
}

void MidiClockOutput::run() {
    pthread_setname_np("MidiClockOutput");
    pthread_set_qos_class_self_np(QOS_CLASS_USER_INTERACTIVE, 0);

    const HostClock& clock = m_pImpl->clock;

    PollingControlProxy outputLatencyMs(kAppGroup,
            QStringLiteral("output_latency_ms"),
            ControlFlag::AllowMissingOrInvalid);

    int boundSource = -1;
    std::unique_ptr<PollingControlProxy> pBpm;
    std::unique_ptr<PollingControlProxy> pBeatDistance;
    std::unique_ptr<PollingControlProxy> pPlay;

    std::vector<ResolvedDestination> destinations;
    QList<OutputConfig> outputs;
    double lastResolveNs = -kResolveIntervalNs;

    ClockState state;
    bool wasEnabled = false;

    auto setTransportRunning = [this](bool running) {
        m_transportRunning = running;
        m_pTransportRunning->forceSet(running ? 1.0 : 0.0);
    };

    while (m_running) {
        std::this_thread::sleep_for(kLoopPeriod);
        const double nowNs = clock.nowNs();

        // (Re-)resolve destinations by name. Cheap, and handles devices that
        // are plugged in after Mixxx was started.
        if (m_outputsDirty.exchange(false) || nowNs - lastResolveNs >= kResolveIntervalNs) {
            {
                std::lock_guard<std::mutex> lock(m_outputsMutex);
                outputs = m_outputs;
            }
            std::vector<ResolvedDestination> resolved;
            const ItemCount count = MIDIGetNumberOfDestinations();
            for (ItemCount i = 0; i < count; ++i) {
                const MIDIEndpointRef endpoint = MIDIGetDestination(i);
                const QString name = endpointDisplayName(endpoint);
                for (const auto& output : std::as_const(outputs)) {
                    if (output.name == name) {
                        resolved.push_back({endpoint, output.sendTransport});
                        break;
                    }
                }
            }
            if (resolved.size() != destinations.size()) {
                kLogger.info() << "Sending MIDI clock to" << resolved.size()
                               << "of" << outputs.size() << "configured destination(s)";
            }
            destinations = std::move(resolved);
            lastResolveNs = nowNs;
        }

        const bool enabled = m_pEnabled->toBool();
        if (!enabled) {
            if (wasEnabled && m_transportRunning) {
                m_pImpl->send(destinations, kMidiStop, nowNs, true);
                setTransportRunning(false);
            }
            m_startRequested = false;
            m_stopRequested = false;
            state.locked = false;
            wasEnabled = false;
            continue;
        }
        wasEnabled = true;

        // Bind the source controls.
        const int source = std::clamp(
                static_cast<int>(std::lround(m_pSource->get())), 0, kMaxDeckSource);
        if (source != boundSource) {
            const QString group = source == 0
                    ? kInternalClockGroup
                    : QStringLiteral("[Channel%1]").arg(source);
            pBpm = std::make_unique<PollingControlProxy>(
                    group, QStringLiteral("bpm"), ControlFlag::AllowMissingOrInvalid);
            pBeatDistance = std::make_unique<PollingControlProxy>(
                    group, QStringLiteral("beat_distance"), ControlFlag::AllowMissingOrInvalid);
            pPlay = source == 0
                    ? nullptr
                    : std::make_unique<PollingControlProxy>(group,
                              QStringLiteral("play"),
                              ControlFlag::AllowMissingOrInvalid);
            boundSource = source;
            state.locked = false;
            kLogger.info() << "MIDI clock follows" << group;
        }

        const double bpm = pBpm->get();
        if (bpm >= kMinBpm && bpm <= kMaxBpm) {
            state.bpm = bpm;
        }
        const double beatNs = state.beatNs();

        // The beat distance published at the end of an audio callback becomes
        // audible roughly two buffers later. The user offset trims the rest
        // (driver latency, MIDI and the external device itself).
        const double latencyNs =
                (2.0 * std::max(0.0, outputLatencyMs.get()) + m_pOffsetMs->get()) *
                kNanosPerMilli;

        const double beatDistance = pBeatDistance->get();
        const bool sourceRunning = !pPlay || pPlay->get() > 0.0;
        const bool newSample = beatDistance != state.lastBeatDistance &&
                beatDistance >= 0.0 && beatDistance <= 1.0;
        // Phase the clock should be emitting right now.
        const double targetPhaseNow = beatDistance - latencyNs / beatNs;

        if (!state.locked) {
            state.relock(nowNs, targetPhaseNow);
            state.lastBeatDistance = beatDistance;
        } else if (newSample) {
            state.lastBeatDistance = beatDistance;
            if (sourceRunning && state.burstRemaining == 0) {
                const double error = wrapHalf(
                        beatDistance - state.phaseAt(nowNs + latencyNs));
                if (std::fabs(error) > kHardResyncBeats) {
                    state.retime(nowNs, targetPhaseNow);
                } else {
                    state.smoothedError += kErrorSmoothing * (error - state.smoothedError);
                    state.correction = std::clamp(kCorrectionGain * state.smoothedError,
                            -kMaxSoftCorrection,
                            kMaxSoftCorrection);
                }
            }
        }

        if (m_stopRequested.exchange(false)) {
            m_pImpl->send(destinations, kMidiStop, nowNs, true);
            setTransportRunning(false);
            m_startRequested = false;
        }

        // Hand all ticks within the lookahead window to CoreMIDI.
        while (state.nextTickNs <= nowNs + kLookaheadNs) {
            const double tickTimeNs = std::max(state.nextTickNs, nowNs);
            if (state.nextIndex == 0 && state.burstRemaining == 0 &&
                    m_startRequested.exchange(false)) {
                // The first clock after Start marks the beginning of the beat.
                m_pImpl->send(destinations,
                        kMidiStart,
                        std::max(tickTimeNs - kStartLeadNs, nowNs),
                        true);
                setTransportRunning(true);
            }
            m_pImpl->send(destinations, kMidiTimingClock, tickTimeNs, false);
            state.lastSentNs = tickTimeNs;
            state.nextIndex = (state.nextIndex + 1) % kTicksPerBeat;
            if (state.burstRemaining > 0) {
                --state.burstRemaining;
                state.nextTickNs = tickTimeNs + kBurstSpacingNs;
                if (state.burstRemaining == 0) {
                    state.nextTickNs = std::max(state.nextTickNs, state.postBurstNs);
                }
            } else {
                state.nextTickNs = tickTimeNs + state.tickNs();
            }
        }
    }

    if (m_transportRunning) {
        m_pImpl->send(destinations, kMidiStop, clock.nowNs(), true);
        m_transportRunning = false;
    }
}

#pragma clang diagnostic pop
// [AI-generated end]
