import QtQuick
import QtQuick.Controls.Basic
import QtQuick.Effects
import MeetUp

// Лента чата с полем ввода — вся начинка без рамки вокруг. Одна и та же живёт
// в панели главного окна и в вынесенном окне поверх всех (ChatPipWindow):
// заводить второй чат значило бы чинить каждую мелочь дважды.
//
// Черновик, ответ и счётчик непрочитанного лежат не здесь, а в session у
// экрана конференции: чат вынесли в окно на полуслове — недописанное должно
// переехать вместе с ним.
Item {
    id: root

    // { draft, replyAuthor, replyText, unread, lastLang } — см. ConferenceScreen
    property var session: null
    property bool wide: false            // развёрнут: картинки крупнее
    // Окно пропускает клики насквозь: трогать здесь нечего, остаются одни
    // сообщения, и лента держится новейшего — листать её всё равно нечем.
    property bool bare: false
    // Лента на виду (а не за соседней вкладкой): гасит счётчик непрочитанного.
    property bool shown: true
    property bool popout: false          // мы в вынесенном окне
    property int topInset: 80            // сколько сверху занимает шапка поверх ленты
    property int cardRadius: 24          // скругление карточки, в которой лежим

    readonly property bool typing: input.activeFocus
    readonly property bool canSend: Conf.phase === "live"

    signal imageRequested()              // «+» → изображение
    signal filesRequested()
    signal folderRequested()
    signal filesDropped(var urls)        // перетащили файлы — повезёт Ferry
    signal imageOpened(string source)
    // Щёлкнули в поле ввода. Вынесенному окну этого мало, чтобы печатать:
    // щелчки его не активируют, и клавиатуру оно должно попросить само.
    signal keyboardWanted()
    signal keyboardReleased()            // Esc — печатать закончили

    function focusInput() { input.forceActiveFocus() }
    function toNewest() {
        root._pinned = true
        list.positionViewAtBeginning()   // в перевёрнутой ленте начало — новейшее
        if (root.session) root.session.unread = 0
    }

    // ---------------------------------------------------------------- отправка
    function send() {
        if (!root.canSend || input.text.trim() === "") return
        let t = input.text
        if (root.session.replyText !== "")
            t = Markup.reply(root.session.replyAuthor, root.session.replyText, t)
        // Язык последнего блока запомним: следующий кусок кода почти всегда на нём же.
        const m = input.text.match(/```([A-Za-z0-9+#-]+)[ \t]*\n/)
        if (m) root.session.lastLang = m[1]
        // Не ушло (слишком длинно, не зашифровалось) — черновик остаётся.
        if (!Conf.sendChat(t)) return
        input.clear()
        root.cancelReply()
        root.toNewest()
    }
    function startReply(author, text) {
        root.session.replyAuthor = author
        root.session.replyText = text
        root.keyboardWanted()
        root.focusInput()
    }
    function cancelReply() {
        root.session.replyAuthor = ""
        root.session.replyText = ""
    }
    // «Попросить в чате» из карточки Ferry: текст в поле ввода, отправит
    // человек сам — кнопка ничего не шлёт за него.
    function fill(text) {
        input.text = text
        input.cursorPosition = text.length
        root.keyboardWanted()
        root.focusInput()
    }
    // Обернуть выделенное значками; ничего не выделено — поставить курсор
    // между ними. Повторное нажатие на уже обёрнутом снимает обёртку.
    function wrapSelection(mark) {
        const a = input.selectionStart, b = input.selectionEnd, n = mark.length
        const t = input.text
        if (a >= n && t.substr(a - n, n) === mark && t.substr(b, n) === mark
            // «*» внутри «**» — это жирный, а не курсив.
            && !(n === 1 && a > 1 && t[a - 2] === mark && t[b + 1] === mark)) {
            input.remove(b, b + n)
            input.remove(a - n, a)
            input.select(a - n, b - n)
            return
        }
        input.insert(b, mark)
        input.insert(a, mark)
        if (a === b) input.cursorPosition = a + n
        else input.select(a + n, b + n)
    }
    // Блок кода: выделенное или пустое место для него.
    function insertCode() {
        const a = input.selectionStart, b = input.selectionEnd
        const t = input.text
        const pre = a > 0 && t[a - 1] !== "\n" ? "\n" : ""
        const open = pre + "```" + root.session.lastLang + "\n"
        const post = b < t.length && t[b] !== "\n" ? "\n" : ""
        input.insert(b, "\n```" + post)
        input.insert(a, open)
        if (a === b) input.cursorPosition = a + open.length
        else input.select(a + open.length, b + open.length)
        root.keyboardWanted()
        root.focusInput()
    }
    // Enter внутри блока кода: новая строка с тем же отступом.
    function newLine() {
        const pos = input.selectionStart
        if (input.selectionEnd > pos) input.remove(pos, input.selectionEnd)
        let pad = ""
        if (Markup.insideFence(input.text, pos)) {
            const from = input.text.lastIndexOf("\n", pos - 1) + 1
            pad = input.text.substring(from, pos).match(/^[ \t]*/)[0]
            // После открывающей скобки — на шаг глубже, как в любом редакторе.
            if (/[{(\[]\s*$/.test(input.text.substring(from, pos))) pad += "    "
        }
        input.insert(pos, "\n" + pad)
    }

    // ---------------------------------------------------------------- фон
    DotField { anchors.fill: parent; anchors.margins: 1 }

    // ---------------------------------------------------------------- лента
    // Человек стоит у новейшего. Лента сама держится нового края при вставке
    // строк (см. ChatModel), но не при смене собственной высоты: окно тянут,
    // поле ввода растёт — и новейшее уезжало бы под него.
    property bool _pinned: true
    on_PinnedChanged: if (_pinned && shown && session) session.unread = 0
    readonly property int bottomInset: root.bare ? 14 : composer.height + 12 + 18
    readonly property int feedCut: root.bare ? 1 : 36
    function _repin() { if (root._pinned) list.positionViewAtBeginning() }
    onBottomInsetChanged: { _repin(); Qt.callLater(_repin) }
    onWidthChanged: Qt.callLater(_repin)
    onHeightChanged: Qt.callLater(_repin)
    onWideChanged: Qt.callLater(_repin)
    onBareChanged: { tools.drop(); if (bare) { root._pinned = true; Qt.callLater(_repin) } }

    // Аватары помним и после ухода человека: его сообщения остались, и
    // превращать лицо в инициалы посреди разговора незачем.
    property var _faces: ({})
    function _learnFaces() {
        const a = Conf.participants
        let next = null
        for (let i = 0; i < a.length; ++i) {
            const url = a[i].avatarUrl || ""
            if (url !== "" && root._faces[a[i].id] !== url) {
                if (!next) next = Object.assign({}, root._faces)
                next[a[i].id] = url
            }
        }
        if (next) root._faces = next
    }
    Component.onCompleted: _learnFaces()
    Connections {
        target: Conf
        function onParticipantsChanged() { root._learnFaces() }
        function onChatArrived(self) {
            // Не прочитано и то, что пришло, пока лента была скрыта (другая
            // вкладка, убранная панель, полный экран), и то, что пришло под
            // читающего старое.
            if (self) root.toNewest()
            else if (!root.shown || !root._pinned) root.session.unread++
        }
    }
    // Вернулись к ленте, и она прижата к новому краю — всё прочитано. Если
    // человек стоял на старом, счётчик остаётся, и пилюля ведёт его к новому.
    onShownChanged: if (shown && root._pinned && root.session) root.session.unread = 0

    // Какие блоки кода развёрнуты: «кто-когда» -> { номер части: true }.
    property var _open: ({})
    function _setOpen(key, part, on) {
        const all = Object.assign({}, root._open)
        const one = Object.assign({}, all[key] || {})
        if (on) one[part] = true; else delete one[part]
        all[key] = one
        root._open = all
    }

    property bool _arriving: false       // строка вставляется прямо сейчас
    Connections {
        target: Conf.messages
        function onRowsAboutToBeInserted() { root._arriving = true }
        function onRowsInserted() {
            tools.drop()
            if (root._pinned) Qt.callLater(root._repin)
            Qt.callLater(function () { root._arriving = false })
        }
        function onModelReset() {
            root._pinned = true
            root._open = ({})
            if (root.session) root.session.unread = 0
        }
    }

    ListView {
        id: list
        anchors.fill: parent
        // Рамка карточки — не место для текста: затенения краёв лежат внутри
        // неё, и строка на последнем пикселе светилась бы поверх рамки.
        // Снизу она кончается под серединой поля ввода: ниже него сообщениям
        // выглядывать незачем.
        anchors.topMargin: 1
        anchors.bottomMargin: root.feedCut
        clip: true
        model: Conf.messages
        boundsBehavior: Flickable.StopAtBounds
        // Лента перевёрнута: индекс 0 — новейшее сообщение, и рисуется оно
        // внизу экрана. Это не украшение, а способ не иметь кода прокрутки:
        // новые строки приходят с того края, к которому лента и так прижата, и
        // держит её там сам ListView (подробности — в ChatModel.h).
        verticalLayoutDirection: ListView.BottomToTop
        cacheBuffer: 600

        // Поля под шапку и поле ввода: сама лента идёт во всю высоту и видна
        // сквозь их «стекло». В перевёрнутой ленте header — внизу.
        header: Item { width: 1; height: root.bottomInset - root.feedCut }
        footer: Item { width: 1; height: root.topInset }

        delegate: Item {
            id: row
            required property var model
            required property int index
            width: list.width
            height: message.implicitHeight
            ChatMessage {
                id: message
                // Во всю ширину окна: чат растягивают ради длинных строк кода.
                width: list.width - 32
                anchors.horizontalCenter: parent.horizontalCenter
                height: implicitHeight
                author: row.model.author
                text: row.model.text
                time: row.model.time
                self: row.model.self
                locked: row.model.locked
                image: row.model.image
                imageLocked: row.model.imageLocked
                imageDropped: row.model.imageDropped
                imageWidth: row.model.imageWidth
                imageHeight: row.model.imageHeight
                groupFirst: row.model.groupFirst
                groupLast: row.model.groupLast
                avatar: root._faces[row.model.senderId] || ""
                wide: root.wide
                openCode: root._open[row.model.msgKey] || ({})
                onCodeOpenRequested: function (part, on) { root._setOpen(row.model.msgKey, part, on) }
                onImageClicked: function (src) { root.imageOpened(src) }
                onFerryAsk: function (text) { root.fill(text) }
                onHoveredChanged: hovered ? tools.aim(message) : tools.leave(message)
                Component.onCompleted: if (root._arriving && row.index === 0) fresh = true
                Component.onDestruction: tools.forget(message)
            }
        }

        // Стоим ли у новейшего. Не atYEnd: тот требует попасть точно в край, а
        // человеку, не докрутившему трёх пикселей, пилюля «новые сообщения»
        // ни к чему — он их видит. Счёт простой: в перевёрнутой ленте
        // сообщения идут вверх от нуля, а ниже него только поле под ввод.
        readonly property bool atNewest: contentY + height >= root.bottomInset - root.feedCut - 28

        // Уйти от новейшего человек может только СВОИМ движением: вставка
        // строк и смена размеров тоже шевелят contentY, но мнения не меняют.
        // А вот оказаться у новейшего — хорошо, как бы это ни вышло.
        onContentYChanged: {
            tools.drop()
            if (moving || bar.pressed) root._pinned = atNewest
        }
        onAtNewestChanged: if (atNewest) root._pinned = true
        onMovementEnded: root._pinned = atNewest

        ScrollBar.vertical: ScrollBar {
            id: bar
            // Не во всю высоту ленты, а между шапкой и полем ввода: под ними
            // полоса ловила бы нажатия мимо кнопок и перематывала разговор.
            parent: root
            anchors { top: parent.top; topMargin: root.topInset - 6
                      bottom: parent.bottom; bottomMargin: root.bottomInset - 8
                      right: parent.right }
            policy: root.bare ? ScrollBar.AlwaysOff : ScrollBar.AsNeeded
            rightPadding: 4
            width: 12
            contentItem: Rectangle {
                implicitWidth: 5
                radius: 2.5
                color: bar.pressed || bar.hovered ? Theme.textMuted : Theme.borderStrong
                opacity: bar.size < 1 && (bar.active || bar.hovered) ? 1 : 0
                Behavior on opacity { NumberAnimation { duration: Theme.durMed } }
            }
            background: Item {}
        }
    }

    // Сообщения уходят под шапку и под поле ввода плавно, а не обрезаются.
    Rectangle {
        visible: !root.bare
        anchors { top: parent.top; left: parent.left; right: parent.right; margins: 1 }
        height: root.topInset
        topLeftRadius: root.cardRadius
        topRightRadius: root.cardRadius
        gradient: Gradient {
            GradientStop { position: 0; color: Theme.surface }
            GradientStop { position: 0.6; color: Qt.alpha(Theme.surface, 0.8) }
            GradientStop { position: 1; color: Qt.alpha(Theme.surface, 0) }
        }
    }
    Rectangle {
        visible: !root.bare
        anchors { bottom: parent.bottom; left: parent.left; right: parent.right; margins: 1 }
        height: root.bottomInset + 6
        bottomLeftRadius: root.cardRadius
        bottomRightRadius: root.cardRadius
        gradient: Gradient {
            GradientStop { position: 0; color: Qt.alpha(Theme.surface, 0) }
            GradientStop { position: 0.3; color: Qt.alpha(Theme.surface, 0.72) }
            GradientStop { position: 0.6; color: Theme.surface }
        }
    }

    // ---------------------------------------------------------------- пусто
    Column {
        visible: list.count === 0 && root.canSend
        anchors.centerIn: parent
        anchors.verticalCenterOffset: root.bare ? 0 : (root.topInset - root.bottomInset) / 2
        width: Math.min(parent.width - 48, 300)
        spacing: 0
        BrandMark {
            visible: root.height > 380
            anchors.horizontalCenter: parent.horizontalCenter
            size: 104
        }
        Item { visible: root.height > 380; width: 1; height: 18 }
        Text {
            width: parent.width
            horizontalAlignment: Text.AlignHCenter
            wrapMode: Text.WordWrap
            text: "Начните разговор"
            color: Theme.text
            font.family: Theme.displayFont
            font.pixelSize: root.width < 330 ? 18 : 21
            font.weight: Font.Bold
            font.letterSpacing: -0.4
        }
        Item { width: 1; height: 10 }
        Text {
            width: parent.width
            horizontalAlignment: Text.AlignHCenter
            wrapMode: Text.WordWrap
            lineHeight: 1.35
            text: "Переписку видят все, кто в комнате. Когда выйдут все, она исчезнет."
            color: Theme.meta
            font.family: Theme.uiFont
            font.pixelSize: Theme.textMd
            font.weight: Font.Medium
        }
    }

    // ---------------------------------------------------- действия над сообщением
    // Одна панелька на всю ленту: показывается у того сообщения, над которым
    // мышь. Заводить её в каждом сообщении — сотня спрятанных копий.
    Rectangle {
        id: tools
        property Item target: null
        property point at: Qt.point(0, 0)
        property bool copied: false

        function aim(m) {
            if (root.bare || list.moving || m.locked) return
            tools.copied = false
            tools.target = m
            const p = m.mapToItem(root, m.anchorPoint())
            tools.at = Qt.point(m.self ? p.x - tools.width : p.x, p.y - tools.height + 4)
            hideSoon.stop()
        }
        function leave(m) { if (tools.target === m) hideSoon.restart() }
        function forget(m) { if (tools.target === m) tools.target = null }
        function drop() { tools.target = null }
        Timer {     // дать мыши доехать до панельки через зазор
            id: hideSoon
            interval: 160
            onTriggered: if (!toolsHover.hovered) tools.target = null
        }

        visible: target !== null
        z: 20
        x: Math.max(8, Math.min(root.width - width - 8, at.x))
        y: Math.max(root.topInset - 26, at.y)
        width: toolsRow.implicitWidth + 6
        height: 38
        radius: 14
        color: Theme.surface
        border.width: 1
        border.color: Theme.borderStrong
        // blocking: сообщение под панелькой не должно считать мышь своей —
        // иначе панелька перепрыгивала бы к соседу, над которым лежит.
        HoverHandler {
            id: toolsHover
            blocking: true
            onHoveredChanged: if (!hovered) hideSoon.restart()
        }

        Row {
            id: toolsRow
            anchors.centerIn: parent
            ChatTool {
                size: 32; radius: 11; iconSize: 16
                icon: "smile"; tip: "Реакции"; soon: true; tipAbove: true
            }
            ChatTool {
                size: 32; radius: 11; iconSize: 16
                icon: "reply"; tip: "Ответить"; tipAbove: true
                onClicked: {
                    const m = tools.target
                    if (!m) return
                    root.startReply(m.author, m.text !== "" ? m.text : "изображение")
                    tools.drop()
                }
            }
            ChatTool {
                size: 32; radius: 11; iconSize: 16
                visible: tools.target !== null && tools.target.text !== ""
                icon: tools.copied ? "check" : "copy"; tip: "Копировать"; tipAbove: true
                onClicked: {
                    if (!tools.target) return
                    // Выделили кусок — копируем его: в вынесенном окне Ctrl+C
                    // нажать некуда, клавиатура у другой программы.
                    Sys.copyText(tools.target.selection || tools.target.text)
                    tools.copied = true
                }
            }
        }
    }

    // ---------------------------------------------------------- новые сообщения
    // Единственное, что нужно человеку, которого лента не дёргает, — знать,
    // что он что-то пропустил, и вернуться одним нажатием.
    Rectangle {
        id: pill
        visible: !root.bare && root.session !== null && root.session.unread > 0 && !root._pinned
        anchors.horizontalCenter: parent.horizontalCenter
        anchors.bottom: parent.bottom
        anchors.bottomMargin: composer.height + 28
        z: 6
        width: pillRow.implicitWidth + 28
        height: 36
        radius: 18
        color: Theme.accent
        border.width: 3
        border.color: Theme.surface
        Row {
            id: pillRow
            anchors.centerIn: parent
            spacing: 7
            AppIcon {
                anchors.verticalCenter: parent.verticalCenter
                name: "arrow-down"
                size: 14
                color: Theme.accentFg
            }
            Text {
                anchors.verticalCenter: parent.verticalCenter
                text: !root.session ? "" : root.session.unread === 1
                      ? "Новое сообщение" : "Новых сообщений: " + root.session.unread
                color: Theme.accentFg
                font.family: Theme.uiFont
                font.pixelSize: Theme.textXs
                font.weight: Font.Bold
            }
        }
        MouseArea {
            anchors.fill: parent
            cursorShape: Qt.PointingHandCursor
            onClicked: root.toNewest()
        }
    }
    // Далеко от новейшего, но нового нет — та же дорога вниз, тише.
    ChatTool {
        visible: !root.bare && !root._pinned && !pill.visible && list.count > 0
        anchors.right: composer.right
        anchors.bottom: parent.bottom
        anchors.bottomMargin: composer.height + 26
        z: 6
        size: 36; radius: 18; iconSize: 16
        filled: true
        icon: "arrow-down"; tip: "К новым"; tipAbove: true
        onClicked: root.toNewest()
    }

    // ---------------------------------------------------------------- ввод
    Rectangle {
        id: composer
        visible: !root.bare
        anchors.bottom: parent.bottom
        anchors.bottomMargin: 12
        anchors.horizontalCenter: parent.horizontalCenter
        width: parent.width - 24
        height: column.implicitHeight + 14
        radius: 22
        color: Theme.glass
        border.width: 1
        border.color: input.activeFocus ? Theme.accentInk : Theme.borderStrong
        Behavior on border.color { ColorAnimation { duration: Theme.durFast } }
        z: 8

        // Мягкое кольцо фокуса снаружи рамки.
        Rectangle {
            anchors.fill: parent
            anchors.margins: -3
            z: -1
            radius: parent.radius + 3
            color: "transparent"
            border.width: 3
            border.color: Theme.accentSoft
            opacity: input.activeFocus ? 1 : 0
            Behavior on opacity { NumberAnimation { duration: Theme.durFast } }
        }
        // Мимо кнопок и текста — тоже в поле: рамка обещает, что она вся поле.
        TapHandler { onTapped: { root.keyboardWanted(); root.focusInput() } }

        Column {
            id: column
            x: 7; y: 7
            width: parent.width - 14
            spacing: 7

            // ---- на что отвечаем ----
            Rectangle {
                visible: root.session !== null && root.session.replyText !== ""
                width: parent.width
                height: 48
                radius: 15
                color: Theme.surface3
                Rectangle {
                    x: 11; y: 10
                    width: 3; height: parent.height - 20
                    radius: 1.5
                    color: Theme.accentInk
                }
                Column {
                    anchors.verticalCenter: parent.verticalCenter
                    x: 23
                    width: parent.width - 23 - 44
                    spacing: 1
                    Text {
                        width: parent.width
                        elide: Text.ElideRight
                        textFormat: Text.PlainText
                        text: root.session ? root.session.replyAuthor : ""
                        color: Theme.text
                        font.family: Theme.uiFont
                        font.pixelSize: Theme.textXs
                        font.weight: Font.Bold
                    }
                    Text {
                        width: parent.width
                        elide: Text.ElideRight
                        textFormat: Text.PlainText
                        maximumLineCount: 1
                        text: root.session ? Markup.preview(root.session.replyText) : ""
                        color: Theme.meta
                        font.family: Theme.uiFont
                        font.pixelSize: Theme.textXs
                        font.weight: Font.Medium
                    }
                }
                ChatTool {
                    anchors.right: parent.right
                    anchors.rightMargin: 7
                    anchors.verticalCenter: parent.verticalCenter
                    size: 32; radius: 11; iconSize: 15
                    icon: "x"; tip: "Не отвечать"; tipAbove: true
                    onClicked: root.cancelReply()
                }
            }

            Item {
                width: parent.width
                height: Math.max(42, field.height)

                ChatTool {
                    id: plus
                    anchors.bottom: parent.bottom
                    size: 42; radius: 15; iconSize: 20
                    icon: "plus"; tip: attach.opened ? "" : "Прикрепить"; tipAbove: true
                    enabled: root.canSend
                    on: attach.opened
                    onClicked: attach.opened ? attach.close() : attach.open()
                }

                Flickable {
                    id: field
                    anchors.left: plus.right
                    anchors.right: smile.left
                    anchors.bottom: parent.bottom
                    // Пять строк; коду нужно больше. Но не больше половины
                    // чата — за вводом должно быть видно, на что отвечаешь.
                    readonly property bool hasCode: input.text.indexOf("```") >= 0
                    readonly property real cap: Math.max(42,
                        Math.min((hasCode ? 12 : 5) * 20 + 22, root.height * 0.5))
                    height: Math.min(input.implicitHeight, cap)
                    clip: true
                    boundsBehavior: Flickable.StopAtBounds
                    flickableDirection: Flickable.VerticalFlick
                    ScrollBar.vertical: ScrollBar {
                        id: inputBar
                        width: 8
                        padding: 2
                        contentItem: Rectangle {
                            radius: 2
                            color: Theme.borderStrong
                            opacity: field.contentHeight > field.height + 1 ? 1 : 0
                        }
                        background: Item {}
                    }

                    TextArea.flickable: TextArea {
                        id: input
                        enabled: root.canSend
                        placeholderText: "Сообщение…"
                        placeholderTextColor: Theme.meta
                        color: Theme.text
                        selectionColor: Theme.accent
                        selectedTextColor: Theme.accentFg
                        // Пишут код — пишут моноширинным: в пропорциональном
                        // шрифте отступы не видны.
                        font.family: field.hasCode ? Theme.monoFont : Theme.uiFont
                        font.pixelSize: Theme.textMd
                        font.weight: field.hasCode ? Font.Normal : Font.Medium
                        wrapMode: TextArea.Wrap
                        textFormat: TextArea.PlainText
                        selectByMouse: true
                        leftPadding: 8
                        rightPadding: 10
                        topPadding: 11
                        bottomPadding: 11
                        background: Item {}

                        Component.onCompleted: {
                            if (!root.session) return
                            text = root.session.draft
                            cursorPosition = text.length
                        }
                        onTextChanged: if (root.session) root.session.draft = text
                        onPressed: root.keyboardWanted()

                        Keys.onPressed: function (e) {
                            const ctrl = e.modifiers & Qt.ControlModifier
                            const shift = e.modifiers & Qt.ShiftModifier
                            if (e.key === Qt.Key_Return || e.key === Qt.Key_Enter) {
                                e.accepted = true
                                // Недописанный блок кода Enter не отправляет:
                                // в нём строки и есть содержание.
                                const inCode = Markup.insideFence(input.text, input.cursorPosition)
                                if (ctrl || (AV.enterSends && !shift && !inCode)) root.send()
                                else root.newLine()
                                return
                            }
                            if (e.key === Qt.Key_Escape) {
                                e.accepted = true
                                if (root.session.replyText !== "") { root.cancelReply(); return }
                                input.focus = false
                                root.keyboardReleased()
                                return
                            }
                            // Табуляция в коде — отступ, а не уход из поля.
                            if (e.key === Qt.Key_Tab
                                && Markup.insideFence(input.text, input.cursorPosition)) {
                                e.accepted = true
                                input.insert(input.cursorPosition, "    ")
                                return
                            }
                            // Закрывающая скобка на пустой строке — на шаг левее.
                            if (e.text === "}" && Markup.insideFence(input.text, input.cursorPosition)) {
                                const at = input.cursorPosition
                                const from = input.text.lastIndexOf("\n", at - 1) + 1
                                if (/^ *$/.test(input.text.substring(from, at)) && at - from >= 4)
                                    input.remove(at - 4, at)
                                return
                            }
                            if (!ctrl || e.modifiers & Qt.AltModifier) return
                            // Ctrl+V со скриншотом отправляет картинку — так
                            // быстрее всего показать, о чём речь. В буфере не
                            // картинка — ответ false, и вставка идёт своим
                            // чередом, как обычный текст.
                            if (e.key === Qt.Key_V) {
                                if (!shift && Conf.sendClipboardImage()) e.accepted = true
                                return
                            }
                            const mark = e.key === Qt.Key_B ? "**" : e.key === Qt.Key_I ? "*"
                                       : e.key === Qt.Key_U ? "__" : e.key === Qt.Key_E ? "`" : ""
                            if (mark === "") return
                            e.accepted = true
                            root.wrapSelection(mark)
                        }
                    }
                }

                ChatTool {
                    id: smile
                    anchors.right: sendBtn.left
                    anchors.bottom: parent.bottom
                    size: 42; radius: 15; iconSize: 20
                    icon: "smile"; tip: "Смайлики и стикеры"; soon: true; tipAbove: true
                }
                ChatTool {
                    id: sendBtn
                    anchors.right: parent.right
                    anchors.bottom: parent.bottom
                    size: 42; radius: 15; iconSize: 20
                    filled: true
                    accent: input.text.trim() !== ""
                    enabled: root.canSend
                    icon: "arrow-up"; tipAbove: true
                    tip: AV.enterSends ? "Отправить · Enter" : "Отправить · Ctrl+Enter"
                    onClicked: { root.send(); if (input.activeFocus || !root.popout) root.focusInput() }
                }
            }
        }

        // ---- что приложить ----
        Popup {
            id: attach
            // Вынесенный чат бывает ниже самого меню: тогда строки идут без
            // пояснений, а margins не даёт верхним пунктам уйти за край окна.
            readonly property bool low: composer.y < 4 * 54 + 2 * padding + 16
            margins: 6
            y: -height - 10
            x: 0
            width: Math.min(300, composer.width)
            padding: 8
            // Щелчок по самому «+» закрывает его кнопкой, а не «мимо меню»:
            // иначе меню тут же открывалось бы заново.
            closePolicy: Popup.CloseOnEscape | Popup.CloseOnPressOutsideParent
            enter: Transition {
                NumberAnimation { property: "opacity"; from: 0; to: 1; duration: 120 }
                NumberAnimation { property: "scale"; from: 0.96; to: 1; duration: 140; easing.type: Easing.OutCubic }
            }
            exit: Transition { NumberAnimation { property: "opacity"; to: 0; duration: 90 } }
            transformOrigin: Popup.BottomLeft
            background: Rectangle {
                color: Theme.surface
                radius: 22
                border.width: 1
                border.color: Theme.borderStrong
            }
            contentItem: Column {
                Repeater {
                    model: [
                        { icon: "image", title: "Изображение",
                          sub: "Сожмём до " + Server.chatImageMaxKb + " КБ", act: 0 },
                        { icon: "code", title: "Блок кода",
                          sub: "Подсветка C++, Python, JS и других", act: 3 },
                        { icon: "file", title: "Файлы через Ferry",
                          sub: "Любого размера, шифруем у вас", act: 1 },
                        { icon: "folder", title: "Папку через Ferry",
                          sub: "Дерево целиком, пустые папки тоже", act: 2 }
                    ]
                    delegate: Rectangle {
                        id: entry
                        required property var modelData
                        width: attach.availableWidth
                        height: attach.low ? 38 : 54
                        radius: 15
                        color: entryMa.containsMouse ? Theme.surface2 : "transparent"
                        AppIcon {
                            x: 14
                            anchors.verticalCenter: parent.verticalCenter
                            name: entry.modelData.icon
                            size: 18
                            color: Theme.text
                        }
                        Column {
                            x: 44
                            width: parent.width - 54
                            anchors.verticalCenter: parent.verticalCenter
                            spacing: 1
                            Text {
                                width: parent.width
                                elide: Text.ElideRight
                                text: entry.modelData.title
                                color: Theme.text
                                font.family: Theme.uiFont
                                font.pixelSize: Theme.textMd
                                font.weight: Font.DemiBold
                            }
                            Text {
                                width: parent.width
                                elide: Text.ElideRight
                                visible: !attach.low
                                text: entry.modelData.sub
                                color: Theme.meta
                                font.family: Theme.uiFont
                                font.pixelSize: Theme.textXs
                            }
                        }
                        MouseArea {
                            id: entryMa
                            anchors.fill: parent
                            hoverEnabled: true
                            cursorShape: Qt.PointingHandCursor
                            onClicked: {
                                attach.close()
                                switch (entry.modelData.act) {
                                case 0: root.imageRequested(); break
                                case 1: root.filesRequested(); break
                                case 2: root.folderRequested(); break
                                case 3: root.insertCode(); break
                                }
                            }
                        }
                    }
                }
            }
        }
    }

    // Почему не ушло (слишком длинно, картинка не читается). В главном окне об
    // этом говорит сам экран, над доком, а в вынесенном сказать больше некому.
    Rectangle {
        id: toast
        property string text: ""
        visible: root.popout && text !== ""
        anchors.horizontalCenter: parent.horizontalCenter
        anchors.bottom: parent.bottom
        anchors.bottomMargin: root.bottomInset + 4
        z: 30
        width: Math.min(toastText.implicitWidth + 32, root.width - 24)
        height: toastText.implicitHeight + 20
        radius: 16
        color: Theme.surface3
        border.width: 1
        border.color: Theme.borderStrong
        Text {
            id: toastText
            anchors.centerIn: parent
            width: Math.min(implicitWidth, root.width - 56)
            horizontalAlignment: Text.AlignHCenter
            wrapMode: Text.WordWrap
            text: toast.text
            color: Theme.text
            font.family: Theme.uiFont
            font.pixelSize: Theme.textSm
            font.weight: Font.Medium
        }
        Timer { id: toastReset; interval: 3500; onTriggered: toast.text = "" }
        Connections {
            target: Conf
            function onChatImageFailed(text) { toast.text = text; toastReset.restart() }
        }
    }

    // ---------------------------------------------------------- перетаскивание
    // Одна картинка уходит обычным сообщением; всё остальное — через лист Ferry.
    DropArea {
        id: drop
        anchors.fill: parent
        z: 50
        enabled: root.canSend && !root.bare
        property bool oneImage: false
        function isImage(url) { return /\.(png|jpe?g|gif|bmp|webp)$/i.test(String(url)) }
        onEntered: function (d) {
            d.accepted = d.hasUrls
            oneImage = d.hasUrls && d.urls.length === 1 && isImage(d.urls[0])
        }
        onDropped: function (d) {
            if (!d.hasUrls) return
            if (d.urls.length === 1 && isImage(d.urls[0])) Conf.sendImageFile(d.urls[0])
            else root.filesDropped(d.urls)
            d.accept()
        }
        Rectangle {
            visible: drop.containsDrag
            anchors.fill: parent
            anchors.margins: 10
            radius: Math.max(8, root.cardRadius - 10)
            color: Qt.rgba(0, 0, 0, 0.6)
            border.width: 2
            border.color: Theme.accent
            Column {
                anchors.centerIn: parent
                width: parent.width - 40
                spacing: 6
                Text {
                    width: parent.width
                    horizontalAlignment: Text.AlignHCenter
                    wrapMode: Text.Wrap
                    text: drop.oneImage ? "Отпустите — отправим картинкой"
                                        : "Отпустите — повезём через Ferry"
                    color: "white"
                    font.family: Theme.uiFont
                    font.pixelSize: Theme.textMd
                    font.weight: Font.DemiBold
                }
                Text {
                    width: parent.width
                    horizontalAlignment: Text.AlignHCenter
                    wrapMode: Text.Wrap
                    text: drop.oneImage ? "Сожмём до " + Server.chatImageMaxKb + " КБ"
                                        : "Файлы и папки любого размера, шифруем у вас"
                    color: "#d0d0d0"
                    font.family: Theme.uiFont
                    font.pixelSize: Theme.textSm
                }
            }
        }
    }
}
