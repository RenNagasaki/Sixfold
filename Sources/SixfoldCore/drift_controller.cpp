#include "sixfold/drift_controller.hpp"

#include <algorithm>
#include <cassert>
#include <cmath>

namespace sixfold {

DriftController::DriftController(double nominalRatio, double outputRate, double targetFill)
    : nominalRatio_(nominalRatio),
      outputRate_(outputRate),
      inputRate_(nominalRatio * outputRate),
      target_(targetFill),
      ratio_(nominalRatio) {
    assert(nominalRatio > 0.0 && outputRate > 0.0);
}

double DriftController::bandwidth() const {
    const double narrowingSec = std::max(0.0, lockedSec_ - kInitialHoldSec);
    return std::max(kFinalBandwidth, kInitialBandwidth / (1.0 + narrowingSec / kBandwidthTimeConstantSec));
}

double DriftController::update(double estimatedFill, std::size_t outputFrames) {
    const double dt = static_cast<double>(outputFrames) / outputRate_;
    if (!hasFill_ || frozen_) {
        smoothedFill_ = estimatedFill;
        hasFill_ = true;
    } else {
        smoothedFill_ += (1.0 - std::exp(-dt / kFillTimeConstantSec)) * (estimatedFill - smoothedFill_);
    }

    double correction = integral_;
    if (!frozen_) {
        const double omega = bandwidth();
        const double kp = 2.0 * kDamping * omega;
        const double ki = omega * omega;
        const double error = (smoothedFill_ - target_) / inputRate_;
        const double integral = std::clamp(integral_ + ki * error * dt, -kMaxCorrection, kMaxCorrection);
        const double unclamped = kp * error + integral;
        // Anti-windup: hold the integral while the output is saturated in the direction it would grow.
        const bool saturated = std::fabs(unclamped) > kMaxCorrection && (integral - integral_) * unclamped > 0.0;
        if (!saturated) {
            integral_ = integral;
        }
        correction = std::clamp(kp * error + integral_, -kMaxCorrection, kMaxCorrection);
        lockedSec_ += dt;
    }
    ratio_ = nominalRatio_ * (1.0 + correction);
    return ratio_;
}

void DriftController::freeze(bool frozen) {
    if (frozen_ && !frozen) {
        hasFill_ = false;
    }
    frozen_ = frozen;
}

void DriftController::reset() {
    ratio_ = nominalRatio_;
    smoothedFill_ = 0.0;
    integral_ = 0.0;
    lockedSec_ = 0.0;
    hasFill_ = false;
    frozen_ = false;
}

}
