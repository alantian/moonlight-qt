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
#include <cstring>
#endif
#ifdef __APPLE__
#include <AudioToolbox/AudioToolbox.h>
#include <CoreAudio/CoreAudio.h>
#include <IOKit/IOKitLib.h>
#include <cctype>
#include <cstdlib>
#endif
#include "dualsensehaptics.h"
#include <ControllerHaptics.h>
#include <ControllerSpeakerPcm.h>

#if (defined(__linux__) || defined(_WIN32) || defined(__APPLE__) || defined(MOONLIGHT_HAPTICS_TEST)) && SDL_VERSION_ATLEAST(2, 24, 0)
#include "dualsensehid.h"
#if defined(__linux__) || defined(_WIN32) || defined(__APPLE__)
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
// Bluetooth: how long speaker reports continue after the last nonzero sample.
// Game audio has short silent stretches; switching between speaker and
// haptics-only reports on each of them is audible as chopping.
constexpr auto speakerHold = std::chrono::milliseconds(3000);
// Haptics jitter buffer, in SAxense reports (10.67 ms each). Hosts can deliver
// haptics in bursts; start once hapticsPrime are buffered, and above
// hapticsCap drop the oldest audio down to hapticsTrim.
constexpr int hapticsPrime = 6, hapticsCap = 16, hapticsTrim = 8;
constexpr int inputFramesPerReport = 48000 / SAXENSE_RATE * (SAXENSE_PCM_BYTES / 2);
// Keep a full Bluetooth burst before the worker has a chance to resample it.
constexpr int hostPacketFrames = 240; // 5 ms at 48 kHz.
constexpr size_t bluetoothQueueLimit = (hapticsCap * inputFramesPerReport + hostPacketFrames - 1) / hostPacketFrames;
constexpr size_t speakerQueueLimit = 16;
// Speaker gaps up to this many frames (20 ms) are concealed instead of flushed.
constexpr uint64_t speakerConcealFrames = 960;
constexpr auto period = std::chrono::nanoseconds(32000000000LL / SAXENSE_RATE);

Clock::time_point nextReportDeadline(Clock::time_point deadline, Clock::time_point now) {
    // Catch up a late wake, but skip missed ticks after a scheduler stall.
    return (now - deadline > 4 * period ? now : deadline) + period;
}

struct Chunk {
    uint32_t sequence;
    uint16_t frames;
    bool nonzero;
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

// Generation zero denotes a slot that has not yet received speaker PCM.
struct SpeakerCursor {
    uint32_t generation = 0;
    uint32_t sequence = 0;
    uint64_t nextSamplePosition = 0;
};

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
    SpeakerCursor speakerCursor;
    // The last speaker block, repeated (fading) to conceal short gaps.
    std::array<uint8_t, ML_SPEAKER_PCM_MAX_FRAMES * ML_SPEAKER_PCM_FRAME_BYTES> lastSpeakerPcm{};
    uint16_t lastSpeakerFrames = 0;
    Clock::time_point lastSpeakerReceived{};

    virtual ~Backend() = default;
    virtual void notify() = 0; // Called with mutex held.
    virtual void makeHapticsRoom() { if (queue.size() >= 8) queue.clear(); }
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
        speakerCursor = {};
        lastSpeakerFrames = 0;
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
        makeHapticsRoom();
        Chunk chunk {};
        chunk.sequence = sequence; chunk.frames = frames; chunk.nonzero = nonzero;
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

      const bool generationChanged = speakerCursor.generation != generation;
      if (generationChanged) {
        if (speakerCursor.generation && int32_t(generation - speakerCursor.generation) <= 0)
          return;
      } else {
        if (int32_t(sequence - speakerCursor.sequence) <= 0) return;
        if (samplePosition < speakerCursor.nextSamplePosition &&
            !(flags & ML_SPEAKER_PCM_FLAG_DISCONTINUITY))
          return;
      }

      const bool nonzero = std::any_of(pcm, pcm + frames * ML_SPEAKER_PCM_FRAME_BYTES,
                                       [](uint8_t value) { return value != 0; });
      // Keep advancing the ingress sequence even when idle silence is dropped.
      // Otherwise an open but silent device would continuously wake the HID
      // worker and overwrite ordinary controller rumble with silent reports.
      if (!nonzero && dropIdleSpeakerSilence() && !speakerMode && speakerQueue.empty()) {
        lastSpeakerFrames = 0;
        speakerCursor = {generation, sequence, samplePosition + frames};
        return;
      }

