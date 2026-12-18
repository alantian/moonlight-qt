#pragma once

// Fractional V-Sync (port of RamazanKara/nightjar@6d78d154a, nightjar_policy::vsync and
// Android FramePacingPolicy.refreshesPerFrame): with fixed-refresh V-Sync pacing on a display
// that refreshes at a whole multiple (2 to 4 times) of the stream rate, hold every frame for
// exactly that many refreshes so the cadence stays even (2-2-2 for 60 fps on 120 Hz) instead of
// a frame that arrives early cutting the previous one short (1-3 / 1-2-1 judder).
//
// Pure logic, no SDL/Qt, so the unit suite can host it (tests/fractionalvsync).

#include <cmath>
#include <cstdint>

namespace FractionalVsync {

// How far a refresh may be from a whole multiple of the stream's rate, per multiple
// (119.88 Hz for 59.94 fps still counts as 2).
constexpr double kRateToleranceHz = 0.5;
// The most refreshes a frame is ever held for.
constexpr int kMaxHeldRefreshes = 4;

// The refreshes each frame stays on screen: 2 for 60 fps on 120 Hz, 3 for 40 fps on 120 Hz,
// 4 for 60 fps on 240 Hz; 1 (no hold, stock behaviour) when the setting is off, VRR is active,
// the rates are unknown, or the refresh is not a whole multiple of the stream rate.
inline int refreshesPerFrame(double refreshHz, double fps, bool vrr, bool enabled)
{
    if (!enabled || vrr || !(refreshHz > 0) || !(fps > 0)) {
        return 1;
    }
    for (int k = 1; k <= kMaxHeldRefreshes; k++) {
        if (std::fabs(refreshHz - fps * k) <= kRateToleranceHz * k) {
            return k;
        }
    }
    return 1;
}

// Counts V-sync ticks for the fixed pacer. A frame may only be released for presentation on a
// tick at least `refreshes` ticks after the previous release; a frame that arrives later than
// its turn is released on the first tick it can make and the next turn counts from there.
class Hold
{
public:
    explicit Hold(int refreshes = 1) : m_Refreshes(refreshes < 1 ? 1 : refreshes) {}

    int refreshes() const { return m_Refreshes; }
    bool active() const { return m_Refreshes > 1; }

    // Call once per V-sync tick, before deciding whether to release a frame. Returns true if a
    // frame released on this tick would cut the previous one short (i.e. it must wait).
    bool tickAndShouldWait()
    {
        if (m_TicksSinceRelease < UINT32_MAX) {
            m_TicksSinceRelease++;
        }
        return active() && m_Released && m_TicksSinceRelease < static_cast<uint32_t>(m_Refreshes);
    }

    // A frame was released for presentation on the current tick.
    void released()
    {
        m_Released = true;
        m_TicksSinceRelease = 0;
    }

    // Forget the last release (window/display change): the next frame goes out at once.
    void reset()
    {
        m_Released = false;
        m_TicksSinceRelease = 0;
    }

private:
    int m_Refreshes;
    bool m_Released = false;
    uint32_t m_TicksSinceRelease = 0;
};

} // namespace FractionalVsync
