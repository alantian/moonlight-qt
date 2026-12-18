// Host/app rules of moonlight://stream links. The host vectors are shared with the
// Android (DeepLinkParserTest.java) and iOS clients: same rule, same results.
#include "cli/deeplinkparser.h"

#include <cstdio>

static int failures = 0;

static void expectHost(const char* encodedHost, const QString& decoded, bool valid)
{
    const QString link = QStringLiteral("moonlight://stream?host=%1&app=Desktop").arg(QString::fromUtf8(encodedHost));
    DeepLinkParser::LinkKind kind;
    const QStringList out = DeepLinkParser::rewriteArguments({ "moonlight", link }, &kind);
    bool ok;
    if (valid) {
        ok = kind == DeepLinkParser::LinkStream &&
             out == QStringList({ "moonlight", "stream", "--", decoded, "Desktop" });
    }
    else {
        ok = kind == DeepLinkParser::LinkInvalid && out == QStringList({ "moonlight" });
    }
    std::printf("%s host=%.48s (expected %s)\n", ok ? "PASS" : "FAIL", encodedHost, valid ? "valid" : "invalid");
    if (!ok) {
        failures++;
    }
}

int main()
{
    const QString max64(64, QLatin1Char('a'));
    const QString longDns = QString(60, QLatin1Char('a')) + "." + QString(60, QLatin1Char('b')) + ".example.com";

    // Addresses and UUIDs (the old rule) still work
    expectHost("192.168.1.5", "192.168.1.5", true);
    expectHost("%5Bfe80%3A%3A1%25eth0%5D", "[fe80::1%eth0]", true);
    expectHost("gaming-pc", "gaming-pc", true);
    expectHost("0123ABCD-4567-89ab-cdef-0123456789AB", "0123ABCD-4567-89ab-cdef-0123456789AB", true);
    expectHost(longDns.toUtf8().constData(), longDns, true);   // > 64 but a DNS name

    // PC names: spaces, non-ASCII, punctuation
    expectHost("Gaming%20PC", "Gaming PC", true);
    expectHost("Gaming%C2%A0PC", QString::fromUtf8("Gaming\xC2\xA0" "PC"), true);
    expectHost("B%C3%BCro", QString::fromUtf8("B\xC3\xBC" "ro"), true);
    expectHost("%E5%AE%A2%E5%BB%B3", QString::fromUtf8("\xE5\xAE\xA2\xE5\xBB\xB3"), true);
    expectHost("Tom's%20PC%20(2)", "Tom's PC (2)", true);
    expectHost("-leading-dash", "-leading-dash", true);       // passed after "--"
    expectHost(max64.toUtf8().constData(), max64, true);
    // 64 code points, 128 UTF-16 units (U+1F3AE)
    {
        QString emoji;
        QByteArray enc;
        for (int i = 0; i < 64; i++) {
            emoji += QString::fromUtf8("\xF0\x9F\x8E\xAE");
            enc += "%F0%9F%8E%AE";
        }
        expectHost(enc.constData(), emoji, true);
        expectHost((enc + "%F0%9F%8E%AE").constData(), QString(), false);
    }

    // Rejected
    expectHost("", QString(), false);
    expectHost((max64 + "%20").toUtf8().constData(), QString(), false); // 65, not a DNS name
    expectHost((max64 + "a").toUtf8().constData(), max64 + "a", true); // 65, DNS-name rule
    expectHost("Gaming%0APC", QString(), false);
    expectHost("Gaming%09PC", QString(), false);
    expectHost("Gaming%00PC", QString(), false);
    expectHost("Gaming%7FPC", QString(), false);
    expectHost("a%2Fb", QString(), false);
    expectHost("a%5Cb", QString(), false);
    expectHost("a%3Fb", QString(), false);
    expectHost("a%23b", QString(), false);
    expectHost("user%40pc", QString(), false);
    // Whitespace only; line/paragraph separators, C1 controls, bidi overrides,
    // zero-width characters and BOM (the host is echoed in error dialogs)
    expectHost("%20", QString(), false);
    expectHost("%20%20%20", QString(), false);
    expectHost("%C2%A0", QString(), false);              // U+00A0 only
    expectHost("%E3%80%80", QString(), false);           // U+3000 only
    expectHost("%20%C2%A0%E2%80%83", QString(), false);  // mixed Unicode spaces
    expectHost("Gaming%E2%80%A8PC", QString(), false);   // U+2028
    expectHost("Gaming%E2%80%A9PC", QString(), false);   // U+2029
    expectHost("Gaming%E2%80%AEPC", QString(), false);   // U+202E
    expectHost("Gaming%C2%85PC", QString(), false);      // U+0085
    expectHost("Gaming%E2%80%8BPC", QString(), false);   // U+200B
    expectHost("%EF%BB%BFGaming", QString(), false);     // U+FEFF
    // Invalid UTF-8 (decoded to U+FFFD by QUrl)
    expectHost("B%FCro", QString(), false);
    expectHost("Gaming%C3PC", QString(), false);
    expectHost("Gaming%EF%BF%BDPC", QString(), false);   // U+FFFD

    std::printf("%s (%d failures)\n", failures == 0 ? "ALL PASSED" : "FAILED", failures);
    return failures == 0 ? 0 : 1;
}
