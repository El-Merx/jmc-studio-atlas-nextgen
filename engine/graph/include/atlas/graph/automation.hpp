#pragma once

#include "atlas/core/types.hpp"

#include <algorithm>
#include <vector>

namespace atlas::graph {

enum class AutomationCurve : uint32_t {
    Linear = 0,
    SmoothStep = 1,
    Hold = 2
};

struct AutomationPoint {
    SamplePos samplePos{0};
    float value{0.0f};
    AutomationCurve curve{AutomationCurve::Linear};
};

/// Sample-accurate, RT-safe parameter automation lane (zero heap allocations during evaluateAt()).
class AutomationLane {
public:
    void addPoint(SamplePos pos, float value, AutomationCurve curve = AutomationCurve::Linear) {
        points_.push_back(AutomationPoint{pos < 0 ? 0 : pos, value, curve});
        std::sort(points_.begin(), points_.end(),
                  [](const AutomationPoint& a, const AutomationPoint& b) {
                      return a.samplePos < b.samplePos;
                  });
    }

    void clear() { points_.clear(); }
    [[nodiscard]] bool empty() const noexcept { return points_.empty(); }
    [[nodiscard]] const std::vector<AutomationPoint>& points() const noexcept { return points_; }

    /// Strictly RT-safe sample-accurate evaluation.
    [[nodiscard]] float evaluateAt(SamplePos pos, float defaultValue) const noexcept {
        if (points_.empty()) {
            return defaultValue;
        }
        if (pos <= points_.front().samplePos) {
            return points_.front().value;
        }
        if (pos >= points_.back().samplePos) {
            return points_.back().value;
        }

        // Binary search for segment [a, b] containing pos (O(log N), zero allocs)
        size_t lo = 0;
        size_t hi = points_.size() - 1;
        while (lo + 1 < hi) {
            const size_t mid = (lo + hi) >> 1;
            if (points_[mid].samplePos <= pos) {
                lo = mid;
            } else {
                hi = mid;
            }
        }

        const auto& a = points_[lo];
        const auto& b = points_[hi];
        if (a.curve == AutomationCurve::Hold || b.samplePos <= a.samplePos) {
            return a.value;
        }

        double t = static_cast<double>(pos - a.samplePos) / static_cast<double>(b.samplePos - a.samplePos);
        if (a.curve == AutomationCurve::SmoothStep) {
            t = t * t * (3.0 - 2.0 * t);
        }
        return static_cast<float>(static_cast<double>(a.value) + (static_cast<double>(b.value) - static_cast<double>(a.value)) * t);
    }

private:
    std::vector<AutomationPoint> points_;
};

} // namespace atlas::graph
