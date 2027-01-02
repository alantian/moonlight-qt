#pragma once

#include <QSet>
#include <stdint.h>

namespace ForwardedKeys
{
// Track the same packed key used for forced releases on focus loss. The
// capture mode can change between a press and its corresponding release.
inline bool update(QSet<uint32_t>& down, uint32_t key, bool pressed,
                   bool mediaKey, bool captureActive)
{
    if (pressed) {
        if (mediaKey && (!captureActive || down.contains(key))) {
            return false;
        }
        down.insert(key);
        return true;
    }

    const bool wasDown = down.remove(key);
    return !mediaKey || wasDown;
}
}
