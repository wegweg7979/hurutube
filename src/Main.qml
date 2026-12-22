import QtQuick
import QtQuick.Controls.Material
import QtQuick.Layouts

// The app's single window: a search box, the list of results, and the transport
// for whatever is playing. Layout and keys live here; state lives in C++.
//
// Video plays in mpv's own window, not inside this one -- see src/player.h for
// why. So this window is a browser and a remote control, and it stays exactly
// this size while the video is full screen.
ApplicationWindow {
    id: window

    width: 1120
    height: 760
    // Low on purpose: this app is tiled on a tiling compositor, and a window
    // whose minimum fights the layout gets clipped instead of reported.
    minimumWidth: 620
    minimumHeight: 380
    visible: true
    title: qsTr("hurutube")
    color: theme.darkerBackground

    Material.theme: Material.Dark
    Material.accent: theme.accent
    Material.roundedScale: theme.radius > 0 ? Material.Medium : Material.NotRounded

    // The row currently loaded in the engine.
    property var current: null
    property string statusLine: ""
    property bool statusIsError: false
    property bool helpOpen: false
    property bool historyOpen: false
    // New videos from the channels the user follows (feeds.cpp). The list IS the
    // channels view; following and unfollowing live in a popup on the header
    // (ChannelsMenu.qml), so there is no second screen to keep in step with this
    // one -- and nothing to lose focus to.
    property bool homeView: false
    property string homeHeading: ""
    // Whether a video that ends starts the next row. Off unless config.toml says
    // `autoplay = on`; N (or the footer button) flips it for the session,
    // because config.toml is read-only on purpose (config.h).
    property bool autoAdvance: autoplayDefault
    // True while any text field has the keyboard. Single-key shortcuts must
    // stand down then: the guard used to be only the search field, which
    // left the Channels popup's follow field (and the R, ? and / shortcuts,
    // which had no guard at all) firing while the user typed.
    readonly property bool typing: searchField.activeFocus || channelsMenu.typing

    // A rotating bit of flavour text in the header, the way Omarchy's shell
    // panels idle on theirs ("Herding headsets"). Pure dressing, no function.
    property int phraseIndex: 0
    readonly property var phrases: [
        qsTr("Fetching clips"),
        qsTr("Resolving streams"),
        qsTr("Summoning pixels"),
        qsTr("Herding codecs"),
        qsTr("Decoding frames"),
        qsTr("Queueing bangers"),
        qsTr("Poking the algorithm"),
        qsTr("Skipping Shorts"),
        qsTr("Rolling the tape"),
        qsTr("Buffering vibes"),
        qsTr("Wrangling playlists"),
        qsTr("Consulting the tapes")
    ]
    readonly property string phraseText: window.phrases[window.phraseIndex % window.phrases.length]

    ListModel { id: results }

    function formatTime(seconds) {
        const total = Math.max(0, Math.floor(seconds))
        const hours = Math.floor(total / 3600)
        const minutes = Math.floor((total % 3600) / 60)
        const rest = total % 60
        const pad = function (value) { return value < 10 ? "0" + value : "" + value }
        return hours > 0 ? hours + ":" + pad(minutes) + ":" + pad(rest)
                         : minutes + ":" + pad(rest)
    }

    function openCurrentInBrowser() {
        if (!player.openInBrowser())
            window.setStatus(qsTr("nothing to open — pick a video first"), true)
    }

    function setStatus(message, isError) {
        window.statusLine = message
        window.statusIsError = isError === true
    }

    function runSearch(text) {
        const query = text.trim()
        if (query.length === 0)
            return
        // A search is what the user wants now: the home list must not come back
        // over the top of it when a feed reply lands.
        window.homeView = false
        window.homeHeading = ""
        window.setStatus(qsTr("searching…"), false)
        // One entry point for everything the user can type: the backend decides
        // whether it is a phrase, a video, a playlist, a channel -- or a Shorts
        // link, which it refuses.
        youtube.open(query)
    }

    function showResults(entries, heading) {
        results.clear()
        for (let i = 0; i < entries.length; ++i)
            results.append(entries[i])
        list.currentIndex = results.count > 0 ? 0 : -1
        window.setStatus(entries.length === 1 ? qsTr("%1 result").arg(entries.length)
                                              : qsTr("%1 results — Shorts are not listed").arg(entries.length),
                         false)
        window.presolveCurrent()
        // Hand the keyboard to the list: otherwise the next Enter goes back into
        // the search field and searches again -- which is exactly what the user
        // does NOT mean by pressing Enter right after a search. `/` or Ctrl+L
        // returns to the field.
        if (results.count > 0)
            list.forceActiveFocus()
    }

    function playRow(row, restart) {
        if (!row || !row.url)
            return
        window.current = row
        history.remember(row)
        const start = restart === true ? 0 : history.positionFor(row.id)
        player.play(row.url, start, row.title)
        if (start > 0)
            window.setStatus(qsTr("resuming “%1” at %2").arg(row.title).arg(window.formatTime(start)), false)
        else
            window.setStatus(qsTr("playing “%1”").arg(row.title), false)
    }

    // The row under an index, or null: every caller has to bounds-check anyway,
    // and doing it once is how the list stops being a source of off-by-one bugs.
    function rowAt(index) {
        return (index >= 0 && index < results.count) ? results.get(index) : null
    }

    // Opening is looking: the stamp is captured before markSeen() moves it, so the
    // NEW markers survive the visit they were collected for.
    // Delete on a row: the channel behind it stops being followed. The popup's
    // pills can reach a channel that has posted nothing; this is the shortcut for
    // the common case of "this row, and everything from that channel, go away".
    function unfollowCurrentRow() {
        const row = window.rowAt(list.currentIndex)
        if (!row)
            return
        if (!row.channelId || row.channelId.length === 0) {
            window.setStatus(qsTr("this row does not name a channel"), true)
            return
        }
        subscriptions.remove(row.channelId)
        feeds.refresh(subscriptions.entries, false)
        window.setStatus(qsTr("unfollowed %1").arg(row.channel), false)
    }

    // Follows a channel. The id is required; the title may arrive later from the
    // feed itself, which names the channel in its own reply.
    function subscribeChannel(id, title) {
        if (!id || id.length === 0) {
            window.setStatus(qsTr("that channel has no id to follow"), true)
            return
        }
        const name = (title && title.length > 0) ? title : id
        if (subscriptions.add(id, title)) {
            window.setStatus(qsTr("following %1").arg(name), false)
            feeds.refresh(subscriptions.entries, true)
        } else {
            window.setStatus(qsTr("already following %1").arg(name), false)
        }
    }

    // S on a row: the channel behind the highlighted video, without leaving the
    // list. A row from a feed already carries its channel id.
    function subscribeCurrentRow() {
        const row = window.rowAt(list.currentIndex)
        if (!row)
            return
        if (!row.channelId || row.channelId.length === 0) {
            window.setStatus(qsTr("this row does not name a channel"), true)
            return
        }
        window.subscribeChannel(row.channelId, row.channel)
    }

    // Your channels, in the results list: what the app opens on once there is
    // something to open on. The rows are ordinary watch URLs, so playing,
    // resuming and presolving behave exactly as they do for a search.
    function showHome() {
        if (subscriptions.count === 0)
            return
        window.homeView = true
        window.homeHeading = qsTr("New from your channels")
        window.fillHome()
        feeds.refresh(subscriptions.entries, false)
    }

    function fillHome() {
        if (!window.homeView)
            return
        const rows = feeds.videos
        if (rows.length === 0) {
            if (feeds.busy)
                window.setStatus(qsTr("fetching your channels…"), false)
            return
        }
        // This runs once per feed reply, so a refresh that lands while the user is
        // already moving through the list must not pull them back to the top: keep
        // the row they are on (by id) and where the list was scrolled.
        const current = window.rowAt(list.currentIndex)
        const keepId = current ? current.id : ""
        const scroll = list.contentY
        results.clear()
        for (let i = 0; i < rows.length; ++i)
            results.append(rows[i])
        let index = 0
        for (let i = 0; i < rows.length; ++i) {
            if (rows[i].id === keepId) {
                index = i
                break
            }
        }
        list.currentIndex = index
        list.forceLayout()
        // Flickable clamps this to the new bounds; measured on a 40→45 row refill
        // that the offset survives (contentY 1000 stays 1000).
        list.contentY = scroll
        // With a refresh budget the list is deliberately a slice of the channels,
        // so the status line says how much of the set is behind it.
        const read = feeds.channelsRead
        if (read < subscriptions.count)
            window.setStatus(qsTr("%1 videos · %2 of %3 channels read")
                             .arg(rows.length).arg(read).arg(subscriptions.count), false)
        else
            window.setStatus(rows.length === 1
                             ? qsTr("%1 video from your channels").arg(rows.length)
                             : qsTr("%1 videos from your channels").arg(rows.length), false)
        window.presolveCurrent()
    }

    function selectIndex(index) {
        if (index >= 0 && index < results.count)
            list.currentIndex = index
    }

    // The row being looked at, and the two after it, resolved one at a time. Most
    // plays then reach the direct-URL path (~1 s) instead of paying 7-31 s for a
    // fresh resolve -- and because they never overlap, no resolve is slowed down by
    // another (three at once measured at 73 s each, against 8 s alone).
    function presolveCurrent() {
        const urls = []
        for (let i = list.currentIndex; i < Math.min(results.count, list.currentIndex + 3); ++i) {
            const row = window.rowAt(i)
            if (row)
                urls.push(row.url)
        }
        if (urls.length > 0)
            player.presolveSoon(urls)
    }

    function playNext(step) {
        if (results.count === 0)
            return
        const next = list.currentIndex + step
        if (next < 0 || next >= results.count)
            return
        list.currentIndex = next
        window.playRow(results.get(next), true)
    }

    Component.onCompleted: {
        player.audioOnly = startAudioOnly
        if (initialQuery.length > 0) {
            searchField.text = initialQuery
            window.runSearch(initialQuery)
        } else if (initialUrl.length > 0) {
            searchField.text = initialUrl
            youtube.open(initialUrl)
        } else if (subscriptions.count > 0) {
            // Home: the channels you follow, without being asked. A CLI argument
            // still wins -- that is an explicit instruction.
            window.showHome()
        }
        searchField.forceActiveFocus()
    }

    // The position is written every few seconds rather than on every change: a
    // disk write per frame would be absurd, and losing a few seconds of position
    // to a crash is not worth a journal.
    Timer {
        interval: 5000
        repeat: true
        running: player.playing && window.current !== null && player.duration > 0
        onTriggered: {
            if (window.current)
                history.setPosition(window.current.id, player.position, player.duration)
        }
    }

    // The flavour line crossfades on Omarchy's own pattern: fade out, swap the
    // string, fade back in.
    Timer {
        interval: 4200
        repeat: true
        running: window.visible
        onTriggered: phraseSwap.restart()
    }

    SequentialAnimation {
        id: phraseSwap
        PropertyAnimation {
            target: phraseLabel
            property: "opacity"
            to: 0.0
            duration: 150
            easing.type: Easing.OutCubic
        }
        ScriptAction {
            script: window.phraseIndex = (window.phraseIndex + 1) % window.phrases.length
        }
        PropertyAnimation {
            target: phraseLabel
            property: "opacity"
            to: 1.0
            duration: 200
            easing.type: Easing.OutCubic
        }
    }

    onClosing: {
        if (window.current && player.duration > 0)
            history.setPosition(window.current.id, player.position, player.duration)
    }

    Connections {
        target: youtube

        function onResultsReady(entries, heading) {
            window.homeView = false
            window.homeHeading = ""
            window.showResults(entries, heading)
        }

        function onVideoReady(entry) {
            window.homeView = false
            window.homeHeading = ""
            results.clear()
            results.append(entry)
            list.currentIndex = 0
            window.playRow(entry, true)
        }

        function onFailed(message) {
            window.setStatus(message, true)
        }

        function onShortsRefused(id) {
            window.setStatus(qsTr("Shorts are blocked by design — /shorts/%1 was not opened.").arg(id), true)
        }
    }

    Connections {
        target: feeds

        // Feeds land one at a time: the home list fills in as they arrive instead
        // of waiting for the slowest channel.
        function onChanged() {
            window.fillHome()
        }

        function onFailed(message) {
            window.setStatus(message, true)
        }

        // A handle was looked up (or an id was given outright): the store is the
        // one that decides whether it is already followed.
        function onChannelResolved(id, title) {
            window.subscribeChannel(id, title)
        }

        // The feed named its channel: keep the name so the pane and the status line
        // do not talk in UC ids.
        function onTitleLearned(id, title) {
            subscriptions.setTitle(id, title)
        }
    }

    Connections {
        target: channelSync

        // One-way and add-only: YouTube's subscription set and this app's are
        // allowed to differ (a channel unfollowed here keeps arriving from its
        // public feed), so a sync never removes anything. Titles already in the
        // store are kept -- they may have been corrected by hand.
        function onFound(channels) {
            let added = 0
            for (let i = 0; i < channels.length; ++i) {
                if (subscriptions.add(channels[i].id, channels[i].title))
                    ++added
            }
            const others = channels.length - added
            window.setStatus(added === 0
                             ? qsTr("%1 channels on YouTube, all of them already followed")
                               .arg(channels.length)
                             : qsTr("added %1 channels from YouTube (%2 already followed)")
                               .arg(added).arg(others), added === 0)
            // The new channels have no feeds yet, so the list is refetched --
            // forced, because the cache would otherwise answer for the old set.
            if (added > 0)
                feeds.refresh(subscriptions.entries, true)
        }

        function onFailed(message) {
            window.setStatus(message, true)
        }
    }

    Connections {
        target: cookieRefresh

        // The jar is re-exported in the background when it is older than
        // `cookies_refresh_days`; say so, because a silent 10-second network call at
        // startup is exactly the kind of thing that reads as the app being slow.
        function onDone(message, isError) {
            if (message.length > 0)
                window.setStatus(message, isError)
        }
    }

    Connections {
        target: player

        function onFinished() {
            // A video that reaches its end plays the row after it -- unless the
            // toggle is off. Saying so out loud matters: an idle window after a
            // video ends is otherwise indistinguishable from a hang.
            if (window.autoAdvance) {
                window.playNext(1)
                return
            }
            window.setStatus(qsTr("finished — autoplay is off (N turns it on)"), false)
        }

        // The video window was closed. That is the normal way to stop watching,
        // so the now-playing bar empties and the position the engine last
        // reported stays in the history -- no error, no complaint.
        function onEngineClosed(wasPlaying, position, duration) {
            if (window.current !== null && duration > 0)
                history.setPosition(window.current.id, position, duration)
            window.setStatus(wasPlaying ? qsTr("video closed") : qsTr("playback finished"), false)
        }

        function onLastErrorChanged() {
            if (player.lastError.length > 0)
                window.setStatus(player.lastError, true)
        }
    }

    ColumnLayout {
        id: content
        anchors.fill: parent
        spacing: 0

        Rectangle {
            Layout.fillWidth: true
            implicitHeight: 62
            color: theme.darkBackground

            RowLayout {
                anchors.fill: parent
                anchors.leftMargin: 16
                anchors.rightMargin: 16
                spacing: 12

                TextField {
                    id: searchField
                    // A fixed (fractional) width, NOT fillWidth: the wordmark
                    // trails this field, and the flavour line (further along the
                    // row) changes length every 4.2 s cycle. When the field
                    // absorbed the row's slack its width moved with the flavour
                    // text and dragged the wordmark around with it. Pinned here,
                    // the slack goes to the spacer below, so the field, the
                    // wordmark and the help button all hold still while the
                    // phrases cycle.
                    Layout.preferredWidth: Math.round(window.width * 0.46)
                    // Stated rather than left to the row: a Material TextField
                    // floats its placeholder up as a label, and a field stretched
                    // to the header's full height clips that label off the top.
                    Layout.preferredHeight: 46
                    Layout.alignment: Qt.AlignVCenter
                    placeholderText: qsTr("Search YouTube, or paste a link")
                    selectByMouse: true
                    font.pixelSize: 14
                    onAccepted: window.runSearch(text)
                }

                // The wordmark, on the same row as the search so the app is
                // named where the user looks first. Compiled into the binary by
                // CMakeLists just like the QML (same resource alias), so it can
                // never go missing from the workflow; a smaller sibling of the
                // help overlay's 330-wide version.
                Image {
                    source: "images/hurutube-wordmark.png"
                    Layout.preferredWidth: 116
                    Layout.preferredHeight: Math.round(Layout.preferredWidth * 332 / 1400)
                    fillMode: Image.PreserveAspectFit
                    smooth: true
                    Layout.alignment: Qt.AlignVCenter
                }

                // The flexible gap: it swallows whatever the fixed-width search
                // field leaves, pushing the flavour line and the help button to
                // the right edge -- so the flavour sits right beside "?" -- while
                // the field and its wordmark stay put on the left.
                Item {
                    Layout.fillWidth: true
                }

                // Idle flavour, dimmed so it reads as dressing rather than status.
                // Set in HuruPixel, the user's own 5x9 pixel face (theme.h falls
                // back to the shell font where it is not installed) -- and 16px
                // because the face's stems are eighths of an em: 16 draws them a
                // solid 2px, where the 12px the rest of the header uses lands
                // them on half pixels and greys the whole line out.
                Text {
                    id: phraseLabel
                    Layout.alignment: Qt.AlignVCenter
                    Layout.maximumWidth: Math.round(window.width * 0.34)
                    text: window.phraseText
                    color: theme.muted
                    font.family: theme.pixelFontFamily
                    font.pixelSize: 16
                    elide: Text.ElideRight
                }

                Text {
                    visible: youtube.busy
                    text: qsTr("working…")
                    color: theme.muted
                    font.pixelSize: 12
                }

                // The pane's own way in, next to the help marker: the keyboard has
                // L and S, but a list you cannot open without knowing a key is a
                // list most people never see.
                Button {
                    id: channelsButton
                    flat: true
                    text: subscriptions.count > 0
                              ? qsTr("Channels (%1)").arg(subscriptions.count)
                              : qsTr("Channels")
                    onClicked: channelsMenu.opened ? channelsMenu.close() : channelsMenu.open()
                }

                Button {
                    flat: true
                    text: "?"
                    onClicked: window.helpOpen = !window.helpOpen
                }
            }
        }

        RowLayout {
            Layout.fillWidth: true
            Layout.leftMargin: 18
            Layout.rightMargin: 18
            Layout.topMargin: 8
            Layout.bottomMargin: 6
            spacing: 12

            Text {
                Layout.fillWidth: true
                text: window.homeHeading.length > 0
                      ? window.homeHeading
                      : (youtube.heading.length > 0
                         ? youtube.heading
                         : qsTr("Search, or paste a link — including a channel or playlist"))
                color: theme.muted
                font.pixelSize: 12
                elide: Text.ElideRight
            }

            // A play waiting for its own resolve. Said out loud, because a wait the
            // user can see is a different thing from a hang.
            Text {
                visible: player.resolving
                text: qsTr("resolving…")
                color: theme.yellow
                font.pixelSize: 12
                Layout.alignment: Qt.AlignVCenter
            }

            // What codec will be asked for -- "auto" unless this machine's VA-API
            // says something else is the only path (a Haswell GPU decodes H.264 and
            // nothing newer, so auto becomes H.264 there). Terse on purpose: the
            // reason is in --status and in the key list, and V cycles it.
            Text {
                visible: player.codecSummary.length > 0
                text: qsTr("codec: %1").arg(player.codecSummary)
                color: player.codecSummary.indexOf(qsTr("software")) >= 0 ? theme.yellow
                                                                         : theme.muted
                font.pixelSize: 12
                Layout.alignment: Qt.AlignVCenter
            }

            // Which YouTube session this is, said plainly. Muted only when it is a
            // real session, yellow otherwise: an app that cannot tell "signed in"
            // from "found a cookies file" is how you end up debugging the wrong
            // thing, so the words come from what is inside the source.
            Text {
                visible: cookieStatus.length > 0
                text: cookieStatus
                color: cookieStatus.indexOf(qsTr("signed in")) === 0 ? theme.muted : theme.yellow
                font.pixelSize: 12
                elide: Text.ElideMiddle
                Layout.maximumWidth: Math.round(window.width * 0.42)
                Layout.alignment: Qt.AlignVCenter
            }
        }

        // The list and the message that replaces it share one slot: a hidden
        // Text still occupies layout height in QML, so leaving the empty-state
        // message as a sibling row squeezed the status line at small sizes.
        Item {
            Layout.fillWidth: true
            Layout.fillHeight: true

            ListView {
                id: list
                anchors.fill: parent
                clip: true
                model: results
                spacing: 2
                delegate: VideoDelegate {
                    // A single click moves the selection, so the keyboard and the
                    // mouse agree about where Enter goes; a double click plays the
                    // row under the cursor, not whichever row was highlighted.
                    onRowClicked: (index) => window.selectIndex(index)
                    onRowDoubleClicked: (index) => window.playRow(window.rowAt(index), false)
                }

                onCurrentIndexChanged: window.presolveCurrent()
            }

            // Enter plays the highlighted row; the delegate handles the mouse
            // (a single click moves the selection, a double click plays the row
            // under the cursor). The old double-click handler here could never
            // fire at all: a MouseArea with acceptedButtons Qt.NoButton accepts
            // nothing, and it played the highlighted row rather than the clicked
            // one anyway.

            Text {
                anchors.centerIn: parent
                width: parent.width - 60
                visible: results.count === 0 && !youtube.busy
                text: qsTr("Nothing here yet. Type to search, paste a youtube.com link, "
                           + "or name a channel (@handle) to list its videos. "
                           + "Esc brings your channels back.")
                color: theme.muted
                font.pixelSize: 13
                wrapMode: Text.WordWrap
                horizontalAlignment: Text.AlignHCenter
            }
        }

        Item {
            id: statusBar
            Layout.fillWidth: true
            Layout.preferredHeight: window.statusLine.length > 0 ? statusLine.implicitHeight + 12 : 0

            Text {
                id: statusLine
                anchors.left: parent.left
                anchors.right: parent.right
                anchors.leftMargin: 18
                anchors.rightMargin: 18
                anchors.verticalCenter: parent.verticalCenter
                text: window.statusLine
                color: window.statusIsError ? theme.red : theme.muted
                font.pixelSize: 12
                elide: Text.ElideRight
            }
        }

        Transport {
            id: transport
            Layout.fillWidth: true
            row: window.current
            autoAdvance: window.autoAdvance
            onAutoAdvanceToggled: window.autoAdvance = !window.autoAdvance
        }
    }

    HelpOverlay {
        id: helpOverlay
        anchors.fill: parent
        visible: window.helpOpen
        onDismissed: window.helpOpen = false
    }

    HistoryPane {
        id: historyPane
        anchors.fill: parent
        visible: window.historyOpen
        onDismissed: window.historyOpen = false
        onPlayRequested: function (entry) {
            window.historyOpen = false
            window.playRow(entry, false)
        }
    }

    // Following and unfollowing, beside the button that opens it. A popup and not
    // a screen: the videos are already the list, so nothing here has to cover it.
    ChannelsMenu {
        id: channelsMenu
        // Parented to the window's overlay, not to the button, so its right edge can
        // sit on the window's: anchored to the button it stopped ~40 px short, where
        // the "?" button and the header margin are.
        parent: Overlay.overlay
        x: parent.width - width - 16
        // From under the header to above the status line: the popup hangs over the
        // list, never over the transport's buttons or the line that explains a
        // failure.
        windowRoom: statusBar.y - 66 - 8
        onAddRequested: function (text) {
            window.setStatus(qsTr("looking up “%1”…").arg(text), false)
            feeds.addChannel(text)
        }
        onUnfollowed: function (name) {
            window.setStatus(qsTr("unfollowed %1").arg(name), false)
        }
    }

    // Toggles and actions all set autoRepeat: false -- a held key must not flap
    // a mode (measured: one long Enter counted as "watched 2 times", and a held
    // Space toggles pause over and over). Seeking is the one exception: repeats
    // there are what scrubbing means.
    Shortcut {
        sequence: "Esc"
        autoRepeat: false
        onActivated: {
            if (window.helpOpen)
                window.helpOpen = false
            else if (channelsMenu.opened)
                channelsMenu.close()
            else if (window.historyOpen)
                window.historyOpen = false
            else if (searchField.text.length > 0)
                searchField.text = ""
            else if (subscriptions.count > 0 && !window.homeView)
                window.showHome()
        }
    }

    Shortcut {
        sequences: [StandardKey.Find, "Ctrl+L"]
        autoRepeat: false
        onActivated: searchField.forceActiveFocus()
    }

    // "/" on its own so it can stand down while typing: always-enabled, it
    // also consumed the "/" keystroke inside the search field itself.
    Shortcut {
        sequence: "/"
        autoRepeat: false
        enabled: !window.typing
        onActivated: searchField.forceActiveFocus()
    }

    Shortcut {
        sequence: "Space"
        autoRepeat: false
        enabled: !window.typing && !window.helpOpen && !window.historyOpen
        onActivated: {
            // Space acts on what you are pointing at. Pausing is only right when
            // the highlighted row IS the video that is playing -- so pointing
            // somewhere else and pressing Space starts that row instead of
            // confusing the two (a running video and the selection are different
            // things, and `playing` only means "a file is loaded"). When the
            // engine goes idle after a video ends, the next row starts.
            const row = window.rowAt(list.currentIndex)
            if (row && (!player.playing || !window.current || row.id !== window.current.id))
                window.playRow(row, false)
            else
                player.togglePause()
        }
    }

    Shortcut {
        sequence: "Left"
        enabled: !window.typing && window.current !== null
        onActivated: player.seekRelative(-10)
    }

    Shortcut {
        sequence: "W"
        autoRepeat: false
        enabled: !window.typing && !window.historyOpen && !window.helpOpen
        onActivated: window.openCurrentInBrowser()
    }

    Shortcut {
        sequence: "Right"
        enabled: !window.typing && window.current !== null
        onActivated: player.seekRelative(10)
    }

    Shortcut {
        sequence: "Down"
        autoRepeat: false
        enabled: !window.typing && !window.historyOpen && !window.helpOpen
        onActivated: list.incrementCurrentIndex()
    }

    Shortcut {
        sequence: "Up"
        autoRepeat: false
        enabled: !window.typing && !window.historyOpen && !window.helpOpen
        onActivated: list.decrementCurrentIndex()
    }

    Shortcut {
        sequence: "Return"
        autoRepeat: false
        enabled: !window.typing && !window.historyOpen && !window.helpOpen
        onActivated: {
            if (list.currentIndex >= 0 && list.currentIndex < results.count)
                window.playRow(results.get(list.currentIndex), false)
        }
    }

    Shortcut {
        sequence: "R"
        autoRepeat: false
        enabled: !window.typing && !window.helpOpen && !window.historyOpen && window.current !== null
        onActivated: window.playRow(window.current, true)
    }

    Shortcut {
        sequence: "A"
        autoRepeat: false
        enabled: !window.typing && !window.helpOpen && !window.historyOpen
        onActivated: player.audioOnly = !player.audioOnly
    }

    Shortcut {
        sequence: "F"
        autoRepeat: false
        enabled: !window.typing && !window.helpOpen && !window.historyOpen
        onActivated: player.toggleFullscreen()
    }

    // Cycles the codec preference for this session: auto → H.264 → VP9 → AV1.
    // Session-only by design -- config.toml is read-only, and more importantly a
    // typo in it must never be able to stop playback (codec.h).
    Shortcut {
        sequence: "V"
        autoRepeat: false
        enabled: !window.typing && !window.helpOpen && !window.historyOpen
        onActivated: player.cycleCodec()
    }

    // Autoplay: whether a video that ends starts the next row. Same rule as the
    // codec key -- the session value, with config.toml only supplying the start.
    Shortcut {
        sequence: "N"
        autoRepeat: false
        enabled: !window.typing && !window.helpOpen && !window.historyOpen
        onActivated: window.autoAdvance = !window.autoAdvance
    }

    Shortcut {
        sequence: "Ctrl+H"
        autoRepeat: false
        onActivated: window.historyOpen = !window.historyOpen
    }

    // Follow the channel behind the highlighted row, without leaving the list.
    // A row that names no channel says so rather than following nothing.
    Shortcut {
        sequence: "S"
        autoRepeat: false
        enabled: !window.typing && !window.helpOpen && !window.historyOpen
        onActivated: window.subscribeCurrentRow()
    }

    // The popup on the header button, from the keyboard. It is a popup, not a
    // screen, so the list behind it keeps working either way.
    Shortcut {
        sequence: "Ctrl+S"
        autoRepeat: false
        onActivated: channelsMenu.opened ? channelsMenu.close() : channelsMenu.open()
    }

    // Unfollow the channel behind the highlighted row. The popup's pills remove a
    // channel that has posted nothing; this is the same act from the list.
    Shortcut {
        sequence: "Delete"
        autoRepeat: false
        enabled: !window.typing && !window.helpOpen && !window.historyOpen
                 && !channelsMenu.opened
        onActivated: window.unfollowCurrentRow()
    }

    Shortcut {
        sequence: "?"
        autoRepeat: false
        enabled: !window.typing && !window.historyOpen
        onActivated: window.helpOpen = !window.helpOpen
    }

    Shortcut {
        sequence: "Q"
        autoRepeat: false
        enabled: !window.typing && !window.helpOpen && !window.historyOpen
        onActivated: Qt.quit()
    }

    // The history pane's own keys, live only while it is open, so they do not
    // shadow the list's.
    Shortcut {
        sequence: "Up"
        autoRepeat: false
        enabled: window.historyOpen
        onActivated: historyPane.move(-1)
    }

    Shortcut {
        sequence: "Down"
        autoRepeat: false
        enabled: window.historyOpen
        onActivated: historyPane.move(1)
    }

    Shortcut {
        sequence: "Return"
        autoRepeat: false
        enabled: window.historyOpen
        onActivated: historyPane.activate()
    }

    Shortcut {
        sequence: "Delete"
        autoRepeat: false
        enabled: window.historyOpen
        onActivated: historyPane.forget()
    }

    Shortcut {
        sequence: "C"
        autoRepeat: false
        enabled: window.historyOpen
        onActivated: historyPane.clearAll()
    }
}
