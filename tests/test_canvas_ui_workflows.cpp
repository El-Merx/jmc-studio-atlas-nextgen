#include "AtlasMainWindow.hpp"

#include <QApplication>
#include <QTest>

#include <cmath>
#include <filesystem>
#include <iostream>

int main(int argc, char** argv) {
    QApplication app(argc, argv);

    atlas::ui::AtlasMainWindow win;
    win.show();
    QApplication::processEvents();

    // 1. Navigate all 9 workspaces via real UI method
    for (int i = 0; i < 9; ++i) {
        win.selectWorkspace(i);
        QApplication::processEvents();
    }

    // 2. Real Transport widget interactions (Play, Stop, BPM, Time Signature 3/4)
    win.bpmSpin()->setValue(138.0);
    win.timeSigCombo()->setCurrentText("3/4");
    QApplication::processEvents();
    if (std::abs(win.controller().metadata().bpm - 138.0) > 0.01 ||
        win.controller().metadata().timeSigNum != 3 ||
        win.controller().metadata().timeSigDen != 4) {
        std::cerr << "[FAIL] UI BPM / TimeSignature controls did not propagate to engine\n";
        return 1;
    }

    QTest::mouseClick(win.playButton(), Qt::LeftButton);
    QApplication::processEvents();
    if (!win.controller().isPlaying()) {
        std::cerr << "[FAIL] Clicking Play button did not start transport\n";
        return 2;
    }
    QTest::mouseClick(win.stopButton(), Qt::LeftButton);
    QApplication::processEvents();
    if (win.controller().isPlaying()) {
        std::cerr << "[FAIL] Clicking Stop button did not stop transport\n";
        return 3;
    }

    // 3. CRIT-09 regression: Dynamic FX Inspector + QSignalBlocker anti-corruption on FX switch
    win.selectWorkspace(4); // Mixer & FX
    QApplication::processEvents();
    win.fxTrackCombo()->setCurrentIndex(0);
    win.fxSlotCombo()->setCurrentIndex(0);
    QApplication::processEvents();

    auto& inserts = win.controller().graph().track(0).inserts;
    if (inserts.size() < 2 || win.fxParamSliders().empty()) {
        std::cerr << "[FAIL] Dynamic FX Inspector did not generate parameter sliders\n";
        return 4;
    }
    const double fx1Param0Before = inserts[1]->getParameterNormalized(0);
    win.fxParamSliders()[0]->setValue(850); // 0.85 on FX slot 0
    QApplication::processEvents();

    // Switch to FX slot 1 and back to slot 0 via real QComboBox
    win.fxSlotCombo()->setCurrentIndex(1);
    QApplication::processEvents();
    const double fx1Param0After = inserts[1]->getParameterNormalized(0);
    if (std::abs(fx1Param0After - fx1Param0Before) > 1e-3) {
        std::cerr << "[FAIL] CRIT-09 regression: switching FX slot corrupted slot 1 param0 ("
                  << fx1Param0Before << " -> " << fx1Param0After << ")\n";
        return 5;
    }
    if (std::abs(inserts[0]->getParameterNormalized(0) - 0.85) > 0.01) {
        std::cerr << "[FAIL] Dynamic FX slider did not update slot 0 param0\n";
        return 6;
    }

    // 4. Real 2D PianoRollCanvasWidget mouse interaction (insert note)
    win.selectWorkspace(3); // Piano Roll
    QApplication::processEvents();
    const size_t trackIdx = win.pianoRollWidget()->trackIndex();
    const size_t notesBefore = win.controller().graph().track(trackIdx).midiClips.empty()
        ? 0 : win.controller().graph().track(trackIdx).midiClips.front().notes.size();
    QTest::mouseClick(win.pianoRollWidget(), Qt::LeftButton, Qt::NoModifier, QPoint(140, 120));
    QApplication::processEvents();
    const size_t notesAfter = win.controller().graph().track(trackIdx).midiClips.empty()
        ? 0 : win.controller().graph().track(trackIdx).midiClips.front().notes.size();
    if (notesAfter <= notesBefore) {
        std::cerr << "[FAIL] PianoRollCanvasWidget left-click did not insert MIDI note\n";
        return 7;
    }

    // 5. Real TimelineArrangerWidget clip split at playhead
    win.selectWorkspace(2); // Timeline & Video
    QApplication::processEvents();
    {
        atlas::graph::AudioClip clip;
        clip.channels = 1;
        clip.timelineStart = 0;
        clip.samples.assign(1, std::vector<float>(48000, 0.25f));
        auto guard = win.controller().graph().beginStructuralMutation();
        win.controller().graph().track(0).clips.push_back(std::move(clip));
    }
    win.timelineWidget()->setSelectedTrack(0);
    win.controller().clock().setPosition(24000);
    if (!win.timelineWidget()->splitClipAtPlayhead() || win.controller().graph().track(0).clips.size() < 2) {
        std::cerr << "[FAIL] TimelineArrangerWidget::splitClipAtPlayhead failed\n";
        return 8;
    }

    // 6. Export workspace real-time bounce checkbox (HIGH-08)
    win.selectWorkspace(7);
    QApplication::processEvents();
    QTest::mouseClick(win.exportRealTimeCheck(), Qt::LeftButton, Qt::NoModifier,
                      QPoint(8, win.exportRealTimeCheck()->height() / 2));
    QApplication::processEvents();
    if (!win.exportRealTimeCheck()->isChecked()) {
        std::cerr << "[FAIL] Export real-time bounce checkbox did not toggle\n";
        return 9;
    }

    // 7. Project JSON v2 save/load round-trip
    const auto tmpProj = (std::filesystem::temp_directory_path() / "atlas_ui_workflow_test.atlasproj").string();
    if (!win.controller().saveProject(tmpProj) || !win.controller().loadProject(tmpProj)) {
        std::cerr << "[FAIL] Project save/load round-trip failed\n";
        return 10;
    }
    std::filesystem::remove(tmpProj);

    std::cout << "[PASS] test_canvas_ui_workflows (real QtTest widget interactions, CRIT-09 anti-corruption, PianoRoll, Timeline split)\n";
    return 0;
}
