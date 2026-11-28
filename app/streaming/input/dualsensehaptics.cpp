// SPDX-License-Identifier: GPL-3.0-or-later
#ifdef _WIN32
// Before SDL, whose headers can lower WINVER below the CM property APIs.
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <devpropdef.h>
#include <cfgmgr32.h>
#include <mmreg.h>
#include <mmdeviceapi.h>
#include <audioclient.h>
#include <wrl/client.h>
#endif
#ifdef HAVE_DUALSENSE_ALSA
#include <alsa/asoundlib.h>
#include <filesystem>
#include <fstream>
#include <cstdio>
#endif
#include "dualsensehaptics.h"
#include <ControllerHaptics.h>
#include <ControllerSpeakerPcm.h>

#if (defined(__linux__) || defined(_WIN32) || defined(MOONLIGHT_HAPTICS_TEST)) && SDL_VERSION_ATLEAST(2, 24, 0)
#include "dualsensehid.h"
#if defined(__linux__) || defined(_WIN32)
#include "dualsensebtaudio.h"
#endif
#include "../../../third-party/saxense/packet.h"
#include <array>
#include <atomic>
#include <limits>
#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <deque>
#include <memory>
#include <mutex>
#include <thread>
#include <string>
#include <vector>
#ifdef _WIN32
#include <future>
#endif

namespace {
using Clock = std::chrono::steady_clock;
constexpr auto staleChunk = std::chrono::milliseconds(40);
constexpr auto idleTimeout = std::chrono::milliseconds(60);
constexpr auto period = std::chrono::nanoseconds(32000000000LL / SAXENSE_RATE);

struct Chunk {
    uint32_t sequence;
    uint16_t frames;
    Clock::time_point received;
    std::array<uint8_t, ML_HAPTICS_MAX_FRAMES * ML_HAPTICS_FRAME_BYTES> pcm;
};

struct SpeakerChunk {
  uint32_t generation;
  uint32_t sequence;
  uint64_t samplePosition;
  uint16_t frames;
  uint16_t flags;
  Clock::time_point received;
  std::array<uint8_t, ML_SPEAKER_PCM_MAX_FRAMES * ML_SPEAKER_PCM_FRAME_BYTES>
      pcm;
};

// Input side shared by every transport. Workers own conversion and pacing.
std::atomic<uint64_t> nextSpeakerOwnerToken{0};
uint64_t allocateSpeakerOwner(std::atomic<uint64_t>& counter) {
  auto previous = counter.load(std::memory_order_relaxed);
  for (;;) {
    if (previous == std::numeric_limits<uint64_t>::max()) return 0;
    if (counter.compare_exchange_weak(previous, previous + 1, std::memory_order_relaxed))
      return previous + 1;
  }
}

struct Backend {
    std::atomic<uint64_t> speakerOwnerToken{allocateSpeakerOwner(nextSpeakerOwnerToken)};
    // Dedicated device-submission gate. Never acquire it under registryMutex.
    std::mutex speakerSubmissionMutex;
    std::mutex mutex;
    std::deque<Chunk> queue;
    std::deque<SpeakerChunk> speakerQueue;
    bool stopped = false;
    bool failed = false;
    bool waveformMode = false;
    bool speakerMode = false;
    Clock::time_point lastNonzero {};
    uint32_t latestSequence = 0;
    bool haveInputSequence = false;
    uint32_t speakerGeneration = 0;
    uint32_t speakerLatestSequence = 0;
    uint64_t speakerNextSamplePosition = 0;
    bool haveSpeakerSequence = false;
    bool haveSpeakerSamplePosition = false;

    virtual ~Backend() = default;
    virtual void notify() = 0; // Called with mutex held.
    virtual bool speakerOutputReady() const { return false; }
    virtual bool dropIdleSpeakerSilence() const { return false; }

    template<class Submit>
    bool submitSpeakerFrame(uint64_t owner, Submit submit) {
        std::lock_guard<std::mutex> submission(speakerSubmissionMutex);
        // The callback performs the actual device submission while this gate
        // is held. A stale owner must render no speaker samples, but may still
        // submit independent actuator output.
        return submit(owner != 0 && owner == speakerOwnerToken.load());
    }

    void resetSpeakerOwner() {
        std::lock_guard<std::mutex> submission(speakerSubmissionMutex);
        std::lock_guard<std::mutex> guard(mutex);
        speakerOwnerToken = allocateSpeakerOwner(nextSpeakerOwnerToken);
        speakerQueue.clear();
        speakerMode = false;
        speakerGeneration = 0;
        haveSpeakerSequence = false;
        haveSpeakerSamplePosition = false;
        notify();
    }

    bool playing() {
        std::lock_guard<std::mutex> guard(mutex);
        return !failed && (waveformMode || !queue.empty());
    }

    void receive(uint32_t sequence, const uint8_t* pcm, uint16_t frames) {
        std::lock_guard<std::mutex> guard(mutex);
        if (stopped || failed) return;
        // Filter before rumble priority or idle timers are changed. Ingress
        // retains sequence across idle silence, so delayed PCM cannot restart
        // an effect the host has already ended. Unsigned subtraction wraps.
        if (haveInputSequence && int32_t(sequence - latestSequence) <= 0) return;
        latestSequence = sequence;
        haveInputSequence = true;
        const auto now = Clock::now();
        const bool nonzero = std::any_of(pcm, pcm + frames * 4u,
                                        [](uint8_t sample) { return sample != 0; });
        if (nonzero) lastNonzero = now;
        // An open USB audio endpoint can send zeros indefinitely. Once the
        // effect has drained, those packets must neither acquire rumble
        // priority nor keep writing silence over ordinary rumble commands.
        if (!nonzero && !waveformMode && queue.empty()) return;
        // Overflow discards old audio; bounded memory and bounded playout latency.
        if (queue.size() >= 8) queue.clear();
        Chunk chunk {};
        chunk.sequence = sequence; chunk.frames = frames;
        chunk.received = now;
        memcpy(chunk.pcm.data(), pcm, frames * 4);
        queue.push_back(chunk);
        notify();
    }

