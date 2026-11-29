// Manual reference counting, like the rest of Moonlight's Objective-C++.
#import <Metal/Metal.h>

#include "pyrowavemetaldecoder.h"

// Must precede <pyrowave_metal.h>: the Metal port's symbols are renamed so
// they link next to the Vulkan library (see moonlight-pyrowave/codec/metal/pyrowave_metal_symbols.h).
#include "pyrowave_metal_symbols.h"
#include <metal/pyrowave_metal.h>

#include <SDL.h>

#include <array>
#include <chrono>
#include <condition_variable>
#include <cstdlib>
#include <cstring>
#include <mutex>

namespace {

// The decoder's output, frames queued for pacing, the frame on screen and
// frames still read by in-flight presents. Planes are allocated on demand.
constexpr size_t kMaxSurfaces = 8;
constexpr uint64_t kFrameMagic = 0x314c544d57525950; // "PYRWMTL1"

void logMessage(void*, const char* message)
{
    std::string text = message ? message : "";
    while (!text.empty() && (text.back() == '\n' || text.back() == '\r')) {
        text.pop_back();
    }
    SDL_LogInfo(SDL_LOG_CATEGORY_APPLICATION, "PyroWave Metal: %s", text.c_str());
}

// Creating the device compiles the decode pipelines from MSL. Keep one per
// GPU and precision for the life of the process so reconnects, new sessions
// and calibration runs do not pay for it again.
struct SharedDevice {
    pyrowave_device handle = nullptr;
    uint64_t registryId = 0;
    std::string precision;
    ~SharedDevice()
    {
        if (handle != nullptr) {
            pyrowave_device_destroy(handle);
        }
    }
};

std::shared_ptr<SharedDevice> sharedDevice(id<MTLDevice> mtlDevice, std::string& error)
{
    static std::mutex lock;
    static std::shared_ptr<SharedDevice> cached;

    // PYROWAVE_PRECISION (0, 1 or 2) is read by the library when the device is
    // created. 1, the default, matches the Vulkan build's PYROWAVE_PRECISION=1.
    const char* precision = getenv("PYROWAVE_PRECISION");
    const std::string requested = precision ? precision : "";

    std::lock_guard<std::mutex> guard(lock);
    if (cached && cached->registryId == mtlDevice.registryID && cached->precision == requested) {
        return cached;
    }

    auto device = std::make_shared<SharedDevice>();
    pyrowave_device_create_info info = {};
    info.mtl_device = (void*)mtlDevice;
    info.message_callback = logMessage;
    const pyrowave_result result = pyrowave_device_create(&info, &device->handle);
    if (result != PYROWAVE_SUCCESS) {
        device->handle = nullptr;
        error = std::string("cannot create the Metal decode device: ") + pyrowave_result_to_string(result);
        return nullptr;
    }
    device->registryId = mtlDevice.registryID;
    device->precision = requested;
    cached = device;
    return device;
}

// Signalled by the decode command buffer's completion handler.
struct Completion {
    std::mutex lock;
    std::condition_variable wake;
    bool finished = false;
    bool successful = false;
};

// Output planes of one stream size. Frames keep the pool alive, so it may
// outlive the decoder that created it (a resize or the end of the stream).
struct SurfacePool {
    struct Surface {
        std::array<id<MTLTexture>, 3> planes {};
        bool busy = false;
    };

    std::mutex lock;
    std::array<Surface, kMaxSurfaces> surfaces;
    id<MTLDevice> device = nil;
    int width = 0;
    int height = 0;
    bool chroma444 = false;
    bool sixteenBit = false;

    SurfacePool(id<MTLDevice> mtlDevice, int w, int h, bool c444, bool b16)
        : device([mtlDevice retain]), width(w), height(h), chroma444(c444), sixteenBit(b16)
    {
    }

    ~SurfacePool()
    {
        for (auto& surface : surfaces) {
            for (auto plane : surface.planes) {
                [plane release];
            }
        }
        [device release];
    }

    // Returns a free surface, allocating its planes on first use, or -1.
    int acquire()
    { @autoreleasepool {
        std::lock_guard<std::mutex> guard(lock);
        for (size_t i = 0; i < surfaces.size(); i++) {
            Surface& surface = surfaces[i];
            if (surface.busy) {
                continue;
            }
            if (surface.planes[0] == nil) {
                for (int plane = 0; plane < 3; plane++) {
                    const bool subsampled = plane != 0 && !chroma444;
                    auto desc = [MTLTextureDescriptor
                        texture2DDescriptorWithPixelFormat:sixteenBit ? MTLPixelFormatR16Unorm : MTLPixelFormatR8Unorm
                                                     width:NSUInteger(subsampled ? width / 2 : width)
                                                    height:NSUInteger(subsampled ? height / 2 : height)
                                                 mipmapped:NO];
                    desc.storageMode = MTLStorageModePrivate;
                    desc.usage = MTLTextureUsageShaderRead | MTLTextureUsageShaderWrite;
                    surface.planes[plane] = [device newTextureWithDescriptor:desc];
                    if (surface.planes[plane] == nil) {
                        for (auto& created : surface.planes) {
                            [created release];
                            created = nil;
                        }
                        return -1;
                    }
                    surface.planes[plane].label = plane == 0 ? @"PyroWave Y" : plane == 1 ? @"PyroWave Cb" : @"PyroWave Cr";
                }
            }
            surface.busy = true;
            return int(i);
        }
        return -1;
    }}

