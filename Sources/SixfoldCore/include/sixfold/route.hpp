#pragma once

#include "sixfold/drift_controller.hpp"
#include "sixfold/fade.hpp"
#include "sixfold/fill_estimator.hpp"
#include "sixfold/meter.hpp"
#include "sixfold/resampler.hpp"
#include "sixfold/ring_buffer.hpp"
#include "sixfold/test_tone.hpp"
#include "sixfold/upmix.hpp"

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <vector>

namespace sixfold {

struct RouteFormat {
    double inputRate = 48000.0;
    double outputRate = 48000.0;
    std::size_t maxBlockFrames = 512;
    double safetyMs = 2.0;
};

struct RouteStats {
    bool priming = true;
    std::uint32_t inputBlockFrames = 0;
    std::uint32_t outputBlockFrames = 0;
    double fillFrames = 0.0;
    double targetFillFrames = 0.0;
    double ratio = 0.0;
    double driftPpm = 0.0;
    std::uint64_t underruns = 0;
    std::uint64_t overruns = 0;
    std::uint64_t excessDiscards = 0;
    double internalLatencyMs = 0.0;
    std::uint64_t pushes = 0;
    std::uint64_t pulls = 0;
};

// One stereo input joined to a 5.1 output across two clock domains: ring buffer, timestamp-corrected
// fill estimate, drift-controlled resampler, upmix, test tone, meters and fades.
// Threads: prepare and the control setters on one control thread, push on the input audio thread,
// pull on the output audio thread. push and pull never allocate, lock, log or call into the OS.
class Route {
public:
    static constexpr std::size_t kMaxBlockFrames = 8192;
    static constexpr std::size_t kChannelsIn = 2;
    static constexpr std::size_t kChannelsOut = Upmix::kOutputs;
    static constexpr double kStartFadeSec = 0.010;
    static constexpr double kStopFadeSec = 0.020;
    static constexpr double kMaxSafetyMs = 20.0;
    static constexpr double kExcessOutputBlocks = 4.0;
    // Extrapolation beyond this many input blocks (plus a jitter margin) means the input has stalled.
    static constexpr double kStallInputBlocks = 1.5;
    static constexpr double kStallMarginSec = 0.002;

    Route() = default;
    Route(const Route&) = delete;
    Route& operator=(const Route&) = delete;

    void prepare(const RouteFormat& format, const UpmixParams& params);
    const RouteFormat& format() const { return format_; }
    std::size_t ringCapacityFrames() const;
    double resamplerLatencyFrames() const;

    // Control thread.
    void setParams(const UpmixParams& params);
    void setTestTone(int channel);
    void requestStop();
    bool isSilent() const { return silent_.load(std::memory_order_acquire); }
    RouteStats stats() const;
    double internalLatencyMs() const { return latencyMs_.load(std::memory_order_relaxed); }
    bool priming() const { return primingFlag_.load(std::memory_order_relaxed); }
    // Exactly one reader thread. Returns the window that ended at the previous call (one read behind).
    void readMeters(MeterSnapshot& input, MeterSnapshot& output);

    // Input audio thread.
    void push(const float* left, const float* right, std::size_t frames, double timeSec);

    // Output audio thread.
    void pull(float* const* out6, std::size_t frames, double timeSec);

private:
    void pullChunk(float* const* out6, std::size_t frames, double timeSec);
    void applyControl();
    void updateTarget();
    bool tryEndPriming(double estimate, std::size_t available, std::size_t frames);
    void enterPriming();
    void render(float* const* out6, std::size_t frames, std::size_t audible);
    std::size_t resample(std::size_t outputFrames, double ratio, float* const* out);
    void publishStats();

    RouteFormat format_;
    std::size_t maxBlock_ = 0;
    std::size_t maxInputFrames_ = 0;
    double nominalRatio_ = 1.0;
    double maxRatio_ = 1.0;
    double safetyFrames_ = 0.0;
    std::size_t startFadeFrames_ = 0;
    std::size_t stopFadeFrames_ = 0;

    std::unique_ptr<RingBuffer> ring_;
    FillEstimator estimator_;
    std::optional<DriftController> controller_;
    std::optional<Resampler> resampler_;
    Upmix upmix_;
    TestTone tone_;
    Fade fade_;
    Meter inputMeter_{kChannelsIn};
    Meter outputMeter_{kChannelsOut};

    std::vector<float> inputScratch_;
    std::vector<float> resampled_;

    // Input thread state.
    std::uint64_t written_ = 0;

    // Output thread state.
    std::uint64_t read_ = 0;
    bool primingState_ = true;
    bool stopApplied_ = false;
    std::size_t outputBlockSeen_ = 0;
    std::size_t inputBlockUsed_ = 0;
    std::uint64_t paramsSeen_ = 0;
    std::uint64_t underruns_ = 0;
    std::uint64_t excessDiscards_ = 0;
    std::uint64_t pulls_ = 0;

    // Control -> output thread.
    std::atomic<std::uint64_t> paramsVersion_{0};
    std::atomic<float> intensity_{0.0f};
    std::atomic<std::uint32_t> smallMask_{0};
    std::atomic<float> crossoverHz_{80.0f};
    std::atomic<float> lfeGainDb_{0.0f};
    std::atomic<int> toneChannel_{TestTone::kOff};
    std::atomic<bool> stopRequested_{false};

    // Input -> output thread.
    std::atomic<std::size_t> inputBlockSeen_{0};

    // Audio threads -> control thread.
    std::atomic<bool> silent_{false};
    std::atomic<bool> primingFlag_{true};
    std::atomic<std::uint64_t> overruns_{0};
    std::atomic<std::uint64_t> pushes_{0};
    std::atomic<std::uint64_t> underrunsOut_{0};
    std::atomic<std::uint64_t> excessOut_{0};
    std::atomic<std::uint64_t> pullsOut_{0};
    std::atomic<std::uint32_t> inputBlockOut_{0};
    std::atomic<std::uint32_t> outputBlockOut_{0};
    std::atomic<double> fillOut_{0.0};
    std::atomic<double> targetOut_{0.0};
    std::atomic<double> ratioOut_{0.0};
    std::atomic<double> driftOut_{0.0};
    std::atomic<double> latencyMs_{0.0};
};

}