    void receiveSpeaker(uint64_t owner, uint32_t generation, uint32_t sequence,
                        uint64_t samplePosition, uint16_t flags,
                        const uint8_t *pcm, uint16_t frames) {
      // Dropping one bounded audio block is preferable to stalling control.
      std::unique_lock<std::mutex> guard(mutex, std::try_to_lock);
      if (!guard.owns_lock()) return;
      if (!owner || owner != speakerOwnerToken.load()) return;
      if (stopped || failed || !speakerOutputReady() || !pcm || frames == 0 ||
          frames > ML_SPEAKER_PCM_MAX_FRAMES || generation == 0 ||
          (flags & ~ML_SPEAKER_PCM_FLAG_DISCONTINUITY) != 0)
        return;

      const bool generationChanged = speakerGeneration != generation;
      if (generationChanged) {
        if (speakerGeneration != 0 &&
            int32_t(generation - speakerGeneration) <= 0)
          return;
        speakerGeneration = generation;
        speakerQueue.clear();
        haveSpeakerSequence = false;
        haveSpeakerSamplePosition = false;
      }
      if (haveSpeakerSequence && int32_t(sequence - speakerLatestSequence) <= 0)
        return;
      if (haveSpeakerSamplePosition &&
          samplePosition < speakerNextSamplePosition &&
          !(flags & ML_SPEAKER_PCM_FLAG_DISCONTINUITY))
        return;

      const bool nonzero = std::any_of(pcm, pcm + frames * ML_SPEAKER_PCM_FRAME_BYTES,
                                       [](uint8_t value) { return value != 0; });
      // Keep advancing the ingress sequence even when idle silence is dropped.
      // Otherwise an open but silent device would continuously wake the HID
      // worker and overwrite ordinary controller rumble with silent reports.
      if (!nonzero && dropIdleSpeakerSilence() && !speakerMode && speakerQueue.empty()) {
        speakerLatestSequence = sequence;
        haveSpeakerSequence = true;
        speakerNextSamplePosition = samplePosition + frames;
        haveSpeakerSamplePosition = true;
        return;
      }

      SpeakerChunk chunk{};
      chunk.generation = generation;
      chunk.sequence = sequence;
      chunk.samplePosition = samplePosition;
      chunk.frames = frames;
      chunk.flags = flags;
      chunk.received = Clock::now();
      memcpy(chunk.pcm.data(), pcm, frames * ML_SPEAKER_PCM_FRAME_BYTES);
      if (generationChanged || (flags & ML_SPEAKER_PCM_FLAG_DISCONTINUITY) ||
          (haveSpeakerSamplePosition &&
           samplePosition != speakerNextSamplePosition)) {
        // Keep the new packet but remove queued pre-gap samples. The render
        // worker also clears its local FIFO when it observes this boundary.
        speakerQueue.clear();
        chunk.flags |= ML_SPEAKER_PCM_FLAG_DISCONTINUITY;
      }
      if (speakerQueue.size() >= 8) {
        speakerQueue.clear();
        chunk.flags |= ML_SPEAKER_PCM_FLAG_DISCONTINUITY;
      }
      speakerLatestSequence = sequence;
      haveSpeakerSequence = true;
      speakerNextSamplePosition = samplePosition + frames;
      haveSpeakerSamplePosition = true;
      speakerQueue.push_back(chunk);
      notify();
    }
};

struct Playback final : Backend {
    std::unique_ptr<DualSenseHidOutput> output;
    SDL_GameController* controller = nullptr;
    SDL_AudioStream* converter = nullptr;
    std::condition_variable wake;
    std::thread worker;
#if defined(__linux__) || defined(_WIN32)
    std::unique_ptr<DualSenseBtAudio> speaker;
    // The silent 0x36 setup report switches the pad into its audio session.
    // It is sent on the first audible speaker PCM, not at connect. Worker only.
    bool speakerConfigured = false;
    bool speakerRejected = false; // Guarded by mutex.
    bool speakerOutputReady() const override { return speaker && speaker->ready() && !speakerRejected; }
    bool dropIdleSpeakerSilence() const override { return true; }
#endif

    ~Playback() override {
        { std::lock_guard<std::mutex> lock(mutex); stopped = true; }
        wake.notify_all();
        if (worker.joinable()) worker.join();
        if (converter) SDL_FreeAudioStream(converter);
    }

    void notify() override { wake.notify_all(); }

    bool write(uint8_t sequence, const uint8_t* samples) {
        uint8_t report[SAXENSE_REPORT_BYTES];
        saxense_packet(report, sequence, samples);
#if defined(__linux__) || defined(_WIN32)
        if (speakerConfigured) {
            // Speaker and haptics share one Bluetooth audio-session sequence.
            report[1] = uint8_t((sequence & 15) << 4);
            DualSenseBtAudio::checksum(report, sizeof(report));
        }
#endif
        return output->write(report, sizeof(report));
    }

