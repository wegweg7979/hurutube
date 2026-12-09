import QtQuick
import QtQuick.Controls.Material
import QtQuick.Layouts

// Every key the window answers to, in one place. ? opens it.
Rectangle {
    id: overlay

    signal dismissed()

    color: Qt.rgba(0, 0, 0, 0.65)

    MouseArea {
        anchors.fill: parent
        onClicked: overlay.dismissed()
    }

    Rectangle {
        anchors.centerIn: parent
        width: Math.min(parent.width - 80, 620)
        height: Math.min(parent.height - 80, 560)
        color: theme.darkBackground
        radius: Math.min(6, theme.radius)
        border.color: theme.muted
        border.width: 1

        ColumnLayout {
            anchors.fill: parent
            anchors.margins: 24
            spacing: 10

            // The wordmark. It is compiled into the app rather than read from a
            // PNG beside it (CMakeLists gives it a module alias), so the one
            // screen where the app names itself cannot lose its mark to a
            // packaging slip.
            Image {
                source: "images/hurutube-wordmark.png"
                sourceSize.width: 660
                Layout.preferredWidth: 330
                Layout.preferredHeight: Math.round(Layout.preferredWidth * 332 / 1400)
                fillMode: Image.PreserveAspectFit
                smooth: true
                Layout.alignment: Qt.AlignLeft
            }

            Text {
                text: qsTr("Keyboard")
                color: theme.accent
                font.pixelSize: 17
            }

            Repeater {
                model: [
                    { "keys": "/ or Ctrl+L", "what": qsTr("focus the search box") },
                    { "keys": "Enter", "what": qsTr("search, or open a pasted link") },
                    { "keys": "↑ ↓", "what": qsTr("move through the list") },
                    { "keys": "Space", "what": qsTr("play the highlighted row, or pause what is playing") },
                    { "keys": "double click", "what": qsTr("play the row under the cursor") },
                    { "keys": "← →", "what": qsTr("jump 10 seconds") },
                    { "keys": "R", "what": qsTr("restart the video from the beginning") },
                    { "keys": "W", "what": qsTr("open it in your browser — the way past the bot wall") },
                    { "keys": "A", "what": qsTr("audio only") },
                    { "keys": "F", "what": qsTr("fullscreen") },
                    { "keys": "V", "what": qsTr("cycle codec — auto, H.264, VP9, AV1 (this session)") },
                    { "keys": "N", "what": qsTr("autoplay — play the next row when a video ends (off by default, this session)") },
                    { "keys": "Ctrl+H", "what": qsTr("what you have watched") },
                    { "keys": "S", "what": qsTr("follow the channel behind the highlighted row") },
                    { "keys": "Delete", "what": qsTr("unfollow the highlighted row's channel") },
                    { "keys": "Ctrl+S", "what": qsTr("the channel popup — follow, unfollow, refetch, sync from YouTube") },
                    { "keys": "Esc", "what": qsTr("close this, clear the search box, or go back to your channels") },
                    { "keys": "Q", "what": qsTr("quit") }
                ]
                delegate: RowLayout {
                    required property var modelData
                    Layout.fillWidth: true
                    spacing: 16

                    Text {
                        Layout.preferredWidth: 120
                        text: modelData.keys
                        color: theme.brightForeground
                        font.pixelSize: 13
                        font.family: theme.fontFamily
                    }

                    Text {
                        Layout.fillWidth: true
                        text: modelData.what
                        color: theme.foreground
                        font.pixelSize: 13
                    }
                }
            }

            Item { Layout.fillHeight: true }

            Text {
                Layout.fillWidth: true
                text: qsTr("Shorts are blocked on purpose: they never appear in results, "
                           + "and a /shorts/ link is refused instead of played.")
                color: theme.muted
                font.pixelSize: 11
                wrapMode: Text.WordWrap
            }

            Text {
                Layout.fillWidth: true
                text: qsTr("Sync from YouTube reads the channels your account follows "
                           + "and adds the ones missing here. It needs a signed-in "
                           + "cookies file; bin/refresh-cookies.sh writes one.")
                color: theme.muted
                font.pixelSize: 11
                wrapMode: Text.WordWrap
            }
        }
    }
}
