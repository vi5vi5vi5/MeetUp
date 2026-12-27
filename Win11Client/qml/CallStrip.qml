import QtQuick
import MeetUp

// Полоска звонка в вынесенном чате. Появляется, когда главного окна не видно:
// его закрыли, а звонок остался. Чат тогда — единственное, что есть от MeetUp на
// экране, и он обязан сказать главное: вас ещё слышно, — и дать это прекратить.
// Она же объясняет, почему чат замолчал, если звонок оборвался.
Rectangle {
    id: root

    property string errorText: ""        // звонок оборван — причина
    property bool connecting: false      // связь пропала, восстанавливаем
    property string callTime: ""
    property bool micOn: false
    property bool sharing: false         // идёт моя демонстрация
    property bool canQuit: true          // главного окна нет — выход отсюда

    signal micToggleRequested()
    signal shareStopRequested()
    signal leaveRequested()

    readonly property bool failed: errorText !== ""

    height: Math.max(42, label.implicitHeight + 18)
    radius: 14
    color: Theme.surface2
    border.width: 1
    border.color: failed ? Qt.alpha(Theme.danger, 0.5) : Theme.borderStrong

    Rectangle {
        id: dot
        x: 13
        anchors.verticalCenter: parent.verticalCenter
        width: 8; height: 8; radius: 4
        color: root.failed ? Theme.danger : root.connecting ? Theme.textFaint : Theme.live
    }
    Text {
        id: label
        anchors.left: dot.right
        anchors.leftMargin: 9
        anchors.right: tools.left
        anchors.rightMargin: 8
        anchors.verticalCenter: parent.verticalCenter
        wrapMode: root.failed ? Text.WordWrap : Text.NoWrap
        elide: root.failed ? Text.ElideNone : Text.ElideRight
        textFormat: Text.PlainText
        text: root.failed ? root.errorText
            : root.connecting ? "Связь пропала, подключаемся…"
            : width >= 130 ? "Звонок идёт · " + root.callTime : root.callTime
        color: Theme.text
        font.family: Theme.uiFont
        font.pixelSize: Theme.textXs
        font.weight: Font.DemiBold
    }
    Row {
        id: tools
        anchors.right: parent.right
        anchors.rightMargin: 5
        anchors.verticalCenter: parent.verticalCenter
        spacing: 2
        ChatTool {
            visible: !root.failed && root.sharing
            size: 32; radius: 11; iconSize: 16
            on: true
            icon: "screen"
            tip: "Остановить демонстрацию"
            onClicked: root.shareStopRequested()
        }
        ChatTool {
            visible: !root.failed
            size: 32; radius: 11; iconSize: 16
            on: root.micOn
            icon: root.micOn ? "mic" : "mic-off"
            tip: root.micOn ? "Выключить микрофон" : "Включить микрофон"
            onClicked: root.micToggleRequested()
        }
        ChatTool {
            visible: root.canQuit
            size: 32; radius: 11; iconSize: 16
            danger: !root.failed
            icon: root.failed ? "x" : "phone-off"
            tip: root.failed ? "Закрыть MeetUp" : "Выйти из звонка и закрыть MeetUp"
            onClicked: root.leaveRequested()
        }
    }
}
