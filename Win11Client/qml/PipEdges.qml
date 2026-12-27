import QtQuick
import QtQuick.Window

// Края вынесенного окна: за них его растягивают. Рамки у такого окна нет,
// поэтому полосы свои, а тянет PipHelper — он же держит пропорции кадра, если
// они заданы (setAspect).
Item {
    id: root

    property Window target: null
    property int grip: 6
    property int corner: 14
    anchors.fill: parent
    z: 100

    component Edge: Item {
        id: edge
        property int edges: 0
        property int cursor: Qt.ArrowCursor
        HoverHandler { cursorShape: edge.cursor }
        DragHandler {
            target: null
            dragThreshold: 2
            onActiveChanged: if (active && root.target) PipHelper.startResize(root.target, edge.edges)
        }
    }
    Edge { anchors { left: parent.left; top: parent.top; bottom: parent.bottom; topMargin: root.corner; bottomMargin: root.corner }
           width: root.grip; edges: Qt.LeftEdge; cursor: Qt.SizeHorCursor }
    Edge { anchors { right: parent.right; top: parent.top; bottom: parent.bottom; topMargin: root.corner; bottomMargin: root.corner }
           width: root.grip; edges: Qt.RightEdge; cursor: Qt.SizeHorCursor }
    Edge { anchors { top: parent.top; left: parent.left; right: parent.right; leftMargin: root.corner; rightMargin: root.corner }
           height: root.grip; edges: Qt.TopEdge; cursor: Qt.SizeVerCursor }
    Edge { anchors { bottom: parent.bottom; left: parent.left; right: parent.right; leftMargin: root.corner; rightMargin: root.corner }
           height: root.grip; edges: Qt.BottomEdge; cursor: Qt.SizeVerCursor }
    Edge { anchors { left: parent.left; top: parent.top } width: root.corner; height: root.corner
           edges: Qt.LeftEdge | Qt.TopEdge; cursor: Qt.SizeFDiagCursor }
    Edge { anchors { right: parent.right; bottom: parent.bottom } width: root.corner; height: root.corner
           edges: Qt.RightEdge | Qt.BottomEdge; cursor: Qt.SizeFDiagCursor }
    Edge { anchors { right: parent.right; top: parent.top } width: root.corner; height: root.corner
           edges: Qt.RightEdge | Qt.TopEdge; cursor: Qt.SizeBDiagCursor }
    Edge { anchors { left: parent.left; bottom: parent.bottom } width: root.corner; height: root.corner
           edges: Qt.LeftEdge | Qt.BottomEdge; cursor: Qt.SizeBDiagCursor }
}
