import QtQuick
import QtQuick.Controls.Material
import QtQuick.Layouts

// New videos from the channels the user follows, newest first across all of them.
// Enter plays; Delete unfollows the channel of the highlighted row; R refetches;
// Esc closes. A row published after the last time this pane was opened carries a
// NEW marker -- "new" is measured from when you last looked, not from when the app
// started.
Rectangle {
    id: pane

    // The moment this pane opened, captured before markSeen() moves the store's
    // stamp: the list keeps showing what was new when you opened it.
    property double seenBefore: 0
    property string adding: ""
    // True while the "follow a channel" field has the keyboard: the pane's own
    // keys must not fire then, or typing "R" would refetch instead of typing.
    readonly property bool addFocused: addField.activeFocus

    signal dismissed()
    signal playRequested(var entry)
    signal addRequested(string text)
    // One channel dropped: named so the window can say which.
    signal unfollowed(string name)

    color: Qt.rgba(0, 0, 0, 0.65)

    MouseArea {
        anchors.fill: parent
        onClicked: pane.dismissed()
    }

    Rectangle {
        anchors.centerIn: parent
        width: Math.min(parent.width - 80, 860)
        height: Math.min(parent.height - 80, 600)
        color: theme.darkBackground
        radius: Math.min(6, theme.radius)
        border.color: theme.muted
        border.width: 1

        ColumnLayout {
            anchors.fill: parent
            anchors.margins: 20
            spacing: 10

            RowLayout {
                Layout.fillWidth: true

                Text {
                    text: qsTr("Subscriptions")
                    color: theme.accent
                    font.pixelSize: 17
                }

                Item { Layout.fillWidth: true }

                Text {
                    visible: feeds.busy
                    text: qsTr("fetching…")
                    color: theme.muted
                    font.pixelSize: 12
                }

                Text {
                    text: subscriptions.count === 1 ? qsTr("%1 channel").arg(subscriptions.count)
                                                   : qsTr("%1 channels").arg(subscriptions.count)
                    color: theme.muted
                    font.pixelSize: 12
                }
            }

            // Following a channel, by anything that names one. A handle costs one
            // lookup (feeds.addChannel); an id or a channel URL is immediate.
            TextField {
                id: addField
                Layout.fillWidth: true
                Layout.preferredHeight: 40
                placeholderText: qsTr("Follow a channel: @handle, a channel URL, or UC…")
                selectByMouse: true
                font.pixelSize: 13
                onAccepted: {
                    if (text.trim().length === 0)
                        return
                    pane.addRequested(text.trim())
                    text = ""
                }
            }

            Text {
                Layout.fillWidth: true
                visible: subscriptions.count === 0
                text: qsTr("No channels yet. Type one above, or press S on any search "
                           + "result to follow the channel that made it.")
                color: theme.muted
                font.pixelSize: 13
                wrapMode: Text.WordWrap
            }

            // The subscriptions themselves, one pill each, each with its own ×.
            // Delete acts on the channel of the highlighted VIDEO, which cannot be
            // aimed at a channel that has posted nothing or that you simply want
            // gone -- so the list of what you follow is its own, visible list.
            ListView {
                id: channelStrip
                Layout.fillWidth: true
                Layout.preferredHeight: visible ? 32 : 0
                visible: subscriptions.count > 0
                orientation: ListView.Horizontal
                spacing: 6
                clip: true
                boundsBehavior: Flickable.StopAtBounds
                model: subscriptions.entries

                delegate: Rectangle {
                    id: pill
                    required property var modelData

                    readonly property string chanId: modelData.id
                    readonly property string chanName:
                        (modelData.title && modelData.title.length > 0) ? modelData.title
                                                                        : modelData.id

                    height: 30
                    // The label decides the width, so a short handle is a short
                    // pill; the cap keeps a long channel name from crowding the ×.
                    width: Math.min(260, nameText.implicitWidth + 52)
                    radius: Math.min(15, theme.radius * 3)
                    color: theme.darkerBackground
                    border.width: 1
                    border.color: theme.muted

                    Text {
                        id: nameText
                        anchors.left: parent.left
                        anchors.leftMargin: 10
                        anchors.verticalCenter: parent.verticalCenter
                        width: Math.min(implicitWidth, parent.width - 44)
                        text: pill.chanName
                        color: theme.foreground
                        font.pixelSize: 12
                        elide: Text.ElideRight
                    }

                    Button {
                        text: "×"
                        flat: true
                        anchors.right: parent.right
                        anchors.rightMargin: 2
                        anchors.verticalCenter: parent.verticalCenter
                        implicitWidth: 30
                        implicitHeight: 26
                        padding: 0
                        ToolTip.visible: hovered
                        ToolTip.text: qsTr("Unfollow %1").arg(pill.chanName)
                        onClicked: pane.removeSubscription(pill.chanId, pill.chanName)
                    }
                }
            }

            ListView {
                id: feedList
                Layout.fillWidth: true
                Layout.fillHeight: true
                clip: true
                model: feeds.videos
                currentIndex: count > 0 ? 0 : -1
                spacing: 2

                delegate: Item {
                    id: feedRow
                    required property int index
                    required property string id
                    required property string title
                    required property string channel
                    required property string published
                    required property double publishedEpoch
                    required property string thumbnail
                    required property var modelData

                    width: feedList.width
                    height: 64

                    // Published after the last look: that is the whole point of
                    // the pane, so it is the one thing marked.
                    readonly property bool fresh: publishedEpoch > pane.seenBefore

                    Rectangle {
                        anchors.fill: parent
                        color: ListView.isCurrentItem ? theme.selection : "transparent"

                        Rectangle {
                            width: 2
                            height: parent.height - 12
                            anchors.verticalCenter: parent.verticalCenter
                            anchors.left: parent.left
                            color: theme.accent
                            visible: ListView.isCurrentItem
                        }
                    }

                    TapHandler {
                        onTapped: feedList.currentIndex = feedRow.index
                        onDoubleTapped: {
                            feedList.currentIndex = feedRow.index
                            pane.playRequested(feedRow.modelData)
                        }
                    }

                    RowLayout {
                        anchors.fill: parent
                        anchors.leftMargin: 14
                        anchors.rightMargin: 12
                        spacing: 12

                        Image {
                            Layout.preferredWidth: 92
                            Layout.preferredHeight: 52
                            source: feedRow.thumbnail
                            sourceSize.width: 184
                            sourceSize.height: 104
                            asynchronous: true
                            fillMode: Image.PreserveAspectCrop
                            clip: true
                        }

                        ColumnLayout {
                            Layout.fillWidth: true
                            spacing: 2

                            RowLayout {
                                Layout.fillWidth: true
                                spacing: 8

                                Rectangle {
                                    visible: feedRow.fresh
                                    Layout.alignment: Qt.AlignVCenter
                                    radius: Math.min(3, theme.radius)
                                    color: theme.accent
                                    implicitHeight: 16
                                    implicitWidth: newLabel.implicitWidth + 10

                                    Text {
                                        id: newLabel
                                        anchors.centerIn: parent
                                        text: qsTr("NEW")
                                        color: theme.darkerBackground
                                        font.pixelSize: 9
                                        font.bold: true
                                    }
                                }

                                Text {
                                    Layout.fillWidth: true
                                    text: feedRow.title
                                    color: ListView.isCurrentItem ? theme.brightForeground : theme.foreground
                                    font.pixelSize: 14
                                    elide: Text.ElideRight
                                }
                            }

                            Text {
                                Layout.fillWidth: true
                                text: [feedRow.channel, feedRow.published].filter(function (x) { return x && x.length > 0 }).join(" · ")
                                color: theme.muted
                                font.pixelSize: 11
                                elide: Text.ElideRight
                            }
                        }
                    }
                }
            }

            Text {
                Layout.fillWidth: true
                text: qsTr("Enter play · × unfollows a channel · Delete unfollows this row's · R refetch · Esc close")
                color: theme.muted
                font.pixelSize: 11
            }
        }
    }

    function move(step) {
        const next = feedList.currentIndex + step
        if (next < 0 || next >= feeds.videos.length)
            return
        feedList.currentIndex = next
    }

    function activate() {
        const entry = pane.currentEntry()
        if (entry)
            pane.playRequested(entry)
    }

    // Unfollows the channel of the highlighted row -- the row is the only place the
    // channel is named, so it is what the key can act on.
    function unfollow() {
        const entry = pane.currentEntry()
        if (!entry || !entry.channelId)
            return
        pane.removeSubscription(entry.channelId, entry.channel)
        feedList.currentIndex = Math.min(feedList.currentIndex,
                                         Math.max(0, feeds.videos.length - 1))
    }

    // Unfollows one channel by id: what a pill's × does, and what the Delete key
    // does for the channel behind the highlighted video.
    // Refreshing feeds with the new list is what takes that channel's videos out of
    // the list below at once; the rows themselves stay cached, so following it
    // again shows them without a refetch.
    function removeSubscription(channelId, name) {
        if (!channelId)
            return
        subscriptions.remove(channelId)
        feeds.refresh(subscriptions.entries, false)
        pane.unfollowed(name && name.length > 0 ? name : channelId)
    }

    function currentEntry() {
        if (feedList.currentIndex < 0 || feedList.currentIndex >= feeds.videos.length)
            return null
        return feeds.videos[feedList.currentIndex]
    }

    function focusAdd() {
        addField.forceActiveFocus()
    }
}
