#include "pyrowavedecoder.h"
#include "pyrowavekeepwarm.h"
#ifdef __APPLE__
#include "pyrowavemetaldecoder.h"
#endif

#include <vulkan/vulkan.h>
#include <pyrowave.h>

#include <Limelight.h>
#include <SDL.h>
#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <mutex>
#include <thread>

#ifdef _WIN32
#include <array>
#include <deque>
#include <windows.h>
#endif

namespace {

constexpr unsigned kFrameContexts = 4;

class DecodePhaseTimer {
public:
    explicit DecodePhaseTimer(PyroWaveDecoder::DecodeDiagnostics* diagnostics)
        : m_Diagnostics(diagnostics)
    {
        if (m_Diagnostics) {
            *m_Diagnostics = {};
            m_Start = Clock::now();
        }
    }
    ~DecodePhaseTimer() { finish(); }
    void next(unsigned phase) { finish(); m_Phase = phase; }
private:
    using Clock = std::chrono::steady_clock;
    void finish()
    {
        if (m_Diagnostics) {
            const auto now = Clock::now();
            m_Diagnostics->phaseUs[m_Phase] +=
                std::chrono::duration_cast<std::chrono::microseconds>(now - m_Start).count();
            m_Start = now;
        }
    }
    PyroWaveDecoder::DecodeDiagnostics* m_Diagnostics;
    unsigned m_Phase = 0;
    Clock::time_point m_Start;
};

#ifdef _WIN32
// Returned to the decoder when the last reference to a frame is dropped.
struct SurfaceFreeList {
    std::mutex lock;
    // Surface index and the release fence value that must complete before the
    // decoder may overwrite it (0 if the renderer never sampled it).
    std::deque<std::pair<int, uint64_t>> free;
    // Frames that still reference a surface. Only read under the lock, and
    // removed under it before their reference is deleted.
    std::vector<const PyroWaveFrameRef*> held;

    void push(int surface, uint64_t releaseValue)
    {
        std::lock_guard<std::mutex> guard(lock);
        free.emplace_back(surface, releaseValue);
    }

    void track(const PyroWaveFrameRef* ref)
    {
        std::lock_guard<std::mutex> guard(lock);
        held.push_back(ref);
    }

    // The last reference to a frame was dropped
    void release(const PyroWaveFrameRef* ref)
    {
        std::lock_guard<std::mutex> guard(lock);
        held.erase(std::remove(held.begin(), held.end(), ref), held.end());
        free.emplace_back(ref->surface, ref->releaseFenceValue.load(std::memory_order_acquire));
    }

    // True when the renderer is done reading every surface: each frame still
    // held was already rendered (signalled its release) and only waits to be
    // freed, like the Pacer's last presented frame, which it keeps until the
    // next frame is rendered. Such frames are never rendered again.
    bool allHeldRendered()
    {
        std::lock_guard<std::mutex> guard(lock);
        for (const auto* ref : held) {
            if (ref->releaseFenceValue.load(std::memory_order_acquire) == 0) {
                return false;
            }
        }
        return true;
    }

    bool pop(int& surface, uint64_t& releaseValue)
    {
        std::lock_guard<std::mutex> guard(lock);
        if (free.empty()) {
            return false;
        }
        surface = free.front().first;
        releaseValue = free.front().second;
        free.pop_front();
        return true;
    }
};

struct FrameOwner {
    std::shared_ptr<SurfaceFreeList> freeList;
};

void freeFrameRef(void* opaque, uint8_t* data)
{
    auto owner = static_cast<FrameOwner*>(opaque);
    auto ref = reinterpret_cast<PyroWaveFrameRef*>(data);

    owner->freeList->release(ref);

    delete ref;
    delete owner;
}

void closeOsHandle(uintptr_t handle)
{
    if (handle != 0) {
        CloseHandle(reinterpret_cast<HANDLE>(handle));
    }
}

VkFormat toVkFormat(PyroWavePlaneFormat format)
{
    switch (format) {
    case PyroWavePlaneFormat::R16Unorm:
        return VK_FORMAT_R16_UNORM;
    case PyroWavePlaneFormat::R8Unorm:
    default:
        return VK_FORMAT_R8_UNORM;
    }
}
#endif

const char* resultString(pyrowave_result result)
{
    switch (result) {
    case PYROWAVE_SUCCESS: return "success";
    case PYROWAVE_TIMEOUT: return "timeout";
    case PYROWAVE_ERROR_GENERIC: return "generic error";
    case PYROWAVE_ERROR_INVALID_ARGUMENT: return "invalid argument";
    case PYROWAVE_ERROR_OUT_OF_HOST_MEMORY: return "out of host memory";
    case PYROWAVE_ERROR_OUT_OF_DEVICE_MEMORY: return "out of device memory";
    case PYROWAVE_ERROR_NO_VULKAN: return "no Vulkan";
    case PYROWAVE_ERROR_NOT_IMPLEMENTED: return "not implemented";
    case PYROWAVE_ERROR_UNSUPPORTED_EXTERNAL_HANDLE: return "unsupported external handle";
    case PYROWAVE_ERROR_FAILED_EXTERNAL_HANDLE: return "failed external handle";
    default: return "unknown error";
    }
}

}

struct PyroWaveDecoder::Impl {
    Config config;
    PyroWaveFraming::StreamGeometry geometry {};
    // The size negotiated with the host; config.width/height follow the stream
    int negotiatedWidth = 0;
    int negotiatedHeight = 0;
    bool fragmentPath = false;

