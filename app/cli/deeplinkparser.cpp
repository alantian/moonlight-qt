#include "deeplinkparser.h"

#include <QRegularExpression>
#include <QUrl>
#include <QUrlQuery>

#include "SDL_compat.h"

namespace {

// The host is only ever matched against the locally paired PCs (UUID, then
// name, then address; see ComputerSeeker::findPairedComputers) and passed after
// "--", never contacted as a new address. Same rule on the Android and iOS
// clients (DeepLinkParser.java, MainFrameViewController.m):
//  - a paired PC's name: 1-64 characters (code points), not only whitespace, no
//    control or formatting characters (Unicode Cc, Cf, Zl, Zp: also bidi
//    overrides, zero-width characters, BOM, U+2028/2029) and none of / \ ? # @
//    (spaces and non-ASCII letters are fine),
//  - or, for long DNS names, the address rule: starts with a letter, digit or
//    '[', then only letters, digits and . _ : % - [ ], up to 253 characters.
// The host is echoed in error dialogs, so these rules also keep a link from
// putting multi-line or reordered text into them.
bool isValidPcName(const QString& host)
{
    const auto codePoints = host.toUcs4();
    if (codePoints.isEmpty() || codePoints.size() > 64 || host.trimmed().isEmpty()) {
        return false;
    }
    for (uint c : codePoints) {
        switch (QChar::category(c)) {
        case QChar::Other_Control:
        case QChar::Other_Format:
        case QChar::Separator_Line:
        case QChar::Separator_Paragraph:
            return false;
        default:
            break;
        }
        if (c == '/' || c == '\\' || c == '?' || c == '#' || c == '@') {
            return false;
        }
    }
    return true;
}

bool isValidHost(const QString& host)
{
    static const QRegularExpression addressRe(QStringLiteral("^[A-Za-z0-9\\[][A-Za-z0-9._:%\\-\\[\\]]*$"));
    // U+FFFD: the percent-encoded value was not valid UTF-8 (QUrl substitutes it)
    if (host.isEmpty() || host.size() > 253 || host.contains(QChar::ReplacementCharacter)) {
        return false;
    }
    return isValidPcName(host) || addressRe.match(host).hasMatch();
}

// App names are free text, but reject control characters and absurd lengths
bool isValidAppName(const QString& app)
{
    if (app.isEmpty() || app.size() > 256 || app.trimmed().isEmpty()) {
        return false;
    }
    for (const QChar& c : app) {
        if (c.category() == QChar::Other_Control || c.category() == QChar::Other_Format ||
                c == QChar::LineSeparator || c == QChar::ParagraphSeparator) {
            return false;
        }
    }
    return true;
}

}

QStringList DeepLinkParser::supportedSchemes()
{
    return { "moonlight" };
}

bool DeepLinkParser::isDeepLink(const QString& arg)
{
    for (const QString& scheme : supportedSchemes()) {
        // Match "scheme:" rather than "scheme://": a link such as
        // "moonlight:stream" must still be treated as an untrusted deeplink
        // (and refused), never passed through to the CLI parsers.
        if (arg.startsWith(scheme + ":", Qt::CaseInsensitive)) {
            return true;
        }
    }
    return false;
}

QStringList DeepLinkParser::rewriteArguments(const QStringList& args, LinkKind* kind)
{
    LinkKind dummy;
    if (kind == nullptr) {
        kind = &dummy;
    }
    *kind = NoLink;

    if (args.isEmpty()) {
        return args;
    }

    // Find the first argument that is a deeplink. The OS typically passes it as
    // argv[1], but scan defensively in case other arguments precede it.
    int linkIndex = -1;
    for (int i = 1; i < args.size(); i++) {
        if (isDeepLink(args.at(i))) {
            linkIndex = i;
            break;
        }
    }

    if (linkIndex < 0) {
        return args;
    }

    // Anything that isn't a well-formed stream link falls back to a normal
    // start (reported as LinkInvalid so the caller can show an error). We intentionally drop all other arguments so a malicious or
    // malformed deeplink cannot smuggle in extra CLI options.
    const QStringList normalStart = { args.first() };
    *kind = LinkInvalid;

    const QUrl url(args.at(linkIndex), QUrl::StrictMode);
    if (!url.isValid()) {
        SDL_LogWarn(SDL_LOG_CATEGORY_APPLICATION, "Ignoring malformed deeplink");
        return normalStart;
    }

    const QString action = url.host().toLower();
    const QUrlQuery query(url);

    if (action != "stream") {
        // Pairing (and quitting a running game) is never driven by a link:
        // a web page must not be able to pair a host or end a session.
        SDL_LogWarn(SDL_LOG_CATEGORY_APPLICATION,
                    "Ignoring deeplink with unsupported action '%s'",
                    qPrintable(action.left(32)));
        return normalStart;
    }

    const QString host = query.queryItemValue("host", QUrl::FullyDecoded);
    const QString appName = query.queryItemValue("app", QUrl::FullyDecoded);
    if (!isValidHost(host) || !isValidAppName(appName)) {
        SDL_LogWarn(SDL_LOG_CATEGORY_APPLICATION,
                    "Ignoring stream deeplink with missing or invalid host/app");
        return normalStart;
    }

    // Equivalent to "moonlight stream <host> <app>". The "--" terminator makes
    // sure the values are always taken as positional arguments, never options.
    // Streaming requires an already paired host; the stream action never pairs.
    *kind = LinkStream;
    return { args.first(), "stream", "--", host, appName };
}