      // The Bluetooth format hold can outlast the sound by seconds. Never
      // give a stale block a fresh timestamp when concealing a short gap.
      const auto now = Clock::now();
      if (lastSpeakerFrames && now - lastSpeakerReceived <= staleChunk &&
          !generationChanged && !(flags & ML_SPEAKER_PCM_FLAG_DISCONTINUITY) &&
          samplePosition > speakerCursor.nextSamplePosition &&
          samplePosition - speakerCursor.nextSamplePosition <= speakerConcealFrames) {
        unsigned offset = 0;
        while (speakerCursor.nextSamplePosition < samplePosition && speakerQueue.size() < speakerQueueLimit) {
          SpeakerChunk fill{};
          fill.generation = generation;
          fill.sequence = sequence;
          fill.samplePosition = speakerCursor.nextSamplePosition;
          fill.frames = uint16_t(std::min<uint64_t>(samplePosition - speakerCursor.nextSamplePosition,
                                                   ML_SPEAKER_PCM_MAX_FRAMES));
          fill.received = now;
          for (unsigned f = 0; f < fill.frames; ++f, ++offset) {
            const unsigned repeat = offset / lastSpeakerFrames + 1;
            if (repeat > 15) continue; // Remaining samples round to silence.
            const unsigned src = (offset % lastSpeakerFrames) * ML_SPEAKER_PCM_FRAME_BYTES;
            for (unsigned c = 0; c < ML_SPEAKER_PCM_FRAME_BYTES; c += 2) {
              const auto sample = int16_t(MlSpeakerRead16(lastSpeakerPcm.data() + src + c));
              MlSpeakerWrite16(fill.pcm.data() + f * ML_SPEAKER_PCM_FRAME_BYTES + c,
                               uint16_t(sample / (1 << repeat)));
            }
          }
          speakerQueue.push_back(fill);
          speakerCursor.nextSamplePosition += fill.frames;
        }
      }
      SpeakerChunk chunk{};
      chunk.generation = generation;
      chunk.sequence = sequence;
      chunk.samplePosition = samplePosition;
      chunk.frames = frames;
      chunk.flags = flags;
      chunk.received = now;
      memcpy(chunk.pcm.data(), pcm, frames * ML_SPEAKER_PCM_FRAME_BYTES);
      memcpy(lastSpeakerPcm.data(), pcm, frames * ML_SPEAKER_PCM_FRAME_BYTES);
      lastSpeakerFrames = frames;
      lastSpeakerReceived = now;
      if (speakerQueue.size() >= speakerQueueLimit || generationChanged ||
          (flags & ML_SPEAKER_PCM_FLAG_DISCONTINUITY) ||
          samplePosition != speakerCursor.nextSamplePosition) {
        // Keep the new packet but remove queued pre-gap samples. The render
        // worker also clears its local FIFO when it observes this boundary.
        speakerQueue.clear();
        chunk.flags |= ML_SPEAKER_PCM_FLAG_DISCONTINUITY;
      }
      speakerCursor = {generation, sequence, samplePosition + frames};
      speakerQueue.push_back(chunk);
      notify();
    }
};

// Track the end of the last effect in source frames. SDL can stage input
// internally, and a burst can outlast the idle timeout even after conversion.
struct HapticsBuffer {
    SDL_AudioStream* stream;
    int pendingFrames = 0;
    int signalFrames = 0;
    bool primed = false;
    Clock::time_point lastPacket{};

    void clear() {
        SDL_AudioStreamClear(stream);
        pendingFrames = signalFrames = 0;
        primed = false;
        lastPacket = {};
    }

    bool put(const Chunk& chunk) {
        if (SDL_AudioStreamPut(stream, chunk.pcm.data(), chunk.frames * ML_HAPTICS_FRAME_BYTES) < 0)
            return false;
        pendingFrames += chunk.frames;
        if (chunk.nonzero) signalFrames = pendingFrames;
        lastPacket = chunk.received;
        return true;
    }

    bool take(uint8_t* samples, int bytes) {
        if (SDL_AudioStreamGet(stream, samples, bytes) != bytes) return false;
        const int frames = bytes / 2 * (48000 / SAXENSE_RATE);
        pendingFrames = std::max(0, pendingFrames - frames);
        signalFrames = std::max(0, signalFrames - frames);
        return true;
    }

