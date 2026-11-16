import QtQuick
import QtMultimedia
import MeetUp

// Раздел «Видео»: камера и то, в каком виде она уходит собеседникам.
Column {
    id: page
    width: parent ? parent.width : 0
    spacing: 18

    // См. SettingsShare: проба стоит создания пробного кодировщика на каждый
    // аппаратный пункт, поэтому спрашиваем при открытии раздела и один раз.
    // А раз список кодеков спрятан за режимом разработчика — то и только тому,
    // кто его увидит: остальным этот счёт выставлять не за что.
    function probeIfShown() { if (AV.devMode) Media.probeCodecs() }
    Component.onCompleted: probeIfShown()
    Connections {
        target: AV
        function onDevModeChanged() { page.probeIfShown() }
    }

    readonly property var codecModel: {
        var m = [{ id: "auto", label: "Авто — подобрать самому" }]
        var opts = Media.codecOptions
        for (var i = 0; i < opts.length; ++i)
            m.push({ id: opts[i].id, label: opts[i].label })
        return m
    }

    Field {
        width: parent.width
        label: "Камера"
        SettingsCombo {
            width: parent.width
            model: AV.camDevices
            selectedId: AV.camId
            onPicked: function (id) { AV.camId = id }
        }
    }

    // Предпросмотр. Пока этот раздел открыт, камера снимает даже при выключенном
    // тумблере — иначе выбирать устройство пришлось бы вслепую, показывая пробы
    // собеседникам. Кадр остаётся на этом компьютере: движок ничего не кодирует
    // и не отправляет, пока камера не включена по-настоящему.
    Field {
        width: parent.width
        label: "Предпросмотр"
        hint: "Камера снимает, пока открыт этот раздел. Собеседники видят вас, только когда камера включена в конференции."
        Rectangle {
            id: box
            // Не во всю ширину: 16:9 от 520 px — это треть раздела, и «качество
            // отправки» уезжало бы под сгиб. Для проверки кадра хватает и такого.
            width: Math.min(parent.width, 360)
            height: width * 9 / 16
            radius: Theme.radiusMd
            border.width: 1
            border.color: Theme.border
            clip: true
            gradient: Gradient {
                GradientStop { position: 0.0; color: Theme.tileFrom }
                GradientStop { position: 1.0; color: Theme.tileTo }
            }

            property int _tok: 0

            VideoOutput {
                id: out
                anchors.fill: parent
                anchors.margins: 1
                visible: Media.previewActive
                fillMode: VideoOutput.PreserveAspectCrop
                // Зеркало — как в своей плитке и как у веба: человек привык
                // видеть себя в зеркале, неотзеркаленное лицо читается как
                // чужое. Тумблер ниже переключает и предпросмотр: иначе выбор
                // пришлось бы делать вслепую, а проверяют его как раз здесь.
                transform: Scale {
                    origin.x: out.width / 2
                    xScale: AV.mirrorSelf ? -1 : 1
                }
            }

            // Пока первый кадр не пришёл (камера просыпается ~полсекунды).
            Column {
                anchors.centerIn: parent
                spacing: 8
                visible: !Media.previewActive
                AppIcon {
                    anchors.horizontalCenter: parent.horizontalCenter
                    name: "video"
                    size: 26
                    color: Theme.textFaint
                }
                Text {
                    anchors.horizontalCenter: parent.horizontalCenter
                    text: "Камера включается…"
                    color: Theme.textFaint
                    font.family: Theme.uiFont
                    font.pixelSize: Theme.textXs
                }
            }

            Component.onCompleted: box._tok = Media.attachPreviewExtra(out.videoSink)
            Component.onDestruction: Media.detachPreviewExtra(box._tok)
        }
    }

    Field {
        width: parent.width
        label: "Качество отправки"
        hint: "Выше качество — больше нагрузка на сеть. Применяется сразу."
        SettingsCombo {
            width: parent.width
            model: [ { id: "low",  label: "360p · эко" },
                     { id: "med",  label: "720p" },
                     { id: "high", label: "1080p" } ]
            selectedId: AV.camQuality
            onPicked: function (id) { AV.camQuality = id }
        }
    }

    Rectangle { width: parent.width; height: 1; color: Theme.border }

    // Кодек камеры. Список тот же, что у демонстрации, включая аппаратные
    // варианты, — но с оговоркой, которую человеку надо сказать прямо: у
    // кодировщика видеокарты конвейер глубиной два кадра, и на 24 к/с это
    // лишние ~83 мс прямо в расхождение картинки с голосом. Экрану такая плата
    // безразлична, лицу — нет, поэтому «Авто» держится процессора. Запрещать
    // выбор мы всё же не станем: на 60 к/с те же два кадра стоят втрое меньше,
    // а машины бывают очень разные.
    Field {
        width: parent.width
        dev: true
        label: "Кодек камеры"
        hint: AV.camCodec === "auto"
            ? "Сначала VP9: он кодируется вчетверо быстрее остальных программных, а значит меньше задержка. Если участник его не поймёт, перейдём на H.264, в крайнем случае на VP8."
            : "Выбранный кодек пробуется первым; не откроется или не поймут — включится обычный подбор. Аппаратные кодировщики держат внутри два кадра: на камере эта задержка заметна по губам, поэтому «Авто» их не берёт."
        SettingsCombo {
            width: parent.width
            model: page.codecModel
            selectedId: AV.camCodec
            onPicked: function (id) { AV.camCodec = id }
        }
    }

    SettingSwitch {
        label: "Зеркалить моё видео"
        description: "Только у вас — и в предпросмотре выше, и в своей плитке. "
                   + "Собеседники видят кадр как есть, что бы здесь ни стояло."
        checked: AV.mirrorSelf
        onToggled: function (v) { AV.mirrorSelf = v }
    }

    Rectangle { width: parent.width; height: 1; color: Theme.border }

    // Приём. Выключенная полоса не прячется, а именно не скачивается: сервер
    // перестаёт её слать (подписка). Отдельного человека можно отключить в его
    // карточке — правой кнопкой по плитке.
    SettingSwitch {
        label: "Получать камеры участников"
        description: "Выключите на слабом интернете: чужие камеры перестанут "
                   + "скачиваться, вместо них останутся аватарки. Разговор и чат идут как шли."
        checked: AV.recvCameras
        onToggled: function (v) { AV.recvCameras = v }
    }
    SettingSwitch {
        label: "Получать демонстрации экрана"
        description: "Демонстрация — самый тяжёлый поток в комнате. Выключенная "
                   + "не скачивается вместе со своим звуком."
        checked: AV.recvScreens
        onToggled: function (v) { AV.recvScreens = v }
    }
    Text {
        width: parent.width
        visible: Conf.phase === "live" && !Conf.serverRecv
                 && (!AV.recvCameras || !AV.recvScreens)
        wrapMode: Text.WordWrap
        text: "Сервер этой комнаты подписку не понимает: видео скрыто, но продолжает скачиваться."
        color: Theme.danger
        font.family: Theme.uiFont
        font.pixelSize: Theme.text2xs
    }
}
