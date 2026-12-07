#pragma once

#include "AtlasSessionController.hpp"
#include "PianoRollCanvasWidget.hpp"
#include "TimelineArrangerWidget.hpp"

#include <QCheckBox>
#include <QComboBox>
#include <QDialog>
#include <QDoubleSpinBox>
#include <QFormLayout>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QMainWindow>
#include <QProgressBar>
#include <QPushButton>
#include <QScrollArea>
#include <QSlider>
#include <QSpinBox>
#include <QStackedWidget>
#include <QTableWidget>
#include <QTextEdit>
#include <QTimer>

#include <memory>
#include <vector>

namespace atlas::ui {

/// Safe native VST3 editor host dialog: guarantees `vst->closeEditor()` is called
/// in `closeEvent()` before the native HWND/X11 window handle is destroyed (CRIT-07).
class Vst3EditorDialog final : public QDialog {
    Q_OBJECT
public:
    Vst3EditorDialog(std::shared_ptr<vst3::Vst3PluginInstance> plugin, QWidget* parent = nullptr);
    ~Vst3EditorDialog() override;

protected:
    void closeEvent(QCloseEvent* event) override;

private:
    std::shared_ptr<vst3::Vst3PluginInstance> plugin_;
    QWidget* hostContainer_{nullptr};
};

class AtlasMainWindow final : public QMainWindow {
    Q_OBJECT

public:
    explicit AtlasMainWindow(QWidget* parent = nullptr);
    ~AtlasMainWindow() override;

    AtlasSessionController& controller() noexcept { return controller_; }
    void selectWorkspace(int index);

    // Public test-friendly accessors for real QtTest widget verification (HIGH-10)
    [[nodiscard]] TimelineArrangerWidget* timelineWidget() noexcept { return timelineWidget_; }
    [[nodiscard]] PianoRollCanvasWidget* pianoRollWidget() noexcept { return pianoRollWidget_; }
    [[nodiscard]] QComboBox* fxTrackCombo() noexcept { return fxTrackCombo_; }
    [[nodiscard]] QComboBox* fxSlotCombo() noexcept { return fxSlotCombo_; }
    [[nodiscard]] QCheckBox* fxBypassCheck() noexcept { return fxBypassCheck_; }
    [[nodiscard]] const std::vector<QSlider*>& fxParamSliders() const noexcept { return fxParamSliders_; }
    [[nodiscard]] QComboBox* timeSigCombo() noexcept { return timeSigCombo_; }
    [[nodiscard]] QDoubleSpinBox* bpmSpin() noexcept { return bpmSpin_; }
    [[nodiscard]] QPushButton* playButton() noexcept { return playBtn_; }
    [[nodiscard]] QPushButton* stopButton() noexcept { return stopBtn_; }
    [[nodiscard]] QCheckBox* exportRealTimeCheck() noexcept { return exportRealTimeCheck_; }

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
    void refreshMidiDeviceList();
    void refreshCameraDeviceList();
    void refreshMixerTable();
    void refreshBusRoutingTable();
    void refreshFxInspector();
    void refreshPianoRollView();
    void refreshSmartSessionTable();
    void refreshPluginTable();
    void refreshVideoInspector();
    void refreshVideoPreview();
    void refreshSystemDiagnostics();
    void refreshAllViews();
    void showAboutLicensesDialog();
    void onTelemetryTick();
    void onAutosaveTick();

    AtlasSessionController controller_;

    QListWidget* navRail_{nullptr};
    QStackedWidget* workspaceStack_{nullptr};
    QTimer* uiTimer_{nullptr};
    QTimer* autosaveTimer_{nullptr};
    std::string activeProjectPath_;
    bool exportInProgress_{false};

