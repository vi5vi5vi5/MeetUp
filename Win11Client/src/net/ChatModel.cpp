#include "ChatModel.h"

int ChatModel::rowCount(const QModelIndex& parent) const {
    return parent.isValid() ? 0 : int(m_rows.size());
}

QVariant ChatModel::data(const QModelIndex& index, int role) const {
    if (index.row() < 0 || index.row() >= m_rows.size()) return {};
    const Row& r = m_rows.at(index.row());
    switch (role) {
    case AuthorRole:       return r.author;
    case TextRole:         return r.text;
    case TimeRole:         return r.time;
    case SelfRole:         return r.self;
    case LockedRole:       return r.locked;
    case ImageRole:        return r.image;
    case ImageLockedRole:  return r.imageLocked;
    case ImageDroppedRole: return r.imageDropped;
    case ImageWidthRole:   return r.imageW;
    case ImageHeightRole:  return r.imageH;
    case SenderRole:       return r.senderId;
    // Имя строки, не зависящее от её места: номера сдвигаются с каждым новым
    // сообщением, а лента помнит, какие блоки кода человек развернул.
    case KeyRole:          return QString::number(r.senderId) + ':' + QString::number(r.tsMs);
    case GroupFirstRole:   return groupFirst(index.row());
    case GroupLastRole:    return groupLast(index.row());
    default:               return {};
    }
}

QHash<int, QByteArray> ChatModel::roleNames() const {
    return {
        { AuthorRole,       "author" },
        { TextRole,         "text" },
        { TimeRole,         "time" },
        { SelfRole,         "self" },
        { LockedRole,       "locked" },
        { ImageRole,        "image" },
        { ImageLockedRole,  "imageLocked" },
        { ImageDroppedRole, "imageDropped" },
        { ImageWidthRole,   "imageWidth" },
        { ImageHeightRole,  "imageHeight" },
        { SenderRole,       "senderId" },
        { KeyRole,          "msgKey" },
        { GroupFirstRole,   "groupFirst" },
        { GroupLastRole,    "groupLast" },
    };
}

bool ChatModel::sameGroup(const Row& newer, const Row& older) {
    return newer.senderId == older.senderId && newer.author == older.author
        && newer.tsMs - older.tsMs <= kGroupGapMs;
}

// Новейшее — в индексе 0, поэтому «предыдущее по времени» лежит в row + 1.
bool ChatModel::groupFirst(int row) const {
    return row + 1 >= m_rows.size() || !sameGroup(m_rows.at(row), m_rows.at(row + 1));
}

bool ChatModel::groupLast(int row) const {
    return row == 0 || !sameGroup(m_rows.at(row - 1), m_rows.at(row));
}

void ChatModel::reset() {
    if (m_rows.isEmpty()) return;
    beginResetModel();
    m_rows.clear();
    endResetModel();
}

void ChatModel::setAll(QList<Row> rows) {
    beginResetModel();
    m_rows = std::move(rows);
    endResetModel();
}

void ChatModel::prepend(const Row& row) {
    beginInsertRows({}, 0, 0);
    m_rows.prepend(row);
    endInsertRows();
    // Прежнее новейшее могло перестать быть последним в своей группе: аватар
    // переезжает к новому сообщению, а угол пузыря скругляется.
    if (m_rows.size() > 1 && !groupLast(1))
        emit dataChanged(index(1), index(1), { GroupLastRole });
}

void ChatModel::reRead(const std::function<void(Row&)>& render) {
    if (m_rows.isEmpty()) return;
    for (Row& r : m_rows) render(r);
    // Одним разом на всю ленту: строки меняются все сразу (сменился ключ), а
    // построчные сигналы здесь только добавили бы работы отрисовке.
    emit dataChanged(index(0), index(int(m_rows.size()) - 1),
        { TextRole, LockedRole, ImageRole, ImageLockedRole,
          ImageWidthRole, ImageHeightRole });
}
