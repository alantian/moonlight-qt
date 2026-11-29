#pragma once
#include <QDir>
#include <QPair>
#include <QString>
#include <QVector>

// The trace is already compressed. Store files in an ordinary ZIP without an
// external archiver, private Qt APIs, or loading the whole trace into memory.
bool writeDiagnosticZip(const QDir& source, const QString& destination, QString& error);

// Same stored-ZIP format for small in-memory entries (debug log export).
// Fails if the destination already exists.
bool writeZipFromMemory(const QString& destination,
                        const QVector<QPair<QString, QByteArray>>& entries, QString& error);
