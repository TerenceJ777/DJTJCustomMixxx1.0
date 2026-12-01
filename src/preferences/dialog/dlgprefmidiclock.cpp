// [AI-generated begin] This file was written by an AI agent (Claude Code)
#include "preferences/dialog/dlgprefmidiclock.h"

#include <QCheckBox>
#include <QComboBox>
#include <QFormLayout>
#include <QGroupBox>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QLabel>
#include <QPushButton>
#include <QSpinBox>
#include <QTableWidget>
#include <QVBoxLayout>

#include "controllers/midi/midiclockoutput.h"
#include "moc_dlgprefmidiclock.cpp"

namespace {

enum Column {
    kColumnClock = 0,
    kColumnDevice = 1,
    kColumnTransport = 2,
};

bool isTd3(const QString& name) {
    return name.contains(QStringLiteral("TD-3"), Qt::CaseInsensitive);
}

QTableWidgetItem* makeCheckItem(bool checked) {
    auto* pItem = new QTableWidgetItem();
    pItem->setFlags(Qt::ItemIsUserCheckable | Qt::ItemIsEnabled);
    pItem->setCheckState(checked ? Qt::Checked : Qt::Unchecked);
    return pItem;
}

} // namespace

DlgPrefMidiClock::DlgPrefMidiClock(QWidget* pParent, UserSettingsPointer pConfig)
        : DlgPreferencePage(pParent),
          m_pConfig(pConfig),
          m_enabled(MidiClockOutput::kGroup,
                  QStringLiteral("enabled"),
                  ControlFlag::AllowMissingOrInvalid),
          m_source(MidiClockOutput::kGroup,
                  QStringLiteral("source"),
                  ControlFlag::AllowMissingOrInvalid),
          m_offsetMs(MidiClockOutput::kGroup,
                  QStringLiteral("offset_ms"),
                  ControlFlag::AllowMissingOrInvalid),
          m_start(MidiClockOutput::kGroup,
                  QStringLiteral("start"),
                  ControlFlag::AllowMissingOrInvalid),
          m_stop(MidiClockOutput::kGroup,
                  QStringLiteral("stop"),
                  ControlFlag::AllowMissingOrInvalid),
          m_reloadOutputs(MidiClockOutput::kGroup,
                  QStringLiteral("reload_outputs"),
                  ControlFlag::AllowMissingOrInvalid) {
    auto* pLayout = new QVBoxLayout(this);

    // Clock
    auto* pClockGroup = new QGroupBox(tr("MIDI Clock Output"), this);
    auto* pClockLayout = new QFormLayout(pClockGroup);

    m_pEnabledCheckBox = new QCheckBox(tr("Send MIDI clock (24 PPQN)"), pClockGroup);
    pClockLayout->addRow(m_pEnabledCheckBox);

    m_pSourceComboBox = new QComboBox(pClockGroup);
    m_pSourceComboBox->addItem(tr("Sync leader (Internal Clock)"), 0);
    for (int deck = 1; deck <= MidiClockOutput::kMaxDeckSource; ++deck) {
        m_pSourceComboBox->addItem(tr("Deck %1").arg(deck), deck);
    }
    pClockLayout->addRow(tr("Follow"), m_pSourceComboBox);

    m_pOffsetSpinBox = new QSpinBox(pClockGroup);
    m_pOffsetSpinBox->setRange(-250, 250);
    m_pOffsetSpinBox->setSuffix(tr(" ms"));
    pClockLayout->addRow(tr("Clock offset"), m_pOffsetSpinBox);

    auto* pClockHint = new QLabel(
            tr("The clock runs continuously while enabled and stays phase-locked "
               "to the beat. \"Sync leader\" follows whatever Sync Lock follows; "
               "with no deck synced it runs at the Internal Clock tempo. The audio "
               "buffer latency is compensated automatically. If the external "
               "device sounds late, use a negative offset; if it sounds early, "
               "use a positive one."),
            pClockGroup);
    pClockHint->setWordWrap(true);
    pClockLayout->addRow(pClockHint);
    pLayout->addWidget(pClockGroup);

    // Destinations
    auto* pDestGroup = new QGroupBox(tr("Destinations"), this);
    auto* pDestLayout = new QVBoxLayout(pDestGroup);

    m_pTable = new QTableWidget(0, 3, pDestGroup);
    m_pTable->setHorizontalHeaderLabels({tr("Clock"), tr("Device"), tr("Start/Stop")});
    m_pTable->verticalHeader()->hide();
    m_pTable->setSelectionMode(QAbstractItemView::NoSelection);
    m_pTable->setEditTriggers(QAbstractItemView::NoEditTriggers);
    m_pTable->horizontalHeader()->setSectionResizeMode(
            kColumnClock, QHeaderView::ResizeToContents);
    m_pTable->horizontalHeader()->setSectionResizeMode(kColumnDevice, QHeaderView::Stretch);
    m_pTable->horizontalHeader()->setSectionResizeMode(
            kColumnTransport, QHeaderView::ResizeToContents);
    m_pTable->setMinimumHeight(140);
    pDestLayout->addWidget(m_pTable);

    auto* pRefreshButton = new QPushButton(tr("Refresh device list"), pDestGroup);
    connect(pRefreshButton,
            &QPushButton::clicked,
            this,
            &DlgPrefMidiClock::slotRefreshDestinations);
    auto* pRefreshLayout = new QHBoxLayout();
    pRefreshLayout->addWidget(pRefreshButton);
    pRefreshLayout->addStretch();
    pDestLayout->addLayout(pRefreshLayout);

    auto* pDestHint = new QLabel(
            tr("Tick \"Start/Stop\" only for devices that should be started and "
               "stopped from Mixxx (e.g. Ableton Live via the IAC Driver). Leave "
               "it off for a TD-3 you start from its own RUN button. Devices "
               "plugged in later are picked up automatically. Do not also enable "
               "the same device under Controllers with a mapping that sends clock."),
            pDestGroup);
    pDestHint->setWordWrap(true);
    pDestLayout->addWidget(pDestHint);
    pLayout->addWidget(pDestGroup);

    // Transport
    auto* pTransportGroup = new QGroupBox(tr("Transport"), this);
    auto* pTransportLayout = new QVBoxLayout(pTransportGroup);
    auto* pButtonLayout = new QHBoxLayout();
    auto* pStartButton = new QPushButton(tr("Send Start (next beat)"), pTransportGroup);
    auto* pStopButton = new QPushButton(tr("Send Stop"), pTransportGroup);
    connect(pStartButton, &QPushButton::clicked, this, [this]() {
        m_start.set(1.0);
        m_start.set(0.0);
    });
    connect(pStopButton, &QPushButton::clicked, this, [this]() {
        m_stop.set(1.0);
        m_stop.set(0.0);
    });
    pButtonLayout->addWidget(pStartButton);
    pButtonLayout->addWidget(pStopButton);
    pButtonLayout->addStretch();
    pTransportLayout->addLayout(pButtonLayout);
    auto* pTransportHint = new QLabel(
            tr("Map these to a controller or keyboard key with the controls "
               "[MidiClock],start, [MidiClock],stop or [MidiClock],transport_toggle. "
               "Apply your settings first."),
            pTransportGroup);
    pTransportHint->setWordWrap(true);
    pTransportLayout->addWidget(pTransportHint);
    pLayout->addWidget(pTransportGroup);

    pLayout->addStretch();

    setScrollSafeGuardForAllInputWidgets(this);
    slotUpdate();
}

