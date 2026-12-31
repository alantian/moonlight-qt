// Nasty hack to avoid conflict between AVFoundation and
// libavutil both defining AVMediaType
#define AVMediaType AVMediaType_FFmpeg
#include "vt.h"
#include "pacer/pacer.h"
#include "ivrrframepresenter.h"
#include "macdisplaytiming.h"
#include "presentationclock.h"
#ifdef HAVE_PYROWAVE
#include "streaming/video/pyrowave/pyrowavemetal.h"
#include "streaming/video/pyrowave/pyrowavemetaldecoder.h"
#endif
#undef AVMediaType

#include <SDL_syswm.h>
#include <Limelight.h>
#include "streaming/session.h"
#include "streaming/streamutils.h"
#include "path.h"
#include <atomic>
#include <memory>
#include <mutex>
#include <condition_variable>
#include <chrono>

#import <Cocoa/Cocoa.h>
#import <QuartzCore/QuartzCore.h>
#import <VideoToolbox/VideoToolbox.h>
#import <AVFoundation/AVFoundation.h>
#import <dispatch/dispatch.h>
#import <Metal/Metal.h>
#import <MetalKit/MetalKit.h>

extern "C" {
    #include <libavutil/pixdesc.h>
}

#include <atomic>
#include <QtGlobal>

struct CscParams
{
    simd_half3x3 matrix;
    simd_half3 offsets;
};

struct ParamBuffer
{
    CscParams cscParams;
    simd_half2 chromaOffset;
    simd_half1 bitnessScaleFactor;
    simd_float2 lumaTexMax;
    simd_float2 chromaTexMax;
};

struct Vertex
{
    simd_float4 position;
    simd_float2 texCoord;
};

#define MAX_VIDEO_PLANES 3

class VTMetalRenderer;

// Metal's presented handlers can outlive the renderer. Their only destination
// is this shared observation state, never a renderer or a decoder surface.
struct MetalPresentationObservation {
    std::mutex lock;
    uint64_t submissionId = 0;
    PresentationClockSample timestamp;
};

static PresentationClockSample metalPresentedTime(id<MTLDrawable> drawable)
{
    const double presented = drawable.presentedTime;
    if (!std::isfinite(presented) || presented <= 0) return {};
    const uint64_t beforeUs = LiGetMicroseconds();
    const double reference = CACurrentMediaTime();
    const uint64_t afterUs = LiGetMicroseconds();
    return PresentationClockSample::translate(
        static_cast<uint64_t>(presented * 10000000.0),
        static_cast<uint64_t>(reference * 10000000.0), beforeUs, afterUs);
}

struct MetalCommandCompletion {
    std::mutex lock;
    std::condition_variable ready;
    bool complete = false;
};

struct MetalFrameResources {
    AVFrame* frame = nullptr;
    std::array<CVMetalTextureRef, MAX_VIDEO_PLANES> textures{};

    ~MetalFrameResources()
    {
        for (auto texture : textures) {
            if (texture != nullptr) CFRelease(texture);
        }
        av_frame_free(&frame);
    }
};

@interface DisplayLinkDelegate : NSObject <CAMetalDisplayLinkDelegate>

- (id)initWithRenderer:(VTMetalRenderer *)renderer generation:(uint64_t)generation;
- (void)detachRenderer;

@end

class VTMetalRenderer : public VTBaseRenderer, public IVrrFramePresenter
{
public:
    VTMetalRenderer(bool hwAccel)
        : VTBaseRenderer(RendererType::VTMetal),
          m_HwAccel(hwAccel),
          m_HwContext(nullptr),
          m_MetalLayer(nullptr),
          m_MetalDisplayLink(nullptr),
          m_DisplayLinkDelegate(nullptr),
          m_VrrEnabled(false),
          m_VrrSuspended(false),
          m_FixedVsyncEnabled(false),
          m_RendererFailed(false),
          m_PreparedDrawable(nullptr),
          m_NextSubmissionId(0),
          m_PresentationObservation(std::make_shared<MetalPresentationObservation>()),
          m_LatestUnrenderedFrame(nullptr),
          m_FrameLock(SDL_CreateMutex()),
          m_FrameReady(SDL_CreateCond()),
          m_DisplayLinkIdle(SDL_CreateCond()),
          m_DisplayLinkGeneration(0),
          m_ActiveDisplayLinkCallbacks(0),
          m_TextureCache(nullptr),
          m_CscParamsBuffer(nullptr),
          m_VideoVertexBuffer(nullptr),
          m_OverlayTextures{},
          m_OverlayLock(0),
          m_VideoPipelineState(nullptr),
          m_OverlayPipelineState(nullptr),
          m_ShaderLibrary(nullptr),
          m_CommandQueue(nullptr),
          m_SwMappingTextures{},
          m_MetalView(nullptr),
          m_LastFrameWidth(-1),
          m_LastFrameHeight(-1),
          m_LastTextureWidth(-1),
          m_LastTextureHeight(-1),
          m_LastDrawableWidth(-1),
          m_LastDrawableHeight(-1),
          m_LastCscLumaTexWidth(-1),
          m_LastCscLumaTexHeight(-1),
          m_LastCscChromaTexWidth(-1),
          m_LastCscChromaTexHeight(-1),
          m_LastMasteringDisplayColorVolume(nil),
          m_LastContentLightLevelInfo(nil)
    {
    }

    virtual ~VTMetalRenderer() override
    { @autoreleasepool {
        // CAMetalDisplayLink callbacks run on the main run loop, so a renderer that
        // created a display link must be destroyed on the main thread.
        SDL_assert(m_DisplayLinkGeneration == 0 || [NSThread isMainThread]);

        // Stop the display link and free associated state
        stopDisplayLink();
        cancelFrame();
        av_frame_free(&m_LatestUnrenderedFrame);
        SDL_DestroyCond(m_DisplayLinkIdle);
        SDL_DestroyCond(m_FrameReady);
        SDL_DestroyMutex(m_FrameLock);

        if (m_HwContext != nullptr) {
            av_buffer_unref(&m_HwContext);
        }

        if (m_CscParamsBuffer != nullptr) {
            [m_CscParamsBuffer release];
        }

        if (m_VideoVertexBuffer != nullptr) {
            [m_VideoVertexBuffer release];
        }

        if (m_VideoPipelineState != nullptr) {
            [m_VideoPipelineState release];
        }

        for (int i = 0; i < Overlay::OverlayMax; i++) {
            if (m_OverlayTextures[i] != nullptr) {
                [m_OverlayTextures[i] release];
            }
        }

        for (int i = 0; i < MAX_VIDEO_PLANES; i++) {
            if (m_SwMappingTextures[i] != nullptr) {
                [m_SwMappingTextures[i] release];
            }
        }

        if (m_OverlayPipelineState != nullptr) {
            [m_OverlayPipelineState release];
        }

        if (m_ShaderLibrary != nullptr) {
            [m_ShaderLibrary release];
        }

        if (m_CommandQueue != nullptr) {
            [m_CommandQueue release];
        }

        if (m_TextureCache != nullptr) {
            CFRelease(m_TextureCache);
        }

        [m_LastMasteringDisplayColorVolume release];
        [m_LastContentLightLevelInfo release];

        if (m_MetalView != nullptr) {
            SDL_Metal_DestroyView(m_MetalView);
        }
    }}

    bool getFrameTextureDimensions(AVFrame* frame,
                                   int& lumaWidth, int& lumaHeight,
                                   int& chromaWidth, int& chromaHeight)
    {
        if (frame->width <= 0 || frame->height <= 0) {
            return false;
        }

        if (frame->format == AV_PIX_FMT_VIDEOTOOLBOX) {
            CVPixelBufferRef pixBuf = (CVPixelBufferRef)frame->data[3];
            if (!pixBuf || CVPixelBufferGetPlaneCount(pixBuf) != 2) {
                return false;
            }

            lumaWidth = (int)CVPixelBufferGetWidthOfPlane(pixBuf, 0);
            lumaHeight = (int)CVPixelBufferGetHeightOfPlane(pixBuf, 0);
            chromaWidth = (int)CVPixelBufferGetWidthOfPlane(pixBuf, 1);
            chromaHeight = (int)CVPixelBufferGetHeightOfPlane(pixBuf, 1);
        }
        else {
            const AVPixFmtDescriptor* formatDesc = av_pix_fmt_desc_get((AVPixelFormat)frame->format);
            if (!formatDesc) {
                SDL_assert(formatDesc);
                return false;
            }

            lumaWidth = frame->width;
            lumaHeight = frame->height;
            chromaWidth = AV_CEIL_RSHIFT(frame->width, formatDesc->log2_chroma_w);
            chromaHeight = AV_CEIL_RSHIFT(frame->height, formatDesc->log2_chroma_h);
        }

        return lumaWidth > 0 && lumaHeight > 0 && chromaWidth > 0 && chromaHeight > 0;
    }

