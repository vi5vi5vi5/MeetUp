import QtQuick
import MeetUp

// Раздел «Интерфейс»: то, что меняет вид окна, а не поток данных.
Column {
    id: page
    width: parent ? parent.width : 0
    spacing: 18

    Field {
        width: parent.width
        label: "Тема"
        hint: Theme.mode === "system"
            ? "Следует за настройкой Windows и меняется вместе с ней. Кнопка солнце/луна в шапке переключит на явную тему."
            : "Кнопка солнце/луна в шапке остаётся — это просто её постоянный дом. Выбор помнится между запусками."
        SegmentedControl {
            width: parent.width
            current: Theme.mode
            model: [ { id: "dark",   label: "Тёмная" },
                     { id: "light",  label: "Светлая" },
                     { id: "system", label: "Как в системе" } ]
            onPicked: function (id) { Theme.mode = id }
        }
    }

    // Сетка, а не окно: в режиме сцены плёнка сверху показывает всех подряд,
    // и страниц у неё нет.
    Field {
        width: parent.width
        label: "Плиток на странице"
        hint: "Больше плиток — мельче каждая. На большом мониторе двенадцать читаются, на ноутбуке лучше шесть. Остальные — на следующих страницах."
        SegmentedControl {
            width: parent.width
            current: String(AV.perPage)
            model: [ { id: "6", label: "6" }, { id: "9", label: "9" }, { id: "12", label: "12" } ]
            onPicked: function (id) { AV.perPage = parseInt(id) }
        }
    }

    Rectangle { width: parent.width; height: 1; color: Theme.border }

    SettingSwitch {
        width: parent.width
        label: "Звуки интерфейса"
        description: "Микрофон и камера, сообщение в чате, вход и выход участников. "
                   + "Звучат в те же наушники, что и разговор."
        checked: AV.uiSounds
        onToggled: function (v) { AV.uiSounds = v }
    }

    // Оба фильтра — только про плитки (сетку и плёнку): список участников в
    // панели остаётся полным, там люди, а не картинки.
    Column {
        width: parent.width
        spacing: 14

        SettingSwitch {
            label: "Показывать себя в сетке"
            description: "Выключите — своя плитка исчезнет из сетки и освободит место. "
                       + "Как вы выглядите, всегда видно в предпросмотре камеры."
            checked: AV.showSelf
            onToggled: function (v) { AV.showSelf = v }
        }
        SettingSwitch {
            label: "Скрывать участников без видео"
            description: "В большой комнате на экране остаются только те, кто включил камеру. "
                       + "Выключенная камера — не молчание: голос слышен как обычно."
            checked: AV.hideNoVideo
            onToggled: function (v) { AV.hideNoVideo = v }
        }
    }

    Rectangle { width: parent.width; height: 1; color: Theme.border }

    // «Картинка в картинке» руками выносится кнопкой на плитке или на
    // демонстрации; здесь — только то, что окно умеет делать само.
    SettingSwitch {
        width: parent.width
        label: "Выносить демонстрацию при сворачивании"
        description: "Свернули MeetUp, пока кто-то показывает экран, — показ останется "
                   + "поверх всех окон в маленьком окне. Развернули — вернулся на место."
        checked: AV.autoPip
        onToggled: function (v) { AV.autoPip = v }
    }

    // Одна на все вынесенные окна: крутят её колесом, не выбирая окна.
    Field {
        width: parent.width
        label: "Видимость окон поверх всех · " + AV.pipOpacity + " %"
        hint: (AV.keyFade !== "" ? "То же самое — " + Hotkeys.label(AV.keyFade) + " + колесо мыши. " : "")
            + "Свои клавиши — в «Управлении». "
            + "Окно, которого почти не видно (5 % и меньше), само пропускает клики насквозь."
        PercentSlider {
            id: vis
            width: parent.width
            to: 100
            value: AV.pipOpacity
            onMoved: AV.pipOpacity = Math.round(value)
            // Slider при перетаскивании рвёт привязку value — доносим руками.
            Connections {
                target: AV
                function onPipOpacityChanged() { if (!vis.pressed) vis.value = AV.pipOpacity }
            }
        }
    }

    // Одним выключателем на все окна сразу: и главное, и вынесенные, и выбор файла
    // (см. CaptureShield.h).
    SettingSwitch {
        width: parent.width
        label: "Скрывать MeetUp от захвата экрана"
        description: Shield.failed
            ? "Windows отказалась прятать окна: на захвате их сейчас видно."
            : "Окна MeetUp видите только вы. Когда экран снимает браузер, Discord, OBS или "
              + "сам MeetUp, на их месте "
              + (Shield.blackout
                 ? "чёрный прямоугольник: убирать их бесследно умеет Windows 10 (2004) и новее."
                 : "видно то, что под ними. На скриншотах — тоже.")
        checked: AV.hideFromCapture
        onToggled: function (v) { AV.hideFromCapture = v }
    }

    Rectangle { width: parent.width; height: 1; color: Theme.border }

    SettingSwitch {
        width: parent.width
        label: "Отправлять сообщение по Enter"
        description: AV.enterSends
            ? "Новая строка — Shift+Enter. Внутри блока кода (```) Enter и так переносит строку."
            : "Enter переносит строку, отправляет — Ctrl+Enter."
        checked: AV.enterSends
        onToggled: function (v) { AV.enterSends = v }
    }
    SettingSwitch {
        dev: true
        width: parent.width
        label: "Сворачивать длинный код в чате"
        description: AV.foldCode
            ? "Из блока длиннее шестнадцати строк видны первые двенадцать, остальное — по кнопке."
            : "Код в чате показан целиком: удобно переписывать его, глядя в прозрачный чат."
        checked: AV.foldCode
        onToggled: function (v) { AV.foldCode = v }
    }

    Rectangle { width: parent.width; height: 1; color: Theme.border }

    // Предпросмотр делает сервер (см. LinkPreviews.h); здесь — только
    // согласие человека. Сервер, который этого не умеет, тумблер не включит.
    Column {
        width: parent.width
        spacing: 14

        SettingSwitch {
            label: "Предпросмотр ссылок в чате"
            description: Server.linkPreviews
                ? "Под сообщением со ссылкой — заголовок, описание и картинка страницы. "
                  + "Страницу открывает сервер MeetUp, а не ваш компьютер: сайт не узнает ваш адрес."
                : "Этот сервер предпросмотр не делает — ссылки в чате остаются ссылками."
            checked: AV.linkPreviews && Server.linkPreviews
            enabled: Server.linkPreviews
            onToggled: function (v) { AV.linkPreviews = v }
        }
        SettingSwitch {
            label: "…и в зашифрованных комнатах"
            description: "Чтобы показать карточку, сервер должен узнать адрес ссылки, а в комнате "
                       + "со сквозным шифрованием переписку он иначе не видит. Поэтому там по "
                       + "умолчанию выключено. Ключи из ссылок (всё после «#») не уходят никогда."
            checked: AV.linkPreviewsE2E
            enabled: Server.linkPreviews && AV.linkPreviews
            onToggled: function (v) { AV.linkPreviewsE2E = v }
        }
    }
}
