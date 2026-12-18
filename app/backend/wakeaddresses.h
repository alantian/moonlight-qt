#pragma once

#include <QByteArray>
#include <QRegularExpression>
#include <QString>
#include <QStringList>
#include <QVector>

// "Other wake addresses": MAC addresses the user adds for a PC (the PC's other network
// adapters), woken along with the MAC the host reports in serverinfo. Client-side only.
// Same rules on Android (WakeAddresses.java) and iOS (WakeAddresses.m).
namespace WakeAddresses {

// A PC has a few adapters; more than this is a typing mistake.
constexpr int kMaxMacs = 8;

// Parses the text typed for a PC: MACs separated by spaces, new lines, commas or
// semicolons, written as 00:11:22:33:44:55, 00-11-22-33-44-55 or 001122334455, any case.
// Duplicates are dropped. Returns false (and leaves out untouched) when a token is not a
// MAC address, is all zeros, or there are more than kMaxMacs. Empty text gives an empty list.
inline bool parse(const QString& text, QVector<QByteArray>* out)
{
    static const QRegularExpression separators(QStringLiteral("[\\s,;]+"));
    static const QRegularExpression separated(QStringLiteral(
        "^[0-9A-Fa-f]{2}([:-])[0-9A-Fa-f]{2}(\\1[0-9A-Fa-f]{2}){4}$"));
    static const QRegularExpression bare(QStringLiteral("^[0-9A-Fa-f]{12}$"));

    QVector<QByteArray> macs;
    // No Qt::SkipEmptyParts: it needs Qt 5.14 and the Steam Link build has older Qt
    const QStringList tokens = text.split(separators);
    for (const QString& token : tokens) {
        if (token.isEmpty()) {
            continue;
        }

        QString hex;
        if (separated.match(token).hasMatch()) {
            hex = token;
            hex.remove(QLatin1Char(':')).remove(QLatin1Char('-'));
        }
        else if (bare.match(token).hasMatch()) {
            hex = token;
        }
        else {
            return false;
        }

        const QByteArray mac = QByteArray::fromHex(hex.toLatin1());
        if (mac.size() != 6 || mac == QByteArray(6, '\0')) {
            return false;
        }
        if (macs.contains(mac)) {
            continue;
        }
        if (macs.size() >= kMaxMacs) {
            return false;
        }
        macs.append(mac);
    }

    *out = macs;
    return true;
}

// Lowercase, colon-separated (00:11:22:33:44:55).
inline QString format(const QByteArray& mac)
{
    return QString::fromLatin1(mac.toHex(':'));
}

inline QString format(const QVector<QByteArray>& macs, const QString& separator)
{
    QStringList list;
    for (const QByteArray& mac : macs) {
        list.append(format(mac));
    }
    return list.join(separator);
}

// Settings form: a list of "00:11:22:33:44:55" strings. Bad entries are skipped.
inline QVector<QByteArray> fromStringList(const QStringList& list)
{
    QVector<QByteArray> macs;
    for (const QString& entry : list) {
        QVector<QByteArray> parsed;
        if (parse(entry, &parsed) && parsed.size() == 1 &&
                !macs.contains(parsed.first()) && macs.size() < kMaxMacs) {
            macs.append(parsed.first());
        }
    }
    return macs;
}

inline QStringList toStringList(const QVector<QByteArray>& macs)
{
    QStringList list;
    for (const QByteArray& mac : macs) {
        list.append(format(mac));
    }
    return list;
}

// Every MAC to wake: the host-reported one first, then the user's own, each once.
inline QVector<QByteArray> allMacs(const QByteArray& primary, const QVector<QByteArray>& extra)
{
    QVector<QByteArray> macs;
    if (primary.size() == 6) {
        macs.append(primary);
    }
    for (const QByteArray& mac : extra) {
        if (mac.size() == 6 && !macs.contains(mac)) {
            macs.append(mac);
        }
    }
    return macs;
}

// Wake-on-LAN magic packet: 6 x 0xFF, then the MAC 16 times (102 bytes).
inline QByteArray magicPacket(const QByteArray& mac)
{
    QByteArray payload(6, '\xff');
    for (int i = 0; i < 16; i++) {
        payload.append(mac);
    }
    return payload;
}

}
