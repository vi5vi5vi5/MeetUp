import QtQuick
import QtQuick.Window
import QtCore
import MeetUp

// Чат отдельным окном поверх всех — рядом с вынесенными камерами и
// демонстрациями (PipWindow), с теми же правилами: не в панели задач, не
// сворачивается вслед за MeetUp, тянется за края, щелчки его не активируют.
//
// Отличие одно, зато важное: в нём печатают. Поэтому запрещать окну фокус
// насовсем (Qt.WindowDoesNotAcceptFocus) нельзя. Правило такое: фокус окно
// берёт в единственном случае — человек щёлкнул в поле сообщения, — а по Esc
// отдаёт туда, откуда взяло. Прокрутка, кнопки, перетаскивание и новые
// сообщения активное окно не трогают (см. PipHelper).
Window {
    id: win

    property var session: null
    property string roomTitle: ""
    // Главное окно MeetUp: на его экране встаём в первый раз.
    property var hostWindow: null

    // Главное окно закрыто, звонок живёт здесь (см. Main.qml, inPopouts): чат
    // показывает полоску звонка — микрофон, моя демонстрация, выход.
    property bool detached: false
    property bool micOn: false
    property bool sharing: false
    property string callTime: ""
    signal micToggleRequested()
    signal shareStopRequested()
    signal leaveRequested()

    signal returnRequested()             // вернуть чат в главное окно
    signal throughRequested()            // включить «клики насквозь»
    signal showMainRequested()
    signal imageRequested()
    signal filesRequested()
    signal folderRequested()
    signal filesDropped(var urls)

    readonly property bool typing: win.active && chat.typing
    // Клики проходят насквозь: у окна остаются одни сообщения.
    property bool through: false

    flags: Qt.Window | Qt.FramelessWindowHint | Qt.WindowStaysOnTopHint | Qt.Tool
    transientParent: null
    title: roomTitle !== "" ? "Чат — " + roomTitle : "Чат"
    color: Theme.surface
    minimumWidth: 260
    minimumHeight: 220
    visible: false                       // показываем, когда расставили

    // Alt+F4, пока в чате печатают. Закрыть его «насовсем» нельзя — звонок
    // остался бы без окон, — поэтому закрытие значит «вернуть в MeetUp». Кроме
    // случая, когда закрывается всё приложение.
    onClosing: function (close) {
        if (win.hostWindow && win.hostWindow.quitting) return
        close.accepted = false
        win.returnRequested()
    }

    // ---------------------------------------------------------------- Место
    Settings {
        id: store
        category: "pip"
        property bool chatKnown: false
        property int chatX: 0
        property int chatY: 0
        property int chatW: 380
        property int chatH: 520
    }
    function place() {
        let w = store.chatW, h = store.chatH, x = store.chatX, y = store.chatY
        // Монитор, где окно стояло, могли отключить — тогда встаём заново.
        let wa = store.chatKnown ? PipHelper.workAreaAt(x + w / 2, y + h / 2)
                                 : Qt.rect(0, 0, 0, 0)
        if (wa.width <= 0) {
            wa = PipHelper.workArea(win.hostWindow)
            w = Math.max(win.minimumWidth, Math.min(w, wa.width - 32))
            h = Math.max(win.minimumHeight, Math.min(h, wa.height - 32))
            x = wa.x + wa.width - w - 16
            y = wa.y + wa.height - h - 16
        }
        win.x = x; win.y = y
        win.width = w; win.height = h
    }
    Connections {
        target: PipHelper
        function onMoveFinished(w) {
            if (w !== win) return
            store.chatX = win.x; store.chatY = win.y
            store.chatW = win.width; store.chatH = win.height
            store.chatKnown = true
        }
        function onThroughChanged(w, on) { if (w === win) win.through = on }
    }

    ChatView {
        id: chat
        anchors.fill: parent
        session: win.session
        popout: true
        bare: win.through
        cardRadius: 0                    // углы окна скругляет Windows
        wide: win.width >= 620
        topInset: win.through ? 12 : strip.visible ? strip.y + strip.height + 10 : 60
        shown: AV.pipOpacity > 5
        onKeyboardWanted: PipHelper.takeFocus(win)
        onKeyboardReleased: PipHelper.returnFocus(win)
        onImageRequested: win.imageRequested()
        onFilesRequested: win.filesRequested()
        onFolderRequested: win.folderRequested()
        onFilesDropped: function (urls) { win.filesDropped(urls) }
        onImageOpened: function (src) { box.source = src }
    }

    // ---- шапка: за неё окно и таскают ----
    Item {
        id: head
        visible: !win.through
        anchors { top: parent.top; left: parent.left; right: parent.right }
        height: 50

        DragHandler {
            target: null
            grabPermissions: PointerHandler.TakeOverForbidden
            dragThreshold: 4
            onActiveChanged: if (active) PipHelper.startMove(win)
        }
        // Двойной щелчок по шапке у окна поверх всех — «вернись»: разворачивать
        // чат на весь экран незачем.
        TapHandler { onDoubleTapped: win.returnRequested() }

        Text {
            anchors.left: parent.left
            anchors.leftMargin: 18
            anchors.right: buttons.left
            anchors.rightMargin: 8
            anchors.verticalCenter: parent.verticalCenter
            elide: Text.ElideRight
            textFormat: Text.PlainText
            text: win.roomTitle !== "" && win.width >= 330 ? win.roomTitle : "Чат"
            color: Theme.text
            font.family: Theme.displayFont
            font.pixelSize: 14
            font.weight: Font.Bold
            font.letterSpacing: -0.3
        }
        Rectangle {
            id: buttons
            anchors.right: parent.right
            anchors.rightMargin: 8
            anchors.top: parent.top
            anchors.topMargin: 8
            width: buttonsRow.implicitWidth + 6
            height: 38
            radius: 14
            color: Theme.glass
            border.width: 1
            border.color: Theme.borderStrong
            Row {
                id: buttonsRow
                anchors.centerIn: parent
                ChatTool {
                    size: 32; radius: 11; iconSize: 16
                    icon: "click-through"
                    tip: "Клики насквозь"
                    onClicked: win.throughRequested()
                }
                ChatTool {
                    // Без главного окна эта кнопка — дорога назад: она важнее.
                    visible: win.width >= 300 || win.detached
                    size: 32; radius: 11; iconSize: 16
                    icon: "app-window"
                    tip: "Открыть MeetUp"
                    onClicked: win.showMainRequested()
                }
                ChatTool {
                    size: 32; radius: 11; iconSize: 16
                    icon: "pip-return"
                    tip: "Вернуть в MeetUp"
                    onClicked: win.returnRequested()
                }
            }
        }
    }

    CallStrip {
        id: strip
        visible: !win.through && (win.detached || failed)
        anchors { left: parent.left; right: parent.right; leftMargin: 8; rightMargin: 8 }
        y: 52
        errorText: Conf.phase === "error" ? Conf.errorText : ""
        connecting: Conf.reconnecting || Conf.phase !== "live"
        callTime: win.callTime
        micOn: win.micOn
        sharing: win.sharing
        canQuit: win.detached
        onMicToggleRequested: win.micToggleRequested()
        onShareStopRequested: win.shareStopRequested()
        onLeaveRequested: win.leaveRequested()
    }

    // Окно кликам не отвечает — значок в углу объясняет почему.
    AppIcon {
        visible: win.through
        anchors { top: parent.top; right: parent.right; margins: 10 }
        name: "click-through"
        size: 14
        color: Theme.meta
        opacity: 0.7
    }

    ImageLightbox { id: box; anchors.fill: parent }

    PipEdges { target: win; visible: !win.through }

    Component.onCompleted: {
        win.place()
        PipHelper.attach(win, Theme.borderStrong)
        win.visible = true
    }
    Component.onDestruction: {
        // Закрыли окно, в котором печатали, — курсор назад, откуда пришёл.
        PipHelper.returnFocus(win)
        PipHelper.detach(win)
    }
    readonly property color _border: Theme.borderStrong
    on_BorderChanged: if (visible) PipHelper.attach(win, _border)
}
