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
// Values must be percent-encoded. The host must be the name (up to 64
// characters, spaces and non-ASCII allowed), UUID or address of an already
// paired host (e.g. host=Gaming%20PC); links never pair or quit. Invalid links are
// reported as LinkInvalid and rewritten to a normal start (the caller shows an
// error). If the argument list does not contain a deeplink, the original list
// is returned unchanged.
class DeepLinkParser
{
public:
    enum LinkKind {
        NoLink,         // no deeplink in the arguments
        LinkStream,     // well-formed moonlight://stream link
        LinkInvalid,    // malformed, unsupported action or invalid host/app
    };

    // Returns the schemes this build registers as URL handlers.
    static QStringList supportedSchemes();

    // Returns true if the given string looks like a deeplink we handle.
    static bool isDeepLink(const QString& arg);

    // Rewrites 'args' so that a leading deeplink argument becomes a normal CLI
    // invocation. The first element (program name) is always preserved.
    static QStringList rewriteArguments(const QStringList& args, LinkKind* kind = nullptr);
};