    void run() {
        uint8_t sequence = 0;
#if defined(__linux__) || defined(_WIN32)
        uint8_t audioSequence = 0;
#endif
        uint32_t expected = 0;
        bool haveSequence = false;
        bool active = false;
#if defined(__linux__) || defined(_WIN32)
        std::deque<int16_t> speakerFifo;
        uint64_t speakerOwner = speakerOwnerToken.load();
        auto speakerLastNonzero = Clock::time_point{};
        auto speakerFirstNonzero = Clock::time_point{};
        bool speakerPrimed = false;
        unsigned speakerSetupFailures = 0;
        auto speakerSetupRetryAt = Clock::time_point{};
#endif
        auto deadline = Clock::now();
        std::unique_lock<std::mutex> lock(mutex);
        while (!stopped && !failed) {
            if (!active) {
                wake.wait(lock, [&] { return stopped || !queue.empty() || !speakerQueue.empty(); });
                if (stopped) break;
                active = true;
                deadline = Clock::now();
            }
            const auto now = Clock::now();
            if (!waveformMode && !queue.empty()) {
                // Clear SDL's remembered emulated rumble so later LED writes
                // cannot inadvertently disable waveform playback.
                lock.unlock();
                SDL_GameControllerRumble(controller, 0, 0, 0);
                lock.lock();
                waveformMode = true;
            }
#if defined(__linux__) || defined(_WIN32)
            if (speakerOwner != speakerOwnerToken.load()) {
                speakerOwner = speakerOwnerToken.load();
                speakerFifo.clear();
                speakerLastNonzero = {};
                speakerFirstNonzero = {};
                speakerPrimed = false;
            }
            while (!speakerQueue.empty()) {
                auto chunk = speakerQueue.front();
                speakerQueue.pop_front();
                if (now - chunk.received > staleChunk || (chunk.flags & ML_SPEAKER_PCM_FLAG_DISCONTINUITY)) {
                    speakerFifo.clear();
                    speakerPrimed = false;
                    speakerFirstNonzero = {};
                    speakerLastNonzero = {};
                }
                if (now - chunk.received > staleChunk) continue;
                bool nonzero = false;
                for (size_t i = 0; i < chunk.frames * 2u; ++i) {
                    const auto value = int16_t(MlSpeakerRead16(chunk.pcm.data() + i * 2));
                    speakerFifo.push_back(value);
                    nonzero |= value != 0;
                }
                if (nonzero) {
                    speakerLastNonzero = now;
                    if (speakerFirstNonzero == Clock::time_point{}) speakerFirstNonzero = now;
                }
                // Bound latency if the network producer gets ahead.
                if (speakerFifo.size() > DualSenseBtAudio::inputFrames * 2 * 4)
                    speakerFifo.erase(speakerFifo.begin(), speakerFifo.end() - DualSenseBtAudio::inputFrames * 2);
            }
            if (speaker && !speakerConfigured && !speakerRejected &&
                speakerLastNonzero != Clock::time_point{} &&
                now - speakerLastNonzero <= std::chrono::milliseconds(80) &&
                now >= speakerSetupRetryAt) {
                // First audible speaker PCM: send the deferred silent setup
                // report. Some HID stacks allow haptic reports but reject the
                // larger audio report; fall back to haptics-only output then.
                // Unlike the old connect-time probe this write competes with
                // live haptics traffic, so retry transient failures first.
                lock.unlock();
                const std::array<int16_t, DualSenseBtAudio::inputFrames * 2> silence{};
                std::array<uint8_t, DualSenseBtAudio::reportBytes> report{};
                const bool configured = speaker->make(sequence, audioSequence, silence.data(), nullptr, report, false) &&
                                        output->configure(report.data(), report.size());
                lock.lock();
                ++sequence;
                ++audioSequence;
                if (configured) {
                    speakerConfigured = true;
                    SDL_LogInfo(SDL_LOG_CATEGORY_INPUT, "DualSense Bluetooth speaker audio session started");
                } else {
                    speakerFifo.clear();
                    speakerLastNonzero = {};
                    speakerFirstNonzero = {};
                    speakerPrimed = false;
                    if (++speakerSetupFailures >= 3) {
                        speakerRejected = true;
                        speakerQueue.clear();
                        SDL_LogWarn(SDL_LOG_CATEGORY_INPUT, "DualSense rejected the Bluetooth speaker report; speaker audio disabled");
                    } else {
                        speakerSetupRetryAt = Clock::now() + std::chrono::seconds(1);
                        SDL_LogWarn(SDL_LOG_CATEGORY_INPUT, "DualSense Bluetooth speaker setup report failed; retrying on later speaker PCM");
                    }
                }
            }
#endif
            while (!queue.empty()) {
                auto chunk = queue.front();
                queue.pop_front();
                if (now - chunk.received > std::chrono::milliseconds(40)) {
                    SDL_AudioStreamClear(converter); haveSequence = false; continue;
                }
                if (haveSequence && chunk.sequence != expected) {
                    // Drop late/duplicate packets. On loss, discard resampler
                    // history rather than replaying samples from before the gap.
                    if (int32_t(chunk.sequence - expected) < 0) continue;
                    SDL_AudioStreamClear(converter);
                }
                expected = chunk.sequence + 1; haveSequence = true;
                if (SDL_AudioStreamAvailable(converter) > 4 * SAXENSE_PCM_BYTES)
                    SDL_AudioStreamClear(converter);
                if (SDL_AudioStreamPut(converter, chunk.pcm.data(), chunk.frames * 4) < 0) {
                    failed = true; break;
                }
            }
            if (failed) break;
            if (Clock::now() < deadline) {
                wake.wait_until(lock, deadline, [&] { return stopped; });
                continue;
            }
            uint8_t samples[SAXENSE_PCM_BYTES] {};
            if (SDL_AudioStreamAvailable(converter) >= SAXENSE_PCM_BYTES &&
                SDL_AudioStreamGet(converter, samples, sizeof(samples)) != sizeof(samples)) {
                failed = true; break;
            }
            const bool hapticsIdle = now - lastNonzero > std::chrono::milliseconds(60);
            const bool includeHaptics = !hapticsIdle || waveformMode;
            if (hapticsIdle) {
                SDL_AudioStreamClear(converter);
                memset(samples, 0, sizeof(samples));
                waveformMode = false; haveSequence = false;
            }
#if defined(__linux__) || defined(_WIN32)
            const bool speakerPending = speakerConfigured && speakerLastNonzero != Clock::time_point{} &&
                now - speakerLastNonzero <= std::chrono::milliseconds(80);
            if (speakerPending && !speakerPrimed &&
                (speakerFifo.size() >= DualSenseBtAudio::inputFrames * 2 ||
                 now - speakerFirstNonzero >= std::chrono::milliseconds(20))) speakerPrimed = true;
            const bool speakerActive = speakerPending && speakerPrimed;
            // Prebuffered samples also need discontinuity packets, including
            // silent ones, so the worker can discard obsolete audio promptly.
            speakerMode = speakerPending;
            std::array<int16_t, DualSenseBtAudio::inputFrames * 2> speakerSamples{};
            if (speakerActive) {
                for (auto &sample : speakerSamples) {
                    if (speakerFifo.empty()) break;
                    sample = speakerFifo.front();
                    speakerFifo.pop_front();
                }
            } else if (!speakerPending) {
                speakerFifo.clear();
                speakerPrimed = false;
                speakerFirstNonzero = {};
            }
            active = !hapticsIdle || speakerPending;
            const auto outputOwner = speakerOwner;
#else
            active = !hapticsIdle;
#endif
            lock.unlock();
            bool success = true;
#if defined(__linux__) || defined(_WIN32)
            if (speakerActive) {
                success = submitSpeakerFrame(outputOwner, [&](bool validOwner) {
                    if (!validOwner) return !includeHaptics || write(sequence++, samples);
                    std::array<uint8_t, DualSenseBtAudio::reportBytes> report{};
                    return speaker->make(sequence++, audioSequence++, speakerSamples.data(),
                                         samples, report, includeHaptics) &&
                           output->write(report.data(), report.size());
                });
            } else
#endif
            if (includeHaptics) {
                success = write(sequence++, samples);
            }
            lock.lock();
            failed = !success;
            if (!active) waveformMode = false;
            // Do not burst old samples after a scheduler stall.
            deadline = std::max(deadline + period, Clock::now());
        }
        queue.clear();
        speakerQueue.clear();
        const bool stopWaveform = waveformMode && !failed;
        waveformMode = false;
        lock.unlock();
        uint8_t silence[SAXENSE_PCM_BYTES] {};
        if (stopWaveform) write(sequence++, silence);
        if (failed) SDL_LogWarn(SDL_LOG_CATEGORY_INPUT, "DualSense waveform output failed; reconnect the controller to retry");
        // std::thread does not run SDL_CreateThread's TLS cleanup wrapper.
        SDL_TLSCleanup();
    }
};

#if defined(_WIN32) || defined(HAVE_DUALSENSE_ALSA)
// The pad's USB audio endpoint is opened only once PCM for it arrives and is
// closed again after this much inactivity, so sessions that never carry
// haptics or speaker audio leave the endpoint (possibly WASAPI-exclusive)
// free for other applications.
constexpr auto usbCloseDelay = std::chrono::seconds(5);

// Both native USB renderers submit the same four channels in USB order.
// The device handle is owned exclusively by the worker thread: it is opened,
// used and closed there, and the destructor joins the worker first.
struct UsbPlayback : Backend {
    SDL_GameController* controller = nullptr;
    std::thread worker;
    const char* api = "";

    bool speakerOutputReady() const override { return true; }
    bool dropIdleSpeakerSilence() const override { return true; }
    // Worker thread only. Returns the render period in frames, or 0.
    virtual size_t openDevice() = 0;
    virtual void closeDevice() = 0;
    virtual long availableFrames() = 0;
    virtual long renderFrames(const float* samples, size_t frames) = 0;
    // Waits for a PCM notification (and device period while rendering).
    // A negative timeout waits until notified.
    virtual bool waitForDevice(bool rendering, std::chrono::milliseconds timeout) = 0;

    void stop() {
        { std::lock_guard<std::mutex> lock(mutex); stopped = true; }
        notify();
        if (worker.joinable()) worker.join();
    }