    bool updateVideoRegionSizeForFrame(AVFrame* frame, int drawableWidth, int drawableHeight)
    {
        int textureWidth, textureHeight, chromaWidth, chromaHeight;
        if (!getFrameTextureDimensions(frame, textureWidth, textureHeight, chromaWidth, chromaHeight)) {
            return false;
        }

        // Check if anything has changed since the last vertex buffer upload
        if (m_VideoVertexBuffer &&
                frame->width == m_LastFrameWidth && frame->height == m_LastFrameHeight &&
                textureWidth == m_LastTextureWidth && textureHeight == m_LastTextureHeight &&
                drawableWidth == m_LastDrawableWidth && drawableHeight == m_LastDrawableHeight) {
            // Nothing to do
            return true;
        }

        // Determine the correct scaled size for the video region
        SDL_Rect src, dst;
        src.x = src.y = 0;
        src.w = frame->width;
        src.h = frame->height;
        dst.x = dst.y = 0;
        dst.w = drawableWidth;
        dst.h = drawableHeight;
        StreamUtils::scaleSourceToDestinationSurface(&src, &dst);

        // Convert screen space to normalized device coordinates
        SDL_FRect renderRect;
        StreamUtils::screenSpaceToNormalizedDeviceCoords(&dst, &renderRect, drawableWidth, drawableHeight);

        // Don't sample from the alignment padding area
        float uMax = qMin(1.0f, (float)frame->width / textureWidth);
        float vMax = qMin(1.0f, (float)frame->height / textureHeight);

        Vertex verts[] =
        {
            { { renderRect.x, renderRect.y, 0.0f, 1.0f }, { 0.0f, vMax } },
            { { renderRect.x, renderRect.y+renderRect.h, 0.0f, 1.0f }, { 0.0f, 0.0f } },
            { { renderRect.x+renderRect.w, renderRect.y, 0.0f, 1.0f }, { uMax, vMax } },
            { { renderRect.x+renderRect.w, renderRect.y+renderRect.h, 0.0f, 1.0f }, { uMax, 0.0f } },
        };

        [m_VideoVertexBuffer release];
        auto bufferOptions = MTLCPUCacheModeWriteCombined | MTLResourceStorageModeManaged;
        m_VideoVertexBuffer = [m_MetalLayer.device newBufferWithBytes:verts length:sizeof(verts) options:bufferOptions];
        if (!m_VideoVertexBuffer) {
            SDL_LogError(SDL_LOG_CATEGORY_APPLICATION,
                         "Failed to create video vertex buffer");
            return false;
        }

        m_LastFrameWidth = frame->width;
        m_LastFrameHeight = frame->height;
        m_LastTextureWidth = textureWidth;
        m_LastTextureHeight = textureHeight;
        m_LastDrawableWidth = drawableWidth;
        m_LastDrawableHeight = drawableHeight;

        return true;
    }

    int getFramePlaneCount(AVFrame* frame)
    {
        if (frame->format == AV_PIX_FMT_VIDEOTOOLBOX) {
            return CVPixelBufferGetPlaneCount((CVPixelBufferRef)frame->data[3]);
        }
        else {
            return av_pix_fmt_count_planes((AVPixelFormat)frame->format);
        }
    }

    float getBitnessScaleFactor(AVFrame* frame)
    {
        const AVPixFmtDescriptor* formatDesc = av_pix_fmt_desc_get(getFrameSwPixelFormat(frame));
        if (!formatDesc) {
            // This shouldn't be possible but handle it anyway
            SDL_assert(formatDesc);
            return 1.0f;
        }

        // This assumes plane 0 is exclusively the Y component
        SDL_assert(formatDesc->comp[0].step == 1 || formatDesc->comp[0].step == 2);
        uint32_t texMax = (1u << (formatDesc->comp[0].step * 8)) - 1;
        uint32_t sigMax = ((1u << formatDesc->comp[0].depth) - 1) << formatDesc->comp[0].shift;
        return (float)texMax / (float)sigMax;
    }

    bool updateColorSpaceForFrame(AVFrame* frame)
    {
        int lumaTexWidth, lumaTexHeight, chromaTexWidth, chromaTexHeight;
        if (!getFrameTextureDimensions(frame, lumaTexWidth, lumaTexHeight, chromaTexWidth, chromaTexHeight)) {
            return false;
        }

        NSData* mdcv = nil;
        NSData* clli = nil;
        if (frame->color_trc == AVCOL_TRC_SMPTE2084) {
            if (frame->format == AV_PIX_FMT_VIDEOTOOLBOX) {
                CVPixelBufferRef pixBuf = reinterpret_cast<CVPixelBufferRef>(frame->data[3]);
                mdcv = [(NSData*)CVBufferCopyAttachment(pixBuf, kCVImageBufferMasteringDisplayColorVolumeKey, nullptr) autorelease];
                clli = [(NSData*)CVBufferCopyAttachment(pixBuf, kCVImageBufferContentLightLevelInfoKey, nullptr) autorelease];
            }
            if (!mdcv) {
                mdcv = (__bridge NSData*)m_MasteringDisplayColorVolume;
            }
            if (!clli) {
                clli = (__bridge NSData*)m_ContentLightLevelInfo;
            }
        }

        bool edrMetadataChanged =
            (mdcv != m_LastMasteringDisplayColorVolume && ![mdcv isEqual:m_LastMasteringDisplayColorVolume]) ||
            (clli != m_LastContentLightLevelInfo && ![clli isEqual:m_LastContentLightLevelInfo]);

        if (!hasFrameFormatChanged(frame) && !edrMetadataChanged &&
                m_CscParamsBuffer && m_VideoPipelineState && m_OverlayPipelineState &&
                lumaTexWidth == m_LastCscLumaTexWidth && lumaTexHeight == m_LastCscLumaTexHeight &&
                chromaTexWidth == m_LastCscChromaTexWidth && chromaTexHeight == m_LastCscChromaTexHeight) {
            return true;
        }

        int colorspace = getFrameColorspace(frame);
        CGColorSpaceRef newColorSpace;
        ParamBuffer paramBuffer;

        // Stop the display link before changing the Metal layer
        stopDisplayLink();

        [CATransaction begin];
        [CATransaction setDisableActions:YES];

        switch (colorspace) {
        case COLORSPACE_REC_709:
            m_MetalLayer.colorspace = newColorSpace = CGColorSpaceCreateWithName(kCGColorSpaceITUR_709);
            m_MetalLayer.pixelFormat = MTLPixelFormatBGRA8Unorm;
            break;
        case COLORSPACE_REC_2020:
            m_MetalLayer.pixelFormat = MTLPixelFormatBGR10A2Unorm;
            if (frame->color_trc == AVCOL_TRC_SMPTE2084) {
                // https://developer.apple.com/documentation/metal/hdr_content/using_color_spaces_to_display_hdr_content
                m_MetalLayer.colorspace = newColorSpace = CGColorSpaceCreateWithName(kCGColorSpaceITUR_2100_PQ);
            }
            else {
                m_MetalLayer.colorspace = newColorSpace = CGColorSpaceCreateWithName(kCGColorSpaceITUR_2020);
            }
            break;
        default:
        case COLORSPACE_REC_601:
            m_MetalLayer.colorspace = newColorSpace = CGColorSpaceCreateWithName(kCGColorSpaceSRGB);
            m_MetalLayer.pixelFormat = MTLPixelFormatBGRA8Unorm;
            break;
        }

        std::array<float, 9> cscMatrix;
        std::array<float, 3> yuvOffsets;
        std::array<float, 2> chromaOffset;
        getFramePremultipliedCscConstants(frame, cscMatrix, yuvOffsets);
        getFrameChromaCositingOffsets(frame, chromaOffset);

        paramBuffer.cscParams.matrix = simd_matrix(simd_make_half3(cscMatrix[0], cscMatrix[3], cscMatrix[6]),
                                                   simd_make_half3(cscMatrix[1], cscMatrix[4], cscMatrix[7]),
                                                   simd_make_half3(cscMatrix[2], cscMatrix[5], cscMatrix[8]));
        paramBuffer.cscParams.offsets = simd_make_half3(yuvOffsets[0],
                                                        yuvOffsets[1],
                                                        yuvOffsets[2]);
        paramBuffer.chromaOffset = simd_make_half2(chromaOffset[0],
                                                   chromaOffset[1]);

        // Set the EDR metadata for HDR10 to enable OS tonemapping.
        // Prefer frame-synchronized bitstream metadata over async host metadata,
        // and fall back to Apple's system defaults when nil.
        if (frame->color_trc == AVCOL_TRC_SMPTE2084) {
            m_MetalLayer.EDRMetadata = [CAEDRMetadata HDR10MetadataWithDisplayInfo:mdcv
                                                                       contentInfo:clli
                                                                opticalOutputScale:203.0];
        }
        else {
            m_MetalLayer.EDRMetadata = nullptr;
        }

        [CATransaction commit];

        [mdcv retain];
        [m_LastMasteringDisplayColorVolume release];
        m_LastMasteringDisplayColorVolume = mdcv;

        [clli retain];
        [m_LastContentLightLevelInfo release];
        m_LastContentLightLevelInfo = clli;

        paramBuffer.bitnessScaleFactor = getBitnessScaleFactor(frame);

        const AVPixFmtDescriptor* formatDesc = av_pix_fmt_desc_get(getFrameSwPixelFormat(frame));
        SDL_assert(formatDesc);
        int chromaFrameWidth = formatDesc ? AV_CEIL_RSHIFT(frame->width, formatDesc->log2_chroma_w) : frame->width;
        int chromaFrameHeight = formatDesc ? AV_CEIL_RSHIFT(frame->height, formatDesc->log2_chroma_h) : frame->height;

        // Clamp texture coordinates to the last valid texel center when padded
        // so linear filtering and chroma cositing offsets don't sample alignment padding
        paramBuffer.lumaTexMax = simd_make_float2(
            frame->width < lumaTexWidth ? ((float)frame->width - 0.5f) / lumaTexWidth : 1.0f,
            frame->height < lumaTexHeight ? ((float)frame->height - 0.5f) / lumaTexHeight : 1.0f);
        paramBuffer.chromaTexMax = simd_make_float2(
            chromaFrameWidth < chromaTexWidth ? ((float)chromaFrameWidth - 0.5f) / chromaTexWidth : 1.0f,
            chromaFrameHeight < chromaTexHeight ? ((float)chromaFrameHeight - 0.5f) / chromaTexHeight : 1.0f);

        // The CAMetalLayer retains the CGColorSpace
        CGColorSpaceRelease(newColorSpace);

        // Create the new colorspace parameter buffer for our fragment shader
        [m_CscParamsBuffer release];
        auto bufferOptions = MTLCPUCacheModeWriteCombined | MTLResourceStorageModeManaged;
        m_CscParamsBuffer = [m_MetalLayer.device newBufferWithBytes:(void*)&paramBuffer length:sizeof(paramBuffer) options:bufferOptions];
        if (!m_CscParamsBuffer) {
            SDL_LogError(SDL_LOG_CATEGORY_APPLICATION,
                         "Failed to create CSC parameters buffer");
            return false;
        }

        int planes = getFramePlaneCount(frame);
        SDL_assert(planes == 2 || planes == 3);

        MTLRenderPipelineDescriptor *pipelineDesc = [[MTLRenderPipelineDescriptor new] autorelease];
        pipelineDesc.vertexFunction = [[m_ShaderLibrary newFunctionWithName:@"vs_draw"] autorelease];
        pipelineDesc.fragmentFunction = [[m_ShaderLibrary newFunctionWithName:planes == 2 ? @"ps_draw_biplanar" : @"ps_draw_triplanar"] autorelease];
        pipelineDesc.colorAttachments[0].pixelFormat = m_MetalLayer.pixelFormat;
        [m_VideoPipelineState release];
        m_VideoPipelineState = [m_MetalLayer.device newRenderPipelineStateWithDescriptor:pipelineDesc error:nullptr];
        if (!m_VideoPipelineState) {
            SDL_LogError(SDL_LOG_CATEGORY_APPLICATION,
                         "Failed to create video pipeline state");
            return false;
        }

        pipelineDesc = [[MTLRenderPipelineDescriptor new] autorelease];
        pipelineDesc.vertexFunction = [[m_ShaderLibrary newFunctionWithName:@"vs_draw"] autorelease];
        pipelineDesc.fragmentFunction = [[m_ShaderLibrary newFunctionWithName:@"ps_draw_rgb"] autorelease];
        pipelineDesc.colorAttachments[0].pixelFormat = m_MetalLayer.pixelFormat;
        pipelineDesc.colorAttachments[0].blendingEnabled = YES;
        pipelineDesc.colorAttachments[0].rgbBlendOperation = MTLBlendOperationAdd;
        pipelineDesc.colorAttachments[0].alphaBlendOperation = MTLBlendOperationAdd;
        pipelineDesc.colorAttachments[0].sourceRGBBlendFactor = MTLBlendFactorSourceAlpha;
        pipelineDesc.colorAttachments[0].sourceAlphaBlendFactor = MTLBlendFactorSourceAlpha;
        pipelineDesc.colorAttachments[0].destinationRGBBlendFactor = MTLBlendFactorOneMinusSourceAlpha;
        pipelineDesc.colorAttachments[0].destinationAlphaBlendFactor = MTLBlendFactorOneMinusSourceAlpha;
        [m_OverlayPipelineState release];
        m_OverlayPipelineState = [m_MetalLayer.device newRenderPipelineStateWithDescriptor:pipelineDesc error:nullptr];
        if (!m_OverlayPipelineState) {
            SDL_LogError(SDL_LOG_CATEGORY_APPLICATION,
                         "Failed to create overlay pipeline state");
            return false;
        }

        m_LastCscLumaTexWidth = lumaTexWidth;
        m_LastCscLumaTexHeight = lumaTexHeight;
        m_LastCscChromaTexWidth = chromaTexWidth;
        m_LastCscChromaTexHeight = chromaTexHeight;
        return true;
    }

