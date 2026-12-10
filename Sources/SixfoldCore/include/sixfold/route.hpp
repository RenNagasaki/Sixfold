#pragma once

#include "sixfold/drift_controller.hpp"
#include "sixfold/fade.hpp"
#include "sixfold/fill_estimator.hpp"
#include "sixfold/input_format_detector.hpp"
#include "sixfold/meter.hpp"
#include "sixfold/passthrough.hpp"
#include "sixfold/resampler.hpp"
#include "sixfold/ring_buffer.hpp"
#include "sixfold/seam_dip.hpp"
#include "sixfold/test_tone.hpp"
#include "sixfold/upmix.hpp"

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <vector>

namespace sixfold {

// Values match SfMode and SfActiveMode.
enum class RouteMode : int { Auto = 0, Upmix = 1, Passthrough = 2 };
enum class ActiveMode : int { Upmix = 0, Passthrough = 1 };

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
    InputFormat inputFormat = InputFormat::None;
    ActiveMode activeMode = ActiveMode::Upmix;
    std::uint64_t modeSwitches = 0;
    std::uint64_t inputSeamFades = 0;
    std::uint64_t inputSeamsSkipped = 0;
    std::uint64_t outputGapFades = 0;
    // Output frame index (counted from prepare) at which the last mode crossfade started.
    std::uint64_t crossfadeStartFrame = 0;
};

// Up to eight input roles joined to a 5.1 output across two clock domains: ring buffer, timestamp-corrected
// fill estimate, drift-controlled resampler, upmix and passthrough with a crossfade, 7.1 fold, format
// detector, input seam dip, output gap fade-in, test tone, meters and fades.
// Threads: prepare and the control setters on one control thread, push on the input audio thread,
// pull on the output audio thread. push and pull never allocate, lock, log or call into the OS.
class Route {
public:
    static constexpr std::size_t kMaxBlockFrames = 8192;
    static constexpr std::size_t kRoles = InputFormatDetector::kRoles;
    static constexpr std::uint8_t kStereoMask = 0x03;
    static constexpr std::size_t kChannelsOut = Upmix::kOutputs;
    static constexpr double kStartFadeSec = 0.010;
    static constexpr double kStopFadeSec = 0.020;
    static constexpr double kCrossfadeSec = 0.100;
    static constexpr double kSeamDipSec = 0.0025;
    static constexpr double kSeamMergeSec = 0.005;
    static constexpr double kGapFadeSec = 0.0025;
    static constexpr double kMaxSafetyMs = 20.0;
    static constexpr double kExcessOutputBlocks = 4.0;
    // Extrapolation beyond this many input blocks (plus a jitter margin) means the input has stalled.
    static constexpr double kStallInputBlocks = 1.5;
    static constexpr double kStallMarginSec = 0.002;

    Route() = default;
    Route(const Route&) = delete;
    Route& operator=(const Route&) = delete;

    // Bit i of wiredMask = role i is wired; L and R are always wired. Mode and hold reset to auto and 10 s.
    void prepare(const RouteFormat& format, const UpmixParams& params, std::uint8_t wiredMask);
    const RouteFormat& format() const { return format_; }
    std::uint8_t wiredMask() const { return wiredMask_; }
    std::size_t inputChannels() const { return channelsIn_; }
    std::size_t ringCapacityFrames() const;
    double resamplerLatencyFrames() const;

    // Control thread.
    void setParams(const UpmixParams& params);
    void setTestTone(int channel);
    void setMode(RouteMode mode);
    void setDetectHold(float seconds);
    void requestStop();
    bool isSilent() const { return silent_.load(std::memory_order_acquire); }
    RouteStats stats() const;
    double internalLatencyMs() const { return latencyMs_.load(std::memory_order_relaxed); }
    bool priming() const { return primingFlag_.load(std::memory_order_relaxed); }
    // Exactly one reader thread. Returns the window that ended at the previous call (one read behind).
    // The input snapshot is indexed by role (channels = highest wired role + 1, unwired roles read 0).
    void readMeters(MeterSnapshot& input, MeterSnapshot& output);