    void release(int index)
    {
        std::lock_guard<std::mutex> guard(lock);
        surfaces[size_t(index)].busy = false;
    }
};

// Owned by each decoded AVFrame through frame->buf[0].
struct FrameRef {
    uint64_t magic = kFrameMagic;
    std::shared_ptr<SurfacePool> pool;
    int index = -1;
    std::shared_ptr<Completion> completion;
};

void freeFrameRef(void*, uint8_t* data)
{
    auto ref = reinterpret_cast<FrameRef*>(data);
    ref->pool->release(ref->index);
    delete ref;
}

const FrameRef* frameRef(const AVFrame* frame)
{
    if (frame == nullptr || frame->buf[0] == nullptr || frame->buf[0]->size != sizeof(FrameRef)) {
        return nullptr;
    }
    auto ref = reinterpret_cast<const FrameRef*>(frame->buf[0]->data);
    return ref->magic == kFrameMagic ? ref : nullptr;
}

}

struct PyroWaveMetalDecoder::Impl {
    Config config;
    id<MTLCommandQueue> queue = nil;
    std::shared_ptr<SharedDevice> device;
    pyrowave_decoder decoder = nullptr;
    std::shared_ptr<SurfacePool> pool;

    ~Impl()
    {
        // Command buffers already committed retain the resources they use.
        destroyDecoder();
        [queue release];
    }

    void destroyDecoder()
    {
        if (decoder != nullptr) {
            pyrowave_decoder_destroy(decoder);
            decoder = nullptr;
        }
    }

    bool createDecoder(std::string& error)
    {
        pyrowave_decoder_create_info info = {};
        info.device = device->handle;
        info.width = config.width;
        info.height = config.height;
        info.chroma = config.chroma444 ? PYROWAVE_CHROMA_SUBSAMPLING_444 : PYROWAVE_CHROMA_SUBSAMPLING_420;
        const pyrowave_result result = pyrowave_decoder_create(&info, &decoder);
        if (result != PYROWAVE_SUCCESS) {
            decoder = nullptr;
            error = "Metal decoder creation at " + std::to_string(config.width) + "x" +
                    std::to_string(config.height) + " failed: " + pyrowave_result_to_string(result);
            return false;
        }
        pool = std::make_shared<SurfacePool>(queue.device, config.width, config.height,
                                             config.chroma444, config.sixteenBit);
        return true;
    }
};

bool PyroWaveMetalDecoder::isDeviceSupported(void* mtlDevice)
{
    return mtlDevice != nullptr && pyrowave_device_is_supported(mtlDevice);
}

bool PyroWaveMetalDecoder::moltenVkRequested()
{
    const char* value = getenv("PYROWAVE_MOLTENVK");
    return value != nullptr && strcmp(value, "1") == 0;
}

bool PyroWaveMetalDecoder::shouldUse(void* mtlDevice)
{
    return !moltenVkRequested() && isDeviceSupported(mtlDevice);
}

PyroWaveMetalDecoder::PyroWaveMetalDecoder() = default;

PyroWaveMetalDecoder::~PyroWaveMetalDecoder() = default;

bool PyroWaveMetalDecoder::initialize(const Config& config, std::string& error)
{ @autoreleasepool {
    SDL_assert(!m_Impl);

    id<MTLCommandQueue> queue = (id<MTLCommandQueue>)config.commandQueue;
    if (queue == nil || config.width <= 0 || config.height <= 0) {
        error = "invalid Metal decoder configuration";
        return false;
    }
    if (!isDeviceSupported((void*)queue.device)) {
        error = std::string("the GPU (") + queue.device.name.UTF8String +
                ") cannot run the native Metal decoder, which needs an Apple7-family GPU";
        return false;
    }

    auto impl = std::make_unique<Impl>();
    impl->config = config;
    impl->queue = [queue retain];
    impl->device = sharedDevice(queue.device, error);
    if (!impl->device || !impl->createDecoder(error)) {
        return false;
    }

    m_Impl = std::move(impl);
    return true;
}}

bool PyroWaveMetalDecoder::resize(int width, int height, std::string& error)
{
    Impl& impl = *m_Impl;
    impl.destroyDecoder();
    impl.config.width = width;
    impl.config.height = height;
    return impl.createDecoder(error);
}

void PyroWaveMetalDecoder::clear()
{
    if (m_Impl->decoder != nullptr) {
        pyrowave_decoder_clear(m_Impl->decoder);
    }
}

bool PyroWaveMetalDecoder::pushPacket(const void* data, size_t size)
{
    return m_Impl->decoder != nullptr &&
           pyrowave_decoder_push_packet(m_Impl->decoder, data, size) == PYROWAVE_SUCCESS;
}

