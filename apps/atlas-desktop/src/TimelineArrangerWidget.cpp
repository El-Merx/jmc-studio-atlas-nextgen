#include "TimelineArrangerWidget.hpp"

#include <QKeyEvent>
#include <QMouseEvent>
#include <QPainter>
#include <QPainterPath>
#include <QWheelEvent>

#include <algorithm>
#include <cmath>
#include <filesystem>

namespace atlas::ui {

TimelineArrangerWidget::TimelineArrangerWidget(AtlasSessionController* controller, QWidget* parent)
    : QWidget(parent), controller_(controller) {
    setMinimumHeight(240);
    setFocusPolicy(Qt::StrongFocus);
    setMouseTracking(true);
}

void TimelineArrangerWidget::setPixelsPerSecond(double pps) {
    pixelsPerSecond_ = std::clamp(pps, 20.0, 600.0);
    update();
}

void TimelineArrangerWidget::setSelectedTrack(int trackIdx) {
    selectedTrack_ = std::max(0, trackIdx);
    update();
}

double TimelineArrangerWidget::xToSeconds(int x) const noexcept {
    return std::max(0.0, scrollOffsetSec_ + static_cast<double>(x - kHeaderWidth) / pixelsPerSecond_);
}

int TimelineArrangerWidget::secondsToX(double sec) const noexcept {
    return kHeaderWidth + static_cast<int>(std::llround((sec - scrollOffsetSec_) * pixelsPerSecond_));
}

bool TimelineArrangerWidget::splitClipAtPlayhead() {
    if (!controller_) return false;
    auto& g = controller_->graph();
    if (selectedTrack_ < 0 || static_cast<size_t>(selectedTrack_) >= g.trackCount()) return false;
    const SamplePos splitPos = controller_->clock().position();

    auto guard = g.beginStructuralMutation();
    auto& clips = g.track(static_cast<size_t>(selectedTrack_)).clips;
    for (size_t i = 0; i < clips.size(); ++i) {
        auto& c = clips[i];
        const SamplePos cEnd = c.timelineStart + static_cast<SamplePos>(c.lengthFrames());
        if (splitPos > c.timelineStart + 64 && splitPos < cEnd - 64) {
            const size_t splitOffset = static_cast<size_t>(splitPos - c.timelineStart);
            graph::AudioClip right;
            right.channels = c.channels;
            right.timelineStart = splitPos;
            right.sourceFilePath = c.sourceFilePath;
            right.sourceOffsetFrames = c.sourceOffsetFrames + static_cast<SamplePos>(splitOffset);
            right.samples.resize(c.samples.size());
            for (size_t ch = 0; ch < c.samples.size(); ++ch) {
                if (splitOffset < c.samples[ch].size()) {
                    right.samples[ch].assign(c.samples[ch].begin() + static_cast<std::ptrdiff_t>(splitOffset),
                                             c.samples[ch].end());
                    c.samples[ch].resize(splitOffset);
                }
            }
            clips.insert(clips.begin() + static_cast<std::ptrdiff_t>(i + 1), std::move(right));
            emit timelineEdited();
            update();
            return true;
        }
    }
    return false;
}

void TimelineArrangerWidget::paintEvent(QPaintEvent*) {
    QPainter p(this);
    p.setRenderHint(QPainter::Antialiasing, true);
    p.fillRect(rect(), QColor(18, 20, 26));

    if (!controller_) return;
    const auto& g = controller_->graph();
    const double sr = std::max(1.0, controller_->metadata().sampleRate);
    const auto tm = g.tempoMap();

    // 1. Ruler background
    p.fillRect(0, 0, width(), kRulerHeight, QColor(28, 32, 42));
    p.fillRect(0, 0, kHeaderWidth, height(), QColor(24, 27, 36));
    p.setPen(QColor(55, 62, 78));
    p.drawLine(0, kRulerHeight, width(), kRulerHeight);
    p.drawLine(kHeaderWidth, 0, kHeaderWidth, height());

    // Beat / Second grid & ruler ticks
    const double bpm = std::max(20.0, controller_->metadata().bpm);
    const double secPerBeat = 60.0 / bpm;
    const double maxVisibleSec = scrollOffsetSec_ + static_cast<double>(std::max(1, width() - kHeaderWidth)) / pixelsPerSecond_;
    const int firstBeat = std::max(0, static_cast<int>(std::floor(scrollOffsetSec_ / secPerBeat)));
    const int lastBeat = static_cast<int>(std::ceil(maxVisibleSec / secPerBeat)) + 1;
    const uint32_t tsNum = std::max<uint32_t>(1, controller_->metadata().timeSigNum);

    for (int b = firstBeat; b <= lastBeat; ++b) {
        const double tSec = b * secPerBeat;
        const int x = secondsToX(tSec);
        if (x < kHeaderWidth) continue;
        const bool isBar = (b % static_cast<int>(tsNum)) == 0;
        p.setPen(isBar ? QColor(65, 74, 92) : QColor(34, 38, 48));
        p.drawLine(x, kRulerHeight, x, height());
        if (isBar) {
            p.setPen(QColor(175, 190, 215));
            const int barNum = (b / static_cast<int>(tsNum)) + 1;
            p.drawText(x + 4, 18, QString("%1.1").arg(barNum));
        }
    }

    // 2. Audio / MIDI tracks
    int y = kRulerHeight;
    for (size_t ti = 0; ti < g.trackCount() && y < height(); ++ti) {
        const auto& t = g.track(ti);
        const bool isSel = (static_cast<int>(ti) == selectedTrack_);
        p.fillRect(0, y, kHeaderWidth, kTrackHeight, isSel ? QColor(40, 52, 76) : QColor(26, 30, 40));
        p.setPen(QColor(50, 56, 70));
        p.drawLine(0, y + kTrackHeight - 1, width(), y + kTrackHeight - 1);

        // Header label
        p.setPen(QColor(225, 232, 245));
        p.drawText(QRect(8, y + 6, kHeaderWidth - 16, 20), Qt::AlignLeft | Qt::AlignVCenter,
                   QString::fromStdString(t.name));
        p.setPen(QColor(130, 148, 175));
        const QString badge = t.instrument ? "MIDI/VSTi" : (t.isBackingTrack ? "Backing" : "Audio");
        p.drawText(QRect(8, y + 28, kHeaderWidth - 16, 18), Qt::AlignLeft | Qt::AlignVCenter,
                   QString("%1  %2%3").arg(badge, t.recordArmed.load() ? "[REC] " : "", t.mute.load() ? "[M]" : ""));

        // Clip region
        p.save();
        p.setClipRect(kHeaderWidth, y, width() - kHeaderWidth, kTrackHeight);

        // Audio clips with real min/max waveform peaks
        for (const auto& clip : t.clips) {
            const size_t frames = clip.lengthFrames();
            if (frames == 0) continue;
            const double startSec = static_cast<double>(clip.timelineStart) / sr;
            const double durSec = static_cast<double>(frames) / sr;
            const int x0 = secondsToX(startSec);
            const int x1 = secondsToX(startSec + durSec);
            if (x1 < kHeaderWidth || x0 > width()) continue;
            const QRect clipRect(x0, y + 4, std::max(4, x1 - x0), kTrackHeight - 8);
            p.fillRect(clipRect, t.isBackingTrack ? QColor(52, 72, 95, 210) : QColor(36, 98, 128, 215));
            p.setPen(QColor(95, 195, 235));
            p.drawRect(clipRect);

            // Real min/max waveform rendering
            if (!clip.samples.empty() && !clip.samples[0].empty()) {
                const auto& ch0 = clip.samples[0];
                const int pxStart = std::max(kHeaderWidth, clipRect.left());
                const int pxEnd = std::min(width(), clipRect.right());
                const float midY = static_cast<float>(clipRect.center().y());
                const float halfH = static_cast<float>(clipRect.height()) * 0.42f;
                p.setPen(QColor(180, 235, 255));
                for (int px = pxStart; px < pxEnd; ++px) {
                    const double frac0 = static_cast<double>(px - clipRect.left()) / std::max(1, clipRect.width());
                    const double frac1 = static_cast<double>(px + 1 - clipRect.left()) / std::max(1, clipRect.width());
                    const size_t s0 = std::min(frames - 1, static_cast<size_t>(std::max(0.0, frac0) * frames));
                    const size_t s1 = std::min(frames, std::max(s0 + 1, static_cast<size_t>(std::max(0.0, frac1) * frames)));
                    float mn = 0.0f, mx = 0.0f;
                    const size_t step = std::max<size_t>(1, (s1 - s0) / 32);
                    for (size_t s = s0; s < s1; s += step) {
                        const float v = ch0[s];
                        if (v < mn) mn = v;
                        if (v > mx) mx = v;
                    }
                    p.drawLine(px, static_cast<int>(midY - mx * halfH), px, static_cast<int>(midY - mn * halfH));
                }
            }
            p.setPen(QColor(235, 245, 255));
            const QString cname = clip.sourceFilePath.empty()
                ? "Audio Clip"
                : QString::fromStdString(std::filesystem::path(clip.sourceFilePath).filename().string());
            p.drawText(clipRect.adjusted(4, 2, -4, -2), Qt::AlignLeft | Qt::AlignTop, cname);
        }

        // MIDI clips with note-bar preview
        for (const auto& mc : t.midiClips) {
            int64_t maxTick = 1920;
            for (const auto& n : mc.notes) maxTick = std::max(maxTick, n.startTick + n.durationTicks);
            const double startSec = static_cast<double>(mc.timelineStartSample) / sr;
            const double durSec = static_cast<double>(tm.tickToSample(maxTick, mc.ppq, sr)) / sr;
            const int x0 = secondsToX(startSec);
            const int x1 = secondsToX(startSec + std::max(0.25, durSec));
            if (x1 < kHeaderWidth || x0 > width()) continue;
            const QRect clipRect(x0, y + 4, std::max(6, x1 - x0), kTrackHeight - 8);
            p.fillRect(clipRect, QColor(92, 58, 128, 215));
            p.setPen(QColor(190, 145, 245));
            p.drawRect(clipRect);
            for (const auto& n : mc.notes) {
                const double ns = startSec + static_cast<double>(tm.tickToSample(n.startTick, mc.ppq, sr)) / sr;
                const double ne = startSec + static_cast<double>(tm.tickToSample(n.startTick + n.durationTicks, mc.ppq, sr)) / sr;
                const int nx0 = secondsToX(ns);
                const int nx1 = std::max(nx0 + 2, secondsToX(ne));
                const int ny = clipRect.bottom() - 4 - static_cast<int>((std::clamp<int>(n.pitch, 24, 96) - 24) * (clipRect.height() - 12) / 72);
                p.fillRect(nx0, ny, nx1 - nx0, 3, QColor(235, 210, 255));
            }
            p.setPen(QColor(245, 235, 255));
            p.drawText(clipRect.adjusted(4, 2, -4, -2), Qt::AlignLeft | Qt::AlignTop, QString::fromStdString(mc.name));
        }

        // Volume automation lane overlay
        const auto& pts = t.volumeAutomation.points();
        if (!pts.empty()) {
            QPainterPath path;
            for (size_t k = 0; k < pts.size(); ++k) {
                const int px = secondsToX(static_cast<double>(pts[k].samplePos) / sr);
                const float norm = std::clamp(pts[k].value / 2.0f, 0.0f, 1.0f);
                const int py = y + kTrackHeight - 6 - static_cast<int>(norm * (kTrackHeight - 12));
                if (k == 0) path.moveTo(px, py);
                else path.lineTo(px, py);
                p.setBrush(QColor(255, 200, 70));
                p.setPen(Qt::NoPen);
                p.drawEllipse(QPoint(px, py), 3, 3);
            }
            p.setBrush(Qt::NoBrush);
            p.setPen(QPen(QColor(255, 200, 70), 1.5));
            p.drawPath(path);
        }

        p.restore();
        y += kTrackHeight;
    }

    // 3. Video clip tracks (active slots)
    for (const auto& vc : controller_->videoClips()) {
        if (vc.sourcePath.empty() || y >= height()) continue;
        p.fillRect(0, y, kHeaderWidth, kVideoHeight, QColor(34, 28, 40));
        p.setPen(QColor(220, 185, 240));
        p.drawText(QRect(8, y + 4, kHeaderWidth - 16, kVideoHeight - 8), Qt::AlignLeft | Qt::AlignVCenter,
                   QString("VID S%1: %2").arg(vc.slotIndex + 1).arg(QString::fromStdString(vc.name)));
        const int x0 = secondsToX(vc.timelineStartSec);
        const int x1 = secondsToX(vc.timelineStartSec + std::max(0.25, vc.durationSec));
        const QRect vr(std::max(kHeaderWidth, x0), y + 4, std::max(6, x1 - std::max(kHeaderWidth, x0)), kVideoHeight - 8);
        p.fillRect(vr, QColor(125, 68, 92, 210));
        p.setPen(QColor(240, 155, 195));
        p.drawRect(vr);
        p.drawText(vr.adjusted(4, 2, -4, -2), Qt::AlignLeft | Qt::AlignVCenter,
                   QString("%1 (%2 fps)").arg(QString::fromStdString(vc.name)).arg(vc.sourceFps, 0, 'f', 0));
        y += kVideoHeight;
    }

    // 4. Playhead line
    const double playSec = static_cast<double>(controller_->clock().position()) / sr;
    const int playX = secondsToX(playSec);
    if (playX >= kHeaderWidth && playX <= width()) {
        p.setPen(QPen(QColor(255, 85, 85), 2));
        p.drawLine(playX, 0, playX, height());
        QPolygon tri;
        tri << QPoint(playX - 6, 0) << QPoint(playX + 6, 0) << QPoint(playX, 10);
        p.setBrush(QColor(255, 85, 85));
        p.setPen(Qt::NoPen);
        p.drawPolygon(tri);
    }
}

void TimelineArrangerWidget::mousePressEvent(QMouseEvent* event) {
    if (!controller_) return;
    const int x = static_cast<int>(event->position().x());
    const int y = static_cast<int>(event->position().y());
    const double sr = std::max(1.0, controller_->metadata().sampleRate);

    if (y <= kRulerHeight && x >= kHeaderWidth) {
        scrubbingRuler_ = true;
        const double sec = xToSeconds(x);
        controller_->clock().setPosition(static_cast<SamplePos>(std::llround(sec * sr)));
        emit playheadChanged(sec);
        update();
        return;
    }

    const int trackIdx = (y - kRulerHeight) / kTrackHeight;
    if (trackIdx >= 0 && static_cast<size_t>(trackIdx) < controller_->graph().trackCount()) {
        selectedTrack_ = trackIdx;
        emit selectionChanged(selectedTrack_);

        // Shift+Click adds a volume automation point on this track
        if ((event->modifiers() & Qt::ShiftModifier) && x >= kHeaderWidth) {
            const double sec = xToSeconds(x);
            const int localY = (y - kRulerHeight) - trackIdx * kTrackHeight;
            const float norm = std::clamp(1.0f - static_cast<float>(localY - 6) / static_cast<float>(kTrackHeight - 12), 0.0f, 1.0f);
            auto guard = controller_->graph().beginStructuralMutation();
            controller_->graph().track(static_cast<size_t>(trackIdx)).volumeAutomation.addPoint(
                static_cast<SamplePos>(std::llround(sec * sr)), norm * 2.0f, graph::AutomationCurve::Linear);
            emit timelineEdited();
            update();
            return;
        }

        // Hit-test audio clip for drag-to-move
        if (x >= kHeaderWidth) {
            const double clickSec = xToSeconds(x);
            const auto& clips = controller_->graph().track(static_cast<size_t>(trackIdx)).clips;
            for (size_t ci = 0; ci < clips.size(); ++ci) {
                const double s0 = static_cast<double>(clips[ci].timelineStart) / sr;
                const double s1 = s0 + static_cast<double>(clips[ci].lengthFrames()) / sr;
                if (clickSec >= s0 && clickSec <= s1) {
                    draggingClip_ = true;
                    dragTrackIdx_ = trackIdx;
                    dragClipIdx_ = static_cast<int>(ci);
                    dragStartX_ = x;
                    dragOrigStartSample_ = clips[ci].timelineStart;
                    break;
                }
            }
        }
        update();
    }
}

void TimelineArrangerWidget::mouseMoveEvent(QMouseEvent* event) {
    if (!controller_) return;
    const int x = static_cast<int>(event->position().x());
    const double sr = std::max(1.0, controller_->metadata().sampleRate);

    if (scrubbingRuler_) {
        const double sec = xToSeconds(x);
        controller_->clock().setPosition(static_cast<SamplePos>(std::llround(sec * sr)));
        emit playheadChanged(sec);
        update();
    } else if (draggingClip_ && dragTrackIdx_ >= 0 && dragClipIdx_ >= 0) {
        const double deltaSec = static_cast<double>(x - dragStartX_) / pixelsPerSecond_;
        const SamplePos newStart = std::max<SamplePos>(0, dragOrigStartSample_ + static_cast<SamplePos>(std::llround(deltaSec * sr)));
        auto guard = controller_->graph().beginStructuralMutation();
        auto& g = controller_->graph();
        if (static_cast<size_t>(dragTrackIdx_) < g.trackCount() &&
            static_cast<size_t>(dragClipIdx_) < g.track(static_cast<size_t>(dragTrackIdx_)).clips.size()) {
            g.track(static_cast<size_t>(dragTrackIdx_)).clips[static_cast<size_t>(dragClipIdx_)].timelineStart = newStart;
        }
        update();
    }
}

void TimelineArrangerWidget::mouseReleaseEvent(QMouseEvent*) {
    if (draggingClip_) {
        draggingClip_ = false;
        emit timelineEdited();
    }
    scrubbingRuler_ = false;
}

void TimelineArrangerWidget::wheelEvent(QWheelEvent* event) {
    if (event->modifiers() & Qt::ControlModifier) {
        const double factor = event->angleDelta().y() > 0 ? 1.15 : 0.87;
        setPixelsPerSecond(pixelsPerSecond_ * factor);
    } else {
        const double deltaSec = -static_cast<double>(event->angleDelta().y()) / (pixelsPerSecond_ * 2.0);
        scrollOffsetSec_ = std::max(0.0, scrollOffsetSec_ + deltaSec);
        update();
    }
}

void TimelineArrangerWidget::keyPressEvent(QKeyEvent* event) {
    if (event->key() == Qt::Key_S) {
        splitClipAtPlayhead();
    } else {
        QWidget::keyPressEvent(event);
    }
}

} // namespace atlas::ui
