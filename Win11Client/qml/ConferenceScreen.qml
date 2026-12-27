import QtQuick
import QtQuick.Window
import QtQuick.Layouts
import QtQuick.Controls.Basic
import QtQuick.Dialogs
import QtQuick.Effects
import MeetUp

// Conference view: stage (top bar · adaptive tile grid · floating dock) plus a
// right-hand chat/participants panel. All state is local mock — no networking.
Item {
    id: root

    signal leaveRequested()

    property string roomCode: ""
    property string myName: ""

    // Вход по ссылке устроен как в вебе: экран конференции открывается сразу,
    // а представиться человек успевает уже здесь. Пока имени нет, к серверу не
    // ходим вовсе — висит карточка «Присоединиться» (гейт conference.html).
    property bool started: false
    property string joinName: myName
    readonly property bool gateOpen: !started || Conf.phase === "gate"

    function joinSubmit() {
        if (!root.started) {
            const n = gateName.text.trim()
            if (n === "") { gateName.forceActiveFocus(); return }
            root.joinName = n
            root.started = true
            Conf.open(root.roomCode, n)
            return
        }
        Conf.submitPassword(gatePass.text)   // фаза gate: комната с паролем
    }

    // Микрофон и камера по умолчанию ВЫКЛЮЧЕНЫ: входим в комнату тихо и без
    // картинки, включаем осознанно (совпадает с дефолтами C++ движков).
    property bool micOn: false
    property bool camOn: false
    property int activeTab: 0   // 0 = chat, 1 = participants

    // Микрофон, который мы сняли вместе со звуком. Вернём его, когда звук
    // вернут, — но только если человек не распорядился микрофоном сам.
    property bool _micBeforeDeafen: false

    // Локальные тумблеры в одном месте — их дёргают и док, и горячие клавиши.
    // silent — микрофон дёргает не человек, а toggleSound(): у того жеста свой
    // звук, и тумблерный поверх него звучал бы дребезгом.
    function toggleMic(silent) {
        setMic(!micOn, silent)
    }
    // Рации нужно именно «поставить в положение», а не «переключить»: сигнал об
    // удержании приходит и о нажатии, и об отпускании, а состояние микрофона
    // между ними могли сменить доком — переключение тогда сработало бы в
    // противоход клавише.
    function setMic(on, silent) {
        if (micOn === on) return
        micOn = on
        if (!silent) Sfx.play(micOn ? "toggle-on" : "toggle-off")
        // Человек тронул микрофон сам — восстанавливать за него больше нечего.
        // toggleSound() ставит флаг ПОСЛЕ вызова этой функции, поэтому её
        // собственное выключение микрофона флаг не затирает.
        _micBeforeDeafen = false
        Conf.setLocalState(micOn, camOn)
    }
    // У камеры звук тот же, что у микрофона: подтверждать нужно «включилось» и
    // «выключилось», а какую кнопку нажали — человек и так знает.
    function toggleCam() {
        camOn = !camOn
        Sfx.play(camOn ? "toggle-on" : "toggle-off")
        Conf.setLocalState(micOn, camOn)
    }
    // «Не слышу вас» почти всегда значит и «не говорю»: выключая звук
    // конференции, снимаем и микрофон, а возвращая — включаем обратно, но
    // только если он был включён до этого. Само по себе выключение звука
    // микрофон не включает никогда.
    function toggleSound() {
        var deafen = !Audio.outputMuted
        Sfx.play(deafen ? "deafen-on" : "deafen-off")
        if (deafen) {
            var had = micOn
            if (micOn) toggleMic(true)
            _micBeforeDeafen = had
        } else {
            if (_micBeforeDeafen && !micOn) toggleMic(true)
            _micBeforeDeafen = false
        }
        Audio.outputMuted = deafen
    }
    // Сколько демонстраций разрешено, знает сервер: просто просим слот, а
    // отказ (screen_busy) придёт ответом и превратится в уведомление. Проверять
    // лимит здесь самим нельзя — он у каждого сервера свой.
    function toggleShare()  {
        if (sharing) Conf.setScreenShare(false)
        else picker.open = true
    }

    // Демонстрации экрана: единственный источник правды — слоты на сервере
    // (§4.3). Кнопка в доке отражает их, а не локальное «я нажал».
    //
    // Демонстраций может идти несколько (сколько — решает сервер), но на сцене
    // всегда одна: та, что на текущей странице. Листается стрелками — ровно
    // так же, как страницы плиток, чтобы жест был один и тот же.
    readonly property var screenIds: Conf.screenIds
    readonly property int screenCount: screenIds.length
    readonly property bool screenActive: screenCount > 0
    readonly property bool sharing: Conf.screenSelf

    property int stagePage: 0
    // Ведущий ушёл — номер страницы не должен висеть за краем списка.
    readonly property int stageIdx: screenCount > 0
        ? Math.min(stagePage, screenCount - 1) : 0
    readonly property var stageSid: screenCount > 0 ? screenIds[stageIdx] : 0
    readonly property bool stageSelf: stageSid === Conf.myId

    readonly property string sharerName: {
        if (root.stageSelf) return "вы"
        var p = Conf.participants.filter(function (x) { return x.id === root.stageSid })
        return p.length > 0 ? p[0].name : ""
    }

    // Полноэкранный показ демонстрации: сцена занимает всё, шапка, плёнка,
    // док и панель убираются. Само окно разворачивает Main (там же F11 и Esc),
    // экран лишь просит; выход из полного экрана гасит и режим показа — так
    // Esc остаётся одной кнопкой на оба состояния, без спорящих сочетаний.
    readonly property bool fullScreen:
        Window.window ? Window.window.visibility === Window.FullScreen : false
    signal fullScreenRequested()

    property bool theater: false
    onFullScreenChanged: if (!fullScreen) theater = false

    function toggleTheater() {
        theater = !theater
        sharePop.open = false            // шапка с кнопкой уходит — уходит и поповер
        if (theater !== fullScreen) fullScreenRequested()
    }

    // «Во весь экран» с клавиатуры. Пока идёт демонстрация, разворачивать надо
    // именно её — ради этого клавишу и вешают. Демонстрации нет — разворачивать
    // нечего, кроме самого окна, и это ровно то, что делает F11.
    function toggleFullView() {
        if (screenActive) toggleTheater()
        else fullScreenRequested()
    }

    // Боковая панель: на широком окне она часть раскладки, на узком —
    // выезжает оверлеем по кнопке (иначе чат недоступен совсем).
    // Порог тот же, что у остальных экранов (AuthScaffold/HomeScreen): при 760
    // он совпадал с minimumWidth окна, и оверлейный режим панели включался
    // ровно на одном значении ширины — то есть не включался никогда.
    // …и её нет вовсе, пока мы не в эфире: карточка входа (или отказа) должна
    // накрывать окно целиком, как оверлей веба, а не делить его с пустым чатом.
    readonly property bool inRoom: started && Conf.phase === "live"
    readonly property bool sideDocked: inRoom && width > 900 && !fullScreen && !theater
    property bool panelOpen: false

    // Чат развёрнут широко: лента занимает почти всё окно, сцена сжимается в
    // колонку справа (MiniStage). На узком окне сжимать некуда — чат ложится
    // поверх сцены целиком. На вкладке «Участники» широкой нечего показывать —
    // панель сама возвращается к обычной ширине.
    property bool chatWide: false
    readonly property bool chatWideNow: chatWide && activeTab === 0 && !chatPopped
    readonly property bool stageMini: chatWideNow && sideDocked
    // Ширина обычной сцены: карточка чата и поля вокруг неё.
    readonly property int sideSpan: 392 + 12

    // Разговор, общий для чата в панели и чата в окне: живёт дольше любого из
    // них, поэтому недописанное переезжает вместе с чатом.
    QtObject {
        id: chatSession
        property string draft: ""
        property string replyAuthor: ""
        property string replyText: ""
        property int unread: 0
        property string lastLang: "cpp"
    }

    // ---- Чат в окне поверх всех ----
    property bool chatPopped: false
    function chatPopOut() {
        root.ensureVisible()
        root.chatPopped = true
    }
    function chatPopIn() {
        root.chatPopped = false
        root.activeTab = 0
    }

    // ---- Звонок без главного окна ----
    // Его закрыли, пока есть вынесенные окна: звонок живёт в них (решает и
    // прячет Main.qml — окно его). Здесь — то, что для этого нужно от экрана.
    property bool detached: false
    signal quitRequested()               // выйти из звонка и закрыть MeetUp
    function enterDetached() {
        // Окна теперь — единственная дорога назад. Уходить невидимыми или
        // пропускающими клики им нельзя: до кнопок было бы не дотянуться.
        root.ensureVisible()
        if (PipHelper.anyThrough) PipHelper.toggleThroughAll()
        osd.flash("chat", "Звонок продолжается",
                  "Окно MeetUp закрыто, но вы в звонке" + (root.micOn ? " и вас слышно" : "")
                  + ". Вернуть его или выйти — кнопками " + (root.chatPopped ? "в чате" : "на вынесенном окне")
                  + ". Запустите MeetUp ещё раз — тоже вернётся.", -1, 7000)
    }
    // Вернули чат или видео «в MeetUp» — а его не видно: показать.
    function revealMain() {
        const w = root.Window.window
        if (w && (!w.visible || w.visibility === Window.Minimized)) PipHelper.bringToFront(w)
    }
    // Тот же аккаунт вошёл сюда из другого окна MeetUp: разговор уже там. Не
    // оставлять же рядом второй, мёртвый чат — его не отличить от живого.
    Connections {
        target: Conf
        function onPhaseChanged() {
            if (Conf.phase !== "error" || !Conf.replaced) return
            if (root.detached) { root.quitRequested(); return }
            root.chatPopIn()
            while (pipModel.count > 0) root.pipClose(pipModel.get(0).pkind, pipModel.get(0).ppid)
        }
    }
    // Окно, вынесенное рукой, обязано появиться на глазах: с прошлого раза
    // могла остаться почти нулевая видимость, и кнопка «не сработала» бы.
    function ensureVisible() { if (AV.pipOpacity < 15) AV.pipOpacity = 100 }

    // Диалог выбора файлов открывается над тем окном, где его попросили:
    // главное может быть свёрнуто.
    function pickFor(dialog, win) {
        dialog.parentWindow = win ? win : root.Window.window
        dialog.open()
    }

    // Человек печатает в чате — в панели или в окне.
    readonly property bool chatTyping: (chatDock.item !== null && chatDock.item.typing)
                                       || (chatPip.object !== null && chatPip.object.typing)

    // Закрепление участника: он крупно на сцене, остальные — плёнкой сверху.
    property var pinnedId: null
    function togglePin(id) { pinnedId = (pinnedId === id ? null : id) }

    // Личная громкость участника по правой кнопке. Точку щелчка плитки дают в
    // координатах сцены — переводим в свои, карточка живёт здесь.
    function openPeerVolume(id, who, scenePos) {
        peerVolume.popup(id, who, root.mapFromItem(null, scenePos))
    }

    // ---- Картинка в картинке ----
    // Вынесенные в отдельные окна камеры и демонстрации. Два представления
    // одного и того же: ListModel — для Instantiator (добавление окна не
    // пересоздаёт уже открытые), pipKeys — для привязок плиток и сцен
    // («вынесен ли вот этот»): массив переприсваивается целиком, и привязки
    // пересчитываются сами.
    ListModel { id: pipModel }
    property var pipKeys: []

    function pipKey(kind, pid) { return kind + ":" + pid }
    function isPopped(kind, pid) { return root.pipKeys.indexOf(root.pipKey(kind, pid)) >= 0 }

    function personById(id) {
        var a = Conf.participants
        for (var i = 0; i < a.length; ++i)
            if (a[i].id === id) return a[i]
        return null
    }

    // auto — окно открыл не человек, а сворачивание главного окна (AV.autoPip):
    // такое закрывается само, когда MeetUp развернули обратно.
    function pipOpen(kind, pid, auto) {
        if (!pid || root.isPopped(kind, pid)) return
        root.ensureVisible()
        // Полноэкранный показ демонстрации, которую выносят, остался бы
        // во весь экран с заглушкой вместо картинки.
        if (kind === "screen" && root.theater) root.toggleTheater()
        // Сначала окно, потом пометка: окно берёт кадры приоритетной
        // привязкой, и плитка в этот момент уже никому не мешает.
        pipModel.append({ pkey: root.pipKey(kind, pid), pkind: kind, ppid: pid,
                          pauto: !!auto, pcascade: pipModel.count })
        root.pipKeys = root.pipKeys.concat([root.pipKey(kind, pid)])
    }
    function pipClose(kind, pid) {
        var key = root.pipKey(kind, pid)
        root.pipKeys = root.pipKeys.filter(function (k) { return k !== key })
        for (var i = 0; i < pipModel.count; ++i) {
            if (pipModel.get(i).pkey === key) { pipModel.remove(i); return }
        }
    }
    // Окно, которое человек подвинул или развернул, — уже его: развернув
    // MeetUp, он его не потеряет, даже если открылось оно само.
    function pipAdopt(key) {
        for (var i = 0; i < pipModel.count; ++i)
            if (pipModel.get(i).pkey === key) pipModel.setProperty(i, "pauto", false)
    }
    function pipCloseAuto() {
        for (var i = pipModel.count - 1; i >= 0; --i) {
            var e = pipModel.get(i)
            if (e.pauto) root.pipClose(e.pkind, e.ppid)
        }
    }
    // Чужая демонстрация на сцене — та, что вынесется сама при сворачивании.
    function autoPipScreen() {
        if (!AV.autoPip || !root.inRoom || !root.screenActive || root.stageSelf) return
        root.pipOpen("screen", root.stageSid, true)
    }

    readonly property bool _minimized: Window.window
        ? Window.window.visibility === Window.Minimized || root.detached : false
    on_MinimizedChanged: {
        if (_minimized) root.autoPipScreen()
        else root.pipCloseAuto()
    }

    // Режим сцены: демонстрация экрана либо закреплённый участник. Демонстрация
    // старше — пока она идёт, крупно показываем именно её (как у веба).
    readonly property bool stageMode: screenActive || pinnedId !== null

    // Кого показываем плитками — сетке и плёнке. Два фильтра из настроек
    // «Интерфейса», как у веба: своя плитка (showSelf) и участники без камеры
    // (hideNoVideo). Список участников в панели они не трогают — там люди, а
    // не картинки.
    //
    // «Без видео» — по тумблеру камеры, а не по факту кадров, и это не
    // упрощение: движок декодирует только тех, у кого есть плитка
    // (VideoRecvWorker::setWanted), так что спрятанный «за отсутствие кадров»
    // участник плитки не получил бы — и кадров у него не появилось бы никогда.
    readonly property var tileItems: Conf.participants.filter(function (p) {
        if (p.isSelf) return AV.showSelf
        return !AV.hideNoVideo || p.cam
    })

    // Страницы плиток: сколько на страницу — из настроек (6 / 9 / 12).
    property int page: 0
    readonly property int perPage: AV.perPage
    readonly property int pageCount: Math.max(1, Math.ceil(tileItems.length / perPage))
    readonly property int curPage: Math.min(page, pageCount - 1)

    // Страниц стало меньше (участники ушли) — номер не должен висеть за краем:
    // curPage и так показывает последнюю, но следующий пришедший вернул бы
    // человека на страницу, с которой он не уходил.
    onPageCountChanged: if (page > pageCount - 1) page = Math.max(0, pageCount - 1)

    // Что рисуем в сетке (в режиме сцены — ничего, там свои плитки).
    readonly property var pageItems: stageMode || stageMini ? []
        : tileItems.slice(curPage * perPage, curPage * perPage + perPage)
    // Ровно три плитки — «дизайнерская» раскладка, как у веба на широком
    // экране: первая крупно слева на всю высоту, две другие столбиком справа.
    // В сетке 2×2 четвёртая клетка пустовала бы, и дыра читается как «кто-то
    // отвалился». Один и два — и так по-вебовски (одна на всё, две рядом).
    readonly property bool featured3: !stageMode && pageItems.length === 3
    // Закреплённый (0 или 1 элемент). Закрепление СТАРШЕ демонстрации: нажал
    // на лицо — видишь лицо (так же и в вебе), нажал ещё раз — вернулся экран.
    // Из полного списка, не из отфильтрованного: закреплённый выключил камеру
    // — сцена не должна опустеть из-за фильтра «без видео».
    readonly property var pinnedItems: pinnedId === null || stageMini ? []
        : Conf.participants.filter(function (p) { return p.id === root.pinnedId })
    // Плёнка: при закреплении — все, кроме закреплённого, иначе все.
    readonly property var filmItems: !stageMode || stageMini ? []
        : (pinnedId !== null
            ? tileItems.filter(function (p) { return p.id !== root.pinnedId })
            : tileItems)

    // Честный бейдж эфира: считаем от момента СВОЕГО входа (начало эфира
    // разовой комнаты серверу неизвестно — вебу, впрочем, тоже).
    property bool linkCopied: false
    property bool keyCopied: false
    property double joinedAtMs: 0
    property double nowMs: Date.now()

    // «05:14», после часа — «1:05:14» (как на главной)
    function fmtDuration(ms) {
        var s = Math.max(0, Math.floor(ms / 1000))
        function two(n) { return (n < 10 ? "0" : "") + n }
        var h = Math.floor(s / 3600), m = Math.floor(s / 60) % 60
        return (h ? h + ":" + two(m) : two(m)) + ":" + two(s % 60)
    }

    Timer {
        interval: 1000; repeat: true
        running: Conf.phase === "live"
        onTriggered: root.nowMs = Date.now()
    }
    Connections {
        target: Conf
        function onPhaseChanged() {
            if (Conf.phase === "live" && root.joinedAtMs === 0) root.joinedAtMs = Date.now()
        }
        // Закреплённый участник ушёл — снимаем закрепление, иначе сцена пуста.
        function onParticipantsChanged() {
            if (root.pinnedId !== null && root.personById(root.pinnedId) === null)
                root.pinnedId = null
        }
        // Началась демонстрация — показываем её, а не чьё-то закреплённое лицо
        // (закрепить обратно всегда можно кликом по плёнке). Конец
        // демонстрации закрывает и полноэкранный показ.
        function onScreenChanged() {
            if (root.screenCount > 0) {
                root.pinnedId = null
                // Новую демонстрацию показываем сразу: человек включил показ
                // или кто-то начал показывать — смотреть он хочет на это, а не
                // на страницу, где остался стоять.
                root.stagePage = root.screenCount - 1
                // Окно свёрнуто — показ начался мимо глаз: выносим сразу.
                if (root._minimized) root.autoPipScreen()
            } else if (root.theater) {
                root.toggleTheater()
            }
            // Демонстрация — самое крупное изменение сцены, и слышать его стоит
            // независимо от того, своя она или чужая.
            if (root._sfxArmed)
                Sfx.play(root.screenCount > 0 ? "share-on" : "share-off")
        }
        function onScreenBusy() {
            root.notify("Свободных мест для демонстрации сейчас нет.")
        }
    }
    Timer { id: linkCopyReset; interval: 1400; onTriggered: root.linkCopied = false }
    Timer { id: keyCopyReset; interval: 1400; onTriggered: root.keyCopied = false }

    // Ссылка-приглашение — как у веба: кнопка в шапке открывает поповер и
    // СРАЗУ кладёт обычную ссылку в буфер; в поповере её можно скопировать
    // ещё раз и, если включено шифрование, забрать ссылку с ключом (#k=…).
    function copyInvite() {
        Sys.copyText(Sys.roomLink(root.roomCode))
        root.linkCopied = true
        linkCopyReset.restart()
    }
    function copyKeyInvite() {
        var url = Crypto.inviteWithKey()
        if (url === "") return
        Sys.copyText(url)
        root.keyCopied = true
        keyCopyReset.restart()
    }
    function openShare() {
        sharePop.open = true
        copyInvite()
    }
    // «Ввести ключ» с заслонки «зашифровано»: сразу в раздел «Шифрование», а не
    // на первую страницу настроек — искать его за рельсом человеку незачем.
    function openCrypto() {
        settings.current = "SettingsCrypto.qml"
        settings.open = true
    }
    function openSettings() { settings.open = true }

    // ---------------------------------------------------------------- Звуки
    // Каталог и правила «когда молчать» живут в C++ (src/media/UiSounds.cpp);
    // здесь только то, что знает про обстановку экрана.
    //
    // Взвод с задержкой. join_ok приносит разом список участников, чужую
    // демонстрацию и историю чата — без паузы вход в живую комнату встречал бы
    // человека залпом, и то же повторялось бы на каждом реконнекте. Фаза
    // уходит из "live" при обрыве, поэтому взвод сбрасывается сам.
    property bool _sfxArmed: false
    Timer { id: sfxArm; interval: 1200; onTriggered: root._sfxArmed = true }
    onInRoomChanged: {
        _sfxArmed = false
        if (inRoom) sfxArm.restart(); else sfxArm.stop()
    }

    // Чат виден целиком — условие повторяет видимость самой панели (см. side).
    readonly property bool chatVisible:
        inRoom && !chatPopped && (sideDocked || panelOpen) && !theater && activeTab === 0

    // Приходы и уходы в большой комнате идут потоком и превращаются в шум: на
    // десятерых важно, что кто-то пришёл, а не кто именно.
    readonly property int sfxPeerLimit: 6
    function peerSfx(name) {
        if (!_sfxArmed || Conf.participants.length > sfxPeerLimit) return
        Sfx.play(name)
    }

    Connections {
        target: Conf
        // Свой вход — единственный звук, которому взвод не нужен: он и есть
        // то самое событие. Реконнект его не повторяет (joinedRoom один раз).
        function onJoinedRoom() { Sfx.play("room-join") }
        function onParticipantJoined() { root.peerSfx("peer-join") }
        function onParticipantLeft()   { root.peerSfx("peer-leave") }
        function onChatArrived(self) {
            if (self || !root._sfxArmed) return
            // Чат на виду и окно в фокусе — сообщение уже прочитано глазами, и
            // звук был бы дублем. В свёрнутом окне он, наоборот, единственный
            // способ узнать о сообщении.
            if (root.chatVisible && root.Window.active) return
            // В вынесенном чате сообщение видно и из другой программы, но
            // звук нужен: на него и поворачивают голову. Молчим, только когда
            // человек сам сейчас печатает в этом окне.
            if (chatPip.object && chatPip.object.typing) return
            Sfx.play("message")
        }
    }

    // ---- Горячие клавиши (глобальные, работают и вне фокуса окна) ----
    // Их слышит Hotkeys из сырого ввода клавиатуры. Отключаем, когда открыта
    // модалка настроек: там эти же клавиши назначают, и бинд перехватывал бы
    // сам себя. Ввод в чате Hotkeys глушит и сам (пока курсор в тексте, обычные
    // клавиши принадлежат тексту), но здесь это видно явно и дёшево. В другом
    // приложении заглушать нечего — там бинд и должен срабатывать, ради этого
    // всё и делалось.
    readonly property bool hotkeysActive: !settings.open && !root.chatTyping
    onHotkeysActiveChanged: Hotkeys.setActive(hotkeysActive)

    Component.onCompleted: {
        // Имя знаем (аккаунт) — подключаемся молча; не знаем — ждём гейта.
        if (root.myName.trim() !== "") {
            root.started = true
            Conf.open(root.roomCode, root.myName)
        }
        Hotkeys.setActive(hotkeysActive)
    }

    // Комната закрыта паролем, а пароль у нас есть — из ярлыка или из того,
    // что мы сюда же и вернулись после обновления. Сервер просит его уже
    // ПОСЛЕ того, как мы представились, поэтому здесь, на смене фазы, а не при
    // входе.
    //
    // Ровно один раз за запуск: takePassword() отдаёт и забывает. Иначе, во-первых,
    // неверный пароль ушёл бы в бесконечный круг (сервер снова говорит «gate»),
    // во-вторых, пароль от одной комнаты подставлялся бы молча в следующую.
    property bool _cliPassTried: false
    Connections {
        target: Conf
        function onPhaseChanged() {
            if (Conf.phase !== "gate" || root._cliPassTried) return
            const p = Cli.takePassword()
            if (p === "") return
            root._cliPassTried = true
            gatePass.text = p        // видно, что подставлено, — и можно поправить
            Conf.submitPassword(p)
        }
    }

    Component.onDestruction: {
        Hotkeys.setActive(false)     // вне конференции чужие нажатия не слушаем
        Conf.leave()
    }

    Connections {
        target: Hotkeys
        function onMicHotkey()   { root.toggleMic() }
        function onSoundHotkey() { root.toggleSound() }
        function onCamHotkey()   { root.toggleCam() }
        function onShareHotkey() { root.toggleShare() }
        function onFullScreenHotkey() { root.toggleFullView() }
        function onLeaveHotkey() { root.leaveRequested() }
        // Рация. Микрофон повторяет клавишу один в один: зажали — открыт,
        // отпустили — закрыт. Сигнал приходит из состояния клавиш, а не из
        // событий (см. GlobalHotkeys::pttHeld), поэтому залипнуть открытым
        // микрофон не может даже на потерянном отпускании.
        function onPttChanged(down) { root.setMic(down) }
        // Зажата клавиша прозрачности и крутят колесо — или нажали клавишу шага.
        function onFadeWheel(percent) {
            AV.pipOpacity = Math.max(0, Math.min(100, AV.pipOpacity + percent))
            const v = AV.pipOpacity
            osd.flash("opacity", v === 0 ? "Окна невидимы" : "Видимость окон " + v + " %",
                      v === 0 ? "Вернуть — " + (AV.keyShow !== "" ? Hotkeys.label(AV.keyShow)
                                                : Hotkeys.label(AV.keyFade) + " + колесо вверх")
                      : v <= 5 ? "Клики проходят насквозь" : "", v)
        }
        function onThroughHotkey() { root.sayThrough(PipHelper.toggleThroughAll()) }
        // Сменить тему — ради вынесенных окон: поверх светлой программы
        // прозрачный чат читается в одной, поверх тёмной — в другой.
        function onThemeHotkey() {
            Theme.toggle()
            if (PipHelper.count > 0)
                osd.flash(Theme.dark ? "moon" : "sun", Theme.dark ? "Тёмная тема" : "Светлая тема", "", -1)
        }
    }

    // ---- Прозрачность и «клики насквозь» вынесенных окон ----
    // Клавиши для них слушаются, только пока есть хоть одно такое окно (main.cpp).
    readonly property string fadeHint: {
        const fade = AV.keyFade !== "" ? Hotkeys.label(AV.keyFade) : ""
        const step = [AV.keyDim, AV.keyShow].filter(function (k) { return k !== "" })
                                            .map(function (k) { return Hotkeys.label(k) }).join(" / ")
        const vis = step !== "" ? step : fade !== "" ? fade + " + колесо" : ""
        const thr = AV.keyThrough !== "" ? Hotkeys.label(AV.keyThrough)
                  : fade !== "" ? fade + " + средняя кнопка" : ""
        return [vis !== "" ? vis + " — видимость окон" : "", thr !== "" ? thr + " — клики насквозь" : ""]
               .filter(function (s) { return s !== "" }).join(", ")
    }
    // Включить «насквозь» можно кнопкой на окне, а выключить на нём же — уже
    // нет: кнопка клика не получит. Поэтому сразу говорим, чем вернуть.
    function sayThrough(on) {
        const key = AV.keyThrough !== "" ? Hotkeys.label(AV.keyThrough)
                  : AV.keyFade !== "" ? Hotkeys.label(AV.keyFade) + " + средняя кнопка мыши"
                  : "кнопка «Вернуть сюда» в окне MeetUp"
        osd.flash("click-through", on ? "Клики проходят насквозь" : "Окна снова ловят клики",
                  on ? "Выключить — " + key : "", -1)
    }
    PipOsd { id: osd }

    // Чат в окне. Instantiator по той же причине, что и у видео ниже: окно —
    // не элемент сцены.
    Instantiator {
        id: chatPip
        active: root.chatPopped
        model: 1
        delegate: ChatPipWindow {
            id: chatWin
            session: chatSession
            roomTitle: Conf.roomTitle
            hostWindow: root.Window.window
            detached: root.detached
            micOn: root.micOn
            sharing: root.sharing
            callTime: root.fmtDuration(root.nowMs - root.joinedAtMs)
            onMicToggleRequested: root.toggleMic()
            onShareStopRequested: Conf.setScreenShare(false)
            onLeaveRequested: root.quitRequested()
            onReturnRequested: { root.revealMain(); root.chatPopIn() }
            onThroughRequested: { PipHelper.setThrough(chatWin, true); root.sayThrough(true) }
            onShowMainRequested: PipHelper.bringToFront(root.Window.window)
            onImageRequested: root.pickFor(imagePicker, chatWin)
            onFilesRequested: root.pickFor(ferryFiles, chatWin)
            onFolderRequested: root.pickFor(ferryFolder, chatWin)
            // Лист отправки живёт в главном окне: размеры, срок, пароль —
            // этому нужно место.
            onFilesDropped: function (urls) { root.draftFerry(urls) }
        }
    }
    function draftFerry(urls) {
        ferrySheet.draft = Ferry.prepare(urls)
        if (root.chatPopped) PipHelper.bringToFront(root.Window.window)
    }

    // ---------------------------------------------------------------- Side panel
    // Затемнение под выехавшей панелью — только на узком окне.
    Rectangle {
        visible: root.inRoom && !root.sideDocked && root.panelOpen && !root.theater
        anchors.fill: parent
        color: Qt.rgba(0, 0, 0, 0.45)
        z: 80
        MouseArea { anchors.fill: parent; onClicked: root.panelOpen = false }
    }

    Rectangle {
        id: side
        visible: root.inRoom && (root.sideDocked || root.panelOpen) && !root.theater
        // Едет — значит поверх сцены; встала — рядом с ней (уведомления сцены
        // должны быть видны и над широким чатом).
        z: !root.sideDocked ? 90 : _t > 0 && _t < 1 ? 1 : 0
        anchors { top: parent.top; bottom: parent.bottom; margins: 12 }
        radius: 24
        color: Theme.surface
        border.width: 1
        border.color: Theme.border

        // Карточка у правого края — либо чат, развёрнутый широко, слева от
        // сжатой сцены. Едет не x и не width, а доля пути между двумя
        // положениями: так за краем окна карточка идёт сразу, а не догоняет
        // его с опозданием.
        property real _t: root.chatWideNow ? 1 : 0
        Behavior on _t { NumberAnimation { duration: 280; easing.type: Easing.OutCubic } }
        readonly property real _narrowW: root.sideDocked ? 392 : Math.min(root.width - 40, 392)
        readonly property real _wideW: root.sideDocked ? root.width - 356 : root.width - 24
        width: Math.round(_narrowW + (_wideW - _narrowW) * _t)
        x: Math.round((root.width - 12 - _narrowW) + (12 - (root.width - 12 - _narrowW)) * _t)

        // Под карточкой — сцена или её затемнение: нажатия мимо кнопок туда
        // проваливаться не должны.
        MouseArea { anchors.fill: parent; acceptedButtons: Qt.AllButtons; onWheel: {} }

        // ---- Chat tab ----
        // Чат живёт ровно в одном месте: либо здесь, либо в окне поверх всех.
        Loader {
            id: chatDock
            anchors.fill: parent
            visible: root.activeTab === 0 && !root.chatPopped
            active: !root.chatPopped
            sourceComponent: ChatView {
                session: chatSession
                wide: root.chatWideNow
                shown: root.chatVisible
                onImageRequested: root.pickFor(imagePicker, null)
                onFilesRequested: root.pickFor(ferryFiles, null)
                onFolderRequested: root.pickFor(ferryFolder, null)
                onFilesDropped: function (urls) { ferrySheet.draft = Ferry.prepare(urls) }
                onImageOpened: function (src) { lightbox.source = src }
            }
        }
        ChatPoppedPlate {
            visible: root.activeTab === 0 && root.chatPopped
            anchors.fill: parent
            anchors.topMargin: 62
            through: chatPip.object ? chatPip.object.through : false
            fadeHint: root.fadeHint
            onReturnRequested: root.chatPopIn()
            onThroughToggled: function (on) { PipHelper.setThrough(chatPip.object, on) }
        }

        // ---- Participants tab ----
        ListView {
            visible: root.activeTab === 1
            anchors.fill: parent
            anchors.topMargin: 62
            anchors.leftMargin: 10
            anchors.rightMargin: 10
            anchors.bottomMargin: 12
            clip: true
            spacing: 2
            model: Conf.participants
            boundsBehavior: Flickable.StopAtBounds
            delegate: Item {
                id: partRow
                required property var modelData
                // Своё состояние микрофона сервер нам не эхонит (participant_state
                // уходит только другим), поэтому у себя берём живой тумблер —
                // ровно как плитки. Иначе свой значок не менялся при мьюте.
                readonly property bool micLive: modelData.isSelf ? root.micOn : modelData.mic
                // Кто говорит — акцентом на значке. В большой комнате говорящий
                // может быть на другой странице сетки, и список — единственное
                // место, где его видно целиком.
                readonly property bool speaking: Conf.speakingIds.indexOf(modelData.id) >= 0
                width: ListView.view.width
                height: 52
                Rectangle {
                    anchors.fill: parent
                    anchors.margins: 2
                    radius: Theme.radiusSm
                    color: hov.hovered ? Theme.surface2 : "transparent"
                }
                RowLayout {
                    anchors.fill: parent
                    anchors.leftMargin: 10
                    anchors.rightMargin: 12
                    spacing: 10
                    Avatar {
                        name: modelData.name
                        source: modelData.isSelf ? Auth.avatarUrl : (modelData.avatarUrl || "")
                        size: 34
                    }
                    Text {
                        Layout.fillWidth: true
                        text: modelData.name + (modelData.isSelf ? "  · вы" : "")
                              + (modelData.bot === true ? "  · бот" : "")
                        elide: Text.ElideRight
                        color: Theme.text
                        font.family: Theme.uiFont
                        font.pixelSize: Theme.textSm
                        font.weight: Font.Medium
                    }
                    AppIcon {
                        name: partRow.micLive ? "mic" : "mic-off"
                        size: 16
                        color: !partRow.micLive ? Theme.danger
                             : partRow.speaking ? (modelData.bot === true ? Theme.botInk : Theme.accentInk)
                             : Theme.textMuted
                        Behavior on color { ColorAnimation { duration: Theme.durFast } }
                    }
                }
                HoverHandler { id: hov }
            }
        }

        // ---- Шапка: две стеклянные группы поверх ленты ----
        Rectangle {
            id: tabs
            anchors { left: parent.left; top: parent.top; margins: 12 }
            width: tabsRow.implicitWidth + 8
            height: 46
            radius: 18
            color: Theme.glass
            border.width: 1
            border.color: Theme.borderStrong
            Row {
                id: tabsRow
                anchors.centerIn: parent
                Repeater {
                    model: [ { label: "Чат", idx: 0 }, { label: "Участники", idx: 1 } ]
                    delegate: Rectangle {
                        id: tab
                        required property var modelData
                        readonly property bool current: root.activeTab === modelData.idx
                        width: tabLabel.implicitWidth + (modelData.idx === 0 ? 32 : 26)
                        height: 38
                        radius: 14
                        color: current ? Theme.accent : tabMa.containsMouse ? Theme.surface3 : "transparent"
                        Behavior on color { ColorAnimation { duration: Theme.durFast } }
                        Text {
                            id: tabLabel
                            anchors.centerIn: parent
                            // Числа в подписях, как у веба: сколько людей в комнате —
                            // не открывая вкладку, и сколько сообщений пропущено, пока
                            // смотрели участников. Считаются здесь, а не в модели
                            // вкладок: пересборка модели пересоздала бы обе кнопки.
                            text: tab.modelData.idx === 1
                                ? tab.modelData.label + " " + Conf.participants.length
                                : tab.modelData.label + (chatSession.unread > 0 && !tab.current
                                                         ? " " + chatSession.unread : "")
                            color: tab.current ? Theme.accentFg : Theme.text
                            font.family: Theme.uiFont
                            font.pixelSize: Theme.textSm
                            font.weight: Font.Bold
                        }
                        MouseArea {
                            id: tabMa
                            anchors.fill: parent
                            hoverEnabled: true
                            cursorShape: Qt.PointingHandCursor
                            onClicked: root.activeTab = tab.modelData.idx
                        }
                    }
                }
            }
        }
        Rectangle {
            anchors { right: parent.right; top: parent.top; margins: 12 }
            visible: (root.activeTab === 0 && !root.chatPopped) || !root.sideDocked
            width: sideButtons.implicitWidth + 8
            height: 46
            radius: 18
            color: Theme.glass
            border.width: 1
            border.color: Theme.borderStrong
            Row {
                id: sideButtons
                anchors.centerIn: parent
                ChatTool {
                    visible: root.activeTab === 0 && !root.chatPopped
                    icon: "pip"
                    tip: "В окно поверх всех"
                    onClicked: root.chatPopOut()
                }
                ChatTool {
                    visible: root.activeTab === 0 && !root.chatPopped
                    icon: root.chatWideNow ? "minimize" : "maximize"
                    tip: root.chatWideNow ? "Свернуть чат" : "Развернуть чат"
                    onClicked: root.chatWide = !root.chatWide
                }
                ChatTool {
                    visible: root.activeTab === 0 && !root.chatPopped
                    icon: "more"
                    tip: "История чата"
                    soon: true
                }
                ChatTool {            // закрыть выехавшую панель (узкое окно)
                    visible: !root.sideDocked
                    icon: "x"
                    tip: "Закрыть"
                    onClicked: root.panelOpen = false
                }
            }
        }
    }

    // Сжатая сцена справа от широкого чата. Loader: пока её нет, не должно
    // быть и её привязок к видео.
    Loader {
        active: root.stageMini
        visible: active
        z: -1                       // карточка чата, разворачиваясь, едет над ней
        anchors { top: parent.top; bottom: parent.bottom; right: parent.right; margins: 12 }
        width: 320
        sourceComponent: MiniStage { host: root }
        opacity: side._t
    }

    // ------------------------------------------------------------------- Stage
    Item {
        id: stage
        anchors { top: parent.top; bottom: parent.bottom; left: parent.left }
        anchors.right: parent.right
        anchors.rightMargin: root.stageMini ? 344 : root.sideDocked ? root.sideSpan : 0

        // Top bar
        Item {
            id: confbar
            // Показ демонстрации — без шапки; при широком чате она своя, у
            // сжатой сцены.
            visible: !root.theater && !root.stageMini
            height: visible ? 68 : 0
            anchors { top: parent.top; left: parent.left; right: parent.right }
            anchors.leftMargin: Theme.padStage
            anchors.rightMargin: Theme.padStage

            RowLayout {
                anchors.fill: parent
                spacing: 12

                Text {
                    // Может расти лишь до своей полной ширины, а под давлением —
                    // сжимается и обрезается многоточием (как .conf-title у веба),
                    // чтобы длинное название не толкало кнопки за край панели.
                    Layout.fillWidth: true
                    Layout.minimumWidth: 0
                    Layout.maximumWidth: implicitWidth
                    elide: Text.ElideRight
                    text: Conf.roomTitle !== "" ? Conf.roomTitle
                        : (root.roomCode !== "" ? root.roomCode : MockData.roomTitle)
                    color: Theme.text
                    font.family: Theme.displayFont
                    font.pixelSize: 24
                    font.weight: Font.Bold
                    font.letterSpacing: -0.8
                }
                Badge {
                    visible: Conf.phase === "live"
                    tone: "live"; dot: true
                    text: "в эфире · " + root.fmtDuration(root.nowMs - root.joinedAtMs)
                }
                Badge {                     // задержка до сервера (туда-обратно)
                    visible: Conf.phase === "live" && Conf.ping >= 0
                    // до 80 мс — отлично, до 200 — терпимо, дальше беда (как у веба)
                    tone: Conf.ping < 80 ? "accent" : Conf.ping < 200 ? "muted" : "danger"
                    text: Conf.ping + " мс"
                }
                // Сквозное шифрование включено — фразой или ключом из ссылки.
                // Бейдж, а не иконка: как «E2E 🔒» в шапке веба, и по той же
                // причине — человек должен видеть, запечатан ли эфир, не
                // открывая настроек.
                Badge {
                    visible: Conf.phase === "live" && Crypto.active
                    tone: "accent"; dot: true
                    text: "E2E"
                }

                Item { Layout.fillWidth: true }

                IconButton { // поделиться ссылкой на комнату (см. openShare)
                    size: "sm"
                    icon: root.linkCopied ? "check" : "copy"
                    variant: root.linkCopied ? "active" : "neutral"
                    onClicked: root.openShare()
                }
                IconButton { size: "sm"; icon: Theme.dark ? "sun" : "moon"; variant: "neutral"; onClicked: Theme.toggle() }
            }
        }

        // Tile grid
        // ---- Обычный режим: сетка плиток, страницами по девять ----
        GridLayout {
            id: grid
            visible: !root.stageMode && !root.stageMini
            anchors { top: confbar.bottom; left: parent.left; right: parent.right; bottom: parent.bottom }
            anchors.leftMargin: Theme.padStage
            anchors.rightMargin: Theme.padStage
            anchors.topMargin: 4
            anchors.bottomMargin: 116   // clear the floating dock
            columnSpacing: Theme.gapGrid
            rowSpacing: Theme.gapGrid
            columns: root.featured3 ? 2
                   : Math.max(1, Math.ceil(Math.sqrt(Math.max(1, root.pageItems.length))))

            Repeater {
                model: root.pageItems
                delegate: VideoTile {
                    required property var modelData
                    required property int index
                    Layout.fillWidth: true
                    Layout.fillHeight: true
                    // Раскладка «трое» (см. featured3): первая плитка на две
                    // строки и две трети ширины — 2fr/1fr веба. Доли задаются
                    // предпочтительной шириной, растяжение доводит до точных
                    // пикселей. Тот же Repeater и те же плитки: пересоздание
                    // делегатов под другую раскладку моргало бы видео.
                    Layout.rowSpan: root.featured3 && index === 0 ? 2 : 1
                    Layout.preferredWidth: root.featured3
                        ? (grid.width - grid.columnSpacing) * (index === 0 ? 2 : 1) / 3 : -1
                    pid: modelData.id
                    name: modelData.name
                    isSelf: modelData.isSelf
                    speaking: Conf.speakingIds.indexOf(modelData.id) >= 0
                    bot: modelData.bot === true
                    mic: modelData.isSelf ? root.micOn : modelData.mic
                    cam: modelData.isSelf ? root.camOn : modelData.cam
                    avatar: modelData.isSelf ? Auth.avatarUrl : (modelData.avatarUrl || "")
                    onClicked: root.togglePin(modelData.id)
                    onVolumeRequested: function (pos) {
                        root.openPeerVolume(modelData.id, modelData.name, pos)
                    }
                    poppedOut: root.isPopped("cam", modelData.id)
                    onPopOutRequested: root.pipOpen("cam", modelData.id, false)
                    onPopInRequested: root.pipClose("cam", modelData.id)
                }
            }
        }

        // Сетка пуста не потому, что никого нет, а потому, что фильтры
        // «Интерфейса» всех спрятали. Пустая сцена без слова читается как
        // обрыв связи — говорим, что случилось на самом деле.
        Text {
            visible: !root.stageMode && !root.stageMini && root.inRoom && root.pageItems.length === 0
            anchors.centerIn: grid
            width: Math.min(grid.width - 40, 420)
            horizontalAlignment: Text.AlignHCenter
            wrapMode: Text.WordWrap
            text: Conf.participants.length <= 1
                ? "Пока вы здесь одни. Своя плитка скрыта в настройках «Интерфейса»."
                : "Все участники скрыты фильтром «без видео» в настройках «Интерфейса»."
            color: Theme.textMuted
            font.family: Theme.uiFont
            font.pixelSize: Theme.textSm
        }

        // ---- Режим сцены: плёнка сверху, крупно — экран или закреплённый ----
        // В полноэкранном показе поля обнуляются: демонстрация занимает всё.
        ColumnLayout {
            visible: root.stageMode && !root.stageMini
            anchors { top: confbar.bottom; left: parent.left; right: parent.right; bottom: parent.bottom }
            anchors.leftMargin: root.theater ? 0 : Theme.padStage
            anchors.rightMargin: root.theater ? 0 : Theme.padStage
            anchors.topMargin: root.theater ? 0 : 4
            anchors.bottomMargin: root.theater ? 0 : 116
            spacing: Theme.gapGrid

            Flickable {                       // плёнка камер — листается вбок
                Layout.fillWidth: true
                Layout.preferredHeight: 96
                visible: root.filmItems.length > 0 && !root.theater
                contentWidth: filmRow.width
                contentHeight: height
                clip: true
                flickableDirection: Flickable.HorizontalFlick
                boundsBehavior: Flickable.StopAtBounds

                Row {
                    id: filmRow
                    height: parent.height
                    spacing: 10
                    Repeater {
                        model: root.filmItems
                        delegate: VideoTile {
                            required property var modelData
                            width: 168
                            height: 96
                            pid: modelData.id
                            name: modelData.name
                            isSelf: modelData.isSelf
                            speaking: Conf.speakingIds.indexOf(modelData.id) >= 0
                            bot: modelData.bot === true
                            mic: modelData.isSelf ? root.micOn : modelData.mic
                            cam: modelData.isSelf ? root.camOn : modelData.cam
                            avatar: modelData.isSelf ? Auth.avatarUrl : (modelData.avatarUrl || "")
                            onClicked: root.togglePin(modelData.id)
                            onVolumeRequested: function (pos) {
                                root.openPeerVolume(modelData.id, modelData.name, pos)
                            }
                            poppedOut: root.isPopped("cam", modelData.id)
                            onPopOutRequested: root.pipOpen("cam", modelData.id, false)
                            onPopInRequested: root.pipClose("cam", modelData.id)
                        }
                    }
                }
            }

            // Демонстрация экрана занимает сцену целиком. Loader, а не visible:
            // пока сцены нет, не должно быть и привязки к декодеру.
            Loader {
                Layout.fillWidth: true
                Layout.fillHeight: true
                // НЕ убирать: невидимый элемент раскладка пропускает, а вот
                // просто неактивный Loader остаётся её участником и с
                // fillHeight честно забирает свою долю высоты — из-за этого
                // закреплённый участник и оказывался в нижней половине сцены.
                visible: root.screenActive && root.pinnedId === null
                active: root.screenActive && root.pinnedId === null && !root.stageMini
                sourceComponent: ScreenStage {
                    sid: root.stageSid
                    isSelf: root.stageSelf
                    page: root.stageIdx
                    pageCount: root.screenCount
                    onPrevRequested: root.stagePage = Math.max(0, root.stageIdx - 1)
                    onNextRequested: root.stagePage = Math.min(root.screenCount - 1,
                                                              root.stageIdx + 1)
                    sharerName: root.sharerName
                    expanded: root.theater
                    onExpandRequested: root.toggleTheater()
                    onKeyRequested: root.openCrypto()
                    // Ручной сброс — тот же, что в «Диагностике»; тост нужен,
                    // иначе замершая до опорного кадра картинка выглядит как
                    // «кнопка не сработала».
                    onResetRequested: {
                        Media.flushReceive()
                        root.notify("Буфер сброшен — ждём опорный кадр.")
                    }
                    poppedOut: root.isPopped("screen", root.stageSid)
                    onPopOutRequested: root.pipOpen("screen", root.stageSid, false)
                    onPopInRequested: root.pipClose("screen", root.stageSid)
                }
            }

            Repeater {                        // сама сцена: ноль или одна плитка
                model: root.pinnedItems
                delegate: PinnedStage {
                    required property var modelData
                    Layout.fillWidth: true
                    Layout.fillHeight: true
                    pid: modelData.id
                    name: modelData.name
                    isSelf: modelData.isSelf
                    cam: modelData.isSelf ? root.camOn : modelData.cam
                    avatar: modelData.isSelf ? Auth.avatarUrl : (modelData.avatarUrl || "")
                    onClicked: root.pinnedId = null
                    onKeyRequested: root.openCrypto()
                    onVolumeRequested: function (pos) {
                        root.openPeerVolume(modelData.id, modelData.name, pos)
                    }
                    poppedOut: root.isPopped("cam", modelData.id)
                    onPopOutRequested: root.pipOpen("cam", modelData.id, false)
                    onPopInRequested: root.pipClose("cam", modelData.id)
                }
            }
        }

        // ---- Точки страниц: только в сетке и только если страниц больше одной
        Row {
            visible: !root.stageMode && !root.stageMini && root.pageCount > 1
            anchors.horizontalCenter: parent.horizontalCenter
            anchors.bottom: parent.bottom
            anchors.bottomMargin: 108
            spacing: 8
            z: 30
            Repeater {
                model: root.pageCount
                delegate: Rectangle {
                    required property int index
                    width: index === root.curPage ? 22 : 8
                    height: 8
                    radius: 4
                    color: index === root.curPage ? Theme.accent : Theme.borderStrong
                    Behavior on width { NumberAnimation { duration: Theme.durFast } }
                    HoverHandler { cursorShape: Qt.PointingHandCursor }
                    TapHandler {
                        gesturePolicy: TapHandler.ReleaseWithinBounds
                        onTapped: root.page = index
                    }
                }
            }
        }

        // ---- Стрелки страниц: по краям сетки, как у веба. Точки внизу малы и
        // требуют прицела; стрелка у края — крупная цель, и по ней же видно, что
        // страницы вообще есть. У края гаснет: листать дальше некуда. Висит
        // поверх первой и последней колонки (34 px от края, как .gridwrap веба),
        // а не отнимает у сетки ширину: плитки под ней и так с полями.
        IconButton {
            visible: !root.stageMode && !root.stageMini && root.pageCount > 1
            anchors.left: parent.left
            anchors.leftMargin: 34
            anchors.verticalCenter: grid.verticalCenter
            z: 30
            size: "sm"
            icon: "arrow-right"
            rotation: 180               // стрелки «влево» в наборе нет
            enabled: root.curPage > 0
            opacity: enabled ? 1 : 0.45
            onClicked: root.page = root.curPage - 1
        }
        IconButton {
            visible: !root.stageMode && !root.stageMini && root.pageCount > 1
            anchors.right: parent.right
            anchors.rightMargin: 34
            anchors.verticalCenter: grid.verticalCenter
            z: 30
            size: "sm"
            icon: "arrow-right"
            enabled: root.curPage < root.pageCount - 1
            opacity: enabled ? 1 : 0.45
            onClicked: root.page = root.curPage + 1
        }
        // ← и → листают страницы (как у веба). Только в сетке и только когда
        // стрелки никому не нужнее: в поле ввода они двигают курсор, в
        // ползунке — ручку. Настройки и карточка громкости закрыты — иначе
        // ползунок чувствительности листал бы участников.
        Shortcut {
            sequences: ["Left"]
            enabled: root.inRoom && !root.stageMode && !root.stageMini && root.pageCount > 1
                     && !settings.open && !peerVolume.open && !root.chatTyping
            onActivated: root.page = Math.max(0, root.curPage - 1)
        }
        Shortcut {
            sequences: ["Right"]
            enabled: root.inRoom && !root.stageMode && !root.stageMini && root.pageCount > 1
                     && !settings.open && !peerVolume.open && !root.chatTyping
            onActivated: root.page = Math.min(root.pageCount - 1, root.curPage + 1)
        }

        // ---- Кнопка чата: на узком окне панель скрыта, открыть её больше нечем
        IconButton {
            visible: root.inRoom && !root.sideDocked && !root.panelOpen && !root.theater
            anchors.right: parent.right
            anchors.rightMargin: Theme.padStage
            anchors.bottom: parent.bottom
            anchors.bottomMargin: 104
            z: 40
            icon: "chat"
            variant: "neutral"
            onClicked: root.panelOpen = true

            // Непрочитанное — числом в углу (badge-n у веба): панель убрана,
            // и без числа человек узнал бы о сообщении только открыв её.
            Rectangle {
                visible: chatSession.unread > 0
                anchors.right: parent.right
                anchors.top: parent.top
                anchors.margins: -6
                width: Math.max(20, fabCount.implicitWidth + 12)
                height: 20
                radius: 10
                color: Theme.accent
                Text {
                    id: fabCount
                    anchors.centerIn: parent
                    text: chatSession.unread > 99 ? "99+" : chatSession.unread
                    color: Theme.accentFg
                    font.family: Theme.uiFont
                    font.pixelSize: Theme.text2xs
                    font.weight: Font.Bold
                }
            }
        }

        // Floating dock
        ControlDock {
            visible: !root.theater && !root.stageMini
            anchors.horizontalCenter: parent.horizontalCenter
            anchors.bottom: parent.bottom
            anchors.bottomMargin: 26
            micOn: root.micOn
            camOn: root.camOn
            soundOn: !Audio.outputMuted
            sharing: root.sharing
            onToggleMic: root.toggleMic()
            onToggleCam: root.toggleCam()
            onToggleSound: root.toggleSound()
            onToggleShare: root.toggleShare()
            onOpenSettings: settings.open = true
            onLeave: root.leaveRequested()
        }

        // Уведомление над доком (.notice у веба): пилюля с тенью, длинный
        // текст обрезается многоточием, а не растягивает её за края сцены.
        MultiEffect {
            visible: notice.visible
            source: notice
            anchors.fill: notice
            z: 44
            shadowEnabled: true
            shadowColor: Theme.shadowColor
            shadowVerticalOffset: 8
            shadowBlur: 0.8
            autoPaddingEnabled: true
        }
        Rectangle {
            id: notice
            visible: root.noticeText !== ""
            anchors.horizontalCenter: parent.horizontalCenter
            anchors.bottom: parent.bottom
            anchors.bottomMargin: 100
            z: 45
            width: Math.min(noticeLabel.implicitWidth + 36, parent.width - 32)
            height: noticeLabel.implicitHeight + 20
            radius: Theme.radiusPill
            color: Theme.surface
            border.width: 1
            border.color: Theme.border

            Text {
                id: noticeLabel
                anchors.centerIn: parent
                width: parent.width - 36
                elide: Text.ElideRight
                horizontalAlignment: Text.AlignHCenter
                text: root.noticeText
                color: Theme.text
                font.family: Theme.uiFont
                font.pixelSize: Theme.textSm
                font.weight: Font.Medium
            }
        }

        // Баннер «идёт переподключение»: связь оборвалась, попытки продолжаются
        // (phase остаётся "live", поэтому оверлей ниже не показывается).
        Badge {
            visible: Conf.reconnecting
            anchors.horizontalCenter: parent.horizontalCenter
            anchors.top: parent.top
            anchors.topMargin: 74
            z: 60
            tone: "danger"
            dot: true
            text: "переподключение…"
        }

        // Оверлей входа. Повторяет гейт веба (conference.html): пока мы не в
        // эфире, поверх сцены висит карточка — представиться, ввести пароль,
        // подождать владельца или узнать, что не сложилось.
        Rectangle {
            anchors.fill: parent
            visible: !root.started || Conf.phase !== "live"
            color: Theme.bg
            z: 50

            Card {
                anchors.centerIn: parent
                width: Math.min(400, parent.width - 48)
                elevated: true
                spacing: 14

                // Знак слева от заголовка: карточка — первое, что видит гость,
                // пришедший по ссылке, и единственное место, где не жалко места
                // на крупный знак. Плашка потому, что под карточкой может быть
                // что угодно — от фона приложения до чужой демонстрации.
                Row {
                    id: gateHead
                    width: parent.width
                    spacing: 14

                    BrandMark {
                        id: gateMark
                        anchors.verticalCenter: parent.verticalCenter
                        size: 40
                        plate: true
                    }
                    Text {
                        anchors.verticalCenter: parent.verticalCenter
                        width: gateHead.width - gateMark.width - gateHead.spacing
                        wrapMode: Text.WordWrap
                        color: Theme.text
                        font.family: Theme.displayFont
                        font.pixelSize: 22
                        font.weight: Font.Bold
                        font.letterSpacing: -0.5
                        text: root.gateOpen                ? "Присоединиться"
                            : Conf.phase === "connecting"  ? "Подключение…"
                            : Conf.phase === "waiting"     ? (Conf.roomTitle || "Комната") + " ещё не в эфире"
                            : /* error */                    "Не удалось войти"
                    }
                }

                Text {   // какая это комната и что от нас требуется
                    visible: root.gateOpen
                    width: parent.width
                    wrapMode: Text.WordWrap
                    color: Theme.textMuted
                    font.family: Theme.uiFont
                    font.pixelSize: Theme.textSm
                    text: (Conf.roomTitle !== "" ? "Комната «" + Conf.roomTitle + "»"
                                                 : "Комната #" + root.roomCode)
                          + (Conf.phase === "gate"
                             ? ". Вход по паролю — спросите его у владельца."
                             : ". Представьтесь — и вы в эфире.")
                }

                Text {   // сервер сменился по ссылке — объясняем, куда попали
                    visible: root.gateOpen && Link.notice !== ""
                    width: parent.width
                    wrapMode: Text.WordWrap
                    text: Link.notice
                    color: Theme.textFaint
                    font.family: Theme.uiFont
                    font.pixelSize: Theme.textXs
                }

                // Ссылка принесла ключ шифрования. Сам ключ применит Crypto
                // после join_ok (раньше неизвестно, в ту ли комнату попали) —
                // здесь только сказать человеку, что вводить фразу не придётся.
                Row {
                    visible: root.gateOpen && Link.pendingKey !== ""
                    width: parent.width
                    spacing: 8
                    AppIcon {
                        anchors.verticalCenter: parent.verticalCenter
                        name: "lock"
                        size: 14
                        color: Theme.accentInk
                    }
                    Text {
                        anchors.verticalCenter: parent.verticalCenter
                        width: parent.width - 22
                        wrapMode: Text.WordWrap
                        text: "В ссылке есть ключ шифрования — эфир откроется расшифрованным."
                        color: Theme.textMuted
                        font.family: Theme.uiFont
                        font.pixelSize: Theme.textXs
                    }
                }

                Field {   // имя — только пока его не знаем (у аккаунта оно есть)
                    visible: !root.started
                    width: parent.width
                    label: "Ваше имя"
                    AppInput {
                        id: gateName
                        width: parent.width
                        maximumLength: 40
                        placeholderText: "Анна"
                        // Подстановка, а не биндинг: первый же символ, набранный
                        // руками, всё равно порвал бы его (см. поле сервера).
                        Component.onCompleted: {
                            text = Link.suggestedName     // имя с прежнего сервера
                            forceActiveFocus()
                        }
                        onAccepted: root.joinSubmit()
                    }
                }

                Field {   // пароль — когда сервер сказал, что комната закрыта
                    visible: Conf.phase === "gate"
                    width: parent.width
                    label: "Пароль комнаты"
                    AppInput {
                        id: gatePass
                        width: parent.width
                        isPassword: true
                        placeholderText: "••••••"
                        onAccepted: root.joinSubmit()
                    }
                }

                Text {
                    width: parent.width
                    wrapMode: Text.WordWrap
                    color: Conf.errorText !== "" ? Theme.danger : Theme.textMuted
                    font.family: Theme.uiFont
                    font.pixelSize: Theme.textSm
                    visible: text !== ""
                    text: Conf.errorText !== "" ? Conf.errorText
                        : Conf.phase === "waiting" ? "Ждём, пока владелец откроет комнату. Мы войдём автоматически."
                        : ""
                }

                AppButton {
                    visible: root.gateOpen
                    width: parent.width
                    text: "Подключиться"
                    variant: "primary"
                    iconRight: "arrow-right"
                    enabled: root.started || gateName.text.trim() !== ""
                    onClicked: root.joinSubmit()
                }

                AppButton {   // выйти можно на любой стадии, как в вебе
                    width: parent.width
                    text: "Назад"
                    variant: "ghost"
                    onClicked: root.leaveRequested()
                }
            }
        }
    }

    // Личная громкость участника — открывается правой кнопкой по его плитке.
    PeerVolumePopup {
        id: peerVolume
        canPopOut: {
            var p = root.personById(peerVolume.pid)
            return p !== null && p.cam && !root.isPopped("cam", peerVolume.pid)
        }
        onPopOutRequested: function (id) { root.pipOpen("cam", id, false) }
    }

    // Окна «картинка в картинке». Instantiator, а не Repeater: окна — не
    // элементы сцены, а самостоятельные Window. Уходим из звонка — экран
    // разрушается, и окна закрываются вместе с ним.
    Instantiator {
        model: pipModel
        delegate: PipWindow {
            id: pipWin
            required property string pkey
            required property string pkind
            required property var ppid
            required property bool pauto
            required property int pcascade
            readonly property var person: root.personById(ppid)

            kind: pkind
            pid: ppid
            cascade: pcascade
            hostWindow: root.Window.window
            name: person ? person.name : ""
            avatar: person ? (person.avatarUrl || "") : ""
            cam: person ? person.cam : false
            mic: person ? person.mic : true
            speaking: Conf.speakingIds.indexOf(ppid) >= 0
            bot: person ? person.bot === true : false
            // Демонстрация кончилась, человек вышел — окно прощается и
            // закрывается само (см. PipWindow.ended).
            ended: pkind === "screen" ? root.screenIds.indexOf(ppid) < 0 : person === null
            micOn: root.micOn
            soundOn: !Audio.outputMuted

            detached: root.detached
            onLeaveRequested: root.quitRequested()
            // Окно, закрывшееся само (показ кончился), MeetUp не поднимает:
            // человек ничего не нажимал.
            onReturnRequested: { if (!ended) root.revealMain(); root.pipClose(pkind, ppid) }
            onTouched: root.pipAdopt(pkey)
            onThroughRequested: { PipHelper.setThrough(pipWin, true); root.sayThrough(true) }
            onMicToggleRequested: root.toggleMic()
            onSoundToggleRequested: root.toggleSound()
            onShowMainRequested: PipHelper.bringToFront(root.Window.window)
            onKeyRequested: {
                PipHelper.bringToFront(root.Window.window)
                root.openCrypto()
            }
            onResetRequested: {
                Media.flushReceive()
                root.notify("Буфер сброшен — ждём опорный кадр.")
            }
        }
    }

    // Поповер «поделиться ссылкой» — под кнопкой копирования в шапке, у
    // правого края сцены (в шапке она крайняя справа перед темой).
    SharePopup {
        id: sharePop
        link: Sys.roomLink(root.roomCode)
        // inviteWithKey() — метод, но привязка живая: читает Crypto.active,
        // а он меняется вместе с ключом.
        keyLink: Crypto.active ? Crypto.inviteWithKey() : ""
        copied: root.linkCopied
        keyCopied: root.keyCopied
        anchorRight: stage.x + stage.width - Theme.padStage
        anchorTop: 72
        onCopyRequested: root.copyInvite()
        onCopyKeyRequested: root.copyKeyInvite()
    }

    // Настройки: устройства, громкость/чувствительность, качество отправки.
    SettingsModal {
        id: settings
        onClosed: settings.open = false
    }

    // Выбор объекта демонстрации. Подтверждение лишь ЗАПРАШИВАЕТ слот — захват
    // начнётся, когда сервер пришлёт подтверждение (VideoEngine его и ждёт).
    ScreenPickerModal {
        id: picker
        onClosed: picker.open = false
        onConfirmed: {
            picker.open = false
            Conf.setScreenShare(true)
        }
    }

    // Короткое уведомление (занятый слот, сорвавшийся захват). Как .notice у
    // веба — пилюля над доком, а не бейдж в шапке.
    property string noticeText: ""
    function notify(text) { noticeText = text; noticeReset.restart() }
    Timer { id: noticeReset; interval: 3500; onTriggered: root.noticeText = "" }

    Connections {
        target: Media
        function onScreenError(text) { root.notify(text) }
        function onCodecNotice(text) { root.notify(text) }
        // Буфер приёма сбросился сам — сказать об этом, как веб: молча
        // «моргнувшая» картинка выглядит как сбой связи, а это была помощь.
        function onBufferReset(screen, lagMs) {
            root.notify((screen ? "Демонстрация" : "Видео") + " отставало на "
                        + (lagMs / 1000).toFixed(1).replace(".", ",") + " с — буфер сброшен.")
        }
    }

    Connections {
        target: Audio
        function onScreenAudioError(text) { root.notify(text) }
    }

    // ---- Картинки в чате ----
    // ---- Ferry: отправка файлов из чата ----
    FileDialog {
        id: ferryFiles
        title: "Файлы через Ferry"
        fileMode: FileDialog.OpenFiles
        onAccepted: root.draftFerry(selectedFiles)
    }
    FolderDialog {
        id: ferryFolder
        title: "Папка через Ferry"
        onAccepted: root.draftFerry([selectedFolder])
    }
    FerrySendSheet {
        id: ferrySheet
        anchors.fill: parent
        e2e: Crypto.active
    }
    Connections {
        target: Ferry
        // Раздача заведена — ссылка уходит в чат обычным сообщением (в комнате
        // под E2E — зашифрованным, как любое другое). Старый клиент увидит
        // ссылку, новый — карточку.
        function onPostLink(text) {
            if (Conf.phase === "live")
                Conf.sendChat(text)
        }
        // «Спрашивать, кого пускать»: вопрос — и в карточке, и здесь, поверх
        // звонка, — человек может смотреть не на ленту.
        function onKnock(send, receiver, name) {
            root.knockSend = send
            root.knockId = receiver
            root.knockName = name
        }
    }
    property var knockSend: null
    property double knockId: -1
    property string knockName: ""
    Connections {
        target: root.knockSend
        ignoreUnknownSignals: true
        // Ответили в карточке или человек ушёл, не дождавшись, — уведомление
        // больше не о чем.
        function onChanged() {
            if (!root.knockSend) return
            let still = false
            for (let i = 0; i < root.knockSend.knocks.length; i++)
                if (root.knockSend.knocks[i].id === root.knockId) still = true
            if (!still) root.knockSend = null
        }
    }
    Rectangle {
        id: knockToast
        visible: root.knockSend !== null
        z: 250
        anchors.horizontalCenter: parent.horizontalCenter
        anchors.top: parent.top
        anchors.topMargin: 72
        width: Math.min(knockRow.implicitWidth + 28, parent.width - 32)
        height: 56
        radius: Theme.radiusSm
        color: Theme.surface
        border.width: 1
        border.color: Theme.border
        Row {
            id: knockRow
            anchors.verticalCenter: parent.verticalCenter
            x: 14
            spacing: 12
            Avatar {
                anchors.verticalCenter: parent.verticalCenter
                name: root.knockName
                size: 32
            }
            Text {
                anchors.verticalCenter: parent.verticalCenter
                text: (root.knockName || "Кто-то") + " просит том «"
                      + (root.knockSend ? root.knockSend.name : "") + "»"
                color: Theme.text
                font.family: Theme.uiFont
                font.pixelSize: Theme.textSm
                font.weight: Font.DemiBold
            }
            AppButton {
                anchors.verticalCenter: parent.verticalCenter
                size: "sm"
                text: "Пустить"
                onClicked: { root.knockSend.approve(root.knockId, true); root.knockSend = null }
            }
            AppButton {
                anchors.verticalCenter: parent.verticalCenter
                size: "sm"
                variant: "ghost"
                text: "Отказать"
                onClicked: { root.knockSend.approve(root.knockId, false); root.knockSend = null }
            }
        }
    }

    // Отправляем сразу по выбору, без предпросмотра, — как в вебе: лишний шаг
    // «подтвердите отправку» на скриншотах только мешает.
    FileDialog {
        id: imagePicker
        title: "Отправить изображение"
        nameFilters: ["Изображения (*.png *.jpg *.jpeg *.gif *.bmp *.webp)", "Все файлы (*)"]
        onAccepted: Conf.sendImageFile(selectedFile)
    }

    Connections {
        target: Conf
        function onChatImageFailed(text) { root.notify(text) }
    }

    // Просмотр картинки из чата. Своего окна не заводим, хватает оверлея поверх
    // конференции.
    ImageLightbox { id: lightbox; anchors.fill: parent }
}