    void play() {
        constexpr size_t prebufferFrames = 480;   // 10 ms absorbs packet jitter.
        constexpr size_t maxFrames = 48 * 40;     // Bound queued playout latency.
        constexpr auto prebufferTimeout = std::chrono::milliseconds(10);
        std::vector<int16_t> actuatorFifo;
        std::vector<int16_t> speakerFifo;
        actuatorFifo.reserve((maxFrames + ML_HAPTICS_MAX_FRAMES) * 2);
        speakerFifo.reserve((maxFrames + ML_SPEAKER_PCM_MAX_FRAMES) * 2);
        size_t bufferFrames = 0;
        std::vector<int16_t> actuatorFrame;
        std::vector<int16_t> speakerFrame;
        std::vector<float> outputFrame;
        bool deviceOpen = false;
        auto lastUse = Clock::time_point{};
        auto retryOpenAt = Clock::time_point{};
        uint32_t expected = 0;
        bool haveSequence = false;
        bool active = false;
        bool started = false;
        auto startBy = Clock::now();
        uint64_t renderedSpeakerOwner = 0;
        uint32_t speakerGeneration = 0;
        uint64_t speakerExpectedPosition = 0;
        bool haveSpeakerPosition = false;
        bool speakerActive = false;
        bool speakerStarted = false;
        auto speakerStartBy = Clock::now();
        auto speakerLastPacket = Clock::time_point{};
        const auto resetPlayout = [&] {
            actuatorFifo.clear();
            speakerFifo.clear();
            active = started = haveSequence = false;
            speakerActive = speakerStarted = haveSpeakerPosition = false;
            speakerLastPacket = {};
        };
        std::unique_lock<std::mutex> lock(mutex);
        while (!stopped) {
            // Reconnect can rotate a retained endpoint without recreating this
            // worker. Discard its private FIFO at the next synchronized turn.
            if (renderedSpeakerOwner != speakerOwnerToken) {
              renderedSpeakerOwner = speakerOwnerToken;
              speakerFifo.clear();
              speakerGeneration = 0;
              haveSpeakerPosition = false;
              speakerActive = speakerStarted = false;
              speakerLastPacket = {};
            }
            if (!deviceOpen && (!queue.empty() || !speakerQueue.empty())) {
                // First audible PCM for this pad (ingress already drops idle
                // silence): open the endpoint now. After a failure, drop PCM
                // until the back-off expires so ordinary rumble keeps working.
                if (Clock::now() >= retryOpenAt) {
                    lock.unlock();
                    bufferFrames = openDevice();
                    lock.lock();
                    deviceOpen = bufferFrames != 0;
                    if (deviceOpen) {
                        actuatorFrame.assign(bufferFrames * 2, 0);
                        speakerFrame.assign(bufferFrames * 2, 0);
                        outputFrame.assign(bufferFrames * 4, 0.0f);
                        lastUse = Clock::now();
                        SDL_LogInfo(SDL_LOG_CATEGORY_INPUT, "DualSense USB audio endpoint opened on first PCM (%s)", api);
                    } else {
                        retryOpenAt = Clock::now() + usbCloseDelay;
                        SDL_LogWarn(SDL_LOG_CATEGORY_INPUT, "Cannot open the DualSense's four-channel USB audio endpoint (%s); retrying on later PCM", api);
                    }
                }
                if (!deviceOpen) {
                    queue.clear();
                    speakerQueue.clear();
                    waveformMode = false;
                    lock.unlock();
                    waitForDevice(false, std::chrono::milliseconds(-1));
                    lock.lock();
                    continue;
                }
            }
            if (!active && !queue.empty()) {
                // Clear SDL's remembered emulated rumble, as on Bluetooth.
                lock.unlock();
                SDL_GameControllerRumble(controller, 0, 0, 0);
                lock.lock();
                active = true; started = false;
                waveformMode = true;
                startBy = Clock::now() + prebufferTimeout;
            }
            if (!speakerActive && !speakerQueue.empty()) {
              speakerActive = true;
              speakerStarted = false;
              speakerStartBy = Clock::now() + prebufferTimeout;
            }
            const auto now = Clock::now();
            while (!queue.empty()) {
                const Chunk& chunk = queue.front();
                const bool stale = now - chunk.received > staleChunk;
                // Drop late/duplicate packets and discard buffered samples across
                // a discontinuity rather than replaying pre-loss feedback.
                const bool late = haveSequence && int32_t(chunk.sequence - expected) < 0;
                if (stale || (!late && haveSequence && chunk.sequence != expected)) {
                  actuatorFifo.clear();
                  haveSequence = false;
                }
                if (!stale && !late) {
                    expected = chunk.sequence + 1; haveSequence = true;
                    for (unsigned i = 0; i < chunk.frames * 2u; ++i)
                      actuatorFifo.push_back(
                          int16_t(MlHapticsRead16(chunk.pcm.data() + i * 2)));
                }
                queue.pop_front();
            }
            while (!speakerQueue.empty()) {
              const SpeakerChunk &chunk = speakerQueue.front();
              const bool stale = now - chunk.received > staleChunk;
              if (chunk.generation != speakerGeneration) {
                speakerFifo.clear();
                speakerGeneration = chunk.generation;
                haveSpeakerPosition = false;
              }
              const bool discontinuity =
                  (chunk.flags & ML_SPEAKER_PCM_FLAG_DISCONTINUITY) != 0;
              if (stale || discontinuity ||
                  (haveSpeakerPosition &&
                   chunk.samplePosition != speakerExpectedPosition)) {
                speakerFifo.clear();
                haveSpeakerPosition = false;
              }
              if (!stale) {
                speakerExpectedPosition = chunk.samplePosition + chunk.frames;
                haveSpeakerPosition = true;
                for (unsigned i = 0; i < chunk.frames * 2u; ++i)
                  speakerFifo.push_back(
                      int16_t(MlSpeakerRead16(chunk.pcm.data() + i * 2)));
                speakerLastPacket = chunk.received;
                speakerActive = true;
              }
              speakerQueue.pop_front();
            }
            if (actuatorFifo.size() > maxFrames * 2)
              actuatorFifo.erase(actuatorFifo.begin(),
                                 actuatorFifo.end() - prebufferFrames * 2);
            if (speakerFifo.size() > maxFrames * 2)
              speakerFifo.erase(speakerFifo.begin(),
                                speakerFifo.end() - prebufferFrames * 2);
            if (active && now - lastNonzero > idleTimeout) {
                // Already-submitted samples drain; afterwards the engine renders silence.
                actuatorFifo.clear();
                active = false; started = false; haveSequence = false;
                waveformMode = false;
            }
            if (speakerActive && speakerLastPacket != Clock::time_point{} &&
                now - speakerLastPacket > idleTimeout) {
              speakerFifo.clear();
              speakerActive = false;
              speakerStarted = false;
              haveSpeakerPosition = false;
            }
            speakerMode = speakerActive;
            lock.unlock();

            const bool rendering = active || speakerActive;
            if (rendering) lastUse = now;
            if (deviceOpen && !rendering && now - lastUse >= usbCloseDelay) {
                // Idle long enough that the submitted tail has long drained.
                closeDevice();
                deviceOpen = false;
                SDL_LogInfo(SDL_LOG_CATEGORY_INPUT, "DualSense USB audio endpoint closed after inactivity (%s)", api);
            }

            if (active && !started &&
                (actuatorFifo.size() >= prebufferFrames * 2 || now >= startBy))
              started = true;
            if (speakerActive && !speakerStarted &&
                (speakerFifo.size() >= prebufferFrames * 2 ||
                 now >= speakerStartBy))
              speakerStarted = true;
            const bool success = !deviceOpen || submitSpeakerFrame(renderedSpeakerOwner, [&](bool ownerMatches) {
              if (!ownerMatches) {
                speakerFifo.clear();
                speakerActive = speakerStarted = false;
                haveSpeakerPosition = false;
              }
              if ((started && !actuatorFifo.empty()) ||
                  (speakerStarted && !speakerFifo.empty())) {
                const auto available = availableFrames();
                if (available < 0) return false;
                const size_t readyFrames = std::max(
                    started ? actuatorFifo.size() / 2 : 0,
                    speakerStarted ? speakerFifo.size() / 2 : 0);
                const size_t frames = std::min({size_t(available), bufferFrames, readyFrames});
                if (frames) {
                    const size_t samples = frames * 2;
                    const size_t speakerSamples = speakerStarted ? std::min(samples, speakerFifo.size()) : 0;
                    const size_t actuatorSamples = started ? std::min(samples, actuatorFifo.size()) : 0;
                    std::fill_n(speakerFrame.begin(), samples, int16_t{});
                    std::fill_n(actuatorFrame.begin(), samples, int16_t{});
                    std::copy_n(speakerFifo.begin(), speakerSamples, speakerFrame.begin());
                    std::copy_n(actuatorFifo.begin(), actuatorSamples, actuatorFrame.begin());
                    MlSpeakerPcmRouteFourChannel(speakerFrame.data(), actuatorFrame.data(),
                                                outputFrame.data(), frames);
                    const auto submitted = renderFrames(outputFrame.data(), frames);
                    if (submitted < 0 || size_t(submitted) > frames) return false;
                    speakerFifo.erase(speakerFifo.begin(), speakerFifo.begin() +
                                      std::min(speakerSamples, size_t(submitted) * 2));
                    actuatorFifo.erase(actuatorFifo.begin(), actuatorFifo.begin() +
                                        std::min(actuatorSamples, size_t(submitted) * 2));
                }
              }
              return true;
            });
            if (!success) {
                // Device lost or invalidated: release it and reopen on later PCM.
                closeDevice();
                deviceOpen = false;
                resetPlayout();
                retryOpenAt = now + usbCloseDelay;
                SDL_LogWarn(SDL_LOG_CATEGORY_INPUT, "DualSense USB audio output failed (%s); endpoint closed", api);
            }
            // While rendering, also wake for engine periods and idle/prebuffer
            // deadlines. An open idle endpoint wakes for its close deadline;
            // a closed one sleeps until a packet or stop request.
            auto timeout = std::chrono::milliseconds(-1);
            if (deviceOpen && !(active || speakerActive)) {
                const auto remaining = usbCloseDelay - (Clock::now() - lastUse);
                timeout = std::max(std::chrono::milliseconds(1),
                                   std::chrono::ceil<std::chrono::milliseconds>(remaining));
            }
            const bool ready = waitForDevice(deviceOpen && (active || speakerActive), timeout);
            lock.lock();
            if (!success) waveformMode = false;
            if (!ready) { failed = true; break; }
        }
        queue.clear();
        speakerQueue.clear();
        waveformMode = false;
        const bool deviceFailed = failed;
        lock.unlock();
        if (deviceOpen) closeDevice();
        if (deviceFailed) SDL_LogWarn(SDL_LOG_CATEGORY_INPUT, "DualSense waveform output failed; reconnect the controller to retry");
    }
};
#endif

#ifdef _WIN32
using Microsoft::WRL::ComPtr;

// Defined locally so this translation unit needs no INITGUID instantiation.
const DEVPROPKEY deviceInstanceIdKey =
    {{0x78c34fc8, 0x104a, 0x4aca, {0x9e, 0xa4, 0x52, 0x4d, 0x52, 0x99, 0x6e, 0x57}}, 256};
const DEVPROPKEY deviceContainerIdKey =
    {{0x8c7ed206, 0x3f8a, 0x4827, {0xb3, 0xab, 0xae, 0x9e, 0x1f, 0xae, 0xfc, 0x6c}}, 2};
const PROPERTYKEY endpointContainerIdKey =
    {{0x8c7ed206, 0x3f8a, 0x4827, {0xb3, 0xab, 0xae, 0x9e, 0x1f, 0xae, 0xfc, 0x6c}}, 2};
const GUID noContainer = {0x00000000, 0x0000, 0x0000, {0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff}};
const GUID pcmSubtype = {0x00000001, 0x0000, 0x0010, {0x80, 0x00, 0x00, 0xaa, 0x00, 0x38, 0x9b, 0x71}};
const GUID floatSubtype = {0x00000003, 0x0000, 0x0010, {0x80, 0x00, 0x00, 0xaa, 0x00, 0x38, 0x9b, 0x71}};

// The HID interface and the USB audio function share one device container.
bool containerForInterface(const char* path, GUID& container) {
    const int chars = MultiByteToWideChar(CP_UTF8, 0, path, -1, nullptr, 0);
    if (chars <= 0) return false;
    std::wstring interfacePath(chars, L'\0');
    if (MultiByteToWideChar(CP_UTF8, 0, path, -1, &interfacePath[0], chars) != chars) return false;
    DEVPROPTYPE type = DEVPROP_TYPE_EMPTY;
    WCHAR instance[MAX_DEVICE_ID_LEN] {};
    ULONG size = sizeof(instance);
    if (CM_Get_Device_Interface_PropertyW(interfacePath.c_str(), &deviceInstanceIdKey, &type,
                                          reinterpret_cast<PBYTE>(instance), &size, 0) != CR_SUCCESS ||
        type != DEVPROP_TYPE_STRING) return false;
    DEVINST node = 0;
    if (CM_Locate_DevNodeW(&node, instance, CM_LOCATE_DEVNODE_NORMAL) != CR_SUCCESS) return false;
    size = sizeof(container);
    return CM_Get_DevNode_PropertyW(node, &deviceContainerIdKey, &type,
                                    reinterpret_cast<PBYTE>(&container), &size, 0) == CR_SUCCESS &&
        type == DEVPROP_TYPE_GUID && !IsEqualGUID(container, noContainer);
}

// USB: Windows exposes the actuators as channels 3/4 of the controller's
// four-channel render endpoint, the same path native PC games use.
struct WasapiPlayback final : UsbPlayback {
    GUID container {};
    ComPtr<IMMDevice> device;
    HANDLE dataEvent = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    HANDLE audioEvent = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    ComPtr<IAudioClient> client;
    ComPtr<IAudioRenderClient> render;
    UINT32 bufferFrames = 0;
    bool exclusive = false;

