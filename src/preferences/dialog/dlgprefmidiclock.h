// [AI-generated begin] This file was written by an AI agent (Claude Code)
#pragma once

#include <QStringList>

#include "control/pollingcontrolproxy.h"
#include "preferences/dialog/dlgpreferencepage.h"
#include "preferences/usersettings.h"

class QCheckBox;
class QComboBox;
class QSpinBox;
class QTableWidget;

/// Preferences page for MidiClockOutput: enable, clock source, offset and
/// the CoreMIDI destinations that receive clock (and optionally Start/Stop).
class DlgPrefMidiClock : public DlgPreferencePage {
    Q_OBJECT
  public:
    DlgPrefMidiClock(QWidget* pParent, UserSettingsPointer pConfig);

  public slots:
    void slotUpdate() override;
    void slotApply() override;
    void slotResetToDefaults() override;

  private slots:
    void slotRefreshDestinations();

  private:
    struct Row {
        QString name;
        bool clock;
        bool transport;
    };
    void populateTable(const QList<Row>& rows);
    QList<Row> rowsFromTable() const;

    UserSettingsPointer m_pConfig;

    PollingControlProxy m_enabled;
    PollingControlProxy m_source;
    PollingControlProxy m_offsetMs;
    PollingControlProxy m_start;
    PollingControlProxy m_stop;
    PollingControlProxy m_reloadOutputs;

    QCheckBox* m_pEnabledCheckBox;
    QComboBox* m_pSourceComboBox;
    QSpinBox* m_pOffsetSpinBox;
    QTableWidget* m_pTable;
};
// [AI-generated end]
