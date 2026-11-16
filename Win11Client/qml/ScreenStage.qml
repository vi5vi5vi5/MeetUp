import QtQuick
import QtQuick.Controls.Basic
import QtQuick.Effects
import QtMultimedia
import MeetUp

// Сцена демонстрации экрана: кадр целиком (никакого кропа — обрезанный слайд
// бесполезен), плашка «кто показывает» и заглушка на время, пока первый
// опорный кадр в пути. Своя демонстрация берётся из превью захвата, чужая —
// из декодера полосы SCREEN_* (Media.attachScreen).
Item {
    id: root

    property var sid: 0          // id ведущего
    property bool isSelf: false
    property string sharerName: ""
    property bool live: false    // кадры реально идут
    // Поток ведущего не открывается нашим ключом (см. LockPlate).
    property bool locked: false
    property bool expanded: false   // сцена развёрнута на весь экран
    // Эта демонстрация вынесена в отдельное окно («картинка в картинке»):
    // кадры идут туда, здесь — заглушка с возвратом. Привязка сцены к кадрам
    // при этом не трогается (см. VideoEngine::attachPip).
    property bool poppedOut: false

    // Какая это демонстрация из скольких. Одна — ни стрелок, ни счётчика:
    // экран выглядит ровно как раньше.
    property int page: 0
    property int pageCount: 1

    // Громкость ЭТОЙ демонстрации. Ручка на сцене стоит рядом с именем
    // ведущего и читается как «громкость вот этого показа» — так она теперь и
    // работает: у каждого ведущего своя, поверх общей ручки полосы из настроек.
    //
    // Значение держим зеркалом, а не биндингом: Audio.screenVolume — метод, и
    // сам по себе он бы не пересчитался ни при смене ведущего, ни при правке
    // из другого места.
    property int sharerVolume: 100
    function _syncSharerVolume() { root.sharerVolume = Audio.screenVolume(root.sid) }
    Connections {
        target: Audio
        function onScreenVolumeChanged(id, percent) {
            if (id === root.sid) root.sharerVolume = percent
        }
    }

    // Развернуть/свернуть показ. Разворачивает не плитку, а весь экран — этим
    // занимается ConferenceScreen, сцена только просит.
    signal expandRequested()
    // Сбросить буфер приёма. Сцена не знает про Media и тосты — просит экран.
    signal resetRequested()
    // «Ввести ключ» с заслонки: настройки открывает экран, сцена только просит.
    signal keyRequested()
    // Листание демонстраций. Сцена не знает, кто ведущие, — просит экран.
    signal prevRequested()
    signal nextRequested()
    signal popOutRequested()
    signal popInRequested()

    // ---- Полноэкранный показ: интерфейс уходит вместе с курсором ----
    // В развёрнутом показе смотрят чужой экран, а не наши кнопки: единственный
    // оставшийся элемент (зелёная кнопка выхода в углу) весь сеанс маячит
    // поверх чужого текста. Поэтому здесь работает правило плееров — стоит
    // мышь, нет и интерфейса; двинули её, и всё вернулось.
    //
    // Курсор гасим тем же условием и по той же причине: чужая стрелка,
    // застывшая посреди демонстрации, читается как часть картинки и сбивает с
    // толку не меньше кнопки.
    readonly property bool chromeShown: !root.expanded || !root._idle
    property bool _idle: false

    function wake() {
        root._idle = false
        if (root.expanded) idleTimer.restart()
    }
    onExpandedChanged: {
        idleTimer.stop()
        wake()          // выход из полного экрана обязан вернуть интерфейс
    }

    Timer {
        id: idleTimer
        interval: 2200
        // Пока мышь стоит НА органах управления, прятать их нельзя: человек
        // подвёл её к ручке громкости и целится — это не безделье.
        onTriggered: root._idle = !volPill.open
    }

    HoverHandler {
        id: stageHover
        // Курсор в свёрнутой сцене не наш: там своё указывают плитки и кнопки.
        cursorShape: root.chromeShown ? Qt.ArrowCursor : Qt.BlankCursor
        onPointChanged: root.wake()
    }

    Rectangle {
        id: box
        anchors.fill: parent
        radius: Theme.radiusLg
        // Фон сцены — тот же градиент, что у плиток (.stagebox у веба):
        // кадр вписывается целиком, и поля по краям должны выглядеть родными.
        gradient: Gradient {
            GradientStop { position: 0.0; color: Theme.tileFrom }
            GradientStop { position: 1.0; color: Theme.tileTo }
        }

        // Маска скругления — как у VideoTile. Слой перерисовывает содержимое в
        // отдельный буфер на каждом кадре видео, и это не бесплатно; сюда её
        // вернули осознанно, потому что цена теперь ограничена с двух сторон:
        // превью своей демонстрации отдаётся не чаще 15 к/с (см. VideoEngine),
        // а чужая приходит с частотой отправителя. Ровно такой же слой висит на
        // КАЖДОЙ плитке участника — если он приемлем там, где плиток бывает
        // девять, то здесь, где сцена одна, тем более.
        Item {
            id: mediaBox
            anchors.fill: parent
            visible: root.live && !root.poppedOut
            layer.enabled: true
            layer.effect: MultiEffect {
                maskEnabled: true
                maskSource: boxMask
            }
            VideoOutput {
                id: out
                anchors.fill: parent
                fillMode: VideoOutput.PreserveAspectFit
            }
        }

        // Маска скругления сцены (текстура для layer.effect выше).
        Item {
            id: boxMask
            anchors.fill: parent
            layer.enabled: true
            visible: false
            Rectangle { anchors.fill: parent; radius: Theme.radiusLg; color: "white" }
        }

        // Рамка — поверх видео (см. VideoTile: дети рисуются над отрисовкой
        // самого Rectangle, и собственный border ушёл бы под картинку).
        Rectangle {
            anchors.fill: parent
            radius: Theme.radiusLg
            color: "transparent"
            border.width: 1
            border.color: Theme.border
        }

        // Демонстрация зашифрована чужим ключом. Заслонка обязательна: без неё
        // сцена просто замирала на последнем открытом кадре, а потом сама
        // гасла — и вместо причины человек читал «Демонстрация начинается…»,
        // хотя она уже идёт и начаться для него не может.
        LockPlate {
            visible: root.locked && !root.poppedOut
            anchors.fill: parent
            actionable: true
            onKeyRequested: root.keyRequested()
        }

        PoppedPlate {
            visible: root.poppedOut
            anchors.fill: parent
            title: "Демонстрация открыта в отдельном окне"
            hint: "Окно поверх всех: двигайте и растягивайте его как удобно, "
                + "двойной щелчок по нему — во весь экран, хоть на втором мониторе."
            onReturnRequested: root.popInRequested()
        }

        // Пока кадров нет: ведущий уже закреплён, но опорный кадр ещё в пути.
        // Под заслонкой это сообщение бессмысленно — там ждать нечего.
        Text {
            visible: !root.live && !root.locked && !root.poppedOut
            anchors.centerIn: parent
            text: (!root.isSelf && !AV.recvScreens)
                  ? "Приём демонстраций выключен в настройках"
                  : "Демонстрация начинается…"
            color: Theme.textMuted
            font.family: Theme.uiFont
            font.pixelSize: Theme.textSm
        }

        // Развернуть на весь экран. Кнопка живёт на самой демонстрации, а не в
        // шапке: разворачивать надо именно её, а окно человек и без нас
        // развернёт. Двойной щелчок по сцене делает то же — как у плееров.
        IconButton {
            id: expandBtn
            anchors.right: parent.right
            anchors.top: parent.top
            anchors.margins: 12
            size: "sm"
            icon: root.expanded ? "minimize" : "maximize"
            variant: root.expanded ? "active" : "neutral"
            onClicked: root.expandRequested()

            // visible, а не только opacity: прозрачная кнопка всё ещё ловила бы
            // мышь и подменяла курсор, который мы только что погасили.
            opacity: root.chromeShown ? 1 : 0
            visible: opacity > 0 && !root.poppedOut
            Behavior on opacity { NumberAnimation { duration: Theme.durMed } }
        }

        // Сброс буфера приёма — прямо на демонстрации, как у веба: отставание
        // замечают, глядя на картинку, а не в настройки. Только в режиме
        // разработчика (обычной встрече хватает авто-сброса) и только у ЧУЖОЙ
        // демонстрации — свою мы не принимаем, сбрасывать нечего.
        // «Вынести в отдельное окно» — чужую демонстрацию: смотреть её поверх
        // своей работы (или на втором мониторе во весь экран), не держа
        // MeetUp на переднем плане. Свою выносить незачем — её видно и так.
        IconButton {
            id: popBtn
            anchors.right: expandBtn.left
            anchors.top: parent.top
            anchors.topMargin: 12
            anchors.rightMargin: 8
            size: "sm"
            icon: "pip"
            variant: "neutral"
            onClicked: root.popOutRequested()

            opacity: root.chromeShown ? 1 : 0
            visible: !root.isSelf && !root.poppedOut && opacity > 0
            Behavior on opacity { NumberAnimation { duration: Theme.durMed } }

            HoverHandler { id: popHover }
            ToolTip {
                visible: popHover.hovered
                delay: 400
                x: (popBtn.width - width) / 2
                y: popBtn.height + 6
                contentItem: Text {
                    text: "Открыть в отдельном окне"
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

        IconButton {
            id: resetBtn
            anchors.right: popBtn.visible ? popBtn.left : expandBtn.left
            anchors.top: parent.top
            anchors.topMargin: 12
            anchors.rightMargin: 8
            size: "sm"
            icon: "activity"
            variant: "neutral"
            onClicked: root.resetRequested()

            opacity: root.chromeShown ? 1 : 0
            visible: !root.isSelf && AV.devMode && !root.poppedOut && opacity > 0
            Behavior on opacity { NumberAnimation { duration: Theme.durMed } }

            // Значок «пульс» сам за себя не говорит — подсказка обязательна.
            HoverHandler { id: resetHover }
            ToolTip {
                visible: resetHover.hovered
                delay: 400
                x: (resetBtn.width - width) / 2
                y: resetBtn.height + 6
                contentItem: Text {
                    text: "Сбросить буфер: перескочить на живой край"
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
        TapHandler {
            gesturePolicy: TapHandler.ReleaseWithinBounds
            onDoubleTapped: if (!root.poppedOut) root.expandRequested()
            // Щелчок без движения — тоже признак жизни: интерфейс должен
            // вернуться, даже если мышь при этом не сдвинулась ни на пиксель.
            onSingleTapped: root.wake()
        }

        // Громкость звука демонстрации — у каждого своя. Ручка стоит здесь, а
        // не в настройках, потому что она приёмная: фонограмма одна, но одному
        // она фон, а другому мешает расслышать разговор. Пока ведущий крутил
        // общий уровень, выбор был один на всех.
        // Ползунок выползает по наведению: постоянно занимать угол кадра ради
        // ручки, которую трогают раз за встречу, — плохой размен.
        Rectangle {
            id: volPill
            anchors.right: parent.right
            anchors.top: expandBtn.bottom
            anchors.rightMargin: 12
            anchors.topMargin: 8
            // Своя демонстрация звучит у нас и так — регулировать нечего.
            // Чужая без звука тоже: ручка, которая ничем не управляет, врёт.
            // Вынесенная в окно — ручка живёт там, рядом с картинкой.
            visible: !root.isSelf && Audio.screenAudioLive && !root.poppedOut && opacity > 0
            opacity: root.chromeShown ? 1 : 0
            Behavior on opacity { NumberAnimation { duration: Theme.durMed } }

            readonly property bool open: volHover.hovered || volSlider.pressed
            property int lastVolume: 100        // куда возвращаться из «тихо»

            height: 40
            width: open ? 208 : 40
            radius: height / 2
            color: Theme.surface
            border.width: 1
            border.color: Theme.border
            clip: true

            Behavior on width { NumberAnimation { duration: Theme.durMed; easing.type: Easing.OutCubic } }

            HoverHandler { id: volHover }
            // Гасит двойной щелчок по пилюле: у сцены он разворачивает показ на
            // весь экран, и подвинуть ползунок туда-обратно значило бы уехать в
            // полноэкранный режим. Лежит ПОД ползунком и кнопкой — они выше по
            // порядку и события получают первыми.
            MouseArea { anchors.fill: parent; onDoubleClicked: {} }

            Item {
                id: volIcon
                anchors.right: parent.right
                width: 40
                height: parent.height

                AppIcon {
                    anchors.centerIn: parent
                    name: root.sharerVolume === 0 ? "volume-off" : "volume"
                    size: 18
                    color: root.sharerVolume === 0 ? Theme.textMuted : Theme.text
                }
                MouseArea {
                    anchors.fill: parent
                    cursorShape: Qt.PointingHandCursor
                    onClicked: {
                        if (root.sharerVolume > 0) {
                            volPill.lastVolume = root.sharerVolume
                            Audio.setScreenVolume(root.sid, 0)
                        } else {
                            Audio.setScreenVolume(root.sid,
                                volPill.lastVolume > 0 ? volPill.lastVolume : 100)
                        }
                    }
                }
            }

            Text {
                id: volPct
                anchors.left: parent.left
                anchors.leftMargin: 16
                anchors.verticalCenter: parent.verticalCenter
                // Ширина фиксированная: иначе ползунок дёргался бы вслед за
                // числом, пока его тянут («9%» и «195%» — разной ширины).
                width: 34
                text: root.sharerVolume + "%"
                color: Theme.textMuted
                font.family: Theme.uiFont
                font.pixelSize: Theme.text2xs
                font.weight: Font.DemiBold
                opacity: volPill.open ? 1 : 0
                Behavior on opacity { NumberAnimation { duration: Theme.durFast } }
            }

            PercentSlider {
                id: volSlider
                anchors.left: volPct.right
                anchors.leftMargin: 6
                anchors.right: volIcon.left
                anchors.verticalCenter: parent.verticalCenter
                enabled: volPill.open
                opacity: volPill.open ? 1 : 0
                value: root.sharerVolume
                onMoved: Audio.setScreenVolume(root.sid, Math.round(value))
                Behavior on opacity { NumberAnimation { duration: Theme.durFast } }

                // Slider на перетаскивании присваивает value сам и тем рвёт
                // привязку выше. Дальше значение менялось бы мимо него — и
                // «тихо» двигало бы проценты, но не ручку. Поэтому источник
                // правды доносим руками: и при смене ведущего (листание), и
                // когда громкость поменяли не отсюда.
                Connections {
                    target: root
                    function onSharerVolumeChanged() { volSlider.value = root.sharerVolume }
                }
            }
        }

        // Стрелки листания. Живут по краям самой сцены и прячутся вместе с
        // остальным интерфейсом в полноэкранном показе — они такая же «обвязка»,
        // как кнопка развернуть.
        component StageArrow: Rectangle {
            id: arrow
            property bool flip: false
            property bool disabled: false
            signal tapped()

            width: 40
            height: 40
            radius: 20
            color: arrowHover.hovered && !disabled ? Theme.surface3 : Theme.scrimChip
            border.width: 1
            border.color: Theme.borderStrong
            opacity: root.chromeShown ? (disabled ? 0.3 : 1) : 0
            visible: opacity > 0.01
            Behavior on opacity { NumberAnimation { duration: Theme.durMed } }

            AppIcon {
                anchors.centerIn: parent
                name: "arrow-right"
                size: 18
                color: Theme.dark ? "#ffffff" : Theme.text
                // Левую стрелку разворачиваем: своей в наборе нет, а рисовать
                // почти такую же ради разворота незачем. Так же сделаны стрелки
                // страниц сетки (rotation: 180 в ConferenceScreen).
                //
                // Признак — строго через id кнопки. Раньше здесь стояло
                // Scale { xScale: parent.parent.flip … }: внутри Scale слово
                // parent означает не иконку, а родителя самой кнопки, так что
                // parent.parent уходил мимо и flip был undefined — обе стрелки
                // смотрели вправо.
                rotation: arrow.flip ? 180 : 0
            }
            HoverHandler { id: arrowHover; cursorShape: Qt.PointingHandCursor }
            TapHandler { onTapped: if (!parent.disabled) parent.tapped() }
        }

        StageArrow {
            anchors.left: parent.left
            anchors.leftMargin: 10
            anchors.verticalCenter: parent.verticalCenter
            visible: root.pageCount > 1 && opacity > 0.01
            flip: true
            disabled: root.page <= 0
            onTapped: root.prevRequested()
        }
        StageArrow {
            anchors.right: parent.right
            anchors.rightMargin: 10
            anchors.verticalCenter: parent.verticalCenter
            visible: root.pageCount > 1 && opacity > 0.01
            disabled: root.page >= root.pageCount - 1
            onTapped: root.nextRequested()
        }

        // Плашка «кто показывает» — как stage-chip у веба.
        Rectangle {
            anchors.left: parent.left
            anchors.bottom: parent.bottom
            anchors.margins: 12
            width: chipRow.implicitWidth + 20
            height: chipRow.implicitHeight + 12
            radius: Theme.radiusXs
            color: Theme.scrimChip
            opacity: root.chromeShown ? 1 : 0
            Behavior on opacity { NumberAnimation { duration: Theme.durMed } }

            Row {
                id: chipRow
                anchors.centerIn: parent
                spacing: 6
                AppIcon {
                    anchors.verticalCenter: parent.verticalCenter
                    name: "screen"
                    size: 13
                    color: Theme.accentInk
                }
                Text {
                    anchors.verticalCenter: parent.verticalCenter
                    text: root.isSelf
                        ? ("Вы демонстрируете " + (Screens.selectedLabel || "экран"))
                        : ("Демонстрация — " + (root.sharerName || "участник"))
                    color: Theme.dark ? "#ffffff" : Theme.text
                    font.family: Theme.uiFont
                    font.pixelSize: Theme.textXs
                    font.weight: Font.Medium
                }
                Text {
                    anchors.verticalCenter: parent.verticalCenter
                    visible: root.pageCount > 1
                    text: "· " + (root.page + 1) + " из " + root.pageCount
                    color: Theme.textMuted
                    font.family: Theme.uiFont
                    font.pixelSize: Theme.textXs
                }
            }
        }
    }

    // Ведущий может смениться без пересоздания сцены (один отпустил слот,
    // другой занял), поэтому привязку переносим руками, а не в onCompleted.
    // Номер привязки — как в VideoTile: отцепляем строго своё.
    property var _boundId: 0
    property int _tok: 0
    property bool _boundSelf: false

    function bind() {
        if (root.isSelf) {
            root._tok = Media.attachScreenPreview(out.videoSink)
            root._boundSelf = true
            root.live = Qt.binding(function () { return Media.screenPreviewActive })
        } else if (root.sid) {
            root._tok = Media.attachScreen(root.sid, out.videoSink)
            root._boundId = root.sid
            root.live = Media.isScreenLive(root.sid)   // см. VideoTile
            root.locked = Media.isLocked(root.sid)     // …и по той же причине
        }
    }
    function unbind() {
        if (root._tok === 0) return
        if (root._boundSelf) Media.detachScreenPreview(root._tok)
        else if (root._boundId) Media.detachScreen(root._boundId, root._tok)
        root._boundSelf = false
        root._boundId = 0
        root._tok = 0
        root.live = false
        root.locked = false
    }

    onSidChanged: { unbind(); bind(); root._syncSharerVolume() }
    onIsSelfChanged: { unbind(); bind() }
    Component.onCompleted: { bind(); root._syncSharerVolume() }
    Component.onDestruction: unbind()

    Connections {
        target: Media
        function onScreenVideoChanged(id, active) {
            if (!root.isSelf && id === root.sid) root.live = active
        }
        function onLockedChanged(id, isLocked) {
            if (!root.isSelf && id === root.sid) root.locked = isLocked
        }
    }
}