    // Input audio thread. roles8[i] = role i (null or unwired: ignored). seamBefore: the audio before
    // these frames was cut (device sample-time gap, cycle without data).
    void push(const float* const* roles8, std::size_t frames, double timeSec, bool seamBefore);

    // Output audio thread. gapBefore: the output device skipped samples before this block.
    void pull(float* const* out6, std::size_t frames, double timeSec, bool gapBefore);

private:
    void pullChunk(float* const* out6, std::size_t frames, double timeSec);
    void applyControl();
    void applyMode();
    void updateTarget();
    bool tryEndPriming(double estimate, std::size_t available, std::size_t frames);
    void enterPriming();
    void render(float* const* out6, std::size_t frames, std::size_t audible);
    void mixBranches(float* const* out6, std::size_t frames);
    std::size_t readInput(float* const* channels, std::size_t frames);
    std::size_t resample(std::size_t outputFrames, double ratio, bool dip);
    void resampleWithCut(std::size_t outputFrames, double ratio, std::size_t fall, std::size_t discard);
    void publishStats();

    RouteFormat format_;
    std::size_t maxBlock_ = 0;
    std::size_t maxInputFrames_ = 0;
    double nominalRatio_ = 1.0;
    double maxRatio_ = 1.0;
    double safetyFrames_ = 0.0;
    std::size_t startFadeFrames_ = 0;
    std::size_t stopFadeFrames_ = 0;
    std::size_t crossfadeFrames_ = 0;
    std::size_t gapFadeFrames_ = 0;

    std::uint8_t wiredMask_ = kStereoMask;
    std::size_t channelsIn_ = 2;
    std::array<int, kRoles> roleSlot_{};
    std::array<int, kRoles> slotRole_{};

    std::unique_ptr<RingBuffer> ring_;
    FillEstimator estimator_;
    std::optional<DriftController> controller_;
    std::optional<Resampler> resampler_;
    InputFormatDetector detector_;
    Upmix upmix_;
    Passthrough passthrough_;
    TestTone tone_;
    Fade fade_;
    Fade mix_;
    Fade gapFade_;
    SeamQueue seams_;
    SeamDip dip_;
    std::optional<Meter> inputMeter_;
    Meter outputMeter_{kChannelsOut};

    std::vector<float> inputScratch_;
    std::vector<float> resampled_;
    std::vector<float> zeros_;
    std::vector<float> upmixScratch_;
    std::vector<float> passthroughScratch_;

    // Input thread state.
    std::uint64_t written_ = 0;

    // Output thread state.
    std::uint64_t read_ = 0;
    std::uint64_t outputFrame_ = 0;
    bool primingState_ = true;
    bool stopApplied_ = false;
    bool targetPassthrough_ = false;
    std::size_t mixElapsed_ = 0;
    std::size_t outputBlockSeen_ = 0;
    std::size_t inputBlockUsed_ = 0;
    std::uint64_t paramsSeen_ = 0;
    std::uint64_t underruns_ = 0;
    std::uint64_t excessDiscards_ = 0;
    std::uint64_t pulls_ = 0;
    std::uint64_t modeSwitches_ = 0;
    std::uint64_t gapFades_ = 0;
    std::uint64_t crossfadeStart_ = 0;

    // Control -> output thread.
    std::atomic<std::uint64_t> paramsVersion_{0};
    std::atomic<float> intensity_{0.0f};
    std::atomic<std::uint32_t> smallMask_{0};
    std::atomic<float> crossoverHz_{80.0f};
    std::atomic<float> lfeGainDb_{0.0f};
    std::atomic<int> toneChannel_{TestTone::kOff};
    std::atomic<int> mode_{static_cast<int>(RouteMode::Auto)};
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
    std::atomic<int> activeModeOut_{static_cast<int>(ActiveMode::Upmix)};
    std::atomic<std::uint64_t> modeSwitchesOut_{0};
    std::atomic<std::uint64_t> seamFadesOut_{0};
    std::atomic<std::uint64_t> seamsSkippedOut_{0};
    std::atomic<std::uint64_t> gapFadesOut_{0};
    std::atomic<std::uint64_t> crossfadeStartOut_{0};
};

}