    id<MTLTexture> mapPlaneForSoftwareFrame(AVFrame* frame, int planeIndex)
    {
        const AVPixFmtDescriptor* formatDesc = av_pix_fmt_desc_get((AVPixelFormat)frame->format);
        if (!formatDesc) {
            // This shouldn't be possible but handle it anyway
            SDL_assert(formatDesc);
            return nil;
        }

        SDL_assert(planeIndex < MAX_VIDEO_PLANES);

        NSUInteger planeWidth = planeIndex ? AV_CEIL_RSHIFT(frame->width, formatDesc->log2_chroma_w) : frame->width;
        NSUInteger planeHeight = planeIndex ? AV_CEIL_RSHIFT(frame->height, formatDesc->log2_chroma_h) : frame->height;

        bool isBiplanarChroma = planeIndex == 1 && av_pix_fmt_count_planes((AVPixelFormat)frame->format) == 2;
        MTLPixelFormat metalFormat;
        if (formatDesc->comp[planeIndex].step == (isBiplanarChroma ? 2 : 1)) {
            metalFormat = isBiplanarChroma ? MTLPixelFormatRG8Unorm : MTLPixelFormatR8Unorm;
        }
        else if (formatDesc->comp[planeIndex].step == (isBiplanarChroma ? 4 : 2)) {
            metalFormat = isBiplanarChroma ? MTLPixelFormatRG16Unorm : MTLPixelFormatR16Unorm;
        }
        else {
            SDL_LogError(SDL_LOG_CATEGORY_APPLICATION,
                         "Unhandled plane step: %d (plane: %d)",
                         formatDesc->comp[planeIndex].step,
                         planeIndex);
            SDL_assert(false);
            return nil;
        }

        // Recreate the texture if the plane size or format changes
        if (m_SwMappingTextures[planeIndex] && (m_SwMappingTextures[planeIndex].width != planeWidth ||
                                                m_SwMappingTextures[planeIndex].height != planeHeight ||
                                                m_SwMappingTextures[planeIndex].pixelFormat != metalFormat)) {
            [m_SwMappingTextures[planeIndex] release];
            m_SwMappingTextures[planeIndex] = nil;
        }

        if (!m_SwMappingTextures[planeIndex]) {
            auto texDesc = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:metalFormat
                                                                              width:planeWidth
                                                                             height:planeHeight
                                                                          mipmapped:NO];
            texDesc.cpuCacheMode = MTLCPUCacheModeWriteCombined;
            texDesc.storageMode = MTLStorageModeManaged;
            texDesc.usage = MTLTextureUsageShaderRead;

            m_SwMappingTextures[planeIndex] = [m_MetalLayer.device newTextureWithDescriptor:texDesc];
            if (!m_SwMappingTextures[planeIndex]) {
                SDL_LogError(SDL_LOG_CATEGORY_APPLICATION,
                             "Failed to allocate software frame texture");
                return nil;
            }
        }

        [m_SwMappingTextures[planeIndex] replaceRegion:MTLRegionMake2D(0, 0, planeWidth, planeHeight)
                                           mipmapLevel:0
                                             withBytes:frame->data[planeIndex]
                                           bytesPerRow:frame->linesize[planeIndex]];

