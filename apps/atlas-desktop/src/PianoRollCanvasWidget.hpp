#pragma once

#include "AtlasSessionController.hpp"

#include <QWidget>

namespace atlas::ui {

/// Interactive 2D Piano Roll editor with vertical piano keyboard, quantizable musical grid,
/// note creation/drag/resize/delete, and bottom velocity lane (CRIT-09).
class PianoRollCanvasWidget final : public QWidget {
    Q_OBJECT

public:
    explicit PianoRollCanvasWidget(AtlasSessionController* controller, QWidget* parent = nullptr);

    void setTrackIndex(size_t trackIdx);
    [[nodiscard]] size_t trackIndex() const noexcept { return trackIdx_; }
    void setGridTicks(int64_t gridTicks);
    [[nodiscard]] int64_t gridTicks() const noexcept { return gridTicks_; }

signals:
    void notesChanged();

protected:
    void paintEvent(QPaintEvent* event) override;
    void mousePressEvent(QMouseEvent* event) override;
    void mouseMoveEvent(QMouseEvent* event) override;
    void mouseReleaseEvent(QMouseEvent* event) override;
    void keyPressEvent(QKeyEvent* event) override;

private:
    static constexpr int kKeyWidth = 56;
    static constexpr int kRulerHeight = 22;
    static constexpr int kVelocityHeight = 52;
    static constexpr int kMinPitch = 36; // C2
    static constexpr int kMaxPitch = 84; // C6
    static constexpr int kRowHeight = 14;

    [[nodiscard]] int tickToX(int64_t tick) const noexcept;
    [[nodiscard]] int64_t xToTick(int x) const noexcept;
    [[nodiscard]] int pitchToY(int pitch) const noexcept;
    [[nodiscard]] int yToPitch(int y) const noexcept;
    [[nodiscard]] int64_t snapTick(int64_t tick) const noexcept;

    AtlasSessionController* controller_{nullptr};
    size_t trackIdx_{1};
    int64_t gridTicks_{120}; // 1/16 default at 480 PPQ
    double pixelsPerTick_{0.18};

    int selectedNote_{-1};
    bool draggingNote_{false};
    bool resizingNote_{false};
    bool draggingVelocity_{false};
    int dragStartX_{0};
    int64_t dragOrigTick_{0};
    int64_t dragOrigDur_{0};
    uint8_t dragOrigPitch_{60};
};

} // namespace atlas::ui
