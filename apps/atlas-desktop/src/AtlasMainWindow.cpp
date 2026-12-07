#include "atlas/core/platform_paths.hpp"
#include "AtlasMainWindow.hpp"
#include "CanvasTheme.hpp"

#include <QApplication>
#include <QFileDialog>
#include <QFormLayout>
#include <QGroupBox>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QImage>
#include <QMessageBox>
#include <QPixmap>
#include <QSplitter>
#include <QVBoxLayout>
#include <cmath>
#include <iomanip>
#include <sstream>

namespace atlas::ui {

AtlasMainWindow::AtlasMainWindow(QWidget* parent) : QMainWindow(parent) {
    setWindowTitle("JMC Studio ATLAS — CANVAS Next-Gen");
    resize(1380, 860);
    setStyleSheet(kCanvasDarkQss);

    auto* central = new QWidget(this);
    auto* rootLayout = new QVBoxLayout(central);
    rootLayout->setContentsMargins(0, 0, 0, 0);
    rootLayout->setSpacing(0);

    rootLayout->addWidget(buildTopTransportBar());

    auto* splitter = new QSplitter(Qt::Horizontal, central);
    navRail_ = new QListWidget(splitter);
    navRail_->setObjectName("NavRail");
    navRail_->setFixedWidth(215);
    navRail_->addItems({
        "1. Inicio y Proyectos",
        "2. Grabación Audiovisual",
        "3. Edición Audio y Video",
        "4. Piano Roll (MIDI)",
        "5. Mezclador y SIGNAL FX",
        "6. Smart Session",
        "7. Browser VST3 / Recursos",
        "8. Exportación Unificada",
        "9. Sistema y Ajustes"
    });

    workspaceStack_ = new QStackedWidget(splitter);
    workspaceStack_->addWidget(buildHomeWorkspace());
    workspaceStack_->addWidget(buildRecordingWorkspace());
    workspaceStack_->addWidget(buildEditVideoWorkspace());
    workspaceStack_->addWidget(buildPianoRollWorkspace());
    workspaceStack_->addWidget(buildMixerWorkspace());
    workspaceStack_->addWidget(buildSmartSessionWorkspace());
    workspaceStack_->addWidget(buildPluginBrowserWorkspace());
    workspaceStack_->addWidget(buildExportWorkspace());
    workspaceStack_->addWidget(buildSystemWorkspace());

    splitter->addWidget(navRail_);
    splitter->addWidget(workspaceStack_);
    splitter->setStretchFactor(1, 1);
    rootLayout->addWidget(splitter, 1);

    setCentralWidget(central);

    connect(navRail_, &QListWidget::currentRowChanged, workspaceStack_, &QStackedWidget::setCurrentIndex);
    navRail_->setCurrentRow(0);

    refreshAudioDeviceList();
    refreshCameraDeviceList();
    refreshMixerTable();
    refreshFxInspector();
    refreshPianoRollTable();
    refreshSmartSessionTable();
    refreshPluginTable();
    refreshVideoPreview();
    refreshSystemDiagnostics();

    uiTimer_ = new QTimer(this);
    connect(uiTimer_, &QTimer::timeout, this, &AtlasMainWindow::onTelemetryTick);
    uiTimer_->start(33); // ~30 Hz smooth UI telemetry without touching RT thread
}

AtlasMainWindow::~AtlasMainWindow() {
    if (uiTimer_) uiTimer_->stop();
    controller_.closeAudioEngine();
}

void AtlasMainWindow::selectWorkspace(int index) {
    if (navRail_ && index >= 0 && index < navRail_->count()) {
        navRail_->setCurrentRow(index);
    }
}

QWidget* AtlasMainWindow::buildTopTransportBar() {
    auto* bar = new QFrame(this);
    bar->setObjectName("TopTransportBar");
    bar->setFixedHeight(56);
    auto* lay = new QHBoxLayout(bar);
    lay->setContentsMargins(12, 6, 12, 6);
    lay->setSpacing(8);

    auto* brand = new QLabel("<b>JMC STUDIO ATLAS</b> <span style='color:#00D4FF;'>CANVAS</span>", bar);
    lay->addWidget(brand);
    lay->addSpacing(12);

    playBtn_ = new QPushButton("▶ Play", bar);
    stopBtn_ = new QPushButton("■ Stop", bar);
    recBtn_ = new QPushButton("● Rec", bar);
    recBtn_->setObjectName("RecordBtn");
    recBtn_->setCheckable(true);

    metroBtn_ = new QPushButton("Metrónomo", bar);
    metroBtn_->setCheckable(true);

    bpmSpin_ = new QDoubleSpinBox(bar);
    bpmSpin_->setRange(30.0, 300.0);
    bpmSpin_->setValue(120.0);
    bpmSpin_->setSuffix(" BPM");

    auto* tapBtn = new QPushButton("Tap Tempo", bar);

    qualityModeBtn_ = new QPushButton("Modo: Mix HQ", bar);
    qualityModeBtn_->setCheckable(true);

    timecodeLabel_ = new QLabel("00:00.000 | Bar 1.1", bar);
    timecodeLabel_->setStyleSheet("font-family: Consolas, monospace; color: #00D4FF; padding: 0 8px;");

    meterL_ = new QProgressBar(bar);
    meterL_->setRange(0, 100);
    meterL_->setFixedWidth(70);
    meterL_->setTextVisible(false);
    meterR_ = new QProgressBar(bar);
    meterR_->setRange(0, 100);
    meterR_->setFixedWidth(70);
    meterR_->setTextVisible(false);

    telemetryLabel_ = new QLabel("DSP: 0.0% | XRuns: 0", bar);
    telemetryLabel_->setStyleSheet("color: #A0AABF;");

    lay->addWidget(playBtn_);
    lay->addWidget(stopBtn_);
    lay->addWidget(recBtn_);
    lay->addWidget(metroBtn_);
    lay->addWidget(bpmSpin_);
    lay->addWidget(tapBtn);
    lay->addWidget(qualityModeBtn_);
    lay->addWidget(timecodeLabel_);
    lay->addStretch();
    lay->addWidget(new QLabel("L/R", bar));
    lay->addWidget(meterL_);
    lay->addWidget(meterR_);
    lay->addWidget(telemetryLabel_);

    connect(playBtn_, &QPushButton::clicked, this, [this]() { controller_.play(); });
    connect(stopBtn_, &QPushButton::clicked, this, [this]() {
        controller_.stop();
        recBtn_->setChecked(false);
    });
    connect(recBtn_, &QPushButton::clicked, this, [this](bool checked) {
        if (checked) {
            if (!controller_.startRecording(1)) {
                recBtn_->setChecked(false);
                QMessageBox::warning(this, "Grabación", QString::fromStdString(controller_.lastError().empty() ? std::string("No se pudo iniciar la grabación.") : controller_.lastError()));
            }
        } else {
            controller_.stopRecording();
        }
    });
    connect(metroBtn_, &QPushButton::toggled, this, [this](bool on) { controller_.setMetronomeEnabled(on); });
    connect(bpmSpin_, QOverload<double>::of(&QDoubleSpinBox::valueChanged), this, [this](double v) {
        controller_.setBpm(v);
    });
    connect(tapBtn, &QPushButton::clicked, this, [this]() {
        bpmSpin_->setValue(controller_.tapTempo());
    });
    connect(qualityModeBtn_, &QPushButton::toggled, this, [this](bool tracking) {
        if (tracking) {
            controller_.graph().setQualityMode(graph::ProcessingQualityMode::LowLatencyTracking, 144);
            const auto bypassed = controller_.graph().lowLatencyBypassedPlugins();
            qualityModeBtn_->setText(QString("Tracking LL (%1 bypass)").arg(bypassed.size()));
        } else {
            controller_.graph().setQualityMode(graph::ProcessingQualityMode::HighQualityMix, 144);
            qualityModeBtn_->setText("Modo: Mix HQ");
        }
        refreshSystemDiagnostics();
    });

    return bar;
}

QWidget* AtlasMainWindow::buildHomeWorkspace() {
    auto* w = new QWidget(this);
    auto* lay = new QVBoxLayout(w);
    auto* box = new QGroupBox("Proyectos y Sesión de Referencia", w);
    auto* bLay = new QVBoxLayout(box);

    auto* info = new QLabel(
        "JMC Studio ATLAS Next-Gen — Arquitectura modular C++20 nativa.\n"
        "• Audio de prioridad absoluta (ASIO / WASAPI Exclusive/Shared, 256 muestras recomendado).\n"
        "• Host VST3 SDK 3.8.1 (MIT) con escaneo fuera de proceso y PDC dinámico.\n"
        "• 7 efectos DSP nativos JMC SIGNAL FX + Compositor audiovisual 1–8 cuadros + Exportación unificada.", box);
    info->setWordWrap(true);

    auto* btnRow = new QHBoxLayout();
    auto* refBtn = new QPushButton("Cargar Sesión de Referencia (4 Videos + Voz + Piano + Batería)", box);
    auto* saveBtn = new QPushButton("Guardar Proyecto (.atlasproj Atómico)", box);
    auto* openBtn = new QPushButton("Abrir Proyecto (.atlasproj)", box);
    btnRow->addWidget(refBtn);
    btnRow->addWidget(saveBtn);
    btnRow->addWidget(openBtn);
    btnRow->addStretch();

    bLay->addWidget(info);
    bLay->addLayout(btnRow);
    lay->addWidget(box);
    lay->addStretch();

    connect(refBtn, &QPushButton::clicked, this, [this]() {
        controller_.createReferenceSession();
        refreshMixerTable();
        refreshFxInspector();
        refreshPianoRollTable();
        refreshSmartSessionTable();
        refreshVideoPreview();
        QMessageBox::information(this, "Sesión", "Sesión de referencia cargada correctamente.");
    });
    connect(saveBtn, &QPushButton::clicked, this, [this]() {
        const QString p = QFileDialog::getSaveFileName(this, "Guardar Proyecto ATLAS", "sesion.atlasproj", "ATLAS Project (*.atlasproj)");
        if (!p.isEmpty()) {
            const bool ok = controller_.saveProject(p.toStdString());
            QMessageBox::information(this, "Guardar", ok ? "Proyecto guardado de forma atómica." : "Error al guardar.");
        }
    });
    connect(openBtn, &QPushButton::clicked, this, [this]() {
        const QString p = QFileDialog::getOpenFileName(this, "Abrir Proyecto ATLAS", "", "ATLAS Project (*.atlasproj)");
        if (!p.isEmpty() && controller_.loadProject(p.toStdString())) {
            refreshMixerTable();
            refreshFxInspector();
            refreshPianoRollTable();
            refreshSmartSessionTable();
            QMessageBox::information(this, "Abrir", "Proyecto cargado correctamente.");
        }
    });

    return w;
}

QWidget* AtlasMainWindow::buildRecordingWorkspace() {
    auto* w = new QWidget(this);
    auto* lay = new QVBoxLayout(w);

    auto* audioBox = new QGroupBox("Motor de Audio Nativo (ASIO / WASAPI)", w);
    auto* form = new QFormLayout(audioBox);

    backendCombo_ = new QComboBox(audioBox);
    backendCombo_->addItems({"asio", "wasapi-shared", "wasapi-exclusive", "sim"});
    deviceCombo_ = new QComboBox(audioBox);
    srCombo_ = new QComboBox(audioBox);
    srCombo_->addItems({"44100", "48000", "96000"});
    srCombo_->setCurrentText("48000");

    bufferCombo_ = new QComboBox(audioBox);
    bufferCombo_->addItems({"64", "128", "256", "512", "1024"});
    bufferCombo_->setCurrentText("256"); // Recommended physical default

    auto* btnRow = new QHBoxLayout();
    auto* openAudioBtn = new QPushButton("Iniciar Motor de Audio", audioBox);
    auto* closeAudioBtn = new QPushButton("Detener Motor", audioBox);
    auto* panelBtn = new QPushButton("Panel de Control ASIO", audioBox);
    btnRow->addWidget(openAudioBtn);
    btnRow->addWidget(closeAudioBtn);
    btnRow->addWidget(panelBtn);

    audioStatusLabel_ = new QLabel("Motor detenido (defecto recomendado: 256 muestras @ 48 kHz).", audioBox);

    form->addRow("Controlador:", backendCombo_);
    form->addRow("Dispositivo:", deviceCombo_);
    form->addRow("Frecuencia (Hz):", srCombo_);
    form->addRow("Tamaño de Búfer:", bufferCombo_);
    form->addRow(btnRow);
    form->addRow("Estado:", audioStatusLabel_);

    auto* camBox = new QGroupBox("Cámaras Físicas y Virtuales (OBS Virtual Camera / SCRCPY)", w);
    auto* camLay = new QVBoxLayout(camBox);
    cameraList_ = new QListWidget(camBox);
    auto* refreshCamBtn = new QPushButton("Actualizar Cámaras", camBox);
    camLay->addWidget(cameraList_);
    camLay->addWidget(refreshCamBtn);

    lay->addWidget(audioBox);
    lay->addWidget(camBox);

    connect(backendCombo_, &QComboBox::currentTextChanged, this, [this]() { refreshAudioDeviceList(); });
    connect(openAudioBtn, &QPushButton::clicked, this, [this]() {
        const bool ok = controller_.openAudioEngine(
            backendCombo_->currentText().toStdString(),
            deviceCombo_->currentData().toString().toStdString(),
            srCombo_->currentText().toDouble(),
            static_cast<BufferSize>(bufferCombo_->currentText().toUInt()));
        audioStatusLabel_->setText(ok
            ? QString("Motor ACTIVO (%1 IN / %2 OUT @ %3 Hz, %4 muestras).")
                  .arg(controller_.activeInputChannels())
                  .arg(controller_.activeOutputChannels())
                  .arg(static_cast<int>(controller_.metadata().sampleRate))
                  .arg(controller_.metadata().bufferSize)
            : "Error al abrir el dispositivo de audio seleccionado.");
        refreshSystemDiagnostics();
    });
    connect(closeAudioBtn, &QPushButton::clicked, this, [this]() {
        controller_.closeAudioEngine();
        audioStatusLabel_->setText("Motor de audio detenido.");
    });
    connect(panelBtn, &QPushButton::clicked, this, [this]() {
        if (!controller_.openAsioControlPanel()) {
            QMessageBox::information(this, "ASIO", "El panel de control solo está disponible con un driver ASIO abierto en Windows.");
        }
    });
    connect(refreshCamBtn, &QPushButton::clicked, this, [this]() { refreshCameraDeviceList(); });

    return w;
}

QWidget* AtlasMainWindow::buildEditVideoWorkspace() {
    auto* w = new QWidget(this);
    auto* lay = new QHBoxLayout(w);

    auto* previewBox = new QGroupBox("Lienzo Audiovisual Multipista (1–8 Tomas)", w);
    auto* pLay = new QVBoxLayout(previewBox);
    videoPreviewLabel_ = new QLabel(previewBox);
    videoPreviewLabel_->setMinimumSize(640, 360);
    videoPreviewLabel_->setAlignment(Qt::AlignCenter);
    videoPreviewLabel_->setStyleSheet("background-color: #050608; border: 1px solid #252B37;");
    pLay->addWidget(videoPreviewLabel_, 1);

    auto* ctrlBox = new QGroupBox("Plantilla, Color por Clip y Calibración A/V", w);
    ctrlBox->setFixedWidth(340);
    auto* form = new QFormLayout(ctrlBox);

    aspectCombo_ = new QComboBox(ctrlBox);
    aspectCombo_->addItems({"16:9 Horizontal (1920x1080)", "9:16 Vertical (1080x1920)"});
    layoutCombo_ = new QComboBox(ctrlBox);
    layoutCombo_->addItems({"1 Cuadro", "2 Cuadros", "3 Cuadros", "4 Cuadros", "5 Cuadros", "6 Cuadros", "8 Cuadros"});
    layoutCombo_->setCurrentIndex(3);
    proxyCombo_ = new QComboBox(ctrlBox);
    proxyCombo_->addItems({"Proxy 1/4 (Rápido)", "Proxy 1/2", "Completa 1080p"});

    videoSlotSpin_ = new QSpinBox(ctrlBox);
    videoSlotSpin_->setRange(1, 8);
    exposureSpin_ = new QDoubleSpinBox(ctrlBox);
    exposureSpin_->setRange(-2.0, 2.0);
    exposureSpin_->setSingleStep(0.1);
    contrastSpin_ = new QDoubleSpinBox(ctrlBox);
    contrastSpin_->setRange(0.2, 2.0);
    contrastSpin_->setValue(1.0);
    contrastSpin_->setSingleStep(0.1);
    satSpin_ = new QDoubleSpinBox(ctrlBox);
    satSpin_->setRange(0.0, 2.0);
    satSpin_->setValue(1.0);
    satSpin_->setSingleStep(0.1);
    avOffsetSpin_ = new QDoubleSpinBox(ctrlBox);
    avOffsetSpin_->setRange(-500.0, 500.0);
    avOffsetSpin_->setSuffix(" ms");
    avDriftSpin_ = new QDoubleSpinBox(ctrlBox);
    avDriftSpin_->setRange(-500.0, 500.0);
    avDriftSpin_->setSuffix(" ppm");

    auto* applyBtn = new QPushButton("Aplicar al Lienzo y Clip", ctrlBox);
    auto* importVidBtn = new QPushButton("Importar Video Real...", ctrlBox);
    auto* openCamBtn = new QPushButton("Conectar Cámara en Vivo", ctrlBox);

    form->addRow("Formato:", aspectCombo_);
    form->addRow("Plantilla:", layoutCombo_);
    form->addRow("Previsualización:", proxyCombo_);
    form->addRow("Toma / Slot #:", videoSlotSpin_);
    form->addRow("Exposición (EV):", exposureSpin_);
    form->addRow("Contraste:", contrastSpin_);
    form->addRow("Saturación:", satSpin_);
    form->addRow("Desfase A/V:", avOffsetSpin_);
    form->addRow("Deriva Reloj:", avDriftSpin_);
    form->addRow(applyBtn);
    form->addRow(importVidBtn);
    form->addRow(openCamBtn);

    lay->addWidget(previewBox, 1);
    lay->addWidget(ctrlBox);

    connect(importVidBtn, &QPushButton::clicked, this, [this]() {
        const QString p = QFileDialog::getOpenFileName(this, "Importar Video", "", "Videos (*.mp4 *.mov *.mkv *.avi)");
        if (!p.isEmpty()) {
            std::string err;
            const uint32_t slot = static_cast<uint32_t>(videoSlotSpin_->value() - 1);
            if (!controller_.importVideoClip(slot, p.toStdString(), true, &err)) {
                QMessageBox::warning(this, "Importar Video", QString::fromStdString(err));
            } else {
                refreshVideoPreview();
            }
        }
    });
    connect(openCamBtn, &QPushButton::clicked, this, [this]() {
        const auto cams = video::enumerateVideoCaptureDevices();
        if (cams.empty()) {
            QMessageBox::information(this, "Cámara en Vivo", "No se detectaron cámaras físicas ni virtuales (OBS/SCRCPY).");
            return;
        }
        std::string err;
        const uint32_t slot = static_cast<uint32_t>(videoSlotSpin_->value() - 1);
        if (!controller_.openLiveCamera(slot, cams[0].id, 640, 360, 30.0, &err)) {
            QMessageBox::warning(this, "Cámara en Vivo", QString::fromStdString(err));
        } else {
            refreshVideoPreview();
        }
    });

    connect(applyBtn, &QPushButton::clicked, this, [this]() {
        static const video::LayoutTemplate kTpls[] = {
            video::LayoutTemplate::Grid_1, video::LayoutTemplate::Grid_2, video::LayoutTemplate::Grid_3,
            video::LayoutTemplate::Grid_4, video::LayoutTemplate::Grid_5, video::LayoutTemplate::Grid_6,
            video::LayoutTemplate::Grid_8
        };
        const auto aspect = aspectCombo_->currentIndex() == 0 ? video::AspectRatioMode::Landscape_16_9
                                                              : video::AspectRatioMode::Portrait_9_16;
        const auto tpl = kTpls[layoutCombo_->currentIndex()];
        const auto pq = proxyCombo_->currentIndex() == 0 ? video::PreviewQuality::Quarter
                        : (proxyCombo_->currentIndex() == 1 ? video::PreviewQuality::Half : video::PreviewQuality::Full);
        controller_.setVideoSettings(aspect, tpl, pq);

        const size_t slotIdx = static_cast<size_t>(videoSlotSpin_->value() - 1);
        while (controller_.videoClips().size() <= slotIdx) {
            video::VideoClipTrack vc;
            vc.name = "Toma " + std::to_string(controller_.videoClips().size() + 1);
            vc.slotIndex = static_cast<uint32_t>(controller_.videoClips().size());
            controller_.videoClips().push_back(vc);
        }
        auto& clip = controller_.videoClips()[slotIdx];
        clip.color.exposure = static_cast<float>(exposureSpin_->value());
        clip.color.contrast = static_cast<float>(contrastSpin_->value());
        clip.color.saturation = static_cast<float>(satSpin_->value());
        clip.calibration.offsetMs = avOffsetSpin_->value();
        clip.calibration.driftPpm = avDriftSpin_->value();
        refreshVideoPreview();
    });

    return w;
}

QWidget* AtlasMainWindow::buildPianoRollWorkspace() {
    auto* w = new QWidget(this);
    auto* lay = new QVBoxLayout(w);

    auto* topRow = new QHBoxLayout();
    midiTrackCombo_ = new QComboBox(w);
    quantizeCombo_ = new QComboBox(w);
    quantizeCombo_->addItems({"1/4 (480)", "1/8 (240)", "1/16 (120)", "1/32 (60)"});
    quantizeCombo_->setCurrentIndex(2);
    auto* addNoteBtn = new QPushButton("+ Añadir Nota C4", w);
    auto* quantBtn = new QPushButton("Cuantizar", w);
    auto* impMidBtn = new QPushButton("Importar .MID", w);
    auto* expMidBtn = new QPushButton("Exportar .MID", w);

    topRow->addWidget(new QLabel("Pista MIDI:", w));
    topRow->addWidget(midiTrackCombo_);
    topRow->addWidget(addNoteBtn);
    topRow->addWidget(quantizeCombo_);
    topRow->addWidget(quantBtn);
    topRow->addWidget(impMidBtn);
    topRow->addWidget(expMidBtn);
    topRow->addStretch();

    pianoRollTable_ = new QTableWidget(0, 5, w);
    pianoRollTable_->setHorizontalHeaderLabels({"ID", "Inicio (Ticks)", "Duración", "Nota (MIDI)", "Velocidad"});
    pianoRollTable_->horizontalHeader()->setStretchLastSection(true);

    lay->addLayout(topRow);
    lay->addWidget(pianoRollTable_, 1);

    connect(midiTrackCombo_, QOverload<int>::of(&QComboBox::currentIndexChanged), this, [this]() { refreshPianoRollTable(); });
    connect(addNoteBtn, &QPushButton::clicked, this, [this]() {
        const size_t tid = static_cast<size_t>(midiTrackCombo_->currentIndex());
        if (tid < controller_.graph().trackCount()) {
            auto& t = controller_.graph().track(tid);
            if (t.midiClips.empty()) t.midiClips.push_back(midi::MidiClip{});
            t.midiClips[0].addNote(static_cast<int64_t>(t.midiClips[0].notes.size() * 240), 240, 60, 100, 0);
            refreshPianoRollTable();
        }
    });
    connect(quantBtn, &QPushButton::clicked, this, [this]() {
        static const int64_t kGrids[] = {480, 240, 120, 60};
        const size_t tid = static_cast<size_t>(midiTrackCombo_->currentIndex());
        if (tid < controller_.graph().trackCount() && !controller_.graph().track(tid).midiClips.empty()) {
            controller_.graph().track(tid).midiClips[0].quantize(kGrids[quantizeCombo_->currentIndex()], 1.0f, 0.0f);
            refreshPianoRollTable();
        }
    });
    connect(impMidBtn, &QPushButton::clicked, this, [this]() {
        const QString p = QFileDialog::getOpenFileName(this, "Importar MIDI", "", "MIDI Files (*.mid *.midi)");
        midi::SmfDocument doc;
        if (!p.isEmpty() && midi::readStandardMidiFile(p.toStdString(), doc)) {
            for (auto& clip : doc.tracks) {
                const size_t tid = controller_.graph().addTrack(clip.name);
                controller_.graph().track(tid).instrument = std::make_shared<midi::AtlasPianoInstrument>();
                controller_.graph().track(tid).midiClips.push_back(std::move(clip));
            }
            controller_.graph().prepare(controller_.metadata().sampleRate, controller_.metadata().bufferSize);
            refreshMixerTable();
            refreshPianoRollTable();
        }
    });
    connect(expMidBtn, &QPushButton::clicked, this, [this]() {
        const QString p = QFileDialog::getSaveFileName(this, "Exportar MIDI", "export.mid", "MIDI Files (*.mid)");
        if (!p.isEmpty()) {
            midi::SmfDocument doc;
            doc.tempoEvents.push_back({0, controller_.metadata().bpm});
            doc.timeSignatureEvents.push_back({0, 4, 4});
            for (size_t i = 0; i < controller_.graph().trackCount(); ++i) {
                for (const auto& mc : controller_.graph().track(i).midiClips) doc.tracks.push_back(mc);
            }
            midi::writeStandardMidiFile(p.toStdString(), doc);
        }
    });

    return w;
}

QWidget* AtlasMainWindow::buildMixerWorkspace() {
    auto* w = new QWidget(this);
    auto* lay = new QVBoxLayout(w);

    auto* trackBar = new QHBoxLayout();
    auto* addAudioBtn = new QPushButton("+ Pista Audio", w);
    auto* addMidiBtn = new QPushButton("+ Pista MIDI / VSTi", w);
    trackBar->addWidget(addAudioBtn);
    trackBar->addWidget(addMidiBtn);
    trackBar->addStretch();

    mixerTable_ = new QTableWidget(0, 9, w);
    mixerTable_->setHorizontalHeaderLabels({"Canal", "Entrada", "Modo", "Volumen", "Paneo", "Mute", "Solo", "Arm", "Monitor"});
    mixerTable_->horizontalHeader()->setStretchLastSection(true);

    auto* fxBox = new QGroupBox("Cadena de Insertos (JMC SIGNAL FX + VST3 Externos)", w);
    auto* fxForm = new QFormLayout(fxBox);
    fxTrackCombo_ = new QComboBox(fxBox);
    fxSlotCombo_ = new QComboBox(fxBox);
    fxBypassCheck_ = new QCheckBox("Bypass (Desactivado)", fxBox);
    fxParam0Slider_ = new QSlider(Qt::Horizontal, fxBox);
    fxParam0Slider_->setRange(0, 100);
    fxParam1Slider_ = new QSlider(Qt::Horizontal, fxBox);
    fxParam1Slider_->setRange(0, 100);
    fxParam2Slider_ = new QSlider(Qt::Horizontal, fxBox);
    fxParam2Slider_->setRange(0, 100);

    auto* fxActionsRow = new QHBoxLayout();
    auto* moveUpBtn = new QPushButton("Subir Inserto", fxBox);
    auto* moveDownBtn = new QPushButton("Bajar Inserto", fxBox);
    auto* removeFxBtn = new QPushButton("Eliminar Inserto", fxBox);
    auto* openEditorBtn = new QPushButton("Abrir Editor Nativo VST3", fxBox);
    fxActionsRow->addWidget(moveUpBtn);
    fxActionsRow->addWidget(moveDownBtn);
    fxActionsRow->addWidget(removeFxBtn);
    fxActionsRow->addWidget(openEditorBtn);

    fxForm->addRow("Pista:", fxTrackCombo_);
    fxForm->addRow("Efecto en Cadena:", fxSlotCombo_);
    fxForm->addRow("Acciones:", fxActionsRow);
    fxForm->addRow("Estado:", fxBypassCheck_);
    fxForm->addRow("Parámetro 1:", fxParam0Slider_);
    fxForm->addRow("Parámetro 2:", fxParam1Slider_);
    fxForm->addRow("Parámetro 3:", fxParam2Slider_);

    lay->addLayout(trackBar);
    lay->addWidget(mixerTable_, 1);
    lay->addWidget(fxBox);

    connect(addAudioBtn, &QPushButton::clicked, this, [this]() {
        const size_t n = controller_.graph().trackCount() + 1;
        controller_.addAudioTrack("Audio " + std::to_string(n), 0, 1);
        refreshMixerTable();
        refreshFxInspector();
        refreshSmartSessionTable();
    });
    connect(addMidiBtn, &QPushButton::clicked, this, [this]() {
        const size_t n = controller_.graph().trackCount() + 1;
        controller_.addMidiTrack("MIDI " + std::to_string(n));
        refreshMixerTable();
        refreshFxInspector();
        refreshPianoRollTable();
        refreshSmartSessionTable();
    });

    connect(moveUpBtn, &QPushButton::clicked, this, [this]() {
        const int tid = fxTrackCombo_->currentIndex();
        const int fid = fxSlotCombo_->currentIndex();
        if (tid >= 0 && fid > 0) {
            controller_.moveTrackInsert(static_cast<size_t>(tid), static_cast<size_t>(fid), static_cast<size_t>(fid - 1));
            refreshFxInspector();
            fxSlotCombo_->setCurrentIndex(fid - 1);
        }
    });
    connect(moveDownBtn, &QPushButton::clicked, this, [this]() {
        const int tid = fxTrackCombo_->currentIndex();
        const int fid = fxSlotCombo_->currentIndex();
        if (tid >= 0 && fid >= 0 && fid + 1 < fxSlotCombo_->count()) {
            controller_.moveTrackInsert(static_cast<size_t>(tid), static_cast<size_t>(fid), static_cast<size_t>(fid + 1));
            refreshFxInspector();
            fxSlotCombo_->setCurrentIndex(fid + 1);
        }
    });
    connect(removeFxBtn, &QPushButton::clicked, this, [this]() {
        const int tid = fxTrackCombo_->currentIndex();
        const int fid = fxSlotCombo_->currentIndex();
        if (tid >= 0 && fid >= 0) {
            controller_.removeTrackInsert(static_cast<size_t>(tid), static_cast<size_t>(fid));
            refreshFxInspector();
        }
    });
    connect(openEditorBtn, &QPushButton::clicked, this, [this]() {
        const int tid = fxTrackCombo_->currentIndex();
        const int fid = fxSlotCombo_->currentIndex();
        if (tid >= 0 && fid >= 0) {
            auto* hostDlg = new QWidget(nullptr, Qt::Window);
            hostDlg->setAttribute(Qt::WA_DeleteOnClose);
            hostDlg->setWindowTitle("Editor Nativo VST3");
            hostDlg->resize(720, 480);
            hostDlg->show();
            if (!controller_.openVst3Editor(static_cast<size_t>(tid), static_cast<size_t>(fid),
                                            reinterpret_cast<void*>(hostDlg->winId()))) {
                hostDlg->close();
                QMessageBox::information(this, "Editor VST3", "El inserto seleccionado no expone vista GUI nativa VST3.");
            }
        }
    });

    auto applyFxUi = [this]() {
        const size_t tid = static_cast<size_t>(fxTrackCombo_->currentIndex());
        const size_t fid = static_cast<size_t>(fxSlotCombo_->currentIndex());
        if (tid < controller_.graph().trackCount() && fid < controller_.graph().track(tid).inserts.size()) {
            auto& fx = controller_.graph().track(tid).inserts[fid];
            fx->setBypassed(fxBypassCheck_->isChecked());
            fx->setParameterNormalized(0, fxParam0Slider_->value() / 100.0);
            fx->setParameterNormalized(1, fxParam1Slider_->value() / 100.0);
            fx->setParameterNormalized(2, fxParam2Slider_->value() / 100.0);
            controller_.graph().recalculatePdc();
        }
    };

    connect(fxTrackCombo_, QOverload<int>::of(&QComboBox::currentIndexChanged), this, [this]() { refreshFxInspector(); });
    connect(fxSlotCombo_, QOverload<int>::of(&QComboBox::currentIndexChanged), this, [this]() {
        const size_t tid = static_cast<size_t>(fxTrackCombo_->currentIndex());
        const size_t fid = static_cast<size_t>(fxSlotCombo_->currentIndex());
        if (tid < controller_.graph().trackCount() && fid < controller_.graph().track(tid).inserts.size()) {
            auto& fx = controller_.graph().track(tid).inserts[fid];
            fxBypassCheck_->setChecked(fx->isBypassed());
            fxParam0Slider_->setValue(static_cast<int>(fx->getParameterNormalized(0) * 100.0));
            fxParam1Slider_->setValue(static_cast<int>(fx->getParameterNormalized(1) * 100.0));
            fxParam2Slider_->setValue(static_cast<int>(fx->getParameterNormalized(2) * 100.0));
        }
    });
    connect(fxBypassCheck_, &QCheckBox::toggled, this, applyFxUi);
    connect(fxParam0Slider_, &QSlider::valueChanged, this, applyFxUi);
    connect(fxParam1Slider_, &QSlider::valueChanged, this, applyFxUi);
    connect(fxParam2Slider_, &QSlider::valueChanged, this, applyFxUi);

    return w;
}

QWidget* AtlasMainWindow::buildSmartSessionWorkspace() {
    auto* w = new QWidget(this);
    auto* lay = new QVBoxLayout(w);
    auto* addBackBtn = new QPushButton("+ Añadir Pista de Acompañamiento / Stem (Excluida del Lienzo de Video)", w);
    smartSessionTable_ = new QTableWidget(0, 4, w);
    smartSessionTable_->setHorizontalHeaderLabels({"Pista", "Tipo", "Acompañamiento (No ocupa video)", "Instrumento"});
    smartSessionTable_->horizontalHeader()->setStretchLastSection(true);
    lay->addWidget(addBackBtn);
    lay->addWidget(smartSessionTable_, 1);

    connect(addBackBtn, &QPushButton::clicked, this, [this]() {
        const size_t tid = controller_.graph().addTrack("Acompañamiento " + std::to_string(controller_.graph().trackCount() + 1));
        controller_.graph().track(tid).isBackingTrack = true;
        controller_.graph().attachDefaultSignalFx(tid, true);
        controller_.graph().prepare(controller_.metadata().sampleRate, controller_.metadata().bufferSize);
        refreshMixerTable();
        refreshSmartSessionTable();
    });
    return w;
}

QWidget* AtlasMainWindow::buildPluginBrowserWorkspace() {
    auto* w = new QWidget(this);
    auto* lay = new QVBoxLayout(w);

    auto* row = new QHBoxLayout();
    pluginSearchEdit_ = new QLineEdit(w);
    pluginSearchEdit_->setPlaceholderText("Buscar VST3 (ej. MANTRA, Ozone, Piano, Drums)...");
    pluginInstOnlyCheck_ = new QCheckBox("Solo Instrumentos (VSTi)", w);
    auto* scanBtn = new QPushButton("Escanear VST3 (Fuera de Proceso)", w);
    row->addWidget(pluginSearchEdit_, 1);
    row->addWidget(pluginInstOnlyCheck_);
    row->addWidget(scanBtn);

    pluginTable_ = new QTableWidget(0, 5, w);
    pluginTable_->setHorizontalHeaderLabels({"Nombre", "Fabricante", "Tipo", "Estado", "Ruta"});
    pluginTable_->horizontalHeader()->setStretchLastSection(true);
    pluginTable_->setSelectionBehavior(QAbstractItemView::SelectRows);
    pluginTable_->setSelectionMode(QAbstractItemView::SingleSelection);

    auto* insertRow = new QHBoxLayout();
    pluginTargetTrackCombo_ = new QComboBox(w);
    auto* insertFxBtn = new QPushButton("Insertar Efecto VST3 en Pista", w);
    auto* loadInstBtn = new QPushButton("Cargar Instrumento VSTi en Pista", w);
    insertRow->addWidget(new QLabel("Pista Destino:", w));
    insertRow->addWidget(pluginTargetTrackCombo_);
    insertRow->addWidget(insertFxBtn);
    insertRow->addWidget(loadInstBtn);
    insertRow->addStretch();

    lay->addLayout(row);
    lay->addLayout(insertRow);
    lay->addWidget(pluginTable_, 1);

    connect(insertFxBtn, &QPushButton::clicked, this, [this]() {
        const int r = pluginTable_->currentRow();
        const int tid = pluginTargetTrackCombo_->currentIndex();
        if (r < 0 || tid < 0) return;
        const QString uid = pluginTable_->item(r, 0)->data(Qt::UserRole).toString();
        const QString path = pluginTable_->item(r, 4)->text();
        std::string err;
        if (!controller_.insertVst3Effect(static_cast<size_t>(tid), path.toStdString(), uid.toStdString(), &err)) {
            QMessageBox::warning(this, "Insertar VST3", QString::fromStdString(err));
        } else {
            refreshFxInspector();
        }
    });
    connect(loadInstBtn, &QPushButton::clicked, this, [this]() {
        const int r = pluginTable_->currentRow();
        const int tid = pluginTargetTrackCombo_->currentIndex();
        if (r < 0 || tid < 0) return;
        const QString uid = pluginTable_->item(r, 0)->data(Qt::UserRole).toString();
        const QString path = pluginTable_->item(r, 4)->text();
        std::string err;
        if (!controller_.loadVst3Instrument(static_cast<size_t>(tid), path.toStdString(), uid.toStdString(), &err)) {
            QMessageBox::warning(this, "Cargar VSTi", QString::fromStdString(err));
        } else {
            refreshSmartSessionTable();
        }
    });

    connect(pluginSearchEdit_, &QLineEdit::textChanged, this, [this]() { refreshPluginTable(); });
    connect(pluginInstOnlyCheck_, &QCheckBox::toggled, this, [this]() { refreshPluginTable(); });
    connect(scanBtn, &QPushButton::clicked, this, [this]() {
        const QString scanner = QApplication::applicationDirPath() +
#ifdef _WIN32
            "/atlas_plugin_scanner.exe";
#else
            "/atlas_plugin_scanner";
#endif
        const size_t found = controller_.pluginRegistry().scanDirectories(
            vst3::PluginRegistry::defaultSearchPaths(), scanner.toStdString());
        refreshPluginTable();
        QMessageBox::information(this, "Escaneo VST3", QString("Escaneo aislado completado. Plugins válidos encontrados: %1").arg(found));
    });

    return w;
}

QWidget* AtlasMainWindow::buildExportWorkspace() {
    auto* w = new QWidget(this);
    auto* lay = new QVBoxLayout(w);
    auto* box = new QGroupBox("Exportación Unificada del Máster (Audio Master Primero -> Composición MP4)", w);
    auto* form = new QFormLayout(box);

    exportFormatCombo_ = new QComboBox(box);
    exportFormatCombo_->addItems({"WAV 32-bit Float (Máster Unificado)", "MP4 1080p (Video + Máster Unificado)"});
    exportFpsCombo_ = new QComboBox(box);
    exportFpsCombo_->addItems({"30 FPS", "60 FPS"});
    exportDurationSpin_ = new QSpinBox(box);
    exportDurationSpin_->setRange(1, 3600);
    exportDurationSpin_->setValue(5);
    exportDurationSpin_->setSuffix(" s");
    exportPathEdit_ = new QLineEdit(QString::fromStdString((atlas::core::paths::exportsDir() / "atlas_master_export.wav").string()), box);
    auto* exportBtn = new QPushButton("Exportar Máster Unificado", box);
    exportStatusLabel_ = new QLabel("Listo. La exportación usa exactamente el mismo grafo de audio que la reproducción.", box);

    form->addRow("Formato:", exportFormatCombo_);
    form->addRow("FPS (MP4):", exportFpsCombo_);
    form->addRow("Duración Rango:", exportDurationSpin_);
    form->addRow("Archivo Salida:", exportPathEdit_);
    form->addRow(exportBtn);
    form->addRow("Estado:", exportStatusLabel_);

    lay->addWidget(box);
    lay->addStretch();

    connect(exportFormatCombo_, QOverload<int>::of(&QComboBox::currentIndexChanged), this, [this](int idx) {
        exportPathEdit_->setText(QString::fromStdString((atlas::core::paths::exportsDir() / (idx == 0 ? "atlas_master_export.wav" : "atlas_master_export.mp4")).string()));
    });
    connect(exportBtn, &QPushButton::clicked, this, [this]() {
        video::UnifiedExportSettings s;
        s.format = exportFormatCombo_->currentIndex() == 0 ? video::ExportFormat::WAV : video::ExportFormat::MP4;
        s.outputPath = exportPathEdit_->text().toStdString();
        s.rangeStartSample = 0;
        s.rangeTotalSamples = static_cast<SamplePos>(controller_.metadata().sampleRate * exportDurationSpin_->value());
        s.maxTailSamples = static_cast<SamplePos>(controller_.metadata().sampleRate * 2.0);
        s.audioBlockSize = controller_.metadata().bufferSize;
        s.aspect = controller_.videoCompositor().aspect();
        s.layout = controller_.videoCompositor().layout();
        s.fps = exportFpsCombo_->currentIndex() == 0 ? 30u : 60u;

        const auto res = controller_.exportUnifiedMaster(s);
        exportStatusLabel_->setText(res.success
            ? QString("EXPORTACIÓN COMPLETADA: %1 (%2 frames audio)").arg(QString::fromStdString(res.finalOutputPath)).arg(res.renderedAudioFrames)
            : QString("ERROR: %1").arg(QString::fromStdString(res.errorMessage)));
    });

    return w;
}

QWidget* AtlasMainWindow::buildSystemWorkspace() {
    auto* w = new QWidget(this);
    auto* lay = new QVBoxLayout(w);
    auto* refreshBtn = new QPushButton("Actualizar Diagnóstico de Hardware, Latencia y Licencias", w);
    systemDiagText_ = new QTextEdit(w);
    systemDiagText_->setReadOnly(true);
    systemDiagText_->setStyleSheet("font-family: Consolas, monospace;");
    lay->addWidget(refreshBtn);
    lay->addWidget(systemDiagText_, 1);
    connect(refreshBtn, &QPushButton::clicked, this, [this]() { refreshSystemDiagnostics(); });
    return w;
}

void AtlasMainWindow::refreshAudioDeviceList() {
    deviceCombo_->clear();
    const auto devs = controller_.listAudioDevices(backendCombo_->currentText().toStdString());
    for (const auto& d : devs) {
        deviceCombo_->addItem(QString::fromStdString(d.name), QString::fromStdString(d.id));
    }
}

void AtlasMainWindow::refreshCameraDeviceList() {
    cameraList_->clear();
    const auto cams = video::enumerateVideoCaptureDevices();
    if (cams.empty()) {
        cameraList_->addItem("(No se detectaron cámaras físicas/OBS/SCRCPY en este entorno)");
    }
    for (const auto& c : cams) {
        cameraList_->addItem(QString::fromStdString(c.name + (c.isVirtualCamera ? " [Virtual Cam]" : " [Física]")));
    }
}

void AtlasMainWindow::refreshMixerTable() {
    const auto& g = controller_.graph();
    mixerTable_->setRowCount(static_cast<int>(g.trackCount()));
    fxTrackCombo_->blockSignals(true);
    midiTrackCombo_->blockSignals(true);
    if (pluginTargetTrackCombo_) pluginTargetTrackCombo_->blockSignals(true);
    fxTrackCombo_->clear();
    midiTrackCombo_->clear();
    if (pluginTargetTrackCombo_) pluginTargetTrackCombo_->clear();

    for (size_t i = 0; i < g.trackCount(); ++i) {
        const auto& t = g.track(i);
        fxTrackCombo_->addItem(QString::fromStdString(t.name));
        midiTrackCombo_->addItem(QString::fromStdString(t.name));
        if (pluginTargetTrackCombo_) pluginTargetTrackCombo_->addItem(QString::fromStdString(t.name));

        mixerTable_->setItem(static_cast<int>(i), 0, new QTableWidgetItem(QString::fromStdString(t.name)));

        auto* inSpin = new QSpinBox(mixerTable_);
        inSpin->setRange(1, 64);
        inSpin->setPrefix("IN ");
        inSpin->setValue(static_cast<int>(t.inputChannelOffset) + 1);
        connect(inSpin, QOverload<int>::of(&QSpinBox::valueChanged), this, [this, i](int v) {
            if (i < controller_.graph().trackCount()) {
                controller_.setTrackInput(i, static_cast<ChannelCount>(v - 1), controller_.graph().track(i).recordChannels);
            }
        });
        mixerTable_->setCellWidget(static_cast<int>(i), 1, inSpin);

        auto* modeCombo = new QComboBox(mixerTable_);
        modeCombo->addItems({"Mono", "Estéreo"});
        modeCombo->setCurrentIndex(t.recordChannels >= 2 ? 1 : 0);
        connect(modeCombo, QOverload<int>::of(&QComboBox::currentIndexChanged), this, [this, i](int idx) {
            if (i < controller_.graph().trackCount()) {
                controller_.setTrackInput(i, controller_.graph().track(i).inputChannelOffset, idx == 1 ? 2 : 1);
            }
        });
        mixerTable_->setCellWidget(static_cast<int>(i), 2, modeCombo);

        mixerTable_->setItem(static_cast<int>(i), 3, new QTableWidgetItem(QString::number(t.gainLinear, 'f', 2)));
        mixerTable_->setItem(static_cast<int>(i), 4, new QTableWidgetItem(QString::number(t.pan, 'f', 2)));

        auto makeToggle = [&](bool init, auto setter) {
            auto* cb = new QCheckBox(mixerTable_);
            cb->setChecked(init);
            connect(cb, &QCheckBox::toggled, this, setter);
            return cb;
        };
        mixerTable_->setCellWidget(static_cast<int>(i), 5, makeToggle(t.mute, [this, i](bool v) { controller_.graph().track(i).mute = v; }));
        mixerTable_->setCellWidget(static_cast<int>(i), 6, makeToggle(t.solo, [this, i](bool v) { controller_.graph().track(i).solo = v; }));
        mixerTable_->setCellWidget(static_cast<int>(i), 7, makeToggle(t.recordArmed, [this, i](bool v) { controller_.graph().track(i).recordArmed = v; }));
        mixerTable_->setCellWidget(static_cast<int>(i), 8, makeToggle(t.inputMonitoring, [this, i](bool v) { controller_.graph().track(i).inputMonitoring = v; }));
    }

    fxTrackCombo_->blockSignals(false);
    midiTrackCombo_->blockSignals(false);
    if (pluginTargetTrackCombo_) pluginTargetTrackCombo_->blockSignals(false);
}

void AtlasMainWindow::refreshFxInspector() {
    fxSlotCombo_->blockSignals(true);
    fxSlotCombo_->clear();
    const size_t tid = static_cast<size_t>(fxTrackCombo_->currentIndex());
    if (tid < controller_.graph().trackCount()) {
        for (const auto& fx : controller_.graph().track(tid).inserts) {
            fxSlotCombo_->addItem(QString::fromStdString(std::string(fx->name())));
        }
    }
    fxSlotCombo_->blockSignals(false);
    if (fxSlotCombo_->count() > 0) {
        fxSlotCombo_->setCurrentIndex(0);
        const auto& fx = controller_.graph().track(tid).inserts[0];
        fxBypassCheck_->setChecked(fx->isBypassed());
        fxParam0Slider_->setValue(static_cast<int>(fx->getParameterNormalized(0) * 100.0));
        fxParam1Slider_->setValue(static_cast<int>(fx->getParameterNormalized(1) * 100.0));
        fxParam2Slider_->setValue(static_cast<int>(fx->getParameterNormalized(2) * 100.0));
    }
}

void AtlasMainWindow::refreshPianoRollTable() {
    pianoRollTable_->setRowCount(0);
    const size_t tid = static_cast<size_t>(midiTrackCombo_->currentIndex());
    if (tid >= controller_.graph().trackCount() || controller_.graph().track(tid).midiClips.empty()) return;
    const auto& notes = controller_.graph().track(tid).midiClips[0].notes;
    pianoRollTable_->setRowCount(static_cast<int>(notes.size()));
    for (size_t i = 0; i < notes.size(); ++i) {
        pianoRollTable_->setItem(static_cast<int>(i), 0, new QTableWidgetItem(QString::number(notes[i].id)));
        pianoRollTable_->setItem(static_cast<int>(i), 1, new QTableWidgetItem(QString::number(notes[i].startTick)));
        pianoRollTable_->setItem(static_cast<int>(i), 2, new QTableWidgetItem(QString::number(notes[i].durationTicks)));
        pianoRollTable_->setItem(static_cast<int>(i), 3, new QTableWidgetItem(QString::number(notes[i].pitch)));
        pianoRollTable_->setItem(static_cast<int>(i), 4, new QTableWidgetItem(QString::number(notes[i].velocity)));
    }
}

void AtlasMainWindow::refreshSmartSessionTable() {
    const auto& g = controller_.graph();
    smartSessionTable_->setRowCount(static_cast<int>(g.trackCount()));
    for (size_t i = 0; i < g.trackCount(); ++i) {
        const auto& t = g.track(i);
        smartSessionTable_->setItem(static_cast<int>(i), 0, new QTableWidgetItem(QString::fromStdString(t.name)));
        smartSessionTable_->setItem(static_cast<int>(i), 1, new QTableWidgetItem(t.instrument ? "MIDI / VSTi" : "Audio"));
        smartSessionTable_->setItem(static_cast<int>(i), 2, new QTableWidgetItem(t.isBackingTrack ? "SI (Excluida de video)" : "NO"));
        smartSessionTable_->setItem(static_cast<int>(i), 3, new QTableWidgetItem(t.instrument ? QString::fromStdString(std::string(t.instrument->name())) : "-"));
    }
}

void AtlasMainWindow::refreshPluginTable() {
    const auto list = controller_.pluginRegistry().search(
        pluginSearchEdit_->text().toStdString(),
        pluginInstOnlyCheck_->isChecked(),
        true);
    pluginTable_->setRowCount(static_cast<int>(list.size()));
    for (size_t i = 0; i < list.size(); ++i) {
        auto* nameItem = new QTableWidgetItem(QString::fromStdString(list[i].name));
        nameItem->setData(Qt::UserRole, QString::fromStdString(list[i].uidHex));
        pluginTable_->setItem(static_cast<int>(i), 0, nameItem);
        pluginTable_->setItem(static_cast<int>(i), 1, new QTableWidgetItem(QString::fromStdString(list[i].vendor)));
        pluginTable_->setItem(static_cast<int>(i), 2, new QTableWidgetItem(list[i].isInstrument ? "Instrumento" : "Efecto"));
        pluginTable_->setItem(static_cast<int>(i), 3, new QTableWidgetItem(list[i].quarantined ? "CUARENTENA" : "OK"));
        pluginTable_->setItem(static_cast<int>(i), 4, new QTableWidgetItem(QString::fromStdString(list[i].bundlePath)));
    }
}

void AtlasMainWindow::refreshVideoPreview() {
    const auto frame = controller_.renderVideoPreviewFrame();
    if (!frame.valid()) return;
    QImage img(frame.pixels.data(), static_cast<int>(frame.width), static_cast<int>(frame.height),
               static_cast<int>(frame.width * 4), QImage::Format_RGBA8888);
    videoPreviewLabel_->setPixmap(QPixmap::fromImage(img).scaled(
        videoPreviewLabel_->size(), Qt::KeepAspectRatio, Qt::SmoothTransformation));
}

void AtlasMainWindow::refreshSystemDiagnostics() {
    const auto caps = video::detectHardwareCapabilities();
    const auto lat = controller_.currentLatency();
    const auto res = controller_.resourceMonitor().sample();
    const auto& tel = controller_.telemetry();

    std::ostringstream ss;
    ss << std::fixed << std::setprecision(2);
    ss << "=== JMC STUDIO ATLAS NEXT-GEN — SISTEMA Y DIAGNÓSTICO ===\n\n"
       << "[Hardware Detectado]\n"
       << "  CPU Cores Lógicos    : " << caps.cpuLogicalCores << "\n"
       << "  RAM Total Sistema    : " << caps.totalSystemRamMB << " MB\n"
       << "  Encoder Preferido    : " << caps.preferredVideoEncoder << "\n";
    for (const auto& g : caps.gpus) {
        ss << "  GPU DXGI             : " << g.name << " (" << g.dedicatedVramMB << " MB VRAM)\n";
    }
    ss << "\n[Audio y Desglose de Latencia]\n"
       << "  Driver In + Out      : " << (lat.driverInputSamples + lat.driverOutputSamples) << " muestras (" << lat.driverRoundTripMs() << " ms)\n"
       << "  Búfer Motor          : " << lat.engineBufferSamples << " muestras (" << lat.engineMs() << " ms)\n"
       << "  Plugin PDC           : " << lat.pluginPdcSamples << " muestras (" << lat.pluginPdcMs() << " ms)\n"
       << "  XRuns / Drops        : " << tel.xrunCount.load() << " / " << tel.diskDropSampleCount.load() << "\n"
       << "  Callback Avg/P99/Max : " << tel.avgCallbackUs() << " / " << tel.percentileCallbackUs(0.99)
       << " / " << tel.maxCallbackUs.load() << " µs\n"
       << "  RAM Proceso          : " << res.residentMemoryMB << " MB (Peak: " << res.peakMemoryMB << " MB)\n\n"
       << "[Cumplimiento de Licencias Comerciales]\n"
       << "  - Steinberg VST3 SDK 3.8.1 : MIT License (Copyright (c) 2025 Steinberg Media Technologies GmbH)\n"
       << "  - Steinberg ASIO           : Licencia Propietaria Gratuita (acuerdo comercial requerido antes de distribución)\n"
       << "  - Qt 6                     : LGPL v3 (enlace dinámico DLL)\n"
       << "  - FFmpeg                   : LGPL v2.1+ (enlace dinámico sin componentes GPL)\n";

    systemDiagText_->setPlainText(QString::fromStdString(ss.str()));
}

void AtlasMainWindow::onTelemetryTick() {
    const double sec = controller_.clock().positionSeconds();
    const double qn = controller_.clock().positionQuarterNotes();
    const int bar = static_cast<int>(qn / 4.0) + 1;
    const int beat = static_cast<int>(std::fmod(qn, 4.0)) + 1;
    const int mins = static_cast<int>(sec) / 60;
    const double remSec = sec - mins * 60;

    timecodeLabel_->setText(QString("%1:%2 | Bar %3.%4")
        .arg(mins, 2, 10, QChar('0'))
        .arg(remSec, 6, 'f', 3, QChar('0'))
        .arg(bar).arg(beat));

    const auto& tel = controller_.telemetry();
    meterL_->setValue(static_cast<int>(std::clamp(tel.masterPeakL.load() * 100.0f, 0.0f, 100.0f)));
    meterR_->setValue(static_cast<int>(std::clamp(tel.masterPeakR.load() * 100.0f, 0.0f, 100.0f)));
    telemetryLabel_->setText(QString("DSP: %1% | XRuns: %2 | Max: %3 µs")
        .arg(tel.dspLoadPercent(), 0, 'f', 1)
        .arg(tel.xrunCount.load())
        .arg(tel.maxCallbackUs.load()));

    // Live preview follows the transport: refresh at the UI timer rate while playing/recording.
    if (controller_.isPlaying() || controller_.isRecording()) {
        refreshVideoPreview();
    }
}

} // namespace atlas::ui
