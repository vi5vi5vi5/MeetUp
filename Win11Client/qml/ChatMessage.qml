import QtQuick
import QtQuick.Effects
import QtQuick.Shapes
import MeetUp

// Одно сообщение ленты. Своё — справа, акцентом; чужое — слева, с аватаром.
//
// Реплики одного человека подряд собраны в группу (ChatModel.groupFirst /
// groupLast): имя и время — у первой, аватар — у последней, а углы пузырей
// внутри группы поджаты, чтобы группа читалась одним куском.
//
// Текст приходит с разметкой как в Discord и разбирается в C++ (Markup.parse)
// на части: пузыри с текстом и цитатой и блоки кода. Код живёт СВОИМ блоком, а
// не внутри пузыря: ему нужна вся ширина ленты и тёмный фон, а на лайме
// подсветка не читалась бы вовсе.
Item {
    id: root

    property string author: ""
    property string text: ""
    property string time: ""
    property bool self: false
    property string avatar: ""
    property bool groupFirst: true
    property bool groupLast: true
    property bool wide: false            // чат развёрнут — картинки крупнее
    // Сообщение только что пришло — въезжает; лента истории стоит на месте.
    property bool fresh: false
    // Сообщение зашифровано ключом, которого у нас нет. Показать шифротекст
    // было бы враньём, промолчать — потерей сообщения: показываем, что оно
    // было, и почему его не видно.
    property bool locked: false
    // Картинка: ссылка image://chatimg/<id> либо пусто. Три разных «пусто»,
    // и путать их нельзя — см. заглушки ниже.
    property string image: ""
    property bool imageLocked: false     // зашифрована, ключа нет
    property bool imageDropped: false    // была, но вытеснена из истории сервера
    // Размеры картинки в пикселях, известные ДО загрузки (их приносит модель,
    // C++ читает их из заголовка JPEG). По ним отводится место, и пузырь не
    // прыгает с нулевой высоты, когда картинка приезжает.
    property int imageWidth: 0
    property int imageHeight: 0
    // Блоки кода, развёрнутые целиком: номер части -> true. Держит лента —
    // сообщение, уехавшее за край и вернувшееся, должно вернуться тем же.
    property var openCode: ({})

    signal imageClicked(string source)
    // Карточка Ferry просит вставить текст в поле ввода («Попросить в чате»).
    signal ferryAsk(string text)
    signal codeOpenRequested(int part, bool open)

    // Что выделено мышью в пузырях (для «Копировать»).
    property string selection: ""

    readonly property bool hovered: hover.hovered
    HoverHandler { id: hover }

    readonly property int avatarLane: root.self ? 0 : 40        // аватар 32 + 8
    readonly property real _lane: Math.max(80, width - avatarLane)
    // Пузырь растёт вместе с лентой, но не во всю её ширину: по краю видно, кто
    // говорит, а строку длиннее восьмисот точек глаз теряет на переносе.
    readonly property real _bubbleMax: Math.min(_lane, Math.max(300, Math.min(_lane * 0.72, 800)))
    // Коду нужна вся ширина: его строки не переносятся.
    readonly property real _codeMax: _lane
    readonly property color _link: root.self ? Theme.accentFg : Theme.accentInk
    readonly property color _ink: root.self ? Theme.accentFg : Theme.text
    // Строчный код и цитата — плашкой чуть темнее своего пузыря.
    readonly property color _inset: root.self ? Qt.tint(Theme.accent, Qt.rgba(16 / 255, 18 / 255, 10 / 255, 0.13))
                                              : Theme.surface3

    // Предпросмотр ссылки: только первой в сообщении (у мессенджеров так же —
    // три карточки подряд под одной репликой превращают ленту в витрину).
    // Спрашивать сервер можно, если он это умеет, человек не выключил, и
    // комната не под сквозным шифрованием — там сервер адреса ссылок иначе не
    // видит, и показывать их ему без разрешения нельзя.
    readonly property bool _previewsOn: Server.linkPreviews && AV.linkPreviews
                                        && (!Crypto.active || AV.linkPreviewsE2E)
    readonly property string previewUrl: root.locked ? "" : Markup.firstUrl(root.text)
    // Ссылка Ferry узнаётся по форме адреса на любом домене. Её карточку
    // рисует сам клиент — у сервера её не спрашиваем: часть после # там ключ,
    // а сама страница раздачи ничего интересного серверу не покажет.
    readonly property bool _ferry: root.previewUrl !== "" && Ferry.isFerryLink(root.previewUrl)
    // Ссылку Ferry в пузыре не показываем: за неё говорит карточка, а сама
    // ссылка — это полторы строки base64 с ключом, читать там нечего. Слова
    // вокруг («Держите логи:») остаются; было только ссылкой — пузыря нет.
    readonly property string _shownText: root.locked ? "" : root._ferry
        ? root.text.replace(root.previewUrl, "").replace(/[ \t]{2,}/g, " ").trim()
        : root.text
    readonly property var parts: _shownText === "" ? [] : Markup.parse(_shownText)
    readonly property bool _hasPic: root.image !== "" || root.imageLocked || root.imageDropped

    // Внешний угол группы: круглый у первой реплики, поджатый у следующих.
    // Второй блок того же сообщения — тоже «следующий».
    function _corner(first) { return first && root.groupFirst ? 18 : 6 }

    // Куда ставить панельку действий: правый верхний угол своего сообщения или
    // левый верхний чужого, в координатах самого сообщения.
    function anchorPoint() {
        return Qt.point(root.self ? root.width : root.avatarLane, body.y + head.height
                        + (head.visible ? body.spacing : 0))
    }

    implicitHeight: body.y + body.implicitHeight
    // ширину задаёт лента

    // Аватар — у последней реплики группы, по нижнему краю.
    Avatar {
        visible: !root.self && root.groupLast
        anchors.bottom: parent.bottom
        size: 32
        name: root.author
        source: root.avatar
    }

    Column {
        id: body
        x: root.avatarLane
        y: root.groupFirst ? 16 : 3
        width: root._lane
        spacing: 3

        transform: Translate { id: slide }
        ParallelAnimation {
            running: root.fresh
            NumberAnimation { target: body; property: "opacity"; from: 0; to: 1
                              duration: 220; easing.type: Easing.OutCubic }
            NumberAnimation { target: slide; property: "y"; from: 10; to: 0
                              duration: 280; easing.type: Easing.OutCubic }
        }

        Row {
            id: head
            visible: root.groupFirst
            height: visible ? 18 : 0
            x: root.self ? parent.width - width - 5 : 5
            spacing: 6
            Text {
                id: who
                visible: !root.self && root.author !== ""
                width: Math.min(implicitWidth, root._lane - when.implicitWidth - 20)
                elide: Text.ElideRight
                textFormat: Text.PlainText         // имя выбирает собеседник
                text: root.author
                color: Theme.text
                font.family: Theme.uiFont
                font.pixelSize: Theme.textXs
                font.weight: Font.Bold
            }
            Text {
                id: when
                text: root.time
                color: Theme.meta
                font.family: Theme.uiFont
                font.pixelSize: Theme.textXs
                font.weight: Font.Medium
            }
        }

        // Заглушка вместо пузыря: замок и объяснение.
        Stub {
            visible: root.locked
            icon: "lock"
            // Две разные ситуации и два разных действия — см. LockPlate.
            text: Crypto.active ? "Зашифровано другим ключом" : "Зашифровано, нужен ключ"
        }

        // ---- Картинка ----
        // Показываем над текстом: подпись читается после того, что подписано.
        Item {
            id: pic
            visible: root.image !== ""
            x: root.self ? parent.width - width : 0
            // Коробка считается по ИЗВЕСТНЫМ размерам, а не по implicit-
            // размерам самой картинки: те появляются только после загрузки,
            // и пузырь вставлялся бы нулевой высоты, а потом подпрыгивал.
            // Высокие (снимок телефона) ограничены по высоте, иначе один
            // скриншот занимал бы весь экран.
            readonly property real _w: Math.min(root.wide ? 460 : 272, root._lane,
                                                Math.max(120, root.imageWidth))
            readonly property real _ratio: root.imageWidth > 0 ? root.imageHeight / root.imageWidth : 0
            readonly property real _maxH: root.wide ? 460 : 340
            width: Math.round(_ratio * _w > _maxH ? Math.max(120, _maxH / _ratio) : _w)
            height: Math.round(Math.min(_maxH, width * _ratio))

            Image {
                id: shot
                anchors.fill: parent
                source: root.image
                // Просим ровно тот размер, в котором показываем: провайдер
                // отдаст уменьшенную копию, а не полный кадр (см. ChatImages).
                sourceSize.width: Math.round(width * Screen.devicePixelRatio)
                fillMode: Image.PreserveAspectCrop
                smooth: true
                asynchronous: true
                layer.enabled: true
                layer.effect: MultiEffect {
                    maskEnabled: true
                    maskSource: picMask
                    maskThresholdMin: 0.5
                    maskSpreadAtMin: 1.0
                }
            }
            Item {
                id: picMask
                anchors.fill: parent
                layer.enabled: true
                visible: false
                Rectangle { anchors.fill: parent; radius: 18; color: "white" }
            }
            Rectangle {              // рамка вместо тени: дешевле и в духе темы
                anchors.fill: parent
                color: "transparent"
                radius: 18
                border.width: 1
                border.color: Theme.border
            }
            TapHandler {
                gesturePolicy: TapHandler.ReleaseWithinBounds
                onTapped: root.imageClicked(root.image)
            }
            HoverHandler { cursorShape: Qt.PointingHandCursor }
        }
        // Оба «картинки не видно», с разными объяснениями: ключ можно ввести,
        // а вытесненную из истории уже не вернуть.
        Stub {
            visible: root.image === "" && (root.imageLocked || root.imageDropped)
            icon: root.imageDropped ? "image" : "lock"
            text: root.imageDropped ? "Изображение больше не хранится"
                : Crypto.active ? "Изображение зашифровано другим ключом"
                                : "Изображение зашифровано, нужен ключ"
        }

        // ---- Текст и код ----
        Repeater {
            model: root.parts
            delegate: Loader {
                required property var modelData
                required property int index
                x: root.self ? body.width - width : 0
                sourceComponent: modelData.kind === "code" ? codeBlock : bubble
            }
        }

        // Предпросмотр первой ссылки — под пузырём, на ширину самого широкого
        // пузыря. Пока ответа нет, его нет и в раскладке (высота ноль).
        LinkPreviewCard {
            x: root.self ? parent.width - width : 0
            width: Math.min(root._bubbleMax, 320)
            url: root._previewsOn && !root._ferry ? root.previewUrl : ""
        }

        // Ferry — во всю ширину ленты: это не подпись к сообщению, а предмет,
        // с которым работают (принять, остановить, открыть папку).
        FerryCard {
            x: root.self ? parent.width - width : 0
            width: Math.min(root._lane, 360)
            url: root._ferry ? root.previewUrl : ""
            author: root.author
            self: root.self
            onAsk: function (text) { root.ferryAsk(text) }
        }
    }

    // Пунктирная рамка вместо заливки — чтобы заглушку не приняли за
    // пришедший текст.
    component Stub: Item {
        id: stub
        property string icon: ""
        property string text: ""
        x: root.self ? body.width - width : 0
        width: Math.min(stubText.implicitWidth + 50, root._lane)
        height: stubText.implicitHeight + 20
        Shape {
            anchors.fill: parent
            preferredRendererType: Shape.CurveRenderer
            ShapePath {
                strokeColor: Theme.borderStrong
                strokeWidth: 1
                strokeStyle: ShapePath.DashLine
                dashPattern: [4, 3]
                fillColor: "transparent"
                PathRectangle {
                    x: 0.5; y: 0.5
                    width: stub.width - 1; height: stub.height - 1
                    radius: Math.min(18, stub.height / 2)
                }
            }
        }
        AppIcon {
            x: 14
            anchors.verticalCenter: parent.verticalCenter
            name: stub.icon
            size: 14
            color: Theme.meta
        }
        Text {
            id: stubText
            x: 36
            width: stub.width - 50
            anchors.verticalCenter: parent.verticalCenter
            wrapMode: Text.WordWrap
            text: stub.text
            color: Theme.meta
            font.family: Theme.uiFont
            font.pixelSize: Theme.textSm
            font.weight: Font.Medium
        }
    }

    Component {
        id: codeBlock
        ChatCode {
            readonly property var part: parent ? parent.modelData : null
            readonly property int no: parent ? parent.index : 0
            readonly property int outer: root._corner(no === 0 && !root._hasPic)
            code: part ? part.code : ""
            lang: part ? part.lang : ""
            label: part ? part.label : ""
            lines: part ? part.lines : 1
            cols: part ? part.cols : 0
            maxWidth: root._codeMax
            radiusTL: root.self ? 18 : outer
            radiusTR: root.self ? outer : 18
            radiusBL: root.self ? 18 : 6
            radiusBR: root.self ? 6 : 18
            open: root.openCode[no] === true
            onOpenRequested: function (on) { root.codeOpenRequested(no, on) }
        }
    }

    Component {
        id: bubble
        Rectangle {
            id: box
            readonly property var part: parent ? parent.modelData : null
            readonly property int no: parent ? parent.index : 0
            readonly property int outer: root._corner(no === 0 && !root._hasPic)
            readonly property string body: part ? part.text : ""
            readonly property bool hasText: body !== ""
            readonly property bool hasQuote: part ? part.quote !== "" : false
            // У Manrope курсива нет, а сделанный наклоном Windows берёт из самого
            // тонкого начертания — волосок посреди обычного текста. Поэтому
            // курсив — настоящим курсивом системного шрифта.
            readonly property string html: "<style>i{font-family:'Segoe UI'}</style>"
                + Markup.toHtml(body, root._link, root._inset, root._ink, Theme.monoFont)

            // Невидимые мерки. Ширину пузыря нельзя брать у самого TextEdit:
            // при переносе строк его implicitWidth считается уже ПО
            // ПЕРЕНЕСЁННОМУ тексту, и привязка ширины к нему сходится в петлю,
            // ужимая абзац в колонку по слову. Обычный Text без переносов
            // честно меряет строку — вместе с жирным и кодом внутри неё.
            Text {
                id: probe
                visible: false
                textFormat: Text.RichText
                text: box.hasText ? box.html : ""
                font: msg.font
            }
            Text {
                id: quoteProbe
                visible: false
                textFormat: Text.PlainText
                text: box.hasQuote ? box.part.quote : ""
                font: quoteText.font
            }
            readonly property real _textW: hasText ? Math.ceil(probe.implicitWidth) + 1 : 0
            readonly property real _quoteW: hasQuote
                ? Math.ceil(Math.max(quoteProbe.implicitWidth, quoteWho.implicitWidth)) + 23 : 0

            width: Math.min(root._bubbleMax, Math.max(_textW + 28, _quoteW + 12, 36))
            height: (hasQuote ? quote.y + quote.height + (hasText ? 7 : 6) : 9)
                    + (hasText ? msg.implicitHeight + 9 : 0)

            color: root.self ? Theme.accent : Theme.surface2
            topLeftRadius: root.self ? 18 : outer
            topRightRadius: root.self ? outer : 18
            bottomLeftRadius: root.self ? 18 : 6
            bottomRightRadius: root.self ? 6 : 18

            // Цитата: на что отвечают. Одной строкой — это напоминание, а не
            // повтор; цитата без автора («> текст») показывается целиком.
            Rectangle {
                id: quote
                visible: box.hasQuote
                x: 6; y: 6
                width: box.width - 12
                height: quoteCol.implicitHeight + 14
                radius: 13
                color: root._inset
                Column {
                    id: quoteCol
                    x: 11; y: 7
                    width: parent.width - 22
                    spacing: 1
                    Text {
                        id: quoteWho
                        visible: text !== ""
                        width: parent.width
                        elide: Text.ElideRight
                        textFormat: Text.PlainText
                        text: box.part ? box.part.quoteAuthor : ""
                        color: root._ink
                        font.family: Theme.uiFont
                        font.pixelSize: Theme.textXs
                        font.weight: Font.Bold
                    }
                    Text {
                        id: quoteText
                        width: parent.width
                        textFormat: Text.PlainText
                        text: box.part ? box.part.quote : ""
                        wrapMode: Text.Wrap
                        maximumLineCount: quoteWho.visible ? 1 : 8
                        elide: Text.ElideRight
                        color: root._ink
                        opacity: 0.86
                        font.family: Theme.uiFont
                        font.pixelSize: Theme.textXs
                        font.weight: Font.Medium
                    }
                }
            }

            // TextEdit, а не Text: людям нужно выделять и копировать сказанное —
            // адрес комнаты, номер, чужое имя. Только чтение, но с курсором и
            // выделением; ссылки открываются в браузере.
            TextEdit {
                id: msg
                visible: box.hasText
                x: 14
                y: box.hasQuote ? quote.y + quote.height + 7 : 9
                width: box.width - 28
                text: box.html
                textFormat: TextEdit.RichText
                readOnly: true
                selectByMouse: true
                wrapMode: TextEdit.Wrap
                color: root._ink
                // Выделение — обмен цветами пузыря: на лаймовом своём фоне
                // подсветка лаймом была бы невидимой, поэтому там наоборот.
                selectionColor: root.self ? Theme.accentFg : Theme.accent
                selectedTextColor: root.self ? Theme.accent : Theme.accentFg
                font.family: Theme.uiFont
                font.pixelSize: Theme.textMd
                font.weight: Font.Medium

                onLinkActivated: function (link) { Qt.openUrlExternally(link) }
                onSelectedTextChanged: root.selection = selectedText.replace(/[\u2028\u2029]/g, "\n")

                // Курсор-рука над ссылкой. Кнопок не принимаем: нажатия должны
                // доставаться самому TextEdit, иначе пропадёт выделение.
                HoverHandler {
                    cursorShape: msg.hoveredLink !== "" ? Qt.PointingHandCursor
                                                        : Qt.IBeamCursor
                }
            }
        }
    }
}