        return m_SwMappingTextures[planeIndex];
    }

    bool createTexturesFromFrame(AVFrame* frame, std::array<CVMetalTextureRef, MAX_VIDEO_PLANES>& cvMetalTextures)
    {
        SDL_assert(frame->format == AV_PIX_FMT_VIDEOTOOLBOX);

        CVPixelBufferRef pixBuf = reinterpret_cast<CVPixelBufferRef>(frame->data[3]);
        size_t planes = getFramePlaneCount(frame);
        if (planes != 2) {
            SDL_LogError(SDL_LOG_CATEGORY_APPLICATION,
                         "Unsupported VideoToolbox plane count %zu for pixel format: %x",
                         planes,
                         CVPixelBufferGetPixelFormatType(pixBuf));
            return false;
        }

        // Create Metal textures for the planes of the CVPixelBuffer
        for (size_t i = 0; i < planes; i++) {
            MTLPixelFormat fmt;

            switch (CVPixelBufferGetPixelFormatType(pixBuf)) {
            case kCVPixelFormatType_420YpCbCr8BiPlanarVideoRange:
            case kCVPixelFormatType_444YpCbCr8BiPlanarVideoRange:
            case kCVPixelFormatType_420YpCbCr8BiPlanarFullRange:
            case kCVPixelFormatType_444YpCbCr8BiPlanarFullRange:
                fmt = (i == 0) ? MTLPixelFormatR8Unorm : MTLPixelFormatRG8Unorm;
                break;

            case kCVPixelFormatType_420YpCbCr10BiPlanarFullRange:
            case kCVPixelFormatType_444YpCbCr10BiPlanarFullRange:
            case kCVPixelFormatType_420YpCbCr10BiPlanarVideoRange:
            case kCVPixelFormatType_444YpCbCr10BiPlanarVideoRange:
                fmt = (i == 0) ? MTLPixelFormatR16Unorm : MTLPixelFormatRG16Unorm;
                break;

            default:
                SDL_LogError(SDL_LOG_CATEGORY_APPLICATION,
                             "Unknown pixel format: %x",
                             CVPixelBufferGetPixelFormatType(pixBuf));
                return false;
            }

            CVReturn err = CVMetalTextureCacheCreateTextureFromImage(kCFAllocatorDefault, m_TextureCache, pixBuf, nullptr, fmt,
                                                                     CVPixelBufferGetWidthOfPlane(pixBuf, i),
                                                                     CVPixelBufferGetHeightOfPlane(pixBuf, i),
                                                                     i,
                                                                     &cvMetalTextures[i]);
            if (err != kCVReturnSuccess) {
                for (size_t j = 0; j < i; j++) {
                    CFRelease(cvMetalTextures[j]);
                    cvMetalTextures[j] = nullptr;
                }
                SDL_LogError(SDL_LOG_CATEGORY_APPLICATION,
                             "CVMetalTextureCacheCreateTextureFromImage() failed: %d",
                             err);
                return false;
            }
        }

        return true;
    }

    bool testRenderFrame(AVFrame *frame) override
    { @autoreleasepool {
        if (frame->format == AV_PIX_FMT_VIDEOTOOLBOX) {
            std::array<CVMetalTextureRef, MAX_VIDEO_PLANES> cvMetalTextures;
            size_t planes = getFramePlaneCount(frame);
            SDL_assert(planes <= MAX_VIDEO_PLANES);

            // Test that we can actually create Metal textures from the CVPixelBufferRef
            if (!createTexturesFromFrame(frame, cvMetalTextures)) {
                return false;
            }

            for (size_t i = 0; i < planes; i++) {
                CFRelease(cvMetalTextures[i]);
            }
        }
        else {
            // Mapping software frames should always work
        }

        return true;
    }}

    // The returned command buffer retains every bound Metal resource. Imported
    // CoreVideo texture-cache references are released only after GPU completion.
    id<MTLCommandBuffer> encodeFrameIntoDrawable(AVFrame* frame, id<CAMetalDrawable> drawable)
    {
        auto resources = std::make_shared<MetalFrameResources>();
        resources->frame = av_frame_clone(frame);
        if (resources->frame == nullptr) {
            return nullptr;
        }
        auto& cvMetalTextures = resources->textures;
        id<MTLTexture> texture = drawable.texture;
        if (!texture.width || !texture.height) return nullptr;
        if (!updateVideoRegionSizeForFrame(frame, (int)texture.width, (int)texture.height)) {
            SDL_Event event = {};
            event.type = SDL_RENDER_DEVICE_RESET;
            SDL_PushEvent(&event);
            return nullptr;
        }
        size_t planes = getFramePlaneCount(frame);
        SDL_assert(planes <= MAX_VIDEO_PLANES);

        if (frame->format == AV_PIX_FMT_VIDEOTOOLBOX) {
            if (!createTexturesFromFrame(frame, cvMetalTextures)) {
                return nullptr;
            }
        }
        // Prepare a render pass to render into the next drawable
        auto renderPassDescriptor = [MTLRenderPassDescriptor renderPassDescriptor];
        renderPassDescriptor.colorAttachments[0].texture = texture;
        renderPassDescriptor.colorAttachments[0].loadAction = MTLLoadActionClear;
        renderPassDescriptor.colorAttachments[0].clearColor = MTLClearColorMake(0.0, 0.0, 0.0, 0.0);
        renderPassDescriptor.colorAttachments[0].storeAction = MTLStoreActionStore;
        auto commandBuffer = [m_CommandQueue commandBuffer];
        auto renderEncoder = [commandBuffer renderCommandEncoderWithDescriptor:renderPassDescriptor];
        if (renderEncoder == nullptr) {
            return nullptr;
        }

        // Bind textures and buffers then draw the video region
        [renderEncoder setRenderPipelineState:m_VideoPipelineState];
        if (frame->format == AV_PIX_FMT_VIDEOTOOLBOX) {
            for (size_t i = 0; i < planes; i++) {
                [renderEncoder setFragmentTexture:CVMetalTextureGetTexture(cvMetalTextures[i]) atIndex:i];
            }
        }
        else {
#ifdef HAVE_PYROWAVE
            // Natively decoded frames were committed on m_CommandQueue before
            // this command buffer, which Metal therefore orders after them.
            void* sharedTextures[MAX_VIDEO_PLANES]{};
            const bool nativePyroWave = PyroWaveMetalDecoder::frameTextures(frame, sharedTextures);
            const bool sharedPyroWave = nativePyroWave || (m_PyroWavePool && m_PyroWavePool->ownsFrame(frame));
            if (sharedPyroWave && !nativePyroWave && !m_PyroWavePool->mapFrame(frame, sharedTextures)) {
                [renderEncoder endEncoding];
                return nullptr;
            }
#endif
            for (size_t i = 0; i < planes; i++) {
                id<MTLTexture> texture;
#ifdef HAVE_PYROWAVE
                if (sharedPyroWave) texture = (id<MTLTexture>)sharedTextures[i];
                else
#endif
                    texture = mapPlaneForSoftwareFrame(frame, i);
                if (texture == nullptr) {
                    [renderEncoder endEncoding];
                    return nullptr;
                }
                [renderEncoder setFragmentTexture:texture atIndex:i];
            }
        }
        [renderEncoder setFragmentBuffer:m_CscParamsBuffer offset:0 atIndex:0];
        [renderEncoder setVertexBuffer:m_VideoVertexBuffer offset:0 atIndex:0];
        [renderEncoder drawPrimitives:MTLPrimitiveTypeTriangleStrip vertexStart:0 vertexCount:4];

        // Now draw any overlays that are enabled
        for (int i = 0; i < Overlay::OverlayMax; i++) {
            id<MTLTexture> overlayTexture = nullptr;

            // Try to acquire a reference on the overlay texture
            SDL_AtomicLock(&m_OverlayLock);
            overlayTexture = [m_OverlayTextures[i] retain];
            SDL_AtomicUnlock(&m_OverlayLock);

            if (overlayTexture) {
                SDL_FRect renderRect = {};
                if (i == Overlay::OverlayStatusUpdate) {
                    // Bottom Left
                    renderRect.x = 0;
                    renderRect.y = SDL_min(0, m_LastDrawableHeight - (int)overlayTexture.height);
                }
                else if (i == Overlay::OverlayDebug) {
                    // Top left
                    renderRect.x = 0;
                    renderRect.y = m_LastDrawableHeight - (int)overlayTexture.height;
                }
                else {
                    SDL_assert(false);
                    [overlayTexture release];
                    continue;
                }

                renderRect.w = overlayTexture.width;
                renderRect.h = overlayTexture.height;

                // Convert screen space to normalized device coordinates
                StreamUtils::screenSpaceToNormalizedDeviceCoords(&renderRect, m_LastDrawableWidth, m_LastDrawableHeight);

                Vertex verts[] =
                {
                    { { renderRect.x, renderRect.y, 0.0f, 1.0f }, { 0.0f, 1.0f } },
                    { { renderRect.x, renderRect.y+renderRect.h, 0.0f, 1.0f }, { 0.0f, 0} },
                    { { renderRect.x+renderRect.w, renderRect.y, 0.0f, 1.0f }, { 1.0f, 1.0f} },
                    { { renderRect.x+renderRect.w, renderRect.y+renderRect.h, 0.0f, 1.0f }, { 1.0f, 0} },
                };

                [renderEncoder setRenderPipelineState:m_OverlayPipelineState];
                [renderEncoder setFragmentTexture:overlayTexture atIndex:0];
                [renderEncoder setVertexBytes:verts length:sizeof(verts) atIndex:0];
                [renderEncoder drawPrimitives:MTLPrimitiveTypeTriangleStrip vertexStart:0 vertexCount:SDL_arraysize(verts)];

                [overlayTexture release];
            }
        }

        [renderEncoder endEncoding];

        // Keep the decoder surface alive even if the bounded readiness wait
        // fails and recovery destroys the renderer before GPU completion.
        [commandBuffer addCompletedHandler:^(id<MTLCommandBuffer>) {
            (void)resources;
        }];
        return commandBuffer;
    }

    // Caller frees frame after we return
    void renderFrameIntoDrawable(AVFrame* frame, id<CAMetalDrawable> drawable,
                                 const CapturePresentObserver& observer)
    { @autoreleasepool {
        auto commandBuffer = encodeFrameIntoDrawable(frame, drawable);
        if (commandBuffer == nullptr) {
            return;
        }

        VrrPresentFeedback submission;
        if (observer) {
            const uint64_t submissionId = ++m_NextSubmissionId;
            const auto callback = observer;
            [drawable addPresentedHandler:^(id<MTLDrawable> presentedDrawable) {
                const auto timestamp = metalPresentedTime(presentedDrawable);
                if (!timestamp.timeUs) return;
                VrrPresentFeedback display;
                display.nativeBackendValid = true;
                display.nativeBackend = VrrNativePresentationBackend::Metal;
                display.latchSampleValid = true;
                display.latchSubmissionId = submissionId;
                display.latchTimeKind = Vrr13::PresentationTimeKind::DisplayEvent;
                display.latchTimeUs = timestamp.timeUs;
                display.presentationUncertaintyUs = timestamp.uncertaintyUs;
                callback(display);
            }];
            submission.nativeBackendValid = true;
            submission.nativeBackend = VrrNativePresentationBackend::Metal;
            submission.presented = submission.submissionIdValid = submission.submissionTimeValid = true;
            submission.submissionId = submissionId;
            submission.submissionTimeUs = LiGetMicroseconds();
        }

        // Queue the native presentation. Publish its identity before commit
        // allows the presented handler to run.
        [commandBuffer presentDrawable:drawable];
        if (observer) observer(submission);
        [commandBuffer commit];

        // Wait for the command buffer to complete and free our CVMetalTextureCache references
        [commandBuffer waitUntilCompleted];
    }}

    IVrrFramePresenter* getVrrFramePresenter() override
    {
        return this;
    }

    QString getCalibrationIdentity() override
    {
        return m_CalibrationIdentity;
    }

