#pragma once
#include <QObject>
#include <QByteArray>
#include <QHash>
#include <QList>
#include <QPointer>
#include <QRect>
#include <QSet>
#include <QString>
#include <QStringList>
#include <QVariantList>
#include <QVideoFrame>
#include <atomic>

class SignalingClient;
class MediaSettings;
class ScreenSources;
class AudioEngine;
class MediaStats;
class VideoSendWorker;
class VideoRecvWorker;
class E2eCipher;
class QVideoSink;
class QVideoFrame;
class QCamera;
class QMediaCaptureSession;
class ScreenCapturer;
class QThread;
class QTimer;

// Видеодвижок. Приём (M3): маршрутизирует VIDEO_CODED-кадры по отправителям —
// декодер на участника, ожидание keyframe, доставка в QVideoSink плитки.
// Отправка (M4): камера (QCamera по выбору из настроек) -> YUV420P ->
// H.264/VP8 -> пакеты v2; keyframe каждые ~72 кадра, по KEYFRAME_REQ и на
// входе новичка; backpressure — пропуск кадров при заторе в сокете.
// Из QML виден как "Media": плитка отдаёт свой videoSink через attach()
// (своя — через attachPreview) и слушает videoChanged/previewActive.
// (Имя Video занято QML-типом из QtMultimedia — поэтому Media.)
class VideoEngine : public QObject {
    Q_OBJECT
    // Локальная камера реально даёт кадры — self-плитка показывает превью.
    Q_PROPERTY(bool previewActive READ previewActive NOTIFY previewActiveChanged)
    // Свой захват экрана реально даёт кадры — сцена показывает превью.
    Q_PROPERTY(bool screenPreviewActive READ screenPreviewActive
               NOTIFY screenPreviewActiveChanged)
    // Кодировщики, которые есть на ЭТОЙ машине: список записей
    // { id, label, hardware }. Пуст, пока не спросили (см. probeCodecs) —
    // проба стоит создания MFT на каждый аппаратный пункт, и делать её на
    // старте ради раздела настроек, куда могут ни разу не зайти, незачем.
    Q_PROPERTY(QVariantList codecOptions READ codecOptions NOTIFY codecOptionsChanged)
    // Проба уже прошла: список окончательный, а не «ещё не спрашивали».
    Q_PROPERTY(bool codecsProbed READ codecsProbed NOTIFY codecOptionsChanged)
public:
    VideoEngine(SignalingClient* conf, MediaSettings* settings,
                ScreenSources* sources, AudioEngine* audio, MediaStats* stats,
                E2eCipher* cipher, QObject* parent = nullptr);
    ~VideoEngine() override;

    // Плитка родилась: возвращает НОМЕР привязки, который она обязана вернуть
    // при смерти. Именно номер, а не указатель на sink: при смене раскладки
    // (сетка <-> сцена, страницы) новая плитка успевает сделать attach раньше,
    // чем старая — detach, а Component.onDestruction в QML вообще отложен.
    // Указатель к тому времени либо недоступен, либо (хуже) новый sink лёг по
    // тому же адресу — и старая плитка обнуляла бы живую привязку, после чего
    // видео не возвращалось никогда.
    Q_INVOKABLE int attach(qint64 id, QVideoSink* sink);
    Q_INVOKABLE void detach(qint64 id, int token);
    Q_INVOKABLE int attachPreview(QVideoSink* sink);       // self-плитка
    Q_INVOKABLE void detachPreview(int token);
    // Вторая «дырка» под тот же поток камеры — предпросмотр в настройках.
    // Отдельная, а не та же: иначе окно настроек перехватывало бы превью у
    // self-плитки, и после закрытия та осталась бы чёрной.
    // Пока она привязана, камера снимает ДАЖЕ при выключенном тумблере —
    // именно чтобы можно было выбрать устройство и проверить кадр до эфира;
    // в сеть при этом не уходит ничего (см. onCamFrame).
    Q_INVOKABLE int attachPreviewExtra(QVideoSink* sink);
    Q_INVOKABLE void detachPreviewExtra(int token);

    // Сцена демонстрации экрана: чужая — attachScreen, своя — attachScreenPreview.
    Q_INVOKABLE int attachScreen(qint64 id, QVideoSink* sink);
    Q_INVOKABLE void detachScreen(qint64 id, int token);
    Q_INVOKABLE int attachScreenPreview(QVideoSink* sink);
    Q_INVOKABLE void detachScreenPreview(int token);

