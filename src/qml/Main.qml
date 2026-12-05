// The user interface, the same on desktops and phones.
//
// All state lives in C++ (`controller`, an AppController from
// src/app_controller.h): this file only lays things out and forwards user
// actions. Layout adapts to the window shape: on a wide window the images
// are side by side, on a tall one (a phone held upright) they are stacked.

import QtQuick
import QtQuick.Controls
import QtQuick.Dialogs
import QtQuick.Layouts
import RgbAdder

ApplicationWindow {
    id: window

    required property AppController controller

    // Tall windows (phones) stack the images and the channel controls.
    readonly property bool wide: width > height
    readonly property bool compact: width < 760

    width: 1200
    height: 720
    visible: true
    title: controller.fileName.length > 0 ? qsTr("GPU RGB Adder - %1").arg(controller.fileName)
                                          : qsTr("GPU RGB Adder")

    header: ToolBar {
        RowLayout {
            anchors.fill: parent
            ToolButton {
                text: qsTr("Open image…")
                enabled: window.controller.gpuError.length === 0
                onClicked: openDialog.open()
            }
            ToolButton {
                text: qsTr("Save result…")
                enabled: window.controller.hasImage
                onClicked: saveDialog.open()
            }
            ToolButton {
                text: qsTr("Reset")
                enabled: window.controller.hasImage
                onClicked: window.controller.reset()
            }
            Item { Layout.fillWidth: true }
        }
    }

    // One channel: name, slider and spin box, both bound to the same value.
    component ChannelControl: RowLayout {
        id: channel
        property string name
        property color tint
        property int value
        signal changeRequested(int value)

        spacing: 8
        Label {
            text: channel.name + " +"
            color: channel.tint
            font.bold: true
            Layout.preferredWidth: implicitWidth
        }
        Slider {
            from: -255
            to: 255
            stepSize: 1
            value: channel.value
            Layout.fillWidth: true
            Layout.minimumWidth: 80
            onMoved: channel.changeRequested(Math.round(value))
        }
        SpinBox {
            from: -255
            to: 255
            editable: true
            value: channel.value
            onValueModified: channel.changeRequested(value)
        }
    }

    // A heading and an image, scaled to fit with its aspect ratio kept.
    component ImagePanel: ColumnLayout {
        id: panel
        property string heading
        property string source

        Label {
            text: panel.heading
            font.bold: true
            elide: Text.ElideRight
            horizontalAlignment: Text.AlignHCenter
            Layout.fillWidth: true
        }
        Rectangle {
            color: "#303030"
            radius: 4
            Layout.fillWidth: true
            Layout.fillHeight: true
            Layout.minimumHeight: 120

            Image {
                anchors.fill: parent
                anchors.margins: 2
                fillMode: Image.PreserveAspectFit
                source: panel.source
                cache: false   // every result is new; don't keep old ones
                smooth: true
                mipmap: true   // nicer when a big photo is shown small
            }
            Label {
                anchors.centerIn: parent
                width: parent.width - 24
                visible: !window.controller.hasImage
                text: Qt.platform.os === "android" ? qsTr("Tap “Open image…”")
                                                   : qsTr("Open an image or drop one here")
                color: "#c0c0c0"
                wrapMode: Text.WordWrap
                horizontalAlignment: Text.AlignHCenter
            }
        }
    }

    ColumnLayout {
        anchors.fill: parent
        anchors.margins: 8
        spacing: 8
        visible: window.controller.gpuError.length === 0

        GridLayout {
            columns: window.compact ? 1 : 3
            columnSpacing: 24
            Layout.fillWidth: true

            ChannelControl {
                name: "R"; tint: "#e05050"
                value: window.controller.addR
                onChangeRequested: (v) => window.controller.addR = v
                Layout.fillWidth: true
            }
            ChannelControl {
                name: "G"; tint: "#40b040"
                value: window.controller.addG
                onChangeRequested: (v) => window.controller.addG = v
                Layout.fillWidth: true
            }
            ChannelControl {
                name: "B"; tint: "#5080f0"
                value: window.controller.addB
                onChangeRequested: (v) => window.controller.addB = v
                Layout.fillWidth: true
            }
        }

        GridLayout {
            columns: window.wide ? 2 : 1
            columnSpacing: 8
            rowSpacing: 8
            Layout.fillWidth: true
            Layout.fillHeight: true

            ImagePanel {
                heading: qsTr("Original")
                source: window.controller.hasImage
                        ? "image://rgb/original/" + window.controller.imageId : ""
                Layout.fillWidth: true
                Layout.fillHeight: true
                Layout.preferredWidth: 1   // equal shares of the space
                Layout.preferredHeight: 1
            }
            ImagePanel {
                heading: qsTr("Result (%1 compute shader)").arg(window.controller.apiName)
                source: window.controller.hasImage
                        ? "image://rgb/result/" + window.controller.revision : ""
                Layout.fillWidth: true
                Layout.fillHeight: true
                Layout.preferredWidth: 1
                Layout.preferredHeight: 1
            }
        }
    }

    // Shown instead of the controls if no GPU API works.
    Label {
        anchors.fill: parent
        anchors.margins: 24
        visible: window.controller.gpuError.length > 0
        text: qsTr("GPU initialization failed.\n\n%1").arg(window.controller.gpuError)
        wrapMode: Text.WordWrap
        verticalAlignment: Text.AlignVCenter
        horizontalAlignment: Text.AlignHCenter
    }

    // Status and GPU backend: one row on wide windows, two on narrow ones.
    footer: ToolBar {
        GridLayout {
            anchors.fill: parent
            anchors.leftMargin: 8
            anchors.rightMargin: 8
            columns: window.compact ? 1 : 2
            rowSpacing: 0
            Label {
                text: window.controller.status
                elide: Text.ElideRight
                visible: text.length > 0
                Layout.fillWidth: true
            }
            // The backend in use; click/tap it to see how it was chosen.
            ToolButton {
                text: window.controller.gpuInfo + "  ⓘ"
                onClicked: gpuDialog.open()
                Layout.maximumWidth: window.compact ? window.width - 16 : window.width * 0.4
                Layout.alignment: Qt.AlignRight
            }
        }
    }

    // Files dropped onto the window (desktops).
    DropArea {
        anchors.fill: parent
        onDropped: (drop) => {
            if (drop.hasUrls) window.controller.openFile(drop.urls[0])
        }
    }

    // Native file dialogs: on Android these are the system file picker,
    // which returns content:// URLs (AppController handles those).
    FileDialog {
        id: openDialog
        title: qsTr("Open image")
        fileMode: FileDialog.OpenFile
        nameFilters: window.controller.openNameFilters
        onAccepted: window.controller.openFile(selectedFile)
    }
    FileDialog {
        id: saveDialog
        title: qsTr("Save result")
        fileMode: FileDialog.SaveFile
        defaultSuffix: "png"
        nameFilters: [qsTr("PNG (*.png)"), qsTr("JPEG (*.jpg *.jpeg)")]
        onAccepted: window.controller.saveResult(selectedFile)
    }

    Dialog {
        id: errorDialog
        property alias message: errorText.text
        anchors.centerIn: Overlay.overlay
        // Sized when opened: a permanent binding to the window width makes the
        // wrapped text re-layout in a loop while the window is resized.
        width: 300
        onAboutToShow: width = Math.min(window.width - 32, 520)
        modal: true
        standardButtons: Dialog.Ok
        contentItem: Label {
            id: errorText
            wrapMode: Text.Wrap
        }
    }
    Connections {
        target: window.controller
        function onErrorOccurred(title, message) {
            errorDialog.title = title
            errorDialog.message = message
            errorDialog.open()
        }
    }

    Dialog {
        id: gpuDialog
        title: qsTr("GPU backend")
        anchors.centerIn: Overlay.overlay
        // Sized when opened: a permanent binding to the window width makes the
        // wrapped text re-layout in a loop while the window is resized.
        width: 300
        onAboutToShow: width = Math.min(window.width - 32, 640)
        modal: true
        standardButtons: Dialog.Ok
        contentItem: Label {
            wrapMode: Text.Wrap
            text: window.controller.gpuInfo + "\n\n" + window.controller.gpuLog.trim()
        }
    }
}