    bool render(Clock::time_point now, uint8_t* samples) {
        int buffered = SDL_AudioStreamAvailable(stream);
        // Drain short effects, including a partial final report. Some SDL
        // resamplers also stage an entire prebuffer without exposing any bytes.
        const int neededReports = primed ? 1 : hapticsPrime;
        if (lastPacket != Clock::time_point{} &&
            (now - lastPacket >= 2 * period ||
             pendingFrames > hapticsCap * inputFramesPerReport ||
             (pendingFrames >= neededReports * inputFramesPerReport &&
              buffered < neededReports * SAXENSE_PCM_BYTES))) {
            if (SDL_AudioStreamFlush(stream) < 0) return false;
            lastPacket = {};
            buffered = SDL_AudioStreamAvailable(stream);
        }
        if (buffered < 0) return false;
        // During playback one report is due now. A 170 ms burst can arrive
        // alongside the previous burst's fractional tail and still leave at
        // most sixteen queued reports after this tick.
        const int capacity = hapticsCap + (primed ? 1 : 0);
        if (buffered > capacity * SAXENSE_PCM_BYTES) {
            uint8_t discard[hapticsCap * SAXENSE_PCM_BYTES];
            while (buffered > hapticsTrim * SAXENSE_PCM_BYTES) {
                const int bytes = std::min(int(sizeof(discard)), buffered - hapticsTrim * SAXENSE_PCM_BYTES);
                if (!take(discard, bytes)) return false;
                buffered -= bytes;
            }
        }
        const bool draining = lastPacket == Clock::time_point{};
        if (draining && !buffered) pendingFrames = signalFrames = 0;
        if (buffered < SAXENSE_PCM_BYTES) primed = false;
        else if (draining || buffered >= hapticsPrime * SAXENSE_PCM_BYTES) primed = true;
        if (!buffered || (!primed && !draining)) return true;
        return take(samples, std::min(buffered, SAXENSE_PCM_BYTES));
    }
};

#if defined(__linux__) || defined(_WIN32) || defined(__APPLE__)
struct BluetoothSpeakerBuffer {
    using Samples = std::array<int16_t, DualSenseBtAudio::inputFrames * 2>;
    std::deque<int16_t> fifo;
    Clock::time_point lastNonzero{};
    Clock::time_point primeStart{};
    bool primed = false;

    void put(const SpeakerChunk& chunk, Clock::time_point now) {
        const bool stale = now - chunk.received > staleChunk;
        if (stale || (chunk.flags & ML_SPEAKER_PCM_FLAG_DISCONTINUITY)) {
            // Discard obsolete samples without switching the HID report format.
            fifo.clear();
            primed = false;
            primeStart = {};
        }
        if (stale) return;
        bool nonzero = false;
        for (size_t i = 0; i < chunk.frames * 2u; ++i) {
            const auto sample = int16_t(MlSpeakerRead16(chunk.pcm.data() + i * 2));
            fifo.push_back(sample);
            nonzero |= sample != 0;
        }
        if (nonzero) lastNonzero = now;
        if (primeStart == Clock::time_point{}) primeStart = now;
        // Keep a full ingress burst and shed only the oldest excess.
        constexpr size_t maxSamples = speakerQueueLimit * hostPacketFrames * 2;
        if (fifo.size() > maxSamples)
            fifo.erase(fifo.begin(), fifo.end() - maxSamples);
    }

    // Return whether to send the speaker report, including silence while priming.
    bool render(Clock::time_point now, Samples& samples) {
        samples.fill(0);
        if (lastNonzero == Clock::time_point{} || now - lastNonzero > speakerHold) {
            fifo.clear();
            primed = false;
            primeStart = {};
            return false;
        }
        if (fifo.empty()) return true;
        if (!primed && fifo.size() < samples.size() * 2 &&
            now - primeStart < std::chrono::milliseconds(30)) return true;

        const size_t count = std::min(fifo.size(), samples.size());
        std::copy_n(fifo.begin(), count, samples.begin());
        fifo.erase(fifo.begin(), fifo.begin() + count);
        primed = !fifo.empty();
        if (!primed) primeStart = {};
        return true;
    }
};
#endif

struct Playback final : Backend {
    std::unique_ptr<DualSenseHidOutput> output;
    SDL_GameController* controller = nullptr;
    SDL_AudioStream* converter = nullptr;
    std::condition_variable wake;
    std::thread worker;
#if defined(__linux__) || defined(_WIN32) || defined(__APPLE__)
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
    void makeHapticsRoom() override {
        if (queue.size() >= bluetoothQueueLimit) queue.pop_front();
    }

