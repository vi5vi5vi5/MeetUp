import QtQuick
import MeetUp

// Место чата в панели, пока сам чат — в окне поверх всех (ChatPipWindow).
//
// Здесь же — то, до чего в самом окне может быть не дотянуться: оно прозрачное
// или пропускает клики. Поэтому ползунок видимости и тумблер «кликов
// насквозь» продублированы тут, рядом с «Вернуть сюда».
Item {
    id: root

    property bool through: false
    property string fadeHint: ""         // «Ctrl+Alt + колесо — …», пусто — клавиши нет
    signal returnRequested()
    signal throughToggled(bool on)

    Column {
        anchors.centerIn: parent
        width: Math.min(parent.width - 48, 320)
        spacing: 0

        Rectangle {
            anchors.horizontalCenter: parent.horizontalCenter
            width: 56; height: 56; radius: 20
            color: Theme.accentSoft
            border.width: 1
            border.color: Theme.accentLine
            AppIcon { anchors.centerIn: parent; name: "pip"; size: 24; color: Theme.accentInk }
        }
        Item { width: 1; height: 16 }
        Text {
            width: parent.width
            horizontalAlignment: Text.AlignHCenter
            wrapMode: Text.WordWrap
            text: "Чат в отдельном окне"
            color: Theme.text
            font.family: Theme.displayFont
            font.pixelSize: 17
            font.weight: Font.Bold
            font.letterSpacing: -0.3
        }
        Item { width: 1; height: 8 }
        Text {
            width: parent.width
            horizontalAlignment: Text.AlignHCenter
            wrapMode: Text.WordWrap
            lineHeight: 1.3
            text: "Оно поверх всех программ: двигайте за шапку, тяните за края."
            color: Theme.meta
            font.family: Theme.uiFont
            font.pixelSize: Theme.textSm
            font.weight: Font.Medium
        }
        Item { width: 1; height: 16 }
        AppButton {
            anchors.horizontalCenter: parent.horizontalCenter
            size: "sm"
            variant: "secondary"
            icon: "pip-return"
            text: "Вернуть сюда"
            onClicked: root.returnRequested()
        }
        Item { width: 1; height: 24 }

        // ---- видимость и клики ----
        Rectangle {
            width: parent.width
            height: controls.implicitHeight + 28
            radius: 18
            color: Theme.surface2
            Column {
                id: controls
                x: 16; y: 14
                width: parent.width - 32
                spacing: 12
                Column {
                    width: parent.width
                    spacing: 4
                    Item {
                        width: parent.width
                        height: 18
                        Text {
                            anchors.verticalCenter: parent.verticalCenter
                            text: "Видимость окон"
                            color: Theme.text
                            font.family: Theme.uiFont
                            font.pixelSize: Theme.textSm
                            font.weight: Font.DemiBold
                        }
                        Text {
                            anchors.right: parent.right
                            anchors.verticalCenter: parent.verticalCenter
                            text: AV.pipOpacity + " %"
                            color: Theme.meta
                            font.family: Theme.uiFont
                            font.pixelSize: Theme.textSm
                            font.weight: Font.DemiBold
                        }
                    }
                    PercentSlider {
                        id: vis
                        width: parent.width
                        to: 100
                        value: AV.pipOpacity
                        onMoved: AV.pipOpacity = Math.round(value)
                        // Slider при перетаскивании рвёт привязку value —
                        // доносим значение руками (см. ScreenStage).
                        Connections {
                            target: AV
                            function onPipOpacityChanged() { if (!vis.pressed) vis.value = AV.pipOpacity }
                        }
                    }
                }
                Rectangle { width: parent.width; height: 1; color: Theme.border }
                SettingSwitch {
                    label: "Клики насквозь"
                    description: "Щелчки и колесо достаются программе под чатом, окно остаётся только читать."
                    checked: root.through
                    onToggled: function (v) { root.throughToggled(v) }
                }
            }
        }
        Item { width: 1; height: 12 }
        Text {
            visible: root.fadeHint !== "" && root.height > 470
            width: parent.width
            horizontalAlignment: Text.AlignHCenter
            wrapMode: Text.WordWrap
            lineHeight: 1.3
            text: root.fadeHint
            color: Theme.meta
            font.family: Theme.uiFont
            font.pixelSize: Theme.textXs
        }
    }
}