    pyrowave_device device = nullptr;
    pyrowave_decoder decoder = nullptr;
#ifdef _WIN32
    IPyroWaveSurfacePool* pool = nullptr;
    pyrowave_sync_object decodeSync = nullptr;
    pyrowave_sync_object releaseSync = nullptr;
    uint64_t decodeValue = 0;

    struct Surface {
        std::array<pyrowave_image, 3> images {};
        pyrowave_gpu_buffers buffers {};
    };
    std::vector<Surface> surfaces;
    std::shared_ptr<SurfaceFreeList> freeList = std::make_shared<SurfaceFreeList>();
#else
    IPyroWaveVulkanPool* vulkanPool = nullptr;
#endif
#ifdef __APPLE__
    // Native Metal decoding; when set, device and decoder stay null
    std::unique_ptr<PyroWaveMetalDecoder> metal;
#endif

    PyroWaveFraming::Frame parsed;
    bool reportDiagnostics = false;

    // PyroWave GPU boost (pyrowavekeepwarm.h). While its thread runs, deviceLock
    // is held around every call on device: all of decode() and each keep-warm job.
    std::mutex deviceLock;
    std::condition_variable keepWarmWake;
    std::thread keepWarmThread;
    PyroWaveKeepWarm::Settings keepWarm;
    // Under deviceLock
    bool keepWarmStop = false;
    bool keepWarmSleeping = false;
    bool decoded = false;
    PyroWaveKeepWarm::Clock::time_point lastDecode;
    PyroWaveKeepWarm::Clock::time_point lastSubmit;
    uint64_t keepWarmJobs = 0;
    uint64_t decodesSubmitted = 0;

    void startKeepWarm(bool enabled)
    {
        if (!PyroWaveKeepWarm::resolve(enabled, SDL_getenv("PYROWAVE_KEEP_WARM_US"),
                                       SDL_getenv("PYROWAVE_KEEP_WARM_BYTES"), keepWarm)) {
            return;
        }
        keepWarmThread = std::thread(&Impl::keepWarmLoop, this);
        SDL_LogInfo(SDL_LOG_CATEGORY_APPLICATION,
                    "PyroWave GPU boost: a %zu byte keep-warm job after %lld us without a submission",
                    keepWarm.bytes, (long long)keepWarm.idle.count());
    }

    void stopKeepWarm()
    {
        if (!keepWarmThread.joinable()) {
            return;
        }
        {
            std::lock_guard<std::mutex> lock(deviceLock);
            keepWarmStop = true;
        }
        keepWarmWake.notify_all();
        keepWarmThread.join();
        SDL_LogInfo(SDL_LOG_CATEGORY_APPLICATION,
                    "PyroWave GPU boost: %llu keep-warm jobs alongside %llu decodes",
                    (unsigned long long)keepWarmJobs, (unsigned long long)decodesSubmitted);
    }

    // A decode was submitted; deviceLock is held
    void noteDecodeSubmitted()
    {
        decoded = true;
        lastDecode = lastSubmit = PyroWaveKeepWarm::Clock::now();
        decodesSubmitted++;
        if (keepWarmSleeping) {
            keepWarmWake.notify_one();
        }
    }

    void keepWarmLoop()
    {
        std::unique_lock<std::mutex> lock(deviceLock);
        while (!keepWarmStop) {
            PyroWaveKeepWarm::Clock::time_point wakeAt;
            switch (PyroWaveKeepWarm::next(PyroWaveKeepWarm::Clock::now(), decoded, lastDecode,
                                           lastSubmit, keepWarm.idle, wakeAt)) {
            case PyroWaveKeepWarm::Action::Sleep:
                keepWarmSleeping = true;
                keepWarmWake.wait(lock);
                keepWarmSleeping = false;
                break;
            case PyroWaveKeepWarm::Action::Wait:
                // Woken early only to stop. A decode in the meantime moves the time due.
                keepWarmWake.wait_until(lock, wakeAt);
                break;
            case PyroWaveKeepWarm::Action::Submit: {
                const pyrowave_result result = pyrowave_device_keep_warm(device, keepWarm.bytes);
                if (result != PYROWAVE_SUCCESS) {
                    SDL_LogWarn(SDL_LOG_CATEGORY_APPLICATION,
                                "PyroWave GPU boost: keep-warm job failed (%s); stopped",
                                resultString(result));
                    return;
                }
                keepWarmJobs++;
                lastSubmit = PyroWaveKeepWarm::Clock::now();
                break;
            }
            }
        }
    }

    ~Impl()
    {
        // Its jobs use the device
        stopKeepWarm();
        // Destroying the decoder waits for its GPU work to finish.
        if (decoder != nullptr) {
            pyrowave_decoder_destroy(decoder);
        }
        // Report before destroying imported Windows images: each image teardown
        // advances the codec's frame context and would dilute these averages.
        if (device != nullptr && reportDiagnostics) {
            pyrowave_device_report_performance_stats(device, [](void*, const char* message) {
                SDL_LogInfo(SDL_LOG_CATEGORY_APPLICATION,
                            "PyroWave GPU history (per codec frame context): %s", message);
            }, nullptr, false);
        }
#ifdef _WIN32
        for (auto& surface : surfaces) {
            for (auto image : surface.images) {
                if (image != nullptr) {
                    pyrowave_image_destroy(image);
                }
            }
        }
        if (decodeSync != nullptr) {
            pyrowave_sync_object_destroy(decodeSync);
        }
        if (releaseSync != nullptr) {
            pyrowave_sync_object_destroy(releaseSync);
        }
#endif
        if (device != nullptr) {
            pyrowave_device_destroy(device);
        }
    }

#ifdef _WIN32
    bool importFence(uintptr_t handle, pyrowave_sync_object& sync)
    {
        if (handle == 0) {
            return false;
        }

        pyrowave_sync_object_create_info info = {};
        info.device = device;
        info.external_handle = handle;
        // A D3D11 fence is the same object as a D3D12 fence on Windows 10+.
        info.handle_type = VK_EXTERNAL_SEMAPHORE_HANDLE_TYPE_D3D12_FENCE_BIT;
        info.semaphore_type = VK_SEMAPHORE_TYPE_TIMELINE;

        const pyrowave_result result = pyrowave_sync_object_create(&info, &sync);
        if (result != PYROWAVE_SUCCESS) {
            // The implementation only takes ownership of the handle on success
            closeOsHandle(handle);
            SDL_LogError(SDL_LOG_CATEGORY_APPLICATION,
                         "PyroWave: importing a shared fence failed: %s",
                         resultString(result));
            return false;
        }
        return true;
    }