#ifdef HAVE_PYROWAVE
    void* getPyroWaveMetalCommandQueue() override
    {
        if (m_CommandQueue == nullptr) {
            return nullptr;
        }
        if (!m_PyroWaveNativeChecked) {
            m_PyroWaveNativeChecked = true;
            // PYROWAVE_MOLTENVK=1 keeps the MoltenVK decoder for comparison
            if (PyroWaveMetalDecoder::moltenVkRequested()) {
                SDL_LogInfo(SDL_LOG_CATEGORY_APPLICATION,
                            "PyroWave: PYROWAVE_MOLTENVK=1, decoding through MoltenVK");
            }
            else if (PyroWaveMetalDecoder::isDeviceSupported((void*)m_CommandQueue.device)) {
                m_PyroWaveNative = true;
            }
            else {
                SDL_LogInfo(SDL_LOG_CATEGORY_APPLICATION,
                            "PyroWave: %s cannot run the native Metal decoder; decoding through MoltenVK",
                            m_CommandQueue.device.name.UTF8String);
            }
        }
        return m_PyroWaveNative ? (void*)m_CommandQueue : nullptr;
    }

    IPyroWaveVulkanPool* getPyroWaveVulkanPool() override
    {
        if (!m_PyroWavePool) {
            auto pool = std::make_unique<PyroWaveMetalPool>();
            if (!pool->initialize((void*)m_CommandQueue.device)) {
                return nullptr;
            }
            m_PyroWavePool = std::move(pool);
        }
        return m_PyroWavePool.get();
    }

    uint64_t waitForDecode(AVFrame* frame) override
    {
        if (PyroWaveMetalDecoder::isMetalFrame(frame)) {
            // Presents are ordered after the decode on the GPU; waiting here
            // reports the decode's readiness and catches a failed decode.
            if (PyroWaveMetalDecoder::waitForFrame(frame, 0) == PyroWaveMetalDecoder::WaitResult::Complete) {
                return 0; // Already complete; do not manufacture a completion time.
            }
            const auto beforeUs = LiGetMicroseconds();
            const auto result = PyroWaveMetalDecoder::waitForFrame(frame, 50000000);
            if (result != PyroWaveMetalDecoder::WaitResult::Complete) {
                SDL_LogError(SDL_LOG_CATEGORY_APPLICATION,
                             "Metal PyroWave decode %s",
                             result == PyroWaveMetalDecoder::WaitResult::Timeout ?
                                 "did not complete within 50 ms" : "failed on the GPU");
                SDL_Event event{};
                event.type = SDL_RENDER_DEVICE_RESET;
                SDL_PushEvent(&event);
                m_RendererFailed = true;
                return 0;
            }
            return LiGetMicroseconds() - beforeUs;
        }
        if (!m_PyroWavePool || !m_PyroWavePool->ownsFrame(frame)) {
            return 0;
        }
        if (m_PyroWavePool->waitForFrame(frame, 0) == VK_SUCCESS) {
            return 0; // Already complete; do not manufacture a completion time.
        }
        const auto beforeUs = LiGetMicroseconds();
        const auto result = m_PyroWavePool->waitForFrame(frame, 50000000);
        if (result != VK_SUCCESS) {
            SDL_LogError(SDL_LOG_CATEGORY_APPLICATION,
                         "Metal PyroWave decode did not complete within 50 ms: %d", result);
            SDL_Event event{};
            event.type = SDL_RENDER_DEVICE_RESET;
            SDL_PushEvent(&event);
            m_RendererFailed = true;
            return 0;
        }
        return LiGetMicroseconds() - beforeUs;
    }
