import QtQuick
import MeetUp

// Фон ленты чата: сетка точек с шагом 22 px. Едва заметная — задача у неё одна,
// показать, где кончается «бумага» и начинаются пузыри.
//
// Одна клетка картинкой, дальше её размножает видеокарта (Image.Tile):
// прямоугольники поштучно — это полторы тысячи элементов сцены на обычную
// панель. Клетка — SVG прямо в адресе: цвет точки берётся из темы, и держать
// под каждую тему свой файл незачем.
Image {
    property color dot: Theme.borderStrong
    readonly property string _dot: {
        const c = String(dot)
        return c.length === 9 ? "#" + c.substring(3) : c       // без альфы
    }
    source: "data:image/svg+xml," + encodeURIComponent(
        '<svg xmlns="http://www.w3.org/2000/svg" width="22" height="22">'
        + '<circle cx="11" cy="11" r="1" fill="' + _dot + '"/></svg>')
    sourceSize: Qt.size(22, 22)
    fillMode: Image.Tile
    horizontalAlignment: Image.AlignLeft
    verticalAlignment: Image.AlignTop
    opacity: 0.6
}
