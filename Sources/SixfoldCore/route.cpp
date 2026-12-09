#include "sixfold/route.hpp"

#include <algorithm>
#include <cassert>
#include <cmath>

namespace sixfold {

void Route::prepare(const RouteFormat& format, const UpmixParams& params) {
    assert(format.inputRate > 0.0 && format.outputRate > 0.0);
    assert(format.maxBlockFrames >= 1 && format.maxBlockFrames <= kMaxBlockFrames);
    assert(format.safetyMs >= 0.0 && format.safetyMs <= kMaxSafetyMs);

    format_ = format;
    maxBlock_ = format.maxBlockFrames;
    nominalRatio_ = format.inputRate / format.outputRate;
    maxRatio_ = nominalRatio_ * (1.0 + DriftController::kMaxCorrection);
    safetyFrames_ = format.safetyMs * 1e-3 * format.inputRate;
    startFadeFrames_ = static_cast<std::size_t>(std::lround(kStartFadeSec * format.outputRate));
    stopFadeFrames_ = static_cast<std::size_t>(std::lround(kStopFadeSec * format.outputRate));

    const double block = static_cast<double>(maxBlock_);
    const double maxTarget = block * maxRatio_ + block + kMaxSafetyMs * 1e-3 * format.inputRate;
    const auto capacity =
        std::max<std::size_t>(8192, static_cast<std::size_t>(std::ceil(4.0 * maxTarget + 2.0 * block)));
    ring_ = std::make_unique<RingBuffer>(kChannelsIn, capacity);
    estimator_.reset();

    resampler_.emplace(kChannelsIn);
    resampler_->prepare(maxBlock_, maxRatio_);
    maxInputFrames_ = static_cast<std::size_t>(std::ceil(block * maxRatio_)) + 4;
    inputScratch_.assign(kChannelsIn * maxInputFrames_, 0.0f);
    resampled_.assign(kChannelsIn * maxBlock_, 0.0f);

    upmix_.setParams(params);
    upmix_.prepare(format.outputRate, maxBlock_);
    tone_.prepare(format.outputRate);
    fade_.setSilent();

    written_ = 0;
    read_ = 0;
    stopApplied_ = false;
    outputBlockSeen_ = 0;
    inputBlockUsed_ = 0;
    underruns_ = 0;
    excessDiscards_ = 0;
    pulls_ = 0;
    controller_.emplace(nominalRatio_, format.outputRate, safetyFrames_);
    enterPriming();

    setParams(params);
    paramsSeen_ = paramsVersion_.load(std::memory_order_relaxed);
    toneChannel_.store(TestTone::kOff, std::memory_order_relaxed);
    stopRequested_.store(false, std::memory_order_relaxed);
    inputBlockSeen_.store(0, std::memory_order_relaxed);
    silent_.store(false, std::memory_order_relaxed);
    overruns_.store(0, std::memory_order_relaxed);
    pushes_.store(0, std::memory_order_relaxed);
    publishStats();
}

std::size_t Route::ringCapacityFrames() const {
    return ring_ ? ring_->capacityFrames() : 0;
}

double Route::resamplerLatencyFrames() const {
    return resampler_ ? resampler_->latencyFrames() : 0.0;
}

void Route::setParams(const UpmixParams& params) {
    const std::uint64_t version = paramsVersion_.load(std::memory_order_relaxed);
    paramsVersion_.store(version + 1, std::memory_order_relaxed);
    std::atomic_thread_fence(std::memory_order_release);
    intensity_.store(params.intensity, std::memory_order_relaxed);
    smallMask_.store(params.smallMask, std::memory_order_relaxed);
    crossoverHz_.store(params.crossoverHz, std::memory_order_relaxed);
    lfeGainDb_.store(params.lfeGainDb, std::memory_order_relaxed);
    paramsVersion_.store(version + 2, std::memory_order_release);
}

void Route::setTestTone(int channel) {
    toneChannel_.store(channel, std::memory_order_relaxed);
}

void Route::requestStop() {
    stopRequested_.store(true, std::memory_order_release);
}

RouteStats Route::stats() const {
    RouteStats s;
    s.priming = primingFlag_.load(std::memory_order_relaxed);
    s.inputBlockFrames = inputBlockOut_.load(std::memory_order_relaxed);
    s.outputBlockFrames = outputBlockOut_.load(std::memory_order_relaxed);
    s.fillFrames = fillOut_.load(std::memory_order_relaxed);
    s.targetFillFrames = targetOut_.load(std::memory_order_relaxed);
    s.ratio = ratioOut_.load(std::memory_order_relaxed);
    s.driftPpm = driftOut_.load(std::memory_order_relaxed);
    s.underruns = underrunsOut_.load(std::memory_order_relaxed);
    s.overruns = overruns_.load(std::memory_order_relaxed);
    s.excessDiscards = excessOut_.load(std::memory_order_relaxed);
    s.internalLatencyMs = latencyMs_.load(std::memory_order_relaxed);
    s.pushes = pushes_.load(std::memory_order_relaxed);
    s.pulls = pullsOut_.load(std::memory_order_relaxed);
    return s;
}

void Route::readMeters(MeterSnapshot& input, MeterSnapshot& output) {
    input = inputMeter_.latest();
    output = outputMeter_.latest();
    inputMeter_.requestWindow();
    outputMeter_.requestWindow();
}

void Route::push(const float* left, const float* right, std::size_t frames, double timeSec) {
    pushes_.store(pushes_.load(std::memory_order_relaxed) + 1, std::memory_order_relaxed);
    if (frames == 0) {
        return;
    }
    const std::size_t block = std::min(frames, maxBlock_);
    if (block > inputBlockSeen_.load(std::memory_order_relaxed)) {
        inputBlockSeen_.store(block, std::memory_order_relaxed);
        inputBlockOut_.store(static_cast<std::uint32_t>(block), std::memory_order_relaxed);
    }
    bool shortWrite = false;
    for (std::size_t offset = 0; offset < frames; offset += maxBlock_) {
        const std::size_t chunk = std::min(maxBlock_, frames - offset);
        const float* channels[kChannelsIn] = {left + offset, right + offset};
        inputMeter_.process(channels, chunk);
        const std::size_t accepted = ring_->write(channels, chunk);
        written_ += accepted;
        shortWrite = shortWrite || accepted < chunk;
    }
    if (shortWrite) {
        overruns_.store(overruns_.load(std::memory_order_relaxed) + 1, std::memory_order_relaxed);
    }
    estimator_.onWrite(written_, timeSec);
}

void Route::pull(float* const* out6, std::size_t frames, double timeSec) {
    ++pulls_;
    for (std::size_t offset = 0; offset < frames; offset += maxBlock_) {
        const std::size_t chunk = std::min(maxBlock_, frames - offset);
        float* channels[kChannelsOut];
        for (std::size_t c = 0; c < kChannelsOut; ++c) {
            channels[c] = out6[c] + offset;
        }
        pullChunk(channels, chunk, timeSec + static_cast<double>(offset) / format_.outputRate);
    }
    publishStats();
}

void Route::applyControl() {
    const std::uint64_t version = paramsVersion_.load(std::memory_order_acquire);
    if (version != paramsSeen_ && (version & 1U) == 0) {
        UpmixParams params;
        params.intensity = intensity_.load(std::memory_order_relaxed);
        params.smallMask = smallMask_.load(std::memory_order_relaxed);
        params.crossoverHz = crossoverHz_.load(std::memory_order_relaxed);
        params.lfeGainDb = lfeGainDb_.load(std::memory_order_relaxed);
        std::atomic_thread_fence(std::memory_order_acquire);
        if (paramsVersion_.load(std::memory_order_relaxed) == version) {
            upmix_.setParams(params);
            paramsSeen_ = version;
        }
    }
    tone_.setChannel(toneChannel_.load(std::memory_order_relaxed));
    if (!stopApplied_ && stopRequested_.load(std::memory_order_acquire)) {
        stopApplied_ = true;
        fade_.fadeOut(stopFadeFrames_);
    }
}

void Route::updateTarget() {
    controller_->setTarget(static_cast<double>(outputBlockSeen_) * nominalRatio_ +
                           static_cast<double>(inputBlockUsed_) + safetyFrames_);
}

void Route::enterPriming() {
    primingState_ = true;
    resampler_->reset();
    controller_->freeze(true);
}

std::size_t Route::resample(std::size_t outputFrames, double ratio, float* const* out) {
    const std::size_t needed = resampler_->inputFramesRequired(outputFrames, ratio);
    float* channels[kChannelsIn] = {inputScratch_.data(), inputScratch_.data() + maxInputFrames_};
    const std::size_t got = ring_->read(channels, needed);
    assert(got == needed);
    read_ += got;
    const float* input[kChannelsIn] = {channels[0], channels[1]};
    resampler_->process(input, needed, out, outputFrames, ratio);
    return needed;
}

// The resampler restarts from silence, so it first runs on the new audio with the output thrown
// away until its whole kernel sees real frames; the fade-in then starts on a clean signal.
bool Route::tryEndPriming(double estimate, std::size_t available, std::size_t frames) {
    DriftController& controller = *controller_;
    const double ratio = controller.ratio();
    const double halfWidth = resampler_->latencyFrames();
    const auto warmupOut = static_cast<std::size_t>(std::ceil((2.0 * halfWidth - 1.0) / ratio));
    const std::size_t warmupIn = resampler_->inputFramesRequired(warmupOut, ratio);
    const double threshold = controller.target() + static_cast<double>(warmupIn);
    if (estimate < threshold) {
        return false;
    }
    const std::size_t needed =
        warmupIn + static_cast<std::size_t>(std::ceil(static_cast<double>(frames) * maxRatio_)) + 1;
    if (available < needed) {
        return false;
    }

    const auto surplus = static_cast<std::size_t>(estimate - threshold);
    const std::size_t trimmed = ring_->discard(std::min(surplus, available - needed));
    read_ += trimmed;

    float* scratch[kChannelsIn] = {resampled_.data(), resampled_.data() + maxBlock_};
    for (std::size_t done = 0; done < warmupOut;) {
        const std::size_t chunk = std::min(maxBlock_, warmupOut - done);
        resample(chunk, ratio, scratch);
        done += chunk;
    }

    primingState_ = false;
    controller.freeze(false);
    upmix_.reset();
    if (!stopApplied_) {
        fade_.fadeIn(startFadeFrames_);
    }
    return true;
}

void Route::render(float* const* out6, std::size_t frames, std::size_t audible) {
    if (audible > 0) {
        upmix_.process(resampled_.data(), resampled_.data() + maxBlock_, out6, audible);
        if (tone_.channel() != TestTone::kOff || tone_.soundingChannel() != TestTone::kOff) {
            tone_.process(out6, audible);
        }
        fade_.apply(out6, kChannelsOut, audible);
    }
    for (std::size_t c = 0; c < kChannelsOut; ++c) {
        std::fill(out6[c] + audible, out6[c] + frames, 0.0f);
    }
    outputMeter_.process(out6, frames);
}

void Route::pullChunk(float* const* out6, std::size_t frames, double timeSec) {
    applyControl();
    if (frames > outputBlockSeen_) {
        outputBlockSeen_ = frames;
        updateTarget();
    }
    const std::size_t inputBlock = inputBlockSeen_.load(std::memory_order_relaxed);
    if (inputBlock != inputBlockUsed_) {
        inputBlockUsed_ = inputBlock;
        updateTarget();
    }

    DriftController& controller = *controller_;
    const double estimate = estimator_.estimate(read_, timeSec, format_.inputRate);
    std::size_t available = ring_->availableToRead();
    const double horizon =
        kStallInputBlocks * static_cast<double>(inputBlockUsed_) + kStallMarginSec * format_.inputRate;
    const bool stalled = !estimator_.hasWrite() || estimate - static_cast<double>(available) > horizon;

    double fill = estimate;
    if (primingState_) {
        const std::uint64_t readBefore = read_;
        if (stalled || stopApplied_ || !tryEndPriming(estimate, available, frames)) {
            controller.update(stalled ? static_cast<double>(available) : estimate, frames);
            render(out6, frames, 0);
            silent_.store(stopApplied_, std::memory_order_release);
            return;
        }
        const std::uint64_t consumed = read_ - readBefore;
        available -= consumed;
        fill = estimate - static_cast<double>(consumed);
    } else if (stalled) {
        controller.freeze(true);
        fill = static_cast<double>(available);
    } else {
        if (controller.frozen()) {
            controller.freeze(false);
        }
        const double excessLimit =
            controller.target() + kExcessOutputBlocks * static_cast<double>(outputBlockSeen_);
        if (estimate > excessLimit) {
            const auto surplus = static_cast<std::size_t>(estimate - controller.target());
            const std::size_t dropped = ring_->discard(std::min(surplus, available));
            read_ += dropped;
            available -= dropped;
            fill = estimate - static_cast<double>(dropped);
            ++excessDiscards_;
            // Restart the fill smoothing so the jump is not integrated as drift.
            controller.freeze(true);
            controller.freeze(false);
        }
    }

    const double ratio = controller.update(fill, frames);
    float* resampled[kChannelsIn] = {resampled_.data(), resampled_.data() + maxBlock_};
    if (available >= resampler_->inputFramesRequired(frames, ratio)) {
        resample(frames, ratio, resampled);
        render(out6, frames, frames);
    } else {
        const std::size_t audible = std::min(frames, resampler_->maxOutputFrames(available, ratio));
        if (audible > 0) {
            resample(audible, ratio, resampled);
        }
        fade_.fadeOut(audible);
        render(out6, frames, audible);
        ++underruns_;
        enterPriming();
    }
    silent_.store(stopApplied_ && fade_.isSilent(), std::memory_order_release);
}

void Route::publishStats() {
    const DriftController& controller = *controller_;
    primingFlag_.store(primingState_, std::memory_order_relaxed);
    outputBlockOut_.store(static_cast<std::uint32_t>(outputBlockSeen_), std::memory_order_relaxed);
    fillOut_.store(controller.smoothedFill(), std::memory_order_relaxed);
    targetOut_.store(controller.target(), std::memory_order_relaxed);
    ratioOut_.store(controller.ratio(), std::memory_order_relaxed);
    driftOut_.store(controller.driftPpm(), std::memory_order_relaxed);
    underrunsOut_.store(underruns_, std::memory_order_relaxed);
    excessOut_.store(excessDiscards_, std::memory_order_relaxed);
    pullsOut_.store(pulls_, std::memory_order_relaxed);
    const double latency = (controller.smoothedFill() + resampler_->latencyFrames()) / format_.inputRate * 1000.0;
    latencyMs_.store(std::max(0.0, latency), std::memory_order_relaxed);
}

}