void DlgPrefMidiClock::slotUpdate() {
    m_pEnabledCheckBox->setChecked(m_enabled.toBool());
    const int sourceIndex = m_pSourceComboBox->findData(static_cast<int>(m_source.get()));
    m_pSourceComboBox->setCurrentIndex(sourceIndex >= 0 ? sourceIndex : 0);
    m_pOffsetSpinBox->setValue(static_cast<int>(std::lround(m_offsetMs.get())));

    const QStringList available = MidiClockOutput::availableDestinations();
    QList<Row> rows;
    if (!m_pConfig->exists(MidiClockOutput::kOutputsConfigKey)) {
        // First run: pre-select a connected TD-3.
        for (const auto& name : available) {
            rows.append({name, isTd3(name), false});
        }
    } else {
        const auto outputs = MidiClockOutput::readOutputs(m_pConfig);
        for (const auto& name : available) {
            Row row{name, false, false};
            for (const auto& output : outputs) {
                if (output.name == name) {
                    row.clock = true;
                    row.transport = output.sendTransport;
                    break;
                }
            }
            rows.append(row);
        }
        // Keep configured devices that are currently unplugged.
        for (const auto& output : outputs) {
            if (!available.contains(output.name)) {
                rows.append({output.name, true, output.sendTransport});
            }
        }
    }
    populateTable(rows);
}