    bool importSurface(IPyroWaveSurfacePool* pool, int index)
    {
        PyroWaveSharedPlane planes[3];
        if (!pool->exportPyroWaveSurface(index, planes)) {
            SDL_LogError(SDL_LOG_CATEGORY_APPLICATION,
                         "PyroWave: renderer could not export surface %d", index);
            return false;
        }

        Surface surface;
        bool ok = true;
        for (int plane = 0; plane < 3; plane++) {
            if (!ok) {
                closeOsHandle(planes[plane].handle);
                continue;
            }

            VkImageCreateInfo imageInfo = {};
            imageInfo.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
            imageInfo.flags = VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT;
            imageInfo.imageType = VK_IMAGE_TYPE_2D;
            imageInfo.format = toVkFormat(planes[plane].format);
            imageInfo.extent = { planes[plane].width, planes[plane].height, 1 };
            imageInfo.mipLevels = 1;
            imageInfo.arrayLayers = 1;
            imageInfo.samples = VK_SAMPLE_COUNT_1_BIT;
            imageInfo.tiling = VK_IMAGE_TILING_OPTIMAL;
            imageInfo.usage = VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_SAMPLED_BIT;
            imageInfo.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
            imageInfo.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;

            pyrowave_image_create_info info = {};
            info.device = device;
            info.external_handle = planes[plane].handle;
            info.handle_type = VK_EXTERNAL_MEMORY_HANDLE_TYPE_D3D11_TEXTURE_BIT;
            info.image_create_info = &imageInfo;

            pyrowave_result result = pyrowave_image_create(&info, &surface.images[plane]);
            if (result != PYROWAVE_SUCCESS) {
                closeOsHandle(planes[plane].handle);
                surface.images[plane] = nullptr;
                SDL_LogError(SDL_LOG_CATEGORY_APPLICATION,
                             "PyroWave: importing surface %d plane %d failed: %s",
                             index, plane, resultString(result));
                ok = false;
                continue;
            }

            result = pyrowave_image_get_image_view(surface.images[plane],
                                                   VK_IMAGE_ASPECT_COLOR_BIT,
                                                   VK_IMAGE_USAGE_STORAGE_BIT,
                                                   &surface.buffers.planes[plane]);
            if (result != PYROWAVE_SUCCESS) {
                SDL_LogError(SDL_LOG_CATEGORY_APPLICATION,
                             "PyroWave: creating a view of surface %d plane %d failed: %s",
                             index, plane, resultString(result));
                ok = false;
            }
        }

        if (!ok) {
            for (auto image : surface.images) {
                if (image != nullptr) {
                    pyrowave_image_destroy(image);
                }
            }
            return false;
        }

        surfaces.push_back(surface);
        return true;
    }

    // Drops the imports only. The free list keeps its entries, and held frames
    // still return their surface index when freed; the indices stay valid.
    void destroySurfaces()
    {
        for (auto& surface : surfaces) {
            for (auto image : surface.images) {
                if (image != nullptr) {
                    pyrowave_image_destroy(image);
                }
            }
        }
        surfaces.clear();
    }

    bool importSurfaces(bool markFree)
    {
        for (int i = 0; i < pool->pyroWaveSurfaceCount(); i++) {
            if (!importSurface(pool, i)) {
                return false;
            }
            if (markFree) {
                freeList->push(i, 0);
            }
        }
        return true;
    }
#endif

    // The codec operations shared by the Vulkan and native Metal decoders
    void codecClear()
    {
#ifdef __APPLE__
        if (metal) {
            metal->clear();
            return;
        }
#endif
        pyrowave_decoder_clear(decoder);
    }

    bool codecPush(const uint8_t* data, size_t size, std::string& error)
    {
#ifdef __APPLE__
        if (metal) {
            if (!metal->pushPacket(data, size)) {
                error = "decoder rejected a packet: corrupt bitstream";
                return false;
            }
            return true;
        }
#endif
        const pyrowave_result result = pyrowave_decoder_push_packet(decoder, data, size);
        if (result != PYROWAVE_SUCCESS) {
            error = std::string("decoder rejected a packet: ") + resultString(result);
            return false;
        }
        return true;
    }

    bool codecReady(bool allowPartial)
    {
#ifdef __APPLE__
        if (metal) {
            return metal->isReady(allowPartial);
        }
#endif
        return allowPartial ?
            pyrowave_decoder_decode_is_ready_with_sideband(decoder, true, 0, 0.0f, nullptr, 0) :
            pyrowave_decoder_decode_is_ready(decoder, false);
    }

    bool codecAvailable() const
    {
#ifdef __APPLE__
        if (metal) {
            return true;
        }
#endif
        return decoder != nullptr;
    }

