#pragma once

#include <atomic>
#include <cstdint>

namespace sixfold {

// The input side publishes (frames written, callback time); the output side extrapolates
// the ring fill to its own callback time. Times are callback times in seconds.
class FillEstimator {
public:
    FillEstimator() = default;
    FillEstimator(const FillEstimator&) = delete;
    FillEstimator& operator=(const FillEstimator&) = delete;

    void onWrite(std::uint64_t totalFramesWritten, double callbackTimeSec);
    double estimate(std::uint64_t totalFramesRead, double callbackTimeSec, double inputRate) const;
    bool hasWrite() const;

    void reset();

private:
    static constexpr int kMaxReadAttempts = 16;

    std::atomic<std::uint64_t> sequence_{0};
    std::atomic<std::uint64_t> written_{0};
    std::atomic<double> writeTime_{0.0};

    mutable std::uint64_t lastWritten_ = 0;
    mutable double lastWriteTime_ = 0.0;
    mutable bool hasLast_ = false;
};

}
