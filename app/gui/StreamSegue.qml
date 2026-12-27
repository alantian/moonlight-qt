import QtQuick 2.0
import QtQuick.Controls 2.2
import QtQuick.Window 2.2

import SdlGamepadKeyNavigation 1.0
import Session 1.0
import SystemProperties 1.0

import "LaunchWarnings.js" as LaunchWarnings

Item {
    property Session session
    property string appName
    property string stageText : isResume ? qsTr("Resuming %1...").arg(appName) :
                                           qsTr("Starting %1...").arg(appName)
    property bool isResume : false
    property bool quitAfter : false
    property string launchWarningText: ""
    property int shownLaunchWarnings: 0
    property bool connected: false

    function showNewLaunchWarnings()
    {
        // Session only ever appends to launchWarnings; show the entries
        // not on the card yet. Nothing is shown once the stream is up.
        var warnings = session.launchWarnings
        var added = LaunchWarnings.unseen(warnings, shownLaunchWarnings)
        shownLaunchWarnings = warnings.length
        for (var i = 0; i < added.length; i++) {
            console.warn(added[i])
        }
        if (!connected) {
            launchWarningText = LaunchWarnings.append(launchWarningText, added)
        }
    }

    function stageStarting(stage)
    {
        // Update the spinner text
        stageText = qsTr("Starting %1...").arg(stage)
    }

    function stageFailed(stage, errorCode, failingPorts, hint)
    {
        // Display the error dialog after Session::exec() returns
        streamSegueErrorDialog.text = qsTr("Starting %1 failed: Error %2").arg(stage).arg(errorCode)

        if (hint) {
            streamSegueErrorDialog.text += "\n\n" + hint
        }

        if (failingPorts) {
            streamSegueErrorDialog.text += "\n\n" + qsTr("Check your firewall and port forwarding rules for port(s): %1").arg(failingPorts)
        }
    }

    function connectionStarted()
    {
        connected = true
        launchWarningText = ""

        // Hide the UI contents so the user doesn't
        // see them briefly when we pop off the StackView
        stageSpinner.visible = false
        stageLabel.visible = false
        hintText.visible = false

        // Hide the window now that streaming has begun
        window.visible = false
    }

    function displayLaunchError(text)
    {
        // Display the error dialog after Session::exec() returns
        streamSegueErrorDialog.text = text
        console.error(text)
    }

    function quitStarting()
    {
        // Reuse this segue view so we stay alive until sessionFinished() fires
        stageText = qsTranslate("QuitSegue", "Quitting %1...").arg(appName)
        stageSpinner.visible = true
        stageLabel.visible = true

        // Show the Qt window again to show quit status
        window.visible = true
    }

    function sessionFinished(portTestResult)
    {
        if (portTestResult !== 0 && portTestResult !== -1 && streamSegueErrorDialog.text) {
            streamSegueErrorDialog.text += "\n\n" + qsTr("This PC's Internet connection is blocking Moonlight. Streaming over the Internet may not work while connected to this network.")
        }

        // Re-enable GUI gamepad usage now
        SdlGamepadKeyNavigation.enable()

        // Pop the StreamSegue off the stack if this is a GUI-based app launch
        if (!quitAfter) {
            stackView.pop()
        }

        if (quitAfter && !streamSegueErrorDialog.text) {
            // If this was a CLI launch without errors, exit now
            Qt.quit()
        }
        else {
            // Show the Qt window again after streaming
            window.visible = true

            // Display any launch errors. We do this after
            // the Qt UI is visible again to prevent losing
            // focus on the dialog which would impact gamepad
            // users.
            if (streamSegueErrorDialog.text) {
                streamSegueErrorDialog.quitAfter = quitAfter
                streamSegueErrorDialog.open()
            }
        }
    }

    StackView.onDeactivating: {
        // Show the toolbar again when popped off the stack
        toolBar.visible = true

        // Re-enable GUI gamepad usage now
        SdlGamepadKeyNavigation.enable()

        // Disconnect signals from the Session object
        if (session) {
            session.stageStarting.disconnect(stageStarting)
            session.stageFailed.disconnect(stageFailed)
            session.connectionStarted.disconnect(connectionStarted)
            session.displayLaunchError.disconnect(displayLaunchError)
            session.quitStarting.disconnect(quitStarting)
            session.sessionFinished.disconnect(sessionFinished)
        }
    }

    StackView.onActivated: {
        // Hide the toolbar before we start loading
        toolBar.visible = false

        // Hook up our signals
        session.stageStarting.connect(stageStarting)
        session.stageFailed.connect(stageFailed)
        session.connectionStarted.connect(connectionStarted)
        session.displayLaunchError.connect(displayLaunchError)
        session.quitStarting.connect(quitStarting)
        session.sessionFinished.connect(sessionFinished)

        // Ensure the SystemProperties async thread is finished,
        // since it may currently be using the SDL video subsystem
        SystemProperties.waitForAsyncLoad()

        // Kick off the stream
        streamLoader.active = true
    }

    Timer {
        id: startSessionTimer
        onTriggered: {
            // Garbage collect QML stuff before we start streaming,
            // since we'll probably be streaming for a while and we
            // won't be able to GC during the stream.
            gc()

            // Run the streaming session to completion
            session.start()
        }
    }

    Loader {
        id: streamLoader
        active: false
        asynchronous: true

        onLoaded: {
            // Set the hint text. We do this here rather than
            // in the hintText control itself to synchronize
            // with Session.exec() which requires no concurrent
            // gamepad usage.
            hintText.text = qsTr("Tip:") + " " + qsTr("Press %1 to disconnect your session").arg(SdlGamepadKeyNavigation.getConnectedGamepads() > 0 ?
                                                  qsTr("Start+Select+L1+R1") :
                                                  (Qt.platform.os == "osx" ? qsTr("Control+Option+Shift+Q") : qsTr("Ctrl+Alt+Shift+Q")))

            // Stop GUI gamepad usage now
            SdlGamepadKeyNavigation.disable()

            // Initialize the session and probe for host/client capabilities
            // The decoder maximum also caps a resolution taken from the display
            if (!session.initialize(window, SystemProperties.maximumResolution)) {
                sessionFinished(0);
                return;
            }

            // This spinner is shown only after session.initialize() has completed
            // to prevent active animations from running during decoder probing,
            // which causes re-entrant event loop livelocks with libdecor-gtk.
            stageSpinner.visible = true

            // Show any launch warnings together in one readable card, and
            // wait as long as the old toasts did before connecting.
            // They stay up until the connection succeeds or the attempt ends;
            // warnings added later (Session::start() still checks a few things)
            // are appended to the card while the connection is negotiated.
            showNewLaunchWarnings()
            session.launchWarningsChanged.connect(showNewLaunchWarnings)
            startSessionTimer.interval = launchWarningText ? 3500 : 0
            startSessionTimer.start()
        }

        sourceComponent: Item {}
    }

    StreamWarningCard {
        anchors.bottom: stageRow.top
        anchors.bottomMargin: 30
        anchors.horizontalCenter: parent.horizontalCenter
        width: Math.min(parent.width * 0.85, 900)
        uiScale: 0.75
        message: launchWarningText
    }

    Row {
        id: stageRow
        anchors.centerIn: parent
        spacing: 5

        BusyIndicator {
            id: stageSpinner
            running: visible
            visible: false
        }

        Label {
            id: stageLabel
            height: stageSpinner.height
            text: stageText
            textFormat: Text.PlainText
            font.pointSize: 20
            verticalAlignment: Text.AlignVCenter

            wrapMode: Text.Wrap
        }
    }

    Label {
        id: hintText
        anchors.bottom: parent.bottom
        anchors.bottomMargin: 50
        anchors.horizontalCenter: parent.horizontalCenter
        font.pointSize: 18
        verticalAlignment: Text.AlignVCenter

        wrapMode: Text.Wrap
    }
}
