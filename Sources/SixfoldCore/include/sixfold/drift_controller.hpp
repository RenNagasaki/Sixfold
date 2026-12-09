#pragma once

#include <cstddef>

namespace sixfold {

// PI controller on the low-pass smoothed fill error, measured in seconds of input. The loop
// bandwidth (rad/s) starts wide so the drift is learned within seconds, then narrows towards
// kFinalBandwidth so fill noise barely moves the drift estimate. Output audio thread only.
class DriftController {
public:
    static constexpr double kMaxCorrection = 2000e-6;
    static constexpr double kFillTimeConstantSec = 0.05;
    static constexpr double kInitialBandwidth = 1.5;
    static constexpr double kInitialHoldSec = 4.0;
    static constexpr double kBandwidthTimeConstantSec = 3.0;
    static constexpr double kFinalBandwidth = 0.05;
    static constexpr double kDamping = 1.0;

    DriftController(double nominalRatio, double outputRate, double targetFill);

    double update(double estimatedFill, std::size_t outputFrames);

    double ratio() const { return ratio_; }
    double nominalRatio() const { return nominalRatio_; }
    double driftPpm() const { return integral_ * 1e6; }
    double smoothedFill() const { return smoothedFill_; }
    double target() const { return target_; }
    double bandwidth() const;

    void setTarget(double frames) { target_ = frames; }
    void freeze(bool frozen);
    bool frozen() const { return frozen_; }

    void reset();

private:
    double nominalRatio_;
    double outputRate_;
    double inputRate_;
    double target_;
    double ratio_;
    double smoothedFill_ = 0.0;
    double integral_ = 0.0;
    double lockedSec_ = 0.0;
    bool hasFill_ = false;
    bool frozen_ = false;
};

}
