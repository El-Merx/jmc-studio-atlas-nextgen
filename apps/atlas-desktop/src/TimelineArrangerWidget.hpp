#pragma once

#include "AtlasSessionController.hpp"

#include <QWidget>

namespace atlas::ui {

/// Interactive multitrack audio, MIDI, and video timeline arranger widget (CRIT-09).
/// Renders real min/max audio clip waveforms, MIDI note previews, video slot clips,
/// automation lanes, bar/beat ruler, and supports interactive playhead seek, clip drag,
/// clip split at playhead, and Shift+Click volume automation breakpoints.
class TimelineArrangerWidget final : public QWidget {
    Q_OBJECT

public:
    explicit TimelineArrangerWidget(AtlasSessionController* controller, QWidget* parent = nullptr);

    void setPixelsPerSecond(double pps);
    [[nodiscard]] double pixelsPerSecond() const noexcept { return pixelsPerSecond_; }

    /// Splits the selected audio clip (or any clip under the playhead on the selected track) at the playhead.
    bool splitClipAtPlayhead();
    void setSelectedTrack(int trackIdx);
    [[nodiscard]] int selectedTrack() const noexcept { return selectedTrack_; }

signals:
    void playheadChanged(double seconds);
    void selectionChanged(int trackIdx);
    void timelineEdited();

protected:
    void paintEvent(QPaintEvent* event) override;
    void mousePressEvent(QMouseEvent* event) override;
    void mouseMoveEvent(QMouseEvent* event) override;
    void mouseReleaseEvent(QMouseEvent* event) override;
    void wheelEvent(QWheelEvent* event) override;
    void keyPressEvent(QKeyEvent* event) override;

private:
    static constexpr int kHeaderWidth = 148;
    static constexpr int kRulerHeight = 28;
    static constexpr int kTrackHeight = 56;
    static constexpr int kVideoHeight = 36;

    [[nodiscard]] double xToSeconds(int x) const noexcept;
    [[nodiscard]] int secondsToX(double sec) const noexcept;

    AtlasSessionController* controller_{nullptr};
    double pixelsPerSecond_{90.0};
    double scrollOffsetSec_{0.0};
    int selectedTrack_{0};

    bool scrubbingRuler_{false};
    bool draggingClip_{false};
    int dragTrackIdx_{-1};
    int dragClipIdx_{-1};
    int dragStartX_{0};
    SamplePos dragOrigStartSample_{0};
};

} // namespace atlas::ui