#endif

    VrrFallbackReason checkSupport() const override
    {
        if (!m_VrrEnabled || m_RendererFailed || m_MetalLayer == nullptr ||
                !m_DisplayTiming.nativeFullscreen ||
                !m_DisplayTiming.supportsVariableRefresh()) {
            return VrrFallbackReason::AdaptivePresentationUnavailable;
        }
        return VrrFallbackReason::NoFallback;
    }

    bool supportsUltraLowLatencyVrr() const override
    {
        return checkSupport() == VrrFallbackReason::NoFallback &&
            m_DisplayTiming.supportsExternalVariableRefreshRate(static_cast<int>(m_FrameRateRange.preferred));
    }

    bool probeUltraLowLatencyVrr() const override
    { @autoreleasepool {
        if (!m_DisplayTiming.nativeFullscreen ||
                !m_DisplayTiming.supportsExternalVariableRefreshRate(static_cast<int>(m_FrameRateRange.preferred)) ||
                m_CommandQueue == nullptr || m_MetalView != nullptr) {
            return false;
        }

        // The decoder probe checked the selected Metal device and video format
        // without creating a view. Verify a drawable on the actual stream window.
        SDL_MetalView view = SDL_Metal_CreateView(m_Window);
        if (view == nullptr) {
            return false;
        }
        CAMetalLayer* layer = (CAMetalLayer*)SDL_Metal_GetLayer(view);
        layer.device = m_CommandQueue.device;
        layer.displaySyncEnabled = YES;
        layer.allowsNextDrawableTimeout = YES;
        bool supported;
        @autoreleasepool {
            id<CAMetalDrawable> drawable = [layer nextDrawable];
            supported = [drawable respondsToSelector:@selector(presentAfterMinimumDuration:)];
        }
        SDL_Metal_DestroyView(view);
        return supported;
    }}

    bool canLatchAdaptivePresent() const override
    {
        // Every VRR drawable is synchronized and requests at least one native
        // minimum refresh interval. This is permanent native protection rather
        // than a per-frame switch of the layer or presentation path.
        return checkSupport() == VrrFallbackReason::NoFallback;
    }

    VrrPrepareResult prepareFrame(AVFrame* frame, uint64_t) override
    { @autoreleasepool {
        cancelFrame();
        VrrPrepareResult result;
        if (m_VrrSuspended || checkSupport() != VrrFallbackReason::NoFallback) {
            return result;
        }
        const uint64_t beforeUpdate = LiGetMicroseconds();
        // setHdrMode() replaces the HDR metadata that updateColorSpaceForFrame()
        // reads, under the render lock on the main thread. Fixed pacing calls
        // renderFrame() under that lock; take it here for the VRR worker too.
        acquireRenderLock();
        const bool colorSpaceUpdated = updateColorSpaceForFrame(frame);
        releaseRenderLock();
        int drawableWidth, drawableHeight;
        SDL_Metal_GetDrawableSize(m_Window, &drawableWidth, &drawableHeight);
        if (drawableWidth <= 0 || drawableHeight <= 0) return result;
        if (!colorSpaceUpdated || !updateVideoRegionSizeForFrame(frame, drawableWidth, drawableHeight)) {
            SDL_Event event{};
            event.type = SDL_RENDER_DEVICE_RESET;
            SDL_PushEvent(&event);
            return result;
        }
        const uint64_t beforeAcquire = LiGetMicroseconds();
        id<CAMetalDrawable> drawable = [m_MetalLayer nextDrawable];
        const uint64_t afterAcquire = LiGetMicroseconds();
        if (drawable == nullptr) {
            return result;
        }
        auto commandBuffer = encodeFrameIntoDrawable(frame, drawable);
        if (commandBuffer == nullptr) {
            return result;
        }
        const uint64_t beforeFlush = LiGetMicroseconds();
        auto completion = std::make_shared<MetalCommandCompletion>();
        [commandBuffer addCompletedHandler:^(id<MTLCommandBuffer>) {
            {
                std::lock_guard<std::mutex> guard(completion->lock);
                completion->complete = true;
            }
            completion->ready.notify_one();
        }];
        [commandBuffer commit];
        const uint64_t afterFlush = LiGetMicroseconds();
        result.feedback.gpuReadyAttempted = true;
        result.feedback.gpuReadyWaitStartUs = afterFlush;
        {
            std::unique_lock<std::mutex> guard(completion->lock);
            completion->ready.wait_for(guard, std::chrono::milliseconds(50),
                                      [&] { return completion->complete; });
        }
        const uint64_t readyUs = LiGetMicroseconds();
        result.feedback.gpuReadyPollStartUs = afterFlush;
        result.feedback.gpuReadyPollEndUs = readyUs;
        result.feedback.gpuReadyWaitResultValid = true;
        const auto status = commandBuffer.status;
        result.feedback.gpuReadyWaitResult = status == MTLCommandBufferStatusCompleted ?
            0 : (status == MTLCommandBufferStatusError ? 2 : 1);
        result.feedback.gpuReadyTimeUs = readyUs;
        m_PreparedFeedback = result.feedback;
        if (status != MTLCommandBufferStatusCompleted) {
            SDL_LogError(SDL_LOG_CATEGORY_APPLICATION,
                         "Metal VRR render failed or exceeded 50 ms: status %ld (%s)",
                         (long)status,
                         commandBuffer.error.localizedDescription.UTF8String ?: "no native error");
            SDL_Event event{};
            event.type = SDL_RENDER_DEVICE_RESET;
            SDL_PushEvent(&event);
            m_RendererFailed = true;
            return result;
        }
        result.feedback.gpuReadyTimingValid = true;
        result.feedback.gpuReadyTimeUs = readyUs;
        // Completing the render before the target hold releases the decoder's
        // source pool safely, and cancellation can drop the drawable outright.
        m_PreparedDrawable = [drawable retain];
        m_PreparedFeedback = result.feedback;
        result.prepared = true;
        result.sourceFrameReusable = true;
        result.timingValid = true;
        result.acquireUs = afterAcquire - beforeAcquire;
        result.renderUs = beforeAcquire - beforeUpdate + beforeFlush - afterAcquire + readyUs - afterFlush;
        result.flushUs = afterFlush - beforeFlush;
        return result;
    }}

    VrrPresentFeedback presentAdaptive(const VrrPresentRequest&) override
    { @autoreleasepool {
        if (m_PreparedDrawable == nullptr || m_VrrSuspended ||
                checkSupport() != VrrFallbackReason::NoFallback) {
            return cancelFrame();
        }
        VrrPresentFeedback feedback = m_PreparedFeedback;
        const uint64_t submissionId = ++m_NextSubmissionId;
        auto observation = m_PresentationObservation;
        [m_PreparedDrawable addPresentedHandler:^(id<MTLDrawable> drawable) {
            const auto timestamp = metalPresentedTime(drawable);
            if (timestamp.timeUs == 0) {
                return;
            }
            std::lock_guard<std::mutex> guard(observation->lock);
            if (submissionId > observation->submissionId) {
                observation->submissionId = submissionId;
                observation->timestamp = timestamp;
            }
        }];
        feedback.nativeBackendValid = true;
        feedback.nativeBackend = VrrNativePresentationBackend::Metal;
        feedback.nativePresentTimingValid = true;
        feedback.nativePresentStartUs = LiGetMicroseconds();
        feedback.submissionTimeValid = true;
        feedback.submissionTimeUs = feedback.nativePresentStartUs;
        [m_PreparedDrawable presentAfterMinimumDuration:m_DisplayTiming.minimumRefreshInterval];
        feedback.nativePresentEndUs = LiGetMicroseconds();
        feedback.nativePresentResultValid = true;
        feedback.nativePresentResult = 0; // Metal's presentation method returns void.
        feedback.presented = true;
        feedback.submissionIdValid = true;
        feedback.submissionId = submissionId;
        {
            std::lock_guard<std::mutex> guard(observation->lock);
            if (observation->timestamp.timeUs != 0) {
                feedback.latchSampleValid = true;
                feedback.latchSubmissionId = observation->submissionId;
                feedback.latchTimeKind = Vrr13::PresentationTimeKind::DisplayEvent;
                feedback.latchTimeUs = observation->timestamp.timeUs;
                feedback.presentationUncertaintyUs = observation->timestamp.uncertaintyUs;
            }
        }
        [m_PreparedDrawable release];
        m_PreparedDrawable = nullptr;
        m_PreparedFeedback = {};
        return feedback;
    }}

    VrrPresentFeedback cancelFrame() override
    {
        [m_PreparedDrawable release];
        m_PreparedDrawable = nullptr;
        VrrPresentFeedback feedback = m_PreparedFeedback;
        m_PreparedFeedback = {};
        feedback.cancelled = true;
        return feedback;
    }

    void setSuspended(bool suspended) override
    {
        m_VrrSuspended = suspended;
        if (suspended) cancelFrame();
    }

    bool restoreFixedPresentation(VrrFallbackReason) override
    {
        cancelFrame();
        m_VrrEnabled = false;
        m_MetalLayer.displaySyncEnabled = m_FixedVsyncEnabled;
        m_MetalLayer.maximumDrawableCount = 3;
        return true;
    }

    // Caller frees frame after we return
    void renderFrame(AVFrame* frame) override
    {
        renderFrameWithCaptureTiming(frame, {});
    }

    void renderFrameWithCaptureTiming(AVFrame* frame, const CapturePresentObserver& observer) override
    { @autoreleasepool {
#ifdef HAVE_PYROWAVE
        waitForDecode(frame);
#endif
        if (m_RendererFailed) return;
        int drawableWidth, drawableHeight;
        SDL_Metal_GetDrawableSize(m_Window, &drawableWidth, &drawableHeight);
        if (drawableWidth <= 0 || drawableHeight <= 0) {
            return;
        }

        // Handle changes to the frame's colorspace from last time we rendered
        if (!updateColorSpaceForFrame(frame)) {
            // Trigger the main thread to recreate the decoder
            SDL_Event event;
            event.type = SDL_RENDER_DEVICE_RESET;
            SDL_PushEvent(&event);
            return;
        }

        // Start the display link if necessary
        if (startDisplayLink()) {
            // Move the buffers into a new AVFrame
            AVFrame* newFrame = av_frame_alloc();
            if (!newFrame) return;
            av_frame_move_ref(newFrame, frame);

            // Replace any existing unrendered frame with this new one
            // and signal the CAMetalDisplayLink callback
            AVFrame* oldFrame = nullptr;
            SDL_LockMutex(m_FrameLock);
            if (m_LatestUnrenderedFrame != nullptr) {
                oldFrame = m_LatestUnrenderedFrame;
            }
            m_LatestUnrenderedFrame = newFrame;
            m_LatestCaptureObserver = observer;
            SDL_UnlockMutex(m_FrameLock);
            SDL_CondSignal(m_FrameReady);

            av_frame_free(&oldFrame);
        }
        else {
            // Render to the next drawable right now when CAMetalDisplayLink is not in use
            id<CAMetalDrawable> drawable = [m_MetalLayer nextDrawable];
            if (drawable == nullptr) {
                return;
            }

            renderFrameIntoDrawable(frame, drawable, observer);
        }
    }}

    id<MTLDevice> getMetalDevice() {
        if (qgetenv("VT_FORCE_METAL") == "0") {
            SDL_LogInfo(SDL_LOG_CATEGORY_APPLICATION,
                        "Avoiding Metal renderer due to VT_FORCE_METAL=0 override.");
            return nullptr;
        }

        NSArray<id<MTLDevice>> *devices = [MTLCopyAllDevices() autorelease];
        if (devices.count == 0) {
            SDL_LogError(SDL_LOG_CATEGORY_APPLICATION,
                         "No Metal device found!");
            return nullptr;
        }

        // First, try to find a low power (Intel) or unified memory (Apple Silicon) GPU
        for (id<MTLDevice> device in devices) {
            if (device.isLowPower || device.hasUnifiedMemory) {
                return device;
            }
        }

        // Next, we'll just try to pick something internal to the system
        for (id<MTLDevice> device in devices) {
            if (!device.isRemovable) {
                return device;
            }
        }

        // Use the system-default device
        return [MTLCreateSystemDefaultDevice() autorelease];
    }

    virtual bool initialize(PDECODER_PARAMETERS params) override
    { @autoreleasepool {
        int err;

        m_Window = params->window;
        m_VrrEnabled = params->enableVrr && params->enableVsync && !params->testOnly;
        m_FixedVsyncEnabled = params->enableVsync;
        m_DisplayTiming = queryMacDisplayTiming(m_Window);
        m_FrameRateRange = CAFrameRateRangeMake(params->frameRate, params->frameRate, params->frameRate);

        id<MTLDevice> device = getMetalDevice();
        if (!device) {
            m_InitFailureReason = InitFailureReason::NoSoftwareSupport;
            return false;
        }

        SDL_LogInfo(SDL_LOG_CATEGORY_APPLICATION,
                    "Selected Metal device: %s",
                    device.name.UTF8String);

        // Snapshot Cocoa/CoreGraphics display identity during initialization.
        // The worker can then persist readiness history without touching a
        // window or NSScreen from its background thread.
        if (m_DisplayTiming.displayId != 0) {
            CFUUIDRef displayUuid = CGDisplayCreateUUIDFromDisplayID(m_DisplayTiming.displayId);
            if (displayUuid != nullptr) {
                CFStringRef identifier = CFUUIDCreateString(kCFAllocatorDefault, displayUuid);
                m_CalibrationIdentity = QString("metal:%1:display:%2:min-ns:%3:max-ns:%4:granularity-ns:%5")
                    .arg(static_cast<qulonglong>(device.registryID))
                    .arg(QString::fromNSString((NSString*)identifier))
                    .arg(std::llround(m_DisplayTiming.minimumRefreshInterval * 1000000000))
                    .arg(std::llround(m_DisplayTiming.maximumRefreshInterval * 1000000000))
                    .arg(std::llround(m_DisplayTiming.displayUpdateGranularity * 1000000000));
                CFRelease(identifier);
                CFRelease(displayUuid);
            }
        }

        if (m_HwAccel) {
            if (!checkDecoderCapabilities(device, params)) {
                return false;
            }

            err = av_hwdevice_ctx_create(&m_HwContext,
                                         AV_HWDEVICE_TYPE_VIDEOTOOLBOX,
                                         nullptr,
                                         nullptr,
                                         0);
            if (err < 0) {
                SDL_LogWarn(SDL_LOG_CATEGORY_APPLICATION,
                            "av_hwdevice_ctx_create() failed for VT decoder: %d",
                            err);
                m_InitFailureReason = InitFailureReason::NoSoftwareSupport;
                return false;
            }
        }

        // Create the Metal texture cache for our CVPixelBuffers
        NSDictionary *textureAttributes = @{
            // NB: kCVMetalTextureUsage is documented as if it's a key used in the
            // cacheAttributes dictionary, but it is actually for textureAttributes
            // (as confirmed by Metal Validation failures for incorrect usages).
            (__bridge NSString *)kCVMetalTextureUsage: @(MTLTextureUsageShaderRead)
        };

        err = CVMetalTextureCacheCreate(kCFAllocatorDefault,
                                        nullptr,
                                        device,
                                        (__bridge CFDictionaryRef)textureAttributes,
                                        &m_TextureCache);

        if (err != kCVReturnSuccess) {
            SDL_LogError(SDL_LOG_CATEGORY_APPLICATION,
                         "CVMetalTextureCacheCreate() failed: %d",
                         err);
            return false;
        }

        // Compile our shaders
        QString shaderSource = QString::fromUtf8(Path::readDataFile("vt_renderer.metal"));
        m_ShaderLibrary = [device newLibraryWithSource:shaderSource.toNSString() options:nullptr error:nullptr];
        if (!m_ShaderLibrary) {
            SDL_LogError(SDL_LOG_CATEGORY_APPLICATION,
                         "Failed to compile shaders");
            return false;
        }

        // Create a command queue for submission
        m_CommandQueue = [device newCommandQueue];

        // Add the Metal view to the window if we're not in test-only mode
        //
        // NB: Test-only renderers may be created on a non-main thread, so
        // we don't want to touch the view hierarchy in that context.
        if (!params->testOnly) {
            m_MetalView = SDL_Metal_CreateView(params->window);
            if (!m_MetalView) {
                SDL_LogError(SDL_LOG_CATEGORY_APPLICATION,
                             "SDL_Metal_CreateView() failed: %s",
                             SDL_GetError());
                return false;
            }

            m_MetalLayer = (CAMetalLayer*)SDL_Metal_GetLayer(m_MetalView);

            // Choose a device
            m_MetalLayer.device = device;

            // Allow EDR content if we're streaming in a 10-bit format
            m_MetalLayer.wantsExtendedDynamicRangeContent = !!(params->videoFormat & VIDEO_FORMAT_MASK_10BIT);

            // Allow tearing if V-Sync is off (also requires direct display path)
            m_MetalLayer.displaySyncEnabled = m_VrrEnabled || params->enableVsync;
            m_MetalLayer.opaque = YES;
            if (m_VrrEnabled) {
                // A synchronized layer can retain both the displayed drawable
                // and the submitted successor. Keep a third slot available for
                // early preparation; two slots make nextDrawable wait for the
                // compositor and turn that backpressure into missed VRR targets.
                // The worker still prepares only one frame at a time and owns
                // the submission deadline, so this is no extra playout queue.
                m_MetalLayer.maximumDrawableCount = 3;
                m_MetalLayer.allowsNextDrawableTimeout = YES;
                SDL_LogInfo(SDL_LOG_CATEGORY_APPLICATION,
                            "Metal VRR layer: %.0fx%.0f pixels, bounds %.0fx%.0f, %lu drawables, transaction %d",
                            m_MetalLayer.drawableSize.width, m_MetalLayer.drawableSize.height,
                            m_MetalLayer.bounds.size.width, m_MetalLayer.bounds.size.height,
                            (unsigned long)m_MetalLayer.maximumDrawableCount, m_MetalLayer.presentsWithTransaction);
                SDL_LogInfo(SDL_LOG_CATEGORY_APPLICATION,
                            "Metal VRR display: maximum %d Hz, interval %.3f-%.3f ms, granularity %.3f ms",
                            m_DisplayTiming.maximumFramesPerSecond,
                            m_DisplayTiming.minimumRefreshInterval * 1000,
                            m_DisplayTiming.maximumRefreshInterval * 1000,
                            m_DisplayTiming.displayUpdateGranularity * 1000);
                const bool lowPower = NSProcessInfo.processInfo.lowPowerModeEnabled;
                SDL_LogInfo(SDL_LOG_CATEGORY_APPLICATION, "Metal VRR power state: low power %d", lowPower);
                if (lowPower) {
                    SDL_LogWarn(SDL_LOG_CATEGORY_APPLICATION,
                                "Low Power Mode may limit adaptive presentation despite the advertised display refresh range");
                }
            }
        }

        return true;
    }}

    virtual void notifyOverlayUpdated(Overlay::OverlayType type) override
    { @autoreleasepool {
        SDL_Surface* newSurface = Session::get()->getOverlayManager().getUpdatedOverlaySurface(type);
        bool overlayEnabled = Session::get()->getOverlayManager().isOverlayEnabled(type);
        if (newSurface == nullptr && overlayEnabled) {
            // The overlay is enabled and there is no new surface. Leave the old texture alone.
            return;
        }

        SDL_AtomicLock(&m_OverlayLock);
        auto oldTexture = m_OverlayTextures[type];
        m_OverlayTextures[type] = nullptr;
        SDL_AtomicUnlock(&m_OverlayLock);

        [oldTexture release];

        // If the overlay is disabled, we're done
        if (!overlayEnabled) {
            SDL_FreeSurface(newSurface);
            return;
        }

        // Create a texture to hold our pixel data
        SDL_assert(!SDL_MUSTLOCK(newSurface));
        SDL_assert(newSurface->format->format == SDL_PIXELFORMAT_ARGB8888);
        auto texDesc = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatBGRA8Unorm
                                                                          width:newSurface->w
                                                                         height:newSurface->h
                                                                      mipmapped:NO];
        texDesc.cpuCacheMode = MTLCPUCacheModeWriteCombined;
        texDesc.storageMode = MTLStorageModeManaged;
        texDesc.usage = MTLTextureUsageShaderRead;
        auto newTexture = [m_MetalLayer.device newTextureWithDescriptor:texDesc];

        // Load the pixel data into the new texture
        [newTexture replaceRegion:MTLRegionMake2D(0, 0, newSurface->w, newSurface->h)
                      mipmapLevel:0
                        withBytes:newSurface->pixels
                      bytesPerRow:newSurface->pitch];

        // The surface is no longer required
        SDL_FreeSurface(newSurface);
        newSurface = nullptr;

        SDL_AtomicLock(&m_OverlayLock);
        m_OverlayTextures[type] = newTexture;
        SDL_AtomicUnlock(&m_OverlayLock);
    }}

    virtual bool prepareDecoderContext(AVCodecContext* context, AVDictionary**) override
    {
        if (m_HwAccel) {
            context->hw_device_ctx = av_buffer_ref(m_HwContext);
        }

        SDL_LogInfo(SDL_LOG_CATEGORY_APPLICATION,
                    "Using Metal renderer with %s decoding",
                    m_HwAccel ? "hardware" : "software");

        return true;
    }

    bool startDisplayLink()
    {
        if (m_VrrEnabled) {
            return false; // The shared VRR worker owns cadence and drawable presentation.
        }
        if (@available(macOS 14, *)) {
            if (m_MetalDisplayLink != nullptr) {
                return true;
            }
            if (!m_MetalLayer.displaySyncEnabled || !isAppleSilicon()) {
                return false;
            }

            uint64_t generation = m_DisplayLinkGeneration + 1;
            DisplayLinkDelegate* delegate = [[DisplayLinkDelegate alloc] initWithRenderer:this generation:generation];
            CAMetalDisplayLink* displayLink = [[CAMetalDisplayLink alloc] initWithMetalLayer:m_MetalLayer];
            if (delegate == nullptr || displayLink == nullptr) {
                [displayLink release];
                [delegate release];
                return false;
            }

            displayLink.preferredFrameLatency = 1.0f;
            displayLink.preferredFrameRateRange = m_FrameRateRange;
            displayLink.delegate = delegate;

            SDL_LockMutex(m_FrameLock);
            m_DisplayLinkGeneration = generation;
            SDL_UnlockMutex(m_FrameLock);

            m_DisplayLinkDelegate = delegate;
            m_MetalDisplayLink = displayLink;
            [m_MetalDisplayLink addToRunLoop:[NSRunLoop mainRunLoop] forMode:NSRunLoopCommonModes];
            return true;
        }

        return false;
    }

    void stopDisplayLink()
    {
        if (@available(macOS 14, *)) {
            if (m_MetalDisplayLink == nullptr) {
                return;
            }

            // Invalidate the current generation and wake any waiting callback,
            // then detach the delegate and wait for any in-flight callback to
            // finish before invalidating the display link or mutating renderer
            // resources.
            SDL_LockMutex(m_FrameLock);
            m_DisplayLinkGeneration++;
            AVFrame* oldFrame = m_LatestUnrenderedFrame;
            m_LatestUnrenderedFrame = nullptr;
            m_LatestCaptureObserver = {};
            SDL_CondBroadcast(m_FrameReady);
            SDL_UnlockMutex(m_FrameLock);

            [m_DisplayLinkDelegate detachRenderer];

            SDL_LockMutex(m_FrameLock);
            while (m_ActiveDisplayLinkCallbacks > 0) {
                SDL_CondWait(m_DisplayLinkIdle, m_FrameLock);
            }
            SDL_UnlockMutex(m_FrameLock);

            m_MetalDisplayLink.delegate = nil;
            [m_MetalDisplayLink invalidate];
            [m_MetalDisplayLink release];
            m_MetalDisplayLink = nullptr;

            [m_DisplayLinkDelegate release];
            m_DisplayLinkDelegate = nullptr;

            av_frame_free(&oldFrame);
        }
    }

    int getDecoderColorspace() override
    {
        // macOS seems to handle Rec 601 best
        return COLORSPACE_REC_601;
    }

    int getDecoderCapabilities() override
    {
        return CAPABILITY_REFERENCE_FRAME_INVALIDATION_HEVC |
               CAPABILITY_REFERENCE_FRAME_INVALIDATION_AV1;
    }

    int getRendererAttributes() override
    {
        // Metal supports HDR output
        return RENDERER_ATTRIBUTE_HDR_SUPPORT;
    }

    bool isPixelFormatSupported(int videoFormat, AVPixelFormat pixelFormat) override
    {
        if (m_HwAccel) {
            return pixelFormat == AV_PIX_FMT_VIDEOTOOLBOX;
        }
        else {
            if (pixelFormat == AV_PIX_FMT_VIDEOTOOLBOX) {
                // VideoToolbox frames are always supported
                return true;
            }
            else {
                // Otherwise it's supported if we can map it
                const int expectedPixelDepth = (videoFormat & VIDEO_FORMAT_MASK_10BIT) ? 10 : 8;
                const int expectedLog2ChromaW = (videoFormat & VIDEO_FORMAT_MASK_YUV444) ? 0 : 1;
                const int expectedLog2ChromaH = (videoFormat & VIDEO_FORMAT_MASK_YUV444) ? 0 : 1;

                const AVPixFmtDescriptor* formatDesc = av_pix_fmt_desc_get(pixelFormat);
                if (!formatDesc) {
                    // This shouldn't be possible but handle it anyway
                    SDL_assert(formatDesc);
                    return false;
                }

                int planes = av_pix_fmt_count_planes(pixelFormat);
                return (planes == 2 || planes == 3) &&
                       !(formatDesc->flags & (AV_PIX_FMT_FLAG_BE | AV_PIX_FMT_FLAG_RGB)) &&
                       (planes != 2 || formatDesc->comp[1].offset < formatDesc->comp[2].offset) &&
                       formatDesc->comp[0].depth == expectedPixelDepth &&
                       formatDesc->log2_chroma_w == expectedLog2ChromaW &&
                       formatDesc->log2_chroma_h == expectedLog2ChromaH;
            }
        }
    }

    bool notifyWindowChanged(PWINDOW_STATE_CHANGE_INFO info) override
    {
        if (m_VrrEnabled && (info->stateChangeFlags & WINDOW_STATE_CHANGE_SIZE)) {
            const auto timing = queryMacDisplayTiming(m_Window);
            // Native Spaces exit and rate-range changes may arrive as size
            // events. Keep eligibility and persisted readiness in one epoch.
            if (!timing.nativeFullscreen || !timing.hasValidTiming() ||
                    timing.maximumFramesPerSecond != m_DisplayTiming.maximumFramesPerSecond ||
                    timing.displayId != m_DisplayTiming.displayId ||
                    std::abs(timing.minimumRefreshInterval - m_DisplayTiming.minimumRefreshInterval) > 1e-9 ||
                    std::abs(timing.maximumRefreshInterval - m_DisplayTiming.maximumRefreshInterval) > 1e-9 ||
                    std::abs(timing.displayUpdateGranularity - m_DisplayTiming.displayUpdateGranularity) > 1e-9) {
                return false;
            }
        }
        if (m_VrrEnabled && (info->stateChangeFlags & WINDOW_STATE_CHANGE_DISPLAY)) {
            // Recreate on any display change, even if the new screen has the
            // same maximum Hz. Its variable range and drawable epoch may differ.
            return false;
        }
        auto unhandledStateFlags = info->stateChangeFlags;

        // We can always handle size changes
        unhandledStateFlags &= ~WINDOW_STATE_CHANGE_SIZE;

        // We can handle monitor changes
        unhandledStateFlags &= ~WINDOW_STATE_CHANGE_DISPLAY;

        // If nothing is left, we handled everything
        return unhandledStateFlags == 0;
    }

    API_AVAILABLE(macos(14.0))
    void renderLatestFrameOnDrawable(uint64_t generation, CAMetalDisplayLinkUpdate* update)
    {
        // Determine how long we can wait depending on how long our CAMetalDisplayLink
        // says we have until the next frame needs to be rendered. We will wait up to
        // half the per-frame interval for a new frame to become available.
        int waitTimeMs = ((update.targetTimestamp - CACurrentMediaTime()) * 1000) / 2;
        if (waitTimeMs < 0) {
            return;
        }

        SDL_LockMutex(m_FrameLock);
        if (generation != m_DisplayLinkGeneration) {
            SDL_UnlockMutex(m_FrameLock);
            return;
        }

        m_ActiveDisplayLinkCallbacks++;

        // Wait for a new frame to be ready
        if (m_LatestUnrenderedFrame == nullptr && waitTimeMs > 0) {
            SDL_CondWaitTimeout(m_FrameReady, m_FrameLock, waitTimeMs);
        }

        bool hasFrame = (generation == m_DisplayLinkGeneration && m_LatestUnrenderedFrame != nullptr);
        SDL_UnlockMutex(m_FrameLock);

        if (hasFrame) {
            @autoreleasepool {
                id<CAMetalDrawable> drawable = update.drawable;
                id<MTLTexture> texture = drawable.texture;
                if (texture.width > 0 && texture.height > 0) {
                    AVFrame* frame = nullptr;
                    CapturePresentObserver observer;
                    SDL_LockMutex(m_FrameLock);
                    if (generation == m_DisplayLinkGeneration && m_LatestUnrenderedFrame != nullptr) {
                        frame = m_LatestUnrenderedFrame;
                        m_LatestUnrenderedFrame = nullptr;
                        observer = std::move(m_LatestCaptureObserver);
                    }
                    SDL_UnlockMutex(m_FrameLock);

                    if (frame != nullptr) {
                        renderFrameIntoDrawable(frame, drawable, observer);
                        av_frame_free(&frame);
                    }
                }
            }
        }

        SDL_LockMutex(m_FrameLock);
        m_ActiveDisplayLinkCallbacks--;
        if (m_ActiveDisplayLinkCallbacks == 0) {
            SDL_CondBroadcast(m_DisplayLinkIdle);
        }
        SDL_UnlockMutex(m_FrameLock);
    }

