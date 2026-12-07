#pragma once

#include "AtlasSessionController.hpp"

#include <QCheckBox>
#include <QComboBox>
#include <QDoubleSpinBox>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QMainWindow>
#include <QProgressBar>
#include <QPushButton>
#include <QSlider>
#include <QSpinBox>
#include <QStackedWidget>
#include <QTableWidget>
#include <QTextEdit>
#include <QTimer>

namespace atlas::ui {

class AtlasMainWindow final : public QMainWindow {
    Q_OBJECT

public:
    explicit AtlasMainWindow(QWidget* parent = nullptr);
    ~AtlasMainWindow() override;

    AtlasSessionController& controller() noexcept { return controller_; }
    void selectWorkspace(int index);

private:
    QWidget* buildTopTransportBar();
    QWidget* buildHomeWorkspace();
    QWidget* buildRecordingWorkspace();
    QWidget* buildEditVideoWorkspace();
    QWidget* buildPianoRollWorkspace();
    QWidget* buildMixerWorkspace();
    QWidget* buildSmartSessionWorkspace();
    QWidget* buildPluginBrowserWorkspace();
    QWidget* buildExportWorkspace();
    QWidget* buildSystemWorkspace();

    void refreshAudioDeviceList();
    void refreshCameraDeviceList();
    void refreshMixerTable();
    void refreshFxInspector();
    void refreshPianoRollTable();
    void refreshSmartSessionTable();
    void refreshPluginTable();
    void refreshVideoPreview();
    void refreshSystemDiagnostics();
    void onTelemetryTick();

    AtlasSessionController controller_;

    QListWidget* navRail_{nullptr};
    QStackedWidget* workspaceStack_{nullptr};
    QTimer* uiTimer_{nullptr};

    // Transport bar widgets
    QPushButton* playBtn_{nullptr};
    QPushButton* stopBtn_{nullptr};
    QPushButton* recBtn_{nullptr};
    QPushButton* metroBtn_{nullptr};
    QPushButton* qualityModeBtn_{nullptr};
    QDoubleSpinBox* bpmSpin_{nullptr};
    QLabel* timecodeLabel_{nullptr};
    QLabel* telemetryLabel_{nullptr};
    QProgressBar* meterL_{nullptr};
    QProgressBar* meterR_{nullptr};

    // Recording workspace
    QComboBox* backendCombo_{nullptr};
    QComboBox* deviceCombo_{nullptr};
    QComboBox* srCombo_{nullptr};
    QComboBox* bufferCombo_{nullptr};
    QListWidget* cameraList_{nullptr};
    QLabel* audioStatusLabel_{nullptr};

    // Video edit workspace
    QLabel* videoPreviewLabel_{nullptr};
    QComboBox* aspectCombo_{nullptr};
    QComboBox* layoutCombo_{nullptr};
    QComboBox* proxyCombo_{nullptr};
    QSpinBox* videoSlotSpin_{nullptr};
    QDoubleSpinBox* exposureSpin_{nullptr};
    QDoubleSpinBox* contrastSpin_{nullptr};
    QDoubleSpinBox* satSpin_{nullptr};
    QDoubleSpinBox* avOffsetSpin_{nullptr};
    QDoubleSpinBox* avDriftSpin_{nullptr};

    // Piano Roll workspace
    QComboBox* midiTrackCombo_{nullptr};
    QTableWidget* pianoRollTable_{nullptr};
    QComboBox* quantizeCombo_{nullptr};

    // Mixer & JMC SIGNAL FX workspace
    QTableWidget* mixerTable_{nullptr};
    QComboBox* fxTrackCombo_{nullptr};
    QComboBox* fxSlotCombo_{nullptr};
    QCheckBox* fxBypassCheck_{nullptr};
    QSlider* fxParam0Slider_{nullptr};
    QSlider* fxParam1Slider_{nullptr};
    QSlider* fxParam2Slider_{nullptr};

    // Smart Session workspace
    QTableWidget* smartSessionTable_{nullptr};

    // VST3 Browser workspace
    QLineEdit* pluginSearchEdit_{nullptr};
    QCheckBox* pluginInstOnlyCheck_{nullptr};
    QComboBox* pluginTargetTrackCombo_{nullptr};
    QTableWidget* pluginTable_{nullptr};

    // Export workspace
    QComboBox* exportFormatCombo_{nullptr};
    QComboBox* exportFpsCombo_{nullptr};
    QSpinBox* exportDurationSpin_{nullptr};
    QLineEdit* exportPathEdit_{nullptr};
    QLabel* exportStatusLabel_{nullptr};

    // System workspace
    QTextEdit* systemDiagText_{nullptr};
};

} // namespace atlas::ui