    // Creates the decoder at config.width x config.height
    bool createDecoder()
    {
#ifdef __APPLE__
        if (metal) {
            std::string error;
            if (!metal->resize(config.width, config.height, error)) {
                SDL_LogError(SDL_LOG_CATEGORY_APPLICATION, "PyroWave: %s", error.c_str());
                return false;
            }
            return true;
        }
#endif
        pyrowave_decoder_create_info decoderInfo = {};
        decoderInfo.device = device;
        decoderInfo.width = config.width;
        decoderInfo.height = config.height;
        decoderInfo.chroma = config.chroma444 ? PYROWAVE_CHROMA_SUBSAMPLING_444 : PYROWAVE_CHROMA_SUBSAMPLING_420;
        decoderInfo.fragment_path = pyrowave_decoder_device_prefers_fragment_path(device);
        fragmentPath = decoderInfo.fragment_path;
        // Keep PyroWave's default graphics queue. A separate compute queue still
        // competes for shader cores with the compositor after our Present returns.
        // In the Deck 4K capture, delayed Wayland presentations tracked completion
        // of the next async decode even though this frame was already GPU-ready.
        // Shared surfaces and timeline synchronization remain asynchronous; only
        // the queue selection changes here.
        const pyrowave_result result = pyrowave_decoder_create(&decoderInfo, &decoder);
        if (result != PYROWAVE_SUCCESS) {
            decoder = nullptr;
            SDL_LogError(SDL_LOG_CATEGORY_APPLICATION,
                         "PyroWave: decoder creation at %dx%d failed: %s",
                         config.width, config.height, resultString(result));
            return false;
        }

        // Both pools keep their fixed-size output images alive until this decoder
        // is destroyed. Reuse their Vulkan views instead of creating and retiring
        // three new views (and associated descriptors) for every frame.
#ifdef _WIN32
        pyrowave_decoder_set_output_view_cache(decoder, true);
#else
        pyrowave_decoder_set_output_view_cache(decoder, vulkanPool != nullptr);
#endif
        return true;
    }

    enum class ResizeResult {
        Done,
        // Frames still reference output surfaces; try again with a later frame
        Busy,
        Failed,
    };

    // Recreates the decoder, and the output surfaces it decodes into, at a new
    // size. The device, fences and timeline values carry on.
    ResizeResult resize(int width, int height)
    {
#ifdef _WIN32
        // The renderer's shared textures can only be replaced once it no
        // longer reads any of them: no frame may still be queued or pacing.
        // Frames already rendered may still be held (the Pacer keeps the last
        // one until the next is rendered, which cannot happen before the
        // resize); their surfaces return to the free list when freed, and the
        // release fence value they carry is harmless for the new texture.
        if (!freeList->allHeldRendered()) {
            return ResizeResult::Busy;
        }
#endif
        // Waits for the decoder's GPU work, and drops its cached output views
        if (decoder != nullptr) {
            pyrowave_decoder_destroy(decoder);
            decoder = nullptr;
        }

        config.width = width;
        config.height = height;
        geometry = { width, height, config.chroma444 };

#ifdef _WIN32
        destroySurfaces();
        if (!pool->resizePyroWaveSurfaces(width, height)) {
            return ResizeResult::Failed;
        }
        if (!createDecoder() || !importSurfaces(false)) {
            return ResizeResult::Failed;
        }
#else
        if (vulkanPool != nullptr) {
            // Pools that lend fixed images may replace them now
            vulkanPool->retirePyroWaveSurfaces();
        }
        if (!createDecoder()) {
            return ResizeResult::Failed;
        }
#endif
        return ResizeResult::Done;
    }
};

PyroWaveDecoder::PyroWaveDecoder() = default;

PyroWaveDecoder::~PyroWaveDecoder() = default;

bool PyroWaveDecoder::hasAsynchronousOutput() const
{
#ifdef _WIN32
    return m_Impl != nullptr;
#else
#ifdef __APPLE__
    if (m_Impl && m_Impl->metal) {
        return true;
    }
#endif
    return m_Impl && m_Impl->vulkanPool != nullptr;
#endif
}