    // «Картинка в картинке»: камера (screen = false) или демонстрация
    // участника в отдельном окне. Привязка ПРИОРИТЕТНАЯ: пока она есть, кадры
    // идут только в окно, а обычная привязка плитки при этом не трогается —
    // плитка остаётся привязанной, просто не получает кадров и показывает
    // заглушку. Отсюда два свойства, ради которых так и сделано:
    //   * плитку в главном окне пересоздают когда угодно (любой чужой mute
    //     пересобирает сетку), и её attach() не может отобрать поток у окна;
    //   * окно закрыли — кадры сразу текут обратно в плитку тем же декодером,
    //     без чёрного экрана и без просьбы об опорном кадре.
    // Кадр рисуется ровно в одном месте — второй раз его не загружают в GPU.
    Q_INVOKABLE int attachPip(qint64 id, bool screen, QVideoSink* sink);
    Q_INVOKABLE void detachPip(qint64 id, bool screen, int token);

    // Текущее состояние потока — плитке при рождении. Сигнал videoChanged даёт
    // только ПЕРЕХОД, а плитку пересоздают на ровном месте (список участников в
    // QML меняется целиком, стоит кому-нибудь щёлкнуть микрофоном), и без этого
    // вопроса новая плитка сидела бы на аватарке при живом потоке кадров.
    Q_INVOKABLE bool isLive(qint64 id) const;
    Q_INVOKABLE bool isScreenLive(qint64 id) const;
    // Кадры этого участника не открываются нашим ключом. Один ответ на все его
    // полосы: ключ у человека один, и плитке незачем знать, на чём именно
    // споткнулись — на голосе или на картинке.
    Q_INVOKABLE bool isLocked(qint64 id) const;

    bool previewActive() const { return m_previewActive; }
    bool screenPreviewActive() const { return m_screenPreviewActive; }
    QVariantList codecOptions() const { return m_codecOptions; }
    bool codecsProbed() const { return m_codecsProbed; }
    // Спросить у машины, что она умеет. Зовёт QML, открывая раздел настроек;
    // повторные вызовы бесплатны — ответ не меняется и считается один раз.
    Q_INVOKABLE void probeCodecs();

    // Экстренный сброс очередей. Кадры, которые уже стоят в очереди и ждут
    // своего часа, объявляются мусором: показывать прошлое вместо настоящего
    // смысла нет, а догонять его — тем более.
    //
    // Приём: выбрасывается всё, что не успело разобраться, и запрашивается
    // опорный кадр. Отправка: выбрасывается всё, что захват успел наснимать,
    // пока конвейер стоял.
    Q_INVOKABLE void flushReceive();
    Q_INVOKABLE void flushCapture();

signals:
    void videoChanged(qint64 id, bool active);  // картинка появилась/пропала
    void screenVideoChanged(qint64 id, bool active);
    // «Заблокировано ключом»: у участника другой ключ E2E. Плитка по этому
    // сигналу показывает замок вместо аватарки — иначе чужой ключ выглядит
    // как «выключил камеру и молчит», и человек ищет проблему не там.
    void lockedChanged(qint64 id, bool locked);
    void previewActiveChanged();
    void screenPreviewActiveChanged();
    void codecOptionsChanged();
    // Захват экрана не поднялся или окно закрыли — QML показывает уведомление.
    void screenError(const QString& text);
    // Спустились на ступень ниже по лестнице кодеков: участник не понял тот,
    // которым мы вещали. Тот же тост — человек должен знать, почему поменялось
    // качество, раз уж выбора у него нет.
    void codecNotice(const QString& text);
    // Очередь приёма выброшена авто-сбросом: полоса (экран или камеры)
    // отставала на lagMs. QML показывает тост — молча моргнувшая картинка
    // выглядит как сбой связи, а это была помощь.
    void bufferReset(bool screen, int lagMs);
    // Кадр камеры -> воркеру на кодирующем потоке (queued). Тяжёлый sws+encode
    // уходит с GUI-потока, чтобы окно не дёргалось при перетаскивании.
    void frameToEncode(const QVideoFrame& frame, int maxW, int maxH, int fps,
                       int bitrate, bool forceKey, qint64 tsMs);
    // То же для полосы экрана — у неё свой воркер со своим энкодером.
    void screenFrameToEncode(const QVideoFrame& frame, int maxW, int maxH, int fps,
                             int bitrate, bool forceKey, qint64 tsMs);

private:
    // Кадр, придержанный до своего звука (синхронизация губ).
    struct Held {
        QVideoFrame frame;
        qint64 ts = 0;                 // метка отправителя, мс
        qint64 at = 0;                 // когда придержали (локальные мс)
    };