    ~WasapiPlayback() override {
        stop();
        if (audioEvent) CloseHandle(audioEvent);
        if (dataEvent) CloseHandle(dataEvent);
    }

    void notify() override { if (dataEvent) SetEvent(dataEvent); }

    long availableFrames() override {
        UINT32 padding = 0;
        if (FAILED(client->GetCurrentPadding(&padding)) || padding > bufferFrames) return -1;
        return bufferFrames - padding;
    }

    long renderFrames(const float* samples, size_t frames) override {
        BYTE* buffer = nullptr;
        if (FAILED(render->GetBuffer(UINT32(frames), &buffer))) return -1;
        if (exclusive) {
            auto* output = reinterpret_cast<int16_t*>(buffer);
            for (size_t i = 0; i < frames * 4; ++i)
                output[i] = int16_t(samples[i] * 32768.0f);
        } else {
            memcpy(buffer, samples, frames * 4 * sizeof(float));
        }
        return SUCCEEDED(render->ReleaseBuffer(UINT32(frames), 0)) ? long(frames) : -1;
    }

    bool waitForDevice(bool rendering, std::chrono::milliseconds timeout) override {
        const HANDLE events[] = {dataEvent, audioEvent};
        const DWORD wait = rendering ? 5 : timeout.count() < 0 ? INFINITE : DWORD(timeout.count());
        return WaitForMultipleObjects(rendering && !exclusive ? 2 : 1, events, FALSE, wait) != WAIT_FAILED;
    }