    // Transport bar widgets
    QPushButton* playBtn_{nullptr};
    QPushButton* stopBtn_{nullptr};
    QPushButton* recBtn_{nullptr};
    QComboBox* countInCombo_{nullptr};
    QPushButton* metroBtn_{nullptr};
    QPushButton* qualityModeBtn_{nullptr};
    QDoubleSpinBox* bpmSpin_{nullptr};
    QComboBox* timeSigCombo_{nullptr};
    QLabel* timecodeLabel_{nullptr};
    QLabel* telemetryLabel_{nullptr};
    QProgressBar* meterL_{nullptr};
    QProgressBar* meterR_{nullptr};

    // Recording & I/O workspace
    QComboBox* backendCombo_{nullptr};
    QComboBox* deviceCombo_{nullptr};
    QComboBox* outputDeviceCombo_{nullptr};
    QComboBox* srCombo_{nullptr};
    QComboBox* bufferCombo_{nullptr};
    QComboBox* midiInCombo_{nullptr};
    QComboBox* camSlotCombo_{nullptr};
    QComboBox* camDeviceCombo_{nullptr};
    QComboBox* camModeCombo_{nullptr};
    QCheckBox* camArmCheck_{nullptr};
    QListWidget* cameraList_{nullptr};
    QLabel* audioStatusLabel_{nullptr};

    // Edit / Timeline & Video CANVAS workspace
    TimelineArrangerWidget* timelineWidget_{nullptr};
    QLabel* videoPreviewLabel_{nullptr};
    QLabel* videoBackendBadge_{nullptr};
    QComboBox* aspectCombo_{nullptr};
    QComboBox* layoutCombo_{nullptr};
    QComboBox* proxyCombo_{nullptr};
    QSpinBox* videoSlotSpin_{nullptr};
    QDoubleSpinBox* posXSpin_{nullptr};
    QDoubleSpinBox* posYSpin_{nullptr};
    QDoubleSpinBox* scaleSpin_{nullptr};
    QComboBox* rotationCombo_{nullptr};
    QDoubleSpinBox* cropLSpin_{nullptr};
    QDoubleSpinBox* cropRSpin_{nullptr};
    QDoubleSpinBox* cropTSpin_{nullptr};
    QDoubleSpinBox* cropBSpin_{nullptr};
    QDoubleSpinBox* exposureSpin_{nullptr};
    QDoubleSpinBox* contrastSpin_{nullptr};
    QDoubleSpinBox* satSpin_{nullptr};
    QDoubleSpinBox* tempSpin_{nullptr};
    QDoubleSpinBox* brightSpin_{nullptr};
    QDoubleSpinBox* avOffsetSpin_{nullptr};
    QDoubleSpinBox* avDriftSpin_{nullptr};

    // Piano Roll workspace
    QComboBox* midiTrackCombo_{nullptr};
    QComboBox* quantizeCombo_{nullptr};
    PianoRollCanvasWidget* pianoRollWidget_{nullptr};

    // Mixer, Buses & Dynamic FX Inspector workspace
    QTableWidget* mixerTable_{nullptr};
    QTableWidget* busTable_{nullptr};
    QComboBox* masterOutCombo_{nullptr};
    QComboBox* metroOutCombo_{nullptr};
    QComboBox* fxTrackCombo_{nullptr};
    QComboBox* fxSlotCombo_{nullptr};
    QComboBox* fxPresetCombo_{nullptr};
    QCheckBox* fxBypassCheck_{nullptr};
    QWidget* fxParamsContainer_{nullptr};
    QFormLayout* fxParamsLayout_{nullptr};
    std::vector<QSlider*> fxParamSliders_;
    std::vector<QLabel*> fxParamValueLabels_;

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
    QDoubleSpinBox* exportStartSpin_{nullptr};
    QSpinBox* exportDurationSpin_{nullptr};
    QCheckBox* exportRealTimeCheck_{nullptr};
    QLineEdit* exportPathEdit_{nullptr};
    QPushButton* exportBtn_{nullptr};
    QProgressBar* exportProgressBar_{nullptr};
    QLabel* exportStatusLabel_{nullptr};

    // System workspace
    QTextEdit* systemDiagText_{nullptr};
};

} // namespace atlas::ui
