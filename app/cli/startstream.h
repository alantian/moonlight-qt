#pragma once

#include "backend/nvcomputer.h"

#include <QObject>
#include <QVariant>

class ComputerManager;
class Session;
class StreamingPreferences;

namespace CliStartStream
{

class Event;
class LauncherPrivate;

class Launcher : public QObject
{
    Q_OBJECT
    Q_DECLARE_PRIVATE_D(m_DPtr, Launcher)

public:
    explicit Launcher(QString computer, QString app,
                      StreamingPreferences* preferences,
                      QObject *parent = nullptr);
    ~Launcher();
    Q_INVOKABLE void execute(ComputerManager *manager);
    Q_INVOKABLE void quitRunningApp();
    Q_INVOKABLE bool isExecuted() const;

    // For untrusted callers (moonlight:// links): resolve the host and app
    // locally (paired hosts only, never a host control), refuse while a stream
    // is active, never add or contact any other host, and require the user to
    // confirm the resolved names first. 'valid' is false for a link that
    // could not be parsed; prepareDeepLink() then reports it as an error.
    void setDeepLink(bool valid);

    Q_INVOKABLE bool isDeepLink() const;

    // Deeplink mode, before execute(): resolves the link without any network
    // activity. Returns the confirmation text (plain text), or an empty
    // string after emitting failed().
    Q_INVOKABLE QString prepareDeepLink(ComputerManager *manager);

signals:
    void searchingComputer();
    void searchingApp();
    void sessionCreated(QString appName, Session *session);
    void failed(QString text);
    void appQuitRequired(QString appName);

private slots:
    void onComputerFound(QSharedPointer<NvComputer> computer);
    void onComputerUpdated(QSharedPointer<NvComputer> computer);
    void onTimeout();
    void onQuitAppCompleted(QVariant error);

private:
    QScopedPointer<LauncherPrivate> m_DPtr;
};

}