bool PyroWaveMetalDecoder::isReady(bool allowPartial) const
{
    if (m_Impl->decoder == nullptr) {
        return false;
    }
    if (!allowPartial) {
        return pyrowave_decoder_decode_is_ready(m_Impl->decoder, false);
    }
    // Same check as the Vulkan path: no pristine-band or packet-ratio limit
    // beyond what the caller's framing already verified.
    return pyrowave_decoder_decode_is_ready_with_sideband(m_Impl->decoder, true, 0, 0.0f, nullptr, 0);
}

bool PyroWaveMetalDecoder::decode(AVFrame* frame, std::string& error)
{ @autoreleasepool {
    Impl& impl = *m_Impl;
    if (impl.decoder == nullptr) {
        error = "the Metal decoder is unavailable";
        return false;
    }

    const int index = impl.pool->acquire();
    if (index < 0) {
        error = "no free output surface";
        return false;
    }

    // The frame owns the surface from here on; unreferencing it returns the
    // surface. Create it before encoding: once the decoder has encoded work
    // into a command buffer, that buffer must be committed (the decoder waits
    // for it before reusing its upload slot).
    auto ref = new FrameRef();
    ref->pool = impl.pool;
    ref->index = index;
    ref->completion = std::make_shared<Completion>();
    AVBufferRef* buffer = av_buffer_create(reinterpret_cast<uint8_t*>(ref), sizeof(*ref),
                                           freeFrameRef, nullptr, 0);
    if (buffer == nullptr) {
        freeFrameRef(nullptr, reinterpret_cast<uint8_t*>(ref));
        error = "out of memory";
        return false;
    }

    id<MTLCommandBuffer> commandBuffer = [impl.queue commandBuffer];
    if (commandBuffer == nil) {
        av_buffer_unref(&buffer);
        error = "cannot create a Metal command buffer";
        return false;
    }
    commandBuffer.label = @"PyroWave decode";

    const auto& surface = impl.pool->surfaces[size_t(index)];
    pyrowave_gpu_buffers buffers = {};
    for (int plane = 0; plane < 3; plane++) {
        buffers.planes[plane] = (void*)surface.planes[size_t(plane)];
    }
    const pyrowave_result result = pyrowave_decoder_decode_gpu_buffer(impl.decoder, (void*)commandBuffer, &buffers);
    if (result != PYROWAVE_SUCCESS) {
        // Nothing was handed to the GPU; the command buffer is discarded.
        av_buffer_unref(&buffer);
        error = std::string("Metal decode failed: ") + pyrowave_result_to_string(result);
        return false;
    }

    std::shared_ptr<Completion> completion = ref->completion;
    [commandBuffer addCompletedHandler:^(id<MTLCommandBuffer> completed) {
        const bool successful = completed.status == MTLCommandBufferStatusCompleted;
        if (!successful) {
            SDL_LogError(SDL_LOG_CATEGORY_APPLICATION,
                         "PyroWave Metal decode failed on the GPU: %s",
                         completed.error ? completed.error.localizedDescription.UTF8String : "unknown error");
        }
        {
            std::lock_guard<std::mutex> guard(completion->lock);
            completion->successful = successful;
            completion->finished = true;
        }
        completion->wake.notify_all();
    }];
    [commandBuffer commit];

    frame->buf[0] = buffer;
    frame->width = impl.config.width;
    frame->height = impl.config.height;
    frame->format = impl.config.sixteenBit ?
        (impl.config.chroma444 ? AV_PIX_FMT_YUV444P16 : AV_PIX_FMT_YUV420P16) :
        (impl.config.chroma444 ? AV_PIX_FMT_YUV444P : AV_PIX_FMT_YUV420P);
    return true;
}}

bool PyroWaveMetalDecoder::isMetalFrame(const AVFrame* frame)
{
    return frameRef(frame) != nullptr;
}

bool PyroWaveMetalDecoder::frameTextures(const AVFrame* frame, void* textures[3])
{
    const FrameRef* ref = frameRef(frame);
    if (ref == nullptr) {
        return false;
    }
    // A busy surface's planes are not modified until the frame is freed.
    const auto& surface = ref->pool->surfaces[size_t(ref->index)];
    for (size_t plane = 0; plane < 3; plane++) {
        textures[plane] = (void*)surface.planes[plane];
    }
    return true;
}

PyroWaveMetalDecoder::WaitResult PyroWaveMetalDecoder::waitForFrame(const AVFrame* frame, uint64_t timeoutNs)
{
    const FrameRef* ref = frameRef(frame);
    if (ref == nullptr) {
        return WaitResult::Failed;
    }
    Completion& completion = *ref->completion;
    std::unique_lock<std::mutex> guard(completion.lock);
    if (!completion.wake.wait_for(guard, std::chrono::nanoseconds(timeoutNs),
                                  [&] { return completion.finished; })) {
        return WaitResult::Timeout;
    }
    return completion.successful ? WaitResult::Complete : WaitResult::Failed;
}