bool PyroWaveDecoder::initialize(const Config& config, IPyroWaveSurfacePool* pool)
{
    SDL_assert(!m_Impl);

    if (config.width <= 0 || config.height <= 0) {
        return false;
    }
#ifdef _WIN32
    if (pool == nullptr) {
        return false;
    }
#else
    (void)pool;
#endif
    if (!config.chroma444 && ((config.width | config.height) & 1)) {
        SDL_LogError(SDL_LOG_CATEGORY_APPLICATION,
                     "PyroWave: 4:2:0 streams need an even width and height (%dx%d)",
                     config.width, config.height);
        return false;
    }

    auto impl = std::make_unique<Impl>();
    impl->config = config;
    impl->geometry = { config.width, config.height, config.chroma444 };
    impl->negotiatedWidth = config.width;
    impl->negotiatedHeight = config.height;
#ifdef _WIN32
    impl->pool = pool;
#endif


    uint32_t major = 0, minor = 0, patch = 0;
    pyrowave_get_api_version(&major, &minor, &patch);

#ifdef _WIN32
    uint8_t luid[8];
    if (!pool->pyroWaveAdapterLuid(luid)) {
        SDL_LogError(SDL_LOG_CATEGORY_APPLICATION,
                     "PyroWave: renderer adapter identity is unavailable");
        return false;
    }

    static_assert(sizeof(pyrowave_luid) == sizeof(luid), "LUID size mismatch");
    pyrowave_result result = pyrowave_create_device_by_compat(
        0, 0, nullptr, nullptr, reinterpret_cast<const pyrowave_luid*>(luid),
        VK_QUEUE_GLOBAL_PRIORITY_MEDIUM, &impl->device);
    if (result != PYROWAVE_SUCCESS) {
        SDL_LogError(SDL_LOG_CATEGORY_APPLICATION,
                     "PyroWave: no Vulkan device for the renderer's adapter: %s",
                     resultString(result));
        return false;
    }

    const char* interopFailure = nullptr;
    if (!pyrowave_device_confirm_d3d11_interop_support(impl->device,
            config.tenBit ? VK_FORMAT_R16_UNORM : VK_FORMAT_R8_UNORM, &interopFailure)) {
        SDL_LogError(SDL_LOG_CATEGORY_APPLICATION,
                     "PyroWave: D3D11 interoperability rejected: %s", interopFailure);
        return false;
    }
#else
#ifdef __APPLE__
    if (config.metalCommandQueue != nullptr) {
        // Upstream's native Metal port (same v1 bitstream); neither
        // Vulkan nor MoltenVK is loaded.
        PyroWaveMetalDecoder::Config metalConfig;
        metalConfig.commandQueue = config.metalCommandQueue;
        metalConfig.width = config.width;
        metalConfig.height = config.height;
        metalConfig.chroma444 = config.chroma444;
        metalConfig.sixteenBit = config.tenBit;
        auto metal = std::make_unique<PyroWaveMetalDecoder>();
        std::string error;
        if (!metal->initialize(metalConfig, error)) {
            SDL_LogError(SDL_LOG_CATEGORY_APPLICATION, "PyroWave: %s", error.c_str());
            return false;
        }
        impl->metal = std::move(metal);
        SDL_LogInfo(SDL_LOG_CATEGORY_APPLICATION,
                    "PyroWave decoder ready: %dx%d %s %d-bit, native Metal on the presenter's queue, bitstream %s",
                    config.width, config.height,
                    config.chroma444 ? "4:4:4" : "4:2:0",
                    config.tenBit ? 10 : 8,
                    PYROWAVE_BITSTREAM_FAMILY);
        m_Impl = std::move(impl);
        return true;
    }
#endif
    pyrowave_result result = PYROWAVE_ERROR_NO_VULKAN;
    PyroWaveVulkanDevice shared;
    if (config.vulkanPool != nullptr && config.vulkanPool->pyroWaveVulkanDevice(shared)) {
        pyrowave_device_create_info deviceInfo = {};
        deviceInfo.GetInstanceProcAddr = shared.getInstanceProcAddr;
        deviceInfo.instance = shared.instance;
        deviceInfo.physical_device = shared.physicalDevice;
        deviceInfo.device = shared.device;
        deviceInfo.instance_create_info = shared.instanceInfo;
        deviceInfo.device_create_info = shared.deviceInfo;
        deviceInfo.queue_lock_callback = shared.lockQueues;
        deviceInfo.queue_unlock_callback = shared.unlockQueues;
        deviceInfo.userdata = shared.userdata;
        result = pyrowave_create_device(&deviceInfo, &impl->device);
        if (result == PYROWAVE_SUCCESS) {
            impl->vulkanPool = config.vulkanPool;
        }
        else {
            SDL_LogWarn(SDL_LOG_CATEGORY_APPLICATION,
                        "PyroWave: cannot share the renderer's Vulkan device (%s)%s",
                        resultString(result), config.requireSharedOutput ? "" :
                        "; reading frames back instead");
            impl->device = nullptr;
        }
    }
    if (impl->device == nullptr) {
        if (config.requireSharedOutput) {
            SDL_LogError(SDL_LOG_CATEGORY_APPLICATION,
                         "PyroWave: the renderer's shared Vulkan device is required");
            return false;
        }
        result = pyrowave_create_default_device(&impl->device);
        if (result != PYROWAVE_SUCCESS) {
            SDL_LogError(SDL_LOG_CATEGORY_APPLICATION,
                         "PyroWave: no usable Vulkan decode device: %s", resultString(result));
            return false;
        }
    }
#endif
    // With two frame contexts, a decode blocks this thread until the GPU has
    // finished the decode submitted two frames earlier. A brief GPU hiccup
    // then ages queued frames past the stale limit and they are skipped. More
    // contexts queue the work instead; the pacer sees late frames and decides.
    if (pyrowave_device_set_frame_contexts(impl->device, kFrameContexts) != PYROWAVE_SUCCESS) {
        SDL_LogWarn(SDL_LOG_CATEGORY_APPLICATION,
                    "PyroWave: keeping the default frame context count");
    }

    if (!impl->createDecoder()) {
        return false;
    }

#ifdef _WIN32
    if (!impl->importFence(pool->exportPyroWaveDecodeFence(), impl->decodeSync) ||
            !impl->importFence(pool->exportPyroWaveReleaseFence(), impl->releaseSync)) {
        return false;
    }

    if (!impl->importSurfaces(true)) {
        return false;
    }
#endif

#ifdef _WIN32
    SDL_LogInfo(SDL_LOG_CATEGORY_APPLICATION,
                "PyroWave decoder ready: %dx%d %s %d-bit, %d surfaces, API %u.%u.%u, bitstream %s%s",
                config.width, config.height,
                config.chroma444 ? "4:4:4" : "4:2:0",
                config.tenBit ? 10 : 8,
                (int)impl->surfaces.size(),
                major, minor, patch, PYROWAVE_BITSTREAM_FAMILY,
                impl->fragmentPath ? " (fragment path)" : "");
#else
    SDL_LogInfo(SDL_LOG_CATEGORY_APPLICATION,
                "PyroWave decoder ready: %dx%d %s %d-bit, %s, API %u.%u.%u, bitstream %s%s",
                config.width, config.height,
                config.chroma444 ? "4:4:4" : "4:2:0",
                config.tenBit ? 10 : 8,
                impl->vulkanPool ? "shared renderer surfaces, graphics queue" :
                                   "Vulkan readback",
                major, minor, patch, PYROWAVE_BITSTREAM_FAMILY,
                impl->fragmentPath ? " (fragment path)" : "");
#endif

#ifndef __APPLE__
    // Not with Metal (no clock-down measured on Apple GPUs, and the native
    // decoder returned above) nor MoltenVK
    impl->startKeepWarm(config.gpuBoost);
#endif

    m_Impl = std::move(impl);
    return true;
}

