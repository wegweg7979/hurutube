import QtQuick
import QtQuick.Controls.Material
import QtQuick.Layouts

// Following and unfollowing channels, in a popup anchored to the header's
// Channels button.
//
// There is deliberately no separate subscriptions screen: the videos a channel
// posts are already the main list (it opens on "New from your channels"), so the
// only thing that needs a surface of its own is the SET of channels and the way to
// add one. That surface is this popup -- it covers no list, it dismisses on
// click-away or Esc, and every key in the main window keeps working while it is
// shut.
Popup {
    id: menu

    width: 390
    padding: 14
    // Under the header band (62 px + the gap under the button), and never taller
    // than the room left below it. Content-driven height was what broke: a 948 px
    // implicit height under a header button made Qt clamp the popup to y=-452,
    // above the top of the screen. 176 is this popup's own chrome (padding, header
    // row, follow field, hint lines, spacings); the strip scrolls for the rest.
    y: 66
    // How much room the window leaves below the header (Main.qml measures it: from
    // under the header to above the status line), so the popup never covers the
    // transport buttons. Not named availableHeight: Popup already has a FINAL
    // property by that name (Qt's own measurement), and overriding it fails the
    // whole component with "Cannot override FINAL property".
    property real windowRoom: 0
    // True while the follow field has the keyboard: the window's single-key
    // shortcuts must stand down (everywhere, not just for the search field)
    // or typing a channel name quits the app on Q, seeks on the arrows, and
    // plays on Space.
    readonly property bool typing: addField.activeFocus
    height: windowRoom > 0
            ? Math.min(176 + pills.height, windowRoom)
            : (Overlay.overlay ? Math.min(176 + pills.height, Overlay.overlay.height - 160)
                               : 480)
    // Keys go to the follow field while it has focus; the popup itself takes focus
    // so Esc and typing land here rather than in the search box behind it.
    focus: true
    closePolicy: Popup.CloseOnEscape | Popup.CloseOnPressOutside

    signal addRequested(string text)
    signal unfollowed(string name)

    background: Rectangle {
        color: theme.darkBackground
        border.color: theme.muted
        border.width: 1
        radius: Math.min(6, theme.radius)
    }

    contentItem: ColumnLayout {
        spacing: 10

        RowLayout {
            Layout.fillWidth: true
            spacing: 8

            Text {
                text: qsTr("Channels")
                color: theme.accent
                font.pixelSize: 13
            }

            Item { Layout.fillWidth: true }

            Text {
                text: subscriptions.count === 1 ? qsTr("1 followed")
                                               : qsTr("%1 followed").arg(subscriptions.count)
                color: theme.muted
                font.pixelSize: 11
            }

            // Feeds are reused for ten minutes; this is how the user says "I know
            // there is something newer" without a key of its own.
            Button {
                flat: true
                text: feeds.busy ? qsTr("fetching…") : qsTr("Refetch")
                enabled: !feeds.busy
                onClicked: feeds.refresh(subscriptions.entries, true)
            }

            // The account's own list, so a hundred channels do not have to be
            // typed in. Add-only by design: YouTube's set and this app's set are
            // allowed to differ, and only the pill's × unfollows anything.
            Button {
                flat: true
                text: channelSync.busy ? qsTr("reading…") : qsTr("Sync from YouTube")
                enabled: !channelSync.busy
                ToolTip.visible: hovered
                ToolTip.text: cookiesFile.length > 0
                              ? qsTr("Add every channel you follow on YouTube")
                              : qsTr("Needs a cookies file with a session — "
                                     + "bin/refresh-cookies.sh writes one")
                onClicked: channelSync.sync(cookiesFile)
            }
        }

        // Following a channel, by anything that names one. A handle costs one
        // lookup (feeds.addChannel); an id or a channel URL is immediate.
        TextField {
            id: addField
            Layout.fillWidth: true
            placeholderText: qsTr("Follow: @handle, channel URL, or UC…")
            selectByMouse: true
            font.pixelSize: 12
            onAccepted: {
                if (text.trim().length === 0)
                    return
                menu.addRequested(text.trim())
                text = ""
            }
        }

        // One pill per channel, each with its own ×. Delete on a list row can only
        // reach a channel that has posted something, so the set you follow is its
        // own visible list -- that is what makes an unwanted or silent channel
        // removable.
        //
        // Capped and scrollable: this machine follows ~100 channels, and a Flow of
        // 100 pills is 1400 px tall -- a popup taller than the window is not a
        // popup. The cap is "whatever room is left below the button", not a
        // fraction of the window: a fraction made a 767 px popup that would not fit
        // under a header button, so Qt clamped it to y=-452 -- above the top of the
        // screen. The ~246 is this popup's own chrome (padding, header row, follow
        // field, two hint lines) plus the gap under the button.
        Flickable {
            id: strip
            Layout.fillWidth: true
            // Whatever height the popup has left after the chrome: the popup is
            // sized from the window, so the strip is what absorbs the difference.
            Layout.fillHeight: true
            Layout.minimumHeight: 120
            visible: subscriptions.count > 0
            contentWidth: width
            contentHeight: pills.height
            clip: true
            boundsBehavior: Flickable.StopAtBounds

            Flow {
                id: pills
                width: strip.width
                height: childrenRect.height
                spacing: 6

                Repeater {
                    model: subscriptions.entries

                    delegate: Rectangle {
                        id: pill
                        required property var modelData

                        readonly property string chanId: modelData.id
                        readonly property string chanName:
                            (modelData.title && modelData.title.length > 0) ? modelData.title
                                                                            : modelData.id

                        height: 26
                        width: Math.min(230, nameText.implicitWidth + 46)
                        radius: Math.min(13, theme.radius * 3)
                        color: pillHover.hovered ? theme.selection : theme.darkerBackground
                        border.width: 1
                        border.color: theme.muted

                        Text {
                            id: nameText
                            anchors.left: parent.left
                            anchors.leftMargin: 9
                            anchors.verticalCenter: parent.verticalCenter
                            width: Math.min(implicitWidth, parent.width - 38)
                            text: pill.chanName
                            color: theme.foreground
                            font.pixelSize: 11
                            elide: Text.ElideRight
                        }

                        Button {
                            text: "×"
                            flat: true
                            anchors.right: parent.right
                            anchors.rightMargin: 1
                            anchors.verticalCenter: parent.verticalCenter
                            implicitWidth: 26
                            implicitHeight: 24
                            padding: 0
                            ToolTip.visible: hovered
                            ToolTip.text: qsTr("Unfollow %1").arg(pill.chanName)
                            onClicked: menu.remove(pill.chanId, pill.chanName)
                        }

                        HoverHandler { id: pillHover; cursorShape: Qt.PointingHandCursor }
                    }
                }
            }
        }

        Text {
            Layout.fillWidth: true
            visible: subscriptions.count === 0
            text: qsTr("No channels yet. Type one above, or press S on any row to "
                       + "follow the channel that made it.")
            color: theme.muted
            font.pixelSize: 11
            wrapMode: Text.WordWrap
        }

        Text {
            Layout.fillWidth: true
            visible: subscriptions.count > 0
            text: qsTr("S follows the channel of the highlighted row · Delete unfollows it")
            color: theme.muted
            font.pixelSize: 10
            wrapMode: Text.WordWrap
        }
    }

    // Unfollowing one channel: the store drops it, the list below drops its videos
    // at once (the cached rows stay, so following it again refetches nothing), and
    // the window says which one went.
    function remove(channelId, name) {
        if (!channelId)
            return
        subscriptions.remove(channelId)
        feeds.refresh(subscriptions.entries, false)
        menu.unfollowed(name && name.length > 0 ? name : channelId)
    }

    // The field is the reason this popup was opened for a new channel, so it gets
    // the keyboard until the user clicks elsewhere in the popup.
    onOpened: addField.forceActiveFocus()
}