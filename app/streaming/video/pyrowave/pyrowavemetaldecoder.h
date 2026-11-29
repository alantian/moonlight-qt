#pragma once

// Native Metal PyroWave decoding with upstream's Metal port (codec/src/metal,
// see moonlight-pyrowave/codec/VENDOR.txt; it decodes the frozen v1 bitstream that the Vulkan
// library and Vibeshine use).
// No Vulkan or MoltenVK is involved.
//
// The interface is plain C++ with Metal objects passed as void*, so code that
// is not Objective-C++ (and code shared with other Apple clients) can drive it.
// Callers keep their own framing, loss and geometry handling: they push the
// records of one frame, check readiness, then decode() into an AVFrame.
//
// Output: three single-channel planes (Y, Cb, Cr) as MTLTextureType2D,
// MTLStorageModePrivate textures, R8Unorm for 8-bit streams and R16Unorm for
// 10-bit ones. Like the Vulkan path, R16 planes span the full 16-bit range, so
// frames are tagged AV_PIX_FMT_YUV4{20,44}P16 (8-bit: AV_PIX_FMT_YUV4{20,44}P).
// 4:2:0 chroma planes are half size in both dimensions.
//
// Ordering: decode work is committed on the caller's MTLCommandQueue. A
// renderer that samples the planes from command buffers on the same queue is
// ordered after the decode by Metal; any other consumer must waitForFrame()
// first. The planes of a frame are not reused until every AVFrame reference to
// it is freed, so consumers keep a reference until their GPU reads complete.

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>

extern "C" {
#include <libavutil/frame.h>
}

class PyroWaveMetalDecoder
{
public:
    // Whether this GPU can run the native decoder (Apple7 family or newer;
    // Intel and AMD GPUs are not supported). mtlDevice is an id<MTLDevice>.
    static bool isDeviceSupported(void* mtlDevice);

    // Whether Moonlight decodes on this GPU natively: it is supported and
    // PYROWAVE_MOLTENVK=1 does not ask for the MoltenVK decoder instead.
    static bool shouldUse(void* mtlDevice);
    static bool moltenVkRequested();

    struct Config {
        // id<MTLCommandQueue> that decode work is committed on
        void* commandQueue = nullptr;
        int width = 0;
        int height = 0;
        bool chroma444 = false;
        // R16Unorm planes (10-bit streams) instead of R8Unorm
        bool sixteenBit = false;
    };

    PyroWaveMetalDecoder();
    ~PyroWaveMetalDecoder();

    PyroWaveMetalDecoder(const PyroWaveMetalDecoder&) = delete;
    PyroWaveMetalDecoder& operator=(const PyroWaveMetalDecoder&) = delete;

    bool initialize(const Config& config, std::string& error);

    // Recreates the decoder and its output planes at a new size. Frames that
    // are still referenced keep their old planes.
    bool resize(int width, int height, std::string& error);

    // Drops the records pushed so far.
    void clear();
    // Adds the records of the frame being assembled. Fails on a corrupt record.
    bool pushPacket(const void* data, size_t size);
    // Whether the pushed records can be decoded: a complete frame, or with
    // allowPartial, any frame with at least one block (missing coefficients
    // decode as blur).
    bool isReady(bool allowPartial) const;

    // Encodes the decode of the pushed records into free output planes and
    // commits it. On success frame owns a reference to those planes.
    bool decode(AVFrame* frame, std::string& error);

    // Frames produced by any PyroWaveMetalDecoder. These are safe to call
    // from any thread, and after the decoder has been destroyed.
    static bool isMetalFrame(const AVFrame* frame);
    // Fills textures (id<MTLTexture>, not retained) with the frame's planes.
    static bool frameTextures(const AVFrame* frame, void* textures[3]);

    enum class WaitResult {
        Complete,
        Timeout,
        // The GPU reported an error for the decode, or this is no Metal frame
        Failed,
    };
    // Waits on the CPU until the GPU has written the frame's planes.
    static WaitResult waitForFrame(const AVFrame* frame, uint64_t timeoutNs);

private:
    struct Impl;
    std::unique_ptr<Impl> m_Impl;
};