    // Locates the endpoint and checks that a usable four-channel format
    // exists, without initializing (and so without holding) an audio stream.
    bool probe() {
        ComPtr<IMMDeviceEnumerator> enumerator;
        ComPtr<IMMDeviceCollection> endpoints;
        UINT count = 0;
        if (FAILED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, IID_PPV_ARGS(&enumerator))) ||
            FAILED(enumerator->EnumAudioEndpoints(eRender, DEVICE_STATE_ACTIVE, &endpoints)) ||
            FAILED(endpoints->GetCount(&count))) return false;
        for (UINT i = 0; i < count && !device; ++i) {
            ComPtr<IMMDevice> candidate;
            ComPtr<IPropertyStore> properties;
            if (FAILED(endpoints->Item(i, &candidate)) ||
                FAILED(candidate->OpenPropertyStore(STGM_READ, &properties))) continue;
            PROPVARIANT value;
            PropVariantInit(&value);
            if (SUCCEEDED(properties->GetValue(endpointContainerIdKey, &value)) &&
                value.vt == VT_CLSID && value.puuid && IsEqualGUID(*value.puuid, container)) device = candidate;
            PropVariantClear(&value);
        }
        if (!device) return false; // Bluetooth or audio function disabled.

        ComPtr<IAudioClient> probeClient;
        if (FAILED(device->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr,
                                    reinterpret_cast<void**>(probeClient.GetAddressOf())))) return false;
        WAVEFORMATEX* mix = nullptr;
        if (SUCCEEDED(probeClient->GetMixFormat(&mix))) {
            const bool quad = mix->nChannels == 4;
            CoTaskMemFree(mix);
            if (quad) return true;
        }
        WAVEFORMATEXTENSIBLE format {};
        if (exclusiveFormat(probeClient.Get(), format)) return true;
        SDL_LogWarn(SDL_LOG_CATEGORY_INPUT,
                    "DualSense needs a four-channel shared mix or exclusive USB audio access");
        return false;
    }

    size_t openDevice() override {
        if (!device || FAILED(device->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr,
                                               reinterpret_cast<void**>(client.GetAddressOf())))) return 0;
        if (!openShared()) {
            // Windows can expose a stereo shared mix for a four-channel USB
            // device. Use its native USB format when exclusive access is
            // permitted so the engine cannot fold actuator data into audio.
            client.Reset();
            if (FAILED(device->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr,
                                        reinterpret_cast<void**>(client.GetAddressOf()))) ||
                !openExclusive()) {
                closeDevice();
                return 0;
            }
        }
        if (FAILED(client->GetBufferSize(&bufferFrames)) || bufferFrames == 0 ||
            FAILED(client->GetService(IID_PPV_ARGS(&render))) || FAILED(client->Start())) {
            closeDevice();
            return 0;
        }
        if (exclusive) SDL_LogInfo(SDL_LOG_CATEGORY_INPUT, "DualSense USB audio using native four-channel WASAPI exclusive mode");
        return bufferFrames;
    }

    void closeDevice() override {
        if (client) client->Stop();
        render.Reset();
        client.Reset();
        exclusive = false;
        bufferFrames = 0;
    }

    bool openShared() {
        WAVEFORMATEX* mix = nullptr;
        if (FAILED(client->GetMixFormat(&mix))) return false;
        const WORD channels = mix->nChannels;
        const DWORD mask = mix->wFormatTag == WAVE_FORMAT_EXTENSIBLE ?
            reinterpret_cast<WAVEFORMATEXTENSIBLE*>(mix)->dwChannelMask : 0;
        CoTaskMemFree(mix);
        if (channels != 4) return false;

        WAVEFORMATEXTENSIBLE format = usbFormat(32, mask, floatSubtype);
        return SUCCEEDED(client->Initialize(AUDCLNT_SHAREMODE_SHARED,
                                            AUDCLNT_STREAMFLAGS_EVENTCALLBACK |
                                                AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM |
                                                AUDCLNT_STREAMFLAGS_SRC_DEFAULT_QUALITY,
                                            20 * 10000, 0, &format.Format, nullptr)) &&
            SUCCEEDED(client->SetEventHandle(audioEvent));
    }

    static bool exclusiveFormat(IAudioClient* audioClient, WAVEFORMATEXTENSIBLE& format) {
        constexpr DWORD quad = SPEAKER_FRONT_LEFT | SPEAKER_FRONT_RIGHT | SPEAKER_BACK_LEFT | SPEAKER_BACK_RIGHT;
        format = usbFormat(16, quad, pcmSubtype);
        if (audioClient->IsFormatSupported(AUDCLNT_SHAREMODE_EXCLUSIVE, &format.Format, nullptr) == S_OK)
            return true;
        format.Format.wFormatTag = WAVE_FORMAT_PCM;
        format.Format.cbSize = 0;
        return audioClient->IsFormatSupported(AUDCLNT_SHAREMODE_EXCLUSIVE, &format.Format, nullptr) == S_OK;
    }

    bool openExclusive() {
        WAVEFORMATEXTENSIBLE format {};
        if (!exclusiveFormat(client.Get(), format)) return false;
        exclusive = SUCCEEDED(client->Initialize(AUDCLNT_SHAREMODE_EXCLUSIVE, 0, 20 * 10000, 0,
                                                 &format.Format, nullptr));
        return exclusive;
    }

    static WAVEFORMATEXTENSIBLE usbFormat(WORD bits, DWORD mask, const GUID& subtype) {
        WAVEFORMATEXTENSIBLE format {};
        format.Format.wFormatTag = WAVE_FORMAT_EXTENSIBLE;
        format.Format.nChannels = 4;
        format.Format.nSamplesPerSec = 48000;
        format.Format.wBitsPerSample = bits;
        format.Format.nBlockAlign = 4 * (bits / 8);
        format.Format.nAvgBytesPerSec = 48000 * format.Format.nBlockAlign;
        format.Format.cbSize = sizeof(WAVEFORMATEXTENSIBLE) - sizeof(WAVEFORMATEX);
        format.Samples.wValidBitsPerSample = bits;
        format.dwChannelMask = mask;
        format.SubFormat = subtype;
        return format;
    }

    void run(std::promise<bool>& ready) {
        const HRESULT com = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
        const bool found = SUCCEEDED(com) && audioEvent && dataEvent && probe();
        ready.set_value(found);
        if (found) play(); // Opens and closes the stream on demand.
        closeDevice();
        device.Reset();
        if (SUCCEEDED(com)) CoUninitialize();
        SDL_TLSCleanup();
    }

};
#endif