private:
    bool m_HwAccel;
    SDL_Window* m_Window = nullptr;
    AVBufferRef* m_HwContext;
    CAMetalLayer* m_MetalLayer;
    CAMetalDisplayLink* m_MetalDisplayLink API_AVAILABLE(macos(14.0));
    DisplayLinkDelegate* m_DisplayLinkDelegate API_AVAILABLE(macos(14.0));
    bool m_VrrEnabled;
    bool m_VrrSuspended;
    bool m_FixedVsyncEnabled;
    bool m_RendererFailed;
    QString m_CalibrationIdentity;
    MacDisplayTiming m_DisplayTiming;
    id<CAMetalDrawable> m_PreparedDrawable;
    VrrPresentFeedback m_PreparedFeedback;
    std::atomic<uint64_t> m_NextSubmissionId;
    std::shared_ptr<MetalPresentationObservation> m_PresentationObservation;
    CAFrameRateRange m_FrameRateRange;
    AVFrame* m_LatestUnrenderedFrame;
    CapturePresentObserver m_LatestCaptureObserver;
    SDL_mutex* m_FrameLock;
    SDL_cond* m_FrameReady;
    SDL_cond* m_DisplayLinkIdle;
    uint64_t m_DisplayLinkGeneration;
    int m_ActiveDisplayLinkCallbacks;
    CVMetalTextureCacheRef m_TextureCache;
    id<MTLBuffer> m_CscParamsBuffer;
    id<MTLBuffer> m_VideoVertexBuffer;
    id<MTLTexture> m_OverlayTextures[Overlay::OverlayMax];
    SDL_SpinLock m_OverlayLock;
    id<MTLRenderPipelineState> m_VideoPipelineState;
    id<MTLRenderPipelineState> m_OverlayPipelineState;
    id<MTLLibrary> m_ShaderLibrary;
    id<MTLCommandQueue> m_CommandQueue;
    id<MTLTexture> m_SwMappingTextures[MAX_VIDEO_PLANES];
