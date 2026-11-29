#pragma once

#include <QString>
#include <QSslCertificate>

#include <memory>

#include "backend/nvaddress.h"

// Pushed (SDL_USEREVENT) whenever the runtime bitrate support or the applied
// bitrate changes, so the in-stream menu can redraw. Handled by Session.
#define SDL_CODE_HOST_RUNTIME_UPDATED 107

class NvComputer;
class QThread;

namespace Overlay { class OverlayManager; }

// Talks to Vibeshine's optional in-stream HTTPS endpoints from a background
// thread, so the SDL/UI thread never blocks on the network:
//  - runtime bitrate changes (GET /bitrate), gated by /api/abr/capabilities
//  - host hardware metrics (GET /api/hardware-metrics), gated by the
//    HardwareMetricsVersion=1 serverinfo field, polled only while the
//    performance overlay is visible
//
// Every feature is detected first; on stock Sunshine/GFE nothing is sent
// beyond a single capability probe when the user asks for it.
class HostRuntimeControl
{
public:
    HostRuntimeControl(NvComputer* computer, Overlay::OverlayManager& overlayManager,
                       int initialBitrateKbps);

    // Signals the worker to stop. Does not wait for an in-flight request;
    // the worker thread cleans itself up and never touches the overlay again.
    ~HostRuntimeControl();

    // Step the stream bitrate up (+1) or down (-1). Non-blocking.
    void requestBitrateStep(int direction);

    // Set an absolute stream bitrate (in-stream menu presets). Non-blocking.
    void requestBitrateKbps(int kbps);

    enum class RuntimeBitrateSupport { Unknown, Supported, Unsupported };

    // Whether the host can change the bitrate while streaming. Unknown until the
    // single /api/abr/capabilities probe has finished (see probeRuntimeBitrate()).
    RuntimeBitrateSupport runtimeBitrateSupport();

    // Starts the capability probe in the background if it hasn't run yet.
    // Non-blocking; SDL_CODE_HOST_RUNTIME_UPDATED is pushed once it is known.
    void probeRuntimeBitrate();

    // Bitrate the host last applied, and the highest one we offer (kbps)
    int currentBitrateKbps();
    int maxBitrateKbps();

    // The stream was re-established (auto-reconnect): the host restarted it at
    // the launch bitrate and the new video transport needs the metrics grace again.
    void streamRestarted(int bitrateKbps);

    // Appends the latest host metrics text (if any) to the stats overlay buffer.
    // Safe to call from any thread.
    void appendHostStats(char* output, int length);

    struct State;

private:
    std::shared_ptr<State> m_State;
    QThread* m_Thread;
};
