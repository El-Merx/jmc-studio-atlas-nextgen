#include "AtlasMainWindow.hpp"

#include "atlas/core/platform_paths.hpp"

#include <QCloseEvent>
#include <QFileDialog>
#include <QGroupBox>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QImage>
#include <QMessageBox>
#include <QMetaObject>
#include <QPixmap>
#include <QSignalBlocker>
#include <QSplitter>
#include <QThread>
#include <QVBoxLayout>

#include <algorithm>
#include <cmath>
#include <filesystem>

namespace atlas::ui {

namespace {
const char* kDarkCanvasQss = R"(
QMainWindow, QWidget { background-color: #14161c; color: #e6eaf2; font-family: "Segoe UI", "Inter", sans-serif; font-size: 12px; }
QListWidget#navRail { background-color: #101218; border-right: 1px solid #262b38; font-size: 13px; padding: 6px; }
QListWidget#navRail::item { padding: 10px 12px; border-radius: 6px; margin-bottom: 3px; }
QListWidget#navRail::item:selected { background-color: #2563eb; color: #ffffff; font-weight: 600; }
QGroupBox { border: 1px solid #2a3040; border-radius: 6px; margin-top: 10px; padding-top: 12px; font-weight: 600; color: #9ab3d5; }
QGroupBox::title { subcontrol-origin: margin; left: 10px; padding: 0 6px; }
QPushButton { background-color: #222736; border: 1px solid #353d52; border-radius: 5px; padding: 5px 10px; color: #e6eaf2; }
QPushButton:hover { background-color: #2c3448; border-color: #4b5a7a; }
QPushButton:checked { background-color: #2563eb; border-color: #3b82f6; color: #ffffff; }
QPushButton#recBtn:checked { background-color: #dc2626; border-color: #ef4444; }
QComboBox, QSpinBox, QDoubleSpinBox, QLineEdit { background-color: #1b1f2b; border: 1px solid #32394c; border-radius: 4px; padding: 4px 6px; color: #eef2f8; }
QTableWidget { background-color: #181b24; gridline-color: #272c3a; border: 1px solid #2a3040; }
QHeaderView::section { background-color: #202533; color: #b8c7de; padding: 4px 6px; border: 1px solid #2a3040; }
QProgressBar { background-color: #1b1f2b; border: 1px solid #30374a; border-radius: 4px; text-align: center; }
QProgressBar::chunk { background-color: #22c55e; border-radius: 3px; }
)";

QStringList outputPairLabels() {
    return {"Out 1-2", "Out 3-4", "Out 5-6", "Out 7-8", "Out 9-10", "Out 11-12"};
}
} // namespace

// ============================================================================
// Vst3EditorDialog (CRIT-07: safe closeEditor() lifecycle)
// ============================================================================
Vst3EditorDialog::Vst3EditorDialog(std::shared_ptr<vst3::Vst3PluginInstance> plugin, QWidget* parent)
    : QDialog(parent), plugin_(std::move(plugin)) {
    setAttribute(Qt::WA_DeleteOnClose, true);
    setWindowTitle(plugin_ ? QString("VST3 Editor — %1").arg(QString::fromStdString(std::string(plugin_->name()))) : "VST3 Editor");
    resize(820, 560);
    auto* lay = new QVBoxLayout(this);
    lay->setContentsMargins(0, 0, 0, 0);
    hostContainer_ = new QWidget(this);
    hostContainer_->setAttribute(Qt::WA_NativeWindow, true);
    lay->addWidget(hostContainer_);
    if (plugin_) {
        plugin_->openEditor(reinterpret_cast<void*>(hostContainer_->winId()));
    }
}

Vst3EditorDialog::~Vst3EditorDialog() {
    if (plugin_) {
        plugin_->closeEditor();
    }
}

void Vst3EditorDialog::closeEvent(QCloseEvent* event) {
    if (plugin_) {
        plugin_->closeEditor();
    }
    QDialog::closeEvent(event);
}

// ============================================================================
// AtlasMainWindow
// ============================================================================
AtlasMainWindow::AtlasMainWindow(QWidget* parent) : QMainWindow(parent) {
    setWindowTitle("JMC Studio ATLAS NEXTGEN — Estación Profesional de Producción Musical y Audiovisual");
    resize(1380, 860);
    setStyleSheet(kDarkCanvasQss);

    auto* central = new QWidget(this);
    auto* rootLayout = new QVBoxLayout(central);
    rootLayout->setContentsMargins(6, 6, 6, 6);
    rootLayout->setSpacing(6);

    rootLayout->addWidget(buildTopTransportBar());

    auto* bodyLayout = new QHBoxLayout();
    bodyLayout->setSpacing(6);

    navRail_ = new QListWidget(central);
    navRail_->setObjectName("navRail");
    navRail_->setFixedWidth(185);
    navRail_->addItems({
        "1. Inicio / Proyecto",
        "2. Grabación & I/O",
        "3. Timeline & Video",
        "4. Piano Roll MIDI",
        "5. Mezclador & FX",
        "6. Smart Session",
        "7. Plugins VST3",
        "8. Exportar Master",
        "9. Sistema & Licencias"
    });
    navRail_->setCurrentRow(0);
    bodyLayout->addWidget(navRail_);

    workspaceStack_ = new QStackedWidget(central);
    workspaceStack_->addWidget(buildHomeWorkspace());
    workspaceStack_->addWidget(buildRecordingWorkspace());
    workspaceStack_->addWidget(buildEditVideoWorkspace());
    workspaceStack_->addWidget(buildPianoRollWorkspace());
    workspaceStack_->addWidget(buildMixerWorkspace());
    workspaceStack_->addWidget(buildSmartSessionWorkspace());
    workspaceStack_->addWidget(buildPluginBrowserWorkspace());
    workspaceStack_->addWidget(buildExportWorkspace());
    workspaceStack_->addWidget(buildSystemWorkspace());
    bodyLayout->addWidget(workspaceStack_, 1);

    rootLayout->addLayout(bodyLayout, 1);
    setCentralWidget(central);

    connect(navRail_, &QListWidget::currentRowChanged, this, &AtlasMainWindow::selectWorkspace);

    // 30 Hz UI telemetry, meters, device-health recovery, and video preview refresh
    uiTimer_ = new QTimer(this);
    connect(uiTimer_, &QTimer::timeout, this, &AtlasMainWindow::onTelemetryTick);
    uiTimer_->start(33);

    // 60 s rolling autosave timer (CRIT-03)
    autosaveTimer_ = new QTimer(this);
    connect(autosaveTimer_, &QTimer::timeout, this, &AtlasMainWindow::onAutosaveTick);
    autosaveTimer_->start(60000);

    refreshAudioDeviceList();
    refreshMidiDeviceList();
    refreshCameraDeviceList();
    refreshAllViews();
}

AtlasMainWindow::~AtlasMainWindow() {
    if (uiTimer_) uiTimer_->stop();
    if (autosaveTimer_) autosaveTimer_->stop();
}

void AtlasMainWindow::selectWorkspace(int index) {
    if (!workspaceStack_ || index < 0 || index >= workspaceStack_->count()) return;
    workspaceStack_->setCurrentIndex(index);
    if (navRail_ && navRail_->currentRow() != index) {
        QSignalBlocker b(navRail_);
        navRail_->setCurrentRow(index);
    }
    if (index == 2) {
        refreshVideoInspector();
        refreshVideoPreview();
        if (timelineWidget_) timelineWidget_->update();
    } else if (index == 3) {
        refreshPianoRollView();
    } else if (index == 4) {
        refreshMixerTable();
        refreshBusRoutingTable();
        refreshFxInspector();
    } else if (index == 5) {
        refreshSmartSessionTable();
    } else if (index == 8) {
        refreshSystemDiagnostics();
    }
}

QWidget* AtlasMainWindow::buildTopTransportBar() {
    auto* bar = new QWidget(this);
    auto* lay = new QHBoxLayout(bar);
    lay->setContentsMargins(4, 2, 4, 2);
    lay->setSpacing(6);

    playBtn_ = new QPushButton("▶ Play", bar);
    playBtn_->setCheckable(true);
    stopBtn_ = new QPushButton("■ Stop", bar);
    recBtn_ = new QPushButton("● Rec", bar);
    recBtn_->setObjectName("recBtn");
    recBtn_->setCheckable(true);

    countInCombo_ = new QComboBox(bar);
    countInCombo_->addItem("Sin Pre-cuenta", 0);
    countInCombo_->addItem("Pre-cuenta 1 compás", 1);
    countInCombo_->addItem("Pre-cuenta 2 compases", 2);

    metroBtn_ = new QPushButton("Click", bar);
    metroBtn_->setCheckable(true);

    bpmSpin_ = new QDoubleSpinBox(bar);
    bpmSpin_->setRange(20.0, 300.0);
    bpmSpin_->setValue(controller_.metadata().bpm);
    bpmSpin_->setSuffix(" BPM");

    auto* tapBtn = new QPushButton("Tap", bar);

    timeSigCombo_ = new QComboBox(bar);
    timeSigCombo_->addItems({"4/4", "3/4", "6/8", "5/4", "7/8"});

    qualityModeBtn_ = new QPushButton("Modo: High-Quality Mix", bar);
    qualityModeBtn_->setCheckable(true);

    timecodeLabel_ = new QLabel("1.1 | 00:00.000", bar);
    timecodeLabel_->setStyleSheet("font-family: monospace; font-weight: 700; color: #60a5fa; padding: 0 8px;");

    meterL_ = new QProgressBar(bar);
    meterL_->setRange(0, 100);
    meterL_->setFixedWidth(72);
    meterL_->setFormat("L");
    meterR_ = new QProgressBar(bar);
    meterR_->setRange(0, 100);
    meterR_->setFixedWidth(72);
    meterR_->setFormat("R");

    telemetryLabel_ = new QLabel("CPU 0% | RAM 0 MB | 0 XRuns", bar);
    telemetryLabel_->setStyleSheet("color: #94a3b8; font-size: 11px;");

    lay->addWidget(playBtn_);
    lay->addWidget(stopBtn_);
    lay->addWidget(recBtn_);
    lay->addWidget(countInCombo_);
    lay->addWidget(metroBtn_);
    lay->addWidget(bpmSpin_);
    lay->addWidget(tapBtn);
    lay->addWidget(timeSigCombo_);
    lay->addWidget(qualityModeBtn_);
    lay->addWidget(timecodeLabel_);
    lay->addWidget(meterL_);
    lay->addWidget(meterR_);
    lay->addWidget(telemetryLabel_, 1);

    connect(playBtn_, &QPushButton::clicked, this, [this]() {
        controller_.play();
        playBtn_->setChecked(true);
    });
    connect(stopBtn_, &QPushButton::clicked, this, [this]() {
        controller_.stop();
        playBtn_->setChecked(false);
        recBtn_->setChecked(false);
        refreshAllViews();
    });
    connect(recBtn_, &QPushButton::clicked, this, [this](bool checked) {
        if (checked) {
            const uint32_t bars = static_cast<uint32_t>(countInCombo_->currentData().toInt());
            if (!controller_.startRecording(bars)) {
                recBtn_->setChecked(false);
                if (audioStatusLabel_) audioStatusLabel_->setText(QString::fromStdString(controller_.lastError()));
            } else {
                playBtn_->setChecked(true);
            }
        } else {
            controller_.stopRecording();
            refreshAllViews();
        }
    });
    connect(metroBtn_, &QPushButton::toggled, this, [this](bool on) {
        controller_.setMetronomeEnabled(on);
    });
    connect(bpmSpin_, QOverload<double>::of(&QDoubleSpinBox::valueChanged), this, [this](double v) {
        controller_.setBpm(v);
    });
    connect(tapBtn, &QPushButton::clicked, this, [this]() {
        const double bpm = controller_.tapTempo();
        QSignalBlocker b(bpmSpin_);
        bpmSpin_->setValue(bpm);
    });
    connect(timeSigCombo_, &QComboBox::currentTextChanged, this, [this](const QString& txt) {
        const auto parts = txt.split('/');
        if (parts.size() == 2) {
            controller_.setTimeSignature(parts[0].toUInt(), parts[1].toUInt());
            if (timelineWidget_) timelineWidget_->update();
        }
    });
    connect(qualityModeBtn_, &QPushButton::toggled, this, [this](bool lowLat) {
        controller_.graph().setQualityMode(
            lowLat ? graph::ProcessingQualityMode::LowLatencyTracking
                   : graph::ProcessingQualityMode::HighQualityMix);
        qualityModeBtn_->setText(lowLat ? "Modo: Low-Latency Tracking" : "Modo: High-Quality Mix");
    });

    return bar;
}

QWidget* AtlasMainWindow::buildHomeWorkspace() {
    auto* page = new QWidget(this);
    auto* lay = new QVBoxLayout(page);

    auto* title = new QLabel("JMC Studio ATLAS NEXTGEN — Estación Integral de Audio y Video", page);
    title->setStyleSheet("font-size: 20px; font-weight: 700; color: #f8fafc;");
    lay->addWidget(title);

    auto* row = new QHBoxLayout();
    auto* newRefBtn = new QPushButton("Nueva Sesión de Referencia", page);
    auto* saveBtn = new QPushButton("Guardar Proyecto (.atlasproj)...", page);
    auto* loadBtn = new QPushButton("Abrir Proyecto (.atlasproj)...", page);
    auto* aboutBtn = new QPushButton("Acerca de / Licencias", page);
    row->addWidget(newRefBtn);
    row->addWidget(saveBtn);
    row->addWidget(loadBtn);
    row->addWidget(aboutBtn);
    row->addStretch(1);
    lay->addLayout(row);

    auto* info = new QLabel(
        "• Motor RT-safe (ASIO / WASAPI Shared & Exclusive / LoopbackSim) con canales físicos 1..12+ y recuperación automática.\n"
        "• Host VST3 3.8.1 comercial (IConnectionPoint, IComponentHandler, ProcessContext, IMidiMapping, PDC dinámico).\n"
        "• Motor de video nativo in-process (libav + D3D11 HLSL GPU compositor + decodificación persistente 8 slots).\n"
        "• Persistencia atómica JSON v2 (.atlasproj) con autoguardado cada 60 s y reporte de medios faltantes.", page);
    info->setStyleSheet("color: #cbd5e1; line-height: 1.5; padding: 8px;");
    lay->addWidget(info);
    lay->addStretch(1);

    connect(newRefBtn, &QPushButton::clicked, this, [this]() {
        controller_.createReferenceSession();
        refreshAllViews();
    });
    connect(saveBtn, &QPushButton::clicked, this, [this]() {
        const QString defPath = QString::fromStdString((core::paths::projectsDir() / "session.atlasproj").string());
        const QString path = QFileDialog::getSaveFileName(this, "Guardar Proyecto ATLAS", defPath, "ATLAS Project (*.atlasproj)");
        if (!path.isEmpty()) {
            activeProjectPath_ = path.toStdString();
            controller_.saveProject(activeProjectPath_);
        }
    });
    connect(loadBtn, &QPushButton::clicked, this, [this]() {
        const QString defDir = QString::fromStdString(core::paths::projectsDir().string());
        const QString path = QFileDialog::getOpenFileName(this, "Abrir Proyecto ATLAS", defDir, "ATLAS Project (*.atlasproj)");
        if (!path.isEmpty() && controller_.loadProject(path.toStdString())) {
            activeProjectPath_ = path.toStdString();
            refreshAllViews();
            const auto& rep = controller_.lastLoadReport();
            if (!rep.missingMedia.empty() || !rep.warnings.empty()) {
                QString msg;
                for (const auto& m : rep.missingMedia) msg += "Medio faltante: " + QString::fromStdString(m) + "\n";
                for (const auto& w : rep.warnings) msg += "Aviso: " + QString::fromStdString(w) + "\n";
                QMessageBox::warning(this, "Reporte de Carga de Proyecto", msg);
            }
        }
    });
    connect(aboutBtn, &QPushButton::clicked, this, &AtlasMainWindow::showAboutLicensesDialog);
    return page;
}

QWidget* AtlasMainWindow::buildRecordingWorkspace() {
    auto* page = new QWidget(this);
    auto* lay = new QVBoxLayout(page);

    auto* audioBox = new QGroupBox("Motor de Audio (ASIO / WASAPI / LoopbackSim) y MIDI Físico", page);
    auto* aGrid = new QFormLayout(audioBox);

    backendCombo_ = new QComboBox(audioBox);
    backendCombo_->addItem("ASIO (Baja Latencia)", "asio");
    backendCombo_->addItem("WASAPI Shared", "wasapi-shared");
    backendCombo_->addItem("WASAPI Exclusive", "wasapi-exclusive");
    backendCombo_->addItem("LoopbackSim (Verificación)", "loopback");

    deviceCombo_ = new QComboBox(audioBox);
    outputDeviceCombo_ = new QComboBox(audioBox);

    srCombo_ = new QComboBox(audioBox);
    srCombo_->addItems({"44100", "48000", "96000"});
    srCombo_->setCurrentText("48000");

    bufferCombo_ = new QComboBox(audioBox);
    bufferCombo_->addItem("64 muestras (Ultra baja latencia)", 64);
    bufferCombo_->addItem("128 muestras", 128);
    bufferCombo_->addItem("256 muestras (Recomendado inicial)", 256);
    bufferCombo_->addItem("512 muestras (Mezcla pesada)", 512);
    bufferCombo_->addItem("1024 muestras", 1024);
    bufferCombo_->setCurrentIndex(2);

    midiInCombo_ = new QComboBox(audioBox);

    auto* audioBtns = new QHBoxLayout();
    auto* openBtn = new QPushButton("Abrir Motor Audio", audioBox);
    auto* closeBtn = new QPushButton("Cerrar Motor", audioBox);
    auto* asioPanelBtn = new QPushButton("Panel ASIO", audioBox);
    auto* openMidiBtn = new QPushButton("Conectar MIDI", audioBox);
    audioBtns->addWidget(openBtn);
    audioBtns->addWidget(closeBtn);
    audioBtns->addWidget(asioPanelBtn);
    audioBtns->addWidget(openMidiBtn);
    audioBtns->addStretch(1);

    audioStatusLabel_ = new QLabel("Motor cerrado.", audioBox);

    aGrid->addRow("Driver:", backendCombo_);
    aGrid->addRow("Dispositivo Entrada / ASIO:", deviceCombo_);
    aGrid->addRow("Dispositivo Salida (WASAPI):", outputDeviceCombo_);
    aGrid->addRow("Sample Rate (Hz):", srCombo_);
    aGrid->addRow("Buffer (selección manual):", bufferCombo_);
    aGrid->addRow("Controlador MIDI Físico:", midiInCombo_);
    aGrid->addRow(audioBtns);
    aGrid->addRow("Estado:", audioStatusLabel_);
    lay->addWidget(audioBox);

    // Per-slot Camera & SCRCPY Capture Assignment (CRIT-01 + CRIT-04)
    auto* camBox = new QGroupBox("Cámaras Físicas, Virtuales (OBS) y Ventanas SCRCPY — Slots 1..8", page);
    auto* cLay = new QVBoxLayout(camBox);
    auto* cRow = new QHBoxLayout();

    camSlotCombo_ = new QComboBox(camBox);
    for (int i = 1; i <= 8; ++i) camSlotCombo_->addItem(QString("Slot Cámara %1").arg(i), i - 1);

    camDeviceCombo_ = new QComboBox(camBox);
    camModeCombo_ = new QComboBox(camBox);
    camModeCombo_->addItem("1920x1080 @ 30 fps", "1920x1080@30");
    camModeCombo_->addItem("1280x720 @ 30 fps", "1280x720@30");
    camModeCombo_->addItem("1280x720 @ 60 fps", "1280x720@60");
    camModeCombo_->addItem("640x360 @ 30 fps", "640x360@30");
    camModeCombo_->setCurrentIndex(1);

    camArmCheck_ = new QCheckBox("Armar Grabación Video (MP4)", camBox);
    auto* camRefreshBtn = new QPushButton("Refrescar Cámaras", camBox);
    auto* camOpenBtn = new QPushButton("Conectar en Slot", camBox);
    auto* camCloseBtn = new QPushButton("Desconectar Slot", camBox);

    cRow->addWidget(camSlotCombo_);
    cRow->addWidget(camDeviceCombo_, 1);
    cRow->addWidget(camModeCombo_);
    cRow->addWidget(camArmCheck_);
    cRow->addWidget(camRefreshBtn);
    cRow->addWidget(camOpenBtn);
    cRow->addWidget(camCloseBtn);
    cLay->addLayout(cRow);

    cameraList_ = new QListWidget(camBox);
    cameraList_->setMaximumHeight(140);
    cLay->addWidget(cameraList_);
    lay->addWidget(camBox);
    lay->addStretch(1);

    connect(backendCombo_, QOverload<int>::of(&QComboBox::currentIndexChanged), this, [this](int) {
        refreshAudioDeviceList();
    });
    connect(openBtn, &QPushButton::clicked, this, [this]() {
        const std::string key = backendCombo_->currentData().toString().toStdString();
        const std::string inId = deviceCombo_->currentData().toString().toStdString();
        const std::string outId = outputDeviceCombo_->currentData().toString().toStdString();
        const double sr = srCombo_->currentText().toDouble();
        const BufferSize buf = static_cast<BufferSize>(bufferCombo_->currentData().toUInt());
        const bool ok = controller_.openAudioEngine(key, inId, sr, buf, 0, 0, outId);
        audioStatusLabel_->setText(ok
            ? QString("Motor ACTIVO (%1) — %2 Hz, %3 muestras, %4 IN / %5 OUT")
                  .arg(QString::fromStdString(key))
                  .arg(controller_.metadata().sampleRate, 0, 'f', 0)
                  .arg(controller_.metadata().bufferSize)
                  .arg(controller_.activeInputChannels())
                  .arg(controller_.activeOutputChannels())
            : "Error al abrir el dispositivo de audio seleccionado.");
    });
    connect(closeBtn, &QPushButton::clicked, this, [this]() {
        controller_.closeAudioEngine();
        audioStatusLabel_->setText("Motor cerrado.");
    });
    connect(asioPanelBtn, &QPushButton::clicked, this, [this]() { controller_.openAsioControlPanel(); });
    connect(openMidiBtn, &QPushButton::clicked, this, [this]() {
        const std::string id = midiInCombo_->currentData().toString().toStdString();
        const bool ok = controller_.openMidiInput(id);
        audioStatusLabel_->setText(ok
            ? QString("MIDI conectado: %1").arg(midiInCombo_->currentText())
            : "No se pudo abrir la entrada MIDI seleccionada.");
    });
    connect(camRefreshBtn, &QPushButton::clicked, this, &AtlasMainWindow::refreshCameraDeviceList);
    connect(camSlotCombo_, QOverload<int>::of(&QComboBox::currentIndexChanged), this, [this](int idx) {
        if (idx >= 0) {
            QSignalBlocker b(camArmCheck_);
            camArmCheck_->setChecked(controller_.isVideoSlotRecordArmed(static_cast<uint32_t>(idx)));
        }
    });
    connect(camArmCheck_, &QCheckBox::toggled, this, [this](bool armed) {
        controller_.setVideoSlotRecordArmed(static_cast<uint32_t>(camSlotCombo_->currentIndex()), armed);
    });
    connect(camOpenBtn, &QPushButton::clicked, this, [this]() {
        const uint32_t slot = static_cast<uint32_t>(camSlotCombo_->currentIndex());
        const std::string devId = camDeviceCombo_->currentData().toString().toStdString();
        const QString mode = camModeCombo_->currentData().toString();
        uint32_t w = 1280, h = 720; double fps = 30.0;
        if (mode == "1920x1080@30") { w = 1920; h = 1080; fps = 30.0; }
        else if (mode == "1280x720@60") { w = 1280; h = 720; fps = 60.0; }
        else if (mode == "640x360@30") { w = 640; h = 360; fps = 30.0; }
        std::string err;
        if (controller_.openLiveCamera(slot, devId, w, h, fps, &err)) {
            controller_.setVideoSlotRecordArmed(slot, camArmCheck_->isChecked());
            audioStatusLabel_->setText(QString("Cámara conectada en Slot %1 (%2x%3 @ %4 fps)")
                .arg(slot + 1).arg(w).arg(h).arg(fps, 0, 'f', 0));
        } else {
            audioStatusLabel_->setText(QString::fromStdString(err));
        }
    });
    connect(camCloseBtn, &QPushButton::clicked, this, [this]() {
        controller_.closeLiveCamera(static_cast<uint32_t>(camSlotCombo_->currentIndex()));
    });

    return page;
}

QWidget* AtlasMainWindow::buildEditVideoWorkspace() {
    auto* page = new QWidget(this);
    auto* lay = new QVBoxLayout(page);

    auto* splitter = new QSplitter(Qt::Vertical, page);

    // Top: Multitrack Timeline Arranger (Audio waveforms + MIDI + Video + Automation)
    auto* tlBox = new QWidget(splitter);
    auto* tlLay = new QVBoxLayout(tlBox);
    tlLay->setContentsMargins(0, 0, 0, 0);
    auto* tlBar = new QHBoxLayout();
    auto* splitBtn = new QPushButton("Cortar Clip en Playhead (S)", tlBox);
    auto* zoomSlider = new QSlider(Qt::Horizontal, tlBox);
    zoomSlider->setRange(25, 400);
    zoomSlider->setValue(90);
    zoomSlider->setFixedWidth(140);
    tlBar->addWidget(new QLabel("Timeline Multipista (Shift+Click: Automatización Vol):", tlBox));
    tlBar->addStretch(1);
    tlBar->addWidget(splitBtn);
    tlBar->addWidget(new QLabel("Zoom:", tlBox));
    tlBar->addWidget(zoomSlider);
    tlLay->addLayout(tlBar);

    timelineWidget_ = new TimelineArrangerWidget(&controller_, tlBox);
    tlLay->addWidget(timelineWidget_, 1);
    splitter->addWidget(tlBox);

    // Bottom: Video CANVAS Viewport + Full Transform & Color Inspector (MED-03 + HIGH-01)
    auto* vidBox = new QWidget(splitter);
    auto* vidLay = new QHBoxLayout(vidBox);
    vidLay->setContentsMargins(0, 0, 0, 0);

    auto* previewCol = new QVBoxLayout();
    videoPreviewLabel_ = new QLabel("Sin señal de video (importa MP4 o conecta cámara)", vidBox);
    videoPreviewLabel_->setAlignment(Qt::AlignCenter);
    videoPreviewLabel_->setMinimumSize(420, 236);
    videoPreviewLabel_->setStyleSheet("background-color: #0b0d12; border: 1px solid #2b3244;");
    videoBackendBadge_ = new QLabel("Compositor: CPU/GPU", vidBox);
    videoBackendBadge_->setStyleSheet("color: #60a5fa; font-size: 11px;");
    previewCol->addWidget(videoPreviewLabel_, 1);
    previewCol->addWidget(videoBackendBadge_);
    vidLay->addLayout(previewCol, 2);

    auto* inspScroll = new QScrollArea(vidBox);
    inspScroll->setWidgetResizable(true);
    auto* inspWidget = new QWidget(inspScroll);
    auto* form = new QFormLayout(inspWidget);

    aspectCombo_ = new QComboBox(inspWidget);
    aspectCombo_->addItems({"16:9 Landscape", "9:16 Vertical", "1:1 Cuadrado", "4:5 Social"});
    layoutCombo_ = new QComboBox(inspWidget);
    layoutCombo_->addItems({"1 Cámara", "2 Cámaras (Split)", "4 Cámaras (Grid 2x2)", "6 Cámaras (Grid 3x2)", "8 Cámaras (Grid 4x2)"});
    layoutCombo_->setCurrentIndex(2);
    proxyCombo_ = new QComboBox(inspWidget);
    proxyCombo_->addItems({"Full 100%", "Half 50%", "Quarter 25%"});
    proxyCombo_->setCurrentIndex(2);

    videoSlotSpin_ = new QSpinBox(inspWidget);
    videoSlotSpin_->setRange(1, 8);
    auto* importVidBtn = new QPushButton("Importar Video (MP4/MOV)...", inspWidget);

    auto mkSpin = [&](double mn, double mx, double step, double val) {
        auto* s = new QDoubleSpinBox(inspWidget);
        s->setRange(mn, mx); s->setSingleStep(step); s->setDecimals(2); s->setValue(val);
        return s;
    };
    posXSpin_ = mkSpin(-1.0, 1.0, 0.05, 0.0);
    posYSpin_ = mkSpin(-1.0, 1.0, 0.05, 0.0);
    scaleSpin_ = mkSpin(0.25, 4.0, 0.05, 1.0);
    rotationCombo_ = new QComboBox(inspWidget);
    rotationCombo_->addItems({"0°", "90°", "180°", "270°"});
    cropLSpin_ = mkSpin(0.0, 0.45, 0.02, 0.0);
    cropRSpin_ = mkSpin(0.0, 0.45, 0.02, 0.0);
    cropTSpin_ = mkSpin(0.0, 0.45, 0.02, 0.0);
    cropBSpin_ = mkSpin(0.0, 0.45, 0.02, 0.0);
    exposureSpin_ = mkSpin(-2.0, 2.0, 0.1, 0.0);
    contrastSpin_ = mkSpin(0.2, 2.5, 0.05, 1.0);
    satSpin_ = mkSpin(0.0, 2.5, 0.05, 1.0);
    tempSpin_ = mkSpin(-1.0, 1.0, 0.05, 0.0);
    brightSpin_ = mkSpin(-0.5, 0.5, 0.05, 0.0);
    avOffsetSpin_ = mkSpin(-500.0, 500.0, 1.0, 0.0);
    avDriftSpin_ = mkSpin(-500.0, 500.0, 1.0, 0.0);

    form->addRow("Formato:", aspectCombo_);
    form->addRow("Plantilla:", layoutCombo_);
    form->addRow("Calidad Preview:", proxyCombo_);
    form->addRow("Slot Video (1..8):", videoSlotSpin_);
    form->addRow(importVidBtn);
    form->addRow("Posición X / Y:", posXSpin_);
    form->addRow("Posición Y:", posYSpin_);
    form->addRow("Escala:", scaleSpin_);
    form->addRow("Rotación:", rotationCombo_);
    form->addRow("Crop Izq / Der:", cropLSpin_);
    form->addRow("Crop Der:", cropRSpin_);
    form->addRow("Crop Sup / Inf:", cropTSpin_);
    form->addRow("Crop Inf:", cropBSpin_);
    form->addRow("Exposición:", exposureSpin_);
    form->addRow("Contraste:", contrastSpin_);
    form->addRow("Saturación:", satSpin_);
    form->addRow("Temperatura:", tempSpin_);
    form->addRow("Brillo:", brightSpin_);
    form->addRow("Sync Offset (ms):", avOffsetSpin_);
    form->addRow("Drift (ppm):", avDriftSpin_);

    inspScroll->setWidget(inspWidget);
    vidLay->addWidget(inspScroll, 1);
    splitter->addWidget(vidBox);
    splitter->setStretchFactor(0, 3);
    splitter->setStretchFactor(1, 2);
    lay->addWidget(splitter, 1);

    connect(splitBtn, &QPushButton::clicked, timelineWidget_, &TimelineArrangerWidget::splitClipAtPlayhead);
    connect(zoomSlider, &QSlider::valueChanged, this, [this](int v) { timelineWidget_->setPixelsPerSecond(v); });

    auto applyCanvas = [this]() {
        const auto aspect = static_cast<video::AspectRatioMode>(aspectCombo_->currentIndex());
        static const video::LayoutTemplate kTpls[5] = {
            video::LayoutTemplate::Grid_1, video::LayoutTemplate::Grid_2,
            video::LayoutTemplate::Grid_4, video::LayoutTemplate::Grid_6, video::LayoutTemplate::Grid_8
        };
        const auto tpl = kTpls[std::clamp(layoutCombo_->currentIndex(), 0, 4)];
        const auto qual = static_cast<video::PreviewQuality>(proxyCombo_->currentIndex());
        controller_.setVideoSettings(aspect, tpl, qual);
        refreshVideoPreview();
    };
    connect(aspectCombo_, QOverload<int>::of(&QComboBox::currentIndexChanged), this, applyCanvas);
    connect(layoutCombo_, QOverload<int>::of(&QComboBox::currentIndexChanged), this, applyCanvas);
    connect(proxyCombo_, QOverload<int>::of(&QComboBox::currentIndexChanged), this, applyCanvas);
    connect(videoSlotSpin_, QOverload<int>::of(&QSpinBox::valueChanged), this, [this](int) { refreshVideoInspector(); });

    auto applySlotProps = [this]() {
        const size_t s = static_cast<size_t>(std::max(0, videoSlotSpin_->value() - 1));
        if (s >= controller_.videoClips().size()) return;
        auto& vc = controller_.videoClips()[s];
        vc.transform.posX = static_cast<float>(posXSpin_->value());
        vc.transform.posY = static_cast<float>(posYSpin_->value());
        vc.transform.scale = static_cast<float>(scaleSpin_->value());
        vc.transform.rotationDegrees = rotationCombo_->currentIndex() * 90;
        vc.transform.cropLeft = static_cast<float>(cropLSpin_->value());
        vc.transform.cropRight = static_cast<float>(cropRSpin_->value());
        vc.transform.cropTop = static_cast<float>(cropTSpin_->value());
        vc.transform.cropBottom = static_cast<float>(cropBSpin_->value());
        vc.color.exposure = static_cast<float>(exposureSpin_->value());
        vc.color.contrast = static_cast<float>(contrastSpin_->value());
        vc.color.saturation = static_cast<float>(satSpin_->value());
        vc.color.temperature = static_cast<float>(tempSpin_->value());
        vc.color.brightness = static_cast<float>(brightSpin_->value());
        vc.calibration.offsetMs = avOffsetSpin_->value();
        vc.calibration.driftPpm = avDriftSpin_->value();
        refreshVideoPreview();
    };
    for (auto* sp : {posXSpin_, posYSpin_, scaleSpin_, cropLSpin_, cropRSpin_, cropTSpin_, cropBSpin_,
                     exposureSpin_, contrastSpin_, satSpin_, tempSpin_, brightSpin_, avOffsetSpin_, avDriftSpin_}) {
        connect(sp, QOverload<double>::of(&QDoubleSpinBox::valueChanged), this, applySlotProps);
    }
    connect(rotationCombo_, QOverload<int>::of(&QComboBox::currentIndexChanged), this, applySlotProps);

    connect(importVidBtn, &QPushButton::clicked, this, [this]() {
        const QString path = QFileDialog::getOpenFileName(this, "Importar Video", QString(), "Videos (*.mp4 *.mov *.mkv *.avi)");
        if (path.isEmpty()) return;
        const uint32_t slot = static_cast<uint32_t>(std::max(0, videoSlotSpin_->value() - 1));
        std::string err;
        if (!controller_.importVideoClip(slot, path.toStdString(), true, &err)) {
            QMessageBox::warning(this, "Error de Video", QString::fromStdString(err));
        } else {
            refreshVideoInspector();
            refreshVideoPreview();
            if (timelineWidget_) timelineWidget_->update();
        }
    });

    return page;
}

QWidget* AtlasMainWindow::buildPianoRollWorkspace() {
    auto* page = new QWidget(this);
    auto* lay = new QVBoxLayout(page);

    auto* top = new QHBoxLayout();
    midiTrackCombo_ = new QComboBox(page);
    quantizeCombo_ = new QComboBox(page);
    quantizeCombo_->addItem("1/4 (480 ticks)", 480);
    quantizeCombo_->addItem("1/8 (240 ticks)", 240);
    quantizeCombo_->addItem("1/16 (120 ticks)", 120);
    quantizeCombo_->setCurrentIndex(2);

    auto* quantBtn = new QPushButton("Cuantizar", page);
    auto* addNoteBtn = new QPushButton("+ Nota C4", page);
    auto* importSmfBtn = new QPushButton("Importar SMF (.mid)...", page);
    auto* exportSmfBtn = new QPushButton("Exportar SMF (.mid)...", page);

    top->addWidget(new QLabel("Pista MIDI:", page));
    top->addWidget(midiTrackCombo_);
    top->addWidget(new QLabel("Rejilla:", page));
    top->addWidget(quantizeCombo_);
    top->addWidget(quantBtn);
    top->addWidget(addNoteBtn);
    top->addWidget(importSmfBtn);
    top->addWidget(exportSmfBtn);
    top->addStretch(1);
    lay->addLayout(top);

    pianoRollWidget_ = new PianoRollCanvasWidget(&controller_, page);
    lay->addWidget(pianoRollWidget_, 1);

    connect(midiTrackCombo_, QOverload<int>::of(&QComboBox::currentIndexChanged), this, [this](int idx) {
        if (idx >= 0) pianoRollWidget_->setTrackIndex(static_cast<size_t>(midiTrackCombo_->currentData().toULongLong()));
    });
    connect(quantizeCombo_, QOverload<int>::of(&QComboBox::currentIndexChanged), this, [this](int) {
        pianoRollWidget_->setGridTicks(quantizeCombo_->currentData().toLongLong());
    });
    connect(quantBtn, &QPushButton::clicked, this, [this]() {
        controller_.quantizeTrackMidi(pianoRollWidget_->trackIndex(), quantizeCombo_->currentData().toLongLong(), 1.0);
        pianoRollWidget_->update();
    });
    connect(addNoteBtn, &QPushButton::clicked, this, [this]() {
        controller_.addMidiNote(pianoRollWidget_->trackIndex(), 0, 480, 60, 100, 0);
        pianoRollWidget_->update();
    });
    connect(importSmfBtn, &QPushButton::clicked, this, [this]() {
        const QString path = QFileDialog::getOpenFileName(this, "Importar MIDI (.mid)", QString(), "Standard MIDI (*.mid *.midi)");
        if (!path.isEmpty()) {
            controller_.importStandardMidiFile(pianoRollWidget_->trackIndex(), path.toStdString(), true);
            refreshAllViews();
        }
    });
    connect(exportSmfBtn, &QPushButton::clicked, this, [this]() {
        const size_t ti = pianoRollWidget_->trackIndex();
        if (ti >= controller_.graph().trackCount() || controller_.graph().track(ti).midiClips.empty()) return;
        const QString path = QFileDialog::getSaveFileName(this, "Exportar MIDI (.mid)", "track.mid", "Standard MIDI (*.mid)");
        if (!path.isEmpty()) {
            midi::SmfDocument doc;
            doc.ppq = controller_.graph().track(ti).midiClips.front().ppq;
            doc.tracks.push_back(controller_.graph().track(ti).midiClips.front());
            midi::writeStandardMidiFile(path.toStdString(), doc);
        }
    });

    return page;
}

QWidget* AtlasMainWindow::buildMixerWorkspace() {
    auto* page = new QWidget(this);
    auto* lay = new QVBoxLayout(page);

    auto* toolRow = new QHBoxLayout();
    auto* addAudioBtn = new QPushButton("+ Pista Audio", page);
    auto* addMidiBtn = new QPushButton("+ Pista MIDI", page);
    auto* addBackBtn = new QPushButton("+ Backing Track", page);
    auto* addBusBtn = new QPushButton("+ Bus Cue/Aux", page);
    auto* importAudioBtn = new QPushButton("Importar Audio / Stem (WAV/FLAC/MP3)...", page);
    toolRow->addWidget(addAudioBtn);
    toolRow->addWidget(addMidiBtn);
    toolRow->addWidget(addBackBtn);
    toolRow->addWidget(addBusBtn);
    toolRow->addWidget(importAudioBtn);
    toolRow->addStretch(1);
    lay->addLayout(toolRow);

    mixerTable_ = new QTableWidget(0, 8, page);
    mixerTable_->setHorizontalHeaderLabels({"Pista", "Ganancia", "Pan", "Mute", "Solo", "Rec", "Mon", "Entrada Física"});
    mixerTable_->horizontalHeader()->setSectionResizeMode(QHeaderView::Stretch);
    lay->addWidget(mixerTable_, 2);

    auto* lowerRow = new QHBoxLayout();

    // Left: Dynamic JMC SIGNAL FX & VST3 Inspector (CRIT-09 + CRIT-07 + QSignalBlocker)
    auto* fxBox = new QGroupBox("Inspector Dinámico JMC SIGNAL FX / VST3 / VSTi", page);
    auto* fxLay = new QVBoxLayout(fxBox);
    auto* fxTop = new QHBoxLayout();
    fxTrackCombo_ = new QComboBox(fxBox);
    fxSlotCombo_ = new QComboBox(fxBox);
    fxPresetCombo_ = new QComboBox(fxBox);
    fxBypassCheck_ = new QCheckBox("Bypass", fxBox);
    auto* openFxUiBtn = new QPushButton("Abrir UI VST3", fxBox);
    auto* openInstUiBtn = new QPushButton("Abrir UI VSTi", fxBox);
    fxTop->addWidget(fxTrackCombo_);
    fxTop->addWidget(fxSlotCombo_);
    fxTop->addWidget(fxPresetCombo_);
    fxTop->addWidget(fxBypassCheck_);
    fxTop->addWidget(openFxUiBtn);
    fxTop->addWidget(openInstUiBtn);
    fxLay->addLayout(fxTop);

    auto* fxScroll = new QScrollArea(fxBox);
    fxScroll->setWidgetResizable(true);
    fxParamsContainer_ = new QWidget(fxScroll);
    fxParamsLayout_ = new QFormLayout(fxParamsContainer_);
    fxScroll->setWidget(fxParamsContainer_);
    fxLay->addWidget(fxScroll, 1);
    lowerRow->addWidget(fxBox, 3);

    // Right: Buses & Master / Metronome Physical Output Routing (HIGH-07)
    auto* busBox = new QGroupBox("Buses y Salidas Físicas (Out 1..12)", page);
    auto* busLay = new QVBoxLayout(busBox);
    busTable_ = new QTableWidget(0, 3, busBox);
    busTable_->setHorizontalHeaderLabels({"Bus", "A Master", "Salida Física"});
    busTable_->horizontalHeader()->setSectionResizeMode(QHeaderView::Stretch);
    busLay->addWidget(busTable_, 1);

    auto* outForm = new QFormLayout();
    masterOutCombo_ = new QComboBox(busBox);
    masterOutCombo_->addItems(outputPairLabels());
    metroOutCombo_ = new QComboBox(busBox);
    metroOutCombo_->addItems(outputPairLabels());
    outForm->addRow("Salida Master:", masterOutCombo_);
    outForm->addRow("Salida Metrónomo:", metroOutCombo_);
    busLay->addLayout(outForm);
    lowerRow->addWidget(busBox, 2);

    lay->addLayout(lowerRow, 2);

    connect(addAudioBtn, &QPushButton::clicked, this, [this]() {
        controller_.addAudioTrack("Audio " + std::to_string(controller_.graph().trackCount() + 1), 0, 1);
        refreshAllViews();
    });
    connect(addMidiBtn, &QPushButton::clicked, this, [this]() {
        controller_.addMidiTrack("MIDI " + std::to_string(controller_.graph().trackCount() + 1));
        refreshAllViews();
    });
    connect(addBackBtn, &QPushButton::clicked, this, [this]() {
        controller_.addBackingTrack("Backing " + std::to_string(controller_.graph().trackCount() + 1));
        refreshAllViews();
    });
    connect(addBusBtn, &QPushButton::clicked, this, [this]() {
        controller_.addBus("Cue Bus " + std::to_string(controller_.graph().busCount() + 1), false, 2);
        refreshBusRoutingTable();
    });
    connect(importAudioBtn, &QPushButton::clicked, this, [this]() {
        const size_t ti = static_cast<size_t>(std::max(0, mixerTable_->currentRow()));
        if (ti >= controller_.graph().trackCount()) return;
        const QString path = QFileDialog::getOpenFileName(this, "Importar Audio / Stem", QString(), "Audio (*.wav *.flac *.mp3)");
        if (path.isEmpty()) return;
        std::string err;
        if (!controller_.importAudioFileToTrack(ti, path.toStdString(), 0, &err)) {
            QMessageBox::warning(this, "Error de Importación", QString::fromStdString(err));
        } else {
            if (timelineWidget_) timelineWidget_->update();
        }
    });
    connect(fxTrackCombo_, QOverload<int>::of(&QComboBox::currentIndexChanged), this, [this](int) { refreshFxInspector(); });
    connect(fxSlotCombo_, QOverload<int>::of(&QComboBox::currentIndexChanged), this, [this](int) { refreshFxInspector(); });
    connect(fxBypassCheck_, &QCheckBox::toggled, this, [this](bool bypass) {
        const size_t ti = static_cast<size_t>(std::max(0, fxTrackCombo_->currentIndex()));
        const size_t si = static_cast<size_t>(std::max(0, fxSlotCombo_->currentIndex()));
        if (ti < controller_.graph().trackCount() && si < controller_.graph().track(ti).inserts.size() &&
            controller_.graph().track(ti).inserts[si]) {
            controller_.graph().track(ti).inserts[si]->setBypassed(bypass);
        }
    });
    connect(fxPresetCombo_, &QComboBox::currentTextChanged, this, [this](const QString& preset) {
        const size_t ti = static_cast<size_t>(std::max(0, fxTrackCombo_->currentIndex()));
        const size_t si = static_cast<size_t>(std::max(0, fxSlotCombo_->currentIndex()));
        if (!preset.isEmpty() && ti < controller_.graph().trackCount() &&
            si < controller_.graph().track(ti).inserts.size() && controller_.graph().track(ti).inserts[si]) {
            auto* raw = controller_.graph().track(ti).inserts[si].get();
            const std::string pn = preset.toStdString();
            if (auto* p = dynamic_cast<dsp::ParametricEqProcessor*>(raw)) p->applyPreset(pn);
            else if (auto* p2 = dynamic_cast<dsp::CompressorProcessor*>(raw)) p2->applyPreset(pn);
            else if (auto* p3 = dynamic_cast<dsp::NoiseGateProcessor*>(raw)) p3->applyPreset(pn);
            else if (auto* p4 = dynamic_cast<dsp::DeEsserProcessor*>(raw)) p4->applyPreset(pn);
            else if (auto* p5 = dynamic_cast<dsp::DelayProcessor*>(raw)) p5->applyPreset(pn);
            else if (auto* p6 = dynamic_cast<dsp::ReverbProcessor*>(raw)) p6->applyPreset(pn);
            else if (auto* p7 = dynamic_cast<dsp::LimiterProcessor*>(raw)) p7->applyPreset(pn);
            refreshFxInspector();
        }
    });
    connect(openFxUiBtn, &QPushButton::clicked, this, [this]() {
        const size_t ti = static_cast<size_t>(std::max(0, fxTrackCombo_->currentIndex()));
        const size_t si = static_cast<size_t>(std::max(0, fxSlotCombo_->currentIndex()));
        if (ti < controller_.graph().trackCount() && si < controller_.graph().track(ti).inserts.size()) {
            if (auto vst = std::dynamic_pointer_cast<vst3::Vst3PluginInstance>(controller_.graph().track(ti).inserts[si])) {
                auto* dlg = new Vst3EditorDialog(vst, this);
                dlg->show();
            }
        }
    });
    connect(openInstUiBtn, &QPushButton::clicked, this, [this]() {
        const size_t ti = static_cast<size_t>(std::max(0, fxTrackCombo_->currentIndex()));
        if (ti < controller_.graph().trackCount()) {
            if (auto vst = std::dynamic_pointer_cast<vst3::Vst3PluginInstance>(controller_.graph().track(ti).instrument)) {
                auto* dlg = new Vst3EditorDialog(vst, this);
                dlg->show();
            }
        }
    });
    connect(masterOutCombo_, QOverload<int>::of(&QComboBox::currentIndexChanged), this, [this](int idx) {
        if (idx >= 0) controller_.graph().setMasterOutputChannelOffset(static_cast<ChannelCount>(idx * 2));
    });
    connect(metroOutCombo_, QOverload<int>::of(&QComboBox::currentIndexChanged), this, [this](int idx) {
        if (idx >= 0) controller_.setMetronomeOutputChannelOffset(static_cast<ChannelCount>(idx * 2));
    });

    return page;
}

QWidget* AtlasMainWindow::buildSmartSessionWorkspace() {
    auto* page = new QWidget(this);
    auto* lay = new QVBoxLayout(page);
    lay->addWidget(new QLabel("Smart Session — Pistas de Acompañamiento / Stems (aisladas del CANVAS de video)", page));
    smartSessionTable_ = new QTableWidget(0, 4, page);
    smartSessionTable_->setHorizontalHeaderLabels({"Pista Backing", "Clips", "Ganancia", "Estado"});
    smartSessionTable_->horizontalHeader()->setSectionResizeMode(QHeaderView::Stretch);
    lay->addWidget(smartSessionTable_, 1);
    return page;
}

QWidget* AtlasMainWindow::buildPluginBrowserWorkspace() {
    auto* page = new QWidget(this);
    auto* lay = new QVBoxLayout(page);

    auto* top = new QHBoxLayout();
    pluginSearchEdit_ = new QLineEdit(page);
    pluginSearchEdit_->setPlaceholderText("Buscar VST3 / VSTi...");
    pluginInstOnlyCheck_ = new QCheckBox("Solo Instrumentos (VSTi)", page);
    pluginTargetTrackCombo_ = new QComboBox(page);
    auto* scanBtn = new QPushButton("Escanear VST3 (Async)", page);
    auto* insertFxBtn = new QPushButton("Insertar como Efecto", page);
    auto* loadInstBtn = new QPushButton("Cargar como VSTi", page);

    top->addWidget(pluginSearchEdit_, 1);
    top->addWidget(pluginInstOnlyCheck_);
    top->addWidget(pluginTargetTrackCombo_);
    top->addWidget(scanBtn);
    top->addWidget(insertFxBtn);
    top->addWidget(loadInstBtn);
    lay->addLayout(top);

    pluginTable_ = new QTableWidget(0, 4, page);
    pluginTable_->setHorizontalHeaderLabels({"Nombre", "Fabricante", "Categoría", "Ruta .vst3"});
    pluginTable_->horizontalHeader()->setSectionResizeMode(QHeaderView::Stretch);
    lay->addWidget(pluginTable_, 1);

    connect(pluginSearchEdit_, &QLineEdit::textChanged, this, [this](const QString&) { refreshPluginTable(); });
    connect(pluginInstOnlyCheck_, &QCheckBox::toggled, this, [this](bool) { refreshPluginTable(); });
    connect(scanBtn, &QPushButton::clicked, this, [this, scanBtn]() {
        scanBtn->setEnabled(false);
        const std::string scannerExe = video::resolveBundledToolPath("atlas_plugin_scanner");
        auto* worker = QThread::create([this, scannerExe]() {
            controller_.pluginRegistry().scanDirectories(vst3::PluginRegistry::defaultSearchPaths(), scannerExe);
        });
        connect(worker, &QThread::finished, this, [this, scanBtn, worker]() {
            scanBtn->setEnabled(true);
            refreshPluginTable();
            worker->deleteLater();
        });
        worker->start();
    });
    connect(insertFxBtn, &QPushButton::clicked, this, [this]() {
        const int r = pluginTable_->currentRow();
        const auto plugs = controller_.pluginRegistry().search(
            pluginSearchEdit_->text().toStdString(), pluginInstOnlyCheck_->isChecked());
        if (r < 0 || static_cast<size_t>(r) >= plugs.size()) return;
        std::string err;
        if (!controller_.insertVst3Effect(static_cast<size_t>(std::max(0, pluginTargetTrackCombo_->currentIndex())),
                                          plugs[static_cast<size_t>(r)].bundlePath,
                                          plugs[static_cast<size_t>(r)].uidHex, &err)) {
            QMessageBox::warning(this, "Error VST3", QString::fromStdString(err));
        } else {
            refreshFxInspector();
        }
    });
    connect(loadInstBtn, &QPushButton::clicked, this, [this]() {
        const int r = pluginTable_->currentRow();
        const auto plugs = controller_.pluginRegistry().search(
            pluginSearchEdit_->text().toStdString(), pluginInstOnlyCheck_->isChecked());
        if (r < 0 || static_cast<size_t>(r) >= plugs.size()) return;
        std::string err;
        if (!controller_.loadVst3Instrument(static_cast<size_t>(std::max(0, pluginTargetTrackCombo_->currentIndex())),
                                            plugs[static_cast<size_t>(r)].bundlePath,
                                            plugs[static_cast<size_t>(r)].uidHex, &err)) {
            QMessageBox::warning(this, "Error VSTi", QString::fromStdString(err));
        } else {
            refreshAllViews();
        }
    });

    return page;
}

QWidget* AtlasMainWindow::buildExportWorkspace() {
    auto* page = new QWidget(this);
    auto* lay = new QVBoxLayout(page);

    auto* box = new QGroupBox("Exportación Maestra Unificada (WAV Streaming O(1) RAM / MP4 Nativo libav)", page);
    auto* form = new QFormLayout(box);

    exportFormatCombo_ = new QComboBox(box);
    exportFormatCombo_->addItem("MP4 Audiovisual (H.264/MPEG-4 + AAC)", "mp4");
    exportFormatCombo_->addItem("WAV Master 32-bit Float", "wav");

    exportFpsCombo_ = new QComboBox(box);
    exportFpsCombo_->addItems({"24", "30", "60"});
    exportFpsCombo_->setCurrentText("30");

    exportStartSpin_ = new QDoubleSpinBox(box);
    exportStartSpin_->setRange(0.0, 36000.0);
    exportStartSpin_->setSuffix(" s");

    exportDurationSpin_ = new QSpinBox(box);
    exportDurationSpin_->setRange(1, 7200);
    exportDurationSpin_->setValue(5);
    exportDurationSpin_->setSuffix(" s");

    exportRealTimeCheck_ = new QCheckBox("Bounce en Tiempo Real (1x — para hardware/plugins externos)", box);

    auto* pathRow = new QHBoxLayout();
    exportPathEdit_ = new QLineEdit(QString::fromStdString((core::paths::exportsDir() / "atlas_master.mp4").string()), box);
    auto* browseBtn = new QPushButton("Examinar...", box);
    pathRow->addWidget(exportPathEdit_, 1);
    pathRow->addWidget(browseBtn);

    exportBtn_ = new QPushButton("Exportar Master Ahora (Async)", box);
    exportProgressBar_ = new QProgressBar(box);
    exportProgressBar_->setRange(0, 100);
    exportProgressBar_->setValue(0);
    exportStatusLabel_ = new QLabel("Listo para exportar.", box);

    form->addRow("Formato:", exportFormatCombo_);
    form->addRow("FPS:", exportFpsCombo_);
    form->addRow("Inicio de rango:", exportStartSpin_);
    form->addRow("Duración:", exportDurationSpin_);
    form->addRow(exportRealTimeCheck_);
    form->addRow("Archivo de salida:", pathRow);
    form->addRow(exportBtn_);
    form->addRow("Progreso:", exportProgressBar_);
    form->addRow("Estado:", exportStatusLabel_);

    lay->addWidget(box);
    lay->addStretch(1);

    connect(browseBtn, &QPushButton::clicked, this, [this]() {
        const bool isWav = (exportFormatCombo_->currentData().toString() == "wav");
        const QString filter = isWav ? "WAV Audio (*.wav)" : "MP4 Video (*.mp4)";
        const QString path = QFileDialog::getSaveFileName(this, "Guardar Exportación", exportPathEdit_->text(), filter);
        if (!path.isEmpty()) exportPathEdit_->setText(path);
    });
    connect(exportBtn_, &QPushButton::clicked, this, [this]() {
        if (exportInProgress_) return;
        exportInProgress_ = true;
        exportBtn_->setEnabled(false);
        exportProgressBar_->setRange(0, 0); // indeterminate busy indicator
        exportStatusLabel_->setText("Exportando en segundo plano...");

        video::UnifiedExportSettings s;
        s.format = (exportFormatCombo_->currentData().toString() == "wav")
            ? video::ExportFormat::WAV : video::ExportFormat::MP4;
        s.outputPath = exportPathEdit_->text().toStdString();
        const double sr = std::max(1.0, controller_.metadata().sampleRate);
        s.rangeStartSample = static_cast<SamplePos>(std::llround(exportStartSpin_->value() * sr));
        s.rangeTotalSamples = static_cast<uint64_t>(std::llround(exportDurationSpin_->value() * sr));
        s.fps = exportFpsCombo_->currentText().toUInt();
        s.realTimeBounce = exportRealTimeCheck_->isChecked();
        s.audioBlockSize = controller_.metadata().bufferSize;

        auto* worker = QThread::create([this, s]() {
            const auto res = controller_.exportUnifiedMaster(s);
            QMetaObject::invokeMethod(this, [this, res]() {
                exportInProgress_ = false;
                exportBtn_->setEnabled(true);
                exportProgressBar_->setRange(0, 100);
                exportProgressBar_->setValue(res.success ? 100 : 0);
                exportStatusLabel_->setText(res.success
                    ? QString("Exportación completada: %1").arg(QString::fromStdString(res.finalOutputPath))
                    : QString("Error: %1").arg(QString::fromStdString(res.errorMessage)));
            }, Qt::QueuedConnection);
        });
        connect(worker, &QThread::finished, worker, &QObject::deleteLater);
        worker->start();
    });

    return page;
}

QWidget* AtlasMainWindow::buildSystemWorkspace() {
    auto* page = new QWidget(this);
    auto* lay = new QVBoxLayout(page);
    auto* top = new QHBoxLayout();
    auto* refreshBtn = new QPushButton("Actualizar Diagnóstico", page);
    auto* licensesBtn = new QPushButton("Ver Licencias & Terceros (LGPL/MIT/ASIO)", page);
    top->addWidget(refreshBtn);
    top->addWidget(licensesBtn);
    top->addStretch(1);
    lay->addLayout(top);

    systemDiagText_ = new QTextEdit(page);
    systemDiagText_->setReadOnly(true);
    lay->addWidget(systemDiagText_, 1);

    connect(refreshBtn, &QPushButton::clicked, this, &AtlasMainWindow::refreshSystemDiagnostics);
    connect(licensesBtn, &QPushButton::clicked, this, &AtlasMainWindow::showAboutLicensesDialog);
    return page;
}

void AtlasMainWindow::refreshAudioDeviceList() {
    if (!backendCombo_ || !deviceCombo_ || !outputDeviceCombo_) return;
    const std::string key = backendCombo_->currentData().toString().toStdString();
    const auto devs = controller_.listAudioDevices(key);
    deviceCombo_->clear();
    outputDeviceCombo_->clear();
    outputDeviceCombo_->addItem("(Mismo dispositivo / Predeterminado)", "");
    for (const auto& d : devs) {
        const QString lbl = QString("%1 (%2 IN / %3 OUT)").arg(QString::fromStdString(d.name))
                                .arg(d.maxInputChannels).arg(d.maxOutputChannels);
        if (d.maxInputChannels > 0 || key == "asio" || key == "loopback") {
            deviceCombo_->addItem(lbl, QString::fromStdString(d.id));
        }
        if (d.maxOutputChannels > 0) {
            outputDeviceCombo_->addItem(lbl, QString::fromStdString(d.id));
        }
    }
    outputDeviceCombo_->setEnabled(key == "wasapi-shared" || key == "wasapi-exclusive");
}

void AtlasMainWindow::refreshMidiDeviceList() {
    if (!midiInCombo_) return;
    midiInCombo_->clear();
    for (const auto& d : controller_.listMidiInputDevices()) {
        midiInCombo_->addItem(QString::fromStdString(d.name), QString::fromStdString(d.id));
    }
}

void AtlasMainWindow::refreshCameraDeviceList() {
    if (!camDeviceCombo_ || !cameraList_) return;
    camDeviceCombo_->clear();
    cameraList_->clear();
    const auto cams = video::enumerateVideoCaptureDevices(true);
    for (const auto& c : cams) {
        const QString lbl = QString("%1 [%2]").arg(QString::fromStdString(c.name), QString::fromStdString(c.id));
        camDeviceCombo_->addItem(lbl, QString::fromStdString(c.id));
        cameraList_->addItem(lbl);
    }
}

void AtlasMainWindow::refreshMixerTable() {
    if (!mixerTable_) return;
    auto& g = controller_.graph();
    mixerTable_->setRowCount(static_cast<int>(g.trackCount()));

    QSignalBlocker bFxT(fxTrackCombo_);
    QSignalBlocker bPlgT(pluginTargetTrackCombo_);
    QSignalBlocker bMidiT(midiTrackCombo_);
    const int prevFxT = fxTrackCombo_->currentIndex();
    fxTrackCombo_->clear();
    pluginTargetTrackCombo_->clear();
    midiTrackCombo_->clear();

    for (size_t i = 0; i < g.trackCount(); ++i) {
        auto& t = g.track(i);
        const int r = static_cast<int>(i);
        const QString tName = QString::fromStdString(t.name);
        fxTrackCombo_->addItem(tName);
        pluginTargetTrackCombo_->addItem(tName);
        if (t.instrument != nullptr) midiTrackCombo_->addItem(tName, static_cast<qulonglong>(i));

        mixerTable_->setItem(r, 0, new QTableWidgetItem(tName));

        auto* gainSlider = new QSlider(Qt::Horizontal, mixerTable_);
        gainSlider->setRange(0, 200);
        gainSlider->setValue(static_cast<int>(std::lround(t.gainLinear.load() * 100.0f)));
        connect(gainSlider, &QSlider::valueChanged, this, [this, i](int v) {
            if (i < controller_.graph().trackCount()) controller_.graph().track(i).gainLinear = static_cast<float>(v) / 100.0f;
        });
        mixerTable_->setCellWidget(r, 1, gainSlider);

        auto* panSlider = new QSlider(Qt::Horizontal, mixerTable_);
        panSlider->setRange(-100, 100);
        panSlider->setValue(static_cast<int>(std::lround(t.pan.load() * 100.0f)));
        connect(panSlider, &QSlider::valueChanged, this, [this, i](int v) {
            if (i < controller_.graph().trackCount()) controller_.graph().track(i).pan = static_cast<float>(v) / 100.0f;
        });
        mixerTable_->setCellWidget(r, 2, panSlider);

        auto mkChk = [&](bool val, auto fn) {
            auto* cb = new QCheckBox(mixerTable_);
            cb->setChecked(val);
            connect(cb, &QCheckBox::toggled, this, fn);
            return cb;
        };
        mixerTable_->setCellWidget(r, 3, mkChk(t.mute.load(), [this, i](bool v) {
            if (i < controller_.graph().trackCount()) controller_.graph().track(i).mute = v;
        }));
        mixerTable_->setCellWidget(r, 4, mkChk(t.solo.load(), [this, i](bool v) {
            if (i < controller_.graph().trackCount()) controller_.graph().track(i).solo = v;
        }));
        mixerTable_->setCellWidget(r, 5, mkChk(t.recordArmed.load(), [this, i](bool v) {
            if (i < controller_.graph().trackCount()) controller_.graph().track(i).recordArmed = v;
        }));
        mixerTable_->setCellWidget(r, 6, mkChk(t.inputMonitoring.load(), [this, i](bool v) {
            if (i < controller_.graph().trackCount()) controller_.graph().track(i).inputMonitoring = v;
        }));

        auto* inCombo = new QComboBox(mixerTable_);
        for (int ch = 0; ch < 16; ++ch) inCombo->addItem(QString("In %1 (Mono)").arg(ch + 1), ch);
        inCombo->setCurrentIndex(std::clamp<int>(t.inputChannelOffset, 0, 15));
        connect(inCombo, QOverload<int>::of(&QComboBox::currentIndexChanged), this, [this, i](int ch) {
            if (ch >= 0) controller_.setTrackInput(i, static_cast<ChannelCount>(ch), 1);
        });
        mixerTable_->setCellWidget(r, 7, inCombo);
    }
    if (prevFxT >= 0 && prevFxT < fxTrackCombo_->count()) fxTrackCombo_->setCurrentIndex(prevFxT);
}

void AtlasMainWindow::refreshBusRoutingTable() {
    if (!busTable_) return;
    auto& g = controller_.graph();
    busTable_->setRowCount(static_cast<int>(g.busCount()));
    for (size_t i = 0; i < g.busCount(); ++i) {
        auto& b = g.bus(i);
        const int r = static_cast<int>(i);
        busTable_->setItem(r, 0, new QTableWidgetItem(QString::fromStdString(b.name)));

        auto* toMaster = new QCheckBox(busTable_);
        toMaster->setChecked(b.routeToMaster.load());
        connect(toMaster, &QCheckBox::toggled, this, [this, i](bool v) {
            if (i < controller_.graph().busCount()) controller_.graph().bus(i).routeToMaster = v;
        });
        busTable_->setCellWidget(r, 1, toMaster);

        auto* outCombo = new QComboBox(busTable_);
        outCombo->addItems(outputPairLabels());
        outCombo->setCurrentIndex(std::clamp<int>(b.outputChannelOffset.load() / 2, 0, 5));
        connect(outCombo, QOverload<int>::of(&QComboBox::currentIndexChanged), this, [this, i](int idx) {
            if (i < controller_.graph().busCount() && idx >= 0) {
                controller_.graph().bus(i).outputChannelOffset = static_cast<ChannelCount>(idx * 2);
            }
        });
        busTable_->setCellWidget(r, 2, outCombo);
    }
    if (masterOutCombo_) {
        QSignalBlocker b(masterOutCombo_);
        masterOutCombo_->setCurrentIndex(std::clamp<int>(g.masterOutputChannelOffset() / 2, 0, 5));
    }
    if (metroOutCombo_) {
        QSignalBlocker b(metroOutCombo_);
        metroOutCombo_->setCurrentIndex(std::clamp<int>(controller_.metronome().outputChannelOffset() / 2, 0, 5));
    }
}

void AtlasMainWindow::refreshFxInspector() {
    if (!fxTrackCombo_ || !fxSlotCombo_ || !fxParamsLayout_) return;
    const size_t ti = static_cast<size_t>(std::max(0, fxTrackCombo_->currentIndex()));
    auto& g = controller_.graph();
    if (ti >= g.trackCount()) return;
    auto& inserts = g.track(ti).inserts;

    // Preserve slot index while updating slot list with QSignalBlocker (zero side effects!)
    const int prevSlot = fxSlotCombo_->currentIndex();
    {
        QSignalBlocker bSlot(fxSlotCombo_);
        fxSlotCombo_->clear();
        for (size_t i = 0; i < inserts.size(); ++i) {
            fxSlotCombo_->addItem(inserts[i] ? QString::fromStdString(std::string(inserts[i]->name())) : "(Vacío)");
        }
        if (prevSlot >= 0 && prevSlot < fxSlotCombo_->count()) fxSlotCombo_->setCurrentIndex(prevSlot);
    }

    // Clear previous dynamic parameter rows
    fxParamSliders_.clear();
    fxParamValueLabels_.clear();
    while (fxParamsLayout_->rowCount() > 0) {
        fxParamsLayout_->removeRow(0);
    }

    const size_t si = static_cast<size_t>(std::max(0, fxSlotCombo_->currentIndex()));
    if (si >= inserts.size() || !inserts[si]) return;
    auto proc = inserts[si];

    {
        QSignalBlocker bBypass(fxBypassCheck_);
        fxBypassCheck_->setChecked(proc->isBypassed());
    }
    {
        QSignalBlocker bPre(fxPresetCombo_);
        fxPresetCombo_->clear();
        if (dynamic_cast<dsp::ParametricEqProcessor*>(proc.get())) fxPresetCombo_->addItems({"Vocal Air", "Acoustic Warm", "Flat"});
        else if (dynamic_cast<dsp::CompressorProcessor*>(proc.get())) fxPresetCombo_->addItems({"Vocal Smooth", "Drum Punch", "Default"});
        else if (dynamic_cast<dsp::NoiseGateProcessor*>(proc.get())) fxPresetCombo_->addItems({"Tight Vocal", "Gentle Room"});
        else if (dynamic_cast<dsp::DeEsserProcessor*>(proc.get())) fxPresetCombo_->addItems({"Female Vocal", "Male Vocal"});
        else if (dynamic_cast<dsp::DelayProcessor*>(proc.get())) fxPresetCombo_->addItems({"Slapback", "Quarter Echo"});
        else if (dynamic_cast<dsp::ReverbProcessor*>(proc.get())) fxPresetCombo_->addItems({"Vocal Plate", "Concert Hall", "Small Room"});
        else if (dynamic_cast<dsp::LimiterProcessor*>(proc.get())) fxPresetCombo_->addItems({"Transparent -1 dBTP", "Loud Master"});
    }

    auto vst = std::dynamic_pointer_cast<vst3::Vst3PluginInstance>(proc);
    const uint32_t pCount = std::min<uint32_t>(proc->getParameterCount(), 32u);
    for (uint32_t p = 0; p < pCount; ++p) {
        auto* rowW = new QWidget(fxParamsContainer_);
        auto* rowL = new QHBoxLayout(rowW);
        rowL->setContentsMargins(0, 0, 0, 0);

        auto* slider = new QSlider(Qt::Horizontal, rowW);
        slider->setRange(0, 1000);
        const double norm = proc->getParameterNormalized(p);
        {
            QSignalBlocker bSl(slider);
            slider->setValue(static_cast<int>(std::lround(std::clamp(norm, 0.0, 1.0) * 1000.0)));
        }
        const std::string fmtInit = vst ? vst->formatParameterValue(p, norm) : "";
        auto* valLbl = new QLabel(fmtInit.empty() ? QString::number(norm, 'f', 2) : QString::fromStdString(fmtInit), rowW);
        valLbl->setFixedWidth(72);

        connect(slider, &QSlider::valueChanged, this, [proc, vst, p, valLbl](int v) {
            const double nv = static_cast<double>(v) / 1000.0;
            proc->setParameterNormalized(p, nv);
            const std::string fmt = vst ? vst->formatParameterValue(p, nv) : "";
            valLbl->setText(fmt.empty() ? QString::number(nv, 'f', 2) : QString::fromStdString(fmt));
        });

        rowL->addWidget(slider, 1);
        rowL->addWidget(valLbl);
        const QString pLabel = QString("Param %1").arg(p + 1);
        fxParamsLayout_->addRow(pLabel, rowW);
        fxParamSliders_.push_back(slider);
        fxParamValueLabels_.push_back(valLbl);
    }
}

void AtlasMainWindow::refreshPianoRollView() {
    if (!pianoRollWidget_ || !midiTrackCombo_) return;
    if (midiTrackCombo_->count() > 0) {
        pianoRollWidget_->setTrackIndex(static_cast<size_t>(midiTrackCombo_->currentData().toULongLong()));
    }
    pianoRollWidget_->update();
}

void AtlasMainWindow::refreshSmartSessionTable() {
    if (!smartSessionTable_) return;
    auto& g = controller_.graph();
    smartSessionTable_->setRowCount(0);
    for (size_t i = 0; i < g.trackCount(); ++i) {
        const auto& t = g.track(i);
        if (!t.isBackingTrack) continue;
        const int r = smartSessionTable_->rowCount();
        smartSessionTable_->insertRow(r);
        smartSessionTable_->setItem(r, 0, new QTableWidgetItem(QString::fromStdString(t.name)));
        smartSessionTable_->setItem(r, 1, new QTableWidgetItem(QString::number(t.clips.size())));
        smartSessionTable_->setItem(r, 2, new QTableWidgetItem(QString::number(t.gainLinear.load(), 'f', 2)));
        smartSessionTable_->setItem(r, 3, new QTableWidgetItem("Aislado de Video CANVAS"));
    }
}

void AtlasMainWindow::refreshPluginTable() {
    if (!pluginTable_) return;
    const auto plugs = controller_.pluginRegistry().search(
        pluginSearchEdit_ ? pluginSearchEdit_->text().toStdString() : "",
        pluginInstOnlyCheck_ ? pluginInstOnlyCheck_->isChecked() : false);
    pluginTable_->setRowCount(static_cast<int>(plugs.size()));
    for (size_t i = 0; i < plugs.size(); ++i) {
        const int r = static_cast<int>(i);
        pluginTable_->setItem(r, 0, new QTableWidgetItem(QString::fromStdString(plugs[i].name)));
        pluginTable_->setItem(r, 1, new QTableWidgetItem(QString::fromStdString(plugs[i].vendor)));
        pluginTable_->setItem(r, 2, new QTableWidgetItem(QString::fromStdString(plugs[i].category)));
        pluginTable_->setItem(r, 3, new QTableWidgetItem(QString::fromStdString(plugs[i].bundlePath)));
    }
}

void AtlasMainWindow::refreshVideoInspector() {
    if (!videoSlotSpin_) return;
    const size_t s = static_cast<size_t>(std::max(0, videoSlotSpin_->value() - 1));
    if (s >= controller_.videoClips().size()) return;
    const auto& vc = controller_.videoClips()[s];
    auto setVal = [](QDoubleSpinBox* sp, double v) { if (sp) { QSignalBlocker b(sp); sp->setValue(v); } };
    setVal(posXSpin_, vc.transform.posX);
    setVal(posYSpin_, vc.transform.posY);
    setVal(scaleSpin_, vc.transform.scale);
    if (rotationCombo_) { QSignalBlocker b(rotationCombo_); rotationCombo_->setCurrentIndex((vc.transform.rotationDegrees / 90) % 4); }
    setVal(cropLSpin_, vc.transform.cropLeft);
    setVal(cropRSpin_, vc.transform.cropRight);
    setVal(cropTSpin_, vc.transform.cropTop);
    setVal(cropBSpin_, vc.transform.cropBottom);
    setVal(exposureSpin_, vc.color.exposure);
    setVal(contrastSpin_, vc.color.contrast);
    setVal(satSpin_, vc.color.saturation);
    setVal(tempSpin_, vc.color.temperature);
    setVal(brightSpin_, vc.color.brightness);
    setVal(avOffsetSpin_, vc.calibration.offsetMs);
    setVal(avDriftSpin_, vc.calibration.driftPpm);
}

void AtlasMainWindow::refreshVideoPreview() {
    if (!videoPreviewLabel_) return;
    const auto frame = controller_.renderVideoPreviewFrame();
    if (frame.valid()) {
        QImage img(frame.pixels.data(), static_cast<int>(frame.width), static_cast<int>(frame.height),
                   static_cast<int>(frame.width * 4), QImage::Format_RGBA8888);
        videoPreviewLabel_->setPixmap(QPixmap::fromImage(img.copy()).scaled(
            videoPreviewLabel_->size(), Qt::KeepAspectRatio, Qt::SmoothTransformation));
    }
    if (videoBackendBadge_) {
        videoBackendBadge_->setText(QString("Compositor activo: %1")
            .arg(QString::fromStdString(controller_.videoCompositor().activeBackendName())));
    }
}

void AtlasMainWindow::refreshSystemDiagnostics() {
    if (!systemDiagText_) return;
    const auto lat = controller_.currentLatency();
    const auto res = controller_.resourceMonitor().sample();
    const auto gpu = video::detectHardwareCapabilities();
    QString s;
    s += QString("Motor Audio: %1 (%2 Hz, %3 muestras, %4 IN / %5 OUT)\n")
             .arg(controller_.isAudioOpen() ? "ACTIVO" : "CERRADO")
             .arg(controller_.metadata().sampleRate, 0, 'f', 0)
             .arg(controller_.metadata().bufferSize)
             .arg(controller_.activeInputChannels())
             .arg(controller_.activeOutputChannels());
    s += QString("Latencia Round-Trip: %1 muestras (%2 ms) | PDC: %3 muestras\n")
             .arg(lat.totalRoundTripSamples()).arg(lat.totalRoundTripMs(), 0, 'f', 2).arg(lat.pluginPdcSamples);
    s += QString("CPU: %1% | RAM: %2 MB | VRAM: %3 MB | Preview FPS: %4 | XRuns: %5\n")
             .arg(res.processCpuPercent, 0, 'f', 1).arg(res.residentMemoryMB, 0, 'f', 1)
             .arg(res.dedicatedVramUsedMB, 0, 'f', 1).arg(res.previewFps, 0, 'f', 1)
             .arg(controller_.telemetry().xrunCount.load());
    s += QString("Compositor Video: %1 | GPU Adapter: %2\n")
             .arg(QString::fromStdString(controller_.videoCompositor().activeBackendName()),
                  QString::fromStdString(gpu.gpus.empty() ? std::string("Software") : gpu.gpus.front().name));
    s += QString("Rutas Usuario (CRIT-10):\n  Proyectos: %1\n  Grabaciones: %2\n  Exportaciones: %3\n  Proxies: %4\n")
             .arg(QString::fromStdString(core::paths::projectsDir().string()),
                  QString::fromStdString(core::paths::recordingsDir().string()),
                  QString::fromStdString(core::paths::exportsDir().string()),
                  QString::fromStdString(core::paths::proxiesDir().string()));
    systemDiagText_->setPlainText(s);
}

void AtlasMainWindow::refreshAllViews() {
    refreshMixerTable();
    refreshBusRoutingTable();
    refreshFxInspector();
    refreshPianoRollView();
    refreshSmartSessionTable();
    refreshVideoInspector();
    if (timelineWidget_) timelineWidget_->update();
    if (bpmSpin_) { QSignalBlocker b(bpmSpin_); bpmSpin_->setValue(controller_.metadata().bpm); }
}

void AtlasMainWindow::showAboutLicensesDialog() {
    QMessageBox::information(this, "Acerca de JMC Studio ATLAS NEXTGEN — Licencias de Terceros",
        "JMC Studio ATLAS NEXTGEN\n\n"
        "Bibliotecas de terceros compatibles con distribución comercial:\n"
        "• FFmpeg 8.1.4 (LGPL-2.1-or-later, enlace dinámico exclusivamente, sin componentes GPL/x264).\n"
        "• Qt 6 Widgets / Core / Gui (LGPL-3.0, enlace dinámico).\n"
        "• Steinberg VST3 SDK 3.8.1 (MIT License).\n"
        "• nlohmann/json (MIT License).\n"
        "• dr_libs: dr_wav / dr_flac / dr_mp3 (MIT-0 / Public Domain).\n"
        "• Steinberg ASIO SDK (sujeto a Steinberg ASIO Licensing Agreement para distribución binaria).\n\n"
        "Textos completos de licencias incluidos en la carpeta /licenses de la instalación.");
}

void AtlasMainWindow::onTelemetryTick() {
    // HIGH-06: Poll audio device reset requests & camera disconnects automatically
    std::string recoverStatus;
    if (controller_.pollDeviceHealthAndRecover(&recoverStatus) && audioStatusLabel_ && !recoverStatus.empty()) {
        audioStatusLabel_->setText(QString::fromStdString(recoverStatus));
    }

    // MED-04: Exact Bar.Beat from TempoMap + MM:SS.mmm
    const SamplePos pos = controller_.clock().position();
    const double sr = std::max(1.0, controller_.metadata().sampleRate);
    int bar = 1, beat = 1;
    controller_.graph().tempoMap().sampleToBarBeat(pos, sr, bar, beat);
    const double sec = static_cast<double>(pos) / sr;
    const int mins = static_cast<int>(sec) / 60;
    const double remSec = sec - mins * 60.0;
    if (timecodeLabel_) {
        timecodeLabel_->setText(QString("%1.%2 | %3:%4")
            .arg(bar).arg(beat)
            .arg(mins, 2, 10, QChar('0'))
            .arg(remSec, 6, 'f', 3, QChar('0')));
    }

    if (meterL_ && meterR_) {
        meterL_->setValue(std::clamp<int>(static_cast<int>(controller_.telemetry().masterPeakL.load() * 100.0f), 0, 100));
        meterR_->setValue(std::clamp<int>(static_cast<int>(controller_.telemetry().masterPeakR.load() * 100.0f), 0, 100));
    }

    static int tickCounter = 0;
    if (++tickCounter % 10 == 0 && telemetryLabel_) {
        const auto res = controller_.resourceMonitor().sample();
        telemetryLabel_->setText(QString("CPU %1% | RAM %2 MB | VRAM %3 MB | %4 XRuns")
            .arg(res.processCpuPercent, 0, 'f', 1)
            .arg(res.residentMemoryMB, 0, 'f', 0)
            .arg(res.dedicatedVramUsedMB, 0, 'f', 0)
            .arg(controller_.telemetry().xrunCount.load()));
    }

    if (workspaceStack_ && workspaceStack_->currentIndex() == 2) {
        if (controller_.isPlaying() || controller_.isRecording()) {
            refreshVideoPreview();
            if (timelineWidget_) timelineWidget_->update();
        }
    }
}

void AtlasMainWindow::onAutosaveTick() {
    const std::string target = activeProjectPath_.empty()
        ? (core::paths::projectsDir() / "autosave.atlasproj").string()
        : (activeProjectPath_ + ".autosave");
    std::error_code ec;
    std::filesystem::create_directories(std::filesystem::path(target).parent_path(), ec);
    controller_.saveProject(target);
}

} // namespace atlas::ui
