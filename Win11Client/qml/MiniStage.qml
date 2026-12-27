import QtQuick
import MeetUp

// Встреча, сжатая в колонку, — пока чат развёрнут широко. Сцена и лица
// остаются на виду: читают длинное, не выходя из разговора.
//
// Состояния своего нет: всё показывает и обо всём просит экран конференции
// (host) — тумблеры, демонстрации и вынесенные окна живут там.
Item {
    id: root

    required property var host

    // ---- шапка ----
    Item {
        id: head
        width: parent.width
        height: 48
        Text {
            anchors.left: parent.left
            anchors.leftMargin: 4
            anchors.right: themeBtn.left
            anchors.rightMargin: 10
            anchors.verticalCenter: parent.verticalCenter
            elide: Text.ElideRight
            textFormat: Text.PlainText
            text: Conf.roomTitle !== "" ? Conf.roomTitle : root.host.roomCode
            color: Theme.text
            font.family: Theme.displayFont
            font.pixelSize: 20
            font.weight: Font.Bold
            font.letterSpacing: -0.6
        }
        IconButton {
            id: themeBtn
            anchors.right: parent.right
            anchors.verticalCenter: parent.verticalCenter
            size: "sm"
            icon: Theme.dark ? "sun" : "moon"
            onClicked: Theme.toggle()
        }
    }

    // ---- демонстрация ----
    // Над списком лиц, а не в нём: ради неё в комнату и смотрят, уезжать с
    // прокруткой ей нельзя.
    Loader {
        id: stageLoader
        anchors { top: head.bottom; topMargin: 10; left: parent.left; right: parent.right }
        active: root.host.screenActive
        visible: active
        height: active ? Math.round(width * 9 / 16) : 0
        sourceComponent: ScreenStage {
            sid: root.host.stageSid
            isSelf: root.host.stageSelf
            page: root.host.stageIdx
            pageCount: root.host.screenCount
            sharerName: root.host.sharerName
            onPrevRequested: root.host.stagePage = Math.max(0, root.host.stageIdx - 1)
            onNextRequested: root.host.stagePage = Math.min(root.host.screenCount - 1,
                                                            root.host.stageIdx + 1)
            onExpandRequested: root.host.toggleTheater()
            onKeyRequested: root.host.openCrypto()
            onResetRequested: {
                Media.flushReceive()
                root.host.notify("Буфер сброшен — ждём опорный кадр.")
            }
            poppedOut: root.host.isPopped("screen", root.host.stageSid)
            onPopOutRequested: root.host.pipOpen("screen", root.host.stageSid, false)
            onPopInRequested: root.host.pipClose("screen", root.host.stageSid)
        }
    }

    // ---- лица столбиком ----
    ListView {
        id: tiles
        anchors { top: stageLoader.bottom; topMargin: stageLoader.active ? 10 : 0
                  bottom: dock.top; bottomMargin: 12
                  left: parent.left; right: parent.right }
        clip: true
        spacing: 10
        boundsBehavior: Flickable.StopAtBounds
        model: root.host.tileItems
        delegate: VideoTile {
            required property var modelData
            width: tiles.width
            height: Math.round(width * 0.67)
            pid: modelData.id
            name: modelData.name
            isSelf: modelData.isSelf
            speaking: Conf.speakingIds.indexOf(modelData.id) >= 0
            bot: modelData.bot === true
            mic: modelData.isSelf ? root.host.micOn : modelData.mic
            cam: modelData.isSelf ? root.host.camOn : modelData.cam
            avatar: modelData.isSelf ? Auth.avatarUrl : (modelData.avatarUrl || "")
            // Закрепить — значит смотреть крупно: чат уступает место сцене.
            onClicked: { root.host.pinnedId = modelData.id; root.host.chatWide = false }
            onVolumeRequested: function (pos) {
                root.host.openPeerVolume(modelData.id, modelData.name, pos)
            }
            poppedOut: root.host.isPopped("cam", modelData.id)
            onPopOutRequested: root.host.pipOpen("cam", modelData.id, false)
            onPopInRequested: root.host.pipClose("cam", modelData.id)
        }
    }

    // ---- те же кнопки, что в доке ----
    Row {
        id: dock
        anchors.bottom: parent.bottom
        anchors.horizontalCenter: parent.horizontalCenter
        spacing: 8
        // Шесть кнопок по 46 в колонке 320: док с его полями сюда не влезает.
        component Key: Rectangle {
            id: key
            property string icon: ""
            property string tone: "neutral"    // neutral · off · active · danger
            signal clicked()
            width: tone === "danger" ? 50 : 46
            height: 46
            radius: 16
            color: tone === "danger" ? (keyMa.containsMouse ? Qt.lighter(Theme.danger, 1.08) : Theme.danger)
                 : tone === "active" ? Theme.accentSoft
                 : keyMa.containsMouse ? Theme.surface3
                 : tone === "off" ? Theme.surface2 : Theme.surface
            border.width: tone === "danger" ? 0 : 1
            border.color: tone === "active" ? Theme.accentLine : Theme.border
            Behavior on color { ColorAnimation { duration: Theme.durFast } }
            AppIcon {
                anchors.centerIn: parent
                name: key.icon
                size: 20
                color: key.tone === "danger" ? Theme.dangerFg
                     : key.tone === "active" ? Theme.accentInk
                     : key.tone === "off" ? Theme.textMuted : Theme.text
            }
            MouseArea {
                id: keyMa
                anchors.fill: parent
                hoverEnabled: true
                cursorShape: Qt.PointingHandCursor
                onClicked: key.clicked()
            }
        }
        Key {
            icon: root.host.micOn ? "mic" : "mic-off"
            tone: root.host.micOn ? "neutral" : "off"
            onClicked: root.host.toggleMic()
        }
        Key {
            icon: root.host.camOn ? "video" : "video-off"
            tone: root.host.camOn ? "neutral" : "off"
            onClicked: root.host.toggleCam()
        }
        Key {
            icon: Audio.outputMuted ? "volume-off" : "volume"
            tone: Audio.outputMuted ? "off" : "neutral"
            onClicked: root.host.toggleSound()
        }
        Key {
            icon: "screen"
            tone: root.host.sharing ? "active" : "neutral"
            onClicked: root.host.toggleShare()
        }
        Key { icon: "settings"; onClicked: root.host.openSettings() }
        Key { icon: "phone-off"; tone: "danger"; onClicked: root.host.leaveRequested() }
    }
}
