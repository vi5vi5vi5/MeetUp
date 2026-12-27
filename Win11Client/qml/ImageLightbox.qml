import QtQuick
import MeetUp

// Просмотр картинки из чата во всё окно. Выход — щелчок в любом месте или Esc.
// Живёт в том окне, где по картинке щёлкнули: в главном или в вынесенном чате.
Rectangle {
    id: root

    property string source: ""
    signal closed()

    visible: source !== ""
    color: Qt.rgba(0, 0, 0, 0.88)
    z: 300

    function close() { root.source = ""; root.closed() }

    // Нажатия, колесо и наведение дальше не идут: под просмотром — лента.
    MouseArea {
        anchors.fill: parent
        hoverEnabled: true
        onClicked: root.close()
        onWheel: function (w) { w.accepted = true }
    }
    // Оверлей открыт — забираем фокус, иначе Esc уйдёт в полноэкранный режим.
    focus: visible
    onVisibleChanged: if (visible) forceActiveFocus()
    Keys.onEscapePressed: root.close()

    Image {
        anchors.centerIn: parent
        source: root.source
        // Здесь нужен исходный размер, а не размер пузыря: сюда и лезут, чтобы
        // разглядеть. sourceSize не задаём — провайдер отдаст как есть.
        fillMode: Image.PreserveAspectFit
        readonly property int pad: Math.min(80, Math.round(parent.width * 0.08))
        width: Math.min(implicitWidth, parent.width - pad)
        height: Math.min(implicitHeight, parent.height - pad)
        smooth: true
        asynchronous: true
    }

    IconButton {
        anchors.top: parent.top
        anchors.right: parent.right
        anchors.margins: 18
        size: "sm"
        icon: "x"
        onClicked: root.close()
    }
}