bool PyroWaveDecoder::decode(const uint8_t* data, size_t size,
                             const std::vector<PyroWaveFraming::Segment>& packets, size_t criticalPackets,
                             AVFrame* frame, DecodeDiagnostics* diagnostics)
{
    Impl& impl = *m_Impl;
    if (!impl.keepWarmThread.joinable()) {
        return decodeFrame(data, size, packets, criticalPackets, frame, diagnostics);
    }

    // The keep-warm jobs must not overlap any call on the device
    std::lock_guard<std::mutex> lock(impl.deviceLock);
    const bool decoded = decodeFrame(data, size, packets, criticalPackets, frame, diagnostics);
    if (decoded) {
        impl.noteDecodeSubmitted();
    }
    return decoded;
}

bool PyroWaveDecoder::decodeFrame(const uint8_t* data, size_t size,
                                  const std::vector<PyroWaveFraming::Segment>& packets, size_t criticalPackets,
                                  AVFrame* frame, DecodeDiagnostics* diagnostics)
{
    Impl& impl = *m_Impl;
    DecodePhaseTimer phase(diagnostics);
    impl.reportDiagnostics |= diagnostics != nullptr;

    m_LastFramePartial = false;
    if (m_GeometryUnsupported || !impl.codecAvailable()) {
        if (m_LastError.empty()) {
            m_LastError = "the decoder is unavailable";
        }
        return false;
    }
    if (!PyroWaveFraming::parse(data, size, packets, criticalPackets, impl.geometry,
                                impl.parsed, m_LastError, impl.config.compression)) {
        if (!impl.parsed.geometryMismatch || !followGeometryChange() ||
                !PyroWaveFraming::parse(data, size, packets, criticalPackets, impl.geometry,
                                        impl.parsed, m_LastError, impl.config.compression)) {
            return false;
        }
    }
    m_PendingGeometryFrames = 0;
    m_ResizeBusySinceMs = 0;
    m_LastFraming = impl.parsed.framing;
    if (diagnostics) {
        diagnostics->receivedBlocks = impl.parsed.blockRecords;
        diagnostics->announcedBlocks = impl.parsed.announcedBlocks;
        diagnostics->paddingBytes = impl.parsed.paddingBytes;
        diagnostics->partial = impl.parsed.partial;
        for (const auto& span : impl.parsed.spans) diagnostics->payloadBytes += span.size;
    }
    phase.next(1);

    // Independent reconstruction also prevents stale three-bit sequence state
    // after a long run of dropped frames.
    impl.codecClear();
    for (const auto& span : impl.parsed.spans) {
        if (!impl.codecPush((span.expanded ? impl.parsed.expanded.data() : data) + span.offset, span.size,
                            m_LastError)) {
            return false;
        }
    }

    if (!impl.parsed.partial) {
        if (!impl.codecReady(false)) {
            m_LastError = "frame is incomplete";
            return false;
        }
    }
    else {
        // A partial frame decodes whenever its coarsest wavelet level is
        // intact. The host protects that level with parity and nothing else,
        // so every other loss decodes as blur over the area it covered.
        // The parser checks the coarsest level: PyroWave's own check cannot tell
        // a lost block from an all-zero one that was never sent.
        if (!impl.parsed.coarseLevelIntact) {
            m_LastError = "part of the coarsest wavelet level was lost";
            return false;
        }
        if (!impl.codecReady(true)) {
            m_LastError = "no decodable blocks arrived (" + std::to_string(impl.parsed.blockRecords) +
                          " of " + std::to_string(impl.parsed.announcedBlocks) + " blocks)";
            return false;
        }
    }
    m_LastFramePartial = impl.parsed.partial;
    phase.next(2);

#ifdef __APPLE__
    if (impl.metal) {
        phase.next(3);
        const bool decoded = impl.metal->decode(frame, m_LastError);
        phase.next(4);
        if (!decoded) {
            return false;
        }
        // Hosts average each 2x2 quad for 4:2:0 chroma
        frame->chroma_location = AVCHROMA_LOC_CENTER;
        frame->flags |= AV_FRAME_FLAG_KEY;
        return true;
    }
#endif
#ifndef _WIN32
    if (impl.vulkanPool != nullptr) {
        PyroWaveVulkanSurface surface;
        if (!impl.vulkanPool->holdPyroWaveSurface(impl.config.width, impl.config.height,
                                                  impl.config.chroma444, impl.config.tenBit, surface)) {
            m_LastError = "no free output surface";
            return false;
        }

        pyrowave_gpu_buffers buffers = {};
        for (int plane = 0; plane < 3; ++plane) {
            auto& view = buffers.planes[plane];
            view.image = surface.images[plane];
            view.width = surface.widths[plane];
            view.height = surface.heights[plane];
            view.image_format = view.view_format = surface.format;
            view.aspect = VK_IMAGE_ASPECT_COLOR_BIT;
            view.swizzle = VK_COMPONENT_SWIZZLE_IDENTITY;
            view.layout = VK_IMAGE_LAYOUT_GENERAL;
        }
        pyrowave_gpu_sync_operation acquire = {};
        acquire.sync = { surface.ready, surface.readyValue };
        pyrowave_gpu_sync_operation release = {};
        release.sync = { surface.done, surface.doneValue };

        phase.next(3);
        const pyrowave_result result = diagnostics ?
            pyrowave_decoder_decode_gpu_buffer_with_context_timing(
                impl.decoder, &acquire, &release, &buffers, &diagnostics->contextWaitUs) :
            pyrowave_decoder_decode_gpu_buffer(impl.decoder, &acquire, &release, &buffers);
        phase.next(4);
        if (!impl.vulkanPool->releasePyroWaveSurface(surface, result == PYROWAVE_SUCCESS, frame)) {
            m_LastError = result == PYROWAVE_SUCCESS ?
                "cannot reference the output surface" :
                std::string("GPU decode failed: ") + resultString(result);
            return false;
        }
        frame->chroma_location = AVCHROMA_LOC_CENTER;
        frame->flags |= AV_FRAME_FLAG_KEY;
        return true;
    }

    // R16 UNORM planes span the full 16-bit range, which is how FFmpeg's
    // 16-bit formats are normalized.
    frame->width = impl.config.width;
    frame->height = impl.config.height;
    frame->format = impl.config.tenBit ?
        (impl.config.chroma444 ? AV_PIX_FMT_YUV444P16 : AV_PIX_FMT_YUV420P16) :
        (impl.config.chroma444 ? AV_PIX_FMT_YUV444P : AV_PIX_FMT_YUV420P);
    if (av_frame_get_buffer(frame, 32) < 0) {
        m_LastError = "cannot allocate decoded frame";
        return false;
    }

    pyrowave_cpu_buffer output = {};
    output.width = frame->width;
    output.height = frame->height;
    output.format = impl.config.tenBit ?
        (impl.config.chroma444 ? PYROWAVE_CPU_BUFFER_FORMAT_YUV444P16 :
                                 PYROWAVE_CPU_BUFFER_FORMAT_YUV420P16) :
        (impl.config.chroma444 ? PYROWAVE_CPU_BUFFER_FORMAT_YUV444P :
                                 PYROWAVE_CPU_BUFFER_FORMAT_YUV420P);
    for (int plane = 0; plane < 3; ++plane) {
        const int planeHeight = plane != 0 && !impl.config.chroma444 ?
            frame->height / 2 : frame->height;
        output.data[plane] = frame->data[plane];
        output.row_stride_in_bytes[plane] = size_t(frame->linesize[plane]);
        output.plane_size_in_bytes[plane] = output.row_stride_in_bytes[plane] * planeHeight;
    }
    phase.next(3);
    const pyrowave_result result = pyrowave_decoder_decode_cpu_buffer_synchronous(
        impl.decoder, &output);
    phase.next(4);
    if (result != PYROWAVE_SUCCESS) {
        m_LastError = std::string("GPU decode/readback failed: ") + resultString(result);
        return false;
    }

    frame->chroma_location = AVCHROMA_LOC_CENTER;
    frame->flags |= AV_FRAME_FLAG_KEY;
    return true;
#else
    int surface;
    uint64_t releaseValue;
    if (!impl.freeList->pop(surface, releaseValue)) {
        m_LastError = "no free output surface";
        return false;
    }

    std::array<pyrowave_gpu_external_reference, 3> acquireImages;
    std::array<pyrowave_gpu_external_reference, 3> releaseImages;
    for (int plane = 0; plane < 3; plane++) {
        // The previous contents are overwritten, so discard them
        acquireImages[plane] = { impl.surfaces[surface].images[plane], VK_QUEUE_FAMILY_IGNORED };
        releaseImages[plane] = { impl.surfaces[surface].images[plane], VK_QUEUE_FAMILY_EXTERNAL };
    }

    pyrowave_gpu_sync_operation acquire = {};
    acquire.images = acquireImages.data();
    acquire.num_images = acquireImages.size();
    if (releaseValue != 0) {
        // Wait on the GPU until the renderer finished its last read
        acquire.sync.semaphore = pyrowave_sync_object_get_semaphore(impl.releaseSync);
        acquire.sync.value = releaseValue;
    }

    const uint64_t decodeValue = impl.decodeValue + 1;
    pyrowave_gpu_sync_operation release = {};
    release.images = releaseImages.data();
    release.num_images = releaseImages.size();
    release.sync.semaphore = pyrowave_sync_object_get_semaphore(impl.decodeSync);
    release.sync.value = decodeValue;

    phase.next(3);
    const pyrowave_result result = pyrowave_decoder_decode_gpu_buffer(
        impl.decoder, &acquire, &release, &impl.surfaces[surface].buffers);
    phase.next(4);
    if (result != PYROWAVE_SUCCESS) {
        impl.freeList->push(surface, releaseValue);
        m_LastError = std::string("decode submission failed: ") + resultString(result);
        return false;
    }
    impl.decodeValue = decodeValue;

    auto ref = new PyroWaveFrameRef();
    ref->surface = surface;
    ref->decodeFenceValue = decodeValue;
    auto owner = new FrameOwner { impl.freeList };

    frame->buf[0] = av_buffer_create(reinterpret_cast<uint8_t*>(ref), sizeof(*ref),
                                     freeFrameRef, owner, 0);
    if (frame->buf[0] == nullptr) {
        // The GPU will still write this surface; the release value it needs
        // is unchanged because nobody sampled it.
        impl.freeList->push(surface, releaseValue);
        delete ref;
        delete owner;
        m_LastError = "out of memory";
        return false;
    }
    impl.freeList->track(ref);

    frame->width = impl.config.width;
    frame->height = impl.config.height;
    if (impl.config.tenBit) {
        frame->format = impl.config.chroma444 ? AV_PIX_FMT_YUV444P10 : AV_PIX_FMT_YUV420P10;
    }
    else {
        frame->format = impl.config.chroma444 ? AV_PIX_FMT_YUV444P : AV_PIX_FMT_YUV420P;
    }
    // Hosts average each 2x2 quad for 4:2:0 chroma
    frame->chroma_location = AVCHROMA_LOC_CENTER;
    frame->flags |= AV_FRAME_FLAG_KEY;

    return true;
#endif
}