void DlgPrefMidiClock::slotRefreshDestinations() {
    // Keep the current (unapplied) selection while refreshing.
    const QList<Row> current = rowsFromTable();
    const QStringList available = MidiClockOutput::availableDestinations();
    QList<Row> rows;
    for (const auto& name : available) {
        Row row{name, false, false};
        for (const auto& existing : current) {
            if (existing.name == name) {
                row = existing;
                break;
            }
        }
        rows.append(row);
    }
    for (const auto& existing : current) {
        if (existing.clock && !available.contains(existing.name)) {
            rows.append(existing);
        }
    }
    populateTable(rows);
}

void DlgPrefMidiClock::populateTable(const QList<Row>& rows) {
    const QStringList available = MidiClockOutput::availableDestinations();
    m_pTable->setRowCount(0);
    for (const auto& row : rows) {
        const int r = m_pTable->rowCount();
        m_pTable->insertRow(r);
        m_pTable->setItem(r, kColumnClock, makeCheckItem(row.clock));
        auto* pNameItem = new QTableWidgetItem(available.contains(row.name)
                        ? row.name
                        : tr("%1 (not connected)").arg(row.name));
        pNameItem->setData(Qt::UserRole, row.name);
        pNameItem->setFlags(Qt::ItemIsEnabled);
        m_pTable->setItem(r, kColumnDevice, pNameItem);
        m_pTable->setItem(r, kColumnTransport, makeCheckItem(row.transport));
    }
}

QList<DlgPrefMidiClock::Row> DlgPrefMidiClock::rowsFromTable() const {
    QList<Row> rows;
    for (int r = 0; r < m_pTable->rowCount(); ++r) {
        rows.append({m_pTable->item(r, kColumnDevice)->data(Qt::UserRole).toString(),
                m_pTable->item(r, kColumnClock)->checkState() == Qt::Checked,
                m_pTable->item(r, kColumnTransport)->checkState() == Qt::Checked});
    }
    return rows;
}

void DlgPrefMidiClock::slotApply() {
    QList<MidiClockOutput::OutputConfig> outputs;
    const auto rows = rowsFromTable();
    for (const auto& row : rows) {
        if (row.clock) {
            outputs.append({row.name, row.transport});
        }
    }
    MidiClockOutput::writeOutputs(m_pConfig, outputs);
    m_reloadOutputs.set(1.0);
    m_reloadOutputs.set(0.0);

    m_source.set(m_pSourceComboBox->currentData().toInt());
    m_offsetMs.set(m_pOffsetSpinBox->value());
    m_enabled.set(m_pEnabledCheckBox->isChecked() ? 1.0 : 0.0);
}

void DlgPrefMidiClock::slotResetToDefaults() {
    m_pEnabledCheckBox->setChecked(false);
    m_pSourceComboBox->setCurrentIndex(0);
    m_pOffsetSpinBox->setValue(0);
    QList<Row> rows;
    const QStringList available = MidiClockOutput::availableDestinations();
    for (const auto& name : available) {
        rows.append({name, isTd3(name), false});
    }
    populateTable(rows);
}
// [AI-generated end]
