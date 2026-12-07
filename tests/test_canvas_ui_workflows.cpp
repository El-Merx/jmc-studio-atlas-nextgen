#include "AtlasMainWindow.hpp"

#include <QComboBox>
#include <QPushButton>
#include <QTableWidget>
#include <QtTest/QtTest>
#include <filesystem>

namespace fs = std::filesystem;

class TestCanvasUiWorkflows : public QObject {
    Q_OBJECT

private slots:
    void endToEndCanvasWorkflow() {
        const fs::path workDir = fs::temp_directory_path() / "atlas_qt_ui_test";
        std::error_code ec;
        fs::remove_all(workDir, ec);
        fs::create_directories(workDir, ec);

        atlas::ui::AtlasMainWindow win;
        win.show();
        QVERIFY(QTest::qWaitForWindowExposed(&win));

        // 1. Navigate all 9 CANVAS workspaces without crashes
        for (int ws = 0; ws < 9; ++ws) {
            win.selectWorkspace(ws);
            QCoreApplication::processEvents();
        }

        // 2. Add Audio and MIDI tracks via real UI buttons in Mixer workspace
        win.selectWorkspace(4);
        const size_t initialTracks = win.controller().graph().trackCount();
        QPushButton* addAudioBtn = nullptr;
        QPushButton* addMidiBtn = nullptr;
        for (auto* btn : win.findChildren<QPushButton*>()) {
            if (btn->text() == "+ Pista Audio") addAudioBtn = btn;
            if (btn->text() == "+ Pista MIDI / VSTi") addMidiBtn = btn;
        }
        QVERIFY(addAudioBtn != nullptr);
        QVERIFY(addMidiBtn != nullptr);
        QTest::mouseClick(addAudioBtn, Qt::LeftButton);
        QTest::mouseClick(addMidiBtn, Qt::LeftButton);
        QCOMPARE(win.controller().graph().trackCount(), initialTracks + 2);

        // 3. Configure multichannel audio engine + record/play transport
        QVERIFY(win.controller().openAudioEngine("sim", "", 48000.0, 256, 8, 4));
        QCOMPARE(win.controller().activeInputChannels(), static_cast<atlas::ChannelCount>(8));
        win.controller().setRecordingDirectory(workDir.string());
        win.controller().play();
        QVERIFY(win.controller().isPlaying());
        QTest::qWait(80);
        win.controller().stop();
        QVERIFY(!win.controller().isPlaying());

        // 4. Piano Roll: add note and quantize via real UI buttons
        win.selectWorkspace(3);
        QPushButton* addNoteBtn = nullptr;
        QPushButton* quantBtn = nullptr;
        for (auto* btn : win.findChildren<QPushButton*>()) {
            if (btn->text().contains("Añadir Nota")) addNoteBtn = btn;
            if (btn->text() == "Cuantizar") quantBtn = btn;
        }
        QVERIFY(addNoteBtn != nullptr);
        QVERIFY(quantBtn != nullptr);
        QTest::mouseClick(addNoteBtn, Qt::LeftButton);
        QTest::mouseClick(quantBtn, Qt::LeftButton);

        // 5. Insert REAL compiled VST3 Effect & VST3 Synth, reorder, and verify persistence across save/load
        const std::string refBundle = ATLAS_REF_VST3_BUNDLE_PATH;
        std::string err;
        QVERIFY2(win.controller().insertVst3Effect(0, refBundle, "41544C534741494E44454C4159303031", &err), err.c_str());
        QVERIFY2(win.controller().loadVst3Instrument(1, refBundle, "41544C5353594E544856535433303032", &err), err.c_str());

        const size_t lastInsert = win.controller().graph().track(0).inserts.size() - 1;
        QVERIFY(win.controller().graph().track(0).inserts[lastInsert]->setParameterNormalized(100, 0.35));
        QVERIFY(win.controller().moveTrackInsert(0, lastInsert, 0));

        const std::string projPath = (workDir / "ui_workflow.atlasproj").string();
        QVERIFY(win.controller().saveProject(projPath));
        QVERIFY(win.controller().loadProject(projPath));

        // Confirm VST3 effect at slot 0 and its custom parameter value (0.35) survived save/reopen!
        QVERIFY(!win.controller().graph().track(0).inserts.empty());
        QCOMPARE(std::string(win.controller().graph().track(0).inserts[0]->name()), std::string("AtlasRefGainDelay"));
        QVERIFY(std::abs(win.controller().graph().track(0).inserts[0]->getParameterNormalized(100) - 0.35) < 1e-3);
        QVERIFY(win.controller().graph().track(1).instrument != nullptr);
        QCOMPARE(std::string(win.controller().graph().track(1).instrument->name()), std::string("AtlasRefSynth"));

        // 6. Export Unified WAV Master
        atlas::video::UnifiedExportSettings wavSet;
        wavSet.format = atlas::video::ExportFormat::WAV;
        wavSet.outputPath = (workDir / "ui_export.wav").string();
        wavSet.rangeStartSample = 0;
        wavSet.rangeTotalSamples = 24000;
        wavSet.maxTailSamples = 4800;
        wavSet.audioBlockSize = 256;
        const auto res = win.controller().exportUnifiedMaster(wavSet);
        QVERIFY2(res.success, res.errorMessage.c_str());
        QVERIFY(fs::exists(wavSet.outputPath, ec));

        win.controller().closeAudioEngine();
        fs::remove_all(workDir, ec);
    }
};

QTEST_MAIN(TestCanvasUiWorkflows)
#include "test_canvas_ui_workflows.moc"
