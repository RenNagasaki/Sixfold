#pragma once

#include <cstddef>
#include <cstdint>
#include <vector>

namespace sixfold {

// Polyphase Kaiser-windowed sinc resampler with a variable ratio (input frames per output frame).
// The output position advances in Q32 fixed point per output sample, so the output does not
// depend on how the caller splits output blocks.
class Resampler {
public:
    static constexpr std::size_t kMaxChannels = 8;
    static constexpr double kMinRatio = 0.25;
    static constexpr double kMaxRatio = 4.0;
    static constexpr int kZeroCrossings = 32;
    static constexpr int kPhases = 512;
    static constexpr double kKaiserBeta = 9.5;
    static constexpr double kPassbandFraction = 0.9;

    explicit Resampler(std::size_t channels);

    void prepare(std::size_t maxOutputFrames, double maxRatio);
    void reset();

    std::size_t inputFramesRequired(std::size_t outputFrames, double ratio) const;
    std::size_t maxOutputFrames(std::size_t availableInputFrames, double ratio) const;
    void process(const float* const* in, std::size_t inFrames, float* const* out, std::size_t outFrames,
                 double ratio);

    double latencyFrames() const { return static_cast<double>(halfWidth_); }
    std::size_t channels() const { return channels_; }
    std::size_t tapCount(double ratio) const;

private:
    static constexpr int kFractionBits = 32;
    static constexpr std::int64_t kOne = std::int64_t{1} << kFractionBits;

    static std::int64_t toFixed(double ratio);
    static double cutoff(double ratio);
    std::int64_t halfWidthFor(double ratio) const;

    std::size_t channels_;
    std::vector<float> table_;
    std::size_t maxOutputFrames_ = 0;
    std::size_t maxInputFrames_ = 0;
    double maxRatio_ = 0.0;
    std::int64_t halfWidth_ = 0;
    std::size_t historyFrames_ = 0;
    std::int64_t position_ = 0;
    std::vector<float> work_;
    std::vector<float> kernel_;
};

}
