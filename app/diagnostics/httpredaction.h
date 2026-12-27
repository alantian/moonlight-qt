#pragma once

#include <QRegularExpression>
#include <QString>

inline void redactHttpSecrets(QString& text)
{
    // Pairing material, session keys and certificates in request URLs/XML.
    static const QRegularExpression params(
        QStringLiteral("\\b(salt|clientcert|clientchallenge|serverchallengeresp|clientpairingsecret|rikey|rikeyid|pin|uniqueid|token|sleeptoken)=[^&\\s\"']+"),
        QRegularExpression::CaseInsensitiveOption);
    text.replace(params, QStringLiteral("\\1=REDACTED"));

    static const QRegularExpression xmlSecrets(
        QStringLiteral("<(plaincert|challengeresponse|pairingsecret|encodedcipher|secret|sleeptoken|token)>.*?(?=</\\1>|\\z)"),
        QRegularExpression::CaseInsensitiveOption | QRegularExpression::DotMatchesEverythingOption);
    text.replace(xmlSecrets, QStringLiteral("<\\1>REDACTED"));
}
