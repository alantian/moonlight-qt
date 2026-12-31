import QtQuick 2.9
import QtQuick.Controls 2.2
import QtQuick.Layouts 1.3
import QtQuick.Window 2.2

import StreamingPreferences 1.0
import ComputerManager 1.0
import ComputerModel 1.0
import SdlGamepadKeyNavigation 1.0
import SystemProperties 1.0
import PyroWaveCalibrator 1.0
import NetworkBuffers 1.0
import DebugLogs 1.0

import "BitrateNotches.js" as BitrateNotches

Flickable {
    id: settingsPage
    ComputerModel {
        id: calibrationHosts
        Component.onCompleted: initialize(ComputerManager)
    }
    CalibrationHostSelection {
        id: calibrationSelection
        hosts: calibrationHosts.calibrationHosts
        testedUuid: calibrationDialog.testedHostUuid
        onTestedHostUnavailable: {
            calibrationDialog.hasStarted = false
            if (PyroWaveCalibrator.running) {
                calibrationDialog.stopRequested = true
                PyroWaveCalibrator.cancel()
            }
        }
    }
    objectName: qsTr("Settings")

    signal languageChanged()

    boundsBehavior: Flickable.OvershootBounds

    contentWidth: settingsColumn1.width > settingsColumn2.width ? settingsColumn1.width : settingsColumn2.width
    contentHeight: settingsColumn1.height > settingsColumn2.height ? settingsColumn1.height : settingsColumn2.height

    ScrollBar.vertical: ScrollBar {
        anchors {
            left: parent.right
            leftMargin: -10
        }
    }

    function isChildOfFlickable(item) {
        while (item) {
            if (item.parent === contentItem) {
                return true
            }

            item = item.parent
        }
        return false
    }

    NumberAnimation on contentY {
        id: autoScrollAnimation
        duration: 100
    }

    Window.onActiveFocusItemChanged: {
        var item = Window.activeFocusItem
        if (item) {
            // Ignore non-child elements like the toolbar buttons
            if (!isChildOfFlickable(item)) {
                return
            }

            // Map the focus item's position into our content item's coordinate space
            var pos = item.mapToItem(contentItem, 0, 0)

            // Ensure some extra space is visible around the element we're scrolling to
            var scrollMargin = height > 100 ? 50 : 0

            if (pos.y - scrollMargin < contentY) {
                autoScrollAnimation.from = contentY
                autoScrollAnimation.to = Math.max(pos.y - scrollMargin, 0)
                autoScrollAnimation.start()
            }
            else if (pos.y + item.height + scrollMargin > contentY + height) {
                autoScrollAnimation.from = contentY
                autoScrollAnimation.to = Math.max(0, Math.min(pos.y + item.height + scrollMargin - height, contentHeight - height))
                autoScrollAnimation.start()
            }
        }
    }

    StackView.onActivated: {
        // This enables Tab and BackTab based navigation rather than arrow keys.
        // It is required to shift focus between controls on the settings page.
        SdlGamepadKeyNavigation.setUiNavMode(true)

        // Highlight the first item if a gamepad is connected
        if (StreamingPreferences.uiGamepadNavigation && SdlGamepadKeyNavigation.getConnectedGamepads() > 0) {
            resolutionComboBox.forceActiveFocus(Qt.TabFocus)
        }
    }

    StackView.onDeactivating: {
        SdlGamepadKeyNavigation.setUiNavMode(false)

        // Save the prefs so the Session can observe the changes
        StreamingPreferences.save()
    }

    Component.onDestruction: {
        // Also save preferences on destruction, since we won't get a
        // deactivating callback if the user just closes Moonlight
        StreamingPreferences.save()
    }

    Column {
        padding: 10
        id: settingsColumn1
        width: settingsPage.width / 2
        spacing: 15

        GroupBox {
            id: basicSettingsGroupBox
            width: (parent.width - (parent.leftPadding + parent.rightPadding))
            padding: 12
            title: "<font color=\"skyblue\">" + qsTr("Basic Settings") + "</font>"
            font.pointSize: 12

            Column {
                anchors.fill: parent
                spacing: 5

                Label {
                    width: parent.width
                    id: resFPStitle
                    text: qsTr("Resolution and FPS")
                    font.pointSize: 12
                    wrapMode: Text.Wrap
                }

                Label {
                    width: parent.width
                    id: resFPSdesc
                    text: qsTr("Setting values too high for your PC or network connection may cause lag, stuttering, or errors.")
                    font.pointSize: 9
                    wrapMode: Text.Wrap
                }

                Row {
                    spacing: 5
                    width: parent.width

                    AutoResizingComboBox {
                        property int lastIndexValue

                        function addDetectedResolution(friendlyNamePrefix, rect) {
                            var indexToAdd = 0
                            for (var j = 0; j < resolutionComboBox.count; j++) {
                                var existing_width = parseInt(resolutionListModel.get(j).video_width);
                                var existing_height = parseInt(resolutionListModel.get(j).video_height);

                                if (rect.width === existing_width && rect.height === existing_height) {
                                    // Duplicate entry, skip
                                    indexToAdd = -1
                                    break
                                }
                                else if (rect.width * rect.height > existing_width * existing_height) {
                                    // Candidate entrypoint after this entry
                                    indexToAdd = j + 1
                                }
                            }

                            // Insert this display's resolution if it's not a duplicate
                            if (indexToAdd >= 0) {
                                resolutionListModel.insert(indexToAdd,
                                                           {
                                                               "text": friendlyNamePrefix+" ("+rect.width+"x"+rect.height+")",
                                                               "video_width": ""+rect.width,
                                                               "video_height": ""+rect.height,
                                                               "is_custom": false
                                                           })
                            }
                        }

                        // ignore setting the index at first, and actually set it when the component is loaded
                        Component.onCompleted: {
                            // Refresh display data before using it to build the list
                            SystemProperties.refreshDisplays()

                            // Add native and safe area resolutions for all attached displays
                            var done = false
                            for (var displayIndex = 0; !done; displayIndex++) {
                                var screenRect = SystemProperties.getNativeResolution(displayIndex);
                                var safeAreaRect = SystemProperties.getSafeAreaResolution(displayIndex);

                                if (screenRect.width === 0) {
                                    // Exceeded max count of displays
                                    done = true
                                    break
                                }

                                addDetectedResolution(qsTr("Native"), screenRect)
                                addDetectedResolution(qsTr("Native (Excluding Notch)"), safeAreaRect)
                            }

                            // Prune resolutions that are over the decoder's maximum
                            var max_pixels = SystemProperties.maximumResolution.width * SystemProperties.maximumResolution.height;
                            if (max_pixels > 0) {
                                for (var j = 0; j < resolutionComboBox.count; j++) {
                                    var existing_width = parseInt(resolutionListModel.get(j).video_width);
                                    var existing_height = parseInt(resolutionListModel.get(j).video_height);

                                    if (existing_width * existing_height > max_pixels) {
                                        resolutionListModel.remove(j)
                                        j--
                                    }
                                }
                            }

                            // load the saved width/height, and iterate through the ComboBox until a match is found
                            // and set it to that index.
                            var saved_width = StreamingPreferences.width
                            var saved_height = StreamingPreferences.height
                            var index_set = false
                            for (var i = 0; i < resolutionListModel.count; i++) {
                                var el_width = parseInt(resolutionListModel.get(i).video_width);
                                var el_height = parseInt(resolutionListModel.get(i).video_height);

                                if (saved_width === el_width && saved_height === el_height) {
                                    currentIndex = i
                                    index_set = true
                                    break
                                }
                            }

                            if (!index_set) {
                                // We did not find a match. This must be a custom resolution.
                                resolutionListModel.append({
                                                               "text": qsTr("Custom")+" ("+StreamingPreferences.width+"x"+StreamingPreferences.height+")",
                                                               "video_width": ""+StreamingPreferences.width,
                                                               "video_height": ""+StreamingPreferences.height,
                                                               "is_custom": true
                                                           })
                                currentIndex = resolutionListModel.count - 1
                            }
                            else {
                                resolutionListModel.append({
                                                               "text": qsTr("Custom"),
                                                               "video_width": "",
                                                               "video_height": "",
                                                               "is_custom": true
                                                           })
                            }

                            // Since we don't call activate() here, we need to trigger
                            // width calculation manually
                            recalculateWidth()

                            lastIndexValue = currentIndex
                        }

                        id: resolutionComboBox
                        maximumWidth: parent.width / 2
                        textRole: "text"
                        model: ListModel {
                            id: resolutionListModel
                            // Other elements may be added at runtime
                            // based on attached display resolution
                            ListElement {
                                text: qsTr("720p")
                                video_width: "1280"
                                video_height: "720"
                                is_custom: false
                            }
                            ListElement {
                                text: qsTr("1080p")
                                video_width: "1920"
                                video_height: "1080"
                                is_custom: false
                            }
                            ListElement {
                                text: qsTr("1440p")
                                video_width: "2560"
                                video_height: "1440"
                                is_custom: false
                            }
                            ListElement {
                                text: qsTr("4K")
                                video_width: "3840"
                                video_height: "2160"
                                is_custom: false
                            }
                        }

                        function updateBitrateForSelection() {
                            var selectedWidth = parseInt(resolutionListModel.get(currentIndex).video_width)
                            var selectedHeight = parseInt(resolutionListModel.get(currentIndex).video_height)

                            // Only modify the bitrate if the values actually changed
                            if (StreamingPreferences.width !== selectedWidth || StreamingPreferences.height !== selectedHeight) {
                                StreamingPreferences.width = selectedWidth
                                StreamingPreferences.height = selectedHeight

                                if (StreamingPreferences.autoAdjustBitrate) {
                                    StreamingPreferences.bitrateKbps = slider.defaultBitrate();
                                    slider.showBitrate(StreamingPreferences.bitrateKbps)
                                }
                            }

                            lastIndexValue = currentIndex
                        }

                        // ::onActivated must be used, as it only listens for when the index is changed by a human
                        onActivated : {
                            if (resolutionListModel.get(currentIndex).is_custom) {
                                customResolutionDialog.open()
                            }
                            else {
                                updateBitrateForSelection()
                            }
                        }

                        NavigableDialog {
                            id: customResolutionDialog
                            standardButtons: Dialog.Ok | Dialog.Cancel
                            onOpened: {
                                // Force keyboard focus on the textbox so keyboard navigation works
                                widthField.forceActiveFocus()

                                // standardButton() was added in Qt 5.10, so we must check for it first
                                if (customResolutionDialog.standardButton) {
                                    customResolutionDialog.standardButton(Dialog.Ok).enabled = customResolutionDialog.isInputValid()
                                }
                            }

                            onClosed: {
                                widthField.clear()
                                heightField.clear()
                            }

                            onRejected: {
                                resolutionComboBox.currentIndex = resolutionComboBox.lastIndexValue
                            }

                            function isInputValid() {
                                // If we have text in either textbox that isn't valid,
                                // reject the input.
                                if ((!widthField.acceptableInput && widthField.text) ||
                                        (!heightField.acceptableInput && heightField.text)) {
                                    return false
                                }

                                // The textboxes need to have text or placeholder text
                                if ((!widthField.text && !widthField.placeholderText) ||
                                        (!heightField.text && !heightField.placeholderText)) {
                                    return false
                                }

                                return true
                            }

                            onAccepted: {
                                // Reject if there's invalid input
                                if (!isInputValid()) {
                                    reject()
                                    return
                                }

                                var width = widthField.text ? Number.fromLocaleString(Qt.locale(), widthField.text).toString() : widthField.placeholderText
                                var height = heightField.text ? Number.fromLocaleString(Qt.locale(), heightField.text).toString() : heightField.placeholderText

                                // Find and update the custom entry
                                for (var i = 0; i < resolutionListModel.count; i++) {
                                    if (resolutionListModel.get(i).is_custom) {
                                        resolutionListModel.setProperty(i, "video_width", width)
                                        resolutionListModel.setProperty(i, "video_height", height)
                                        resolutionListModel.setProperty(i, "text", qsTr("Custom")+" ("+width+"x"+height+")")

                                        // Now update the bitrate using the custom resolution
                                        resolutionComboBox.currentIndex = i
                                        resolutionComboBox.updateBitrateForSelection()

                                        // Update the combobox width too
                                        resolutionComboBox.recalculateWidth()
                                        break
                                    }
                                }
                            }

                            ColumnLayout {
                                Label {
                                    text: qsTr("Custom resolutions are not officially supported by GeForce Experience, so it will not set your host display resolution. You will need to set it manually while in game.") + "\n\n" +
                                          qsTr("Resolutions that are not supported by your client or host PC may cause streaming errors.") + "\n"
                                    wrapMode: Label.WordWrap
                                    Layout.maximumWidth: 300
                                }

                                Label {
                                    text: qsTr("Enter a custom resolution:")
                                    font.bold: true
                                }

                                RowLayout {
                                    TextField {
                                        id: widthField
                                        maximumLength: 5
                                        inputMethodHints: Qt.ImhDigitsOnly
                                        placeholderText: resolutionListModel.get(resolutionComboBox.currentIndex).video_width
                                        validator: IntValidator{bottom:256; top:8192}
                                        focus: true

                                        onTextChanged: {
                                            // standardButton() was added in Qt 5.10, so we must check for it first
                                            if (customResolutionDialog.standardButton) {
                                                customResolutionDialog.standardButton(Dialog.Ok).enabled = customResolutionDialog.isInputValid()
                                            }
                                        }

                                        Keys.onReturnPressed: {
                                            customResolutionDialog.accept()
                                        }

                                        Keys.onEnterPressed: {
                                            customResolutionDialog.accept()
                                        }
                                    }

                                    Label {
                                        text: "x"
                                        font.bold: true
                                    }

                                    TextField {
                                        id: heightField
                                        maximumLength: 5
                                        inputMethodHints: Qt.ImhDigitsOnly
                                        placeholderText: resolutionListModel.get(resolutionComboBox.currentIndex).video_height
                                        validator: IntValidator{bottom:256; top:8192}

                                        onTextChanged: {
                                            // standardButton() was added in Qt 5.10, so we must check for it first
                                            if (customResolutionDialog.standardButton) {
                                                customResolutionDialog.standardButton(Dialog.Ok).enabled = customResolutionDialog.isInputValid()
                                            }
                                        }

                                        Keys.onReturnPressed: {
                                            customResolutionDialog.accept()
                                        }

                                        Keys.onEnterPressed: {
                                            customResolutionDialog.accept()
                                        }
                                    }
                                }
                            }
                        }
                    }

                    AutoResizingComboBox {
                        property int lastIndexValue

                        function updateBitrateForSelection() {
                            // Only modify the bitrate if the values actually changed
                            var selectedFps = parseInt(model.get(fpsComboBox.currentIndex).video_fps)
                            StreamingPreferences.customFps = model.get(fpsComboBox.currentIndex).is_custom
                            if (StreamingPreferences.fps !== selectedFps) {
                                StreamingPreferences.fps = selectedFps

                                if (StreamingPreferences.autoAdjustBitrate) {
                                    StreamingPreferences.bitrateKbps = slider.defaultBitrate();
                                    slider.showBitrate(StreamingPreferences.bitrateKbps)
                                }
                            }

                            lastIndexValue = currentIndex
                        }

                        NavigableDialog {
                            function isInputValid() {
                                // If we have text that isn't valid, reject the input.
                                if (!fpsField.acceptableInput && fpsField.text) {
                                    return false
                                }

                                // The textbox needs to have text or placeholder text
                                if (!fpsField.text && !fpsField.placeholderText) {
                                    return false
                                }

                                return true
                            }

                            id: customFpsDialog
                            standardButtons: Dialog.Ok | Dialog.Cancel
                            onOpened: {
                                // Force keyboard focus on the textbox so keyboard navigation works
                                fpsField.forceActiveFocus()

                                // standardButton() was added in Qt 5.10, so we must check for it first
                                if (customFpsDialog.standardButton) {
                                    customFpsDialog.standardButton(Dialog.Ok).enabled = customFpsDialog.isInputValid()
                                }
                            }

                            onClosed: {
                                fpsField.clear()
                            }

                            onRejected: {
                                fpsComboBox.currentIndex = fpsComboBox.lastIndexValue
                            }

                            onAccepted: {
                                // Reject if there's invalid input
                                if (!isInputValid()) {
                                    reject()
                                    return
                                }

                                var fps = fpsField.text ? Number.fromLocaleString(Qt.locale(), fpsField.text).toString() : fpsField.placeholderText

                                // Find and update the custom entry
                                for (var i = 0; i < fpsListModel.count; i++) {
                                    if (fpsListModel.get(i).is_custom) {
                                        fpsListModel.setProperty(i, "video_fps", fps)
                                        fpsListModel.setProperty(i, "text", qsTr("Custom (%1 FPS)").arg(fps))

                                        // Now update the bitrate using the custom resolution
                                        fpsComboBox.currentIndex = i
                                        fpsComboBox.updateBitrateForSelection()

                                        // Update the combobox width too
                                        fpsComboBox.recalculateWidth()
                                        break
                                    }
                                }
                            }

                            ColumnLayout {
                                Label {
                                    text: qsTr("Enter a custom frame rate:")
                                    font.bold: true
                                }

                                RowLayout {
                                    TextField {
                                        id: fpsField
                                        maximumLength: 4
                                        inputMethodHints: Qt.ImhDigitsOnly
                                        placeholderText: fpsListModel.get(fpsComboBox.currentIndex).video_fps
                                        validator: IntValidator{bottom:10; top:9999}
                                        focus: true

                                        onTextChanged: {
                                            // standardButton() was added in Qt 5.10, so we must check for it first
                                            if (customFpsDialog.standardButton) {
                                                customFpsDialog.standardButton(Dialog.Ok).enabled = customFpsDialog.isInputValid()
                                            }
                                        }

                                        Keys.onReturnPressed: {
                                            customFpsDialog.accept()
                                        }

                                        Keys.onEnterPressed: {
                                            customFpsDialog.accept()
                                        }
                                    }
                                }
                            }
                        }

                        function addRefreshRateOrdered(fpsListModel, refreshRate, description, custom) {
                            var indexToAdd = 0
                            for (var j = 0; j < fpsListModel.count; j++) {
                                var existing_fps = parseInt(fpsListModel.get(j).video_fps);

                                if (refreshRate === existing_fps || (custom && fpsListModel.get(j).is_custom)) {
                                    // Duplicate entry, skip
                                    indexToAdd = -1
                                    break
                                }
                                else if (refreshRate > existing_fps) {
                                    // Candidate entrypoint after this entry
                                    indexToAdd = j + 1
                                }
                            }

                            // Insert this frame rate if it's not a duplicate
                            if (indexToAdd >= 0) {
                                // Custom values always go at the end of the list
                                if (custom) {
                                    indexToAdd = fpsListModel.count
                                }

                                fpsListModel.insert(indexToAdd,
                                                    {
                                                        "text": description,
                                                        "video_fps": ""+refreshRate,
                                                        "is_custom": custom
                                                    })
                            }

                            return indexToAdd
                        }

                        function ultraLowLatencyActive() {
                            return StreamingPreferences.enableVrr && StreamingPreferences.enableVsync &&
                                   StreamingPreferences.ultraLowLatencyVrr
                        }

                        function getRefreshRates() {
                            var refreshRates = []
                            for (var displayIndex = 0; ; displayIndex++) {
                                var refreshRate = SystemProperties.getRefreshRate(displayIndex)
                                if (refreshRate === 0) {
                                    // Exceeded max count of displays
                                    break
                                }
                                refreshRates.push(refreshRate)
                            }
                            return refreshRates
                        }

                        // Ultra Low Latency VRR recommends a rate just below the fastest
                        // display's refresh (116 FPS at 120 Hz) when it is turned on, and
                        // restores the refresh rate when it is turned off. Explicit custom
                        // rates are never changed.
                        function applyUltraLowLatencyRecommendation(enabled) {
                            if (!StreamingPreferences.customFps) {
                                var fastestRefresh = Math.max.apply(null, getRefreshRates())
                                if (isFinite(fastestRefresh) && fastestRefresh > 0) {
                                    var targetFps = StreamingPreferences.fpsAfterVrrToggle(fastestRefresh, enabled)
                                    if (targetFps !== StreamingPreferences.fps) {
                                        StreamingPreferences.fps = targetFps
                                        if (StreamingPreferences.autoAdjustBitrate) {
                                            StreamingPreferences.bitrateKbps = slider.defaultBitrate()
                                            slider.showBitrate(StreamingPreferences.bitrateKbps)
                                        }
                                    }
                                }
                            }
                            reinitialize()
                        }

                        function reinitialize() {
                            // Rebuild from the fixed presets, so the Ultra Low Latency
                            // entries follow the current settings
                            fpsListModel.clear()
                            fpsListModel.append({ "text": qsTr("30 FPS"), "video_fps": "30", "is_custom": false })
                            fpsListModel.append({ "text": qsTr("60 FPS"), "video_fps": "60", "is_custom": false })

                            // Add native refresh rate for all attached displays
                            var refreshRates = getRefreshRates()
                            for (var r = 0; r < refreshRates.length; r++) {
                                addRefreshRateOrdered(fpsListModel, refreshRates[r], qsTr("%1 FPS").arg(refreshRates[r]), false)
                            }

                            // Add the recommended Ultra Low Latency rate for each display
                            if (ultraLowLatencyActive()) {
                                for (var u = 0; u < refreshRates.length; u++) {
                                    var ullFps = StreamingPreferences.ultraLowLatencyRecommendedFps(refreshRates[u])
                                    if (ullFps > 0) {
                                        addRefreshRateOrdered(fpsListModel, ullFps, qsTr("%1 FPS (Ultra Low Latency)").arg(ullFps), false)
                                    }
                                }
                            }

                            var saved_fps = StreamingPreferences.fps
                            var found = false
                            for (var i = 0; i < model.count; i++) {
                                var el_fps = parseInt(model.get(i).video_fps);

                                // Look for a matching frame rate
                                if (saved_fps === el_fps) {
                                    currentIndex = i
                                    found = true
                                    break
                                }
                            }

                            // If we didn't find one, add a custom frame rate for the current value
                            if (!found) {
                                currentIndex = addRefreshRateOrdered(model, saved_fps, qsTr("Custom (%1 FPS)").arg(saved_fps), true)
                            }
                            else {
                                addRefreshRateOrdered(model, "", qsTr("Custom"), true)
                            }

                            recalculateWidth()

                            lastIndexValue = currentIndex
                        }

                        // ignore setting the index at first, and actually set it when the component is loaded
                        Component.onCompleted: {
                            reinitialize()
                            languageChanged.connect(reinitialize)
                        }

                        model: ListModel {
                            id: fpsListModel
                            // Other elements may be added at runtime
                            ListElement {
                                text: qsTr("30 FPS")
                                video_fps: "30"
                                is_custom: false
                            }
                            ListElement {
                                text: qsTr("60 FPS")
                                video_fps: "60"
                                is_custom: false
                            }
                        }

                        id: fpsComboBox
                        maximumWidth: parent.width / 2
                        textRole: "text"
                        // ::onActivated must be used, as it only listens for when the index is changed by a human
                        onActivated : {
                            if (model.get(currentIndex).is_custom) {
                                customFpsDialog.open()
                            }
                            else {
                                updateBitrateForSelection()
                            }
                        }
                    }
                }

                // Optional, off by default: resolve the mode at launch from the
                // screen the stream opens on (laptops moving between displays).
                // Command line --resolution/--720.../--fps still win.
                CheckBox {
                    id: followDisplayResolutionCheck
                    width: parent.width
                    text: qsTr("Match the display's resolution")
                    font.pointSize: 12
                    checked: StreamingPreferences.followDisplayResolution
                    onCheckedChanged: StreamingPreferences.followDisplayResolution = checked

                    ToolTip.delay: 1000
                    ToolTip.timeout: 8000
                    ToolTip.visible: hovered
                    ToolTip.text: qsTr("Stream at the native resolution of the display the stream opens on, read each time a stream starts. The resolution chosen above is used if the display's can't be read or the decoder doesn't support it. A default bitrate follows the resolution used.")
                }

                CheckBox {
                    id: followDisplayFpsCheck
                    width: parent.width
                    text: qsTr("Match the display's refresh rate")
                    font.pointSize: 12
                    checked: StreamingPreferences.followDisplayFps
                    onCheckedChanged: StreamingPreferences.followDisplayFps = checked

                    ToolTip.delay: 1000
                    ToolTip.timeout: 8000
                    ToolTip.visible: hovered
                    ToolTip.text: qsTr("Stream at the current refresh rate of the display the stream opens on (59.94 Hz becomes 60 FPS), read each time a stream starts. The frame rate chosen above is used if it can't be read. A default bitrate follows the frame rate used.")
                }

                Label {
                    width: parent.width
                    id: resVCCTitle
                    text: qsTr("Video codec")
                    font.pointSize: 12
                    wrapMode: Text.Wrap
                }

                AutoResizingComboBox {
                    // ignore setting the index at first, and actually set it when the component is loaded
                    Component.onCompleted: {
                        // PyroWave is explicit opt-in and only offered once a known host
                        // advertises it (stock Sunshine reuses its SCM bit for MPEG-2).
                        // Keep it listed if already selected so the choice isn't lost.
                        if (SystemProperties.hasPyroWave &&
                                (ComputerManager.hasPyroWaveHost() ||
                                 StreamingPreferences.videoCodecConfig === StreamingPreferences.VCC_FORCE_PYROWAVE)) {
                            codecListModel.append({
                                "text": qsTr("PyroWave (wired LAN, experimental)"),
                                "val": StreamingPreferences.VCC_FORCE_PYROWAVE
                            })
                        }

                        var saved_vcc = StreamingPreferences.videoCodecConfig

                        // Default to Automatic (relevant if HDR is enabled,
                        // where we will match none of the codecs in the list)
                        currentIndex = 0

                        for(var i = 0; i < codecListModel.count; i++) {
                            var el_vcc = codecListModel.get(i).val;
                            if (saved_vcc === el_vcc) {
                                currentIndex = i
                                break
                            }
                        }

                        activated(currentIndex)
                    }

                    id: codecComboBox
                    textRole: "text"
                    model: ListModel {
                        id: codecListModel
                        ListElement {
                            text: qsTr("Automatic (Recommended)")
                            val: StreamingPreferences.VCC_AUTO
                        }
                        ListElement {
                            text: qsTr("H.264")
                            val: StreamingPreferences.VCC_FORCE_H264
                        }
                        ListElement {
                            text: qsTr("HEVC (H.265)")
                            val: StreamingPreferences.VCC_FORCE_HEVC
                        }
                        ListElement {
                            text: qsTr("AV1")
                            val: StreamingPreferences.VCC_FORCE_AV1
                        }
                    }
                    // ::onActivated must be used, as it only listens for when the index is changed by a human
                    onActivated : {
                        if (enabled) {
                            var wasPyroWave = slider.pyroWave
                            StreamingPreferences.videoCodecConfig = codecListModel.get(currentIndex).val

                            // PyroWave's useful bitrates are an order of magnitude above
                            // the other codecs'. Same rule on Android and iOS: choosing
                            // PyroWave raises the bitrate to at least the PyroWave default for
                            // the mode (exactly that while the bitrate is automatic), leaving it
                            // returns to the default for the mode even from a hand-set
                            // value. The automatic/manual state is not changed.
                            // (BitrateNotches.bitrateAfterCodecSwitch, tests/qml)
                            var newKbps = BitrateNotches.bitrateAfterCodecSwitch(wasPyroWave, slider.pyroWave,
                                                                                 StreamingPreferences.autoAdjustBitrate,
                                                                                 StreamingPreferences.bitrateKbps,
                                                                                 slider.defaultBitrate(), slider.maxKbps)
                            if (newKbps >= 0) {
                                StreamingPreferences.bitrateKbps = newKbps
                                slider.showBitrate(StreamingPreferences.bitrateKbps)
                            }
                        }
                    }

                    ToolTip.delay: 1000
                    ToolTip.timeout: 8000
                    ToolTip.visible: hovered && slider.pyroWave
                    ToolTip.text: qsTr("PyroWave is a GPU wavelet codec. It needs a wired connection with hundreds of Mbps to spare and a host with PyroWave support; other hosts fall back to H.264, or to HEVC or AV1 when HDR is on. On Linux, GPU readback and upload may limit frame rate.")
                }

                CheckBox {
                    id: enableYUV444
                    width: parent.width
                    text: qsTr("Enable YUV 4:4:4")
                    font.pointSize: 12

                    checked: StreamingPreferences.enableYUV444
                    onCheckedChanged: {
                        // This is called on init, so only reset to default bitrate when checked state changes.
                        if (StreamingPreferences.enableYUV444 != checked) {
                            StreamingPreferences.enableYUV444 = checked
                            if (StreamingPreferences.autoAdjustBitrate) {
                                StreamingPreferences.bitrateKbps = slider.defaultBitrate();
                                slider.showBitrate(StreamingPreferences.bitrateKbps)
                            }
                        }
                    }

                    ToolTip.delay: 1000
                    ToolTip.timeout: 5000
                    ToolTip.visible: hovered
                    ToolTip.text: enabled ?
                                      qsTr("Good for streaming desktop and text-heavy games, but not recommended for fast-paced games.")
                                    :
                                      qsTr("YUV 4:4:4 is not supported on this PC.")
                }

                Label {
                    width: parent.width
                    id: bitrateTitle
                    text: qsTr("Video bitrate:")
                    font.pointSize: 12
                    wrapMode: Text.Wrap
                }

                Label {
                    width: parent.width
                    id: bitrateDesc
                    text: (slider.pyroWave ?
                               qsTr("Total stream bandwidth, including error correction, packet headers, audio and control. Use calibration for this host and connection.") :
                               qsTr("Lower the bitrate on slower connections. Raise the bitrate to increase image quality.")) + "\n" +
                          (Qt.platform.os === "osx" ?
                               qsTr("On hosts that support it (Vibeshine), use Control+Option+Shift+Up/Down or the gamepad stream menu (Select+L1+R1+A) to change the bitrate while streaming.") :
                               qsTr("On hosts that support it (Vibeshine), use Ctrl+Alt+Shift+Up/Down or the gamepad stream menu (Select+L1+R1+A) to change the bitrate while streaming."))
                    font.pointSize: 9
                    wrapMode: Text.Wrap
                }

                Row {
                    width: parent.width
                    spacing: 5

                    Slider {
                        id: slider
                        objectName: "bitrateSlider"

                        readonly property bool pyroWave: StreamingPreferences.videoCodecConfig === StreamingPreferences.VCC_FORCE_PYROWAVE

                        // PyroWave needs several hundred Mbps, up to multi-gigabit LANs
                        function defaultBitrate() {
                            if (pyroWave) {
                                return StreamingPreferences.getDefaultPyroWaveBitrate(StreamingPreferences.width,
                                                                                      StreamingPreferences.height,
                                                                                      StreamingPreferences.fps,
                                                                                      StreamingPreferences.enableYUV444,
                                                                                      StreamingPreferences.enableHdr)
                            }
                            return StreamingPreferences.getDefaultBitrate(StreamingPreferences.width,
                                                                          StreamingPreferences.height,
                                                                          StreamingPreferences.fps,
                                                                          StreamingPreferences.enableYUV444)
                        }

                        // Stepped slider (same notches on Android and iOS): the slider
                        // moves over an index into a bitrate table, fine steps at low
                        // bitrates and coarser above, so touch and pointer precision
                        // stays useful at the common 10-80 Mbps. The setting stays plain
                        // kbps: a stored value that isn't a notch (a default, the CLI, a
                        // calibration) is shown exactly, with the handle on the nearest
                        // notch, and is only replaced when the user moves the slider.
                        // No client-side cap beyond what hosts can encode (owner
                        // decision 10): Sunshine/Vibeshine convert a stock codec's
                        // bitrate to bps in an int, which overflows above ~2147 Mbps,
                        // so stock codecs stop at 2000 Mbps. unlockBitrate is kept
                        // only as a stored key for upstream merges.
                        // Notch tables and the pure step/jump logic: BitrateNotches.js (tests/qml)
                        readonly property var stockTableKbps: BitrateNotches.stockTableKbps
                        readonly property var pyroWaveTableKbps: BitrateNotches.pyroWaveTableKbps
                        readonly property var tableKbps: pyroWave ? pyroWaveTableKbps : stockTableKbps
                        readonly property int maxKbps: tableKbps[tableKbps.length - 1]

                        // The bitrate the label shows: the stored value, or the notch
                        // the user moved to
                        property int shownKbps: StreamingPreferences.bitrateKbps

                        // Index of the notch nearest to kbps (ties go to the lower one)
                        function nearestIndex(kbps) {
                            return BitrateNotches.nearestIndex(tableKbps, kbps)
                        }

                        // Shows a bitrate that was set by code (not stored here)
                        function showBitrate(kbps) {
                            shownKbps = kbps
                            value = nearestIndex(kbps)
                        }

                        function storeNotch(index) {
                            value = index
                            shownKbps = tableKbps[index]
                            StreamingPreferences.bitrateKbps = shownKbps
                            StreamingPreferences.autoAdjustBitrate = false
                        }

                        value: nearestIndex(StreamingPreferences.bitrateKbps)
                        // Switching codec swaps the table: keep the handle on the shown
                        // value (later, once `to` follows the new table)
                        onTableKbpsChanged: Qt.callLater(function() { slider.value = slider.nearestIndex(slider.shownKbps) })

                        stepSize: 1
                        from: 0
                        to: tableKbps.length - 1

                        // Coarse editing (Nonary 5f403602): ←/→ move one notch;
                        // PgUp/PgDn or LB/RB jump to the nearest notch at least
                        // 10 Mbps away, Ctrl+PgUp/PgDn (Command on macOS: Qt maps it
                        // to ControlModifier) or LT/RT at least 100 Mbps away.
                        readonly property int shoulderJumpKbps: 10000
                        readonly property int triggerJumpKbps: 100000
                        function jump(amount) {
                            var index = BitrateNotches.jumpIndex(tableKbps, shownKbps, amount)
                            if (index >= 0) storeNotch(index)
                        }
                        // One notch from the shown value: the next notch strictly above/below
                        // it, also when the shown value lies between two notches
                        function step(up) {
                            var index = BitrateNotches.stepIndex(tableKbps, shownKbps, up)
                            if (index >= 0) storeNotch(index)
                        }
                        Keys.onPressed: function(event) {
                            var mirrored = slider.mirrored
                            if (event.key === Qt.Key_Right || event.key === Qt.Key_Left) {
                                step((event.key === Qt.Key_Right) !== mirrored)
                                event.accepted = true
                                return
                            }
                            if (event.key !== Qt.Key_PageUp && event.key !== Qt.Key_PageDown) return
                            var amount = (event.modifiers & Qt.ControlModifier) ? triggerJumpKbps : shoulderJumpKbps
                            jump(event.key === Qt.Key_PageUp ? amount : -amount)
                            event.accepted = true
                        }
                        Connections {
                            target: SdlGamepadKeyNavigation
                            enabled: slider.activeFocus
                            function onTriggerPressed(direction) { slider.jump(direction * slider.triggerJumpKbps) }
                            function onShoulderPressed(direction) { slider.jump(direction * slider.shoulderJumpKbps) }
                        }

                        snapMode: "SnapAlways"
                        width: Math.min(bitrateDesc.implicitWidth, parent.width - (resetBitrateButton.visible ? resetBitrateButton.width + parent.spacing : 0))

                        onShownKbpsChanged: {
                            bitrateTitle.text = qsTr("Video bitrate: %1 Mbps").arg(shownKbps / 1000.0)
                        }

                        // Only a user edit stores the bitrate; codec switches and
                        // off-table values must not overwrite the saved value.
                        onMoved: {
                            var index = Math.round(value)
                            if (tableKbps[index] !== shownKbps) {
                                storeNotch(index)
                            }
                        }

                        Component.onCompleted: {
                            // Refresh the text after translations change
                            languageChanged.connect(shownKbpsChanged)
                            shownKbpsChanged()
                        }
                    }

                    Button {
                        id: resetBitrateButton
                        text: qsTr("Use Default (%1 Mbps)").arg(slider.defaultBitrate() / 1000.0)
                        visible: !StreamingPreferences.autoAdjustBitrate || StreamingPreferences.bitrateKbps !== slider.defaultBitrate()
                        onClicked: {
                            var defaultBitrate = slider.defaultBitrate()
                            StreamingPreferences.bitrateKbps = defaultBitrate
                            StreamingPreferences.autoAdjustBitrate = true
                            slider.showBitrate(defaultBitrate)
                        }
                    }
                }

                Label {
                    objectName: "pyroWaveLowBitrateWarning"
                    width: parent.width
                    visible: slider.pyroWave && slider.shownKbps < 200000
                    font.pointSize: 9
                    wrapMode: Text.Wrap
                    color: "#ffb74d"
                    text: qsTr("PyroWave needs at least 200 Mbps; below that the picture loses detail.")
                }

                Label {
                    width: parent.width
                    visible: slider.activeFocus
                    font.pointSize: 9
                    wrapMode: Text.Wrap
                    text: (Qt.platform.os === "osx" ?
                               qsTr("←/→ one step · PgUp/PgDn or LB/RB at least %1 Mbps · Command+PgUp/PgDn or LT/RT at least %2 Mbps") :
                               qsTr("←/→ one step · PgUp/PgDn or LB/RB at least %1 Mbps · Ctrl+PgUp/PgDn or LT/RT at least %2 Mbps"))
                        .arg(slider.shoulderJumpKbps / 1000).arg(slider.triggerJumpKbps / 1000)
                }

                PyroWavePacketSpeedSettings {
                    width: parent.width
                    visible: SystemProperties.hasPyroWave && slider.pyroWave
                    paceMbps: StreamingPreferences.pyroWavePaceMbps
                    onPaceEdited: function(value) { StreamingPreferences.pyroWavePaceMbps = value }
                }

                CheckBox {
                    id: pyroWaveHoldLastFrameCheck
                    width: parent.width
                    text: qsTr("Hold Last Good PyroWave Frame")
                    font.pointSize: 12
                    visible: SystemProperties.hasPyroWave && slider.pyroWave
                    checked: StreamingPreferences.pyroWaveHoldLastFrame
                    onCheckedChanged: {
                        StreamingPreferences.pyroWaveHoldLastFrame = checked
                    }

                    ToolTip.delay: 1000
                    ToolTip.timeout: 10000
                    ToolTip.visible: hovered
                    ToolTip.text: qsTr("Briefly holds the most recent complete frame when packets are missing. If loss continues, Moonlight resumes decoding partial frames after about 100 ms.")
                }

                CheckBox {
                    id: pyroWaveGpuBoostCheck
                    width: parent.width
                    text: qsTr("PyroWave GPU boost")
                    font.pointSize: 12
                    // Vulkan decoding only: Macs decode PyroWave with Metal
                    visible: SystemProperties.hasPyroWave && slider.pyroWave && Qt.platform.os !== "osx"
                    checked: StreamingPreferences.pyroWaveGpuBoost
                    onCheckedChanged: {
                        StreamingPreferences.pyroWaveGpuBoost = checked
                    }

                    ToolTip.delay: 1000
                    ToolTip.timeout: 10000
                    ToolTip.visible: hovered
                    ToolTip.text: qsTr("Gives the GPU a little work whenever it has been idle for 5 ms, so it doesn't power down between frames and start decoding each one slowly. Helps on GPUs that do this, such as AMD's integrated Radeon graphics, at frame rates under about 100 FPS. Uses slightly more power.")
                }

                Column {
                    width: parent.width
                    spacing: 5
                    visible: slider.pyroWave && Qt.platform.os === "windows"

                    Component.onCompleted: {
                        if (Qt.platform.os === "windows") {
                            NetworkBuffers.refresh()
                        }
                    }

                    Label {
                        width: parent.width
                        wrapMode: Text.Wrap
                        visible: NetworkBuffers.needsFix
                        color: "#ffb74d"
                        text: NetworkBuffers.problemText
                    }

                    Row {
                        spacing: 8
                        visible: NetworkBuffers.needsFix

                        Button {
                            text: qsTr("Fix it")
                            enabled: !NetworkBuffers.busy
                            onClicked: NetworkBuffers.apply()

                            ToolTip.delay: 1000
                            ToolTip.timeout: 10000
                            ToolTip.visible: hovered
                            ToolTip.text: NetworkBuffers.fixDescription
                        }

                        Button {
                            text: qsTr("Copy command")
                            onClicked: NetworkBuffers.copyCommand()
                        }
                    }

                    Label {
                        width: parent.width
                        wrapMode: Text.Wrap
                        visible: NetworkBuffers.message !== ""
                        text: NetworkBuffers.message
                    }
                }

                CalibrationButton {
                    objectName: "pyrowaveCalibrationOpen"
                    text: qsTr("Calibrate PyroWave…")
                    visible: SystemProperties.hasPyroWave && slider.pyroWave
                    enabled: !PyroWaveCalibrator.running
                    onClicked: calibrationDialog.open()
                }

                NavigableDialog {
                    id: calibrationDialog
                    objectName: "pyrowaveCalibrationDialog"
                    property int step: 0
                    property int targetIndex: 1
                    property bool decoderWasRunning: false
                    property int testFps: 60
                    property int testedTarget: -1
                    property string testedHostUuid: ""
                    property bool hasStarted: false
                    property bool stopRequested: false
                    readonly property int selectedTarget: targets[targetIndex].value
                    readonly property string selectedHostUuid: calibrationSelection.selectedUuid
                    readonly property bool resultsMatch: hasStarted && testedTarget === selectedTarget && testedHostUuid === selectedHostUuid
                    readonly property var targets: [
                        { text: qsTr("Minimum"), summary: qsTr("Half recommendation"), value: PyroWaveCalibrator.Minimum,
                          description: qsTr("Half the developer's recommended image bitrate. Uses less bandwidth.") },
                        { text: qsTr("Recommended"), summary: qsTr("Developer choice"), value: PyroWaveCalibrator.Recommended,
                          description: qsTr("The developer's recommended image bitrate for each format.") },
                        { text: qsTr("Moderate"), summary: qsTr("60% of link speed"), value: PyroWaveCalibrator.Moderate,
                          description: qsTr("Aim for 60% of the link speed including overhead, never below Recommended. Calibration lowers it to what the connection sustains.") },
                        { text: qsTr("Maximum"), summary: qsTr("Full measured budget"), value: PyroWaveCalibrator.Maximum,
                          description: qsTr("Find the highest tested bitrate the connection and this device can sustain, with network headroom.") }
                    ]
                    readonly property bool canContinue: resultsMatch && PyroWaveCalibrator.bandwidthReady
                    title: step === 0 ? qsTr("1 of 2 · Connection & quality") : qsTr("2 of 2 · Decoder stress test")
                    width: Math.min(settingsPage.width - 24, step === 0 ? 850 : 1100)
                    height: Math.min(settingsPage.height - 24, step === 0 ? 480 : 760)
                    standardButtons: Dialog.NoButton
                    focus: true
                    background: Rectangle {
                        color: "#303030"
                        radius: 12
                        border.color: "#606060"
                    }
                    onAboutToShow: {
                        PyroWaveCalibrator.reset()
                        step = 0
                        decoderWasRunning = false
                        testFps = StreamingPreferences.fps
                        testedTarget = -1
                        hasStarted = false
                        stopRequested = false
                    }
                    onOpened: { SdlGamepadKeyNavigation.setUiNavMode(true); focusTarget() }
                    onAboutToHide: PyroWaveCalibrator.reset()

                    function focusTarget() {
                        var card = calibrationTargets.itemAt(targetIndex)
                        if (card) card.forceActiveFocus(Qt.TabFocusReason)
                    }
                    function changeTarget(index) {
                        if (PyroWaveCalibrator.running) return
                        targetIndex = Math.max(0, Math.min(targets.length - 1, index))
                        focusTarget()
                    }
                    function nextStep() {
                        if (!canContinue) return
                        step = 1
                        stopRequested = false
                        PyroWaveCalibrator.startDecoderTest(testedHostUuid, testedTarget)
                        calibrationRunButton.forceActiveFocus(Qt.TabFocusReason)
                    }
                    Connections {
                        target: PyroWaveCalibrator
                        function onChanged() {
                            if (calibrationDialog.step !== 1 || !calibrationDialog.opened) return
                            if (PyroWaveCalibrator.running) calibrationDialog.decoderWasRunning = true
                            else if (calibrationDialog.decoderWasRunning) {
                                calibrationDialog.decoderWasRunning = false
                                Qt.callLater(function() {
                                    if (calibrationDialog.opened && calibrationDialog.step === 1 && !PyroWaveCalibrator.running)
                                        calibrationDialog.focusOption(0, 0, 1)
                                })
                            }
                        }
                    }

                    function testTarget() {
                        if (PyroWaveCalibrator.running || calibrationSelection.currentIndex < 0) return
                        testedTarget = selectedTarget
                        testedHostUuid = selectedHostUuid
                        hasStarted = true
                        stopRequested = false
                        PyroWaveCalibrator.start(ComputerManager,
                                                 testedHostUuid,
                                                 testFps,
                                                 Math.round(Screen.width * Screen.devicePixelRatio),
                                                 Math.round(Screen.height * Screen.devicePixelRatio),
                                                 testedTarget)
                        calibrationRunButton.forceActiveFocus(Qt.TabFocusReason)
                    }

                    function focusOption(row, mode, direction) {
                        // Up/down follows one chroma column; left/right changes
                        // chroma without changing HDR/SDR. Skip unavailable formats.
                        var chroma = mode < 2 ? 0 : 2
                        var position = row * 2 + mode % 2
                        for (var attempt = 0; attempt < rows.length * 2; ++attempt) {
                            if (position < 0) { calibrationRunButton.forceActiveFocus(Qt.TabFocusReason); return }
                            if (position >= rows.length * 2) { calibrationCloseButton.forceActiveFocus(Qt.TabFocusReason); return }
                            var rowItem = calibrationRows.itemAt(Math.floor(position / 2))
                            var columnItem = rowItem ? rowItem.columns.itemAt(chroma / 2) : null
                            var button = columnItem ? columnItem.formats.itemAt(position % 2) : null
                            if (button && button.enabled) { button.forceActiveFocus(Qt.TabFocusReason); return }
                            if (!direction) return
                            position += direction
                        }
                        calibrationCloseButton.forceActiveFocus(Qt.TabFocusReason)
                    }

                    readonly property var rows: (Qt.platform.os === "linux" ? [
                        { name: "4K", width: 3840, height: 2160 },
                        { name: "1440p", width: 2560, height: 1440 },
                        { name: "1080p", width: 1920, height: 1080 },
                        { name: "800p", width: 1280, height: 800 },
                        { name: "720p", width: 1280, height: 720 }
                    ] : [
                        { name: "4K", width: 3840, height: 2160 },
                        { name: "1440p", width: 2560, height: 1440 },
                        { name: "1080p", width: 1920, height: 1080 },
                        { name: "720p", width: 1280, height: 720 }
                    ])
                    readonly property var samples: resultsMatch ? PyroWaveCalibrator.results : []
                    readonly property var tierColors: ({
                        "any": "#66bb6a",
                        "vrr": "#ffca28",
                        "vrrLarge": "#ff9800",
                        "slow": "#ef5350",
                        "error": "#9e9e9e"
                    })

                    // Results arrive in sweep order: per resolution, 4:4:4 HDR,
                    // 4:4:4 SDR, 4:2:0 HDR, 4:2:0 SDR
                    function sample(row, mode) {
                        var offset = row * 4 + mode
                        return offset < samples.length ? samples[offset] : null
                    }

                    function hdrUnavailable(option) {
                        return option && option.hdr && !SystemProperties.supportsHdr
                    }

                    function canApply(option) {
                        return step === 1 && !PyroWaveCalibrator.running && resultsMatch && option && option.valid && !hdrUnavailable(option)
                    }

                    function headline(option, hdr) {
                        var format = hdr ? qsTr("HDR (10-bit)") : qsTr("SDR (8-bit)")
                        if (option && option.valid) return format + " · " + qsTr("%1 Mbps").arg(option.bitrateKbps / 1000)
                        return format
                    }

                    function tierText(option) {
                        if (!option) return PyroWaveCalibrator.running ? qsTr("Testing…") : qsTr("Not tested")
                        if (option.tier === "error") return option.error
                        if (hdrUnavailable(option)) return qsTr("No HDR display")
                        var text = option.tier === "slow" ? qsTr("Can't keep up") : option.tier === "any" ? qsTr("Any display") :
                                   option.tier === "vrr" ? qsTr("Needs VRR") : qsTr("VRR · Smooth")
                        if (option.quality === "reduced") text += " · " + qsTr("Reduced quality")
                        else if (option.quality === "low") text += " · " + qsTr("Low quality")
                        return text
                    }

                    function tierColor(option) {
                        if (!option || hdrUnavailable(option)) return "#9e9e9e"
                        if (option.tier !== "slow" && option.tier !== "error") {
                            var minimum = Math.max(5000, Math.floor(option.guideKbps / 10000) * 5000)
                            var required = selectedTarget === PyroWaveCalibrator.Minimum ? minimum : option.guideKbps
                            if (option.imageKbps < minimum) return tierColors.slow
                            if (option.imageKbps < required && option.tier === "any") return tierColors.vrr
                        }
                        return tierColors[option.tier]
                    }

                    function frameCost(option) {
                        return qsTr("99% of frames take up to %1 ms to decode and draw, %2% of each frame at %3 FPS.")
                                .arg(option.frameMs.toFixed(1)).arg(option.loadPercent).arg(testFps)
                    }

                    function optionDetail(option) {
                        if (!option || !option.valid) return ""
                        var details = [frameCost(option)]
                        if (!option.keepsUp) {
                            details.push(qsTr("A lower bitrate doesn't make this device fast enough, so the stream will stutter or fall behind. You can still use it."))
                        }
                        if (option.tier === "vrr") {
                            details.push(qsTr("With VRR the occasional slow frame is shown slightly late; on a fixed-refresh display it would stutter."))
                        }
                        else if (option.tier === "vrrLarge") {
                            details.push(qsTr("Slow frames use nearly the whole frame, so only the Smooth VRR latency mode's larger buffer hides them; other modes and fixed-refresh displays would stutter."))
                        }
                        details.push(qsTr("%1 Mbps of image data reaches %2 dB on the codec author's quality scale; he recommends %3 Mbps of image data (35 dB) for this format. The applied rate includes FEC and packet overhead.")
                                     .arg(option.imageKbps / 1000).arg(option.qualityDb.toFixed(1))
                                     .arg(option.guideKbps / 1000))
                        if (option.deviceLimited) details.push(qsTr("The bitrate was lowered so this device keeps up."))
                        if (option.linkLimited) details.push(qsTr("The tested network budget limits the image bitrate for this target."))
                        return details.join(" ")
                    }

                    function applyChoice(option) {
                        if (!canApply(option)) return
                        // Before the codec/format changes, so their auto-bitrate
                        // handlers cannot replace the calibrated bitrate.
                        StreamingPreferences.autoAdjustBitrate = false
                        StreamingPreferences.videoCodecConfig = StreamingPreferences.VCC_FORCE_PYROWAVE
                        for (var codecIndex = 0; codecIndex < codecListModel.count; codecIndex++) {
                            if (codecListModel.get(codecIndex).val === StreamingPreferences.VCC_FORCE_PYROWAVE) {
                                codecComboBox.currentIndex = codecIndex
                                break
                            }
                        }
                        StreamingPreferences.width = option.width
                        StreamingPreferences.height = option.height
                        StreamingPreferences.enableYUV444 = option.chroma444
                        StreamingPreferences.enableHdr = option.hdr
                        StreamingPreferences.bitrateKbps = option.bitrateKbps
                        // The tested frame pace; 0 lets the host use its default.
                        StreamingPreferences.pyroWavePaceMbps = PyroWaveCalibrator.paceMbps
                        slider.showBitrate(StreamingPreferences.bitrateKbps)

                        var found = false
                        for (var i = 0; i < resolutionListModel.count; i++) {
                            var entry = resolutionListModel.get(i)
                            if (parseInt(entry.video_width) === option.width &&
                                    parseInt(entry.video_height) === option.height) {
                                resolutionComboBox.currentIndex = i
                                resolutionComboBox.lastIndexValue = i
                                found = true
                                break
                            }
                        }
                        if (!found) {
                            resolutionListModel.append({
                                                           "text": option.height + "p",
                                                           "video_width": "" + option.width,
                                                           "video_height": "" + option.height,
                                                           "is_custom": false
                                                       })
                            resolutionComboBox.currentIndex = resolutionListModel.count - 1
                            resolutionComboBox.lastIndexValue = resolutionComboBox.currentIndex
                        }
                        StreamingPreferences.save()
                        close()
                    }

                    footer: Pane {
                        padding: 12
                        contentItem: RowLayout {
                            spacing: 8
                            CalibrationButton {
                                id: calibrationRunButton
                                objectName: "pyrowaveCalibrationRun"
                                text: PyroWaveCalibrator.running ? (calibrationDialog.stopRequested ? qsTr("Stopping…") : qsTr("Stop test")) :
                                      calibrationDialog.step === 0 ? qsTr("Test bandwidth") : qsTr("Test decoder again")
                                enabled: PyroWaveCalibrator.running ? !calibrationDialog.stopRequested :
                                         calibrationDialog.step === 0 ? calibrationSelection.currentIndex >= 0 : calibrationDialog.canContinue
                                implicitHeight: 44
                                highlighted: calibrationDialog.step === 0 && !calibrationDialog.canContinue
                                onClicked: {
                                    if (PyroWaveCalibrator.running) {
                                        calibrationDialog.stopRequested = true
                                        PyroWaveCalibrator.cancel()
                                    }
                                    else if (calibrationDialog.step === 0) calibrationDialog.testTarget()
                                    else {
                                        calibrationDialog.stopRequested = false
                                        PyroWaveCalibrator.startDecoderTest(calibrationDialog.testedHostUuid, calibrationDialog.testedTarget)
                                    }
                                }
                                Keys.onPressed: function(event) {
                                    if (event.key === Qt.Key_Backtab || event.key === Qt.Key_Up ||
                                            (event.key === Qt.Key_Tab && (event.modifiers & Qt.ShiftModifier))) {
                                        if (calibrationDialog.step === 0 && !PyroWaveCalibrator.running) calibrationDialog.focusTarget()
                                        else calibrationCloseButton.forceActiveFocus(Qt.TabFocusReason)
                                    }
                                    else if (event.key === Qt.Key_Right && calibrationDialog.step === 1) {
                                        calibrationDetails.forceActiveFocus(Qt.TabFocusReason)
                                    }
                                    else if (event.key === Qt.Key_Tab || event.key === Qt.Key_Down || event.key === Qt.Key_Right) {
                                        if (calibrationDialog.step === 1) calibrationDialog.focusOption(0, 0, 1)
                                        else if (calibrationNextButton.enabled) calibrationNextButton.forceActiveFocus(Qt.TabFocusReason)
                                        else calibrationCloseButton.forceActiveFocus(Qt.TabFocusReason)
                                    }
                                    else return
                                    event.accepted = true
                                }
                            }
                            CalibrationButton {
                                id: calibrationDetails
                                objectName: "pyrowaveCalibrationDetails"
                                visible: calibrationDialog.step === 1
                                text: qsTr("About results")
                                checkable: true
                                implicitHeight: 44
                                KeyNavigation.left: calibrationRunButton
                                KeyNavigation.right: calibrationCloseButton.enabled ? calibrationCloseButton : calibrationRunButton
                                KeyNavigation.backtab: calibrationRunButton
                                Keys.onTabPressed: calibrationDialog.focusOption(0, 0, 1)
                                Keys.onDownPressed: calibrationDialog.focusOption(0, 0, 1)
                            }
                            Item { Layout.fillWidth: true }
                            CalibrationButton {
                                id: calibrationCloseButton
                                objectName: "pyrowaveCalibrationBack"
                                text: calibrationDialog.step === 0 ? qsTr("Cancel") : qsTr("Back")
                                enabled: calibrationDialog.step === 0 || !PyroWaveCalibrator.running
                                implicitHeight: 44
                                onClicked: {
                                    if (calibrationDialog.step === 0) calibrationDialog.close()
                                    else { calibrationDialog.step = 0; calibrationDialog.focusTarget() }
                                }
                                Keys.onTabPressed: {
                                    if (calibrationDialog.step === 0 && !PyroWaveCalibrator.running) calibrationHost.forceActiveFocus(Qt.TabFocusReason)
                                    else calibrationRunButton.forceActiveFocus(Qt.TabFocusReason)
                                }
                            }
                            CalibrationButton {
                                id: calibrationNextButton
                                objectName: "pyrowaveCalibrationNext"
                                text: qsTr("Test decoder →")
                                visible: calibrationDialog.step === 0
                                enabled: calibrationDialog.canContinue
                                implicitHeight: 44
                                highlighted: true
                                onClicked: calibrationDialog.nextStep()
                                KeyNavigation.backtab: calibrationRunButton
                                KeyNavigation.tab: calibrationCloseButton
                                KeyNavigation.left: calibrationRunButton
                            }
                        }
                    }

                    contentItem: StackLayout {
                        currentIndex: calibrationDialog.step
                        ScrollView {
                            id: calibrationConnectionScroll
                            objectName: "pyrowaveCalibrationConnectionScroll"
                            clip: true
                            contentWidth: availableWidth
                            ColumnLayout {
                                width: calibrationConnectionScroll.availableWidth
                                height: Math.max(implicitHeight, calibrationConnectionScroll.availableHeight)
                                spacing: 12
                                RowLayout {
                                    Layout.fillWidth: true
                                    Label { text: qsTr("Host") }
                                    AutoResizingComboBox {
                                        id: calibrationHost
                                        objectName: "pyrowaveCalibrationHost"
                                        Layout.fillWidth: true
                                        model: calibrationSelection.hosts
                                        textRole: "name"
                                        currentIndex: calibrationSelection.currentIndex
                                        onActivated: calibrationSelection.select(index)
                                        displayText: count > 0 ? currentText : qsTr("No host available for calibration")
                                        enabled: count > 0 && !PyroWaveCalibrator.running
                                        // Closed selectors use Tab for controller focus traversal.
                                        // An open popup owns arrow keys for selecting a host.
                                        KeyNavigation.backtab: calibrationCloseButton
                                        Keys.onTabPressed: function(event) {
                                            if (popup.visible) {
                                                event.accepted = false
                                                return
                                            }
                                            if (event.modifiers & Qt.ShiftModifier)
                                                calibrationCloseButton.forceActiveFocus(Qt.TabFocusReason)
                                            else calibrationDialog.focusTarget()
                                        }
                                    }
                                    Label { text: qsTr("%1 FPS").arg(calibrationDialog.testFps) }
                                }
                                Label {
                                    Layout.fillWidth: true
                                    font.pointSize: 16
                                    font.bold: true
                                    text: qsTr("Choose your quality target")
                                    wrapMode: Text.Wrap
                                }
                                RowLayout {
                                    Layout.fillWidth: true
                                    spacing: 8
                                    Repeater {
                                        id: calibrationTargets
                                        model: calibrationDialog.targets
                                        delegate: CalibrationButton {
                                            id: targetCard
                                            objectName: "pyrowaveCalibrationTarget" + index
                                            Layout.fillWidth: true
                                            Layout.preferredWidth: 1
                                            Layout.preferredHeight: 82
                                            text: modelData.text
                                            checked: calibrationDialog.targetIndex === index
                                            enabled: !PyroWaveCalibrator.running
                                            activeFocusOnTab: true
                                            Accessible.name: modelData.text
                                            Accessible.description: modelData.description
                                            contentItem: Column {
                                                spacing: 6
                                                Label {
                                                    width: parent.width
                                                    text: (targetCard.checked ? "\u2713 " : "") + targetCard.text
                                                    font.bold: targetCard.checked
                                                    font.pointSize: 11
                                                    horizontalAlignment: Text.AlignHCenter
                                                    elide: Text.ElideRight
                                                    color: "#ffffff"
                                                }
                                                Label {
                                                    width: parent.width
                                                    text: modelData.summary
                                                    font.pointSize: 9
                                                    horizontalAlignment: Text.AlignHCenter
                                                    wrapMode: Text.Wrap
                                                    color: "#c7c7c7"
                                                }
                                            }
                                            opacity: targetCard.enabled ? 1 : 0.6
                                            onClicked: calibrationDialog.changeTarget(index)
                                            Keys.priority: Keys.BeforeItem
                                            Keys.onPressed: function(event) {
                                                if (event.key === Qt.Key_Left) calibrationDialog.changeTarget(index - 1)
                                                else if (event.key === Qt.Key_Right) calibrationDialog.changeTarget(index + 1)
                                                else if (event.key === Qt.Key_Backtab || event.key === Qt.Key_Up ||
                                                         (event.key === Qt.Key_Tab && (event.modifiers & Qt.ShiftModifier)))
                                                    calibrationHost.forceActiveFocus(Qt.TabFocusReason)
                                                else if (event.key === Qt.Key_Tab || event.key === Qt.Key_Down)
                                                    (calibrationRunButton.enabled ? calibrationRunButton : calibrationCloseButton).forceActiveFocus(Qt.TabFocusReason)
                                                else return
                                                event.accepted = true
                                            }
                                        }
                                    }
                                }
                                Label {
                                    Layout.fillWidth: true
                                    Layout.minimumHeight: 32
                                    wrapMode: Text.Wrap
                                    text: calibrationDialog.targets[calibrationDialog.targetIndex].description
                                }
                                Label {
                                    Layout.fillWidth: true
                                    text: qsTr("Test your connection first, then continue to test this device's decoder.")
                                    wrapMode: Text.Wrap
                                    opacity: 0.7
                                }
                                Item { Layout.fillHeight: true }
                                Pane {
                                    Layout.fillWidth: true
                                    padding: 12
                                    readonly property string grade: calibrationDialog.canContinue ? PyroWaveCalibrator.bandwidthQuality : ""
                                    readonly property bool warning: grade === "reduced"
                                    background: Rectangle {
                                        color: parent.grade === "low" ? "#452b2b" : calibrationDialog.canContinue ? (parent.warning ? "#413824" : "#283b2e") : "#252525"
                                        radius: 8
                                        border.color: parent.grade === "low" ? "#b45c5c" : calibrationDialog.canContinue ? (parent.warning ? "#aa8542" : "#568260") : "#505050"
                                    }
                                    contentItem: RowLayout {
                                        spacing: 12
                                        // Keep the text width stable when the spinner appears.
                                        Item {
                                            Layout.preferredWidth: 28
                                            Layout.preferredHeight: 28
                                            BusyIndicator {
                                                anchors.fill: parent
                                                running: PyroWaveCalibrator.running
                                                visible: running
                                            }
                                        }
                                        ColumnLayout {
                                            Layout.fillWidth: true
                                            spacing: 4
                                            Label {
                                                id: calibrationStatusText
                                                objectName: "pyrowaveCalibrationStatus"
                                                Layout.fillWidth: true
                                                Layout.minimumHeight: fontMetrics.height * 3
                                                verticalAlignment: Text.AlignTop
                                                wrapMode: Text.Wrap
                                                text: PyroWaveCalibrator.running && !calibrationSelection.testedHostAvailable ? qsTr("Host went offline. Stopping test…") :
                                                      calibrationSelection.currentIndex < 0 && calibrationHosts.hostsMissingCalibrationProtocol.length > 0 ?
                                                          qsTr("PyroWave streaming is available on %1. To calibrate, use a host version that supports UDP bandwidth testing.")
                                                              .arg(calibrationHosts.hostsMissingCalibrationProtocol.join(", ")) :
                                                      calibrationSelection.currentIndex < 0 ? qsTr("Waiting for an online, paired, idle host with PyroWave calibration support.") :
                                                      !calibrationDialog.hasStarted ? qsTr("Ready to test your connection.") :
                                                      !calibrationDialog.resultsMatch ? qsTr("Selection changed. Test bandwidth again to continue.") : PyroWaveCalibrator.message
                                            }
                                            Label {
                                                Layout.fillWidth: true
                                                Layout.minimumHeight: fontMetrics.height * 2
                                                opacity: calibrationDialog.canContinue ? 1 : 0
                                                verticalAlignment: Text.AlignTop
                                                wrapMode: Text.Wrap
                                                color: PyroWaveCalibrator.bandwidthQuality === "low" ? "#ef9a9a" :
                                                       PyroWaveCalibrator.bandwidthQuality === "reduced" ? "#ffd180" : "#a5d6a7"
                                                text: qsTr("Measured budget: %1 Mbps · Target needs: %2 Mbps including overhead")
                                                    .arg(PyroWaveCalibrator.bandwidthKbps / 1000).arg(PyroWaveCalibrator.bandwidthTargetKbps / 1000)
                                            }
                                            FontMetrics { id: fontMetrics; font: calibrationStatusText.font }
                                        }
                                    }
                                }
                                Label {
                                    Layout.fillWidth: true
                                    font.pointSize: 9
                                    color: "#bdbdbd"
                                    wrapMode: Text.Wrap
                                    text: qsTr("↑↓ Navigate  ·  ←→ Choose target  ·  %1 Select  ·  %2 Back")
                                        .arg(StreamingPreferences.swapFaceButtons ? "B" : "A")
                                        .arg(StreamingPreferences.swapFaceButtons ? "A" : "B")
                                }
                            }
                        }
                        ColumnLayout {
                            spacing: 8
                            Label {
                                Layout.fillWidth: true
                                font.pointSize: 14
                                font.bold: true
                                text: calibrationDialog.targets[calibrationDialog.targetIndex].text + " · " + qsTr("%1 FPS").arg(calibrationDialog.testFps)
                            }
                            Label {
                                objectName: "pyrowaveDecoderStatus"
                                Layout.fillWidth: true
                                wrapMode: Text.Wrap
                                textFormat: Text.PlainText
                                text: PyroWaveCalibrator.message
                            }
                            ProgressBar {
                                Layout.fillWidth: true
                                from: 0
                                to: calibrationDialog.rows.length * 4
                                value: calibrationDialog.samples.length
                                visible: PyroWaveCalibrator.running
                            }
                            Row {
                                id: calibrationHeaders
                                Layout.fillWidth: true
                                spacing: 6
                                Label { width: 72; text: qsTr("Resolution") }
                                Label { width: (calibrationHeaders.width - 84) / 2; text: "4:4:4"; horizontalAlignment: Text.AlignHCenter }
                                Label { width: (calibrationHeaders.width - 84) / 2; text: "4:2:0"; horizontalAlignment: Text.AlignHCenter }
                            }
                            Flickable {
                                id: calibrationResults
                                objectName: "pyrowaveCalibrationResults"
                                Layout.fillWidth: true
                                Layout.fillHeight: true
                                clip: true
                                contentWidth: width
                                contentHeight: calibrationTable.height
                                boundsBehavior: Flickable.StopAtBounds
                                ScrollBar.vertical: ScrollBar {}
                                function ensureFocusedVisible() {
                                    var item = Window.activeFocusItem
                                    if (!item) return
                                    var ancestor = item
                                    while (ancestor && ancestor !== contentItem) ancestor = ancestor.parent
                                    if (!ancestor) return
                                    var position = item.mapToItem(contentItem, 0, 0)
                                    if (position.y < contentY) contentY = position.y
                                    else if (position.y + item.height > contentY + height)
                                        contentY = Math.min(Math.max(0, contentHeight - height), position.y + item.height - height)
                                }
                                Window.onActiveFocusItemChanged: ensureFocusedVisible()
                                onHeightChanged: ensureFocusedVisible()
                                Column {
                                    id: calibrationTable
                                    width: parent.width
                                    spacing: 6
                                    Label {
                                        width: parent.width
                                        visible: calibrationDetails.checked
                                        wrapMode: Text.Wrap
                                        font.pointSize: 9
                                        text: PyroWaveCalibrator.linkSummary + " " +
                                              qsTr("Rates include FEC and packet overhead. Quality is relative to the developer's recommended image bitrate. Every selected target is tested afresh.")
                                    }
                                    Flow {
                                        width: parent.width
                                        spacing: 12
                                        Repeater {
                                            model: [
                                                { tier: "any", text: qsTr("Any display") },
                                                { tier: "vrr", text: qsTr("Needs VRR") },
                                                { tier: "vrrLarge", text: qsTr("VRR · Smooth") },
                                                { tier: "slow", text: qsTr("Can't keep up") }
                                            ]
                                            delegate: Row {
                                                spacing: 5
                                                Rectangle {
                                                    width: 8; height: 8; radius: 4
                                                    anchors.verticalCenter: parent.verticalCenter
                                                    color: calibrationDialog.tierColors[modelData.tier]
                                                }
                                                Label { text: modelData.text; font.pointSize: 9 }
                                            }
                                        }
                                    }
                                    Repeater {
                                        model: calibrationDetails.checked ? [
                                            { tier: "any", text: qsTr("Any display: 99% of frames use at most 60% of each frame, leaving room for a live stream's extra work with or without VRR.") },
                                            { tier: "vrr", text: qsTr("Needs VRR: slow frames use up to 80% of each frame. VRR hides the occasional late one; a fixed-refresh display may stutter.") },
                                            { tier: "vrrLarge", text: qsTr("Needs VRR · Smooth mode: slow frames use nearly the whole frame. Only the Smooth VRR latency mode's larger buffer hides them.") },
                                            { tier: "slow", text: qsTr("Can't keep up: at %1 FPS, more than 1 frame in 100 takes longer than a frame to decode and draw. Expect stutter; it can still be selected.").arg(calibrationDialog.testFps) }
                                        ] : []
                                        delegate: Row {
                                            spacing: 6
                                            Rectangle {
                                                width: 10
                                                height: 10
                                                radius: 5
                                                anchors.verticalCenter: parent.verticalCenter
                                                color: calibrationDialog.tierColors[modelData.tier]
                                            }
                                            Label {
                                                width: calibrationTable.width - 16
                                                wrapMode: Text.Wrap
                                                font.pointSize: 9
                                                text: modelData.text
                                            }
                                        }
                                    }

                                    Label {
                                        width: parent.width
                                        wrapMode: Text.Wrap
                                        font.pointSize: 9
                                        visible: calibrationDetails.checked
                                        text: qsTr("Reduced or low quality means the image bitrate is below the developer's recommendation. This can follow your chosen target, network limits, or device limits.")
                                    }



                                    Repeater {
                                        id: calibrationRows
                                        model: calibrationDialog.rows
                                        delegate: Row {
                                            id: calibrationRow
                                            width: calibrationTable.width
                                            spacing: 6
                                            readonly property int rowIndex: index
                                            readonly property var rowData: modelData
                                            property alias columns: calibrationChroma

                                            Label {
                                                width: 72
                                                text: calibrationRow.rowData.name
                                                anchors.verticalCenter: parent.verticalCenter
                                            }

                                            Repeater {
                                                id: calibrationChroma
                                                // 4:4:4 then 4:2:0, each HDR then SDR
                                                model: [[0, 1], [2, 3]]
                                                delegate: Column {
                                                    id: chromaColumn
                                                    readonly property var modes: modelData
                                                    property alias formats: calibrationFormats
                                                    width: (calibrationTable.width - 84) / 2
                                                    spacing: 2

                                                    Repeater {
                                                        id: calibrationFormats
                                                        model: chromaColumn.modes
                                                        delegate: CalibrationButton {
                                                            id: optionButton
                                                            objectName: "pyrowaveCalibrationOption" + (calibrationRow.rowIndex * 4 + modelData)
                                                            width: parent.width
                                                            height: 44
                                                            padding: 6
                                                            topPadding: 4
                                                            bottomPadding: 4
                                                            topInset: 0
                                                            bottomInset: 0
                                                            leftInset: 0
                                                            rightInset: 0
                                                            readonly property var option: calibrationDialog.sample(calibrationRow.rowIndex, modelData)
                                                            readonly property bool hdr: modelData % 2 === 0
                                                            enabled: calibrationDialog.canApply(option)
                                                            Accessible.name: calibrationDialog.headline(option, hdr)
                                                            Accessible.description: option && option.valid ? calibrationDialog.frameCost(option) : ""
                                                            ToolTip.delay: 400
                                                            ToolTip.visible: hovered && ToolTip.text !== ""
                                                            ToolTip.text: calibrationDialog.optionDetail(option)
                                                            onClicked: calibrationDialog.applyChoice(option)
                                                            Keys.onPressed: function(event) {
                                                                var mode = modelData
                                                                var row = calibrationRow.rowIndex
                                                                if (event.key === Qt.Key_Left || event.key === Qt.Key_Right) {
                                                                    calibrationDialog.focusOption(row, event.key === Qt.Key_Left ? mode % 2 : 2 + mode % 2, 0)
                                                                }
                                                                else if (event.key === Qt.Key_Up || event.key === Qt.Key_Backtab ||
                                                                         (event.key === Qt.Key_Tab && (event.modifiers & Qt.ShiftModifier))) {
                                                                    calibrationDialog.focusOption(mode % 2 ? row : row - 1,
                                                                        mode % 2 ? mode - 1 : mode + 1, -1)
                                                                }
                                                                else if (event.key === Qt.Key_Down || event.key === Qt.Key_Tab) {
                                                                    calibrationDialog.focusOption(mode % 2 ? row + 1 : row,
                                                                        mode % 2 ? mode - 1 : mode + 1, 1)
                                                                }
                                                                else return
                                                                event.accepted = true
                                                            }

                                                            contentItem: Column {
                                                                spacing: 2
                                                                opacity: !optionButton.enabled ? 0.6 : optionButton.activeFocus || optionButton.hovered ? 1.0 : optionButton.option && !optionButton.option.keepsUp ? 0.7 : 1.0

                                                                Label {
                                                                    width: parent.width
                                                                    horizontalAlignment: Text.AlignHCenter
                                                                    elide: Text.ElideRight
                                                                    font.pointSize: 10
                                                                    text: calibrationDialog.headline(optionButton.option, optionButton.hdr)
                                                                }

                                                                Row {
                                                                    anchors.horizontalCenter: parent.horizontalCenter
                                                                    spacing: 6

                                                                    Rectangle {
                                                                        width: 10
                                                                        height: 10
                                                                        radius: 5
                                                                        anchors.verticalCenter: parent.verticalCenter
                                                                        visible: !!optionButton.option
                                                                        color: calibrationDialog.tierColor(optionButton.option)
                                                                    }

                                                                    Label {
                                                                        font.pointSize: 9
                                                                        width: Math.min(implicitWidth, optionButton.width - 30)
                                                                        elide: Text.ElideRight
                                                                        text: calibrationDialog.tierText(optionButton.option)

                                                                        // Untested cells keep the style's text color
                                                                        Binding on color {
                                                                            when: !!optionButton.option
                                                                            value: calibrationDialog.tierColor(optionButton.option)
                                                                        }
                                                                    }
                                                                }
                                                            }
                                                        }
                                                    }
                                                }
                                            }
                                        }
                                    }
                                }
                            }
                        }
                    }
                }

                Label {
                    width: parent.width
                    id: windowModeTitle
                    text: qsTr("Display mode")
                    font.pointSize: 12
                    wrapMode: Text.Wrap
                    visible: SystemProperties.hasDesktopEnvironment
                }

                AutoResizingComboBox {
                    // This is used on initialization and upon retranslation
                    function reinitialize() {
                        if (!visible) {
                            // Do nothing if the control won't even be visible
                            return
                        }

                        windowModeListModel.clear()
                        windowModeListModel.append({
                                                       text: qsTr("Fullscreen"),
                                                       val: StreamingPreferences.WM_FULLSCREEN
                                                   })

                        windowModeListModel.append({
                                                       text: qsTr("Borderless windowed"),
                                                       val: StreamingPreferences.WM_FULLSCREEN_DESKTOP
                                                   })

                        windowModeListModel.append({
                                                       text: qsTr("Windowed"),
                                                       val: StreamingPreferences.WM_WINDOWED
                                                   })

                        // Set the recommended option based on the OS
                        for (var i = 0; i < windowModeListModel.count; i++) {
                            var thisWm = windowModeListModel.get(i).val;
                            if (thisWm === StreamingPreferences.recommendedFullScreenMode) {
                                windowModeListModel.get(i).text += " " + qsTr("(Recommended)")
                                windowModeListModel.move(i, 0, 1)
                                break
                            }
                        }

                        currentIndex = 0

                        // Set the current value based on the saved preferences
                        var savedWm = StreamingPreferences.windowMode
                        for (i = 0; i < windowModeListModel.count; i++) {
                             thisWm = windowModeListModel.get(i).val;
                             if (savedWm === thisWm) {
                                 currentIndex = i
                                 break
                             }
                        }

                        activated(currentIndex)
                    }

                    Component.onCompleted: {
                        reinitialize()
                        languageChanged.connect(reinitialize)
                    }

                    id: windowModeComboBox
                    visible: SystemProperties.hasDesktopEnvironment
                    enabled: !SystemProperties.rendererAlwaysFullScreen
                    hoverEnabled: true
                    textRole: "text"
                    model: ListModel {
                        id: windowModeListModel
                    }
                    onActivated: {
                        StreamingPreferences.windowMode = windowModeListModel.get(currentIndex).val
                    }

                    ToolTip.delay: 1000
                    ToolTip.timeout: 5000
                    ToolTip.visible: hovered
                    ToolTip.text: qsTr("Fullscreen generally provides the best performance, but borderless windowed may work better with features like macOS Spaces, Alt+Tab, screenshot tools, on-screen overlays, etc.")
                }

                Row {
                    spacing: 5
                    width: parent.width

                    CheckBox {
                        id: vsyncCheck
                        hoverEnabled: true
                        text: qsTr("V-Sync")
                        font.pointSize:  12
                        checked: StreamingPreferences.enableVsync
                        onCheckedChanged: {
                            var ullWasActive = fpsComboBox.ultraLowLatencyActive()
                            StreamingPreferences.enableVsync = checked
                            // Ultra Low Latency VRR needs V-Sync: keep its frame rate
                            // recommendation in step, as the VRR checkbox does
                            if (ullWasActive !== fpsComboBox.ultraLowLatencyActive()) {
                                fpsComboBox.applyUltraLowLatencyRecommendation(fpsComboBox.ultraLowLatencyActive())
                            }
                        }

                        ToolTip.delay: 1000
                        ToolTip.timeout: 5000
                        ToolTip.visible: hovered
                        ToolTip.text: qsTr("Disabling V-Sync allows sub-frame rendering latency, but it can display visible tearing")
                    }

                    CheckBox {
                        id: framePacingCheck
                        hoverEnabled: true
                        text: qsTr("Frame pacing")
                        font.pointSize:  12
                        enabled: StreamingPreferences.enableVsync
                        checked: StreamingPreferences.enableVsync && StreamingPreferences.framePacing
                        onCheckedChanged: {
                            StreamingPreferences.framePacing = checked
                        }
                        ToolTip.delay: 1000
                        ToolTip.timeout: 5000
                        ToolTip.visible: hovered
                        ToolTip.text: qsTr("Frame pacing reduces micro-stutter by delaying frames that come in too early")
                    }

                    CheckBox {
                        id: vrrCheck
                        hoverEnabled: true
                        text: qsTr("VRR")
                        font.pointSize: 12
                        enabled: StreamingPreferences.enableVsync
                        checked: StreamingPreferences.enableVrr
                        onToggled: {
                            var ullWasActive = fpsComboBox.ultraLowLatencyActive()
                            StreamingPreferences.enableVrr = checked
                            if (StreamingPreferences.ultraLowLatencyVrr &&
                                    ullWasActive !== fpsComboBox.ultraLowLatencyActive()) {
                                fpsComboBox.applyUltraLowLatencyRecommendation(fpsComboBox.ultraLowLatencyActive())
                            }
                        }

                        ToolTip.delay: 1000
                        ToolTip.timeout: 10000
                        ToolTip.visible: hovered
                        ToolTip.text: enabled ?
                                          qsTr("Paces frames for a variable refresh rate (G-SYNC/FreeSync) display: each frame is presented when it is due instead of on a fixed V-sync, using an adaptive buffer.") + "\n\n" +
                                          qsTr("Only used when the display's refresh rate is above the stream frame rate; streams run in borderless fullscreen while it is active. Otherwise Moonlight's normal frame pacing is used.") :
                                          qsTr("VRR requires V-Sync. Enable V-Sync to change this setting.")
                    }
                }

                CheckBox {
                    id: fractionalVsyncCheck
                    width: parent.width
                    hoverEnabled: true
                    text: qsTr("Fractional V-Sync")
                    font.pointSize: 12
                    // Applies to the fixed frame pacer, which has V-sync sources on
                    // Windows and Wayland only.
                    visible: Qt.platform.os !== "osx"
                    enabled: StreamingPreferences.enableVsync && StreamingPreferences.framePacing
                    checked: StreamingPreferences.fractionalVsync
                    onToggled: {
                        StreamingPreferences.fractionalVsync = checked
                    }

                    ToolTip.delay: 1000
                    ToolTip.timeout: 10000
                    ToolTip.visible: hovered
                    ToolTip.text: enabled ?
                                      qsTr("On a display at 2 to 4 times the stream's frame rate (60 FPS on 120 Hz), shows every frame for the same number of refreshes, so motion stays even. It adds a few milliseconds of delay; turn it on if motion judders with V-Sync.") + "\n\n" +
                                      qsTr("Not used while VRR pacing is active. Windows and Linux (Wayland) only.") :
                                      qsTr("Fractional V-Sync requires V-Sync and Frame pacing.")
                }

                CheckBox {
                    id: ultraLowLatencyVrrCheck
                    width: parent.width
                    hoverEnabled: true
                    text: qsTr("Ultra Low Latency VRR")
                    font.pointSize: 12
                    visible: StreamingPreferences.enableVrr
                    enabled: StreamingPreferences.enableVsync && StreamingPreferences.enableVrr
                    checked: StreamingPreferences.ultraLowLatencyVrr
                    onToggled: {
                        StreamingPreferences.ultraLowLatencyVrr = checked
                        fpsComboBox.applyUltraLowLatencyRecommendation(fpsComboBox.ultraLowLatencyActive())
                    }

                    ToolTip.delay: 1000
                    ToolTip.timeout: 10000
                    ToolTip.visible: hovered
                    ToolTip.text: qsTr("Ultra Low Latency uses scheduled presentation on supported systems. Latency savings depend on the display, frame rate, and adaptive buffer.") + "\n\n" +
                                  qsTr("Uses low-latency presentation on supported Windows 11 systems, external Mac VRR displays in native Metal fullscreen, SteamOS 3.10 or later, and Linux Wayland displays that support scheduled Vulkan presentation. SteamOS Desktop Mode also requires compositor commit timing. Your VRR timing profile still controls Moonlight's adaptive buffer.") + "\n\n" +
                                  qsTr("Recommends 116 FPS on a 120 Hz display while preserving custom frame rates. If low-latency presentation is unavailable, standard VRR and the configured buffer are used.")
                }

                VrrTimingSettings {
                    width: parent.width
                    visible: StreamingPreferences.enableVrr
                    enabled: StreamingPreferences.enableVsync && StreamingPreferences.enableVrr
                    bufferPerMille: StreamingPreferences.vrrBufferPerMille
                    targetHundredths: StreamingPreferences.vrrTargetHundredths
                    historySeconds: StreamingPreferences.vrrHistorySeconds
                    toleranceUs: StreamingPreferences.vrrToleranceUs
                    onPresetPicked: function(mode) { StreamingPreferences.applyVrrPreset(mode) }
                    onBufferEdited: function(value) { StreamingPreferences.vrrBufferPerMille = value }
                    onTargetEdited: function(value) { StreamingPreferences.vrrTargetHundredths = value }
                    onHistoryEdited: function(value) { StreamingPreferences.vrrHistorySeconds = value }
                    onToleranceEdited: function(value) { StreamingPreferences.vrrToleranceUs = value }
                }

                CheckBox {
                    width: parent.width
                    hoverEnabled: true
                    text: qsTr("Reduce judder")
                    font.pointSize: 12
                    visible: StreamingPreferences.enableVrr
                    enabled: StreamingPreferences.enableVsync && StreamingPreferences.enableVrr
                    checked: StreamingPreferences.smoothVrrFrameTiming
                    onCheckedChanged: StreamingPreferences.smoothVrrFrameTiming = checked

                    ToolTip.delay: 1000
                    ToolTip.timeout: 10000
                    ToolTip.visible: hovered
                    ToolTip.text: qsTr("Adjusts when frames are shown to smooth small variations in frame timing. This can add a small amount of delay.") + "\n\n" +
                                  qsTr("Reconnect the stream after changing this setting.")
                }

                CheckBox {
                    width: parent.width
                    hoverEnabled: true
                    text: qsTr("High-performance GPU power while streaming")
                    font.pointSize: 12
                    visible: Qt.platform.os === "linux" && StreamingPreferences.enableVrr
                    checked: StreamingPreferences.highPerformanceGpuPower
                    onCheckedChanged: StreamingPreferences.highPerformanceGpuPower = checked

                    ToolTip.delay: 1000
                    ToolTip.timeout: 10000
                    ToolTip.visible: hovered
                    ToolTip.text: qsTr("Holds an AMD GPU at its high-performance clocks for the whole stream so it cannot drop its clocks between frames, which can delay when the display shows a frame that was ready on time. Uses more power and reduces battery life. Has no effect if GPU clocks are already set manually.") + "\n\n" +
                                  qsTr("Takes effect at the start of the next stream.")
                }

                CheckBox {
                    id: enableHdr
                    width: parent.width
                    text: qsTr("Enable HDR")
                    font.pointSize: 12

                    enabled: SystemProperties.supportsHdr
                    checked: enabled && StreamingPreferences.enableHdr
                    onCheckedChanged: {
                        if (StreamingPreferences.enableHdr != checked) {
                            StreamingPreferences.enableHdr = checked
                            // PyroWave's default bitrate depends on HDR
                            if (slider.pyroWave && StreamingPreferences.autoAdjustBitrate) {
                                StreamingPreferences.bitrateKbps = slider.defaultBitrate();
                                slider.showBitrate(StreamingPreferences.bitrateKbps)
                            }
                        }
                    }

                    // Updating StreamingPreferences.videoCodecConfig is handled above

                    ToolTip.delay: 1000
                    ToolTip.timeout: 5000
                    ToolTip.visible: hovered
                    ToolTip.text: enabled ?
                                      qsTr("The stream will be HDR-capable, but some games may require an HDR monitor on your host PC to enable HDR mode.")
                                    :
                                      qsTr("HDR streaming is not supported on this PC.")
                }
            }
        }

        GroupBox {
            id: vrrDiagnosticsGroupBox
            width: (parent.width - (parent.leftPadding + parent.rightPadding))
            padding: 12
            title: "<font color=\"skyblue\">" + qsTr("VRR diagnostics") + "</font>"
            font.pointSize: 12
            visible: StreamingPreferences.enableVrr || StreamingPreferences.traceVrrFrames

            Column {
                anchors.fill: parent
                spacing: 8

                CheckBox {
                    id: traceVrrFramesCheckBox
                    width: parent.width
                    text: qsTr("Trace VRR frames for debugging")
                    font.pointSize: 12
                    checked: StreamingPreferences.traceVrrFrames
                    onCheckedChanged: StreamingPreferences.traceVrrFrames = checked
                }

                Label {
                    width: parent.width
                    wrapMode: Text.Wrap
                    text: qsTr("Saves frame traces and session logs to the vrr-diagnostics folder on your Desktop, with a separate folder for each stream. Does not change your VRR timing settings.") + " " +
                          qsTr("Enable VRR and reconnect the stream to start recording. Tracing can use substantial disk space and add diagnostic overhead. Uncheck this after debugging.")
                }

                Row {
                    spacing: 5

                    Button {
                        text: StreamingPreferences.exportingDiagnostics ? qsTr("Exporting...") : qsTr("Export latest recording (ZIP)")
                        enabled: !StreamingPreferences.exportingDiagnostics
                        onClicked: StreamingPreferences.exportLatestDiagnostics()
                    }

                    Button {
                        text: qsTr("Open diagnostics folder")
                        onClicked: StreamingPreferences.openDiagnosticsFolder()
                    }
                }

                Label {
                    width: parent.width
                    wrapMode: Text.Wrap
                    text: qsTr("Disconnect before exporting. Logs contain hardware and connection details; review them before sharing. Nothing is uploaded automatically.")
                }

                Label {
                    width: parent.width
                    wrapMode: Text.WrapAnywhere
                    textFormat: Text.PlainText
                    visible: text.length > 0
                    text: StreamingPreferences.diagnosticsStatus
                }
            }
        }

        GroupBox {

            id: audioSettingsGroupBox
            width: (parent.width - (parent.leftPadding + parent.rightPadding))
            padding: 12
            title: "<font color=\"skyblue\">" + qsTr("Audio Settings") + "</font>"
            font.pointSize: 12

            Column {
                anchors.fill: parent
                spacing: 5

                Label {
                    width: parent.width
                    id: resAudioTitle
                    text: qsTr("Audio configuration")
                    font.pointSize: 12
                    wrapMode: Text.Wrap
                }

                AutoResizingComboBox {
                    // ignore setting the index at first, and actually set it when the component is loaded
                    Component.onCompleted: {
                        var saved_audio = StreamingPreferences.audioConfig
                        currentIndex = 0
                        for (var i = 0; i < audioListModel.count; i++) {
                            var el_audio = audioListModel.get(i).val;
                            if (saved_audio === el_audio) {
                                currentIndex = i
                                break
                            }
                        }
                        activated(currentIndex)
                    }

                    id: audioComboBox
                    textRole: "text"
                    model: ListModel {
                        id: audioListModel
                        ListElement {
                            text: qsTr("Stereo")
                            val: StreamingPreferences.AC_STEREO
                        }
                        ListElement {
                            text: qsTr("5.1 surround sound")
                            val: StreamingPreferences.AC_51_SURROUND
                        }
                        ListElement {
                            text: qsTr("7.1 surround sound")
                            val: StreamingPreferences.AC_71_SURROUND
                        }
                    }
                    // ::onActivated must be used, as it only listens for when the index is changed by a human
                    onActivated : {
                        StreamingPreferences.audioConfig = audioListModel.get(currentIndex).val
                    }
                }

                Label {
                    width: parent.width
                    id: resSpatialAudioTitle
                    text: qsTr("Spatial audio (surround on headphones and built-in speakers)")
                    font.pointSize: 12
                    wrapMode: Text.Wrap
                    visible: Qt.platform.os == "osx"
                }

                Row {
                    spacing: 5
                    width: parent.width
                    visible: Qt.platform.os == "osx"

                    AutoResizingComboBox {
                        // ignore setting the index at first, and actually set it when the component is loaded
                        Component.onCompleted: {
                            var saved_sac = StreamingPreferences.spatialAudioConfig
                            currentIndex = 0
                            for (var i = 0; i < spatialAudioListModel.count; i++) {
                                var el_audio = spatialAudioListModel.get(i).val;
                                if (saved_sac === el_audio) {
                                    currentIndex = i
                                    break
                                }
                            }
                            activated(currentIndex)
                        }

                        id: spatialAudioComboBox
                        enabled: StreamingPreferences.audioConfig != StreamingPreferences.AC_STEREO
                        textRole: "text"
                        model: ListModel {
                            id: spatialAudioListModel
                            ListElement {
                                text: qsTr("Disabled")
                                val: StreamingPreferences.SAC_DISABLED
                            }
                            ListElement {
                                text: qsTr("Enabled")
                                val: StreamingPreferences.SAC_AUTO
                            }
                        }

                        // ::onActivated must be used, as it only listens for when the index is changed by a human
                        onActivated : {
                            StreamingPreferences.spatialAudioConfig = spatialAudioListModel.get(currentIndex).val
                        }

                        ToolTip.delay: 1000
                        ToolTip.timeout: 5000
                        ToolTip.visible: hovered
                        ToolTip.text: qsTr("Plays 5.1 and 7.1 streams through a native CoreAudio renderer that spatializes them on headphones, built-in MacBook speakers and 2-channel USB devices. Requires an Apple silicon Mac.")
                    }

                    CheckBox {
                        id: spatialHeadTracking
                        enabled: StreamingPreferences.audioConfig != StreamingPreferences.AC_STEREO && StreamingPreferences.spatialAudioConfig != StreamingPreferences.SAC_DISABLED
                        width: parent.width
                        text: qsTr("Enable head-tracking")
                        font.pointSize: 12
                        checked: StreamingPreferences.spatialHeadTracking
                        onCheckedChanged: {
                            StreamingPreferences.spatialHeadTracking = checked
                        }

                        ToolTip.delay: 1000
                        ToolTip.timeout: 5000
                        ToolTip.visible: hovered
                        ToolTip.text: qsTr("Requires supported Apple or Beats headphones")
                    }
                }

                CheckBox {
                    id: audioPcCheck
                    width: parent.width
                    text: qsTr("Mute host PC speakers while streaming")
                    font.pointSize: 12
                    checked: !StreamingPreferences.playAudioOnHost
                    onCheckedChanged: {
                        StreamingPreferences.playAudioOnHost = !checked
                    }

                    ToolTip.delay: 1000
                    ToolTip.timeout: 5000
                    ToolTip.visible: hovered
                    ToolTip.text: qsTr("You must restart any game currently in progress for this setting to take effect")
                }

                CheckBox {
                    id: muteOnFocusLossCheck
                    width: parent.width
                    text: qsTr("Mute audio stream when Moonlight is not the active window")
                    font.pointSize: 12
                    visible: SystemProperties.hasDesktopEnvironment
                    checked: StreamingPreferences.muteOnFocusLoss
                    onCheckedChanged: {
                        StreamingPreferences.muteOnFocusLoss = checked
                    }

                    ToolTip.delay: 1000
                    ToolTip.timeout: 5000
                    ToolTip.visible: hovered
                    ToolTip.text: qsTr("Mutes Moonlight's audio when you Alt+Tab out of the stream or click on a different window.")
                }

                CheckBox {
                    id: adaptiveAudioBufferCheck
                    objectName: "adaptiveAudioBufferCheck"
                    width: parent.width
                    text: qsTr("Adaptive audio buffer")
                    font.pointSize: 12
                    checked: StreamingPreferences.adaptiveAudioBuffer
                    onCheckedChanged: {
                        StreamingPreferences.adaptiveAudioBuffer = checked
                    }

                    ToolTip.delay: 1000
                    ToolTip.timeout: 5000
                    ToolTip.visible: hovered
                    ToolTip.text: qsTr("For networks that deliver audio in bursts (e.g. Wi-Fi): after a network stall, waits to rebuild a larger audio buffer before playing again. Trades extra audio latency after a stall for fewer crackles.")
                }

                CheckBox {
                    id: audioCatchUpCheck
                    objectName: "audioCatchUpCheck"
                    width: parent.width
                    text: qsTr("Audio catch-up")
                    font.pointSize: 12
                    enabled: adaptiveAudioBufferCheck.checked
                    checked: StreamingPreferences.audioCatchUp
                    onClicked: StreamingPreferences.audioCatchUp = checked

                    ToolTip.delay: 1000
                    ToolTip.timeout: 5000
                    ToolTip.visible: hovered
                    ToolTip.text: qsTr("Gradually trim extra audio when the adaptive buffer stays above its target. Applies to standard audio output.")
                }
            }
        }

        GroupBox {
            id: hostSettingsGroupBox
            width: (parent.width - (parent.leftPadding + parent.rightPadding))
            padding: 12
            title: "<font color=\"skyblue\">" + qsTr("Host Settings") + "</font>"
            font.pointSize: 12

            Column {
                anchors.fill: parent
                spacing: 5

                CheckBox {
                    id: optimizeGameSettingsCheck
                    width: parent.width
                    text: qsTr("Optimize game settings for streaming")
                    font.pointSize:  12
                    checked: StreamingPreferences.gameOptimizations
                    onCheckedChanged: {
                        StreamingPreferences.gameOptimizations = checked
                    }
                }

                CheckBox {
                    id: quitAppAfter
                    width: parent.width
                    text: qsTr("Quit app on host PC after ending stream")
                    font.pointSize: 12
                    checked: StreamingPreferences.quitAppAfter
                    onCheckedChanged: {
                        StreamingPreferences.quitAppAfter = checked
                    }

                    ToolTip.delay: 1000
                    ToolTip.timeout: 5000
                    ToolTip.visible: hovered
                    ToolTip.text: qsTr("This will close the app or game you are streaming when you end your stream. You will lose any unsaved progress!")
                }

                CheckBox {
                    id: requestHostVrrCheck
                    width: parent.width
                    text: qsTr("Request VRR from host")
                    font.pointSize: 12
                    checked: StreamingPreferences.requestHostVrr
                    onCheckedChanged: {
                        StreamingPreferences.requestHostVrr = checked
                    }

                    ToolTip.delay: 1000
                    ToolTip.timeout: 5000
                    ToolTip.visible: hovered
                    ToolTip.text: qsTr("Asks hosts that support it (Vibeshine) to capture with variable refresh rate timing, which lowers latency when this display uses VRR (G-SYNC/FreeSync). Mainly affects host virtual displays. Ignored by other hosts.") + "\n\n" +
                                  qsTr("Always requested while the VRR option under Basic Settings is active for a stream.")
                }

                Label {
                    width: parent.width
                    id: virtualDisplayTitle
                    text: qsTr("Use a virtual display on the host")
                    font.pointSize: 12
                    wrapMode: Text.Wrap
                }

                AutoResizingComboBox {
                    // ignore setting the index at first, and actually set it when the component is loaded
                    Component.onCompleted: {
                        var saved = StreamingPreferences.virtualDisplayMode

                        currentIndex = 0
                        for (var i = 0; i < virtualDisplayListModel.count; i++) {
                            if (virtualDisplayListModel.get(i).val === saved) {
                                currentIndex = i
                                break
                            }
                        }

                        activated(currentIndex)
                    }

                    id: virtualDisplayComboBox
                    textRole: "text"
                    model: ListModel {
                        id: virtualDisplayListModel
                        ListElement {
                            text: qsTr("Automatic (host decides)")
                            val: StreamingPreferences.VDM_AUTO
                        }
                        ListElement {
                            text: qsTr("Always")
                            val: StreamingPreferences.VDM_ALWAYS
                        }
                        ListElement {
                            text: qsTr("Never")
                            val: StreamingPreferences.VDM_NEVER
                        }
                    }
                    // ::onActivated must be used, as it only listens for when the index is changed by a human
                    onActivated : {
                        StreamingPreferences.virtualDisplayMode = virtualDisplayListModel.get(currentIndex).val
                    }

                    ToolTip.delay: 1000
                    ToolTip.timeout: 5000
                    ToolTip.visible: hovered
                    ToolTip.text: qsTr("Only applies to hosts that support virtual displays (Vibeshine, Apollo). Other hosts always use their existing display.")
                }

                Label {
                    width: parent.width
                    id: virtualDisplayScaleTitle
                    text: qsTr("Host display scale")
                    font.pointSize: 12
                    wrapMode: Text.Wrap
                }

                AutoResizingComboBox {
                    // ignore setting the index at first, and actually set it when the component is loaded
                    Component.onCompleted: {
                        var saved = StreamingPreferences.virtualDisplayScale

                        currentIndex = 0
                        for (var i = 0; i < virtualDisplayScaleListModel.count; i++) {
                            if (virtualDisplayScaleListModel.get(i).val === saved) {
                                currentIndex = i
                                break
                            }
                        }

                        activated(currentIndex)
                    }

                    id: virtualDisplayScaleComboBox
                    textRole: "text"
                    model: ListModel {
                        id: virtualDisplayScaleListModel
                        ListElement {
                            text: qsTr("100% (Default)")
                            val: 100
                        }
                        ListElement {
                            text: "50%"
                            val: 50
                        }
                        ListElement {
                            text: "75%"
                            val: 75
                        }
                        ListElement {
                            text: "125%"
                            val: 125
                        }
                        ListElement {
                            text: "150%"
                            val: 150
                        }
                        ListElement {
                            text: "175%"
                            val: 175
                        }
                        ListElement {
                            text: "200%"
                            val: 200
                        }
                        ListElement {
                            text: "225%"
                            val: 225
                        }
                        ListElement {
                            text: "250%"
                            val: 250
                        }
                        ListElement {
                            text: "275%"
                            val: 275
                        }
                        ListElement {
                            text: "300%"
                            val: 300
                        }
                    }
                    // ::onActivated must be used, as it only listens for when the index is changed by a human
                    onActivated : {
                        StreamingPreferences.virtualDisplayScale = virtualDisplayScaleListModel.get(currentIndex).val
                    }

                    ToolTip.delay: 1000
                    ToolTip.timeout: 5000
                    ToolTip.visible: hovered
                    ToolTip.text: qsTr("Sets the host display resolution to this percentage of the stream resolution, while the stream itself keeps the selected resolution. Only applies to hosts that support virtual displays (Vibeshine, Apollo).")
                }

                Label {
                    width: parent.width
                    id: clientNameTitle
                    text: qsTr("Client name")
                    font.pointSize: 12
                    wrapMode: Text.Wrap
                }

                TextField {
                    id: clientNameField
                    width: Math.min(parent.width, 400)
                    maximumLength: 64
                    placeholderText: StreamingPreferences.defaultClientName
                    text: StreamingPreferences.clientName
                    onTextChanged: {
                        StreamingPreferences.clientName = text
                    }

                    ToolTip.delay: 1000
                    ToolTip.timeout: 5000
                    ToolTip.visible: hovered
                    ToolTip.text: qsTr("Name this device reports to the host when starting a stream. Hosts that support it (Vibeshine, Apollo) use it to identify the session and its virtual display. Leave empty to use this device's hostname.")
                }

                CheckBox {
                    id: autoReconnectCheck
                    width: parent.width
                    text: qsTr("Reconnect automatically if the connection drops")
                    font.pointSize: 12
                    checked: StreamingPreferences.autoReconnect
                    onCheckedChanged: {
                        StreamingPreferences.autoReconnect = checked
                    }

                    ToolTip.delay: 1000
                    ToolTip.timeout: 5000
                    ToolTip.visible: hovered
                    ToolTip.text: qsTr("If the network connection to the host is lost mid-stream, retry resuming the game a few times before giving up. Quitting the stream or the host ending it never triggers a reconnect.")
                }

                Label {
                    width: parent.width
                    id: networkDropGraceTitle
                    text: qsTr("Wait through network dropouts")
                    font.pointSize: 12
                    wrapMode: Text.Wrap
                }

                AutoResizingComboBox {
                    // ignore setting the index at first, and actually set it when the component is loaded
                    Component.onCompleted: {
                        var saved = StreamingPreferences.networkDropGrace

                        currentIndex = 0
                        for (var i = 0; i < networkDropGraceListModel.count; i++) {
                            if (networkDropGraceListModel.get(i).val === saved) {
                                currentIndex = i
                                break
                            }
                        }

                        activated(currentIndex)
                    }

                    id: networkDropGraceComboBox
                    textRole: "text"
                    model: ListModel {
                        id: networkDropGraceListModel
                        ListElement {
                            text: qsTr("Off (10 seconds)")
                            val: 0
                        }
                        ListElement {
                            text: qsTr("15 seconds")
                            val: 15
                        }
                        ListElement {
                            text: qsTr("20 seconds")
                            val: 20
                        }
                        ListElement {
                            text: qsTr("30 seconds")
                            val: 30
                        }
                        ListElement {
                            text: qsTr("60 seconds")
                            val: 60
                        }
                    }
                    // ::onActivated must be used, as it only listens for when the index is changed by a human
                    onActivated : {
                        StreamingPreferences.networkDropGrace = networkDropGraceListModel.get(currentIndex).val
                    }

                    ToolTip.delay: 1000
                    ToolTip.timeout: 5000
                    ToolTip.visible: hovered
                    ToolTip.text: qsTr("How long a stream waits when the network goes silent, for example while Wi-Fi roams between access points or a VPN changes paths. The picture freezes until the network returns. Off ends the stream after 10 seconds without contact. Longer waits only help if the host waits that long too: raise its Ping Timeout and, on Vibeshine, its Control Peer Timeout as well.")
                }
            }
        }

        GroupBox {
            id: uiSettingsGroupBox
            width: (parent.width - (parent.leftPadding + parent.rightPadding))
            padding: 12
            title: "<font color=\"skyblue\">" + qsTr("UI Settings") + "</font>"
            font.pointSize: 12

            Column {
                anchors.fill: parent
                spacing: 5

                Label {
                    width: parent.width
                    id: languageTitle
                    text: qsTr("Language")
                    font.pointSize: 12
                    wrapMode: Text.Wrap
                }

                AutoResizingComboBox {
                    // ignore setting the index at first, and actually set it when the component is loaded
                    Component.onCompleted: {
                        var saved_language = StreamingPreferences.language
                        currentIndex = 0
                        for (var i = 0; i < languageListModel.count; i++) {
                            var el_language = languageListModel.get(i).val;
                            if (saved_language === el_language) {
                                currentIndex = i
                                break
                            }
                        }

                        activated(currentIndex)
                    }

                    id: languageComboBox
                    textRole: "text"
                    model: ListModel {
                        id: languageListModel
                        ListElement {
                            text: qsTr("Automatic")
                            val: StreamingPreferences.LANG_AUTO
                        }
                        ListElement {
                            text: "Deutsch" // German
                            val: StreamingPreferences.LANG_DE
                        }
                        ListElement {
                            text: "English"
                            val: StreamingPreferences.LANG_EN
                        }
                        ListElement {
                            text: "Français" // French
                            val: StreamingPreferences.LANG_FR
                        }
                        ListElement {
                            text: "简体中文" // Simplified Chinese
                            val: StreamingPreferences.LANG_ZH_CN
                        }
                        ListElement {
                            text: "Norwegian Bokmål"
                            val: StreamingPreferences.LANG_NB_NO
                        }
                        ListElement {
                            text: "русский" // Russian
                            val: StreamingPreferences.LANG_RU
                        }
                        ListElement {
                            text: "Español" // Spanish
                            val: StreamingPreferences.LANG_ES
                        }
                        ListElement {
                            text: "日本語" // Japanese
                            val: StreamingPreferences.LANG_JA
                        }
                        ListElement {
                            text: "Tiếng Việt" // Vietnamese
                            val: StreamingPreferences.LANG_VI
                        }
                        ListElement {
                            text: "ภาษาไทย" // Thai
                            val: StreamingPreferences.LANG_TH
                        }
                        ListElement {
                            text: "한국어" // Korean
                            val: StreamingPreferences.LANG_KO
                        }
                        ListElement {
                            text: "Magyar" // Hungarian
                            val: StreamingPreferences.LANG_HU
                        }
                        ListElement {
                            text: "Nederlands" // Dutch
                            val: StreamingPreferences.LANG_NL
                        }
                        ListElement {
                            text: "Svenska" // Swedish
                            val: StreamingPreferences.LANG_SV
                        }
                        ListElement {
                            text: "Türkçe" // Turkish
                            val: StreamingPreferences.LANG_TR
                        }
                        /* ListElement {
                            text: "Українська" // Ukrainian
                            val: StreamingPreferences.LANG_UK
                        } */
                        ListElement {
                            text: "繁體中文" // Traditional Chinese
                            val: StreamingPreferences.LANG_ZH_TW
                        }
                        ListElement {
                            text: "Português" // Portuguese
                            val: StreamingPreferences.LANG_PT
                        }
                        ListElement {
                            text: "Português do Brasil" // Brazilian Portuguese
                            val: StreamingPreferences.LANG_PT_BR
                        }
                        ListElement {
                            text: "Ελληνικά" // Greek
                            val: StreamingPreferences.LANG_EL
                        }
                        ListElement {
                            text: "Italiano" // Italian
                            val: StreamingPreferences.LANG_IT
                        }
                        /* ListElement {
                            text: "हिन्दी, हिंदी" // Hindi
                            val: StreamingPreferences.LANG_HI
                        } */
                        ListElement {
                            text: "Język polski" // Polish
                            val: StreamingPreferences.LANG_PL
                        }
                        ListElement {
                            text: "Čeština" // Czech
                            val: StreamingPreferences.LANG_CS
                        }
                        /* ListElement {
                            text: "עִבְרִית" // Hebrew
                            val: StreamingPreferences.LANG_HE
                        } */
                        /* ListElement {
                            text: "کرمانجیی خواروو" // Central Kurdish
                            val: StreamingPreferences.LANG_CKB
                        } */
                        /* ListElement {
                            text: "Lietuvių kalba" // Lithuanian
                            val: StreamingPreferences.LANG_LT
                        } */
                        /* ListElement {
                            text: "Eesti" // Estonian
                            val: StreamingPreferences.LANG_ET
                        } */
                        ListElement {
                            text: "Български" // Bulgarian
                            val: StreamingPreferences.LANG_BG
                        }
                        /* ListElement {
                            text: "Esperanto"
                            val: StreamingPreferences.LANG_EO
                        } */
                        ListElement {
                            text: "தமிழ்" // Tamil
                            val: StreamingPreferences.LANG_TA
                        }
                    }
                    // ::onActivated must be used, as it only listens for when the index is changed by a human
                    onActivated : {
                        // Retranslating is expensive, so only do it if the language actually changed
                        var new_language = languageListModel.get(currentIndex).val
                        if (StreamingPreferences.language !== new_language) {
                            StreamingPreferences.language = languageListModel.get(currentIndex).val
                            if (!StreamingPreferences.retranslate()) {
                                ToolTip.show(qsTr("You must restart Moonlight for this change to take effect"), 5000)
                            }
                            else {
                                // Force the back operation to pop any AppView pages that exist.
                                // The AppView stops working after retranslate() for some reason.
                                window.clearOnBack = true

                                // Signal other controls to adjust their text
                                languageChanged()
                            }
                        }
                    }
                }

                Label {
                    width: parent.width
                    id: uiDisplayModeTitle
                    text: qsTr("GUI display mode")
                    font.pointSize: 12
                    wrapMode: Text.Wrap
                    visible: SystemProperties.hasDesktopEnvironment
                }

                AutoResizingComboBox {
                    // ignore setting the index at first, and actually set it when the component is loaded
                    Component.onCompleted: {
                        if (!visible) {
                            // Do nothing if the control won't even be visible
                            return
                        }

                        var saved_uidisplaymode = StreamingPreferences.uiDisplayMode
                        currentIndex = 0
                        for (var i = 0; i < uiDisplayModeListModel.count; i++) {
                            var el_uidisplaymode = uiDisplayModeListModel.get(i).val;
                            if (saved_uidisplaymode === el_uidisplaymode) {
                                currentIndex = i
                                break
                            }
                        }

                        activated(currentIndex)
                    }

                    id: uiDisplayModeComboBox
                    visible: SystemProperties.hasDesktopEnvironment
                    textRole: "text"
                    model: ListModel {
                        id: uiDisplayModeListModel
                        ListElement {
                            text: qsTr("Windowed")
                            val: StreamingPreferences.UI_WINDOWED
                        }
                        ListElement {
                            text: qsTr("Maximized")
                            val: StreamingPreferences.UI_MAXIMIZED
                        }   
                        ListElement {
                            text: qsTr("Fullscreen")
                            val: StreamingPreferences.UI_FULLSCREEN
                        }
                    }
                    // ::onActivated must be used, as it only listens for when the index is changed by a human
                    onActivated : {
                        StreamingPreferences.uiDisplayMode = uiDisplayModeListModel.get(currentIndex).val
                    }
                }

                CheckBox {
                    id: connectionWarningsCheck
                    width: parent.width
                    text: qsTr("Show connection quality warnings")
                    font.pointSize: 12
                    checked: StreamingPreferences.connectionWarnings
                    onCheckedChanged: {
                        StreamingPreferences.connectionWarnings = checked
                    }
                }

                CheckBox {
                    id: hideVrrBufferWarningsCheck
                    width: parent.width
                    text: qsTr("Hide VRR buffer limit warnings")
                    font.pointSize: 12
                    visible: StreamingPreferences.enableVrr
                    checked: StreamingPreferences.hideVrrBufferWarnings
                    onCheckedChanged: {
                        StreamingPreferences.hideVrrBufferWarnings = checked
                    }
                }

                CheckBox {
                    id: configurationWarningsCheck
                    width: parent.width
                    text: qsTr("Show configuration warnings")
                    font.pointSize: 12
                    checked: StreamingPreferences.configurationWarnings
                    onCheckedChanged: {
                        StreamingPreferences.configurationWarnings = checked
                    }
                }

                CheckBox {
                    visible: SystemProperties.hasDiscordIntegration
                    id: discordPresenceCheck
                    width: parent.width
                    text: qsTr("Discord Rich Presence integration")
                    font.pointSize: 12
                    checked: StreamingPreferences.richPresence
                    onCheckedChanged: {
                        StreamingPreferences.richPresence = checked
                    }

                    ToolTip.delay: 1000
                    ToolTip.timeout: 5000
                    ToolTip.visible: hovered
                    ToolTip.text: qsTr("Updates your Discord status to display the name of the game you're streaming.")
                }

                CheckBox {
                    id: keepAwakeCheck
                    width: parent.width
                    text: qsTr("Keep the display awake while streaming")
                    font.pointSize: 12
                    checked: StreamingPreferences.keepAwake
                    onCheckedChanged: {
                        StreamingPreferences.keepAwake = checked
                    }

                    ToolTip.delay: 1000
                    ToolTip.timeout: 5000
                    ToolTip.visible: hovered
                    ToolTip.text: qsTr("Prevents the screensaver from starting or the display from going to sleep while streaming.")
                }

                CheckBox {
                    id: openLastPcCheck
                    width: parent.width
                    text: qsTr("Open last PC on startup")
                    font.pointSize: 12
                    checked: StreamingPreferences.openLastPc
                    onCheckedChanged: {
                        StreamingPreferences.openLastPc = checked
                    }

                    ToolTip.delay: 1000
                    ToolTip.timeout: 5000
                    ToolTip.visible: hovered
                    ToolTip.text: qsTr("Open the last PC’s app list if it is online and paired. Never wake the PC or launch an app automatically.")
                }

                CheckBox {
                    id: uiGamepadNavigationCheck
                    objectName: "uiGamepadNavigationCheck"
                    width: parent.width
                    text: qsTr("Navigate the UI with a gamepad")
                    font.pointSize: 12
                    checked: StreamingPreferences.uiGamepadNavigation
                    onCheckedChanged: {
                        StreamingPreferences.uiGamepadNavigation = checked
                    }

                    ToolTip.delay: 1000
                    ToolTip.timeout: 5000
                    ToolTip.visible: hovered
                    ToolTip.text: qsTr("Lets a gamepad move around and select things in Moonlight's windows. Gamepads still work while streaming when this is off.")
                }
            }
        }
    }

    Column {
        padding: 10
        rightPadding: 20
        anchors.left: settingsColumn1.right
        id: settingsColumn2
        width: settingsPage.width / 2
        spacing: 15

        GroupBox {
            id: inputSettingsGroupBox
            width: (parent.width - (parent.leftPadding + parent.rightPadding))
            padding: 12
            title: "<font color=\"skyblue\">" + qsTr("Input Settings") + "</font>"
            font.pointSize: 12

            Column {
                anchors.fill: parent
                spacing: 5

                CheckBox {
                    id: absoluteMouseCheck
                    hoverEnabled: true
                    width: parent.width
                    text: qsTr("Optimize mouse for remote desktop instead of games")
                    font.pointSize:  12
                    checked: StreamingPreferences.absoluteMouseMode
                    onCheckedChanged: {
                        StreamingPreferences.absoluteMouseMode = checked
                    }

                    ToolTip.delay: 1000
                    ToolTip.timeout: 10000
                    ToolTip.visible: hovered
                    ToolTip.text: qsTr("This enables seamless mouse control without capturing the client's mouse cursor. It is ideal for remote desktop usage but will not work in most games.") + " " +
                                  (Qt.platform.os == "osx" ?
                                       qsTr("You can toggle this while streaming using Control+Option+Shift+M.") :
                                       qsTr("You can toggle this while streaming using Ctrl+Alt+Shift+M.")) + "\n\n" +
                                  qsTr("NOTE: Due to a bug in GeForce Experience, this option may not work properly if your host PC has multiple monitors.")
                }

                // Pointer region lock for absolute mouse mode (after qiin2333/moonlight-qt e59630a8).
                // Automatic is the stock rule; the in-stream shortcut still overrides it per session.
                Label {
                    width: parent.width
                    id: pointerRegionLockTitle
                    text: qsTr("Pointer region lock")
                    font.pointSize: 12
                    wrapMode: Text.Wrap
                }

                AutoResizingComboBox {
                    // ignore setting the index at first, and actually set it when the component is loaded
                    Component.onCompleted: {
                        var saved = StreamingPreferences.pointerRegionLockMode

                        currentIndex = 0
                        for (var i = 0; i < pointerRegionLockListModel.count; i++) {
                            if (pointerRegionLockListModel.get(i).val === saved) {
                                currentIndex = i
                                break
                            }
                        }

                        activated(currentIndex)
                    }

                    id: pointerRegionLockComboBox
                    // Only meaningful in absolute mouse mode (as in the original's controlEnabled)
                    enabled: absoluteMouseCheck.checked
                    textRole: "text"
                    model: ListModel {
                        id: pointerRegionLockListModel
                        ListElement {
                            text: qsTr("Automatic")
                            val: StreamingPreferences.PRL_AUTO
                        }
                        ListElement {
                            text: qsTr("Off")
                            val: StreamingPreferences.PRL_OFF
                        }
                        ListElement {
                            text: qsTr("Always")
                            val: StreamingPreferences.PRL_ALWAYS
                        }
                    }
                    // ::onActivated must be used, as it only listens for when the index is changed by a human
                    onActivated : {
                        StreamingPreferences.pointerRegionLockMode = pointerRegionLockListModel.get(currentIndex).val
                    }

                    ToolTip.delay: 1000
                    ToolTip.timeout: 10000
                    ToolTip.visible: hovered
                    ToolTip.text: qsTr("Keeps the mouse pointer inside the video while the mouse is optimized for remote desktop. Automatic locks it in fullscreen when there is only one display (or in exclusive fullscreen). Off never locks it; Always also locks it in a window.") + " " +
                                  (Qt.platform.os == "osx" ?
                                       qsTr("You can toggle the lock while streaming using Control+Option+Shift+L.") :
                                       qsTr("You can toggle the lock while streaming using Ctrl+Alt+Shift+L."))
                }

                Row {
                    spacing: 5
                    width: parent.width

                    CheckBox {
                        id: captureSysKeysCheck
                        hoverEnabled: true
                        text: qsTr("Capture system keyboard shortcuts")
                        font.pointSize: 12
                        enabled: SystemProperties.hasDesktopEnvironment
                        checked: StreamingPreferences.captureSysKeysMode !== StreamingPreferences.CSK_OFF || !SystemProperties.hasDesktopEnvironment

                        ToolTip.delay: 1000
                        ToolTip.timeout: 10000
                        ToolTip.visible: hovered
                        ToolTip.text: qsTr("This enables the capture of system-wide keyboard shortcuts like Alt+Tab that would normally be handled by the client OS while streaming.") + "\n\n" +
                                      qsTr("NOTE: Certain keyboard shortcuts like Ctrl+Alt+Del on Windows cannot be intercepted by any application, including Moonlight.")
                    }

                    AutoResizingComboBox {
                        // ignore setting the index at first, and actually set it when the component is loaded
                        Component.onCompleted: {
                            if (!visible) {
                                // Do nothing if the control won't even be visible
                                return
                            }

                            var saved_syskeysmode = StreamingPreferences.captureSysKeysMode
                            currentIndex = 0
                            for (var i = 0; i < captureSysKeysModeListModel.count; i++) {
                                var el_syskeysmode = captureSysKeysModeListModel.get(i).val;
                                if (saved_syskeysmode === el_syskeysmode) {
                                    currentIndex = i
                                    break
                                }
                            }

                            activated(currentIndex)
                        }

                        enabled: captureSysKeysCheck.checked && captureSysKeysCheck.enabled
                        textRole: "text"
                        model: ListModel {
                            id: captureSysKeysModeListModel
                            ListElement {
                                text: qsTr("in fullscreen")
                                val: StreamingPreferences.CSK_FULLSCREEN
                            }
                            ListElement {
                                text: qsTr("always")
                                val: StreamingPreferences.CSK_ALWAYS
                            }
                        }

                        function updatePref() {
                            if (!captureSysKeysCheck.enabled) {
                                return
                            }

                            if (!enabled) {
                                StreamingPreferences.captureSysKeysMode = StreamingPreferences.CSK_OFF
                            }
                            else {
                                StreamingPreferences.captureSysKeysMode = captureSysKeysModeListModel.get(currentIndex).val
                            }
                        }

                        // ::onActivated must be used, as it only listens for when the index is changed by a human
                        onActivated: {
                            updatePref()
                        }

                        // This handles transition of the checkbox state
                        onEnabledChanged: {
                            updatePref()
                        }
                    }
                }

                CheckBox {
                    id: absoluteTouchCheck
                    hoverEnabled: true
                    width: parent.width
                    text: qsTr("Use touchscreen as a virtual trackpad")
                    font.pointSize:  12
                    checked: !StreamingPreferences.absoluteTouchMode
                    onCheckedChanged: {
                        StreamingPreferences.absoluteTouchMode = !checked
                    }

                    ToolTip.delay: 1000
                    ToolTip.timeout: 5000
                    ToolTip.visible: hovered
                    ToolTip.text: qsTr("When checked, the touchscreen acts like a trackpad. When unchecked, the touchscreen will directly control the mouse pointer.")
                }

                CheckBox {
                    id: stylusAsPenCheck
                    hoverEnabled: true
                    width: parent.width
                    text: qsTr("Treat stylus as pen")
                    font.pointSize: 12
                    visible: Qt.platform.os === "windows"
                    checked: StreamingPreferences.stylusAsPen
                    onCheckedChanged: {
                        StreamingPreferences.stylusAsPen = checked
                    }

                    ToolTip.delay: 1000
                    ToolTip.timeout: 10000
                    ToolTip.visible: hovered
                    ToolTip.text: qsTr("Sends a pen or drawing tablet to the host as a pen, with pressure, tilt, eraser, side buttons and hover, when the host supports pen input (Sunshine). When unchecked, or with a host without pen support, the pen moves the mouse pointer.") + "\n\n" +
                                  qsTr("Takes effect at the start of the next stream.")
                }

                CheckBox {
                    id: swapMouseButtonsCheck
                    hoverEnabled: true
                    width: parent.width
                    text: qsTr("Swap left and right mouse buttons")
                    font.pointSize:  12
                    checked: StreamingPreferences.swapMouseButtons
                    onCheckedChanged: {
                        StreamingPreferences.swapMouseButtons = checked
                    }
                }

                CheckBox {
                    id: reverseScrollButtonsCheck
                    hoverEnabled: true
                    width: parent.width
                    text: qsTr("Reverse mouse scrolling direction")
                    font.pointSize: 12
                    checked: StreamingPreferences.reverseScrollDirection
                    onCheckedChanged: {
                        StreamingPreferences.reverseScrollDirection = checked
                    }
                }
            }
        }

        GroupBox {
            id: gamepadSettingsGroupBox
            width: (parent.width - (parent.leftPadding + parent.rightPadding))
            padding: 12
            title: "<font color=\"skyblue\">" + qsTr("Gamepad Settings") + "</font>"
            font.pointSize: 12

            Column {
                anchors.fill: parent
                spacing: 5

                CheckBox {
                    id: swapFaceButtonsCheck
                    width: parent.width
                    text: qsTr("Swap A/B and X/Y gamepad buttons")
                    font.pointSize: 12
                    checked: StreamingPreferences.swapFaceButtons
                    onCheckedChanged: {
                        StreamingPreferences.swapFaceButtons = checked
                    }

                    ToolTip.delay: 1000
                    ToolTip.timeout: 5000
                    ToolTip.visible: hovered
                    ToolTip.text: qsTr("This switches gamepads into a Nintendo-style button layout")
                }

                CheckBox {
                    id: singleControllerCheck
                    width: parent.width
                    text: qsTr("Force gamepad #1 always connected")
                    font.pointSize:  12
                    checked: !StreamingPreferences.multiController
                    onCheckedChanged: {
                        StreamingPreferences.multiController = !checked
                    }

                    ToolTip.delay: 1000
                    ToolTip.timeout: 5000
                    ToolTip.visible: hovered
                    ToolTip.text: qsTr("Forces a single gamepad to always stay connected to the host, even if no gamepads are actually connected to this PC.") + " " +
                                  qsTr("Only enable this option when streaming a game that doesn't support gamepads being connected after startup.")
                }

                CheckBox {
                    id: gamepadMouseCheck
                    hoverEnabled: true
                    width: parent.width
                    text: qsTr("Enable mouse control with gamepads by holding the 'Start' button")
                    font.pointSize: 12
                    checked: StreamingPreferences.gamepadMouse
                    onCheckedChanged: {
                        StreamingPreferences.gamepadMouse = checked
                    }
                }

                CheckBox {
                    width: parent.width
                    text: qsTr("Smooth gamepad mouse movement")
                    font.pointSize: 12
                    enabled: gamepadMouseCheck.checked
                    checked: StreamingPreferences.smoothGamepadMouse
                    onToggled: StreamingPreferences.smoothGamepadMouse = checked
                    hoverEnabled: true
                    ToolTip.visible: hovered
                    ToolTip.delay: 1000
                    ToolTip.text: qsTr("Move the pointer in finer steps with either stick. Small movements accumulate, and speed scales with stream resolution.")
                }

                CheckBox {
                    id: backgroundGamepadCheck
                    width: parent.width
                    text: qsTr("Process gamepad input when Moonlight is in the background")
                    font.pointSize: 12
                    visible: SystemProperties.hasDesktopEnvironment
                    checked: StreamingPreferences.backgroundGamepad
                    onCheckedChanged: {
                        StreamingPreferences.backgroundGamepad = checked
                    }

                    ToolTip.delay: 1000
                    ToolTip.timeout: 5000
                    ToolTip.visible: hovered
                    ToolTip.text: qsTr("Allows Moonlight to capture gamepad inputs even if it's not the current window in focus")
                }

                CheckBox {
                    id: gamepadPollThreadCheck
                    width: parent.width
                    text: qsTr("Read controllers on their own thread")
                    font.pointSize: 12
                    checked: StreamingPreferences.gamepadPollThread
                    onCheckedChanged: {
                        StreamingPreferences.gamepadPollThread = checked
                    }

                    ToolTip.delay: 1000
                    ToolTip.timeout: 5000
                    ToolTip.visible: hovered
                    ToolTip.text: qsTr("Reads gamepads every quarter millisecond on a thread of their own instead of every millisecond with the rest of the stream, so a press reaches the host a little sooner. Costs some CPU while a gamepad is connected. Takes effect at the next stream.")
                }

                CheckBox {
                    id: dualSenseHapticsCheck
                    width: parent.width
                    text: qsTr("Native DualSense haptics and speaker audio (Vibeshine hosts)")
                    font.pointSize: 12
                    // Waveform/speaker backends: WASAPI/HID (Windows), ALSA/hidraw (Linux),
                    // CoreAudio/IOHID (macOS)
                    visible: Qt.platform.os === "windows" || Qt.platform.os === "linux" || Qt.platform.os === "osx"
                    checked: StreamingPreferences.dualSenseHaptics
                    onCheckedChanged: {
                        StreamingPreferences.dualSenseHaptics = checked
                    }

                    ToolTip.delay: 1000
                    ToolTip.timeout: 5000
                    ToolTip.visible: hovered
                    ToolTip.text: qsTr("Plays the host's DualSense voice-coil haptics and controller speaker audio on a DualSense or DualSense Edge connected over USB or Bluetooth. Hosts without support fall back to normal rumble.")
                }

                // Rumble feel and controller rumble intensity: same setting names, values,
                // defaults and wording as the Android client (after DELOS-STREAM/DELOS-android)
                Label {
                    width: parent.width
                    id: rumbleFeelTitle
                    text: qsTr("Rumble feel")
                    font.pointSize: 12
                    wrapMode: Text.Wrap
                }

                AutoResizingComboBox {
                    // ignore setting the index at first, and actually set it when the component is loaded
                    Component.onCompleted: {
                        var saved = StreamingPreferences.rumbleFeel

                        currentIndex = 0
                        for (var i = 0; i < rumbleFeelListModel.count; i++) {
                            if (rumbleFeelListModel.get(i).val === saved) {
                                currentIndex = i
                                break
                            }
                        }

                        activated(currentIndex)
                    }

                    id: rumbleFeelComboBox
                    textRole: "text"
                    model: ListModel {
                        id: rumbleFeelListModel
                        // Values are the stored identities shared with Android/DELOS; never rename them
                        ListElement {
                            text: qsTr("Original")
                            val: "ORIGINAL"
                        }
                        ListElement {
                            text: qsTr("Haptic")
                            val: "haptic"
                        }
                    }
                    // ::onActivated must be used, as it only listens for when the index is changed by a human
                    onActivated : {
                        StreamingPreferences.rumbleFeel = rumbleFeelListModel.get(currentIndex).val
                    }

                    ToolTip.delay: 1000
                    ToolTip.timeout: 5000
                    ToolTip.visible: hovered
                    ToolTip.text: qsTr("How game rumble feels on the controller. Original plays it as the host sends it. Haptic lifts quiet detail and preserves short transients for a crisp, DualSense-like feel.")
                }

                Label {
                    width: parent.width
                    id: controllerRumbleIntensityTitle
                    text: qsTr("Controller rumble intensity: %1%").arg(controllerRumbleIntensitySlider.value)
                    font.pointSize: 12
                    wrapMode: Text.Wrap
                }

                Slider {
                    id: controllerRumbleIntensitySlider
                    width: Math.min(parent.width, 400)
                    from: 0
                    to: 200
                    stepSize: 5
                    snapMode: "SnapAlways"
                    value: StreamingPreferences.controllerRumbleIntensity
                    onMoved: {
                        StreamingPreferences.controllerRumbleIntensity = value
                    }

                    ToolTip.delay: 1000
                    ToolTip.timeout: 5000
                    ToolTip.visible: hovered
                    ToolTip.text: qsTr("Scales controller and trigger rumble after Rumble feel. 100% is original strength; 0% turns it off. Does not change native DualSense haptics.")
                }

                // Stick outer dead zone and trigger dead zone: same names, ranges and wording on
                // every client (after RamazanKara/nightjar); both off (0%) by default
                Label {
                    width: parent.width
                    id: stickOuterDeadzoneTitle
                    text: qsTr("Stick outer dead zone: %1%").arg(stickOuterDeadzoneSlider.value)
                    font.pointSize: 12
                    wrapMode: Text.Wrap
                }

                Slider {
                    id: stickOuterDeadzoneSlider
                    width: Math.min(parent.width, 400)
                    from: 0
                    to: 50
                    stepSize: 1
                    snapMode: "SnapAlways"
                    value: StreamingPreferences.stickOuterDeadzone
                    onMoved: {
                        StreamingPreferences.stickOuterDeadzone = value
                    }

                    ToolTip.delay: 1000
                    ToolTip.timeout: 5000
                    ToolTip.visible: hovered
                    ToolTip.text: qsTr("Reaches full stick deflection before the physical edge. Raise it if a worn stick falls short of full speed at the rim; it leaves less room for fine aim near the edge, so leave it at 0% otherwise.")
                }

                Label {
                    width: parent.width
                    id: triggerDeadzoneTitle
                    text: qsTr("Trigger dead zone: %1%").arg(triggerDeadzoneSlider.value)
                    font.pointSize: 12
                    wrapMode: Text.Wrap
                }

                Slider {
                    id: triggerDeadzoneSlider
                    width: Math.min(parent.width, 400)
                    from: 0
                    to: 30
                    stepSize: 1
                    snapMode: "SnapAlways"
                    value: StreamingPreferences.triggerDeadzone
                    onMoved: {
                        StreamingPreferences.triggerDeadzone = value
                    }

                    ToolTip.delay: 1000
                    ToolTip.timeout: 5000
                    ToolTip.visible: hovered
                    ToolTip.text: qsTr("Ignores light trigger presses; the rest of the travel is stretched so a full pull still sends full. Raise it if a resting trigger presses by itself. Games can add their own dead zone on top.")
                }

                CheckBox {
                    id: steamControllerCheck
                    hoverEnabled: true
                    width: parent.width
                    text: qsTr("Drive a Steam Controller (2026) directly (USB, wireless puck or Bluetooth LE)")
                    font.pointSize: 12
                    checked: StreamingPreferences.steamControllerDriver
                    onCheckedChanged: {
                        StreamingPreferences.steamControllerDriver = checked
                    }

                    ToolTip.delay: 1000
                    ToolTip.timeout: 10000
                    ToolTip.visible: hovered
                    ToolTip.text: qsTr("Announces a Steam Controller (2026) on a USB cable, the wireless puck or Bluetooth LE to the host as a Steam Controller with both trackpads, gyro, grip sensors, battery and Steam haptics, and relays its firmware attributes. Hosts without Steam Controller support see a standard controller. Other controllers are not affected.") + " " +
                                  qsTr("A client PC running Steam owns the controller first; close Steam or stop Steam Input for it.") + "\n\n" +
                                  qsTr("NEVER start a controller firmware update from Steam while streaming. The update would target the virtual controller on the host, not the real controller; it cannot succeed and may leave Steam confused. Update firmware with the controller connected directly to a PC running Steam.")
                }

                CheckBox {
                    id: steamControllerMotionCheck
                    hoverEnabled: true
                    width: parent.width
                    enabled: steamControllerCheck.checked
                    text: qsTr("Steam Controller: gyro and accelerometer")
                    font.pointSize: 12
                    checked: StreamingPreferences.steamControllerMotion
                    onCheckedChanged: {
                        StreamingPreferences.steamControllerMotion = checked
                    }

                    ToolTip.delay: 1000
                    ToolTip.timeout: 5000
                    ToolTip.visible: hovered
                    ToolTip.text: qsTr("Asks the firmware for the raw IMU and advertises motion to the host; the host decides when it wants the reports.")
                }

                CheckBox {
                    id: steamControllerSplitPadsCheck
                    hoverEnabled: true
                    width: parent.width
                    enabled: steamControllerCheck.checked
                    text: qsTr("Steam Controller: trackpads as DualShock touchpad halves")
                    font.pointSize: 12
                    checked: StreamingPreferences.steamControllerSplitPads
                    onCheckedChanged: {
                        StreamingPreferences.steamControllerSplitPads = checked
                    }

                    ToolTip.delay: 1000
                    ToolTip.timeout: 5000
                    ToolTip.visible: hovered
                    ToolTip.text: qsTr("Sends the left pad as finger 0 in the left half and the right pad as finger 1 in the right half of one touchpad, which a DualShock 4 emulation splits back.") + " " +
                                  qsTr("Turn it off only for a host that understands two touchpads.")
                }

                Label {
                    width: parent.width
                    text: qsTr("Steam Controller: grip buttons (L4 L5 R4 R5)")
                    font.pointSize: 12
                    wrapMode: Text.Wrap
                    enabled: steamControllerCheck.checked
                }

                AutoResizingComboBox {
                    id: steamControllerGripsComboBox
                    enabled: steamControllerCheck.checked
                    textRole: "text"

                    // ignore setting the index at first, and actually set it when the component is loaded
                    Component.onCompleted: {
                        var saved_grips = StreamingPreferences.steamControllerGrips
                        currentIndex = 0
                        for (var i = 0; i < steamControllerGripsListModel.count; i++) {
                            var el_grips = steamControllerGripsListModel.get(i).val;
                            if (saved_grips === el_grips) {
                                currentIndex = i
                                break
                            }
                        }
                        activated(currentIndex)
                    }

                    model: ListModel {
                        id: steamControllerGripsListModel
                        ListElement {
                            text: qsTr("Paddles 1–4 (Xbox Elite style)")
                            val: StreamingPreferences.SCG_PADDLES
                        }
                        ListElement {
                            text: qsTr("DualShock extras: L4 Share, R4 touchpad click, L5 L3, R5 R3")
                            val: StreamingPreferences.SCG_DS4
                        }
                        ListElement {
                            text: qsTr("Off")
                            val: StreamingPreferences.SCG_OFF
                        }
                    }

                    // ::onActivated must be used, as it only listens for when the index is changed by a human
                    onActivated: {
                        StreamingPreferences.steamControllerGrips = steamControllerGripsListModel.get(currentIndex).val
                    }
                }

                Label {
                    width: parent.width
                    text: qsTr("Steam Controller: rumble hold limit")
                    font.pointSize: 12
                    wrapMode: Text.Wrap
                    enabled: steamControllerCheck.checked
                }

                AutoResizingComboBox {
                    id: steamControllerRumbleHoldComboBox
                    enabled: steamControllerCheck.checked
                    textRole: "text"

                    Component.onCompleted: {
                        var saved_hold = StreamingPreferences.steamControllerRumbleHold
                        currentIndex = 1
                        for (var i = 0; i < steamControllerRumbleHoldListModel.count; i++) {
                            if (saved_hold === steamControllerRumbleHoldListModel.get(i).val) {
                                currentIndex = i
                                break
                            }
                        }
                        activated(currentIndex)
                    }

                    model: ListModel {
                        id: steamControllerRumbleHoldListModel
                        ListElement {
                            text: qsTr("0.25 s")
                            val: 250
                        }
                        ListElement {
                            text: qsTr("0.5 s (default)")
                            val: 500
                        }
                        ListElement {
                            text: qsTr("1 s")
                            val: 1000
                        }
                        ListElement {
                            text: qsTr("2 s")
                            val: 2000
                        }
                        ListElement {
                            text: qsTr("Until the host says stop")
                            val: 0
                        }
                    }

                    onActivated: {
                        StreamingPreferences.steamControllerRumbleHold = steamControllerRumbleHoldListModel.get(currentIndex).val
                    }

                    ToolTip.delay: 1000
                    ToolTip.timeout: 5000
                    ToolTip.visible: hovered
                    ToolTip.text: qsTr("This limit applies only to Steam rumble reports. Ordinary game rumble stops when the host sends a stop or after 30 seconds.")
                }

                CheckBox {
                    id: steamControllerStickStretchCheck
                    hoverEnabled: true
                    width: parent.width
                    enabled: steamControllerCheck.checked
                    text: qsTr("Steam Controller: stretch sticks to a full circle")
                    font.pointSize: 12
                    checked: StreamingPreferences.steamControllerStickStretch
                    onCheckedChanged: {
                        StreamingPreferences.steamControllerStickStretch = checked
                    }

                    ToolTip.delay: 1000
                    ToolTip.timeout: 5000
                    ToolTip.visible: hovered
                    ToolTip.text: qsTr("Divides each stick axis by the largest deflection seen this session and clamps to the unit circle. Off by default: Steam's own calibration expects the controller's native range.")
                }

                Label {
                    width: parent.width
                    text: qsTr("Steam Controller over Bluetooth LE: pad click boost")
                    font.pointSize: 12
                    wrapMode: Text.Wrap
                    enabled: steamControllerCheck.checked
                }

                AutoResizingComboBox {
                    id: steamControllerHapticBoostComboBox
                    enabled: steamControllerCheck.checked
                    textRole: "text"

                    Component.onCompleted: {
                        var saved_boost = StreamingPreferences.steamControllerHapticBoost
                        currentIndex = 0
                        for (var i = 0; i < steamControllerHapticBoostListModel.count; i++) {
                            if (saved_boost === steamControllerHapticBoostListModel.get(i).val) {
                                currentIndex = i
                                break
                            }
                        }
                        activated(currentIndex)
                    }

                    model: ListModel {
                        id: steamControllerHapticBoostListModel
                        ListElement {
                            text: qsTr("As the host sends it (default)")
                            val: 0
                        }
                        ListElement {
                            text: qsTr("+6 dB")
                            val: 6
                        }
                        ListElement {
                            text: qsTr("+12 dB")
                            val: 12
                        }
                        ListElement {
                            text: qsTr("+20 dB (everything at the ceiling)")
                            val: 20
                        }
                    }

                    onActivated: {
                        StreamingPreferences.steamControllerHapticBoost = steamControllerHapticBoostListModel.get(currentIndex).val
                    }

                    ToolTip.delay: 1000
                    ToolTip.timeout: 5000
                    ToolTip.visible: hovered
                    ToolTip.text: qsTr("Bluetooth LE only: added to the gain of Steam's trackpad tick and click commands, clamped to the firmware's +6 dB ceiling. USB and puck links are not affected.")
                }

                Label {
                    width: parent.width
                    text: qsTr("Steam Controller over Bluetooth LE: pad slide pulse length")
                    font.pointSize: 12
                    wrapMode: Text.Wrap
                    enabled: steamControllerCheck.checked
                }

                AutoResizingComboBox {
                    id: steamControllerHapticPulseScaleComboBox
                    enabled: steamControllerCheck.checked
                    textRole: "text"

                    Component.onCompleted: {
                        var saved_scale = StreamingPreferences.steamControllerHapticPulseScale
                        currentIndex = 0
                        for (var i = 0; i < steamControllerHapticPulseScaleListModel.count; i++) {
                            if (saved_scale === steamControllerHapticPulseScaleListModel.get(i).val) {
                                currentIndex = i
                                break
                            }
                        }
                        activated(currentIndex)
                    }

                    model: ListModel {
                        id: steamControllerHapticPulseScaleListModel
                        ListElement {
                            text: qsTr("As the host sends it (default)")
                            val: 100
                        }
                        ListElement {
                            text: qsTr("1.5x")
                            val: 150
                        }
                        ListElement {
                            text: qsTr("2x")
                            val: 200
                        }
                        ListElement {
                            text: qsTr("3x")
                            val: 300
                        }
                    }

                    onActivated: {
                        StreamingPreferences.steamControllerHapticPulseScale = steamControllerHapticPulseScaleListModel.get(currentIndex).val
                    }

                    ToolTip.delay: 1000
                    ToolTip.timeout: 5000
                    ToolTip.visible: hovered
                    ToolTip.text: qsTr("Bluetooth LE only: Steam's slide texture is 400 us pulses with no gain field, so this lengthens their on-time instead. Stops are untouched.")
                }

                Label {
                    width: parent.width
                    text: qsTr("Steam Controller over Bluetooth LE: haptic master gain (experimental)")
                    font.pointSize: 12
                    wrapMode: Text.Wrap
                    enabled: steamControllerCheck.checked
                }

                AutoResizingComboBox {
                    id: steamControllerHapticMasterGainComboBox
                    enabled: steamControllerCheck.checked
                    textRole: "text"

                    Component.onCompleted: {
                        var saved_gain = StreamingPreferences.steamControllerHapticMasterGain
                        currentIndex = 0
                        for (var i = 0; i < steamControllerHapticMasterGainListModel.count; i++) {
                            if (saved_gain === steamControllerHapticMasterGainListModel.get(i).val) {
                                currentIndex = i
                                break
                            }
                        }
                        activated(currentIndex)
                    }

                    model: ListModel {
                        id: steamControllerHapticMasterGainListModel
                        ListElement {
                            text: qsTr("Firmware default (default)")
                            val: 0
                        }
                        ListElement {
                            text: qsTr("+6 dB")
                            val: 6
                        }
                        ListElement {
                            text: qsTr("+12 dB")
                            val: 12
                        }
                    }

                    onActivated: {
                        StreamingPreferences.steamControllerHapticMasterGain = steamControllerHapticMasterGainListModel.get(currentIndex).val
                    }

                    ToolTip.delay: 1000
                    ToolTip.timeout: 5000
                    ToolTip.visible: hovered
                    ToolTip.text: qsTr("Bluetooth LE only: written as the firmware's haptic master gain setting (76) with the link's own settings and cleared at stream end. Steam never writes it; if the firmware honours it, everything gets stronger and the two knobs above are unnecessary.")
                }
            }
        }

        GroupBox {
            id: advancedSettingsGroupBox
            width: (parent.width - (parent.leftPadding + parent.rightPadding))
            padding: 12
            title: "<font color=\"skyblue\">" + qsTr("Advanced Settings") + "</font>"
            font.pointSize: 12

            Column {
                anchors.fill: parent
                spacing: 5

                Label {
                    width: parent.width
                    id: resVDSTitle
                    text: qsTr("Video decoder")
                    font.pointSize: 12
                    wrapMode: Text.Wrap
                }

                AutoResizingComboBox {
                    // ignore setting the index at first, and actually set it when the component is loaded
                    Component.onCompleted: {
                        var saved_vds = StreamingPreferences.videoDecoderSelection
                        currentIndex = 0
                        for (var i = 0; i < decoderListModel.count; i++) {
                            var el_vds = decoderListModel.get(i).val;
                            if (saved_vds === el_vds) {
                                currentIndex = i
                                break
                            }
                        }
                        activated(currentIndex)
                    }

                    id: decoderComboBox
                    textRole: "text"
                    model: ListModel {
                        id: decoderListModel
                        ListElement {
                            text: qsTr("Automatic (Recommended)")
                            val: StreamingPreferences.VDS_AUTO
                        }
                        ListElement {
                            text: qsTr("Force software decoding")
                            val: StreamingPreferences.VDS_FORCE_SOFTWARE
                        }
                        ListElement {
                            text: qsTr("Force hardware decoding")
                            val: StreamingPreferences.VDS_FORCE_HARDWARE
                        }
                    }
                    // ::onActivated must be used, as it only listens for when the index is changed by a human
                    onActivated: {
                        if (enabled) {
                            StreamingPreferences.videoDecoderSelection = decoderListModel.get(currentIndex).val
                        }
                    }
                }

                Label {
                    width: parent.width
                    id: rendererTitle
                    text: qsTr("Renderer")
                    font.pointSize: 12
                    wrapMode: Text.Wrap
                    visible: SystemProperties.isDarwin
                }

                AutoResizingComboBox {
                    // ignore setting the index at first, and actually set it when the component is loaded
                    Component.onCompleted: {
                        var saved_rs = StreamingPreferences.rendererSelection

                        // Default to Automatic
                        currentIndex = 0

                        for(var i = 0; i < rendererListModel.count; i++) {
                            var el_rs = rendererListModel.get(i).val;
                            if (saved_rs === el_rs) {
                                currentIndex = i
                                break
                            }
                        }

                        activated(currentIndex)
                    }

                    id: rendererComboBox
                    visible: SystemProperties.isDarwin
                    textRole: "text"
                    model: ListModel {
                        id: rendererListModel
                        ListElement {
                            text: qsTr("Automatic (Recommended)")
                            val: StreamingPreferences.RS_AUTO
                        }
                        ListElement {
                            text: "Vulkan"
                            val: StreamingPreferences.RS_VULKAN
                        }
                        ListElement {
                            text: "Metal"
                            val: StreamingPreferences.RS_METAL
                        }
                        ListElement {
                            text: "AVSampleBufferDisplayLayer"
                            val: StreamingPreferences.RS_AVSBDL
                        }
                    }
                    // ::onActivated must be used, as it only listens for when the index is changed by a human
                    onActivated : {
                        StreamingPreferences.rendererSelection = rendererListModel.get(currentIndex).val
                    }
                }

                CheckBox {
                    id: videoSuperResolutionCheck
                    width: parent.width
                    hoverEnabled: true
                    text: qsTr("Video Super Resolution (GPU upscaling)")
                    font.pointSize: 12
                    visible: Qt.platform.os === "windows" || Qt.platform.os === "linux"
                    enabled: StreamingPreferences.videoDecoderSelection !== StreamingPreferences.VDS_FORCE_SOFTWARE
                    checked: StreamingPreferences.videoSuperResolution
                    onCheckedChanged: {
                        StreamingPreferences.videoSuperResolution = checked
                    }

                    ToolTip.delay: 1000
                    ToolTip.timeout: 10000
                    ToolTip.visible: hovered
                    ToolTip.text: qsTr("Upscales the stream to the window size on the GPU when it is smaller than the display.") + "\n\n" +
                                  qsTr("Windows (D3D11): uses NVIDIA RTX Video Super Resolution or Intel Video Super Resolution for SDR streams. Enable RTX Video enhancement in the NVIDIA driver settings. Other GPUs, HDR and PyroWave streams are unaffected.") + "\n\n" +
                                  qsTr("Linux (Vulkan renderer): uses a higher-quality EWA Lanczos upscaler for SDR streams. HDR and PyroWave streams are unaffected.") + "\n\n" +
                                  qsTr("Uses more GPU power. Takes effect at the start of the next stream.")
                }

                CheckBox {
                    id: unlockBitrate
                    // Superseded: the bitrate slider always reaches 2000 Mbps (3000 with PyroWave)
                    visible: false
                    width: parent.width
                    text: qsTr("Unlock bitrate limit (Experimental)")
                    font.pointSize: 12

                    checked: StreamingPreferences.unlockBitrate
                    // The slider's range no longer depends on it: never touch the bitrate here
                    onCheckedChanged: {
                        if (StreamingPreferences.unlockBitrate != checked) {
                            StreamingPreferences.unlockBitrate = checked
                        }
                    }

                    ToolTip.delay: 1000
                    ToolTip.timeout: 5000
                    ToolTip.visible: hovered
                    ToolTip.text: qsTr("This unlocks extremely high video bitrates for use with Sunshine hosts. It should only be used when streaming over an Ethernet LAN connection.")
                }

                CheckBox {
                    id: enableMdns
                    width: parent.width
                    text: qsTr("Automatically find PCs on the local network (Recommended)")
                    font.pointSize: 12
                    checked: StreamingPreferences.enableMdns
                    onCheckedChanged: {
                        // This is called on init, so only do the work if we've
                        // actually changed the value.
                        if (StreamingPreferences.enableMdns != checked) {
                            StreamingPreferences.enableMdns = checked

                            // Restart polling so the mDNS change takes effect
                            if (window.pollingActive) {
                                ComputerManager.stopPollingAsync()
                                ComputerManager.startPolling()
                            }
                        }
                    }
                }

                CheckBox {
                    id: detectNetworkBlocking
                    width: parent.width
                    text: qsTr("Automatically detect blocked connections (Recommended)")
                    font.pointSize: 12
                    checked: StreamingPreferences.detectNetworkBlocking
                    onCheckedChanged: {
                        StreamingPreferences.detectNetworkBlocking = checked
                    }
                }

                Label {
                    text: qsTr("Video packet size")
                    font.pointSize: 12
                }

                AutoResizingComboBox {
                    id: videoPacketSize
                    objectName: "videoPacketSize"
                    readonly property var sizes: [0, 1024, 1200, 1392]
                    readonly property int selected: sizes.indexOf(StreamingPreferences.packetSize)
                    model: [qsTr("Automatic (Recommended)"), qsTr("1024 bytes"),
                            qsTr("1200 bytes"), qsTr("1392 bytes")]
                    currentIndex: selected
                    // Preserve non-preset values from an existing installation.
                    displayText: selected < 0 ? qsTr("Custom (%1 bytes)").arg(StreamingPreferences.packetSize) : currentText
                    onActivated: {
                        if (index >= 0 && index < sizes.length)
                            StreamingPreferences.packetSize = sizes[index]
                    }
                    Component.onCompleted: recalculateWidth()
                    hoverEnabled: true
                    ToolTip.delay: 1000
                    ToolTip.timeout: 6000
                    ToolTip.visible: hovered
                    ToolTip.text: qsTr("Try 1200 or 1024 bytes for bursts of packet loss over a VPN. A fixed size overrides the automatic 1024-byte limit for remote hosts. Applies on the next stream.")
                }

                CheckBox {
                    id: showPerformanceOverlay
                    width: parent.width
                    text: qsTr("Show performance stats while streaming")
                    font.pointSize: 12
                    checked: StreamingPreferences.showPerformanceOverlay
                    onCheckedChanged: {
                        StreamingPreferences.showPerformanceOverlay = checked
                    }

                    ToolTip.delay: 1000
                    ToolTip.timeout: 5000
                    ToolTip.visible: hovered
                    ToolTip.text: qsTr("Display real-time stream performance information while streaming.") + "\n\n" +
                                  (Qt.platform.os == "osx" ?
                                       qsTr("You can toggle it at any time while streaming using Control+Option+Shift+S or Select+L1+R1+X.") :
                                       qsTr("You can toggle it at any time while streaming using Ctrl+Alt+Shift+S or Select+L1+R1+X.")) + "\n\n" +
                                  qsTr("Vibeshine hosts with hardware metrics enabled also report their CPU/GPU/encoder load here.") + "\n\n" +
                                  qsTr("The performance overlay is not supported on Steam Link or Raspberry Pi.")
                }

                CheckBox {
                    id: showFrametimeGraph
                    width: parent.width
                    text: qsTr("Show frametime graph while streaming")
                    font.pointSize: 12
                    checked: StreamingPreferences.showFrametimeGraph
                    onCheckedChanged: {
                        StreamingPreferences.showFrametimeGraph = checked
                    }

                    ToolTip.delay: 1000
                    ToolTip.timeout: 10000
                    ToolTip.visible: hovered
                    ToolTip.text: qsTr("Shows planned, submitted and displayed frame intervals in separate lanes during VRR streaming, so you can see where a stutter starts. Variation under 1 ms is drawn flat.") + "\n\n" +
                                  (Qt.platform.os === "osx" ?
                                       qsTr("You can toggle it at any time while streaming using Control+Option+Shift+F or Select+L1+R1+Y (Triangle).") :
                                       qsTr("You can toggle it at any time while streaming using Ctrl+Alt+Shift+F or Select+L1+R1+Y (Triangle)."))
                }
            }
        }

        GroupBox {
            id: debugLoggingGroupBox
            width: (parent.width - (parent.leftPadding + parent.rightPadding))
            padding: 12
            title: "<font color=\"skyblue\">" + qsTr("Debug logging") + "</font>"
            font.pointSize: 12

            Column {
                anchors.fill: parent
                spacing: 5

                CheckBox {
                    id: debugLoggingCheck
                    width: parent.width
                    text: qsTr("Enable debug logging")
                    font.pointSize: 12
                    checked: DebugLogs.debugLogging
                    onCheckedChanged: {
                        DebugLogs.debugLogging = checked
                    }

                    ToolTip.delay: 1000
                    ToolTip.timeout: 10000
                    ToolTip.visible: hovered
                    ToolTip.text: qsTr("Writes detailed logs for troubleshooting: decoder and renderer selection, stream format, display/HDR/VRR state, keyboard shortcuts and a frame-flow heartbeat every 5 seconds while streaming.") + "\n\n" +
                                  qsTr("Takes effect immediately; restart Moonlight to also capture startup and graphics-backend details. You can also start Moonlight with --debug or MOONLIGHT_DEBUG=1.")
                }

                Label {
                    width: parent.width
                    wrapMode: Text.Wrap
                    visible: DebugLogs.forcedBy.length > 0
                    text: qsTr("Debug logging is on for this run (%1).").arg(DebugLogs.forcedBy)
                }

                Label {
                    width: parent.width
                    wrapMode: Text.WrapAnywhere
                    textFormat: Text.PlainText
                    text: DebugLogs.logFilePath.length > 0 ?
                              qsTr("Current log file: %1").arg(DebugLogs.logFilePath) :
                              qsTr("Logging to the console. Enable debug logging to also write a log file in %1").arg(DebugLogs.logFolder)
                }

                Row {
                    spacing: 5

                    Button {
                        text: qsTr("Open log folder")
                        onClicked: DebugLogs.openLogFolder()
                    }

                    Button {
                        text: DebugLogs.exporting ? qsTr("Exporting...") : qsTr("Export logs (ZIP)")
                        enabled: !DebugLogs.exporting
                        onClicked: DebugLogs.exportLogs()
                    }
                }

                Label {
                    width: parent.width
                    wrapMode: Text.Wrap
                    text: qsTr("The ZIP contains the 5 most recent logs and basic system information, with host IP addresses and pairing data removed. It is saved to your Desktop. Nothing is uploaded.")
                }

                Label {
                    width: parent.width
                    wrapMode: Text.WrapAnywhere
                    textFormat: Text.PlainText
                    visible: text.length > 0
                    text: DebugLogs.status
                }
            }
        }
    }
}
