// Minimal SDL boundary for the production SteamControllerHost bridge test.
// No event loop, HID device or network connection is started.
#pragma once
#include <cstdint>
#include <vector>

constexpr uint32_t SDL_QUIT = 0x100;
constexpr uint32_t SDL_USEREVENT = 0x8000;
constexpr int SDL_LOG_CATEGORY_APPLICATION = 0;
struct SDL_UserEvent {
    int code = 0;
    void* data1 = nullptr;
    void* data2 = nullptr;
};
struct SDL_Event {
    uint32_t type = 0;
    SDL_UserEvent user;
};
// Pushed event types, in order, for the bridge tests.
inline std::vector<uint32_t>& sdlPushedEvents() { static std::vector<uint32_t> events; return events; }
inline int SDL_PushEvent(SDL_Event* event) { sdlPushedEvents().push_back(event->type); return 1; }
inline void SDL_LogInfo(int, const char*, ...) {}
