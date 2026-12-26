// SPDX-License-Identifier: GPL-3.0-or-later
// The client's operating system as a value, so the platform rules of the Steam Controller (2026)
// driver live in its SDL- and Qt-free part and tests/steamcontroller runs every platform's rule
// on whatever machine builds it.
#pragma once

namespace SteamController {

enum class ClientPlatform { Windows, MacOS, Linux, Other };

constexpr ClientPlatform buildPlatform()
{
#if defined(_WIN32)
    return ClientPlatform::Windows;
#elif defined(__APPLE__)
    return ClientPlatform::MacOS;
#elif defined(__linux__)
    return ClientPlatform::Linux;
#else
    return ClientPlatform::Other;
#endif
}

} // namespace SteamController
