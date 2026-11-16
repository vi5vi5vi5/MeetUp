import QtQuick
import QtQuick.Effects
import QtMultimedia
import MeetUp

// A participant tile. Live video (remote decode or the local camera preview)
// fills the tile when frames arrive; otherwise the participant's avatar photo
// (or initials) stands in; a 2px accent border marks the active speaker; a
// frosted chip carries the name and muted-mic indicator.
Item {
    id: root

    property string name: ""
    property string avatar: ""   // URL фото (аватарка сервера); "" — инициалы
    property bool mic: true
    property bool cam: true
    property bool speaking: false
    // Участник-программа (музыкальный бот, колонка): рамка «звучит» у него
    // фиолетовая, а рядом с именем — пометка.
    property bool bot: false
    property bool isSelf: false
    property var pid: 0          // id участника — ключ привязки к Media
    property bool live: false    // Media сообщил: картинка реально идёт
    // У участника другой ключ E2E: его кадры к нам приходят, но не открываются.
    // Без этого признака чужой ключ выглядит как «выключил камеру и молчит», и
    // причину ищут где угодно, кроме настроек шифрования.
    property bool locked: false
    // Мы убавили его до нуля личной ручкой громкости (см. PeerVolumePopup).
    property bool mutedByMe: false
    // Камера участника вынесена в отдельное окно («картинка в картинке»).
    // Привязка плитки к кадрам при этом не трогается — кадры просто идут в
    // окно (Media.attachPip), а здесь вместо застывшего кадра заглушка.
    property bool poppedOut: false

    signal clicked()             // клик по плитке — закрепить/отпустить
    // Правая кнопка — личная громкость этого участника. Точка в координатах
    // сцены: карточку показывают у курсора, а плитка своего места на экране
    // не знает.
    signal volumeRequested(point scenePos)
    signal popOutRequested()     // вынести в отдельное окно
    signal popInRequested()      // вернуть из окна сюда

    // Видео рисуем, когда камера включена и кадры реально приходят — и не
    // вынесены в отдельное окно.
    readonly property bool videoShown: cam && live && !poppedOut
    // Выносить есть что: чужая включённая камера. Своё лицо в окне поверх
    // всех никому не нужно, а пустую аватарку — тем более.
    readonly property bool canPopOut: !isSelf && pid && cam && !poppedOut && width >= 140

    readonly property string _initials: {
        var parts = String(name).trim().split(/\s+/).filter(function (s) { return s.length > 0 })
        if (parts.length === 0) return "?"
        if (parts.length === 1) return parts[0].substring(0, 1).toUpperCase()
        return (parts[0].substring(0, 1) + parts[1].substring(0, 1)).toUpperCase()
    }

    Rectangle {
        id: tile
        anchors.fill: parent
        radius: Theme.radiusLg
        clip: true
        gradient: Gradient {
            GradientStop { position: 0.0; color: root.isSelf ? Theme.tileSelfFrom : Theme.tileFrom }
            GradientStop { position: 1.0; color: root.isSelf ? Theme.tileSelfTo : Theme.tileTo }
        }
        // Рамки здесь НЕТ намеренно: дочерние элементы рисуются поверх
        // собственной отрисовки Rectangle, и видео перекрыло бы её. Рамку
        // рисует оверлей `frame` — последним, поверх видео.

        // Faint watermark initials (only while there is neither video nor photo).
        Text {
            visible: root.cam && !root.videoShown && root.avatar === "" && !root.locked
                     && !root.poppedOut
            anchors.centerIn: parent
            text: root._initials
            color: Qt.rgba(1, 1, 1, 0.10)
            font.family: Theme.displayFont
            font.pixelSize: Math.min(parent.width, parent.height) * 0.30
            font.weight: Font.Bold
        }

        // Аватарка (фото с сервера или инициалы) — пока нет живого видео.
        // Под заслонкой аватарки нет (как у веба, где locked отменяет media и
        // аватарку разом): замок и инициалы в одной точке спорят друг с другом.
        Avatar {
            visible: !root.videoShown && !(root.cam && root.avatar === "") && !root.locked
                     && !root.poppedOut
            anchors.centerIn: parent
            name: root.name
            source: root.avatar
            size: Math.min(parent.width, parent.height) * 0.34
        }

        // Живое видео: у чужих плиток — декодированные кадры (Media.attach),
        // у своей — превью камеры (Media.attachPreview), зеркально, как у веба.
        //
        // ВАЖНО: `clip` у Rectangle — прямоугольный ножницы-клип, скругление он
        // НЕ повторяет. Без маски углы видео оставались бы прямыми и закрывали
        // и скруглённые углы плитки, и рамку. Поэтому медиа-слой рендерится
        // через layer.effect со скруглённой маской.
        Item {
            id: mediaBox
            anchors.fill: parent
            visible: root.videoShown
            layer.enabled: true
            layer.effect: MultiEffect {
                maskEnabled: true
                maskSource: tileMask
            }
            VideoOutput {
                id: out
                anchors.fill: parent
                fillMode: VideoOutput.PreserveAspectCrop
                // Зеркалим только СВОЙ кадр и только у себя на экране: в эфир
                // он уходит как есть (см. AV.mirrorSelf).
                transform: Scale {
                    origin.x: out.width / 2
                    xScale: root.isSelf && AV.mirrorSelf ? -1 : 1
                }
            }
        }

        // Маска скругления плитки (текстура для layer.effect выше).
        Item {
            id: tileMask
            anchors.fill: parent
            layer.enabled: true
            visible: false
            Rectangle { anchors.fill: parent; radius: Theme.radiusLg; color: "white" }
        }

        // Заслонка поверх картинки и аватарки: под чужим ключом показывать
        // нечего, а застывший последний кадр был бы прямым враньём. Рамка и
        // чип с именем остаются сверху — кто это, знать по-прежнему полезно.
        LockPlate {
            visible: root.locked && !root.poppedOut
            anchors.fill: parent
        }

        // Видео в отдельном окне — сказать об этом и дать вернуть.
        PoppedPlate {
            visible: root.poppedOut
            anchors.fill: parent
            title: "Видео в отдельном окне"
            onReturnRequested: root.popInRequested()
        }

        // Рамка и подсветка «говорит» — поверх видео, иначе их не видно.
        Rectangle {
            id: frame
            anchors.fill: parent
            radius: Theme.radiusLg
            color: "transparent"
            border.width: root.speaking ? 2 : 1
            border.color: root.speaking ? (root.bot ? Theme.bot : Theme.accent) : Theme.border
            Behavior on border.color { ColorAnimation { duration: Theme.durFast } }
        }

        // Frosted name chip (bottom-left).
        Item {
            id: chip
            anchors.left: parent.left
            anchors.bottom: parent.bottom
            anchors.margins: 10
            width: chipRow.implicitWidth + 16
            height: chipRow.implicitHeight + 10

            // «Морозное стекло» (backdrop-filter: blur у веба): размытая копия
            // кадра под чипом. Слой сам обрезает вылезающего ребёнка по своим
            // границам, а layer.effect скругляет углы — получается блюр ровно
            // в форме плашки. Работает только при живом видео: по градиенту
            // размывать нечего.
            Item {
                anchors.fill: parent
                visible: root.videoShown
                layer.enabled: true
                layer.effect: MultiEffect {
                    maskEnabled: true
                    maskSource: chipMask
                }
                MultiEffect {
                    x: -chip.x            // сдвигаем плитку так, чтобы под
                    y: -chip.y            // чипом оказался нужный её кусок
                    width: tile.width
                    height: tile.height
                    source: mediaBox
                    blurEnabled: true
                    blur: 1.0
                    blurMax: 32
                }
            }
            Item {
                id: chipMask
                anchors.fill: parent
                layer.enabled: true
                visible: false
                Rectangle { anchors.fill: parent; radius: Theme.radiusXs; color: "white" }
            }

            Rectangle {                 // сам скрим — поверх размытия
                anchors.fill: parent
                radius: Theme.radiusXs
                color: Theme.scrimChip
            }

            Row {
                id: chipRow
                anchors.centerIn: parent
                spacing: 6
                AppIcon {
                    id: micIcon
                    visible: !root.mic
                    anchors.verticalCenter: parent.verticalCenter
                    name: "mic-off"
                    size: 13
                    color: Theme.danger
                }
                // Мы сами приглушили этого участника до нуля. Без пометки это
                // ловушка: человек молчит не потому, что молчит, а потому что
                // его выключили — и об этом забывают через минуту.
                AppIcon {
                    id: muteIcon
                    visible: root.mutedByMe
                    anchors.verticalCenter: parent.verticalCenter
                    name: "volume-off"
                    size: 13
                    color: Theme.textMuted
                }
                Text {
                    id: botTag
                    visible: root.bot
                    anchors.verticalCenter: parent.verticalCenter
                    text: "БОТ"
                    color: Theme.bot
                    font.family: Theme.uiFont
                    font.pixelSize: Theme.text2xs
                    font.weight: Font.Bold
                }
                Text {
                    anchors.verticalCenter: parent.verticalCenter
                    text: root.name + (root.isSelf ? " · вы" : "")
                    // Имя бывает до 40 знаков, а плитка в плёнке — 168 px: чип
                    // не должен выезжать за её край, режем многоточием. Ширина
                    // чипа = текст + поля + значки, отсюда и вычитаемое.
                    width: Math.min(implicitWidth, tile.width - 20 - 16
                                    - (micIcon.visible ? 19 : 0) - (muteIcon.visible ? 19 : 0)
                                    - (botTag.visible ? botTag.implicitWidth + 6 : 0))
                    elide: Text.ElideRight
                    color: Theme.dark ? "#ffffff" : Theme.text
                    font.family: Theme.uiFont
                    font.pixelSize: Theme.textXs
                    font.weight: Font.Medium
                }
            }
        }

        // «Вынести в отдельное окно» — по наведению, в углу плитки. Нажатие
        // забирает кнопка (MouseArea), до закрепления плитки оно не доходит.
        PipButton {
            anchors.right: parent.right
            anchors.top: parent.top
            anchors.margins: 8
            size: 30
            icon: "pip"
            tip: "Открыть в отдельном окне"
            opacity: root.canPopOut && tileHover.hovered ? 1 : 0
            visible: opacity > 0.01
            Behavior on opacity { NumberAnimation { duration: Theme.durFast } }
            onClicked: root.popOutRequested()
        }
    }

    // Номер привязки и id запоминаем при рождении: Component.onDestruction в
    // QML срабатывает ОТЛОЖЕННО (плитка уже могла быть заменена новой), и
    // лезть в этот момент к out.videoSink нельзя — отцеплять надо строго свою
    // привязку, а её опознаёт номер.
    property int _tok: 0
    property var _pid: 0

    Component.onCompleted: {
        if (isSelf) {
            _tok = Media.attachPreview(out.videoSink)
            live = Qt.binding(function () { return Media.previewActive })
        } else if (pid) {
            _pid = pid
            _tok = Media.attach(pid, out.videoSink)
            // Плитку могло пересоздать при живом потоке (список участников в
            // QML пересобирается целиком на каждый чужой mute) — спрашиваем
            // состояние, а не ждём сигнала о переходе, которого не будет.
            live = Media.isLive(pid)
            locked = Media.isLocked(pid)      // и по той же причине — замок
            mutedByMe = Audio.peerVolume(pid) === 0
        }
    }
    Component.onDestruction: {
        if (_tok === 0) return
        if (isSelf) Media.detachPreview(_tok)
        else Media.detach(_pid, _tok)
    }

    HoverHandler { id: tileHover; cursorShape: Qt.PointingHandCursor }
    // gesturePolicy обязателен. По умолчанию TapHandler берёт ПАССИВНЫЙ захват:
    // он продолжает слышать отпускание даже после того, как нажатие съел кто-то
    // сверху. Из-за этого клики по модалке настроек доходили до плитки под ней,
    // и переключение разделов закрепляло случайного участника.
    // ReleaseWithinBounds берёт захват исключительный — до плитки доходит
    // только то, что предназначено ей.
    TapHandler {
        gesturePolicy: TapHandler.ReleaseWithinBounds
        onTapped: root.clicked()
    }
    // Своя плитка — не в счёт: собственный голос мы не слышим, и крутить в нём
    // нечего.
    TapHandler {
        enabled: !root.isSelf && root.pid
        acceptedButtons: Qt.RightButton
        gesturePolicy: TapHandler.ReleaseWithinBounds
        onTapped: function (ep) { root.volumeRequested(ep.scenePosition) }
    }

    Connections {
        target: Media
        function onVideoChanged(id, active) {
            if (!root.isSelf && id === root.pid) root.live = active
        }
        function onLockedChanged(id, isLocked) {
            if (!root.isSelf && id === root.pid) root.locked = isLocked
        }
    }

    Connections {
        target: Audio
        function onPeerVolumeChanged(id, percent) {
            if (!root.isSelf && id === root.pid) root.mutedByMe = (percent === 0)
        }
    }
}
