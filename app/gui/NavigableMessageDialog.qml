import QtQuick 2.0
import QtQuick.Controls 2.2
import QtQuick.Layouts 1.2

NavigableDialog {
    id: dialog

    property alias text: dialogLabel.dialogText
    property alias showSpinner: dialogSpinner.visible
    property alias imageSrc: dialogImage.source

    property string helpText
    property string helpUrl : "https://github.com/moonlight-stream/moonlight-docs/wiki/Troubleshooting"
    property string helpTextSeparator : " "

    onOpened: {
        // Force keyboard focus on the label so keyboard navigation works
        if (dialogButtonBox.count > 0) {
            dialogButtonBox.itemAt(dialogButtonBox.count - 1).forceActiveFocus(Qt.TabFocus)
        }
    }

    contentItem: RowLayout {
        spacing: Style.px(24, dialog.hostWindow)

        BusyIndicator {
            id: dialogSpinner
            visible: false
            running: visible
        }

        Image {
            id: dialogImage
            source: (standardButtons & Dialog.Yes) ?
                        "qrc:/res/baseline-help_outline-24px.svg" :
                        "qrc:/res/baseline-error_outline-24px.svg"
            sourceSize {
                // The icon should be square so use the height as the width too
                width: 50
                height: 50
            }
            visible: !showSpinner
        }

        ScrollView {
            id: messageScroll
            objectName: "messageScroll"
            Layout.fillWidth: true
            Layout.preferredWidth: Math.max(240, Math.min(Style.px(496, dialog.hostWindow), (Overlay.overlay ? Overlay.overlay.width : 800) - 2 * dialog.padding))
            Layout.preferredHeight: Math.min(dialogLabel.implicitHeight, Math.max(0,
                (Overlay.overlay ? Overlay.overlay.height : 720) - Style.px(48, dialog.hostWindow) -
                dialog.implicitHeaderHeight - dialog.implicitFooterHeight - dialog.topPadding - dialog.bottomPadding))
            clip: true
            contentWidth: availableWidth
            ScrollBar.horizontal.policy: ScrollBar.AlwaysOff

            ConsoleText {
                property string dialogText
                id: dialogLabel
                width: messageScroll.availableWidth
                text: dialogText + ((helpText && (standardButtons & Dialog.Help)) ? (helpTextSeparator + helpText) : "")
                wrapMode: Text.Wrap
                activeFocusOnTab: implicitHeight > messageScroll.height
                Keys.onUpPressed: messageScroll.ScrollBar.vertical.decrease()
                Keys.onDownPressed: messageScroll.ScrollBar.vertical.increase()
            }
        }
    }

    footer: DialogButtonBox {
        id: dialogButtonBox
        standardButtons: dialog.standardButtons

        delegate: Button {
            flat: true

            Keys.onReturnPressed: clicked()
            Keys.onEnterPressed: clicked()
            Keys.onRightPressed: nextItemInFocusChain(true).forceActiveFocus(Qt.TabFocus)
            Keys.onLeftPressed: nextItemInFocusChain(false).forceActiveFocus(Qt.TabFocus)
            Keys.onUpPressed: messageScroll.ScrollBar.vertical.decrease()
            Keys.onDownPressed: messageScroll.ScrollBar.vertical.increase()
        }

        onHelpRequested: {
            Qt.openUrlExternally(helpUrl)
            close()
        }
    }
}
