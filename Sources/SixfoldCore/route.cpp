#include "sixfold/route.hpp"

#include <algorithm>
#include <bit>
#include <cassert>
#include <cmath>

namespace sixfold {

namespace {

std::size_t framesFor(double seconds, double rate) {
    return std::max<std::size_t>(1, static_cast<std::size_t>(std::lround(seconds * rate)));
}

}

void Route::prepare(const RouteFormat& format, const UpmixParams& params, std::uint8_t wiredMask) {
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
    crossfadeFrames_ = framesFor(kCrossfadeSec, format.outputRate);
    gapFadeFrames_ = framesFor(kGapFadeSec, format.outputRate);

    wiredMask_ = static_cast<std::uint8_t>(wiredMask | kStereoMask);
    channelsIn_ = static_cast<std::size_t>(std::popcount(wiredMask_));
    roleSlot_.fill(-1);
    slotRole_.fill(-1);
    int slot = 0;
    for (std::size_t role = 0; role < kRoles; ++role) {
        if ((wiredMask_ >> role) & 1u) {
            roleSlot_[role] = slot;
            slotRole_[static_cast<std::size_t>(slot)] = static_cast<int>(role);
            ++slot;
        }
    }

    const double block = static_cast<double>(maxBlock_);
    const double maxTarget = block * maxRatio_ + block + kMaxSafetyMs * 1e-3 * format.inputRate;
    const auto capacity =
        std::max<std::size_t>(8192, static_cast<std::size_t>(std::ceil(4.0 * maxTarget + 2.0 * block)));
    ring_ = std::make_unique<RingBuffer>(channelsIn_, capacity);
    estimator_.reset();

    resampler_.emplace(channelsIn_);
    resampler_->prepare(maxBlock_, maxRatio_);
    maxInputFrames_ = static_cast<std::size_t>(std::ceil(block * maxRatio_)) + 4;
    inputScratch_.assign(channelsIn_ * maxInputFrames_, 0.0f);
    resampled_.assign(channelsIn_ * maxBlock_, 0.0f);
    zeros_.assign(maxBlock_, 0.0f);
    upmixScratch_.assign(kChannelsOut * maxBlock_, 0.0f);
    passthroughScratch_.assign(kChannelsOut * maxBlock_, 0.0f);

    detector_.setWiredMask(wiredMask_);
    detector_.prepare(format.inputRate);
    detector_.setHoldSec(InputFormatDetector::kDefaultHoldSec);
    upmix_.setParams(params);
    upmix_.prepare(format.outputRate, maxBlock_);
    passthrough_.prepare(format.outputRate, maxBlock_);
    tone_.prepare(format.outputRate);
    fade_.setSilent();
    mix_.setLength(crossfadeFrames_);
    mix_.setOn();
    gapFade_.setLength(gapFadeFrames_);
    gapFade_.setOn();
    seams_.reset();
    dip_.prepare(framesFor(kSeamDipSec, format.inputRate), framesFor(kSeamMergeSec, format.inputRate));
    inputMeter_.emplace(channelsIn_);

    written_ = 0;
    read_ = 0;
    outputFrame_ = 0;
    stopApplied_ = false;
    targetPassthrough_ = false;
    mixElapsed_ = 0;
    outputBlockSeen_ = 0;
    inputBlockUsed_ = 0;
    underruns_ = 0;
    excessDiscards_ = 0;
    pulls_ = 0;
    modeSwitches_ = 0;
    gapFades_ = 0;
    crossfadeStart_ = 0;
    controller_.emplace(nominalRatio_, format.outputRate, safetyFrames_);
    enterPriming();

    setParams(params);
    paramsSeen_ = paramsVersion_.load(std::memory_order_relaxed);
    toneChannel_.store(TestTone::kOff, std::memory_order_relaxed);
    mode_.store(static_cast<int>(RouteMode::Auto), std::memory_order_relaxed);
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

void Route::setMode(RouteMode mode) {
    mode_.store(static_cast<int>(mode), std::memory_order_relaxed);
}

void Route::setDetectHold(float seconds) {
    detector_.setHoldSec(seconds);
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
    s.inputFormat = detector_.format();
    s.activeMode = static_cast<ActiveMode>(activeModeOut_.load(std::memory_order_relaxed));
    s.modeSwitches = modeSwitchesOut_.load(std::memory_order_relaxed);
    s.inputSeamFades = seamFadesOut_.load(std::memory_order_relaxed);
    s.inputSeamsSkipped = seamsSkippedOut_.load(std::memory_order_relaxed);
    s.outputGapFades = gapFadesOut_.load(std::memory_order_relaxed);
    s.crossfadeStartFrame = crossfadeStartOut_.load(std::memory_order_relaxed);
    return s;
}

void Route::readMeters(MeterSnapshot& input, MeterSnapshot& output) {
    const MeterSnapshot raw = inputMeter_->latest();
    input = MeterSnapshot{};
    input.frames = raw.frames;
    input.window = raw.window;
    for (std::size_t slot = 0; slot < channelsIn_; ++slot) {
        const auto role = static_cast<std::size_t>(slotRole_[slot]);
        input.peak[role] = raw.peak[slot];
        input.rms[role] = raw.rms[slot];
        input.channels = role + 1;
    }
    output = outputMeter_.latest();
    inputMeter_->requestWindow();
    outputMeter_.requestWindow();
}

void Route::push(const float* const* roles8, std::size_t frames, double timeSec, bool seamBefore) {
    pushes_.store(pushes_.load(std::memory_order_relaxed) + 1, std::memory_order_relaxed);
    if (seamBefore) {
        seams_.push(written_);
    }
    if (frames == 0) {
        return;
    }
    const std::size_t block = std::min(frames, maxBlock_);
    if (block > inputBlockSeen_.load(std::memory_order_relaxed)) {
        inputBlockSeen_.store(block, std::memory_order_relaxed);
        inputBlockOut_.store(static_cast<std::uint32_t>(block), std::memory_order_relaxed);
    }
    detector_.process(roles8, frames);
    bool shortWrite = false;
    for (std::size_t offset = 0; offset < frames; offset += maxBlock_) {
        const std::size_t chunk = std::min(maxBlock_, frames - offset);
        const float* channels[kRoles];
        for (std::size_t slot = 0; slot < channelsIn_; ++slot) {
            const float* source = roles8[static_cast<std::size_t>(slotRole_[slot])];
            channels[slot] = source != nullptr ? source + offset : zeros_.data();
        }
        inputMeter_->process(channels, chunk);
        const std::size_t accepted = ring_->write(channels, chunk);
        written_ += accepted;
        if (accepted < chunk && !shortWrite) {
            shortWrite = true;
            seams_.push(written_);
        }
    }
    if (shortWrite) {
        overruns_.store(overruns_.load(std::memory_order_relaxed) + 1, std::memory_order_relaxed);
    }
    estimator_.onWrite(written_, timeSec);
}

void Route::pull(float* const* out6, std::size_t frames, double timeSec, bool gapBefore) {
    ++pulls_;
    if (gapBefore && !primingState_ && !(stopApplied_ && fade_.isSilent())) {
        gapFade_.setSilent();
        gapFade_.fadeIn();
        ++gapFades_;
    }
    for (std::size_t offset = 0; offset < frames; offset += maxBlock_) {
        const std::size_t chunk = std::min(maxBlock_, frames - offset);
        float* channels[kChannelsOut];
        for (std::size_t c = 0; c < kChannelsOut; ++c) {
            channels[c] = out6[c] + offset;
        }
        pullChunk(channels, chunk, timeSec + static_cast<double>(offset) / format_.outputRate);
        outputFrame_ += chunk;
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

void Route::applyMode() {
    const InputFormat format = detector_.format();
    const auto mode = static_cast<RouteMode>(mode_.load(std::memory_order_relaxed));
    const bool multichannel = format == InputFormat::Surround51 || format == InputFormat::Surround71;
    const bool target = mode == RouteMode::Passthrough || (mode == RouteMode::Auto && multichannel);
    passthrough_.setFold(format == InputFormat::Surround71);
    if (primingState_) {
        targetPassthrough_ = target;
        if (target) {
            mix_.setSilent();
        } else {
            mix_.setOn();
        }
        mixElapsed_ = 0;
        passthrough_.snapFold();
        return;
    }
    if (target == targetPassthrough_) {
        return;
    }
    const bool running = !mix_.isOn() && !mix_.isSilent();
    const std::size_t length = running ? std::max<std::size_t>(1, mixElapsed_) : crossfadeFrames_;
    targetPassthrough_ = target;
    if (target) {
        mix_.fadeOut(length);
    } else {
        mix_.fadeIn(length);
    }
    mixElapsed_ = 0;
    ++modeSwitches_;
    crossfadeStart_ = outputFrame_;
}

void Route::updateTarget() {
    controller_->setTarget(static_cast<double>(outputBlockSeen_) * nominalRatio_ +
                           static_cast<double>(inputBlockUsed_) + safetyFrames_);
}

void Route::enterPriming() {
    primingState_ = true;
    resampler_->reset();
    controller_->freeze(true);
    dip_.reset();
}

std::size_t Route::readInput(float* const* channels, std::size_t frames) {
    const std::size_t got = ring_->read(channels, frames);
    assert(got == frames);
    return got;
}

std::size_t Route::resample(std::size_t outputFrames, double ratio, bool dip) {
    const std::size_t needed = resampler_->inputFramesRequired(outputFrames, ratio);
    float* channels[kRoles];
    float* out[kRoles];
    for (std::size_t slot = 0; slot < channelsIn_; ++slot) {
        channels[slot] = inputScratch_.data() + slot * maxInputFrames_;
        out[slot] = resampled_.data() + slot * maxBlock_;
    }
    readInput(channels, needed);
    if (dip) {
        dip_.apply(seams_, channels, channelsIn_, read_, needed);
    }
    read_ += needed;
    resampler_->process(channels, needed, out, outputFrames, ratio);
    return needed;
}

// Excess discard as a seam: the first `fall` frames fade out, the surplus is dropped, the rest rises.
void Route::resampleWithCut(std::size_t outputFrames, double ratio, std::size_t fall, std::size_t discard) {
    const std::size_t needed = resampler_->inputFramesRequired(outputFrames, ratio);
    assert(fall >= 1 && fall <= needed);
    float* channels[kRoles];
    float* rest[kRoles];
    float* out[kRoles];
    for (std::size_t slot = 0; slot < channelsIn_; ++slot) {
        channels[slot] = inputScratch_.data() + slot * maxInputFrames_;
        rest[slot] = channels[slot] + fall;
        out[slot] = resampled_.data() + slot * maxBlock_;
    }
    readInput(channels, fall);
    dip_.cut(channels, channelsIn_, read_, fall);
    read_ += fall;
    read_ += ring_->discard(discard);
    readInput(rest, needed - fall);
    dip_.apply(seams_, rest, channelsIn_, read_, needed - fall);
    read_ += needed - fall;
    resampler_->process(channels, needed, out, outputFrames, ratio);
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

    for (std::size_t done = 0; done < warmupOut;) {
        const std::size_t chunk = std::min(maxBlock_, warmupOut - done);
        resample(chunk, ratio, false);
        done += chunk;
    }
    dip_.skipBehind(seams_, read_);

    primingState_ = false;
    controller.freeze(false);
    upmix_.reset();
    if (!stopApplied_) {
        fade_.fadeIn(startFadeFrames_);
    }
    return true;
}

void Route::mixBranches(float* const* out6, std::size_t frames) {
    float* upmix[kChannelsOut];
    float* passthrough[kChannelsOut];
    for (std::size_t c = 0; c < kChannelsOut; ++c) {
        upmix[c] = upmixScratch_.data() + c * maxBlock_;
        passthrough[c] = passthroughScratch_.data() + c * maxBlock_;
    }
    for (std::size_t i = 0; i < frames; ++i) {
        const float a = mix_.nextGain();
        const float b = 1.0f - a;
        for (std::size_t c = 0; c < kChannelsOut; ++c) {
            out6[c][i] = a * upmix[c][i] + b * passthrough[c][i];
        }
    }
    mixElapsed_ += frames;
}

void Route::render(float* const* out6, std::size_t frames, std::size_t audible) {
    if (audible > 0) {
        const float* roles[kRoles] = {};
        for (std::size_t role = 0; role < kRoles; ++role) {
            const int slot = roleSlot_[role];
            roles[role] = slot < 0 ? nullptr : resampled_.data() + static_cast<std::size_t>(slot) * maxBlock_;
        }
        float* upmix[kChannelsOut];
        float* passthrough[kChannelsOut];
        for (std::size_t c = 0; c < kChannelsOut; ++c) {
            upmix[c] = mix_.isOn() ? out6[c] : upmixScratch_.data() + c * maxBlock_;
            passthrough[c] = mix_.isSilent() ? out6[c] : passthroughScratch_.data() + c * maxBlock_;
        }
        upmix_.process(roles[kRoleL], roles[kRoleR], upmix, audible);
        passthrough_.process(roles, passthrough, audible);
        if (!mix_.isOn() && !mix_.isSilent()) {
            mixBranches(out6, audible);
        }
        if (tone_.channel() != TestTone::kOff || tone_.soundingChannel() != TestTone::kOff) {
            tone_.process(out6, audible);
        }
        fade_.apply(out6, kChannelsOut, audible);
        gapFade_.apply(out6, kChannelsOut, audible);
    }
    for (std::size_t c = 0; c < kChannelsOut; ++c) {
        std::fill(out6[c] + audible, out6[c] + frames, 0.0f);
    }
    outputMeter_.process(out6, frames);
}

void Route::pullChunk(float* const* out6, std::size_t frames, double timeSec) {
    applyControl();
    applyMode();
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
    std::size_t discard = 0;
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
        const std::size_t maxNeeded = resampler_->inputFramesRequired(frames, maxRatio_);
        const std::size_t maxFall = std::min(dip_.dipFrames(), maxNeeded);
        // The discard waits while a seam dip is running or a seam lies in the fall frames.
        if (estimate > excessLimit && available > maxNeeded && dip_.canCut(seams_, read_ + maxFall)) {
            const auto surplus = static_cast<std::size_t>(estimate - controller.target());
            discard = std::min(surplus, available - maxNeeded);
            fill = estimate - static_cast<double>(discard);
            ++excessDiscards_;
            // Restart the fill smoothing so the jump is not integrated as drift.
            controller.freeze(true);
            controller.freeze(false);
        }
    }

    const double ratio = controller.update(fill, frames);
    const std::size_t needed = resampler_->inputFramesRequired(frames, ratio);
    if (discard > 0) {
        resampleWithCut(frames, ratio, std::min(dip_.dipFrames(), needed), discard);
        render(out6, frames, frames);
    } else if (available >= needed) {
        resample(frames, ratio, true);
        render(out6, frames, frames);
    } else {
        const std::size_t audible = std::min(frames, resampler_->maxOutputFrames(available, ratio));
        if (audible > 0) {
            resample(audible, ratio, true);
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
    activeModeOut_.store(static_cast<int>(targetPassthrough_ ? ActiveMode::Passthrough : ActiveMode::Upmix),
                         std::memory_order_relaxed);
    modeSwitchesOut_.store(modeSwitches_, std::memory_order_relaxed);
    seamFadesOut_.store(dip_.fades(), std::memory_order_relaxed);
    seamsSkippedOut_.store(dip_.skipped() + seams_.dropped(), std::memory_order_relaxed);
    gapFadesOut_.store(gapFades_, std::memory_order_relaxed);
    crossfadeStartOut_.store(crossfadeStart_, std::memory_order_relaxed);
}

}
