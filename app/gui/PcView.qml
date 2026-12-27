import QtQuick 2.9
import QtQuick.Controls 2.2
import QtQuick.Layouts 1.3

import ComputerModel 1.0

import ComputerManager 1.0
import StreamingPreferences 1.0
import SystemProperties 1.0
import SdlGamepadKeyNavigation 1.0

CenteredGridView {
    property ComputerModel computerModel : createModel()

    id: pcGrid
    focus: true
    activeFocusOnTab: true
    topMargin: 20
    bottomMargin: 5
    cellWidth: 310; cellHeight: 330;
    objectName: qsTr("Computers")

    Component.onCompleted: {
        // Don't show any highlighted item until interacting with them.
        // We do this here instead of onActivated to avoid losing the user's
        // selection when backing out of a different page of the app.
        currentIndex = -1
        if (isGuiLaunch && StreamingPreferences.openLastPc) {
            computerModel.startupLibraryReady.connect(openStartupLibrary)
            computerModel.beginStartupSelection()
        }
    }

    function openStartupLibrary(uuid, name) {
        if (pcGrid.StackView.status !== StackView.Active || stackView.busy ||
                stackView.depth !== 1 || !window.active)
            return

        // showGames bypasses Direct Launch, including on later reactivation.
        stackView.push(Qt.createComponent("AppView.qml"),
                       {"computerUuid": uuid, "objectName": name, "showGames": true})
    }

    // Note: Any initialization done here that is critical for streaming must
    // also be done in CliStartStreamSegue.qml, since this code does not run
    // for command-line initiated streams.
    StackView.onActivated: {
        // Setup signals on CM
        ComputerManager.computerAddCompleted.connect(addComplete)

        // Highlight the first item if a gamepad is connected
        if (currentIndex === -1 && StreamingPreferences.uiGamepadNavigation && SdlGamepadKeyNavigation.getConnectedGamepads() > 0) {
            currentIndex = 0
        }
    }

    StackView.onDeactivating: {
        computerModel.cancelStartupSelection()
        ComputerManager.computerAddCompleted.disconnect(addComplete)
    }

    function pairingComplete(error)
    {
        // Ignore stale pairing completions if the dialog was already cancelled
        if (!pairDialog.pairingInProgress) {
            return
        }

        // Close the PIN dialog
        pairDialog.close()

        // Display a failed dialog if we got an error
        if (error !== undefined) {
            errorDialog.text = error
            errorDialog.helpText = ""
            errorDialog.open()
        }
    }

    function addComplete(success, detectedPortBlocking)
    {
        if (!success) {
            errorDialog.text = qsTr("Unable to connect to the specified PC.")

            if (detectedPortBlocking) {
                errorDialog.text += "\n\n" + qsTr("This PC's Internet connection is blocking Moonlight. Streaming over the Internet may not work while connected to this network.")
                errorDialog.helpText = ""
            }
            else {
                errorDialog.helpText = qsTr("Click the Help button for possible solutions.")
            }

            errorDialog.open()
        }
    }

    function createModel()
    {
        var model = Qt.createQmlObject('import ComputerModel 1.0; ComputerModel {}', pcGrid, '')
        model.initialize(ComputerManager)
        model.pairingCompleted.connect(pairingComplete)
        model.connectionTestCompleted.connect(testConnectionDialog.connectionTestComplete)
        model.hostSleepCompleted.connect(sleepResultDialog.sleepComplete)
        return model
    }

    Row {
        anchors.centerIn: parent
        spacing: 5
        visible: pcGrid.count === 0

        BusyIndicator {
            id: searchSpinner
            visible: StreamingPreferences.enableMdns
            running: visible
        }

        Label {
            height: searchSpinner.height
            elide: Label.ElideRight
            text: StreamingPreferences.enableMdns ? qsTr("Searching for compatible hosts on your local network...")
                                                  : qsTr("Automatic PC discovery is disabled. Add your PC manually.")
            font.pointSize: 20
            verticalAlignment: Text.AlignVCenter
            wrapMode: Text.Wrap
        }
    }

    model: computerModel

    delegate: NavigableItemDelegate {
        width: 300; height: 320;
        grid: pcGrid

        property alias pcContextMenu : pcContextMenuLoader.item

        Image {
            id: pcIcon
            anchors.horizontalCenter: parent.horizontalCenter
            source: "qrc:/res/desktop_windows-48px.svg"
            sourceSize {
                width: 200
                height: 200
            }
        }

        Image {
            // TODO: Tooltip
            id: stateIcon
            anchors.horizontalCenter: pcIcon.horizontalCenter
            anchors.verticalCenter: pcIcon.verticalCenter
            anchors.verticalCenterOffset: !model.online ? -18 : -16
            visible: !model.statusUnknown && (!model.online || !model.paired)
            source: !model.online ? "qrc:/res/warning_FILL1_wght300_GRAD200_opsz24.svg" : "qrc:/res/baseline-lock-24px.svg"
            sourceSize {
                width: !model.online ? 75 : 70
                height: !model.online ? 75 : 70
            }
        }

        BusyIndicator {
            id: statusUnknownSpinner
            anchors.horizontalCenter: pcIcon.horizontalCenter
            anchors.verticalCenter: pcIcon.verticalCenter
            anchors.verticalCenterOffset: -15
            width: 75
            height: 75
            visible: model.statusUnknown
            running: visible
        }

        Label {
            id: pcNameText
            text: model.name
            textFormat: Text.PlainText

            width: parent.width
            anchors.top: pcIcon.bottom
            anchors.bottom: parent.bottom
            font.pointSize: 30
            horizontalAlignment: Text.AlignHCenter
            wrapMode: Text.Wrap
            elide: Text.ElideRight
        }

        // Display a tooltip with the full name if it's truncated
        ToolTip.text: model.name
        ToolTip.delay: 1000
        ToolTip.timeout: 5000
        ToolTip.visible: (hovered || highlighted) && pcNameText.truncated

        Loader {
            id: pcContextMenuLoader
            asynchronous: true
            sourceComponent: NavigableMenu {
                id: pcContextMenu
                initiator: pcContextMenuLoader.parent
                MenuItem {
                    text: qsTr("PC Status: %1").arg(model.online ? qsTr("Online") : qsTr("Offline"))
                    font.bold: true
                    enabled: false
                }
                NavigableMenuItem {
                    text: qsTr("View All Apps")
                    onTriggered: {
                        if (pcGrid.StackView.status !== StackView.Active) {
                            return
                        }

                        var component = Qt.createComponent("AppView.qml")
                        stackView.push(component, {"computerUuid": model.uuid, "objectName": model.name, "showHiddenGames": true})
                    }
                    visible: model.online && model.paired
                }
                NavigableMenuItem {
                    text: qsTr("Wake PC")
                    onTriggered: computerModel.wakeComputer(index)
                    visible: !model.online && model.wakeable
                }
                NavigableMenuItem {
                    text: qsTr("Sleep Host")
                    onTriggered: {
                        sleepPcDialog.pcIndex = index
                        sleepPcDialog.pcName = model.name
                        sleepPcDialog.quitFirst = false
                        sleepPcDialog.open()
                    }
                    visible: model.sleepSupported && !model.busy
                }
                NavigableMenuItem {
                    // The host refuses sleep while an app is kept running for Resume
                    text: qsTr("Quit App and Sleep Host")
                    onTriggered: {
                        sleepPcDialog.pcIndex = index
                        sleepPcDialog.pcName = model.name
                        sleepPcDialog.quitFirst = true
                        sleepPcDialog.open()
                    }
                    visible: model.sleepSupported && model.busy
                }
                NavigableMenuItem {
                    text: qsTr("Test Network")
                    onTriggered: {
                        computerModel.testConnectionForComputer(index)
                        testConnectionDialog.open()
                    }
                }

                NavigableMenuItem {
                    text: qsTr("Rename PC")
                    onTriggered: {
                        renamePcDialog.pcUuid = model.uuid
                        renamePcDialog.originalName = model.name
                        renamePcDialog.open()
                    }
                }
                NavigableMenuItem {
                    text: qsTr("Other Wake Addresses")
                    onTriggered: {
                        wakeAddressesDialog.pcUuid = computerModel.uuidAt(index)
                        wakeAddressesDialog.pcName = model.name
                        wakeAddressesDialog.errorText = ""
                        wakeAddressesDialog.open()
                    }
                }
                NavigableMenuItem {
                    text: qsTr("Delete PC")
                    onTriggered: {
                        deletePcDialog.pcUuid = model.uuid
                        deletePcDialog.pcName = model.name
                        deletePcDialog.open()
                    }
                }
                NavigableMenuItem {
                    text: qsTr("View Details")
                    onTriggered: {
                        showPcDetailsDialog.pcDetails = model.details
                        showPcDetailsDialog.open()
                    }
                }
            }
        }

        onClicked: {
            if (pcGrid.StackView.status !== StackView.Active) {
                return
            }

            if (model.online) {
                if (!model.serverSupported) {
                    errorDialog.text = qsTr("The version of GeForce Experience on %1 is not supported by this build of Moonlight. You must update Moonlight to stream from %1.").arg(model.name)
                    errorDialog.helpText = ""
                    errorDialog.open()
                }
                else if (model.paired) {
                    // go to game view
                    var component = Qt.createComponent("AppView.qml")
                    stackView.push(component, {"computerUuid": model.uuid, "objectName": model.name})
                }
                else if (!pairDialog.pairingInProgress) {
                    var pin = computerModel.generatePinString()

                    // Kick off pairing in the background
                    computerModel.pairComputer(index, pin)

                    // Display the pairing dialog
                    pairDialog.pin = pin
                    pairDialog.open()
                }
            } else if (!model.online) {
                // Using open() here because it may be activated by keyboard
                pcContextMenu.open()
            }
        }

        onPressAndHold: {
            // popup() ensures the menu appears under the mouse cursor
            if (pcContextMenu.popup) {
                pcContextMenu.popup()
            }
            else {
                // Qt 5.9 doesn't have popup()
                pcContextMenu.open()
            }
        }

        MouseArea {
            anchors.fill: parent
            acceptedButtons: Qt.RightButton;
            onClicked: {
                parent.pressAndHold()
            }
        }

        Keys.onMenuPressed: {
            // We must use open() here so the menu is positioned on
            // the ItemDelegate and not where the mouse cursor is
            pcContextMenu.open()
        }

        Keys.onDeletePressed: {
            deletePcDialog.pcUuid = model.uuid
            deletePcDialog.pcName = model.name
            deletePcDialog.open()
        }
    }

    ErrorMessageDialog {
        id: errorDialog

        // Using Setup-Guide here instead of Troubleshooting because it's likely that users
        // will arrive here by forgetting to enable GameStream or not forwarding ports.
        helpUrl: "https://github.com/moonlight-stream/moonlight-docs/wiki/Setup-Guide"
    }

    NavigableMessageDialog {
        id: pairDialog
        closePolicy: Popup.CloseOnEscape

        // don't allow edits to the rest of the window while open
        property string pin : "0000"
        property bool pairingInProgress : false
        text:qsTr("Please enter %1 on your host PC. This dialog will close when pairing is completed.").arg(pin)+"\n\n"+
             qsTr("If your host PC is running Sunshine, navigate to the Sunshine web UI to enter the PIN.")
        standardButtons: Dialog.Cancel
        onAboutToShow: {
            pairingInProgress = true
        }
        onAboutToHide: {
            pairingInProgress = false
        }
        onRejected: {
            // FIXME: We should interrupt pairing here
        }
    }

    NavigableMessageDialog {
        id: deletePcDialog
        // don't allow edits to the rest of the window while open
        property string pcUuid : ""
        property string pcName : ""
        text: qsTr("Are you sure you want to remove '%1'?").arg(pcName)
        standardButtons: Dialog.Yes | Dialog.No

        onAccepted: {
            computerModel.deleteComputer(pcUuid)
        }
    }

    NavigableMessageDialog {
        id: sleepPcDialog
        property int pcIndex : -1
        property string pcName : ""
        property bool quitFirst : false
        title: quitFirst ? qsTr("Quit App and Sleep Host") : qsTr("Sleep Host")
        text: quitFirst ?
                  qsTr("Quit the running app on '%1' and then put it to sleep? Any unsaved progress in the app will be lost. You will need Wake-on-LAN or physical access to wake it again.").arg(pcName) :
                  qsTr("Put '%1' to sleep? All host applications and streaming sessions must be closed first. You will need Wake-on-LAN or physical access to wake it again.").arg(pcName)
        standardButtons: Dialog.Yes | Dialog.No

        onAccepted: {
            if (!computerModel.requestHostSleep(pcIndex, quitFirst)) {
                sleepResultDialog.sleepComplete(pcName, qsTr("Sleep is unavailable or a request is already pending."))
            }
        }
    }

    NavigableMessageDialog {
        id: sleepResultDialog
        title: qsTr("Sleep Host")
        standardButtons: Dialog.Ok

        function sleepComplete(pcName, error)
        {
            if (error.length > 0) {
                text = error
                imageSrc = "qrc:/res/baseline-error_outline-24px.svg"
            }
            else {
                text = qsTr("'%1' accepted the sleep request.").arg(pcName)
                imageSrc = "qrc:/res/baseline-check_circle_outline-24px.svg"
            }
            open()
        }
    }

    NavigableMessageDialog {
        id: testConnectionDialog
        closePolicy: Popup.CloseOnEscape
        standardButtons: Dialog.Ok

        onAboutToShow: {
            testConnectionDialog.text = qsTr("Moonlight is testing your network connection to determine if any required ports are blocked.") + "\n\n" + qsTr("This may take a few seconds…")
            showSpinner = true
        }

        function connectionTestComplete(result, blockedPorts)
        {
            if (result === -1) {
                text = qsTr("The network test could not be performed because none of Moonlight's connection testing servers were reachable from this PC. Check your Internet connection or try again later.")
                imageSrc = "qrc:/res/baseline-warning-24px.svg"
            }
            else if (result === 0) {
                text = qsTr("This network does not appear to be blocking Moonlight. If you still have trouble connecting, check your PC's firewall settings.") + "\n\n" + qsTr("If you are trying to stream over the Internet, install the Moonlight Internet Hosting Tool on your gaming PC and run the included Internet Streaming Tester to check your gaming PC's Internet connection.")
                imageSrc = "qrc:/res/baseline-check_circle_outline-24px.svg"
            }
            else {
                text = qsTr("Your PC's current network connection seems to be blocking Moonlight. Streaming over the Internet may not work while connected to this network.") + "\n\n" + qsTr("The following network ports were blocked:") + "\n"
                text += blockedPorts
                imageSrc = "qrc:/res/baseline-error_outline-24px.svg"
            }

            // Stop showing the spinner and show the image instead
            showSpinner = false
        }
    }

    NavigableDialog {
        id: renamePcDialog
        property string label: qsTr("Enter the new name for this PC:")
        property string originalName
        property string pcUuid : ""

        standardButtons: Dialog.Ok | Dialog.Cancel

        onOpened: {
            // Force keyboard focus on the textbox so keyboard navigation works
            editText.forceActiveFocus()
        }

        onClosed: {
            editText.clear()
        }

        onAccepted: {
            if (editText.text) {
                computerModel.renameComputer(pcUuid, editText.text)
            }
        }

        ColumnLayout {
            Label {
                text: renamePcDialog.label
                font.bold: true
            }

            TextField {
                id: editText
                placeholderText: renamePcDialog.originalName
                Layout.fillWidth: true
                focus: true

                Keys.onReturnPressed: {
                    renamePcDialog.accept()
                }

                Keys.onEnterPressed: {
                    renamePcDialog.accept()
                }
            }
        }
    }

    NavigableDialog {
        id: wakeAddressesDialog
        property string pcUuid
        property string pcName
        // Set when the typed text was refused: the dialog opens again once with it and this message
        property string errorText : ""
        property string retryText : ""
        property bool reopen : false

        standardButtons: Dialog.Ok | Dialog.Cancel

        onOpened: {
            if (errorText !== "") {
                wakeAddressesText.text = retryText
                retryText = ""
            }
            else {
                wakeAddressesText.text = computerModel.extraWakeAddresses(pcUuid).split("\n").join(", ")
            }

            // Force keyboard focus on the textbox so keyboard navigation works
            wakeAddressesText.forceActiveFocus()
        }

        // onOpened always fills the field, so it is not cleared here: with Qt versions that
        // close the dialog before emitting accepted, the refused text must still be there
        onClosed: {
            if (reopen) {
                // Ask again, keeping what was typed
                reopen = false
                open()
            }
            else {
                errorText = ""
            }
        }

        onAccepted: {
            if (!computerModel.setExtraWakeAddresses(pcUuid, wakeAddressesText.text)) {
                retryText = wakeAddressesText.text
                errorText = qsTr("Enter up to 8 MAC addresses, such as 00:11:22:33:44:55, separated by commas or spaces.")
                if (visible) {
                    // Reopened from onClosed
                    reopen = true
                }
                else {
                    open()
                }
            }
        }

        ColumnLayout {
            Label {
                text: qsTr("Other wake addresses for '%1'").arg(wakeAddressesDialog.pcName)
                font.bold: true
            }

            Label {
                text: qsTr("Wake PC also sends Wake-on-LAN packets to these MAC addresses, for a network adapter of the PC that can wake it when the one used for streaming cannot. Separate them with commas or spaces. Leave empty to remove them.")
                wrapMode: Text.Wrap
                Layout.maximumWidth: 500
            }

            Label {
                text: wakeAddressesDialog.errorText
                visible: wakeAddressesDialog.errorText !== ""
                color: "#ff6060"
                wrapMode: Text.Wrap
                Layout.maximumWidth: 500
            }

            TextField {
                id: wakeAddressesText
                placeholderText: "00:11:22:33:44:55"
                Layout.fillWidth: true
                focus: true

                Keys.onReturnPressed: {
                    wakeAddressesDialog.accept()
                }

                Keys.onEnterPressed: {
                    wakeAddressesDialog.accept()
                }
            }
        }
    }

    NavigableMessageDialog {
        id: showPcDetailsDialog
        property string pcDetails : "";
        text: showPcDetailsDialog.pcDetails
        imageSrc: "qrc:/res/baseline-help_outline-24px.svg"
        standardButtons: Dialog.Ok
    }

    ScrollBar.vertical: ScrollBar {}
}