#ifdef HAVE_PYROWAVE
    std::unique_ptr<PyroWaveMetalPool> m_PyroWavePool;
    bool m_PyroWaveNativeChecked = false;
    bool m_PyroWaveNative = false;
#endif
    SDL_MetalView m_MetalView;
    int m_LastFrameWidth;
    int m_LastFrameHeight;
    int m_LastTextureWidth;
    int m_LastTextureHeight;
    int m_LastDrawableWidth;
    int m_LastDrawableHeight;
    int m_LastCscLumaTexWidth;
    int m_LastCscLumaTexHeight;
    int m_LastCscChromaTexWidth;
    int m_LastCscChromaTexHeight;
    NSData* m_LastMasteringDisplayColorVolume;
    NSData* m_LastContentLightLevelInfo;
};

@implementation DisplayLinkDelegate {
    std::atomic<VTMetalRenderer*> _renderer;
    uint64_t _generation;
}

- (id)initWithRenderer:(VTMetalRenderer *)renderer generation:(uint64_t)generation {
    self = [super init];
    if (self) {
        _renderer.store(renderer, std::memory_order_relaxed);
        _generation = generation;
    }
    return self;
}

- (void)detachRenderer {
    _renderer.store(nullptr, std::memory_order_release);
}

- (void)metalDisplayLink:(CAMetalDisplayLink *)link
             needsUpdate:(CAMetalDisplayLinkUpdate *)update API_AVAILABLE(macos(14.0)) {
    Q_UNUSED(link);
    VTMetalRenderer* renderer = _renderer.load(std::memory_order_acquire);
    if (renderer != nullptr) {
        renderer->renderLatestFrameOnDrawable(_generation, update);
    }
}

@end

IFFmpegRenderer* VTMetalRendererFactory::createRenderer(bool hwAccel) {
    return new VTMetalRenderer(hwAccel);
}
