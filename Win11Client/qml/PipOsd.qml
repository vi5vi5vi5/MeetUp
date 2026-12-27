import QtQuick
import QtQuick.Window
import MeetUp

// Короткая табличка поверх всего: что сделала горячая клавиша с вынесенными
// окнами. Нужна именно окном, а не надписью в самом чате: на нулевой видимости
// чата не видно, и сказать «я здесь, верни меня вот так» он уже не может.
//
// Ни клика, ни фокуса не берёт: появляется, пока человек работает в другой
// программе.
Window {
    id: osd

    property string caption: ""
    property string hint: ""
    property string icon: "opacity"
    property int level: -1               // 0..100 — полоска; -1 — без неё

    flags: Qt.Window | Qt.FramelessWindowHint | Qt.WindowStaysOnTopHint | Qt.Tool
           | Qt.WindowDoesNotAcceptFocus | Qt.WindowTransparentForInput
    transientParent: null
    color: "transparent"
    width: 340
    height: Math.max(92, card.height + 8)
    visible: false

    // ms — сколько держать; без него — по длине надписи.
    function flash(icon, caption, hint, level, ms) {
        osd.icon = icon; osd.caption = caption; osd.hint = hint; osd.level = level
        const wa = PipHelper.workAreaAtCursor()
        osd.x = wa.x + (wa.width - osd.width) / 2
        osd.y = wa.y + wa.height - osd.height - Math.round(wa.height * 0.08)
        osd.visible = true
        card.opacity = 1
        // Подсказку надо успеть прочесть; одно число — нет.
        hideTimer.interval = ms ? ms : hint !== "" ? 2600 : 1100
        hideTimer.restart()
    }
    Timer { id: hideTimer; onTriggered: card.opacity = 0 }

    Rectangle {
        id: card
        anchors.centerIn: parent
        width: parent.width - 8
        height: body.implicitHeight + 28
        radius: 18
        color: Theme.surface
        border.width: 1
        border.color: Theme.borderStrong
        opacity: 0
        Behavior on opacity { NumberAnimation { duration: 160 } }
        onOpacityChanged: if (opacity === 0 && !hideTimer.running) osd.visible = false

        AppIcon {
            id: mark
            x: 18
            anchors.verticalCenter: parent.verticalCenter
            name: osd.icon
            size: 22
            color: Theme.accentInk
        }
        Column {
            id: body
            anchors.left: mark.right
            anchors.leftMargin: 14
            anchors.right: parent.right
            anchors.rightMargin: 18
            anchors.verticalCenter: parent.verticalCenter
            spacing: 6
            Text {
                width: parent.width
                elide: Text.ElideRight
                text: osd.caption
                color: Theme.text
                font.family: Theme.uiFont
                font.pixelSize: Theme.textMd
                font.weight: Font.Bold
            }
            Rectangle {
                visible: osd.level >= 0
                width: parent.width
                height: 5
                radius: 2.5
                color: Theme.surface3
                Rectangle {
                    width: parent.width * Math.max(0, osd.level) / 100
                    height: parent.height
                    radius: 2.5
                    color: Theme.accent
                    Behavior on width { NumberAnimation { duration: 90 } }
                }
            }
            Text {
                visible: osd.hint !== ""
                width: parent.width
                wrapMode: Text.WordWrap
                text: osd.hint
                color: Theme.meta
                font.family: Theme.uiFont
                font.pixelSize: Theme.textXs
                font.weight: Font.Medium
            }
        }
    }
}
