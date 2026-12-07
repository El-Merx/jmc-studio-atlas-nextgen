#include "PianoRollCanvasWidget.hpp"

#include <QKeyEvent>
#include <QMouseEvent>
#include <QPainter>

#include <algorithm>
#include <cmath>

namespace atlas::ui {

namespace {
bool isBlackKey(int pitch) {
    const int m = pitch % 12;
    return m == 1 || m == 3 || m == 6 || m == 8 || m == 10;
}
QString pitchName(int pitch) {
    static const char* kNames[12] = {"C", "C#", "D", "D#", "E", "F", "F#", "G", "G#", "A", "A#", "B"};
    return QString("%1%2").arg(kNames[pitch % 12]).arg((pitch / 12) - 1);
}
} // namespace

PianoRollCanvasWidget::PianoRollCanvasWidget(AtlasSessionController* controller, QWidget* parent)
    : QWidget(parent), controller_(controller) {
    setMinimumHeight(340);
    setFocusPolicy(Qt::StrongFocus);
    setMouseTracking(true);
}

void PianoRollCanvasWidget::setTrackIndex(size_t trackIdx) {
    trackIdx_ = trackIdx;
    selectedNote_ = -1;
    update();
}

void PianoRollCanvasWidget::setGridTicks(int64_t gridTicks) {
    gridTicks_ = std::max<int64_t>(30, gridTicks);
    update();
}

int PianoRollCanvasWidget::tickToX(int64_t tick) const noexcept {
    return kKeyWidth + static_cast<int>(std::llround(static_cast<double>(tick) * pixelsPerTick_));
}

int64_t PianoRollCanvasWidget::xToTick(int x) const noexcept {
    return std::max<int64_t>(0, static_cast<int64_t>(std::llround(static_cast<double>(x - kKeyWidth) / pixelsPerTick_)));
}

int PianoRollCanvasWidget::pitchToY(int pitch) const noexcept {
    return kRulerHeight + (kMaxPitch - pitch) * kRowHeight;
}

int PianoRollCanvasWidget::yToPitch(int y) const noexcept {
    const int row = (y - kRulerHeight) / kRowHeight;
    return std::clamp(kMaxPitch - row, kMinPitch, kMaxPitch);
}

int64_t PianoRollCanvasWidget::snapTick(int64_t tick) const noexcept {
    if (gridTicks_ <= 1) return std::max<int64_t>(0, tick);
    return std::max<int64_t>(0, (tick / gridTicks_) * gridTicks_);
}

void PianoRollCanvasWidget::paintEvent(QPaintEvent*) {
    QPainter p(this);
    p.fillRect(rect(), QColor(18, 20, 26));
    if (!controller_) return;

    const int gridBottom = height() - kVelocityHeight;

    // 1. Piano rows + keyboard
    for (int pitch = kMinPitch; pitch <= kMaxPitch; ++pitch) {
        const int y = pitchToY(pitch);
        if (y + kRowHeight < kRulerHeight || y > gridBottom) continue;
        const bool black = isBlackKey(pitch);
        p.fillRect(kKeyWidth, y, width() - kKeyWidth, kRowHeight, black ? QColor(20, 22, 30) : QColor(26, 30, 39));
        p.setPen(QColor(34, 38, 48));
        p.drawLine(kKeyWidth, y + kRowHeight - 1, width(), y + kRowHeight - 1);

        // Keyboard key
        p.fillRect(0, y, kKeyWidth - 1, kRowHeight - 1, black ? QColor(32, 34, 42) : QColor(215, 220, 230));
        if (pitch % 12 == 0) {
            p.setPen(QColor(30, 34, 45));
            p.drawText(QRect(4, y, kKeyWidth - 8, kRowHeight), Qt::AlignLeft | Qt::AlignVCenter, pitchName(pitch));
        }
    }

    // 2. Vertical musical grid lines + ruler
    p.fillRect(0, 0, width(), kRulerHeight, QColor(28, 32, 42));
    const int64_t maxTick = xToTick(width()) + 480;
    for (int64_t t = 0; t <= maxTick; t += gridTicks_) {
        const int x = tickToX(t);
        if (x < kKeyWidth) continue;
        const bool isBar = (t % 1920) == 0;
        const bool isBeat = (t % 480) == 0;
        p.setPen(isBar ? QColor(75, 86, 108) : (isBeat ? QColor(48, 54, 68) : QColor(30, 34, 44)));
        p.drawLine(x, kRulerHeight, x, gridBottom);
        if (isBar) {
            p.setPen(QColor(185, 200, 225));
            p.drawText(x + 3, 15, QString("Bar %1").arg((t / 1920) + 1));
        }
    }

    // 3. Velocity lane background
    p.fillRect(0, gridBottom, width(), kVelocityHeight, QColor(15, 17, 23));
    p.setPen(QColor(58, 66, 82));
    p.drawLine(0, gridBottom, width(), gridBottom);
    p.setPen(QColor(145, 160, 185));
    p.drawText(QRect(4, gridBottom + 4, kKeyWidth - 8, kVelocityHeight - 8), Qt::AlignCenter, "VEL");

    // 4. Notes & velocity stalks
    const auto& g = controller_->graph();
    if (trackIdx_ >= g.trackCount() || g.track(trackIdx_).midiClips.empty()) return;
    const auto& notes = g.track(trackIdx_).midiClips.front().notes;

    for (size_t i = 0; i < notes.size(); ++i) {
        const auto& n = notes[i];
        const int x0 = tickToX(n.startTick);
        const int x1 = std::max(x0 + 6, tickToX(n.startTick + n.durationTicks));
        const int y = pitchToY(n.pitch);
        const bool sel = (static_cast<int>(i) == selectedNote_);

        if (y >= kRulerHeight && y + kRowHeight <= gridBottom) {
            const QRect nr(x0, y + 1, x1 - x0, kRowHeight - 2);
            p.fillRect(nr, sel ? QColor(255, 165, 60) : QColor(85, 185, 245));
            p.setPen(sel ? QColor(255, 230, 170) : QColor(185, 235, 255));
            p.drawRect(nr);
        }

        // Velocity bar
        const int vh = std::max(3, static_cast<int>(n.velocity) * (kVelocityHeight - 10) / 127);
        p.fillRect(x0, height() - vh - 4, 6, vh, sel ? QColor(255, 175, 70) : QColor(110, 195, 245));
    }
}

void PianoRollCanvasWidget::mousePressEvent(QMouseEvent* event) {
    if (!controller_) return;
    const int x = static_cast<int>(event->position().x());
    const int y = static_cast<int>(event->position().y());
    const int gridBottom = height() - kVelocityHeight;

    // Click on piano keyboard -> live audition note
    if (x < kKeyWidth && y >= kRulerHeight && y < gridBottom) {
        const uint8_t p = static_cast<uint8_t>(yToPitch(y));
        controller_->midiInput().injectEvent(midi::MidiEvent::noteOn(0, 0, p, 100));
        return;
    }

    auto& g = controller_->graph();
    if (trackIdx_ >= g.trackCount()) return;

    // Click in velocity lane
    if (y >= gridBottom && x >= kKeyWidth && !g.track(trackIdx_).midiClips.empty()) {
        const auto& notes = g.track(trackIdx_).midiClips.front().notes;
        for (size_t i = 0; i < notes.size(); ++i) {
            const int nx = tickToX(notes[i].startTick);
            if (std::abs(x - nx) <= 8) {
                selectedNote_ = static_cast<int>(i);
                draggingVelocity_ = true;
                const uint8_t vel = static_cast<uint8_t>(std::clamp(
                    (height() - 4 - y) * 127 / std::max(1, kVelocityHeight - 10), 1, 127));
                {
                    auto guard = g.beginStructuralMutation();
                    g.track(trackIdx_).midiClips.front().notes[i].velocity = vel;
                }
                emit notesChanged();
                update();
                return;
            }
        }
        return;
    }

    if (y < kRulerHeight || x < kKeyWidth) return;

    // Hit-test existing notes
    if (!g.track(trackIdx_).midiClips.empty()) {
        const auto& notes = g.track(trackIdx_).midiClips.front().notes;
        for (size_t i = 0; i < notes.size(); ++i) {
            const int x0 = tickToX(notes[i].startTick);
            const int x1 = std::max(x0 + 6, tickToX(notes[i].startTick + notes[i].durationTicks));
            const int ny = pitchToY(notes[i].pitch);
            if (x >= x0 && x <= x1 && y >= ny && y <= ny + kRowHeight) {
                if (event->button() == Qt::RightButton) {
                    controller_->removeMidiNote(trackIdx_, i);
                    selectedNote_ = -1;
                    emit notesChanged();
                    update();
                    return;
                }
                selectedNote_ = static_cast<int>(i);
                dragStartX_ = x;
                dragOrigTick_ = notes[i].startTick;
                dragOrigDur_ = notes[i].durationTicks;
                dragOrigPitch_ = notes[i].pitch;
                resizingNote_ = (x >= x1 - 6);
                draggingNote_ = !resizingNote_;
                update();
                return;
            }
        }
    }

    // Left-click on empty grid -> insert new note snapped to grid
    if (event->button() == Qt::LeftButton) {
        const int64_t tick = snapTick(xToTick(x));
        const uint8_t pitch = static_cast<uint8_t>(yToPitch(y));
        controller_->addMidiNote(trackIdx_, tick, std::max<int64_t>(gridTicks_, 240), pitch, 100, 0);
        if (!g.track(trackIdx_).midiClips.empty()) {
            selectedNote_ = static_cast<int>(g.track(trackIdx_).midiClips.front().notes.size()) - 1;
        }
        emit notesChanged();
        update();
    }
}

void PianoRollCanvasWidget::mouseMoveEvent(QMouseEvent* event) {
    if (!controller_ || selectedNote_ < 0) return;
    const int x = static_cast<int>(event->position().x());
    const int y = static_cast<int>(event->position().y());

    if (draggingVelocity_) {
        const uint8_t vel = static_cast<uint8_t>(std::clamp(
            (height() - 4 - y) * 127 / std::max(1, kVelocityHeight - 10), 1, 127));
        auto& g = controller_->graph();
        if (trackIdx_ < g.trackCount() && !g.track(trackIdx_).midiClips.empty() &&
            static_cast<size_t>(selectedNote_) < g.track(trackIdx_).midiClips.front().notes.size()) {
            auto guard = g.beginStructuralMutation();
            g.track(trackIdx_).midiClips.front().notes[static_cast<size_t>(selectedNote_)].velocity = vel;
            update();
        }
    } else if (draggingNote_) {
        const int64_t dTick = static_cast<int64_t>(std::llround(static_cast<double>(x - dragStartX_) / pixelsPerTick_));
        const int64_t newTick = snapTick(dragOrigTick_ + dTick);
        const uint8_t newPitch = static_cast<uint8_t>(yToPitch(y));
        controller_->moveMidiNote(trackIdx_, static_cast<size_t>(selectedNote_), newTick, newPitch);
        update();
    } else if (resizingNote_) {
        const int64_t dTick = static_cast<int64_t>(std::llround(static_cast<double>(x - dragStartX_) / pixelsPerTick_));
        const int64_t newDur = std::max<int64_t>(gridTicks_, snapTick(dragOrigDur_ + dTick));
        controller_->resizeMidiNote(trackIdx_, static_cast<size_t>(selectedNote_), newDur);
        update();
    }
}

void PianoRollCanvasWidget::mouseReleaseEvent(QMouseEvent*) {
    if (draggingNote_ || resizingNote_ || draggingVelocity_) {
        draggingNote_ = false;
        resizingNote_ = false;
        draggingVelocity_ = false;
        emit notesChanged();
    }
}

void PianoRollCanvasWidget::keyPressEvent(QKeyEvent* event) {
    if ((event->key() == Qt::Key_Delete || event->key() == Qt::Key_Backspace) && selectedNote_ >= 0 && controller_) {
        controller_->removeMidiNote(trackIdx_, static_cast<size_t>(selectedNote_));
        selectedNote_ = -1;
        emit notesChanged();
        update();
        return;
    }
    QWidget::keyPressEvent(event);
}

} // namespace atlas::ui
