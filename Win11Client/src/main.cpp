// MeetUp Win11 client — application entry point.


#include <QGuiApplication>
#include <QQmlApplicationEngine>
#include <QQmlContext>
#include <QQuickStyle>
#include <QUrl>
#include "net/ApiClient.h"
#include "net/AuthController.h"
#include "net/RoomController.h"
#include "net/SignalingClient.h"
#include "net/ChatImages.h"
#include "net/PersonalRoomController.h"
#include "net/LinkController.h"
#include "net/UpdateChecker.h"
#include "net/ServerInfoController.h"
#include "net/LinkPreviews.h"
#include "ferry/FerryHub.h"
#include "SysBridge.h"
#include "Cli.h"
#include "HistoryStore.h"
#include "MediaSettings.h"
#include "ScreenSources.h"
#include "GlobalHotkeys.h"
#include "PipHelper.h"
#include "Relaunch.h"
#include "CaptureShield.h"
#include "ChatMarkup.h"

#include "media/AudioEngine.h"
#include "media/VideoEngine.h"
#include "media/MediaStats.h"
#include "media/UiSounds.h"
#include "crypto/E2eCipher.h"
#include "crypto/E2eController.h"

int main(int argc, char *argv[])
{
    QGuiApplication app(argc, argv);

    app.setOrganizationName("MeetUp");
    app.setApplicationName("MeetUp");
    app.setApplicationDisplayName("MeetUp");
    // Номер приходит из CMake (project VERSION) — QML читает его как
    // Qt.application.version в разделе настроек «О программе».
    app.setApplicationVersion(QStringLiteral(APP_VERSION));
    QQuickStyle::setStyle("Basic");

    // Проверка работоспособности для установщика обновления (см.
    // UpdateChecker::installAndRestart). Дойти сюда — уже содержательный
    // ответ: значит загрузились все библиотеки, на которые ссылается exe, и
    // поднялся платформенный плагин Qt. Ровно это и ломается, когда пакет
    // обновления собран неполным, и ровно поэтому проверять надо ДО того, как
    // старая, работающая версия будет затёрта.
    //
    // Дальше не идём намеренно: загрузка QML построила бы окно и мигнула им
    // человеку, а отказы такого рода ловятся уже на этапе сборки.
    for (int i = 1; i < argc; ++i)
        if (qstrcmp(argv[i], "--selftest") == 0) return 0;

    // Хвосты прошлого обновления. Именно здесь, до всего остального: во время
    // подмены эти файлы были заняты уходящим экземпляром, и снять их мог
    // только следующий запуск — то есть мы (см. UpdateChecker).
    UpdateChecker::sweepOldFiles();

    // Чем открыться: ярлык с комнатой, возврат после обновления или ничего.
    Cli cli;
    cli.parse(app.arguments());

    // MeetUp уже работает, но спрятан: звонок живёт в вынесенных окнах. Человек
    // запускает нас, чтобы вернуть его, — зовём и уходим (см. Relaunch.h).
    // Ярлык с одним сервером, без комнаты, — просьба о новом окне, а не о нём.
    if (cli.errorText().isEmpty() && (!cli.pending() || !cli.roomCode().isEmpty())
        && Relaunch::callHidden(cli.roomCode()))
        return 0;

    // QUrl «красиво» декодирует punycode-домены (мит-ап.рф) обратно в юникод,
    // а QWebSocket берёт хост для Host-заголовка ровно из url.host() —
    // кириллица уезжала в хендшейк, и nginx не находил виртуальный хост
    // (проверено wsprobe-репродюсером). Пустой IDN-whitelist заставляет QUrl
    // держать хосты в ACE (xn--…) во всём приложении; человекочитаемый вид
    // для интерфейса собирает SysBridge из строки адреса.
    QUrl::setIdnWhitelist(QStringList());

    // Транспорт и контроллеры живут всё приложение (стек main).
    ApiClient api;
    AuthController auth(&api);
    RoomController rooms(&api);
    // Ключ комнаты. Объявлен раньше всех, кто шифрует: один на приложение и
    // потокобезопасен — им пользуются сразу пять потоков медиа.
    E2eCipher cipher;
    // Картинки чата. Объявлены здесь, но владеет ими движок QML (провайдеры
    // удаляются вместе с ним) — поэтому ниже addImageProvider отдаёт новый
    // объект, а этот указатель нужен только SignalingClient'у.
    auto* chatImages = new ChatImages;
    SignalingClient conf(&api, &cipher, chatImages);
    PersonalRoomController myRoom(&api);   // тот же api -> та же сессия
    SysBridge sys(&api);                   // буфер обмена + ссылки
    // Ссылка-приглашение целиком: код комнаты, ключ E2E и смена сервера.
    // Создаётся после sys/auth/rooms — держит их указатели.
    LinkController link(&api, &auth, &rooms, &sys);
    HistoryStore history;                  // локальная история комнат (QSettings)
    MediaSettings av;                      // устройства/громкость/качество (QSettings)
    ScreenSources screens;                 // мониторы и окна для демонстрации
    GlobalHotkeys hotkeys(&av);            // системные бинды (работают вне фокуса)
    // Нативная обвязка окон «картинка в картинке». Объявлена до движка QML:
    // окна живут в нём и должны уйти раньше хелпера.
    PipHelper pip;
    // Прозрачность вынесенных окон хранят настройки, применяет хелпер.
    pip.setOpacity(av.pipOpacity() / 100.0);
    QObject::connect(&av, &MediaSettings::pipOpacityChanged, &pip,
                     [&pip, &av] { pip.setOpacity(av.pipOpacity() / 100.0); });
    // Клавиши вынесенных окон слушаются, пока есть хоть одно такое окно. Связь
    // здесь, а не в QML: экран конференции, закрываясь, умирал раньше, чем успевал
    // сказать, что окон больше нет, — и колесо у других программ отбиралось зря.
    QObject::connect(&pip, &PipHelper::countChanged, &hotkeys,
                     [&pip, &hotkeys] { hotkeys.setPopouts(pip.count() > 0); });
    // Окна мимо захвата экрана. До движка QML: за окном надо следить с его создания,
    // иначе на чужой записи мелькнёт весь MeetUp.
    CaptureShield shield(&av);
    Relaunch relaunch;                     // «позвать спрятанный MeetUp»
    ChatMarkup markup;                     // разметка чата и подсветка кода
    MediaStats stats(&conf);               // счётчики для раздела «Диагностика»
    AudioEngine audio(&conf, &av, &screens, &stats, &cipher);
    // audio даёт часы звука (синхронизация губ) и «замки» голосовой полосы
    VideoEngine video(&conf, &av, &screens, &audio, &stats, &cipher);
    E2eController crypto(&cipher, &conf, &link, &sys);   // ключ: фраза и ссылка
    // Звуки интерфейса. Держит av (выключатель и устройство вывода) и audio —
    // уведомления молчат, когда снят звук конференции.
    UiSounds sfx(&av, &audio);
    UpdateChecker updates;                 // GitHub Releases; см. UpdateChecker.h
    // Что разрешено на этом сервере: экраны спрашивают у него, какие кнопки
    // рисовать. Спрашивает сам при создании и после смены адреса сервера.
    ServerInfoController server(&api);
    // Предпросмотр ссылок чата — через сервер (см. net/LinkPreviews.h).
    LinkPreviews previews(&api);
    // Клиентская проверка пароля обязана совпадать с серверной, иначе форма
    // отвергнет пароль, который сервер принял бы (и наоборот).
    QObject::connect(&server, &ServerInfoController::changed, &auth,
                     [&auth, &server] { auth.setMinPasswordLen(server.minPasswordLen()); });
    // Сменился сервер — его правила перечитываем сразу, кто бы ни сменил.
    // Раньше это делали только экран входа и окна настроек, а вход по ссылке
    // на чужой сервер (LinkController) оставлял правила ПРЕЖНЕГО: в
    // конференции жили его потолок картинки и его «умею предпросмотр ссылок».
    QObject::connect(&sys, &SysBridge::serverChanged, &server, &ServerInfoController::refresh);
    // Ferry в чате: опознаёт ссылки, принимает тома, раздаёт скачанное (см.
    // src/ferry/FerryHub.h). Приёмы живут в своём потоке; при выходе их надо
    // остановить ДО того, как разрушится движок QML и всё остальное, —
    // иначе недокачка осталась бы без сохранённой карты.
    FerryHub ferry(&server, &conf);
    QObject::connect(&app, &QCoreApplication::aboutToQuit, &ferry, &FerryHub::shutdown);

    // Движок QML объявлен ПОСЛЕ screens: провайдер миниатюр принадлежит
    // движку и держит указатель на screens, а разрушается движок первым.
    QQmlApplicationEngine engine;
    engine.addImageProvider("screengrab", new ScreenThumbProvider(&screens));
    engine.addImageProvider("chatimg", chatImages);   // движок забирает владение
    // Кладём объект в глобальный контекст QML под именем "Auth".
    // Теперь в любом .qml доступно Auth.login(...), Auth.busy, Auth.errorText.
    engine.rootContext()->setContextProperty("Auth", &auth);
    engine.rootContext()->setContextProperty("Rooms", &rooms);
    engine.rootContext()->setContextProperty("Conf", &conf);
    engine.rootContext()->setContextProperty("MyRoom", &myRoom);
    engine.rootContext()->setContextProperty("Sys", &sys);
    engine.rootContext()->setContextProperty("Link", &link);
    engine.rootContext()->setContextProperty("History", &history);
    // Имя "Video" занято QML-типом из QtMultimedia — поэтому Media.
    engine.rootContext()->setContextProperty("Media", &video);
    engine.rootContext()->setContextProperty("AV", &av);
    engine.rootContext()->setContextProperty("Screens", &screens);
    // Аудиодвижок виден QML только ради «общего звука» (deafen) — Audio.
    engine.rootContext()->setContextProperty("Audio", &audio);
    // Числа для раздела «Диагностика» — Stats.
    engine.rootContext()->setContextProperty("Stats", &stats);
    engine.rootContext()->setContextProperty("Hotkeys", &hotkeys);
    engine.rootContext()->setContextProperty("PipHelper", &pip);
    engine.rootContext()->setContextProperty("Shield", &shield);
    engine.rootContext()->setContextProperty("Relaunch", &relaunch);
    engine.rootContext()->setContextProperty("Markup", &markup);
    // Сквозное шифрование: фраза-ключ, ссылка с ключом — Crypto.
    engine.rootContext()->setContextProperty("Crypto", &crypto);
    // Звуки интерфейса — Sfx.play("toggle-on") и далее по каталогу.
    engine.rootContext()->setContextProperty("Sfx", &sfx);
    // Обновление клиента — Updates; аргументы командной строки — Cli.
    engine.rootContext()->setContextProperty("Updates", &updates);
    engine.rootContext()->setContextProperty("Cli", &cli);
    // Портрет сервера (имя, что разрешено, версия сборки) — Server.
    engine.rootContext()->setContextProperty("Server", &server);
    engine.rootContext()->setContextProperty("Previews", &previews);
    engine.rootContext()->setContextProperty("Ferry", &ferry);

    

    QObject::connect(
        &engine, &QQmlApplicationEngine::objectCreationFailed,
        &app, []() { QCoreApplication::exit(-1); },
        Qt::QueuedConnection);

    engine.loadFromModule("MeetUp", "Main");

    return app.exec(); 
}