PyroWaveDecoder::GeometryEvent PyroWaveDecoder::takeGeometryEvent()
{
    const GeometryEvent event = m_GeometryEvent;
    m_GeometryEvent = GeometryEvent::NoChange;
    return event;
}

int PyroWaveDecoder::width() const
{
    return m_Impl ? m_Impl->config.width : 0;
}

int PyroWaveDecoder::height() const
{
    return m_Impl ? m_Impl->config.height : 0;
}

int PyroWaveDecoder::negotiatedWidth() const
{
    return m_Impl ? m_Impl->negotiatedWidth : 0;
}

int PyroWaveDecoder::negotiatedHeight() const
{
    return m_Impl ? m_Impl->negotiatedHeight : 0;
}

namespace {
// Consecutive frames whose sequence headers must agree on a new size before
// the decoder is rebuilt, so one corrupt header cannot trigger it.
constexpr unsigned kGeometryConfirmFrames = 3;
// How long to wait for the renderer to release every output surface
constexpr uint64_t kResizeBusyTimeoutMs = 3000;
}

bool PyroWaveDecoder::followGeometryChange()
{
    Impl& impl = *m_Impl;
    const PyroWaveFraming::StreamGeometry announced = impl.parsed.announcedGeometry;

    if (m_PendingGeometryFrames != 0 &&
            announced.width == m_PendingGeometry.width &&
            announced.height == m_PendingGeometry.height &&
            announced.chroma444 == m_PendingGeometry.chroma444) {
        m_PendingGeometryFrames++;
    }
    else {
        m_PendingGeometry = announced;
        m_PendingGeometryFrames = 1;
        m_ResizeBusySinceMs = 0;
    }

    // Why this size cannot be followed, if it cannot. The 14-bit header fields
    // already limit it to PyroWaveFraming::k_MaxExtent.
    std::string unsupported;
    const std::string size = std::to_string(announced.width) + "x" + std::to_string(announced.height);
    const std::string negotiated = std::to_string(impl.negotiatedWidth) + "x" + std::to_string(impl.negotiatedHeight);
    if (announced.chroma444 != impl.config.chroma444) {
        unsupported = std::string("the host sends ") + (announced.chroma444 ? "4:4:4" : "4:2:0") +
                      " but " + (impl.config.chroma444 ? "4:4:4" : "4:2:0") + " was negotiated";
    }
    else if (announced.width > impl.negotiatedWidth || announced.height > impl.negotiatedHeight) {
        unsupported = "the host sends " + size + ", larger than the negotiated " + negotiated;
    }
    else if (announced.width <= 0 || announced.height <= 0 ||
             announced.width > PyroWaveFraming::k_MaxExtent || announced.height > PyroWaveFraming::k_MaxExtent ||
             (!announced.chroma444 && ((announced.width | announced.height) & 1))) {
        unsupported = "the host sends " + size + ", which PyroWave 4:2:0 cannot decode";
    }

    if (m_PendingGeometryFrames < kGeometryConfirmFrames) {
        // m_LastError still describes the mismatch
        return false;
    }

    if (!unsupported.empty()) {
        m_LastError = unsupported;
        m_GeometryUnsupported = true;
        m_GeometryEvent = GeometryEvent::Unsupported;
        return false;
    }

    const auto result = impl.resize(announced.width, announced.height);
    if (result == Impl::ResizeResult::Busy) {
        const uint64_t nowMs = uint64_t(std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::steady_clock::now().time_since_epoch()).count()) + 1;
        if (m_ResizeBusySinceMs == 0) {
            m_ResizeBusySinceMs = nowMs;
        }
        if (nowMs - m_ResizeBusySinceMs < kResizeBusyTimeoutMs) {
            m_LastError = "waiting for the renderer to release its surfaces to switch to " + size;
            return false;
        }
        m_LastError = "the host sends " + size + " instead of the negotiated " + negotiated +
                      ", and the renderer kept its output surfaces in use";
        m_GeometryUnsupported = true;
        m_GeometryEvent = GeometryEvent::Unsupported;
        return false;
    }
    if (result == Impl::ResizeResult::Failed) {
        m_LastError = "the host sends " + size + " instead of the negotiated " + negotiated +
                      ", and the decoder could not be recreated at that size";
        m_GeometryUnsupported = true;
        m_GeometryEvent = GeometryEvent::Unsupported;
        return false;
    }

    SDL_LogWarn(SDL_LOG_CATEGORY_APPLICATION,
                "PyroWave: the host streams %s instead of the negotiated %s "
                "(host-side resolution cap such as Sunshine's max_stream_resolution); "
                "decoding at the host's size and scaling to the window",
                size.c_str(), negotiated.c_str());
    m_PendingGeometryFrames = 0;
    m_ResizeBusySinceMs = 0;
    m_GeometryEvent = GeometryEvent::Resized;
    return true;
}