#ifdef HAVE_DUALSENSE_ALSA
namespace fs = std::filesystem;

fs::path usbDevice(const fs::path& sysfsEntry) {
    std::error_code error;
    auto path = fs::canonical(sysfsEntry, error);
    while (!path.empty() && path != path.root_path()) {
        if (fs::exists(path / "idVendor", error) && fs::exists(path / "idProduct", error))
            return path;
        path = path.parent_path();
    }
    return {};
}

struct AlsaPlayback final : UsbPlayback {
    std::vector<std::string> candidates; // hw:C,D playback nodes on this pad.
    snd_pcm_t* pcm = nullptr;
    std::mutex eventMutex;
    std::condition_variable event;
    bool signaled = false;

    ~AlsaPlayback() override {
        stop();
        closeDevice();
    }

    void notify() override {
        { std::lock_guard<std::mutex> lock(eventMutex); signaled = true; }
        event.notify_one();
    }

    bool waitForDevice(bool rendering, std::chrono::milliseconds timeout) override {
        std::unique_lock<std::mutex> lock(eventMutex);
        if (rendering)
            event.wait_for(lock, std::chrono::milliseconds(5), [&] { return signaled; });
        else if (timeout.count() >= 0)
            event.wait_for(lock, timeout, [&] { return signaled; });
        else
            event.wait(lock, [&] { return signaled; });
        signaled = false;
        return true;
    }

    long recover(long result) {
        if (result == -EAGAIN || result == -EINTR) return 0;
        // A short effect can drain completely before the next one begins.
        if (result == -EPIPE && snd_pcm_prepare(pcm) == 0) return 0;
        return result;
    }

    long availableFrames() override {
        return recover(snd_pcm_avail_update(pcm));
    }

    long renderFrames(const float* samples, size_t frames) override {
        std::array<int16_t, ML_SPEAKER_PCM_MAX_FRAMES * 4> output;
        for (size_t i = 0; i < frames * 4; ++i)
            output[i] = int16_t(samples[i] * 32768.0f);
        return recover(snd_pcm_writei(pcm, output.data(), frames));
    }

    size_t openDevice() override {
        for (const auto& name : candidates) {
            if (snd_pcm_open(&pcm, name.c_str(), SND_PCM_STREAM_PLAYBACK, SND_PCM_NONBLOCK) < 0) {
                pcm = nullptr;
                continue;
            }
            if (snd_pcm_set_params(pcm, SND_PCM_FORMAT_S16, SND_PCM_ACCESS_RW_INTERLEAVED,
                                   4, 48000, 0, 20000) == 0) {
                // Tell ALSA to start with the first block. Short effects may never
                // fill the entire device buffer.
                snd_pcm_sw_params_t* sw;
                snd_pcm_sw_params_alloca(&sw);
                if (snd_pcm_sw_params_current(pcm, sw) == 0 &&
                    snd_pcm_sw_params_set_start_threshold(pcm, sw, 1) == 0 &&
                    snd_pcm_sw_params(pcm, sw) == 0)
                    return ML_SPEAKER_PCM_MAX_FRAMES;
            }
            closeDevice();
        }
        return 0;
    }

    void closeDevice() override {
        if (pcm) snd_pcm_close(pcm);
        pcm = nullptr;
    }
};

std::shared_ptr<Backend> openAlsaUsb(SDL_GameController* controller, const char* sdlPath,
                                    const fs::path& sysClass = "/sys/class") {
    const fs::path device(sdlPath);
    const auto node = device.filename();
    fs::path hid;
    if (device.parent_path() == "/dev" && node.string().rfind("hidraw", 0) == 0)
        hid = sysClass / "hidraw" / node;
    else if (device.parent_path() == "/dev/input" && node.string().rfind("event", 0) == 0)
        hid = sysClass / "input" / node;
    else
        return nullptr;
    const auto parent = usbDevice(hid);
    if (parent.empty()) return nullptr;
    // A Bluetooth receiver can itself be on USB. Require the controller's own
    // Sony USB identity on this exact parent before matching any audio device.
    unsigned vendor = 0, product = 0;
    std::ifstream(parent / "idVendor") >> std::hex >> vendor;
    std::ifstream(parent / "idProduct") >> std::hex >> product;
    if (vendor != 0x054c || product != SDL_GameControllerGetProduct(controller)) return nullptr;

    auto playback = std::make_shared<AlsaPlayback>();
    std::error_code error;
    for (fs::directory_iterator entries(sysClass / "sound", error), end; !error && entries != end; entries.increment(error)) {
        const auto name = entries->path().filename().string();
        unsigned card, pcmDevice;
        int consumed = 0;
        if (std::sscanf(name.c_str(), "pcmC%uD%up%n", &card, &pcmDevice, &consumed) != 2 ||
            size_t(consumed) != name.size() || usbDevice(entries->path()) != parent)
            continue;
        playback->candidates.push_back("hw:" + std::to_string(card) + "," + std::to_string(pcmDevice));
    }
    if (playback->candidates.empty()) {
        SDL_LogWarn(SDL_LOG_CATEGORY_INPUT, "Cannot find the DualSense's USB audio endpoint (ALSA)");
        return nullptr;
    }
    // The PCM device itself is opened by the worker on the first PCM packet.
    playback->controller = controller;
    playback->api = "ALSA";
    playback->worker = std::thread([p = playback.get()] { p->play(); SDL_TLSCleanup(); });
    return playback;
}
#endif

std::mutex registryMutex;
std::array<std::shared_ptr<Backend>, 16> registry;
std::array<uint32_t, 16> speakerGenerationFloor{};
std::array<std::weak_ptr<Backend>, 16> speakerGenerationOwner{};
#ifdef _WIN32
std::shared_ptr<Backend> openUsb(SDL_GameController* controller, const char* path) {
    auto playback = std::make_shared<WasapiPlayback>();
    if (!playback->dataEvent || !playback->audioEvent || !containerForInterface(path, playback->container)) return nullptr;
    playback->controller = controller;
    playback->api = "WASAPI";
    std::promise<bool> ready;
    auto opened = ready.get_future();
    playback->worker = std::thread([p = playback.get(), ready = std::move(ready)]() mutable { p->run(ready); });
    if (!opened.get()) return nullptr; // Destructor joins the finished worker.
    return playback;
}
#endif
}

