import QtQuick
import QtQuick.Controls.Basic
import MeetUp

// Кнопка чата: значок в квадрате со скруглением. Одна на шапку, поле ввода и
// панельку над сообщением — отличаются только размером.
//
// soon — место под то, чего пока нет на сервере (реакции, стикеры, история):
// кнопка серая, не нажимается и на наведение не отзывается, но подсказка
// честно говорит, что это. Прятать её — значит потом переучивать человека на
// новую раскладку.
Item {
    id: root

    property string icon: ""
    property string tip: ""
    property bool soon: false
    property bool accent: false          // залита акцентом (кнопка «отправить»)
    property bool filled: false          // видимая подложка и без наведения
    property bool on: false              // тумблер включён
    property bool danger: false          // красная: завершить звонок
    property int size: 38
    property int radius: 14
    property int iconSize: Math.round(size * 0.46)
    property bool tipAbove: false
    signal clicked()

    readonly property bool live: enabled && !soon

    implicitWidth: size
    implicitHeight: size

    Rectangle {
        anchors.fill: parent
        radius: root.radius
        color: root.accent && root.live
                 ? (ma.pressed ? Qt.darker(Theme.accent, 1.1) : Theme.accent)
             : root.danger && root.live
                 ? (ma.pressed ? Qt.darker(Theme.danger, 1.12)
                    : ma.containsMouse ? Qt.lighter(Theme.danger, 1.08) : Theme.danger)
             : root.on ? Theme.accentSoft
             : root.live && ma.containsMouse ? Theme.surface3
             : root.filled ? Theme.surface3 : "transparent"
        border.width: root.on ? 1 : 0
        border.color: Theme.accentLine
        Behavior on color { ColorAnimation { duration: Theme.durFast } }
    }
    AppIcon {
        anchors.centerIn: parent
        name: root.icon
        size: root.iconSize
        color: root.accent && root.live ? Theme.accentFg
             : root.danger && root.live ? Theme.dangerFg
             : root.on ? Theme.accentInk
             : root.soon ? Theme.textFaint
             : root.enabled ? Theme.text : Theme.textFaint
        opacity: root.soon ? 0.6 : 1
    }

    MouseArea {
        id: ma
        anchors.fill: parent
        hoverEnabled: true
        cursorShape: root.live ? Qt.PointingHandCursor : Qt.ArrowCursor
        onClicked: if (root.live) root.clicked()
        // Два быстрых нажатия — это два нажатия, а не жест по окну под кнопкой.
        onDoubleClicked: if (root.live) root.clicked()
    }

    ToolTip {
        visible: root.tip !== "" && ma.containsMouse && !ma.pressed
        delay: 450
        y: root.tipAbove ? -height - 8 : root.height + 8
        x: (root.width - width) / 2
        margins: 6
        contentItem: Text {
            text: root.soon ? root.tip + " — скоро" : root.tip
            color: Theme.text
            font.family: Theme.uiFont
            font.pixelSize: Theme.textXs
        }
        background: Rectangle {
            radius: Theme.radiusXs
            color: Theme.surface3
            border.width: 1
            border.color: Theme.borderStrong
        }
    }
}
