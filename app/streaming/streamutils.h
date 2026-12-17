#pragma once

#include "SDL_compat.h"

#include <QSize>

class QScreen;

class StreamUtils
{
public:
    static
    Uint32 getPlatformWindowFlags();

    static
    SDL_Window* createTestWindow();

    static
    void scaleSourceToDestinationSurface(SDL_Rect* src, SDL_Rect* dst);

    static
    void screenSpaceToNormalizedDeviceCoords(SDL_FRect* rect, int viewportWidth, int viewportHeight);

    static
    void screenSpaceToNormalizedDeviceCoords(SDL_Rect* src, SDL_FRect* dst, int viewportWidth, int viewportHeight);

    static
    bool getNativeDesktopMode(int displayIndex, SDL_DisplayMode* mode, SDL_Rect* safeArea);

    // Native resolution of the display showing a Qt screen, as the Settings
    // "Native" / "Native (Excluding Notch)" entries compute it; safeArea equals
    // native unless the display has a notch. Picks the same SDL display the
    // stream window opens on. Outside macOS the SDL video subsystem must be
    // initialized. Returns false if the display is unknown.
    static
    bool getNativeModeForScreen(QScreen* screen, QSize& native, QSize& safeArea);

    static
    int getDisplayRefreshRate(SDL_Window* window);

    // Unlike getDisplayRefreshRate(), this does not guess 60 Hz.  It is used
    // to decide whether a session may enter the opt-in VRR path, where an
    // invented refresh rate would produce an invalid pacing configuration.
    static
    bool tryGetDisplayRefreshRate(SDL_Window* window, int& outHz, bool preferNativeMaximum = true);

    static bool isSteamOS();
    static bool ultraLowLatencyVrrPlatformSupported();
    static bool supportsUltraLowLatencyVrr(SDL_Window* window, int refreshHz, bool hdr = false);

    static
    bool hasFastAes();

    static
    int getDrmFdForWindow(SDL_Window* window, bool* needsClose);

    static
    int getDrmFd(bool preferRenderNode);

    static
    void enterAsyncLoggingMode();

    static
    void exitAsyncLoggingMode();
};