    bool write(uint8_t sequence, const uint8_t* samples) {
        uint8_t report[SAXENSE_REPORT_BYTES];
        saxense_packet(report, sequence, samples);
#if defined(__linux__) || defined(_WIN32) || defined(__APPLE__)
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
#if defined(__linux__) || defined(_WIN32) || defined(__APPLE__)
        uint8_t audioSequence = 0;
#endif
        uint32_t expected = 0;
        bool haveSequence = false;
        bool active = false;
#if defined(__linux__) || defined(_WIN32) || defined(__APPLE__)
        BluetoothSpeakerBuffer speakerBuffer;
        uint64_t speakerOwner = speakerOwnerToken.load();
        unsigned speakerSetupFailures = 0;
        auto speakerSetupRetryAt = Clock::time_point{};
#endif
        auto deadline = Clock::now();
        HapticsBuffer haptics{converter};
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
#if defined(__linux__) || defined(_WIN32) || defined(__APPLE__)
            if (speakerOwner != speakerOwnerToken.load()) {
                speakerOwner = speakerOwnerToken.load();
                speakerBuffer = {};
            }
            while (!speakerQueue.empty()) {
                speakerBuffer.put(speakerQueue.front(), now);
                speakerQueue.pop_front();
            }
            if (speaker && !speakerConfigured && !speakerRejected &&
                speakerBuffer.lastNonzero != Clock::time_point{} &&
                now - speakerBuffer.lastNonzero <= std::chrono::milliseconds(80) &&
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
                    speakerBuffer = {};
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
                const auto& chunk = queue.front();
                const bool stale = now - chunk.received > staleChunk;
                // Ingress already rejects late and duplicate packets.
                if (stale || (haveSequence && chunk.sequence != expected))
                    haptics.clear();
                haveSequence = !stale;
                expected = chunk.sequence + 1;
                if (!stale && !haptics.put(chunk)) {
                    failed = true;
                    break;
                }
                queue.pop_front();
            }
            if (failed) break;
            if (now < deadline) {
                wake.wait_until(lock, deadline, [&] { return stopped; });
                continue;
            }
            uint8_t samples[SAXENSE_PCM_BYTES] {};
            // Allow a buffered burst to drain, but never replay it after a
            // stall longer than the entire buffer plus the idle grace period.
            const auto quiet = now - lastNonzero;
            const bool hapticsIdle = !waveformMode || (quiet > idleTimeout &&
                (!haptics.signalFrames || quiet > idleTimeout + hapticsCap * period));
            const bool includeHaptics = waveformMode;
            if (waveformMode && hapticsIdle) {
                haptics.clear();
                waveformMode = false;
                haveSequence = false;
            } else if (waveformMode && !haptics.render(now, samples)) {
                failed = true;
                break;
            }
#if defined(__linux__) || defined(_WIN32) || defined(__APPLE__)
            BluetoothSpeakerBuffer::Samples speakerSamples;
            const bool speakerPending = speakerConfigured && speakerBuffer.render(now, speakerSamples);
            speakerMode = speakerPending;
            if (!speakerMode) lastSpeakerFrames = 0;
            active = !hapticsIdle || speakerPending;
            const auto outputOwner = speakerOwner;
#else
            active = !hapticsIdle;
#endif
            lock.unlock();
            bool success = true;
#if defined(__linux__) || defined(_WIN32) || defined(__APPLE__)
            // While pending, send speaker reports even before priming
            // (silence), so the report format doesn't flip.
            if (speakerPending) {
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
            deadline = nextReportDeadline(deadline, now);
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

#if defined(_WIN32) || defined(HAVE_DUALSENSE_ALSA) || defined(__APPLE__)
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
              lastSpeakerFrames = 0;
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

#ifdef __APPLE__
// USB: macOS's class-compliant USB audio driver exposes the pad's audio
// function as a four-channel CoreAudio output device ("DualSense Wireless
// Controller"); channels 3/4 drive the actuators, as with WASAPI and ALSA.
// The device is located through the USB device that owns SDL's HID service,
// so a second pad (or another USB audio device) is never driven by mistake.
std::string cfString(CFStringRef value) {
    if (!value) return {};
    char buffer[512];
    return CFStringGetCString(value, buffer, sizeof(buffer), kCFStringEncodingUTF8) ? buffer : std::string();
}

bool registryNumber(io_registry_entry_t entry, CFStringRef key, long long& out) {
    CFTypeRef value = IORegistryEntryCreateCFProperty(entry, key, kCFAllocatorDefault, 0);
    const bool ok = value && CFGetTypeID(value) == CFNumberGetTypeID() &&
                    CFNumberGetValue(static_cast<CFNumberRef>(value), kCFNumberLongLongType, &out);
    if (value) CFRelease(value);
    return ok;
}

std::string registryString(io_registry_entry_t entry, CFStringRef key) {
    CFTypeRef value = IORegistryEntryCreateCFProperty(entry, key, kCFAllocatorDefault, 0);
    std::string result;
    if (value && CFGetTypeID(value) == CFStringGetTypeID()) result = cfString(static_cast<CFStringRef>(value));
    if (value) CFRelease(value);
    return result;
}

// The pad's USB device. Current macOS USB audio publishes no IOAudioEngine
// below it, so the CoreAudio device is matched through its UID instead.
struct UsbAudioIdentity {
    long long location = -1;
    std::string serial;
};

bool usbAudioIdentity(io_service_t hid, unsigned product, UsbAudioIdentity& identity) {
    io_registry_entry_t entry = hid;
    IOObjectRetain(entry);
    long long vendorId = 0, productId = 0;
    while (entry) {
        if (registryNumber(entry, CFSTR("idVendor"), vendorId) &&
            registryNumber(entry, CFSTR("idProduct"), productId)) break;
        io_registry_entry_t parent = 0;
        const kern_return_t result = IORegistryEntryGetParentEntry(entry, kIOServicePlane, &parent);
        IOObjectRelease(entry);
        entry = result == KERN_SUCCESS ? parent : 0;
    }
    if (!entry) return false;
    // A Bluetooth receiver can itself be on USB. Require the controller's own
    // Sony USB identity on this exact parent before matching any audio device.
    bool ok = vendorId == 0x054c && productId == (long long)product;
    if (ok) {
        registryNumber(entry, CFSTR("locationID"), identity.location);
        identity.serial = registryString(entry, CFSTR("USB Serial Number"));
        if (identity.serial.empty()) identity.serial = registryString(entry, CFSTR("kUSBSerialNumberString"));
    }
    IOObjectRelease(entry);
    return ok;
}

AudioObjectPropertyAddress audioAddress(AudioObjectPropertySelector selector,
                                        AudioObjectPropertyScope scope = kAudioObjectPropertyScopeGlobal) {
    return {selector, scope, 0 /* main element */};
}

std::string audioString(AudioObjectID object, AudioObjectPropertySelector selector) {
    const auto address = audioAddress(selector);
    CFStringRef value = nullptr;
    UInt32 size = sizeof(value);
    if (AudioObjectGetPropertyData(object, &address, 0, nullptr, &size, &value) != noErr || !value) return {};
    auto result = cfString(value);
    CFRelease(value);
    return result;
}

bool audioUInt32(AudioObjectID object, AudioObjectPropertySelector selector, UInt32& out) {
    const auto address = audioAddress(selector);
    UInt32 size = sizeof(out);
    return AudioObjectGetPropertyData(object, &address, 0, nullptr, &size, &out) == noErr;
}

UInt32 outputChannels(AudioObjectID device) {
    const auto address = audioAddress(kAudioDevicePropertyStreamConfiguration, kAudioObjectPropertyScopeOutput);
    UInt32 size = 0;
    if (AudioObjectGetPropertyDataSize(device, &address, 0, nullptr, &size) != noErr || size < sizeof(AudioBufferList))
        return 0;
    std::vector<uint8_t> storage(size);
    auto* buffers = reinterpret_cast<AudioBufferList*>(storage.data());
    if (AudioObjectGetPropertyData(device, &address, 0, nullptr, &size, buffers) != noErr) return 0;
    UInt32 channels = 0;
    for (UInt32 i = 0; i < buffers->mNumberBuffers; ++i) channels += buffers->mBuffers[i].mNumberChannels;
    return channels;
}

std::vector<AudioObjectID> audioDevices() {
    const auto address = audioAddress(kAudioHardwarePropertyDevices);
    UInt32 size = 0;
    if (AudioObjectGetPropertyDataSize(kAudioObjectSystemObject, &address, 0, nullptr, &size) != noErr) return {};
    std::vector<AudioObjectID> devices(size / sizeof(AudioObjectID));
    if (devices.empty() ||
        AudioObjectGetPropertyData(kAudioObjectSystemObject, &address, 0, nullptr, &size, devices.data()) != noErr)
        return {};
    devices.resize(size / sizeof(AudioObjectID));
    return devices;
}

// A USB audio output with exactly the pad's four channels.
bool quadUsbOutput(AudioObjectID device) {
    UInt32 transport = 0;
    return audioUInt32(device, kAudioDevicePropertyTransportType, transport) &&
           transport == kAudioDeviceTransportTypeUSB && outputChannels(device) == 4;
}

AudioObjectID audioDeviceForUid(const std::string& uid) {
    for (const auto device : audioDevices())
        if (audioString(device, kAudioDevicePropertyDeviceUID) == uid && quadUsbOutput(device)) return device;
    return kAudioObjectUnknown;
}

bool containsDualSense(std::string name) {
    std::transform(name.begin(), name.end(), name.begin(), [](unsigned char c) { return char(std::tolower(c)); });
    return name.find("dualsense") != std::string::npos;
}

// Apple's USB audio UIDs embed the device's location ID (or serial number):
// "AppleUSBAudioEngine:<vendor>:<product>:<location or serial>:<interfaces>".
bool uidNamesUsbDevice(const std::string& uid, const UsbAudioIdentity& identity) {
    size_t start = 0;
    while (start <= uid.size()) {
        const size_t end = std::min(uid.find(':', start), uid.size());
        const std::string token = uid.substr(start, end - start);
        if (!token.empty()) {
            if (!identity.serial.empty() && token == identity.serial) return true;
            char* parsed = nullptr;
            const unsigned long long value = std::strtoull(token.c_str(), &parsed, 16);
            if (identity.location > 0 && parsed && *parsed == '\0' && value == (unsigned long long)identity.location)
                return true;
        }
        start = end + 1;
    }
    return false;
}

unsigned wiredDualSenseCount() {
    unsigned count = 0;
    for (int i = 0; i < SDL_NumJoysticks(); ++i) {
        const SDL_JoystickGUID guid = SDL_JoystickGetDeviceGUID(i);
        const auto product = SDL_JoystickGetDeviceProduct(i);
        if (SDL_JoystickGetDeviceVendor(i) == 0x054c && (product == 0x0ce6 || product == 0x0df2) &&
            (guid.data[0] | guid.data[1] << 8) == 0x0003) ++count;
    }
    return count;
}

// Picks the CoreAudio device for this pad: the serial/location in Apple's UID,
// else - with a single wired DualSense attached - the only four-channel USB
// "DualSense" output.
bool findDualSenseAudioDevice(const UsbAudioIdentity& identity, std::string& uid, const char*& matchedBy) {
    std::string byLocation;
    std::vector<std::string> byName;
    for (const auto device : audioDevices()) {
        if (!quadUsbOutput(device)) continue;
        const auto candidate = audioString(device, kAudioDevicePropertyDeviceUID);
        if (candidate.empty()) continue;
        if (byLocation.empty() && uidNamesUsbDevice(candidate, identity)) byLocation = candidate;
        else if (containsDualSense(audioString(device, kAudioObjectPropertyName)) ||
                 containsDualSense(candidate))
            byName.push_back(candidate);
    }
    if (!byLocation.empty()) {
        uid = byLocation;
        matchedBy = "USB location";
        return true;
    }
    if (byName.size() == 1 && wiredDualSenseCount() == 1) {
        uid = byName.front();
        matchedBy = "device name (single wired DualSense)";
        return true;
    }
    return false;
}

struct CoreAudioPlayback final : UsbPlayback {
    static constexpr size_t ringFrames = 960; // 20 ms, as the WASAPI/ALSA buffers.
    std::string uid;
    AudioObjectID device = kAudioObjectUnknown;
    AudioComponentInstance unit = nullptr;
    // Single-producer (worker) / single-consumer (HAL IO thread) ring.
    std::vector<float> ring = std::vector<float>(ringFrames * 4);
    std::atomic<size_t> readFrames{0};
    std::atomic<size_t> writtenFrames{0};
    std::mutex eventMutex;
    std::condition_variable event;
    bool signaled = false;

    ~CoreAudioPlayback() override {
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

    // HAL IO thread: never blocks; renders silence on underrun.
    static OSStatus render(void* context, AudioUnitRenderActionFlags* flags, const AudioTimeStamp*,
                           UInt32, UInt32 frames, AudioBufferList* data) {
        auto* self = static_cast<CoreAudioPlayback*>(context);
        if (!data || data->mNumberBuffers < 1 || !data->mBuffers[0].mData) return noErr;
        auto* output = static_cast<float*>(data->mBuffers[0].mData);
        frames = std::min<UInt32>(frames, data->mBuffers[0].mDataByteSize / (4 * sizeof(float)));
        const size_t read = self->readFrames.load(std::memory_order_relaxed);
        const size_t written = self->writtenFrames.load(std::memory_order_acquire);
        const size_t count = std::min<size_t>(frames, written - read);
        for (size_t i = 0; i < count; ++i)
            memcpy(output + i * 4, self->ring.data() + ((read + i) % ringFrames) * 4, 4 * sizeof(float));
        std::fill(output + count * 4, output + size_t(frames) * 4, 0.0f);
        if (count == 0 && flags) *flags |= kAudioUnitRenderAction_OutputIsSilence;
        self->readFrames.store(read + count, std::memory_order_release);
        return noErr;
    }

    long availableFrames() override {
        UInt32 alive = 0;
        if (!audioUInt32(device, kAudioDevicePropertyDeviceIsAlive, alive) || !alive) return -1;
        const size_t queued = writtenFrames.load(std::memory_order_relaxed) -
                              readFrames.load(std::memory_order_acquire);
        return long(ringFrames - std::min(queued, ringFrames));
    }

    long renderFrames(const float* samples, size_t frames) override {
        const size_t written = writtenFrames.load(std::memory_order_relaxed);
        const size_t queued = written - readFrames.load(std::memory_order_acquire);
        const size_t count = std::min(frames, ringFrames - std::min(queued, ringFrames));
        for (size_t i = 0; i < count; ++i)
            memcpy(ring.data() + ((written + i) % ringFrames) * 4, samples + i * 4, 4 * sizeof(float));
        writtenFrames.store(written + count, std::memory_order_release);
        return long(count);
    }

    size_t openDevice() override {
        // Re-resolve by UID: device IDs do not survive a replug.
        return openUnit(audioDeviceForUid(uid));
    }

    size_t openUnit(AudioObjectID target) {
        device = target;
        if (device == kAudioObjectUnknown) return 0;
        AudioComponentDescription description{};
        description.componentType = kAudioUnitType_Output;
        description.componentSubType = kAudioUnitSubType_HALOutput;
        description.componentManufacturer = kAudioUnitManufacturer_Apple;
        AudioComponent component = AudioComponentFindNext(nullptr, &description);
        if (!component || AudioComponentInstanceNew(component, &unit) != noErr) {
            unit = nullptr;
            closeDevice();
            return 0;
        }
        const UInt32 enable = 1;
        AudioStreamBasicDescription format{};
        format.mSampleRate = 48000;
        format.mFormatID = kAudioFormatLinearPCM;
        format.mFormatFlags = kAudioFormatFlagIsFloat | kAudioFormatFlagIsPacked;
        format.mChannelsPerFrame = 4;
        format.mBitsPerChannel = 32;
        format.mFramesPerPacket = 1;
        format.mBytesPerFrame = 4 * sizeof(float);
        format.mBytesPerPacket = format.mBytesPerFrame;
        AURenderCallbackStruct callback{&CoreAudioPlayback::render, this};
        // Client channel n maps to device channel n: 1/2 speaker, 3/4 actuators.
        const SInt32 channelMap[4] = {0, 1, 2, 3};
        readFrames = 0;
        writtenFrames = 0;
        if (AudioUnitSetProperty(unit, kAudioOutputUnitProperty_EnableIO, kAudioUnitScope_Output, 0,
                                 &enable, sizeof(enable)) != noErr ||
            AudioUnitSetProperty(unit, kAudioOutputUnitProperty_CurrentDevice, kAudioUnitScope_Global, 0,
                                 &device, sizeof(device)) != noErr ||
            AudioUnitSetProperty(unit, kAudioUnitProperty_StreamFormat, kAudioUnitScope_Input, 0,
                                 &format, sizeof(format)) != noErr ||
            AudioUnitSetProperty(unit, kAudioUnitProperty_SetRenderCallback, kAudioUnitScope_Input, 0,
                                 &callback, sizeof(callback)) != noErr) {
            closeDevice();
            return 0;
        }
        // Identity is the HAL's default for a four-channel client on a
        // four-channel device; set it explicitly where the unit accepts it.
        AudioUnitSetProperty(unit, kAudioOutputUnitProperty_ChannelMap, kAudioUnitScope_Output, 0,
                             channelMap, sizeof(channelMap));
        // 5 ms IO periods keep playout latency close to the other backends.
        // Best effort: the HAL may clamp or refuse it.
        const UInt32 periodFrames = 240;
        AudioUnitSetProperty(unit, kAudioDevicePropertyBufferFrameSize, kAudioUnitScope_Global, 0,
                             &periodFrames, sizeof(periodFrames));
        if (AudioUnitInitialize(unit) != noErr) {
            closeDevice();
            return 0;
        }
        if (AudioOutputUnitStart(unit) != noErr) {
            closeDevice();
            return 0;
        }
        return ringFrames;
    }

    void closeDevice() override {
        if (unit) {
            // Stop is synchronous: no render callback runs after it returns.
            AudioOutputUnitStop(unit);
            AudioUnitUninitialize(unit);
            AudioComponentInstanceDispose(unit);
            unit = nullptr;
        }
        device = kAudioObjectUnknown;
    }
};

std::shared_ptr<Backend> openCoreAudioUsb(SDL_GameController* controller) {
    const io_service_t hid = copyDualSenseHidService(controller);
    if (!hid) {
        SDL_LogWarn(SDL_LOG_CATEGORY_INPUT, "Cannot locate the DualSense's HID service (CoreAudio)");
        return nullptr;
    }
    UsbAudioIdentity identity;
    const bool usb = usbAudioIdentity(hid, SDL_GameControllerGetProduct(controller), identity);
    IOObjectRelease(hid);
    if (!usb) return nullptr;
    std::string uid;
    const char* matchedBy = "";
    if (!findDualSenseAudioDevice(identity, uid, matchedBy)) {
        SDL_LogWarn(SDL_LOG_CATEGORY_INPUT, "Cannot find the DualSense's four-channel USB audio device (CoreAudio)");
        return nullptr;
    }
    SDL_LogInfo(SDL_LOG_CATEGORY_INPUT, "DualSense USB audio device %s matched by %s", uid.c_str(), matchedBy);
    auto playback = std::make_shared<CoreAudioPlayback>();
    playback->uid = uid;
    // The output unit itself is created by the worker on the first PCM packet.
    playback->controller = controller;
    playback->api = "CoreAudio";
    playback->worker = std::thread([p = playback.get()] { p->play(); SDL_TLSCleanup(); });
    return playback;
}
#endif

std::mutex registryMutex;
std::array<std::shared_ptr<Backend>, 16> registry;
// A host can ignore the second arrival on a USB/Bluetooth switch. Keep its
// binding and packet cursor for this stream, never the old renderer or PCM.
struct SpeakerSlot {
    uint64_t owner = 0;
    SpeakerCursor cursor;
};
std::array<SpeakerSlot, 16> speakerSlots{};

void adoptSlotOwner(unsigned slot, Backend& backend) { // registryMutex held
    auto& binding = speakerSlots[slot];
    if (binding.owner) {
        backend.speakerOwnerToken = binding.owner;
        backend.speakerCursor = binding.cursor;
    } else {
        binding.owner = backend.speakerOwnerToken;
    }
}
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

#ifdef HAVE_DUALSENSE_ALSA
// SDL can report a Bluetooth DualSense as USB in its GUID. The kernel knows:
// /sys/class/hidraw/hidrawN/device/uevent has HID_ID=0005:... for Bluetooth.
static bool bluetoothHidId(std::istream& uevent) {
    std::string line;
    while (std::getline(uevent, line))
        if (line.rfind("HID_ID=", 0) == 0) return line.rfind("HID_ID=0005:", 0) == 0;
    return false;
}

static bool hidrawIsBluetooth(const char* path) {
    if (!path) return false;
    const fs::path device(path);
    const auto node = device.filename().string();
    if (device.parent_path() != "/dev" || node.rfind("hidraw", 0) != 0 ||
        node.size() == 6 || node.find_first_not_of("0123456789", 6) != std::string::npos) return false;
    std::ifstream uevent(fs::path("/sys/class/hidraw") / node / "device/uevent");
    return bluetoothHidId(uevent);
}
#endif

bool DualSenseHaptics::attach(unsigned slot, SDL_GameController* controller) {
    if (slot >= registry.size()) return false;
#if defined(_WIN32) || defined(HAVE_DUALSENSE_ALSA) || defined(__APPLE__)
    if (controller && SDL_GameControllerGetVendor(controller) == 0x054c &&
        (SDL_GameControllerGetProduct(controller) == 0x0ce6 ||
         SDL_GameControllerGetProduct(controller) == 0x0df2)) {
        const char* path = SDL_GameControllerPath(controller);
        const SDL_JoystickGUID guid = SDL_JoystickGetGUID(SDL_GameControllerGetJoystick(controller));
        bool usbBus = path && (guid.data[0] | guid.data[1] << 8) == 0x0003; // SDL_HARDWARE_BUS_USB
#ifdef HAVE_DUALSENSE_ALSA
        if (usbBus && hidrawIsBluetooth(path)) {
            SDL_LogInfo(SDL_LOG_CATEGORY_INPUT, "DualSense slot %u: SDL reports USB, the kernel reports Bluetooth (%s)", slot, path);
            usbBus = false;
        }
#endif
        if (usbBus) {
            {
                std::lock_guard<std::mutex> lock(registryMutex);
                if (registry[slot]) return false;
            }
#ifdef _WIN32
            auto usb = openUsb(controller, path);
            const char* api = "WASAPI";
#elif defined(__APPLE__)
            auto usb = openCoreAudioUsb(controller);
            const char* api = "CoreAudio";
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
            adoptSlotOwner(slot, *usb);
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
#if defined(__linux__) || defined(_WIN32) || defined(__APPLE__)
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
    adoptSlotOwner(slot, *playback);
    playback->worker = std::thread([p = playback.get()] { p->run(); });
    registry[slot] = std::move(playback);
    SDL_LogInfo(SDL_LOG_CATEGORY_INPUT, "DualSense Bluetooth waveform backend ready for slot %u (SAxense)", slot);
    return true;
}

void DualSenseHaptics::detach(unsigned slot) {
    std::shared_ptr<Backend> retired;
    {
        std::lock_guard<std::mutex> lock(registryMutex);
        if (slot >= registry.size() || !registry[slot]) return;
        retired = std::move(registry[slot]);
        std::lock_guard<std::mutex> guard(retired->mutex);
        if (speakerSlots[slot].owner == retired->speakerOwnerToken)
            speakerSlots[slot].cursor = retired->speakerCursor;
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
    // A replacement attached while reset waits on I/O must get a fresh owner.
    speakerSlots.fill({});
  }
  // Waiting for in-flight device I/O must not hold the global registry lock.
  // Each retained owner survives this wait through its shared_ptr snapshot.
  for (auto &backend : retained) {
    if (backend) backend->resetSpeakerOwner();
  }
  std::lock_guard<std::mutex> lock(registryMutex);
  for (size_t i = 0; i < registry.size(); ++i) {
    if (registry[i] && registry[i] == retained[i])
      speakerSlots[i].owner = registry[i]->speakerOwnerToken;
  }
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