    // Ограничитель просьб об опорном кадре — свой на каждую полосу.
    struct KeyReq {
        qint64 lastAt = 0;             // когда отправили последнюю
        QTimer* timer = nullptr;       // отложенная просьба (см. requestKeyframe)
    };

    // Приёмная сторона одного участника. Декодер и нормализатор пикселей живут
    // не здесь, а в VideoRecvWorker на своём потоке — сюда приезжает готовый
    // кадр. Тут осталось то, что умеет только GUI-поток: куда рисовать и что
    // об этом знает QML.
    struct Peer {
        QVideoSink* sink = nullptr;    // «дырка» плитки (не владеем)
        int token = 0;                 // номер текущей привязки (см. attach)
        // Окно «картинка в картинке» (см. attachPip). QPointer, а не сырой
        // указатель: окно — отдельный Window, и порядок его разрушения
        // относительно отложенного Component.onDestruction никто не обещает.
        QPointer<QVideoSink> pipSink;
        int pipToken = 0;
        // Куда рисовать сейчас: окно старше плитки. Тело — в .cpp: QPointer
        // требует полного типа QVideoSink, а здесь он только объявлен.
        QVideoSink* target() const;
        qint64 lastFrameAt = 0;        // мс: сторож заглушки
        bool active = false;           // сейчас есть живая картинка
        // Зеркало флага воркера: поток отправителя прерван и ждёт опорного
        // кадра. Нужно ровно в одном месте — attach() по нему решает, вернуть
        // ли плитку к аватарке вместо застывшего кадра.
        bool awaitKey = true;
        QList<Held> holdQ;             // кадры, обогнавшие звук
    };

    void onBinaryFrame(const QByteArray& frame);
    void onParticipantLeft(qint64 id);
    void onJoinOk();
    void onLeft();
    void sweepStale();                 // сторож: >5 с без кадров — заглушка
    // KEYFRAME_REQ по одной полосе, не чаще раза в секунду. band —
    // Proto::VIDEO_CODED или Proto::SCREEN_CODED.
    void requestKeyframe(quint8 band);
    // Готовый кадр от воркера -> плитка. screen выбирает и полосу
    // (камера/экран), и то, какой сигнал уйдёт в QML.
    void onDecoded(QHash<quint32, Peer>& peers, quint32 sender,
                   const QVideoFrame& vf, qint64 tsMs, bool screen);
    void paint(Peer& p, quint32 sender, const QVideoFrame& vf, bool screen);
    void drainHeld();                  // отдать кадры, чьё время пришло
    void resetPeers();                 // мягкий сброс: картинка гаснет, sink'и живут
    void dropPeer(QHash<quint32, Peer>& peers, quint32 id, bool screen);
    // Плитка появилась/пропала — воркеру: декодировать в никуда незачем.
    void tellWanted(bool screen, quint32 sender, bool wanted);
    // Свести «замки» полос в одно состояние участника.
    void noteLocked(qint64 id, bool locked, bool fromAudio);

    // ---- отправка ----
    void onPhase();
    void onLocalState(bool mic, bool cam);
    void updateCapture();              // единственный судья: снимать или нет
    void startCapture();
    void stopCapture();
    void restartCapture();             // смена камеры/качества на лету
    void onCamFrame(const QVideoFrame& frame);
    // Пометить следующий кадр полосы опорным (≤1 в 500 мс). Полос две, и
    // просьба про одну из них не должна поднимать вторую: опорный кадр
    // демонстрации весит в сотню раз больше кадра камеры.
    void forceKeyframe(quint8 band);
    void forceKeyframeAll();           // обе полосы (новичок в комнате, реконнект)
    void setPreviewActive(bool on);

