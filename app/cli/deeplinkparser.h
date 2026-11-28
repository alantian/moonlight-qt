#pragma once

#include <QStringList>

// Translates a "moonlight://" URI-scheme deeplink into the equivalent
// command-line argument list that the existing CLI parsers understand.
//
// Only the stream action is supported:
//
//   moonlight://stream?host=192.168.1.5&app=Desktop
//     -> moonlight stream -- 192.168.1.5 Desktop
//
// Values must be percent-encoded. The host must be a host name, IP address or
// UUID of an already paired host; links never pair or quit. Invalid links fall
// back to a normal start. If the argument list does not contain a deeplink,
// the original list is returned unchanged.
class DeepLinkParser
{
public:
    // Returns the schemes this build registers as URL handlers.
    static QStringList supportedSchemes();

    // Returns true if the given string looks like a deeplink we handle.
    static bool isDeepLink(const QString& arg);

    // Rewrites 'args' so that a leading deeplink argument becomes a normal CLI
    // invocation. The first element (program name) is always preserved.
    static QStringList rewriteArguments(const QStringList& args);
};
