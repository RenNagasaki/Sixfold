#pragma once

#include <cmath>
#include <cstddef>

namespace sixfold {

// One-pole smoother, time constant 5 ms: 99 % after ~23 ms, snapped to the target after ~70 ms.
class SmoothedValue {
public:
    static constexpr double kTimeConstantSeconds = 0.005;
    static constexpr double kSnapDistance = 1e-6;

    void prepare(double sampleRate) {
        coefficient_ = 1.0 - std::exp(-1.0 / (kTimeConstantSeconds * sampleRate));
    }

    void setTarget(double target) { target_ = target; }

    void setImmediate(double value) {
        target_ = value;
        value_ = value;
    }

    double next() {
        if (value_ != target_) {
            value_ += (target_ - value_) * coefficient_;
            if (std::fabs(target_ - value_) < kSnapDistance) {
                value_ = target_;
            }
        }
        return value_;
    }

    void skip(std::size_t frames) {
        for (std::size_t i = 0; i < frames && value_ != target_; ++i) {
            next();
        }
    }

    double current() const { return value_; }
    double target() const { return target_; }
    bool isSmoothing() const { return value_ != target_; }

private:
    double coefficient_ = 1.0;
    double value_ = 0.0;
    double target_ = 0.0;
};

}
