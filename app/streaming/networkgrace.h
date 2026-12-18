#pragma once

// "Wait through network dropouts": how long a running stream waits for a silent network (a Wi-Fi
// roam or dropout, a VPN moving to another path) before it ends. Off by default, which keeps
// moonlight-common-c's own 10 second control peer timeout. Only the client side is covered: the
// host ends the session after its own timeouts (ping_timeout; on Vibeshine also control_peer_timeout).
// Port of RamazanKara/nightjar@d6e6c7d5f (NetworkGrace.java).
namespace NetworkGrace {

// moonlight-common-c's control peer timeout. A grace period must be longer to change anything.
constexpr int k_DefaultTimeoutSeconds = 10;

// The offered choices in seconds; 0 is Off.
constexpr int k_ChoicesSeconds[] = {0, 15, 20, 30, 60};

// A stored value in seconds. Anything that is not one of the offered choices is Off.
inline int normalizeSeconds(int stored)
{
    for (int choice : k_ChoicesSeconds) {
        if (choice == stored) {
            return stored;
        }
    }
    return 0;
}

// True when the setting changes the stream at all.
inline bool enabled(int seconds)
{
    return seconds > k_DefaultTimeoutSeconds;
}

// The value for LiSetNetworkGracePeriodMs(); 0 keeps the default.
inline int nativeMilliseconds(int seconds)
{
    return enabled(seconds) ? seconds * 1000 : 0;
}

// True when a stream that ended with this code may have waited out the whole grace period first.
// The control peer timeout ends the stream with -1; a host that drops the session without a
// reason reports the same code, so the message shown for it must allow for both.
inline bool mayHaveGivenUp(int seconds, int errorCode)
{
    return enabled(seconds) && errorCode == -1;
}

}