bool DualSenseHaptics::attach(unsigned slot, SDL_GameController* controller) {
    if (slot >= registry.size()) return false;
#if defined(_WIN32) || defined(HAVE_DUALSENSE_ALSA)
    if (controller && SDL_GameControllerGetVendor(controller) == 0x054c &&
        (SDL_GameControllerGetProduct(controller) == 0x0ce6 ||
         SDL_GameControllerGetProduct(controller) == 0x0df2)) {
        const char* path = SDL_GameControllerPath(controller);
        const SDL_JoystickGUID guid = SDL_JoystickGetGUID(SDL_GameControllerGetJoystick(controller));
        if (path && (guid.data[0] | guid.data[1] << 8) == 0x0003) { // SDL_HARDWARE_BUS_USB
            {
                std::lock_guard<std::mutex> lock(registryMutex);
                if (registry[slot]) return false;
            }
#ifdef _WIN32
            auto usb = openUsb(controller, path);
            const char* api = "WASAPI";
#else
            auto usb = openAlsaUsb(controller, path);
            const char* api = "ALSA";
#endif
            if (!usb) {
                SDL_LogWarn(SDL_LOG_CATEGORY_INPUT, "DualSense USB speaker and waveform output unavailable for slot %u (%s)", slot, api);
                return false;
            }
            std::lock_guard<std::mutex> lock(registryMutex);
            if (registry[slot]) return false;
            registry[slot] = std::move(usb);
            SDL_LogInfo(SDL_LOG_CATEGORY_INPUT,
                        "DualSense USB speaker and waveform output ready for slot %u (%s; endpoint opens on first PCM)", slot, api);
            return true;
        }
    }
#endif
    auto playback = std::make_shared<Playback>();
    playback->output = openDualSenseBluetoothOutput(controller);
    if (!playback->output) return false;
    playback->converter = SDL_NewAudioStream(AUDIO_S16LSB, 2, 48000, AUDIO_S8, 2, SAXENSE_RATE);
    if (!playback->converter) return false;
#if defined(__linux__) || defined(_WIN32)
    auto speaker = std::make_unique<DualSenseBtAudio>();
    // The silent setup report is deferred to the first speaker PCM so pads
    // stay out of their audio session unless the host actually uses it.
    if (speaker->ready() && playback->output->supportsReport(DualSenseBtAudio::reportBytes))
        playback->speaker = std::move(speaker);
#endif
    playback->controller = controller;
    std::lock_guard<std::mutex> lock(registryMutex);
    if (registry[slot]) return false; // Single-controller merging is ambiguous.
    if (playback->speakerOutputReady())
        SDL_LogInfo(SDL_LOG_CATEGORY_INPUT, "DualSense Bluetooth speaker output ready for slot %u", slot);
    playback->worker = std::thread([p = playback.get()] { p->run(); });
    registry[slot] = std::move(playback);
    SDL_LogInfo(SDL_LOG_CATEGORY_INPUT, "DualSense Bluetooth waveform backend ready for slot %u (SAxense)", slot);
    return true;
}

void DualSenseHaptics::detach(unsigned slot) {
    std::shared_ptr<Backend> retired;
    {
        std::lock_guard<std::mutex> lock(registryMutex);
        if (slot < registry.size()) retired = std::move(registry[slot]);
    }
    // Join before the SDL controller is closed. receive() never retains owners.
}

bool DualSenseHaptics::playing(unsigned slot) {
    std::lock_guard<std::mutex> lock(registryMutex);
    if (slot >= registry.size() || !registry[slot]) return false;
    return registry[slot]->playing();
}

uint64_t DualSenseHaptics::speakerOwner(unsigned slot) {
  std::lock_guard<std::mutex> lock(registryMutex);
  if (slot >= registry.size() || !registry[slot]) return 0;
  return registry[slot]->speakerOwnerToken;
}

bool DualSenseHaptics::speakerReady(unsigned slot) {
  std::lock_guard<std::mutex> lock(registryMutex);
  if (slot >= registry.size() || !registry[slot])
    return false;
  const auto& playback = registry[slot];
  std::lock_guard<std::mutex> playbackLock(playback->mutex);
  return !playback->stopped && !playback->failed && playback->speakerOutputReady();
}

void DualSenseHaptics::resetSpeakerGenerationFloor() {
  std::array<std::shared_ptr<Backend>, 16> retained;
  {
    std::lock_guard<std::mutex> lock(registryMutex);
    retained = registry;
  }
  // Waiting for in-flight device I/O must not hold the global registry lock.
  // Each retained owner survives this wait through its shared_ptr snapshot.
  for (auto &backend : retained) {
    if (backend) backend->resetSpeakerOwner();
  }
  // Clear admission floors only after rotations. Packets arriving during the
  // reset cannot leave an old-generation floor behind for the new owner.
  std::lock_guard<std::mutex> lock(registryMutex);
  speakerGenerationFloor.fill(0);
  speakerGenerationOwner.fill({});
}

void DualSenseHaptics::receive(uint16_t slot, uint32_t sequence, const uint8_t* pcm, uint16_t frames) {
    if (!pcm || frames == 0 || frames > ML_HAPTICS_MAX_FRAMES) return;
    std::lock_guard<std::mutex> lock(registryMutex);
    if (slot >= registry.size() || !registry[slot]) return;
    registry[slot]->receive(sequence, pcm, frames);
}

void DualSenseHaptics::receiveSpeaker(uint16_t slot, uint64_t owner, uint32_t generation,
                                      uint32_t sequence,
                                      uint64_t samplePosition, uint16_t flags,
                                      const uint8_t *pcm, uint16_t frames) {
  if (!pcm || frames == 0 || frames > ML_SPEAKER_PCM_MAX_FRAMES)
    return;
  std::unique_lock<std::mutex> lock(registryMutex, std::try_to_lock);
  if (!lock.owns_lock()) return;
  if (slot >= registry.size() || !registry[slot])
    return;
  if (!owner || registry[slot]->speakerOwnerToken != owner) return;
  auto &floor = speakerGenerationFloor[slot];
  if (speakerGenerationOwner[slot].lock() != registry[slot]) floor = 0;
  if (floor != 0) {
    if (int32_t(generation - floor) < 0)
      return;
    if (generation == floor &&
        speakerGenerationOwner[slot].lock() != registry[slot])
      return;
  }
  floor = generation;
  speakerGenerationOwner[slot] = registry[slot];
  registry[slot]->receiveSpeaker(owner, generation, sequence, samplePosition, flags,
                                 pcm, frames);
}
#else
bool DualSenseHaptics::attach(unsigned, SDL_GameController*) { return false; }
void DualSenseHaptics::detach(unsigned) {}
bool DualSenseHaptics::playing(unsigned) { return false; }
void DualSenseHaptics::receive(uint16_t, uint32_t, const uint8_t*, uint16_t) {}
bool DualSenseHaptics::speakerReady(unsigned) { return false; }
void DualSenseHaptics::resetSpeakerGenerationFloor() {}
uint64_t DualSenseHaptics::speakerOwner(unsigned) { return 0; }
void DualSenseHaptics::receiveSpeaker(uint16_t, uint64_t, uint32_t, uint32_t, uint64_t,
                                      uint16_t, const uint8_t *, uint16_t) {}
#endif
