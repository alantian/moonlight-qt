#pragma once

#include "pyrowaveframing.h"
#include "pyrowavesurfaces.h"

#include <memory>
#include <string>
#include <vector>

extern "C" {
#include <libavutil/frame.h>
}

// Decodes PyroWave frames on Vulkan, or natively on Metal on macOS. Windows
// shares GPU surfaces with the renderer. Linux (and macOS GPUs the native Metal
// decoder does not support) decode on the VkDevice supplied by the renderer's
// IPyroWaveVulkanPool into planes it lends; macOS exports those MoltenVK images
// to the Metal presenter. Apple-family Mac GPUs decode with upstream's Metal
// port on the presenter's command queue (PyroWaveMetalDecoder) instead.
// Diagnostics can instead read planes to the CPU.
// Not thread safe: decode() must be called from one thread. Frames it produces
// may be freed from any thread. With Config::gpuBoost, a thread of its own
// submits keep-warm jobs to the codec device between decode() calls.
class PyroWaveDecoder
{
public:
    struct Config {
        int width = 0;
        int height = 0;
        bool chroma444 = false;
        bool tenBit = false;
        // Negotiated with a host that supports independent LZ4 detail groups.
        bool compression = false;
        // "PyroWave GPU boost": keep the GPU from powering down between frames
        // (pyrowavekeepwarm.h). Vulkan only; ignored on Apple platforms.
        bool gpuBoost = false;
#ifndef _WIN32
        // Optional; without it frames are read back into system memory
        IPyroWaveVulkanPool* vulkanPool = nullptr;
        // Production Metal playback requires GPU sharing. Readback remains
        // available to standalone diagnostics which do not own a presenter.
        bool requireSharedOutput = false;
#endif
#ifdef __APPLE__
        // id<MTLCommandQueue> to decode natively on with Metal; takes
        // precedence over vulkanPool. Frames are PyroWaveMetalDecoder frames.
        void* metalCommandQueue = nullptr;
#endif
    };

    PyroWaveDecoder();
    ~PyroWaveDecoder();

    PyroWaveDecoder(const PyroWaveDecoder&) = delete;
    PyroWaveDecoder& operator=(const PyroWaveDecoder&) = delete;

    bool initialize(const Config& config, IPyroWaveSurfacePool* pool);

    // Shared surfaces return after submission; CPU readback returns complete.
    bool hasAsynchronousOutput() const;

    // CPU wall times, not GPU execution times. Submission can wait for older work.
    struct DecodeDiagnostics {
        uint64_t phaseUs[5] = {}; // parse, push/validate, acquire, submit, release
        uint64_t contextWaitUs = 0; // portion of submit inside Granite::next_frame_context
        uint64_t payloadBytes = 0;
        uint32_t receivedBlocks = 0;
        uint32_t announcedBlocks = 0;
        uint32_t paddingBytes = 0;
        bool partial = false;
    };

    // Parses and decodes one frame. With shared surfaces the GPU work is only
    // submitted and the renderer orders its reads after it; the readback path
    // waits and returns a planar AVFrame in system memory. Returns false if
    // the frame was dropped.
    // packets maps the frame's RTP packets and which of them were lost (empty
    // for a frame that arrived whole); what survived is decoded when the
    // coarsest wavelet level did, which the host announces as the first
    // criticalPackets packets (0 if it did not). Compressed detail groups
    // are independent; unrepaired detail loss remains a partial frame.
    bool decode(const uint8_t* data, size_t size,
                const std::vector<PyroWaveFraming::Segment>& packets, size_t criticalPackets,
                AVFrame* frame, DecodeDiagnostics* diagnostics = nullptr);

    // Why the last call failed, for logging.
    const std::string& lastError() const { return m_LastError; }

    // Whether the last decoded frame was missing records
    bool lastFramePartial() const { return m_LastFramePartial; }

    // Framing seen in the most recent successfully parsed frame.
    PyroWaveFraming::Framing lastFraming() const { return m_LastFraming; }

    // A host may stream a smaller size than negotiated without telling the
    // client (Sunshine's max_stream_resolution caps the encode size after the
    // launch request). H.264/HEVC/AV1 decoders read the size from the
    // bitstream; PyroWave's decoder and output surfaces are sized up front.
    // When the sequence headers of consecutive frames agree on another size
    // that fits within the negotiated one with the same chroma mode, decode()
    // recreates the decoder and its surfaces at that size and the renderer
    // scales the smaller frames to the window. A size it cannot follow is
    // reported as Unsupported instead of dropping every frame silently.
    enum class GeometryEvent {
        NoChange,
        // The decoder now decodes width() x height(); request an IDR frame
        Resized,
        // The host's size cannot be decoded; lastError() says why
        Unsupported,
    };

    // The event raised by the last decode() calls, cleared by reading it.
    GeometryEvent takeGeometryEvent();

    // Size being decoded, and the size negotiated at initialize()
    int width() const;
    int height() const;
    int negotiatedWidth() const;
    int negotiatedHeight() const;

private:
    // decode() without the GPU boost bookkeeping
    bool decodeFrame(const uint8_t* data, size_t size,
                     const std::vector<PyroWaveFraming::Segment>& packets, size_t criticalPackets,
                     AVFrame* frame, DecodeDiagnostics* diagnostics);

    // Follows a sequence header size change seen by the last parse. Returns
    // true if the decoder now matches it and the frame should be parsed again.
    bool followGeometryChange();

    struct Impl;
    std::unique_ptr<Impl> m_Impl;
    std::string m_LastError;
    PyroWaveFraming::Framing m_LastFraming = PyroWaveFraming::Framing::Records;
    bool m_LastFramePartial = false;

    GeometryEvent m_GeometryEvent = GeometryEvent::NoChange;
    bool m_GeometryUnsupported = false;
    PyroWaveFraming::StreamGeometry m_PendingGeometry {};
    unsigned m_PendingGeometryFrames = 0;
    uint64_t m_ResizeBusySinceMs = 0;
};
