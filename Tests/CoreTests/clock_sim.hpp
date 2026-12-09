#pragma once

#include "sixfold/drift_controller.hpp"
#include "sixfold/fill_estimator.hpp"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <random>

namespace sixfold::test {

struct DeviceClock {
    double nominalRate = 48000.0;
    double driftPpm = 0.0;
    std::size_t minBlock = 512;
    std::size_t maxBlock = 512;
    double timeOffsetSec = 0.0;
    double timeJitterSec = 0.0;
};

// Event simulation of an input and an output device clock. The input callback for a block
// fires when its last frame has been captured; the output callback for a block fires when the
// device starts playing it. Reported callback times = true time + offset + uniform [0, jitter].
class ClockSim {
public:
    ClockSim(const DeviceClock& input, const DeviceClock& output, std::uint64_t seed)
        : input_(input), output_(output), rng_(seed) {
        inputBlock_ = drawBlock(input_);
        outputBlock_ = drawBlock(output_);
    }

    double trueRate(const DeviceClock& clock) const { return clock.nominalRate * (1.0 + clock.driftPpm * 1e-6); }

    template <typename OnInput, typename OnOutput>
    void runUntil(double endSec, OnInput&& onInput, OnOutput&& onOutput) {
        for (;;) {
            const double inputTime =
                static_cast<double>(inputFrames_ + inputBlock_) / trueRate(input_);
            const double outputTime = static_cast<double>(outputFrames_) / trueRate(output_);
            const double next = std::min(inputTime, outputTime);
            if (next >= endSec) {
                now_ = endSec;
                return;
            }
            now_ = next;
            if (inputTime <= outputTime) {
                const std::size_t frames = inputBlock_;
                inputFrames_ += frames;
                inputBlock_ = drawBlock(input_);
                onInput(frames, reportedTime(input_, inputTime));
            } else {
                const std::size_t frames = outputBlock_;
                outputFrames_ += frames;
                outputBlock_ = drawBlock(output_);
                onOutput(frames, reportedTime(output_, outputTime));
            }
        }
    }

    double now() const { return now_; }

private:
    std::size_t drawBlock(const DeviceClock& clock) {
        if (clock.minBlock == clock.maxBlock) {
            return clock.minBlock;
        }
        std::uniform_int_distribution<std::size_t> blocks(clock.minBlock, clock.maxBlock);
        return blocks(rng_);
    }

    double reportedTime(const DeviceClock& clock, double trueTime) {
        double jitter = 0.0;
        if (clock.timeJitterSec > 0.0) {
            std::uniform_real_distribution<double> late(0.0, clock.timeJitterSec);
            jitter = late(rng_);
        }
        return trueTime + clock.timeOffsetSec + jitter;
    }

    DeviceClock input_;
    DeviceClock output_;
    std::mt19937_64 rng_;
    std::uint64_t inputFrames_ = 0;
    std::uint64_t outputFrames_ = 0;
    std::size_t inputBlock_ = 0;
    std::size_t outputBlock_ = 0;
    double now_ = 0.0;
};

struct CounterRouteConfig {
    double inputRate = 48000.0;
    double outputRate = 48000.0;
    std::size_t maxInputBlock = 512;
    std::size_t maxOutputBlock = 512;
    double safetyMs = 2.0;
};

// The Route's clock-domain bridge with fill counters only (no audio): priming, drift control,
// excess discard and underrun/overrun detection against the real ring availability.
class CounterRoute {
public:
    explicit CounterRoute(const CounterRouteConfig& config)
        : config_(config),
          controller_(config.inputRate / config.outputRate, config.outputRate, computeTarget(config)) {
        const double maxRatio = config.inputRate / config.outputRate * (1.0 + DriftController::kMaxCorrection);
        const double maxBlock = static_cast<double>(std::max(config.maxInputBlock, config.maxOutputBlock));
        const double maxTarget = maxBlock * maxRatio + maxBlock + 0.020 * config.inputRate;
        capacity_ = std::max<std::uint64_t>(
            8192, static_cast<std::uint64_t>(std::ceil(4.0 * maxTarget + 2.0 * maxBlock)));
    }

    static double computeTarget(const CounterRouteConfig& config) {
        return static_cast<double>(config.maxOutputBlock) * config.inputRate / config.outputRate +
               static_cast<double>(config.maxInputBlock) + config.safetyMs * 1e-3 * config.inputRate;
    }

    void onInput(std::size_t frames, double timeSec) {
        const std::uint64_t space = capacity_ - (written_ - read_);
        if (frames > space) {
            ++overruns_;
            written_ += space;
        } else {
            written_ += frames;
        }
        estimator_.onWrite(written_, timeSec);
    }

    void onOutput(std::size_t frames, double timeSec) {
        lastEstimate_ = estimator_.estimate(read_, timeSec, config_.inputRate);
        if (priming_) {
            if (lastEstimate_ < controller_.target()) {
                controller_.freeze(true);
                controller_.update(lastEstimate_, frames);
                return;
            }
            // The estimate crosses the target up to one output block late; that surplus would take
            // seconds to remove through the ratio clamp, so it is discarded before the output starts.
            const auto surplus = static_cast<std::uint64_t>(lastEstimate_ - controller_.target());
            read_ += std::min(surplus, written_ - read_);
            lastEstimate_ -= static_cast<double>(surplus);
            priming_ = false;
            controller_.freeze(false);
            phase_ = 0.0;
        }
        const double ratio = controller_.update(lastEstimate_, frames);
        const double excessLimit = controller_.target() + 4.0 * static_cast<double>(config_.maxOutputBlock);
        if (lastEstimate_ > excessLimit) {
            ++excessDiscards_;
            const auto surplus = static_cast<std::uint64_t>(lastEstimate_ - controller_.target());
            read_ += std::min(surplus, written_ - read_);
        }
        phase_ += static_cast<double>(frames) * ratio;
        const auto required = static_cast<std::uint64_t>(std::floor(phase_));
        phase_ -= static_cast<double>(required);
        const std::uint64_t available = written_ - read_;
        if (available < required) {
            ++underruns_;
            read_ += available;
            priming_ = true;
            return;
        }
        read_ += required;
    }

    const DriftController& controller() const { return controller_; }
    std::uint64_t underruns() const { return underruns_; }
    std::uint64_t overruns() const { return overruns_; }
    std::uint64_t excessDiscards() const { return excessDiscards_; }
    std::uint64_t capacity() const { return capacity_; }
    std::uint64_t realFill() const { return written_ - read_; }
    double lastEstimate() const { return lastEstimate_; }
    bool priming() const { return priming_; }

private:
    CounterRouteConfig config_;
    FillEstimator estimator_;
    DriftController controller_;
    std::uint64_t capacity_ = 0;
    std::uint64_t written_ = 0;
    std::uint64_t read_ = 0;
    std::uint64_t underruns_ = 0;
    std::uint64_t overruns_ = 0;
    std::uint64_t excessDiscards_ = 0;
    double phase_ = 0.0;
    double lastEstimate_ = 0.0;
    bool priming_ = true;
};

}