    // ---- демонстрация экрана (отправка) ----
    void onScreenSlotChanged();        // сервер сказал, кто ведёт демонстрацию
    void startScreenCapture();
    void stopScreenCapture();
    void restartScreenCapture();       // смена пресета качества на лету
    void onScreenCapFrame(const QVideoFrame& frame);
    // Общий путь свежего кадра и повтора: пейсер, качество, затор, воркер.
    void sendScreenFrame(const QVideoFrame& frame);
    void onScreenRepeat();             // досылка последнего кадра по расписанию
    void onScreenSuspended(bool suspended);   // окно свернули/развернули
    void failScreen(const QString& text);   // сорвалось: отпустить слот и сказать
    void setScreenPreviewActive(bool on);
    void applyCursorSetting();         // включить/выключить дорисовку курсора
    // Регулятор качества демонстрации. Возвращает битрейт, с которым кодировать
    // ЭТОТ кадр, и попутно двигает ступень качества по состоянию очереди в
    // сокете. Заодно отдаёт наружу бюджет очереди — по нему решается, ронять ли
    // кадр (queueBudget), чтобы порог и битрейт считались из одного места.
    int screenBitrate(int presetBitrate, qint64 nowMs, qint64* queueBudget);
    void resetScreenRate();            // новая демонстрация — начинаем с полного
    // Сервер сказал, что поток не лезет в канал получателю (см. .cpp).
    void onRemoteCongestion(bool screen);
    // Подписка изменилась: полосы, от которых мы отказались, гаснут сразу, а
    // не через пять секунд сторожа.
    void onRecvChanged();
    // Спрос на наши полосы изменился (см. SignalingClient::demand).
    void onDemandChanged();
    void applyCodecSteps();            // ступени лестниц -> обоим воркерам
    void applyCodecChoice();           // выбор человека -> обоим воркерам
    void applyBufferSettings();        // буфер захвата и порог авто-сброса -> воркерам
    void onAutoReset(bool screen, int lagMs);   // воркер сбросил очередь сам
    // Сторож кодировщиков: кадр, не вернувшийся из воркера за отведённый срок,
    // означает, что поток кодирования встал внутри драйвера. Отменить такой
    // вызов нечем — остаётся собрать полосу заново (см. rebuildSendWorker).
    void sweepEncoders();
    // Подписать воркера полосы на всё, что ему полагается. Отдельной функцией,
    // потому что делается это дважды: при создании и при пересборке.
    void wireSendWorker(bool screen);
    void rebuildSendWorker(bool screen);   // полоса потеряна — новый поток и воркер
    // Участник не понял наш кодек: спускаемся на ступень и говорим об этом.
    void onCodecUnsupported(quint8 band, quint8 codec);
    // …и обратное: мы не поняли чужой — сообщить отправителю.
    void complainCodec(quint8 band, quint8 codec);
    // Кодировщик полосы открылся: какой кодек и какой кадр — в «Диагностику».
    void noteEncoderOpened(bool screen, int codec, int width, int height, bool hardware);
    // …и то же про декодер входящей полосы. Числа расходятся: вещаем мы одним
    // кодеком, а принимаем тем, который выбрал отправитель.
    void noteDecoderOpened(bool screen, int codec, int width, int height, bool hardware);
    // Цела ли установка: все ли ПРОГРАММНЫЕ кодировщики на месте. probed —
    // имена из каталога, которые проба открыла. Зовётся один раз за запуск,
    // по итогу первой пробы. Подробности — в .cpp.
    void checkInstall(const QStringList& probed);

    SignalingClient* m_conf;           // не владеем
    MediaSettings* m_settings;         // не владеем
    ScreenSources* m_sources;          // не владеем: что именно снимать
    AudioEngine* m_audio;              // не владеем: спрашиваем часы звука
    MediaStats* m_stats;               // не владеем: складываем туда числа
    E2eCipher* m_cipher;               // не владеем: общий на все потоки медиа
    QHash<quint32, Peer> m_peers;      // ключ — sender из заголовка кадра
    QHash<quint32, Peer> m_screenPeers;    // та же схема для полосы экрана
    KeyReq m_keyReqCam, m_keyReqScr;
    KeyReq& keyReq(bool screen) { return screen ? m_keyReqScr : m_keyReqCam; }
    int m_attachSeq = 0;               // выдаёт номера привязок
    int m_previewToken = 0;            // текущая привязка self-превью
    int m_scrPreviewToken = 0;         // …и превью своей демонстрации
    QTimer* m_staleTimer = nullptr;
    QTimer* m_holdTimer = nullptr;     // тикает, только пока есть придержанное

