#include "sixfold/fill_estimator.hpp"

namespace sixfold {

void FillEstimator::onWrite(std::uint64_t totalFramesWritten, double callbackTimeSec) {
    const std::uint64_t sequence = sequence_.load(std::memory_order_relaxed);
    sequence_.store(sequence + 1, std::memory_order_relaxed);
    std::atomic_thread_fence(std::memory_order_release);
    written_.store(totalFramesWritten, std::memory_order_relaxed);
    writeTime_.store(callbackTimeSec, std::memory_order_relaxed);
    sequence_.store(sequence + 2, std::memory_order_release);
}

double FillEstimator::estimate(std::uint64_t totalFramesRead, double callbackTimeSec, double inputRate) const {
    for (int attempt = 0; attempt < kMaxReadAttempts; ++attempt) {
        const std::uint64_t before = sequence_.load(std::memory_order_acquire);
        if (before == 0) {
            break;
        }
        if ((before & 1U) != 0) {
            continue;
        }
        const std::uint64_t written = written_.load(std::memory_order_relaxed);
        const double writeTime = writeTime_.load(std::memory_order_relaxed);
        std::atomic_thread_fence(std::memory_order_acquire);
        if (sequence_.load(std::memory_order_relaxed) == before) {
            lastWritten_ = written;
            lastWriteTime_ = writeTime;
            hasLast_ = true;
            break;
        }
    }
    if (!hasLast_) {
        return -static_cast<double>(totalFramesRead);
    }
    return static_cast<double>(lastWritten_) + (callbackTimeSec - lastWriteTime_) * inputRate -
           static_cast<double>(totalFramesRead);
}

bool FillEstimator::hasWrite() const {
    return sequence_.load(std::memory_order_acquire) != 0;
}

void FillEstimator::reset() {
    sequence_.store(0, std::memory_order_relaxed);
    written_.store(0, std::memory_order_relaxed);
    writeTime_.store(0.0, std::memory_order_relaxed);
    lastWritten_ = 0;
    lastWriteTime_ = 0.0;
    hasLast_ = false;
}

}
