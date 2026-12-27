import QtQuick
import QtQuick.Controls.Basic
import MeetUp

// Блок кода в ленте: подпись языка, «Копировать» и сам код с подсветкой.
//
// Строки не переносятся — перенесённый код не читается, — длинные листаются
// вбок. Высокий блок сложен до десятка строк: функция на полэкрана не должна
// выталкивать из ленты разговор о ней.
Item {
    id: root

    property string code: ""
    property string lang: ""
    property string label: ""
    property int lines: 1
    property int cols: 0                 // знаков в самой длинной строке
    property real maxWidth: 300
    property bool open: false            // показан целиком
    signal openRequested(bool open)

    // Углы — по месту в группе, как у пузырей (см. ChatMessage).
    property int radiusTL: 18
    property int radiusTR: 18
    property int radiusBL: 18
    property int radiusBR: 18

    // Складываем с запасом: спрятать две последние строки ради кнопки
    // «показать ещё 2» — издевательство.
    readonly property int foldTo: 12
    readonly property bool foldable: AV.foldCode && lines > foldTo + 4
    readonly property bool folded: foldable && !open
    readonly property real _lineH: metrics.lineSpacing
    readonly property bool _wide: flick.contentWidth > flick.width + 1    // листается вбок
    readonly property real _bodyH: body.implicitHeight
                                   + (_wide ? 10 : 0)       // полосе — место под последней строкой

    // Ширина — по самой длинной строке ВСЕГО кода, даже спрятанной: иначе блок
    // раздавался бы вбок, когда его раскрывают.
    implicitWidth: Math.ceil(Math.min(maxWidth, Math.max(
        body.implicitWidth, cols * metrics.advanceWidth("0"), 162) + 28))
    implicitHeight: head.height + _bodyH + 12 + (foldable ? more.height : 0)

    property bool copied: false
    Timer { id: copyReset; interval: 1400; onTriggered: root.copied = false }

    FontMetrics { id: metrics; font: body.font }

    Rectangle {
        anchors.fill: parent
        color: Theme.codeBg
        topLeftRadius: root.radiusTL
        topRightRadius: root.radiusTR
        bottomLeftRadius: root.radiusBL
        bottomRightRadius: root.radiusBR
        border.width: 1
        border.color: Theme.borderStrong
    }

    // ---- подпись и «Копировать» ----
    Item {
        id: head
        width: parent.width
        height: 34
        Text {
            anchors.left: parent.left
            anchors.leftMargin: 14
            anchors.verticalCenter: parent.verticalCenter
            width: parent.width - copyBtn.width - 30
            elide: Text.ElideRight
            textFormat: Text.PlainText       // язык пишет собеседник
            text: root.label
            color: Theme.meta
            font.family: Theme.uiFont
            font.pixelSize: Theme.text2xs
            font.weight: Font.Bold
        }
        Rectangle {
            id: copyBtn
            anchors.right: parent.right
            anchors.rightMargin: 6
            anchors.verticalCenter: parent.verticalCenter
            // На узком блоке хватает значка: слово съело бы подпись языка.
            readonly property bool wordy: root.width >= 230
            width: copyRow.implicitWidth + 16
            height: 24
            radius: 9
            color: copyMa.containsMouse ? Theme.surface3 : "transparent"
            Row {
                id: copyRow
                anchors.centerIn: parent
                spacing: 5
                AppIcon {
                    anchors.verticalCenter: parent.verticalCenter
                    name: root.copied ? "check" : "copy"
                    size: 12
                    color: root.copied ? Theme.accentInk : Theme.meta
                }
                Text {
                    visible: copyBtn.wordy
                    anchors.verticalCenter: parent.verticalCenter
                    text: root.copied ? "Скопировано" : "Копировать"
                    color: root.copied ? Theme.accentInk : Theme.meta
                    font.family: Theme.uiFont
                    font.pixelSize: Theme.text2xs
                    font.weight: Font.DemiBold
                }
            }
            MouseArea {
                id: copyMa
                anchors.fill: parent
                hoverEnabled: true
                cursorShape: Qt.PointingHandCursor
                onClicked: {
                    // Исходный текст, а не то, что показано: с табуляциями и
                    // теми строками, что сложены.
                    Sys.copyText(root.code)
                    root.copied = true
                    copyReset.restart()
                }
            }
        }
    }

    // ---- сам код ----
    Flickable {
        id: flick
        anchors.top: head.bottom
        anchors.left: parent.left
        anchors.right: parent.right
        anchors.leftMargin: 1
        anchors.rightMargin: 1
        height: root._bodyH
        contentWidth: body.implicitWidth + 26
        contentHeight: height
        clip: true
        // Мышью тянется выделение, а не лента кода: листают полосой снизу,
        // Shift+колесом или боковым колесом.
        interactive: false
        boundsBehavior: Flickable.StopAtBounds
        ScrollBar.horizontal: ScrollBar {
            id: bar
            policy: root._wide ? ScrollBar.AlwaysOn : ScrollBar.AlwaysOff
            height: 8
            padding: 2
            contentItem: Rectangle {
                radius: 2
                color: bar.pressed || bar.hovered ? Theme.textMuted : Theme.borderStrong
            }
            background: Item {}
        }

        TextEdit {
            id: body
            x: 13
            // У <pre> в Qt свой шрифт по умолчанию (Courier), и шрифт самого
            // TextEdit он не наследует — называем нужный прямо в разметке.
            text: "<style>pre{font-family:'" + Theme.monoFont + "'}</style>"
                  // Сложенный блок и красит только видимое: функция на тысячу
                  // строк не должна подтормаживать ленту, пока её не раскрыли.
                  + Markup.codeHtml(root.code, root.lang, Theme.dark, root.folded ? root.foldTo : 0)
            textFormat: TextEdit.RichText
            readOnly: true
            selectByMouse: true
            wrapMode: TextEdit.NoWrap
            color: Theme.text
            selectionColor: Theme.accent
            selectedTextColor: Theme.accentFg
            font.family: Theme.monoFont
            font.pixelSize: 13
            HoverHandler { cursorShape: Qt.IBeamCursor }
        }
    }
    WheelHandler {
        acceptedDevices: PointerDevice.Mouse | PointerDevice.TouchPad
        acceptedModifiers: Qt.ShiftModifier
        orientation: Qt.Vertical
        enabled: root._wide
        target: null
        onWheel: function (e) { root.scrollBy(e.angleDelta.y !== 0 ? e.angleDelta.y : e.angleDelta.x) }
    }
    WheelHandler {
        acceptedDevices: PointerDevice.Mouse | PointerDevice.TouchPad
        orientation: Qt.Horizontal
        enabled: root._wide
        target: null
        onWheel: function (e) { root.scrollBy(e.angleDelta.x) }
    }
    function scrollBy(delta) {
        flick.contentX = Math.max(0, Math.min(flick.contentWidth - flick.width,
                                              flick.contentX - delta / 120 * 60))
    }

    // ---- «ещё N строк» ----
    Item {
        id: more
        visible: root.foldable
        anchors.bottom: parent.bottom
        width: parent.width
        height: 32
        // Последняя видимая строка уходит в тень: видно, что код не кончился.
        Rectangle {
            visible: root.folded
            anchors.bottom: parent.top
            anchors.bottomMargin: root._wide ? 22 : 4     // полосу не затеняем
            x: 1
            width: parent.width - 2
            height: 30
            gradient: Gradient {
                GradientStop { position: 0; color: Qt.alpha(Theme.codeBg, 0) }
                GradientStop { position: 1; color: Theme.codeBg }
            }
        }
        Text {
            anchors.centerIn: parent
            text: root.folded ? "Показать ещё " + root.plural(root.lines - root.foldTo) : "Свернуть"
            color: moreMa.containsMouse ? Theme.text : Theme.meta
            font.family: Theme.uiFont
            font.pixelSize: Theme.text2xs
            font.weight: Font.Bold
        }
        MouseArea {
            id: moreMa
            anchors.fill: parent
            hoverEnabled: true
            cursorShape: Qt.PointingHandCursor
            onClicked: root.openRequested(root.folded)
        }
    }
    function plural(n) {
        const d = n % 10, h = n % 100
        const w = d === 1 && h !== 11 ? "строку"
                : d >= 2 && d <= 4 && (h < 12 || h > 14) ? "строки" : "строк"
        return n + " " + w
    }
}