    // Приём: по потоку на полосу — см. VideoRecvWorker.
    QThread* m_recvThread = nullptr;
    VideoRecvWorker* m_recv = nullptr;         // камеры участников
    QThread* m_scrRecvThread = nullptr;
    VideoRecvWorker* m_scrRecv = nullptr;      // чужая демонстрация

    // Кто сейчас «заперт» чужим ключом. Два множества, а не одно: голос и
    // картинка спотыкаются в разные моменты (у каждого свой счётчик неудач), и
    // без разделения та полоса, что открылась первой, снимала бы замок за обе.
    // Камера и экран делят второе множество осознанно: ключ у клиента один, и
    // разойтись эти полосы не могут.
    QSet<qint64> m_lockedAudio, m_lockedVideo;

    // отправка
    QCamera* m_camera = nullptr;
    QMediaCaptureSession* m_session = nullptr;
    QVideoSink* m_capSink = nullptr;   // кадры камеры прилетают сюда
    QVideoSink* m_preview = nullptr;   // self-плитка (не владеем)
    // QPointer, а не сырой указатель, как у остальных «дырок»: этот sink живёт
    // внутри раздела настроек, который пересоздаётся Loader'ом, а
    // Component.onDestruction в QML отложен — если он опоздает, писать кадр
    // будет уже некуда. QPointer сам обнулится, и запись не случится.
    QPointer<QVideoSink> m_previewExtra;    // предпросмотр в настройках (не владеем)
    int m_previewExtraToken = 0;
    QThread* m_encThread = nullptr;    // поток кодирования камеры
    VideoSendWorker* m_worker = nullptr;   // живёт на m_encThread
    bool m_live = false;               // phase == "live"
    bool m_camOn = false;              // тумблер камеры (по умолчанию выкл.)
    bool m_previewActive = false;
    bool m_keyNext = false;            // форсировать опорный на следующем кадре
    // Нужна ли полоса хоть одному получателю. Нет — захват и превью живут, а
    // кодирование и выгрузка стоят: поток, который сервер тут же выбросит,
    // незачем ни считать, ни слать.
    bool m_demandCam = true;
    bool m_demandScr = true;
    qint64 m_lastForceCamAt = 0;       // rate-limit форс-keyframe (500 мс)
    // Срок следующего кадра, а не «когда был прошлый». Разница не косметическая:
    // при пороге «прошло не меньше периода» кадр, приехавший на пару миллисекунд
    // раньше срока, выбрасывался ЦЕЛИКОМ, и следующий приезжал только через
    // период — на дрожащем источнике (а захват экрана именно такой) частота
    // проваливалась вдвое. Со сроком мелкое опережение просто съедает запас.
    qint64 m_nextDueMs = 0;
    // Когда полосе в последний раз отдали кадр. По этой метке сторож
    // (sweepEncoders) отличает «кодировщик работает медленно» от «кодировщик
    // не вернётся никогда».
    qint64 m_camHandedAtMs = 0;
    qint64 m_scrHandedAtMs = 0;
    // Потоки, которые встали внутри драйвера и не отзываются. Присоединить их
    // нельзя, удалить — тем более (QThread этого не прощает), поэтому они
    // просто доживают вместе с процессом. Список нужен, чтобы указатели не
    // потерялись совсем и было видно в логе, сколько их набралось.
    QList<QThread*> m_lostThreads;

