#pragma once

#include <QObject>
#include <QString>

// QML-facing backend for the Settings "Debug logging" group: the persisted
// debug-mode toggle, the current log file, and the log folder / ZIP export.
class DebugLogs : public QObject
{
    Q_OBJECT

    Q_PROPERTY(bool debugLogging READ debugLogging WRITE setDebugLogging NOTIFY debugLoggingChanged)
    Q_PROPERTY(bool active READ active NOTIFY debugLoggingChanged)
    Q_PROPERTY(QString forcedBy READ forcedBy CONSTANT)
    Q_PROPERTY(QString logFilePath READ logFilePath NOTIFY debugLoggingChanged)
    Q_PROPERTY(QString logFolder READ logFolder CONSTANT)
    Q_PROPERTY(bool exporting READ exporting NOTIFY statusChanged)
    Q_PROPERTY(QString status READ status NOTIFY statusChanged)

public:
    explicit DebugLogs(QObject* parent = nullptr);

    bool debugLogging() const;
    void setDebugLogging(bool enabled);
    bool active() const;
    QString forcedBy() const;
    QString logFilePath() const;
    QString logFolder() const;
    bool exporting() const { return m_Exporting; }
    QString status() const { return m_Status; }

    Q_INVOKABLE void openLogFolder();
    Q_INVOKABLE void exportLogs();

    // Plain-text environment summary included in exported ZIPs.
    static QString systemInfo();

    // Remove host addresses and pairing material from text before export.
    static QByteArray redact(const QByteArray& text);

signals:
    void debugLoggingChanged();
    void statusChanged();

private:
    void setStatus(const QString& status);

    bool m_Exporting = false;
    QString m_Status;
};