    // отправка экрана
    // Свой захват поверх Windows.Graphics.Capture вместо QScreenCapture:
    // у того было 27 к/с на мониторе 60 Гц и никакого способа на это повлиять.
    // Живёт на СВОЁМ потоке m_capThread (WGC требует апартамента COM = MTA, а
    // GUI-поток Qt всегда STA) — отдельно от кодирования намеренно: пока они
    // делили поток, зависший кодировщик делал невозможной даже остановку
    // захвата, а её ждал GUI-поток блокирующим вызовом.
    QThread* m_capThread = nullptr;
    ScreenCapturer* m_scrCapture = nullptr;
    QVideoSink* m_scrPreview = nullptr;             // своя сцена (не владеем)
    bool m_scrCapturing = false;                    // идёт ли захват прямо сейчас
    // Ступени на лестницах кодеков (см. VideoEncoder::open). Ноль — лучшее, что
    // умеет машина; вниз двигает только жалоба участника, вверх — только новая
    // комната (onJoinOk), где состав уже другой.
    int m_scrStep = 0;
    int m_camStep = 0;
    // Чем каждая полоса вещает ПРЯМО СЕЙЧАС — по факту, а не по намерению.
    // Нужно, чтобы отличить жалобу на наш кодек от жалобы на соседский:
    // сервер рассылает её всем вещающим сразу.
    quint8 m_scrCodec = 0;
    quint8 m_camCodec = 0;
    bool m_scrSuspended = false;                    // окно свёрнуто — кадров нет
    // Последний снятый кадр: WGC присылает кадр только на изменение картинки,
    // а поток в сеть должен идти ровно (см. onScreenRepeat).
    QVideoFrame m_scrLastFrame;
    QTimer* m_scrRepeatTimer = nullptr;
    // Отдельный поток, а не общий с камерой: на одном потоке кадр камеры ждал
    // бы, пока закодируется кадр экрана (а это десятки миллисекунд на 4K), и
    // приезжал бы получателю уже просроченным — с этого и разъезжались губы.
    QThread* m_scrThread = nullptr;
    VideoSendWorker* m_scrWorker = nullptr;         // живёт на m_scrThread
    bool m_screenPreviewActive = false;
    bool m_scrKeyNext = false;
    qint64 m_lastForceScrAt = 0;       // см. m_lastForceCamAt
    qint64 m_scrNextDueMs = 0;         // см. m_nextDueMs
    // Срок следующего кадра ПРЕВЬЮ своей демонстрации. Раньше превью писалось
    // до гейта частоты, то есть на каждый кадр захвата: при настройке «5 к/с»
    // в VideoOutput всё равно уезжали все 60 кадров монитора 4К. Это грузило
    // GUI- и render-поток ровно в тот момент, когда они нужны конвейеру
    // кодирования, — сама демонстрация от собственного превью и задыхалась.
    qint64 m_scrPreviewDueMs = 0;
    // Регулятор качества (см. screenBitrate). Ступень — индекс множителя
    // пресетного битрейта; счётчики — сколько подряд полусекундных проб видели
    // затор и сколько видели чистую очередь.
    int m_scrRateLevel = 0;
    int m_scrBusySamples = 0;
    int m_scrCleanSamples = 0;
    qint64 m_scrRateSampleMs = 0;
    // Затор у получателя (сигнал сервера): когда о нём сказали в последний
    // раз и когда мы в последний раз из-за него спускались на ступень.
    qint64 m_scrRemoteBusyAt = 0;
    qint64 m_scrRemoteStepAt = 0;

    // Что машина умеет кодировать (см. probeCodecs).
    QVariantList m_codecOptions;
    bool m_codecsProbed = false;
    bool m_codecProbeRunning = false;
    // Ответ неполный: аппаратные пункты не проверялись, потому что шла
    // аппаратная демонстрация. Пробовать их в этот момент нельзя — создание
    // второго аппаратного кодировщика рядом с работающим и есть самый верный
    // способ подвесить драйвер. Как показ закончится, спросим по-настоящему.
    bool m_codecProbePartial = false;
    // Про целость установки говорят один раз за запуск (см. checkInstall).
    bool m_installChecked = false;
    // Чем полоса вещает ПРЯМО СЕЙЧАС, именем кодировщика из каталога. Живой
    // кодировщик — доказательство сильнее любой пробы, и проверять его незачем.
    QString m_scrEncoderId, m_camEncoderId;

    // Очередь захвата экрана: кадр приезжает с потока пула WGC, а обрабатывать
    // его умеет только GUI-поток (превью, пейсер). Между ними — та же
    // неограниченная очередь событий, что была на приёме, и та же плата за
    // неё: если GUI подтормаживает, кадры копятся, и в эфир уходит прошлое.
    // Поля атомарные: пишет их поток пула, читает GUI, и наоборот.
    std::atomic<int> m_capInFlight{ 0 };
    std::atomic<bool> m_capBuffered{ true };
    std::atomic<quint32> m_capGeneration{ 0 };
};
