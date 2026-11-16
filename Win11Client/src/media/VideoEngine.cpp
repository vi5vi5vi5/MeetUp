#include "VideoEngine.h"
#include "VideoSendWorker.h"
#include "VideoRecvWorker.h"
#include "VideoEncoder.h"          // каталог кодировщиков для настроек
#include "ScreenCapturer.h"
#include "AudioEngine.h"
#include "MediaStats.h"
#include "../MediaSettings.h"
#include "../ScreenSources.h"
#include "../net/SignalingClient.h"
#include "../net/SignalingLink.h"
#include "../net/Protocol.h"
#include <QVideoSink>
#include <QVideoFrame>
#include <QCamera>
#include <QCameraDevice>
#include <QCameraFormat>
#include <QMediaCaptureSession>
#include <QThread>
#include <QThreadPool>
#include <QPointer>
#include <QDateTime>
#include <QTimer>
#include <QDebug>

#ifdef Q_OS_WIN
#  define WIN32_LEAN_AND_MEAN
#  define NOMINMAX
#  include <windows.h>
#  include <objbase.h>     // CoInitializeEx: апартамент для пробы кодировщиков
#endif

// Затор в сокете, после которого кадры КАМЕРЫ пропускаются (§5.5).
static const qint64 kMaxBuffered = 1500000;

// Синхронизация картинки со звуком: границы удержания.
//
// Ниже kSyncHoldMinMs держать нечего — столько кадр всё равно провисит в
// очереди отрисовки. Выше kSyncHoldMaxMs — это уже не рассинхрон, а сбитые
// часы или чужая шкала времени, и правильный ответ там «рисуй немедленно».
static const qint64 kSyncHoldMinMs = 30;
static const qint64 kSyncHoldMaxMs = 1200;

// Сколько памяти отдаём под придержанные кадры ОДНОЙ полосы одного участника.
//
// Считать очередь в кадрах, как было раньше, нельзя: кадр 720p в NV12 весит
// 1.4 МБ, а 4К — 12.4 МБ, и «шестнадцать кадров» означает в этих двух случаях
// 22 МБ или 200. Считаем в байтах, а число кадров получается само.
static const qint64 kHoldBudgetBytes = 64 * 1024 * 1024;

// Сколько кадров влезает в этот бюджет. Нижняя граница — чтобы очередь была
// осмысленной даже на кадре величиной с монитор; верхняя — чтобы на мелком
// кадре не набрать очередь, которую всё равно нечем наполнить.
static int holdCap(const QVideoFrame& vf) {
    // NV12 и YUV420P — полтора байта на пиксель; других форматов сюда не
    // приходит (см. VideoRecvWorker::convert).
    const qint64 frameBytes =
        qMax<qint64>(1, qint64(vf.width()) * qMax(1, vf.height()) * 3 / 2);
    return int(qBound<qint64>(4LL, kHoldBudgetBytes / frameBytes, 32LL));
}

// Сколько ждём кадр обратно от кодировщика, прежде чем считать поток
// потерянным.
//
// Три секунды — это заведомо больше любого честного кадра: самый дорогой из
// замеренных (программный H.264 на 4К) стоил 71 мс, а сторож должен срабатывать
// только на том, что кадром уже не является. Причина, по которой он вообще
// нужен: обёртка FFmpeg над Media Foundation ждёт события своего MFT
// БЛОКИРУЮЩИМ вызовом без таймаута (IMFMediaEventGenerator::GetEvent), и если
// аппаратный кодировщик перестал их присылать, поток стоит там навсегда.
// Отменить этот вызов нельзя ни средствами FFmpeg, ни средствами Windows.
static const qint64 kEncodeDeadlineMs = 3000;

// Остановить поток, но не ценой зависания программы.
//
// Обычный quit()+wait() исходит из того, что поток рано или поздно вернётся в
// свой цикл событий. Для медиапотоков это неправда: вызов, вставший внутри
// драйвера, не вернётся никогда, и безусловное ожидание означало бы, что
// программу нельзя даже закрыть. Не уложившийся в срок поток отвязывается от
// нас и доживает вместе с процессом — уронить его нечем, а деструктор QThread
// на живом потоке роняет уже нас.
static void stopThread(QThread*& t, int ms) {
    if (!t) return;
    t->quit();
    if (!t->wait(ms)) {
        qWarning() << "VideoEngine: поток" << t->objectName()
                   << "не остановился за" << ms << "мс — оставляем его процессу";
        t->setParent(nullptr);
    }
    t = nullptr;
}

// Ступени качества демонстрации — множители пресетного битрейта.
//
// Ступени дискретные, а не плавная регулировка, и вот почему: сменить битрейт
// у открытого кодировщика нельзя, его надо переоткрыть, а переоткрытие стоит
// опорного кадра — то есть всплеска в том самом сокете, который мы пытаемся
// разгрузить. Плавный регулятор устраивал бы такой всплеск каждые несколько
// секунд. Ступени с шагом около 30 % переключаются редко.
//
// Нижних ступеней две добавлено позже, и вот зачем. Пока потолок битрейта
// считался из пресета (до 3.5 Мбит/с), четверти от него хватало с запасом. Но
// потолок можно поднять руками до 80 Мбит/с, и тогда четверть — это 20: канал,
// который не тянет и столько, оставался бы в заторе навсегда.
static const double kScreenRateLevels[] = { 1.0, 0.7, 0.5, 0.35, 0.25, 0.17, 0.12 };
// Ниже этого битрейта не опускаемся, какая бы ни была ступень: дальше картинка
// экрана перестаёт читаться, и смысла в ней уже нет.
static const int kScreenRateFloor = 400000;
static const int kScreenRateLevelCount =
    int(sizeof(kScreenRateLevels) / sizeof(kScreenRateLevels[0]));

// Имена кодеков — определения ниже, рядом с лестницами.
static QString codecName(int proto);
static QString stepCodecName(bool screen, int step);

VideoEngine::VideoEngine(SignalingClient* conf, MediaSettings* settings,
                         ScreenSources* sources, AudioEngine* audio,
                         MediaStats* stats, E2eCipher* cipher, QObject* parent)
    : QObject(parent), m_conf(conf), m_settings(settings), m_sources(sources),
      m_audio(audio), m_stats(stats), m_cipher(cipher)
{
    connect(conf, &SignalingClient::binaryFrame,       this, &VideoEngine::onBinaryFrame);
    connect(conf, &SignalingClient::joinOk,            this, &VideoEngine::onJoinOk);
    // Кадры видео идут из транспорта прямо на потоки декодирования, минуя нас:
    // тяжёлый декод не должен стоять в очереди GUI-потока. Обратно приезжает
    // готовый QVideoFrame — его рисует уже этот поток, иначе нельзя.
    m_recvThread = new QThread(this);
    m_recvThread->setObjectName("video-decode");
    m_scrRecvThread = new QThread(this);
    m_scrRecvThread->setObjectName("screen-decode");
    m_recv = new VideoRecvWorker(Proto::VIDEO_CODED, Proto::VIDEO_JPEG, cipher);
    m_scrRecv = new VideoRecvWorker(Proto::SCREEN_CODED, Proto::SCREEN_JPEG, cipher);
    m_recv->moveToThread(m_recvThread);
    m_scrRecv->moveToThread(m_scrRecvThread);
    connect(m_recvThread, &QThread::finished, m_recv, &QObject::deleteLater);
    connect(m_scrRecvThread, &QThread::finished, m_scrRecv, &QObject::deleteLater);

    SignalingLink* link = conf->mediaLink();
    // Кадр из транспорта -> поток декодирования, но НЕ напрямую сигналом.
    //
    // Прямое соединение сигнал-слот здесь было единственной причиной, по
    // которой приём мог отстать навсегда: очередь событий Qt ничем не
    // ограничена, и кадры, которые декодер не успевает разбирать, копились в
    // ней без счёта. Виднее всего это на кодеке потяжелее: переключаешь
    // демонстрацию с AV1 обратно на HEVC, а зритель ещё полминуты досматривает
    // AV1 — очередь-то никуда не делась.
    //
    // Разобрать очередь задним числом нельзя, но можно знать, сколько в ней
    // лежит, и объявить лежащее мусором: offer() считает кадры и выдаёт номер
    // поколения, а сброс — ручной или авто по отставанию — меняет номер, и
    // всё, что стояло в очереди, отсеивается недекодированным.
    //
    // Заодно расходятся полосы: раньше оба воркера получали все кадры и
    // отбрасывали чужие сами, то есть каждый кадр демонстрации будил ещё и
    // поток камеры.
    connect(link, &SignalingLink::videoFrame, this, [this](const QByteArray& d) {
        const quint8 type = d.isEmpty() ? 0 : quint8(d[0]);
        const bool screen = (type == Proto::SCREEN_CODED || type == Proto::SCREEN_JPEG);
        VideoRecvWorker* w = screen ? m_scrRecv : m_recv;
        // Метка прихода едет с кадром: по ней воркер узнает, сколько кадр
        // пролежал в очереди, — это и есть отставание приёма.
        const quint32 gen = w->offer();
        const qint64 at = QDateTime::currentMSecsSinceEpoch();
        QMetaObject::invokeMethod(w, [w, d, gen, at] { w->onFrame(d, gen, at); },
                                  Qt::QueuedConnection);
    }, Qt::DirectConnection);
    connect(m_recv, &VideoRecvWorker::frameReady, this,
            [this](quint32 sender, const QVideoFrame& vf, qint64 ts) {
                onDecoded(m_peers, sender, vf, ts, false);
            });
    connect(m_scrRecv, &VideoRecvWorker::frameReady, this,
            [this](quint32 sender, const QVideoFrame& vf, qint64 ts) {
                onDecoded(m_screenPeers, sender, vf, ts, true);
            });
    // Ограничитель частоты просьб об опорном кадре живёт здесь, а не в
    // воркерах: он свой на каждую полосу, но отправляет-то их один транспорт.
    connect(m_recv, &VideoRecvWorker::keyframeNeeded, this, &VideoEngine::requestKeyframe);
    connect(m_scrRecv, &VideoRecvWorker::keyframeNeeded, this, &VideoEngine::requestKeyframe);
    // Воркер выбросил свою очередь по отставанию — наша часть уборки и тост.
    connect(m_recv, &VideoRecvWorker::autoReset, this,
            [this](int lag) { onAutoReset(false, lag); });
    connect(m_scrRecv, &VideoRecvWorker::autoReset, this,
            [this](int lag) { onAutoReset(true, lag); });
    // Сколько стоит разбор чужого кадра и чем мы его разбираем — в «Диагностику».
    connect(m_recv, &VideoRecvWorker::frameDecoded, this,
            [this](qint64 us) { m_stats->noteDecodeTime(false, us); });
    connect(m_scrRecv, &VideoRecvWorker::frameDecoded, this,
            [this](qint64 us) { m_stats->noteDecodeTime(true, us); });
    connect(m_recv, &VideoRecvWorker::decoderOpened, this,
            [this](int c, int w, int h, bool hw) { noteDecoderOpened(false, c, w, h, hw); });
    connect(m_scrRecv, &VideoRecvWorker::decoderOpened, this,
            [this](int c, int w, int h, bool hw) { noteDecoderOpened(true, c, w, h, hw); });
    // Не поняли чужой кодек — говорим об этом вслух: сервер разошлёт жалобу
    // всем, и вещающий сам вернётся на понятный всем H.264.
    connect(m_recv, &VideoRecvWorker::codecUnsupported, this,
            [this](quint8 c) { complainCodec(Proto::VIDEO_CODED, c); });
    connect(m_scrRecv, &VideoRecvWorker::codecUnsupported, this,
            [this](quint8 c) { complainCodec(Proto::SCREEN_CODED, c); });
    connect(m_recv, &VideoRecvWorker::awaitKeyChanged, this,
            [this](quint32 sender, bool awaiting) { m_peers[sender].awaitKey = awaiting; });
    connect(m_scrRecv, &VideoRecvWorker::awaitKeyChanged, this,
            [this](quint32 sender, bool awaiting) { m_screenPeers[sender].awaitKey = awaiting; });
    // «Замок» участника один на все его полосы: сводим сюда голос и картинку.
    connect(m_recv, &VideoRecvWorker::peerLocked, this,
            [this](qint64 id, bool locked) { noteLocked(id, locked, false); });
    connect(m_scrRecv, &VideoRecvWorker::peerLocked, this,
            [this](qint64 id, bool locked) { noteLocked(id, locked, false); });
    if (audio)
        connect(audio, &AudioEngine::peerLocked, this,
                [this](qint64 id, bool locked) { noteLocked(id, locked, true); });
    m_recvThread->start();
    m_scrRecvThread->start();
    QMetaObject::invokeMethod(m_recv, &VideoRecvWorker::init, Qt::QueuedConnection);
    QMetaObject::invokeMethod(m_scrRecv, &VideoRecvWorker::init, Qt::QueuedConnection);

    connect(conf, &SignalingClient::participantLeft,   this, &VideoEngine::onParticipantLeft);
    connect(conf, &SignalingClient::left,              this, &VideoEngine::onLeft);

    // Отправка: захват идёт, пока мы в эфире и камера включена.
    connect(conf, &SignalingClient::phaseChanged,      this, &VideoEngine::onPhase);
    connect(conf, &SignalingClient::localStateChanged, this, &VideoEngine::onLocalState);
    // Новичок в комнате не должен ждать опорный кадр до 3 с (§4.2).
    connect(conf, &SignalingClient::participantJoined, this,
            [this](qint64) { forceKeyframeAll(); });
    // Приём: какие полосы просить у сервера, решают настройки; мы — посредник,
    // потому что только у нас в руках и настройки, и соединение.
    auto pushRecv = [this] {
        m_conf->setRecvLanes(m_settings->recvCameras(), m_settings->recvScreens());
    };
    connect(settings, &MediaSettings::recvCamerasChanged, this, pushRecv);
    connect(settings, &MediaSettings::recvScreensChanged, this, pushRecv);
    pushRecv();
    connect(conf, &SignalingClient::recvChanged,   this, &VideoEngine::onRecvChanged);
    connect(conf, &SignalingClient::demandChanged, this, &VideoEngine::onDemandChanged);
    // Смена камеры или пресета качества — перезапуск захвата на лету.
    connect(settings, &MediaSettings::camIdChanged,      this, &VideoEngine::restartCapture);
    connect(settings, &MediaSettings::camQualityChanged, this, &VideoEngine::restartCapture);
    // Разрешение и частота демонстрации: битрейт зашит в открытый энкодер,
    // поэтому мало поменять пресет — полосу надо перезапустить.
    connect(settings, &MediaSettings::screenResChanged,
            this, &VideoEngine::restartScreenCapture);
    connect(settings, &MediaSettings::screenFpsChanged,
            this, &VideoEngine::restartScreenCapture);
    // Битрейт — не повод перезапускать захват: он не влияет ни на то, что мы
    // снимаем, ни на размер кадра. Достаточно уронить кодировщик, он откроется
    // на следующем кадре уже с новым потолком. Иначе смена настройки ждала бы
    // выдержку переоткрытия (4 с) и выглядела бы как «не сработало».
    connect(settings, &MediaSettings::screenBitrateChanged, this, [this] {
        resetScreenRate();             // новый потолок — снова с полного качества
        if (m_scrWorker)
            QMetaObject::invokeMethod(m_scrWorker, "reset", Qt::QueuedConnection);
    });
    // А вот курсор — просто флаг для воркера: перезапускать поток незачем.
    connect(settings, &MediaSettings::screenCursorChanged,
            this, &VideoEngine::applyCursorSetting);
    // Слот демонстрации закрепил сервер (§4.3) — только после этого снимаем.
    connect(conf, &SignalingClient::screenChanged, this, &VideoEngine::onScreenSlotChanged);
    // Поток не лезет в канал кому-то из получателей — сервер говорит об этом
    // нам, потому что сделать поток уже можем только мы.
    connect(conf, &SignalingClient::remoteCongestion, this, &VideoEngine::onRemoteCongestion);

    // Кодирование живёт вне GUI-потока: тяжёлые sws_scale + encode на нём
    // запинали бы отрисовку (при перетаскивании окна — особенно заметно).
    // Потоков ДВА, по одному на полосу: у каждой свой энкодер (он держит
    // состояние потока кадров), и, главное, кадр камеры не должен стоять в
    // очереди за кадром экрана — иначе он приезжает получателю просроченным.
    m_encThread = new QThread(this);
    m_encThread->setObjectName("video-encode");
    m_scrThread = new QThread(this);
    m_scrThread->setObjectName("screen-encode");
    m_worker = new VideoSendWorker(Proto::VIDEO_CODED, cipher);   // без parent: свой поток
    m_scrWorker = new VideoSendWorker(Proto::SCREEN_CODED, cipher);
    m_worker->moveToThread(m_encThread);
    m_scrWorker->moveToThread(m_scrThread);
    wireSendWorker(false);
    wireSendWorker(true);
    // Занятость воркеров движок спрашивает напрямую (VideoSendWorker::busy) —
    // сигнала об освобождении больше нет, см. комментарий там.
    m_encThread->start();
    m_scrThread->start();

    // Захват экрана — на СВОЁМ потоке, а не на потоке кодирования.
    //
    // Соседство с кодировщиком было тихой миной. Аппаратный кодировщик умеет
    // встать внутри драйвера намертво (обёртка Media Foundation ждёт события
    // своего MFT блокирующим вызовом без таймаута), и тогда на этом потоке
    // перестаёт исполняться ВСЁ — в том числе остановка захвата. А её ждал
    // GUI-поток блокирующим вызовом, то есть одна заминка в драйвере
    // оборачивалась намертво зависшей программой, которую не закрыть.
    // Теперь эти работы не связаны ничем: кодировщик может встать, захват при
    // этом останавливается как ни в чём не бывало.
    //
    // Объект создаётся здесь, а живёт там: апартамент COM переехать не может
    // (он свойство потока), поэтому его поднимает init() уже на месте.
    m_capThread = new QThread(this);
    m_capThread->setObjectName("screen-capture");
    m_scrCapture = new ScreenCapturer;          // без parent: переезжает на свой поток
    m_scrCapture->moveToThread(m_capThread);
    connect(m_capThread, &QThread::finished, m_scrCapture, &QObject::deleteLater);
    m_capThread->start();
    QMetaObject::invokeMethod(m_scrCapture, &ScreenCapturer::init, Qt::QueuedConnection);

    // Кадр захвата -> GUI-поток (там превью и пейсер), с тем же фильтром перед
    // очередью, что и на приёме (см. подписку на videoFrame выше). Само
    // соединение ПРЯМОЕ: решение «класть или не класть» обязано приниматься на
    // потоке пула WGC, до того как кадр займёт место в очереди GUI. Кадр 4К
    // весит 12 МБ, и десяток таких в очереди — это не только задержка, но и
    // память.
    connect(m_scrCapture, &ScreenCapturer::frameReady, this,
            [this](const QVideoFrame& f) {
                if (!m_capBuffered.load(std::memory_order_relaxed)
                    && m_capInFlight.load(std::memory_order_acquire) > 0)
                    return;                          // предыдущий ещё не разобран
                m_capInFlight.fetch_add(1, std::memory_order_release);
                const quint32 gen = m_capGeneration.load(std::memory_order_acquire);
                QMetaObject::invokeMethod(this, [this, f, gen] {
                    m_capInFlight.fetch_sub(1, std::memory_order_release);
                    // Сброс случился, пока кадр стоял в очереди, — он мусор.
                    if (gen != m_capGeneration.load(std::memory_order_acquire)) return;
                    onScreenCapFrame(f);
                }, Qt::QueuedConnection);
            }, Qt::DirectConnection);
    connect(m_scrCapture, &ScreenCapturer::failed, this,
            [this](const QString& text) { failScreen(text); }, Qt::QueuedConnection);
    connect(m_scrCapture, &ScreenCapturer::suspendedChanged,
            this, &VideoEngine::onScreenSuspended, Qt::QueuedConnection);

    // Досылка последнего кадра, когда экран неподвижен (см. onScreenRepeat).
    m_scrRepeatTimer = new QTimer(this);
    connect(m_scrRepeatTimer, &QTimer::timeout, this, &VideoEngine::onScreenRepeat);

    // Кодек: выбор человека и ступень лестницы — воркерам до первого кадра.
    connect(settings, &MediaSettings::screenCodecChanged, this, &VideoEngine::applyCodecChoice);
    connect(settings, &MediaSettings::camCodecChanged, this, &VideoEngine::applyCodecChoice);
    applyCodecSteps();
    applyCodecChoice();

    // Буфер захвата и порог авто-сброса приёма (см. applyBufferSettings).
    connect(settings, &MediaSettings::rxAutoResetMsChanged, this, &VideoEngine::applyBufferSettings);
    connect(settings, &MediaSettings::txBufferChanged, this, &VideoEngine::applyBufferSettings);
    applyBufferSettings();

    // Сторож замёрзших плиток: раз в секунду проверяем, у кого кадры иссякли.
    // Работает всегда — вне конференции m_peers пуст, обход бесплатен.
    m_staleTimer = new QTimer(this);
    m_staleTimer->setInterval(1000);
    connect(m_staleTimer, &QTimer::timeout, this, &VideoEngine::sweepStale);
    m_staleTimer->start();

    // Отложенная просьба об опорном кадре — своя на полосу (см. requestKeyframe).
    m_keyReqCam.timer = new QTimer(this);
    m_keyReqCam.timer->setSingleShot(true);
    connect(m_keyReqCam.timer, &QTimer::timeout, this,
            [this] { requestKeyframe(Proto::VIDEO_CODED); });
    m_keyReqScr.timer = new QTimer(this);
    m_keyReqScr.timer->setSingleShot(true);
    connect(m_keyReqScr.timer, &QTimer::timeout, this,
            [this] { requestKeyframe(Proto::SCREEN_CODED); });

    // Насос придержанных кадров (синхронизация губ). Работает только когда
    // есть что придерживать — в тишине не тикает.
    m_holdTimer = new QTimer(this);
    m_holdTimer->setInterval(15);
    connect(m_holdTimer, &QTimer::timeout, this, &VideoEngine::drainHeld);

    // Самопроверка кодировщиков — сразу на старте, не дожидаясь, пока человек
    // откроет настройки (а он их не откроет: список кодеков спрятан за
    // режимом разработчика).
    //
    // Она нужна не списку, а человеку. Кодировщик, которого нет, обнаруживал
    // себя в худший момент: посреди разговора, при нажатии на кнопку камеры, и
    // ничем себя не выдавал — камера «включена», картинки нет. Проба стоит
    // около полусекунды на потоке пула один раз за запуск; это дешевле одного
    // такого разговора.
    //
    // Отложена на возврат в цикл событий: конструктор ещё идёт, а проба
    // публикует результат сигналом.
    QTimer::singleShot(0, this, [this] { probeCodecs(); });
}

VideoEngine::~VideoEngine() {
    m_codecProbePartial = false;       // не заводить пробу кодеков на выходе
    // Кадр захвата приходит ПРЯМЫМ соединением с потока пула WGC и кладёт себе
    // задачу в очередь GUI-потока. Пока остановки захвата ждали блокирующим
    // вызовом, к этому моменту таких кадров уже не бывало; теперь не ждём —
    // значит рвём связь сами, до того как разбирать себя на части.
    if (m_scrCapture) disconnect(m_scrCapture, nullptr, this, nullptr);
    stopCapture();
    stopScreenCapture();
    // Всё, что живёт на чужих потоках, там же и разрушается — по finished ->
    // deleteLater. Блокирующих вызовов здесь больше НЕТ ни одного, и это
    // главное: любой из них был ниткой, за которую зависший драйвер мог
    // утащить закрытие программы. Порядок сохраняется сам: очередь потока
    // разбирается по очереди, и shutdown встанет в неё раньше выхода.
    QMetaObject::invokeMethod(m_recv, &VideoRecvWorker::shutdown, Qt::QueuedConnection);
    QMetaObject::invokeMethod(m_scrRecv, &VideoRecvWorker::shutdown, Qt::QueuedConnection);
    stopThread(m_capThread, 2000);     // finished -> deleteLater захватчика
    stopThread(m_encThread, 2000);     // finished -> deleteLater воркеров
    stopThread(m_scrThread, 2000);
    stopThread(m_recvThread, 2000);
    stopThread(m_scrRecvThread, 2000);
    m_scrCapture = nullptr;
    m_worker = nullptr;
    m_scrWorker = nullptr;
    m_peers.clear();
    m_screenPeers.clear();
}

// ---------- связь с плитками ----------

QVideoSink* VideoEngine::Peer::target() const {
    return pipSink ? pipSink.data() : sink;
}

// Плитка родилась. Если декодер жив и поток за время пересадки не рвался —
// просто переставляем приёмник: ни чёрного кадра, ни лишнего KEYFRAME_REQ.
// Состояние «картинка идёт» новая плитка спрашивает сама (isLive), потому что
// videoChanged сообщает только переход.
int VideoEngine::attach(qint64 id, QVideoSink* sink) {
    Peer& p = m_peers[quint32(id)];    // operator[] создаст пустого
    p.sink = sink;
    p.token = ++m_attachSeq;
    // Поток отправителя прерван — не оставляем на плитке застывший кадр.
    // Опорный кадр попросит воркер: только он знает, годен ли ещё декодер.
    if (p.awaitKey) p.active = false;
    tellWanted(false, quint32(id), true);
    return p.token;
}

// Кому сейчас нужны кадры. Воркер по этому же вызову решает, просить ли
// опорный кадр: у него состояние декодера, у нас — только плитки.
void VideoEngine::tellWanted(bool screen, quint32 sender, bool wanted) {
    VideoRecvWorker* w = screen ? m_scrRecv : m_recv;
    QMetaObject::invokeMethod(w, [w, sender, wanted] { w->setWanted(sender, wanted); },
                              Qt::QueuedConnection);
}

// Декодер НЕ трогаем: плитку могло пересоздать на ровном месте (любое
// изменение списка участников в QML пересобирает делегаты), и выбрасывать
// состояние потока ради этого — значит гарантированно моргнуть картинкой.
// Кадры без плитки дропает воркер, он же поднимет awaitKey и добьёт декодер
// осиротевшего пира, если плитка так и не вернётся.
void VideoEngine::detach(qint64 id, int token) {
    auto it = m_peers.find(quint32(id));
    if (it == m_peers.end()) return;
    if (token != it->token) return;    // привязку уже перехватила новая плитка
    it->sink = nullptr;
    it->token = 0;
    // Участник вынесен в отдельное окно — кадры по-прежнему нужны, и
    // придержанное ещё есть куда рисовать.
    if (it->pipSink) return;
    it->holdQ.clear();                 // рисовать больше некуда
    tellWanted(false, quint32(id), false);
}

bool VideoEngine::isLive(qint64 id) const {
    const auto it = m_peers.constFind(quint32(id));
    return it != m_peers.constEnd() && it->active;
}

bool VideoEngine::isScreenLive(qint64 id) const {
    const auto it = m_screenPeers.constFind(quint32(id));
    return it != m_screenPeers.constEnd() && it->active;
}

bool VideoEngine::isLocked(qint64 id) const {
    return m_lockedAudio.contains(id) || m_lockedVideo.contains(id);
}

// Заперт участник или нет — вопрос про человека, а не про полосу: сигнал
// наружу уходит, только когда меняется общий ответ.
void VideoEngine::noteLocked(qint64 id, bool locked, bool fromAudio) {
    QSet<qint64>& set = fromAudio ? m_lockedAudio : m_lockedVideo;
    const bool was = isLocked(id);
    if (locked) set.insert(id);
    else        set.remove(id);
    const bool now = isLocked(id);
    if (was != now) emit lockedChanged(id, now);
}

int VideoEngine::attachPreview(QVideoSink* sink) {
    m_preview = sink;
    m_previewToken = ++m_attachSeq;
    return m_previewToken;
}

void VideoEngine::detachPreview(int token) {
    if (token != m_previewToken) return;   // превью уже перехватила новая плитка
    m_preview = nullptr;
    m_previewToken = 0;
}

// Предпросмотр в настройках. Сам факт привязки — и есть просьба «снимай»:
// отдельного выключателя нет намеренно, иначе QML мог бы забыть его погасить
// и оставить камеру включённой (с горящим светодиодом) после закрытия окна.
int VideoEngine::attachPreviewExtra(QVideoSink* sink) {
    m_previewExtra = sink;
    m_previewExtraToken = ++m_attachSeq;
    updateCapture();
    return m_previewExtraToken;
}

void VideoEngine::detachPreviewExtra(int token) {
    if (token != m_previewExtraToken) return;
    m_previewExtra.clear();
    m_previewExtraToken = 0;
    updateCapture();               // камера гаснет, если тумблер выключен
}

// Сцена демонстрации — та же механика, только полоса другая.
int VideoEngine::attachScreen(qint64 id, QVideoSink* sink) {
    Peer& p = m_screenPeers[quint32(id)];
    p.sink = sink;
    p.token = ++m_attachSeq;
    if (p.awaitKey) p.active = false;  // см. attach()
    tellWanted(true, quint32(id), true);
    return p.token;
}

void VideoEngine::detachScreen(qint64 id, int token) {
    auto it = m_screenPeers.find(quint32(id));
    if (it == m_screenPeers.end()) return;
    if (token != it->token) return;
    it->sink = nullptr;
    it->token = 0;
    if (it->pipSink) return;           // см. detach: демонстрация в отдельном окне
    // Придержанное — в мусор, как и у камеры (см. detach). Без этой строки
    // кадры оставались висеть после того, как сцену свернули: рисовать их уже
    // некуда, а держат они больше всех — до 64 МБ на участника.
    it->holdQ.clear();
    tellWanted(true, quint32(id), false);
}

// Окно «картинка в картинке». Поток не перезапускается: тот же декодер, те же
// кадры — меняется только то, куда их рисовать. Если поток в этот момент
// прерван и ждёт опорного кадра, окно честно начнёт с заглушки (см. attach).
int VideoEngine::attachPip(qint64 id, bool screen, QVideoSink* sink) {
    Peer& p = (screen ? m_screenPeers : m_peers)[quint32(id)];
    p.pipSink = sink;
    p.pipToken = ++m_attachSeq;
    if (p.awaitKey) p.active = false;
    tellWanted(screen, quint32(id), true);
    return p.pipToken;
}

// Окно закрыли — кадры возвращаются плитке, если она есть. Плитки может и не
// быть (участник на другой странице сетки): тогда кадры больше не нужны, и
// воркер, как при уходе плитки, перестанет их декодировать.
void VideoEngine::detachPip(qint64 id, bool screen, int token) {
    QHash<quint32, Peer>& peers = screen ? m_screenPeers : m_peers;
    auto it = peers.find(quint32(id));
    if (it == peers.end()) return;
    if (token != it->pipToken) return;
    it->pipSink.clear();
    it->pipToken = 0;
    if (it->sink) return;
    it->holdQ.clear();
    tellWanted(screen, quint32(id), false);
}

int VideoEngine::attachScreenPreview(QVideoSink* sink) {
    m_scrPreview = sink;
    m_scrPreviewToken = ++m_attachSeq;
    return m_scrPreviewToken;
}

void VideoEngine::detachScreenPreview(int token) {
    if (token != m_scrPreviewToken) return;
    m_scrPreview = nullptr;
    m_scrPreviewToken = 0;
}

// ---------- жизненный цикл ----------

// Мягкий сброс: всё декодированное состояние — в мусор, а вот привязки
// плиток НЕ трогаем. Repeater пересоздаёт плитки сам (модель участников
// меняется), и гонка «кто раньше — наш сброс или attach новой плитки»
// нам не грозит: sink переживает сброс.
void VideoEngine::resetPeers() {
    // Декодеры сбрасывают воркеры у себя; привязки плиток при этом целы, и
    // сразу после сброса они попросят опорный кадр заново.
    QMetaObject::invokeMethod(m_recv, &VideoRecvWorker::reset, Qt::QueuedConnection);
    QMetaObject::invokeMethod(m_scrRecv, &VideoRecvWorker::reset, Qt::QueuedConnection);
    for (auto it = m_peers.begin(); it != m_peers.end(); ++it) {
        Peer& p = it.value();
        p.awaitKey = true;
        p.holdQ.clear();               // придержанное относится к прошлой сессии
        if (p.active) {
            p.active = false;
            emit videoChanged(qint64(it.key()), false);
        }
        if (p.target()) tellWanted(false, it.key(), true);   // сброс стёр и «нужен»
    }
    for (auto it = m_screenPeers.begin(); it != m_screenPeers.end(); ++it) {
        Peer& p = it.value();
        p.awaitKey = true;
        // Кадры прошлой сессии несут метки прошлой шкалы: после реконнекта их
        // lead выходит отрицательным, и они выплеснулись бы на сцену все разом
        // — приветом из прошлого поверх начавшейся заново демонстрации.
        p.holdQ.clear();
        if (p.active) {
            p.active = false;
            emit screenVideoChanged(qint64(it.key()), false);
        }
        if (p.target()) tellWanted(true, it.key(), true);
    }
    m_stats->noteRxOff(false);
    m_stats->noteRxOff(true);
}

// Каждый join_ok — в т.ч. РЕКОННЕКТ: декодеры отстали от потока навсегда,
// а у анонимов ещё и id новые. Свежие keyframe попросят attach'и плиток.
// Пирам после нашего обрыва тоже нужен опорный кадр — шлём без просьбы.
void VideoEngine::onJoinOk() {
    resetPeers();
    m_keyNext = true;
    m_scrKeyNext = true;
    // Новая комната — новые участники: спуск по лестнице был нужен ТАМ, из-за
    // конкретного человека с конкретным браузером. Здесь его может не быть
    // вовсе, поэтому начинаем сверху заново. Хуже от этого никому: если новый
    // состав тоже не поймёт, он скажет об этом первым же кадром.
    if (m_scrStep || m_camStep) {
        m_scrStep = m_camStep = 0;
        applyCodecSteps();
    }
}

void VideoEngine::onLeft() {
    resetPeers();
    m_stats->clearRxResets();          // счёт сбросов — на одну конференцию
    m_live = false;                    // фаза осталась "live", но комнаты уже нет
    updateCapture();
    stopScreenCapture();
}

void VideoEngine::dropPeer(QHash<quint32, Peer>& peers, quint32 id, bool screen) {
    auto it = peers.find(id);
    if (it == peers.end()) return;
    if (it->active) {
        if (screen) emit screenVideoChanged(qint64(id), false);
        else        emit videoChanged(qint64(id), false);
    }
    peers.erase(it);
    VideoRecvWorker* w = screen ? m_scrRecv : m_recv;
    QMetaObject::invokeMethod(w, [w, id] { w->dropPeer(id); }, Qt::QueuedConnection);
}

// Отказались от полосы (целиком или от конкретного участника) — его картинка
// гаснет немедленно, плитка возвращается к аватарке. Вернули — сервер начнёт
// поток с опорного кадра сам, а на сервере без подписки его попросит воркер.
void VideoEngine::onRecvChanged() {
    auto apply = [this](QHash<quint32, Peer>& peers, bool screen) {
        const int lane = screen ? SignalingClient::RecvScreen : SignalingClient::RecvCamera;
        for (auto it = peers.begin(); it != peers.end(); ++it) {
            Peer& p = it.value();
            const bool wanted = m_conf->recvWanted(lane, qint64(it.key()));
            // Воркеру — тоже: сервер постарше продолжит слать, и декодировать
            // то, что мы не покажем, незачем.
            if (p.target()) tellWanted(screen, it.key(), wanted);
            if (wanted || !p.active) continue;
            p.active = false;
            p.holdQ.clear();
            if (screen) emit screenVideoChanged(qint64(it.key()), false);
            else        emit videoChanged(qint64(it.key()), false);
        }
    };
    apply(m_peers, false);
    apply(m_screenPeers, true);
}

// Полосу снова есть кому смотреть — первым кадром обязан уйти опорный: все,
// кто её ждёт, начинают с пустого места. Мимо ограничителя forceKeyframe —
// это не чья-то просьба, которую можно заспамить, а наш собственный старт.
void VideoEngine::onDemandChanged() {
    const bool cam = m_conf->demand(SignalingClient::RecvCamera);
    const bool scr = m_conf->demand(SignalingClient::RecvScreen);
    if (cam && !m_demandCam) m_keyNext = true;
    if (scr && !m_demandScr) m_scrKeyNext = true;
    m_demandCam = cam;
    m_demandScr = scr;
}

void VideoEngine::onParticipantLeft(qint64 id) {
    dropPeer(m_peers, quint32(id), false);
    dropPeer(m_screenPeers, quint32(id), true);
}

// Сторож: вещатель умер молча (вкладку убили, ноутбук уснул) — через 5 с
// прячем замороженный кадр, плитка возвращается к аватару (правило §5.4).
// Осиротевшие декодеры прибирает у себя воркер (VideoRecvWorker::sweep) —
// здесь остаётся только видимая часть: убрать с плитки застывший кадр.
void VideoEngine::sweepStale() {
    const qint64 now = QDateTime::currentMSecsSinceEpoch();
    bool anyCam = false, anyScr = false;
    for (auto it = m_peers.begin(); it != m_peers.end(); ++it) {
        Peer& p = it.value();
        if (p.active && now - p.lastFrameAt > 5000) {
            p.active = false;
            emit videoChanged(qint64(it.key()), false);
        }
        anyCam = anyCam || p.active;
    }
    // Демонстрация на «Эко» идёт 5 к/с, но и там пауза в 5 с означает обрыв.
    for (auto it = m_screenPeers.begin(); it != m_screenPeers.end(); ++it) {
        Peer& p = it.value();
        if (p.active && now - p.lastFrameAt > 5000) {
            p.active = false;
            emit screenVideoChanged(qint64(it.key()), false);
        }
        anyScr = anyScr || p.active;
    }
    // Полосу нам больше не шлют — стереть строку декодера в «Диагностике»:
    // «HEVC (аппаратный)» под пустой сценой читается как «идёт приём».
    if (!anyCam) m_stats->noteRxOff(false);
    if (!anyScr) m_stats->noteRxOff(true);

    // Заодно снимаем состояние очереди приёма. Здесь, а не сигналом с потоков
    // декодирования: числа атомарные, читаются откуда угодно, а будить
    // GUI-поток на каждый кадр ради счётчика — ровно та работа, от которой
    // весь медиапуть и уводили.
    const int queued = (m_recv ? m_recv->queued() : 0)
                     + (m_scrRecv ? m_scrRecv->queued() : 0);
    m_stats->noteRxQueue(queued,
                         m_recv ? m_recv->takeLagPeakMs() : 0,
                         m_scrRecv ? m_scrRecv->takeLagPeakMs() : 0);

    // …и здесь же — жив ли вообще тот, кто эти кадры кодирует.
    sweepEncoders();
}

// Кодировщик, который не вернул кадр.
//
// Разница между «медленно» и «никогда» здесь принципиальная, и до этого
// сторожа её было не отличить ниоткуда. Движок не отдаёт воркеру второй кадр,
// пока не вернулся первый (VideoSendWorker::busy) — это правильно, кадр в
// очереди стареет. Но если первый не вернётся вовсе, полоса замолкает
// НАВСЕГДА и выглядит это как «100 % пропусков»: кадры снимаются, считаются,
// и все до одного выбрасываются. Ни смена кодека, ни смена качества не
// помогают — они тоже едут в очередь того же вставшего потока.
//
// Лечения на месте нет: отменить зависший вызов внутри драйвера нечем.
// Поэтому единственный честный ответ — перестать иметь с этим потоком дело.
void VideoEngine::sweepEncoders() {
    const qint64 now = QDateTime::currentMSecsSinceEpoch();

    if (m_scrWorker && m_scrWorker->busy() && m_scrHandedAtMs > 0
        && now - m_scrHandedAtMs > kEncodeDeadlineMs) {
        qWarning() << "VideoEngine: кодировщик демонстрации не отвечает"
                   << (now - m_scrHandedAtMs) << "мс — полоса пересобирается";
        rebuildSendWorker(true);
        // Слот демонстрации отпускаем и говорим человеку прямым текстом.
        // Молча перезапускать показ нельзя: если дело в кодеке, он встанет
        // снова, и получится бесконечный цикл, в котором никто не виноват.
        failScreen(QStringLiteral(
            "Кодировщик демонстрации перестал отвечать — показ остановлен. "
            "Включите демонстрацию заново; если повторится, выберите в "
            "настройках другой кодек."));
    }

    if (m_worker && m_worker->busy() && m_camHandedAtMs > 0
        && now - m_camHandedAtMs > kEncodeDeadlineMs) {
        qWarning() << "VideoEngine: кодировщик камеры не отвечает"
                   << (now - m_camHandedAtMs) << "мс — полоса пересобирается";
        rebuildSendWorker(false);
        // Камеру, в отличие от демонстрации, поднимаем сразу: её кодировщик
        // программный, зависание там означает разовую беду, а не выбор
        // человека, который стоит переспросить.
        stopCapture();
        updateCapture();
        emit codecNotice(QStringLiteral(
            "Кодировщик камеры перестал отвечать — камера перезапущена."));
    }
}

// Подписать воркера полосы на всё, что ему полагается. Вынесено сюда, потому
// что делается дважды: при создании движка и при пересборке полосы.
void VideoEngine::wireSendWorker(bool screen) {
    VideoSendWorker* w = screen ? m_scrWorker : m_worker;
    QThread* t = screen ? m_scrThread : m_encThread;
    if (!w || !t) return;
    connect(t, &QThread::finished, w, &QObject::deleteLater);
    connect(this, screen ? &VideoEngine::screenFrameToEncode : &VideoEngine::frameToEncode,
            w, &VideoSendWorker::encode);
    // Готовый пакет уходит с потока кодирования ПРЯМО на поток сокета. Раньше
    // он делал крюк через GUI-поток (packetReady -> лямбда -> invokeMethod на
    // link), и каждый кадр ждал, пока интерфейс освободится, — а тот стоит на
    // синхронизации с отрисовкой. В медиапути GUI-потоку делать нечего.
    connect(w, &VideoSendWorker::packetReady,
            m_conf->mediaLink(), &SignalingLink::sendBinary);
    // …а числа для «Диагностики» — сюда: MediaStats живёт на GUI-потоке.
    connect(w, &VideoSendWorker::packetSent, this,
            [this, screen](int bytes) { m_stats->noteTxVideo(screen, bytes); });
    connect(w, &VideoSendWorker::frameEncoded, this,
            [this, screen](qint64 us) { m_stats->noteEncodeTime(screen, us); });
    // Кодировщик открылся: кодек и размер кадра — в «Диагностику». Спрашивать
    // об этом настройки нельзя: там «Авто», а кадр может быть меньше пресета,
    // если камера столько не даёт.
    connect(w, &VideoSendWorker::encoderOpened, this,
            [this, screen](int c, int width, int height, bool hw) {
                noteEncoderOpened(screen, c, width, height, hw);
            });
    // …а если не открылся ни один — это единственное место, где человек об
    // этом узнает. Текст говорит и что случилось, и что делать: своими силами
    // тут не чинится, кодировщиков просто нет в установленной программе.
    connect(w, &VideoSendWorker::encoderUnavailable, this,
            [this](bool screen) {
                qWarning() << "VideoEngine: ни один кодировщик не открылся, полоса"
                           << (screen ? "экрана" : "камеры") << "не вещает";
                emit codecNotice(
                    QStringLiteral("%1 не передаётся: на этом компьютере не открылся "
                                   "ни один видеокодировщик. Похоже, установка повреждена "
                                   "— переустановите программу.")
                        .arg(screen ? QStringLiteral("Демонстрация")
                                    : QStringLiteral("Камера")));
            });
}

// Полоса потеряна — собрать её заново на чистом потоке.
//
// Старому воркеру сначала говорим «тебя больше нет»: если драйвер однажды
// всё-таки вернётся, его пакеты не должны попасть в середину нового потока
// кадров — получатель разбирал бы их поверх несовместимого состояния. Затем
// отвязываем все его сигналы и оставляем поток жить: присоединить его нельзя
// (он в вызове, который не вернётся), а удалить QThread на живом потоке —
// значит уронить программу.
void VideoEngine::rebuildSendWorker(bool screen) {
    VideoSendWorker*& w = screen ? m_scrWorker : m_worker;
    QThread*& t = screen ? m_scrThread : m_encThread;

    if (w) {
        w->abandon();
        disconnect(w, nullptr, nullptr, nullptr);   // его сигналы — в никуда
        // …и, ОБЯЗАТЕЛЬНО, наши сигналы к нему. Первый disconnect снимает
        // только те связи, где воркер отправитель; подписка frameToEncode ->
        // encode осталась бы жить, и каждый кадр продолжал бы вставать в
        // очередь мёртвого потока. Разобрать её некому, а кадр демонстрации 4К
        // весит 12 МБ — за минуту это гигабайты в никуда. Само по себе это не
        // рассосётся: воркера удалит только выход потока, которого не будет.
        disconnect(this, nullptr, w, nullptr);
        w = nullptr;
    }
    if (t) {
        // Связь «поток закончился -> удалить воркера» НЕ трогаем: если поток
        // однажды всё-таки выйдет, пусть приберёт за собой.
        t->quit();
        t->setParent(nullptr);       // ~QObject не должен трогать живой поток
        m_lostThreads.append(t);
        qWarning() << "VideoEngine: брошено потоков кодирования:" << m_lostThreads.size();
        t = nullptr;
    }

    t = new QThread(this);
    t->setObjectName(screen ? "screen-encode" : "video-encode");
    w = new VideoSendWorker(screen ? Proto::SCREEN_CODED : Proto::VIDEO_CODED, m_cipher);
    w->moveToThread(t);
    wireSendWorker(screen);
    t->start();

    (screen ? m_scrHandedAtMs : m_camHandedAtMs) = 0;
    (screen ? m_scrKeyNext : m_keyNext) = true;   // новый кодировщик — с опорного
    // Ступень лестницы и выбор человека жили в старом воркере — новый о них
    // ещё не знает.
    applyCodecSteps();
    applyCodecChoice();
}

// ---------- приём ----------

// Просьба об опорном кадре ОДНОЙ полосы.
//
// Полоса едет в payload одним байтом — той же раскладкой, что у
// CODEC_UNSUPPORTED. Это обратно совместимо в обе стороны: веб-клиент лишний
// байт не читает и поднимет опорный кадр везде, как и раньше, а мы, получив
// просьбу без байта, поступим так же (см. onBinaryFrame).
//
// Зачем разделять. Опорный кадр демонстрации 1080p — до четверти мегабайта,
// кадр камеры — единицы килобайт. Пока просьба была общей, любая заминка у
// приёмника камеры раз в секунду вышибала из отправителя четвертьмегабайтный
// кадр экрана: канал захлёбывался, звук за ним вставал, приёмнику становилось
// хуже — и он просил снова. Петля держалась, пока демонстрацию не перезапустят.
void VideoEngine::requestKeyframe(quint8 band) {
    const bool screen = (band == Proto::SCREEN_CODED);
    KeyReq& rq = keyReq(screen);
    const qint64 now = QDateTime::currentMSecsSinceEpoch();
    const qint64 wait = 1000 - (now - rq.lastAt);
    if (wait > 0) {
        // Не чаще раза в секунду (как веб) — но и НЕ терять просьбу: плитка,
        // родившаяся сразу после чужой просьбы, иначе ждала бы опорный кадр
        // по общей каденции, то есть до трёх секунд чёрного прямоугольника.
        if (!rq.timer->isActive()) rq.timer->start(int(wait));
        return;
    }
    rq.lastAt = now;
    // codec 0, ts 0 (§5.3), полоса — в payload. Сервер разошлёт всем вещающим.
    m_conf->sendBinary(Proto::pack(Proto::KEYFRAME_REQ, 0, 0, 0,
                                   QByteArray(1, char(band))));
}

// Из транспорта сюда доезжает только служебное: кадры видео разбирают воркеры
// на своих потоках, звук — аудиопоток.
void VideoEngine::onBinaryFrame(const QByteArray& d) {
    Proto::FrameV2 f;
    if (!Proto::unpack(d, f)) return;
    if (f.type == Proto::KEYFRAME_REQ) {
        // Пустой payload — просьба от того, кто полос не различает (веб или
        // наша прошлая версия): поднимаем обе, как раньше.
        if (f.payload.isEmpty()) forceKeyframeAll();
        else                     forceKeyframe(quint8(f.payload.at(0)));
        return;
    }
    if (f.type == Proto::CODEC_UNSUPPORTED) {
        const quint8 band = f.payload.isEmpty() ? quint8(Proto::VIDEO_CODED)
                                                : quint8(f.payload.at(0));
        onCodecUnsupported(band, f.codec);
    }
}

// Кто-то из участников не понимает кодек, которым мы вещаем.
//
// Молчать нельзя: у него пусто, а мы об этом не знаем. Спускаемся на ступень
// ниже по лестнице этой полосы и говорим человеку, что и почему поменялось.
// Спуск действует до конца комнаты; в новой (onJoinOk) начинаем сверху.
//
// Проверяем, что жалуются именно на НАШ кодек. Сервер рассылает жалобу всем
// вещающим сразу, и без этой сверки чужая беда роняла бы качество и нам:
// участник без HEVC жалуется на ведущего, а понижается заодно и тот, кто и так
// шёл в H.264.
void VideoEngine::onCodecUnsupported(quint8 band, quint8 codec) {
    const bool screen = (band == Proto::SCREEN_CODED);
    // Жалоба на полосу, которой мы не вещаем, — не наша: её прислали соседу.
    if (screen ? !m_scrCapturing : !(m_live && m_camOn)) return;

    const quint8 mine = screen ? m_scrCodec : m_camCodec;
    if (!mine || mine != codec) return;          // жалуются не на нас

    int& step = screen ? m_scrStep : m_camStep;
    if (step >= 2) return;                       // ниже VP8 ступеней нет
    ++step;
    applyCodecSteps();

    emit codecNotice(QStringLiteral("%1: участник не понимает %2 — перешли на %3.")
                         .arg(screen ? QStringLiteral("Демонстрация")
                                     : QStringLiteral("Камера"),
                              codecName(codec), stepCodecName(screen, step)));
}

// Жалоба наружу: сервер разошлёт её всем, как и просьбу об опорном кадре.
// Полосу кладём в payload одним байтом — отправитель должен знать, какую
// именно менять, а поле codec занято тем кодеком, который мы не поняли.
void VideoEngine::complainCodec(quint8 band, quint8 codec) {
    m_conf->sendBinary(Proto::pack(Proto::CODEC_UNSUPPORTED, 0, codec, 0,
                                   QByteArray(1, char(band))));
    qWarning() << "VideoEngine: не понимаем кодек" << codec
               << "в полосе" << band << "— сообщили отправителю";
}

// Готовый кадр от воркера. Здесь он попадает на GUI-поток впервые — и только
// потому, что QVideoSink плитки живёт именно тут.
void VideoEngine::onDecoded(QHash<quint32, Peer>& peers, quint32 sender,
                            const QVideoFrame& vf, qint64 tsMs, bool screen) {
    Peer& p = peers[sender];
    if (!p.target()) return;           // плитка исчезла, пока кадр ехал
    // От полосы отказались, а кадр ещё ехал (или сервер подписку не понимает и
    // шлёт дальше) — не рисуем: иначе плитка ожила бы на один кадр.
    if (!m_conf->recvWanted(screen ? SignalingClient::RecvScreen
                                   : SignalingClient::RecvCamera, qint64(sender)))
        return;

    // Синхронизация со звуком: он доходит до ушей позже картинки (джиттер-буфер
    // плюс буфер звуковой карты), поэтому кадр, обогнавший свой звук,
    // придерживаем до его метки. Верхняя граница отсекает бессмыслицу
    // (сбитые часы, чужая шкала) — тогда рисуем сразу.
    //
    // Держим ОБЕ полосы, каждую по своим часам. Раньше экран не держали вовсе,
    // и рассуждение было такое: экран губами не шевелит, а на низкой частоте
    // задержка была бы заметна по курсору. Но у демонстрации есть собственный
    // звук (Proto::SCREEN_AUDIO) — фонограмма видео, звук игры, — и он идёт
    // через тот же джиттер-буфер, что голос. Картинка при этом шла напрямую,
    // и расходились они ровно так же, как губы с микрофоном: на буфер звука
    // плюс конвейер аппаратного кодировщика (два кадра, ~33 мс при 60 к/с).
    //
    // Курсору это не вредит, потому что часы демонстрации существуют только
    // пока звук демонстрации ИДЁТ. Не передаём звук экрана — screenPlayheadMs
    // вернёт 0, и кадр, как раньше, уйдёт на отрисовку немедленно.
    const qint64 ph = !m_audio ? 0
                    : screen   ? m_audio->screenPlayheadMs(sender)
                               : m_audio->playheadMs(sender);
    const qint64 lead = ph ? tsMs - ph : 0;
    if (lead > kSyncHoldMinMs && lead < kSyncHoldMaxMs) {
        m_stats->noteSyncHold(lead);      // на столько картинка ждёт свой звук
        const qint64 now = QDateTime::currentMSecsSinceEpoch();
        p.holdQ.append({ vf, tsMs, now });

        // Переполнение очереди отдаёт голову НА ОТРИСОВКУ, а не в мусор.
        //
        // Здесь была ловушка, стоившая демонстрации целиком. Очередь
        // ограничивалась числом кадров, а лишний кадр выбрасывался с головы —
        // то есть ровно тот, который вот-вот показывать. Пока удержание
        // укладывалось в ёмкость очереди, это работало; стоило ему её
        // превысить — и кадр вылетал РАНЬШЕ, чем доживал до своего звука.
        // Каждый. То есть не «часть кадров терялась», а картинка вставала
        // насовсем: на 60 к/с и 16 кадрах ёмкость — 267 мс, а буфер звука на
        // неровной сети спокойно доходит до 300–400.
        //
        // Снаружи это выглядело так: байты идут на полном битрейте, отправитель
        // не роняет ни кадра, а у зрителя частота почти нулевая и сцена через
        // пять секунд гаснет сторожем. Ровно та жалоба, с которой всё началось.
        //
        // Теперь ёмкость очереди — это ПОТОЛОК компенсации, а не обрыв: кадр,
        // не дождавшийся звука, всё равно уходит на экран, просто раньше
        // срока. Рассинхрон на десятки миллисекунд человек в худшем случае
        // заметит; пропавшую картинку он не заметить не может.
        const int cap = holdCap(vf);
        while (p.holdQ.size() > cap
               || p.holdQ.last().ts - p.holdQ.first().ts > kSyncHoldMaxMs) {
            const Held h = p.holdQ.takeFirst();
            paint(p, sender, h.frame, screen);
        }
        if (!p.holdQ.isEmpty() && !m_holdTimer->isActive()) m_holdTimer->start();
        return;
    }

    paint(p, sender, vf, screen);
}

void VideoEngine::paint(Peer& p, quint32 sender, const QVideoFrame& vf, bool screen) {
    // Одно место отрисовки: окно «картинки в картинке», если участник вынесен,
    // иначе плитка. Второй копии кадра нет нигде.
    QVideoSink* const target = p.target();
    if (!target) return;
    target->setVideoFrame(vf);
    m_stats->noteRxFrame(sender);

    p.lastFrameAt = QDateTime::currentMSecsSinceEpoch();
    if (!p.active) {
        p.active = true;
        if (screen) emit screenVideoChanged(qint64(sender), true);
        else        emit videoChanged(qint64(sender), true);  // «показывай видео»
    }
}

// Отдаём придержанные кадры, как только звук до них дотянулся. Обе полосы —
// каждая по своим часам: у голоса свой джиттер-буфер, у звука демонстрации
// свой, и их запасы не совпадают.
void VideoEngine::drainHeld() {
    bool anyLeft = false;
    const qint64 now = QDateTime::currentMSecsSinceEpoch();
    const auto drain = [this, now, &anyLeft](QHash<quint32, Peer>& peers, bool screen) {
        for (auto it = peers.begin(); it != peers.end(); ++it) {
            Peer& p = it.value();
            while (!p.holdQ.isEmpty()) {
                const qint64 ph = !m_audio ? 0
                                : screen   ? m_audio->screenPlayheadMs(it.key())
                                           : m_audio->playheadMs(it.key());
                // Звук пропал (мик выключили, звук экрана отключили) — держать
                // больше не за что: ph == 0 обнуляет lead, и кадр уходит.
                const qint64 lead = ph ? p.holdQ.first().ts - ph : 0;
                // Клапан на случай замерших часов звука: отправитель залип, а
                // пакеты его прошлой секунды всё ещё подпирают playhead — и
                // кадр ждёт события, которого уже не будет. Ждать дольше
                // верхней границы удержания незачем ни при каких обстоятельствах.
                if (lead > kSyncHoldMinMs
                    && now - p.holdQ.first().at < kSyncHoldMaxMs) break;
                const Held h = p.holdQ.takeFirst();
                paint(p, it.key(), h.frame, screen);
            }
            if (!p.holdQ.isEmpty()) anyLeft = true;
        }
    };
    drain(m_peers, false);
    drain(m_screenPeers, true);
    if (!anyLeft) m_holdTimer->stop();
}

// ---------- отправка ----------

void VideoEngine::onPhase() {
    m_live = (m_conf->phase() == "live");
    updateCapture();
}

void VideoEngine::onLocalState(bool /*mic*/, bool cam) {
    m_camOn = cam;
    updateCapture();
}

// Захват идёт <=> мы в эфире И камера включена — ИЛИ открыт предпросмотр в
// настройках. Все дороги ведут сюда. Разница между этими двумя случаями одна,
// но важная: предпросмотр никуда не отправляет (см. onCamFrame).
void VideoEngine::updateCapture() {
    const bool want = (m_live && m_camOn) || m_previewExtra != nullptr;
    if (want && !m_camera)       startCapture();
    else if (!want && m_camera)  stopCapture();
}

void VideoEngine::restartCapture() {
    if (!m_camera) return;         // не снимаем — новые настройки подхватит старт
    stopCapture();
    updateCapture();
}

void VideoEngine::startCapture() {
    const QCameraDevice dev = m_settings->camera();
    if (dev.isNull()) { qWarning() << "VideoEngine: камера не найдена"; return; }

    const MediaSettings::CamPreset q = m_settings->camPreset();

    // Формат камеры: ближайший к пресету по площади кадра; формат, не дотянувший
    // по fps, штрафуется — пусть лучше будет чуть крупнее, но плавно.
    QCameraFormat best;
    qint64 bestScore = -1;
    for (const QCameraFormat& f : dev.videoFormats()) {
        const QSize r = f.resolution();
        qint64 score = qAbs(qint64(r.width()) * r.height() - qint64(q.width) * q.height);
        if (f.maxFrameRate() > 0 && f.maxFrameRate() < q.fps) score += 4000000;
        if (bestScore < 0 || score < bestScore) { bestScore = score; best = f; }
    }

    m_camera = new QCamera(dev, this);
    if (!best.isNull()) m_camera->setCameraFormat(best);
    m_session = new QMediaCaptureSession(this);
    m_capSink = new QVideoSink(this);
    m_session->setCamera(m_camera);
    m_session->setVideoSink(m_capSink);
    connect(m_capSink, &QVideoSink::videoFrameChanged, this, &VideoEngine::onCamFrame);
    connect(m_camera, &QCamera::errorOccurred, this,
            [](QCamera::Error e, const QString& s) {
                if (e != QCamera::NoError) qWarning() << "VideoEngine: камера:" << s;
            });

    m_keyNext = true;              // первый кадр нового захвата — опорный
    m_nextDueMs = 0;               // первый кадр нового захвата — сразу
    m_camera->start();
}

void VideoEngine::stopCapture() {
    if (m_camera) {
        m_camera->stop();
        m_camera->deleteLater();  m_camera = nullptr;
        m_session->deleteLater(); m_session = nullptr;
        m_capSink->deleteLater(); m_capSink = nullptr;
    }
    // Энкодер и sws живут на кодирующем потоке — сброс тоже там (queued).
    if (m_worker) QMetaObject::invokeMethod(m_worker, "reset", Qt::QueuedConnection);
    m_keyNext = true;
    m_camHandedAtMs = 0;
    m_camEncoderId.clear();
    if (m_preview) m_preview->setVideoFrame(QVideoFrame());   // стереть стоп-кадр
    if (m_previewExtra) m_previewExtra->setVideoFrame(QVideoFrame());
    setPreviewActive(false);
    m_stats->noteTxOff(false);
}

void VideoEngine::setPreviewActive(bool on) {
    if (m_previewActive == on) return;
    m_previewActive = on;
    emit previewActiveChanged();
}

// Нас попросили прислать опорный кадр (KEYFRAME_REQ, новичок, реконнект).
// Rate-limit 500 мс на полосу — как у веба: спам запросов не роняет битрейт.
void VideoEngine::forceKeyframe(quint8 band) {
    const bool screen = (band == Proto::SCREEN_CODED);
    // Полосой не вещаем — и поднимать нечего.
    if (screen ? !m_scrCapturing : !m_camera) return;
    const qint64 now = QDateTime::currentMSecsSinceEpoch();
    qint64& last = screen ? m_lastForceScrAt : m_lastForceCamAt;
    if (now - last < 500) return;
    last = now;
    (screen ? m_scrKeyNext : m_keyNext) = true;
}

// Новичок вошёл в комнату — ему нужны опорные кадры всех полос сразу (§4.2).
void VideoEngine::forceKeyframeAll() {
    forceKeyframe(Proto::VIDEO_CODED);
    forceKeyframe(Proto::SCREEN_CODED);
}

void VideoEngine::onCamFrame(const QVideoFrame& frame) {
    if (!frame.isValid()) return;

    // Превью в self-плитку — всегда и прямо здесь (на GUI/рендер-потоке): своё
    // лицо живёт без задержек и не зависит от заторов; это дёшево.
    if (m_preview) m_preview->setVideoFrame(frame);
    if (m_previewExtra) m_previewExtra->setVideoFrame(frame);
    setPreviewActive(true);

    // Тумблер камеры выключен, а захват идёт — значит открыт предпросмотр в
    // настройках. Кадр остаётся на этом компьютере: ни кодирования, ни сети.
    if (!m_live || !m_camOn) return;
    // Камеру некому смотреть (см. m_demandCam): превью выше живёт, в сеть — ничего.
    if (!m_demandCam) return;
    const MediaSettings::CamPreset q = m_settings->camPreset();
    const qint64 now = QDateTime::currentMSecsSinceEpoch();
    const qint64 period = qMax<qint64>(1, 1000 / q.fps);
    if (now < m_nextDueMs) return;                           // ещё рано
    // Дальше кадр обязан был уйти — всё, что его останавливает, идёт в счёт
    // пропусков: именно из них складывается «дёргается картинка».
    m_stats->noteTxAttempt(false);
    if (m_conf->bufferedBytes() > kMaxBuffered) {            // затор — кадр в мусор (§5.5)
        m_stats->noteTxDrop(false, MediaStats::DropCongestion);
        return;
    }
    // Воркер ещё не отработал прошлый кадр: очередь копить нельзя — кадры в
    // ней стареют, а метка времени у них с момента съёмки, и получатель
    // увидит картинку позже звука. Лучше пропустить кадр, чем отстать.
    if (m_worker->busy()) {
        m_stats->noteTxDrop(false, MediaStats::DropBusy);
        return;
    }
    // Сдвигаем срок ровно на период — так частота держится ровной. Но если
    // источник молчал дольше периода, догонять пропущенное нельзя: иначе после
    // паузы разом проскочит пачка кадров.
    m_nextDueMs = (m_nextDueMs < now - period) ? now + period : m_nextDueMs + period;

    // Тяжёлый sws+encode — на кодирующем потоке. QVideoFrame неявно расшарен:
    // копия дешёвая, буфер общий; воркер маппит его read-only у себя.
    const bool forceKey = m_keyNext;
    m_keyNext = false;
    m_worker->noteQueued();
    m_camHandedAtMs = now;             // сторож зависшего кодировщика
    emit frameToEncode(frame, q.width, q.height, q.fps, q.bitrate, forceKey, now);
}

// ---------- отправка: демонстрация экрана (M7) ----------

// Единственный судья — сервер: слот демонстрации в комнате один, и снимать
// экран мы начинаем только увидев в подтверждении собственный id (§4.3).
void VideoEngine::onScreenSlotChanged() {
    const qint64 me = m_conf->myId();
    // screenSelf(), а не сравнение с screenId(): демонстраций может идти
    // несколько, и наша — не обязательно первая в списке.
    if (me != 0 && m_conf->screenSelf()) startScreenCapture();
    else                                     stopScreenCapture();
}

void VideoEngine::startScreenCapture() {
    if (m_scrCapturing) return;
    if (!m_sources || !m_sources->hasSelection()) {
        failScreen(QStringLiteral("Не выбран экран или окно для демонстрации."));
        return;
    }

    // Захват идёт НЕ через Qt, а своим ScreenCapturer поверх
    // Windows.Graphics.Capture: у QScreenCapture частота была 27 к/с на
    // мониторе 60 Гц без всякой возможности на это повлиять, а отдельное окно
    // он снимал другим механизмом со своими особенностями. Запасного пути на
    // Qt сознательно НЕТ: целевая система — Windows 11, а старые системы
    // обслуживает веб-клиент.
    if (!ScreenCapturer::isSupported()) {
        failScreen(QStringLiteral(
            "Захват экрана недоступен в этой версии Windows. "
            "Подключитесь к встрече через браузер."));
        return;
    }

    void* handle = m_sources->isWindow() ? m_sources->selectedWindowHandle()
                                         : m_sources->selectedMonitorHandle();
    if (!handle) {
        failScreen(m_sources->isWindow()
                       ? QStringLiteral("Выбранное окно больше недоступно.")
                       : QStringLiteral("Выбранный экран больше недоступен."));
        return;
    }

    const bool wantWindow = m_sources->isWindow();
    const bool cursor = m_settings->screenCursor();
    // Уменьшение и перевод в NV12 отдаём видеокарте: она сделает это до того,
    // как кадр попадёт в обычную память, и вместо 33 МБ на 4К обратно поедет 3.
    // Воркеру достанется кадр уже нужного размера, и его sws_scale выродится в
    // копию. Рамка — та же, что у пресета; «Источник» даёт рамку заведомо
    // больше любого экрана, то есть уменьшать нечего.
    const MediaSettings::CamPreset preset = m_settings->screenPreset();
    const QSize box(preset.width, preset.height);
    // Вызов НЕ блокирующий, и это принципиально: GUI-поток не должен ждать
    // медиапоток НИКОГДА — именно на таком ожидании программа и вставала
    // намертво. Ответ «не поднялось» приходит сигналом failed (его шлёт каждый
    // неуспешный путь внутри ScreenCapturer) и приводит к failScreen.
    QMetaObject::invokeMethod(m_scrCapture, [this, handle, wantWindow, cursor, box] {
        m_scrCapture->setTargetBox(box);
        if (wantWindow) m_scrCapture->startWindow(handle, cursor);
        else            m_scrCapture->startMonitor(handle, cursor);
    }, Qt::QueuedConnection);

    m_scrCapturing = true;
    m_scrKeyNext = true;
    m_scrNextDueMs = 0;
    m_scrPreviewDueMs = 0;             // первый кадр — сразу на сцену
    m_scrSuspended = false;
    resetScreenRate();                 // новая демонстрация начинается с полного качества
    // Повтор последнего кадра: WGC присылает кадр, только когда композитор
    // что-то перерисовал, и на неподвижном экране поток бы просто прерывался.
    // Нам нужен ровный — см. onScreenRepeat.
    m_scrRepeatTimer->start(int(qMax<qint64>(1, 1000 / m_settings->screenPreset().fps)));
}

void VideoEngine::stopScreenCapture() {
    m_scrCapturing = false;
    m_scrRepeatTimer->stop();
    // Тоже без ожидания: кадры, которые захват успеет отдать после этой строки,
    // отсечёт onScreenCapFrame по m_scrCapturing — ждать тут нечего, а вот
    // цена ожидания известна (см. startScreenCapture).
    if (m_scrCapture)
        QMetaObject::invokeMethod(m_scrCapture, [this] { m_scrCapture->stop(); },
                                  Qt::QueuedConnection);
    m_scrLastFrame = QVideoFrame();
    m_scrSuspended = false;
    if (m_scrWorker)
        QMetaObject::invokeMethod(m_scrWorker, "reset", Qt::QueuedConnection);
    m_scrKeyNext = true;
    m_scrHandedAtMs = 0;
    m_scrEncoderId.clear();
    if (m_scrPreview) m_scrPreview->setVideoFrame(QVideoFrame());
    setScreenPreviewActive(false);
    m_stats->noteTxOff(true);
    // Аппаратного показа больше нет — можно наконец спросить у машины про
    // аппаратные кодировщики по-настоящему (см. probeCodecs).
    if (m_codecProbePartial && !m_codecProbeRunning) probeCodecs();
}

// Смена пресета качества на лету: перезапускаем, только если реально снимаем.
void VideoEngine::restartScreenCapture() {
    if (!m_scrCapturing) return;
    stopScreenCapture();
    onScreenSlotChanged();
}

void VideoEngine::failScreen(const QString& text) {
    stopScreenCapture();
    m_conf->setScreenShare(false);     // отпустить слот, иначе он повиснет за нами
    emit screenError(text);
}

// ---------- лестницы кодеков ----------

static QString codecName(int proto) {
    switch (proto) {
    case Proto::CODEC_H264: return QStringLiteral("H.264");
    case Proto::CODEC_VP8:  return QStringLiteral("VP8");
    case Proto::CODEC_VP9:  return QStringLiteral("VP9");
    case Proto::CODEC_HEVC: return QStringLiteral("HEVC");
    case Proto::CODEC_AV1:  return QStringLiteral("AV1");
    default:                return QStringLiteral("другой кодек");
    }
}

// Как называется ступень — для сообщения человеку. Порядок обязан совпадать с
// лестницами в VideoEncoder::open; если там что-то поменяется, поменять надо и
// здесь, иначе мы скажем человеку неправду.
static QString stepCodecName(bool screen, int step) {
    if (screen)
        return step <= 0 ? QStringLiteral("HEVC")
             : step == 1 ? QStringLiteral("H.264")
                         : QStringLiteral("VP8");
    return step <= 0 ? QStringLiteral("VP9")
         : step == 1 ? QStringLiteral("H.264")
                     : QStringLiteral("VP8");
}

// Ступень живёт в воркере (энкодер держит состояние потока кадров), поэтому
// едет туда queued-вызовом. Смена ступени переоткрывает энкодер, а приёмники
// пересоздают декодеры сами — они сверяют кодек каждого кадра.
void VideoEngine::applyCodecSteps() {
    if (m_worker)
        QMetaObject::invokeMethod(m_worker, "setCodecStep", Qt::QueuedConnection,
                                  Q_ARG(int, m_camStep));
    if (m_scrWorker)
        QMetaObject::invokeMethod(m_scrWorker, "setCodecStep", Qt::QueuedConnection,
                                  Q_ARG(int, m_scrStep));
}

// Выбор человека уезжает той же дорогой и с тем же следствием: кодировщик
// держит состояние потока кадров, поэтому смена значит его переоткрытие.
void VideoEngine::applyCodecChoice() {
    if (m_worker)
        QMetaObject::invokeMethod(m_worker, "setCodecChoice", Qt::QueuedConnection,
                                  Q_ARG(QString, m_settings->camCodec()));
    if (m_scrWorker)
        QMetaObject::invokeMethod(m_scrWorker, "setCodecChoice", Qt::QueuedConnection,
                                  Q_ARG(QString, m_settings->screenCodec()));
}

// Что эта машина умеет кодировать на самом деле.
//
// Спрашиваем не сборку FFmpeg, а железо: имя «hevc_mf» есть всегда, а
// видеокарта под него — далеко не всегда, и разница между этими двумя ответами
// и есть весь смысл пробы.
//
// Своим одноразовым потоком, а не на потоке демонстрации, хотя апартамент COM
// там уже нужного вида. Причина простая: открытие каждого пробного MFT — это
// десятки миллисекунд, шесть пунктов складываются в треть секунды, и всё это
// время поток демонстрации не кодировал бы кадры. Настройки открывают в том
// числе ПОСРЕДИ показа — как раз чтобы что-нибудь в нём поправить.
//
// Апартамент поднимаем сами: Media Foundation отвечает только в MTA, а
// GUI-поток Qt всегда STA и дал бы ложное «нет» на каждый аппаратный пункт.
void VideoEngine::probeCodecs() {
    if (m_codecProbeRunning) return;
    if (m_codecsProbed && !m_codecProbePartial) return;   // полный ответ уже есть

    // Аппаратные кодировщики НЕ трогаем, пока идёт аппаратная демонстрация.
    //
    // Это не осторожность впрок, а прямое следствие того, ради чего писался
    // весь этот сторож. Проба открывает и закрывает по MFT на каждый
    // аппаратный пункт — то есть создаёт вторую сессию кодирования рядом с
    // работающей, — и делает это ровно в тот момент, когда человек открыл
    // раздел «Демонстрация», чтобы что-нибудь в показе поправить. Именно в этом
    // месте аппаратный кодировщик и вставал.
    //
    // Ответ при этом остаётся полезным: программные пункты проверяются как
    // обычно, а тот кодировщик, которым мы вещаем прямо сейчас, попадает в
    // список без всякой пробы — живой кодировщик и есть лучшее доказательство,
    // что он работает. Полную пробу проведём, когда показ закончится
    // (stopScreenCapture).
    const bool skipHardware = m_scrCapturing;
    if (m_codecsProbed && skipHardware) return;      // лучше ответа сейчас не будет

    m_codecProbeRunning = true;
    QStringList live;
    if (!m_scrEncoderId.isEmpty()) live << m_scrEncoderId;
    if (!m_camEncoderId.isEmpty()) live << m_camEncoderId;

    QPointer<VideoEngine> self(this);
    QThreadPool::globalInstance()->start([self, skipHardware, live] {
#ifdef Q_OS_WIN
        const bool com = SUCCEEDED(CoInitializeEx(nullptr, COINIT_MULTITHREADED));
#endif
        QVariantList found;
        QStringList names;
        for (const VideoEncoder::Option& o : VideoEncoder::catalog()) {
            const bool working = live.contains(o.id);
            if (o.hardware && skipHardware && !working) continue;
            if (!working && !VideoEncoder::probe(o.id)) continue;
            QVariantMap m;
            m["id"] = o.id;
            m["label"] = o.label;
            m["hardware"] = o.hardware;
            found.append(m);
            names << o.id;
        }
        qInfo() << "VideoEngine: кодировщики этой машины:"
                << (names.isEmpty() ? QStringLiteral("ни одного") : names.join(", "))
                << (skipHardware ? "(без аппаратных: идёт демонстрация)" : "");
#ifdef Q_OS_WIN
        if (com) CoUninitialize();
#endif
        if (!self) return;
        QMetaObject::invokeMethod(self, [self, found, names, skipHardware] {
            if (!self) return;
            self->m_codecOptions = found;
            self->m_codecsProbed = true;
            self->m_codecProbePartial = skipHardware;
            self->m_codecProbeRunning = false;
            emit self->codecOptionsChanged();
            self->checkInstall(names);
        }, Qt::QueuedConnection);
    });
}

// Целы ли программные кодировщики. Отдельный вопрос от «что умеет эта
// машина», и отвечается он не про машину, а про УСТАНОВКУ.
//
// Аппаратных кодировщиков может не быть по совершенно законным причинам:
// виртуалка, старая встройка, сервер без видеокарты. Судить о них нельзя.
//
// А вот программные обязаны быть всегда, и это не пожелание, а свойство
// сборки:
//   - libvpx (VP9 и VP8) вкомпилирован внутрь avcodec — отдельного файла,
//     который мог бы потеряться, попросту нет;
//   - libopenh264 живёт в openh264-7.dll, но avcodec импортирует её обычным
//     импортом, не отложенным. Нет файла — не грузится avcodec — не
//     запускается программа. Проверено: без openh264-7.dll процесс падает на
//     старте с 0xC0000135, до единой строчки нашего кода.
// Значит, если программа работает, а программных кодировщиков нет, — рядом с
// ней лежит ЧУЖОЙ avcodec. Чаще всего это распаковка обновления поверх старой
// папки с «пропустить существующие файлы».
//
// Молчать об этом нельзя: снаружи поломка выглядит как неисправная камера, и
// человек будет менять камеру, драйверы и провайдера, а не программу.
// Говорим только про НИ ОДНОГО — когда часть на месте, лестница дотянет, а
// пугать человека ложной тревогой хуже, чем не сказать.
void VideoEngine::checkInstall(const QStringList& probed) {
    if (m_installChecked) return;
    m_installChecked = true;

    static const char* const kSoftware[] = { "libopenh264", "libvpx-vp9", "libvpx" };
    QStringList missing;
    for (const char* id : kSoftware)
        if (!probed.contains(QLatin1String(id))) missing << QLatin1String(id);
    if (missing.isEmpty()) return;

    qWarning() << "VideoEngine: программных кодировщиков не хватает:" << missing.join(", ")
               << "— вероятно, рядом чужой avcodec";
    if (missing.size() < 3) return;      // что-то есть — лестница справится сама

    emit codecNotice(QStringLiteral(
        "Установка повреждена: рядом с программой лежит чужая библиотека кодеков "
        "— ни один программный кодировщик не открылся. Видео будет идти через "
        "видеокарту, пока она есть. Переустановите программу целиком, в пустую папку."));
}

void VideoEngine::noteEncoderOpened(bool screen, int codec, int width, int height,
                                    bool hardware) {
    // Чем вещаем на самом деле — нужно не только «Диагностике». По этому же
    // байту сверяется чужая жалоба (onCodecUnsupported): без него мы не знали
    // бы, на наш кодек жалуются или на соседский.
    (screen ? m_scrCodec : m_camCodec) = quint8(codec);
    // …и он же, но именем из каталога — для пробы кодировщиков: то, что
    // работает прямо сейчас, проверять незачем, а во время аппаратного показа
    // ещё и опасно (см. probeCodecs).
    QString id;
    for (const VideoEncoder::Option& o : VideoEncoder::catalog())
        if (o.proto == codec && o.hardware == hardware) { id = o.id; break; }
    (screen ? m_scrEncoderId : m_camEncoderId) = id;
    // Пометка идёт только у аппаратного: «H.264» без уточнения и так означает
    // процессор, а строка в «Диагностике» и без того длинная.
    const QString name = hardware
        ? QStringLiteral("%1 (аппаратный)").arg(codecName(codec))
        : codecName(codec);
    m_stats->noteEncoder(screen, name, width, height);
}

// Чем разбираем чужую картинку. Здесь пометка про видеокарту стоит дороже, чем
// на отправке: кодек выбирали не мы, а разбирать придётся нам, и программный
// HEVC 1080p60 в кадровый бюджет не укладывается. Человеку, у которого «всё
// дёргается», эта строка отвечает на вопрос сразу — а заодно объясняет
// соседнее число, сколько миллисекунд стоит кадр.
void VideoEngine::noteDecoderOpened(bool screen, int codec, int width, int height,
                                    bool hardware) {
    const QString name = hardware
        ? QStringLiteral("%1 (аппаратный)").arg(codecName(codec))
        : QStringLiteral("%1 (процессор)").arg(codecName(codec));
    m_stats->noteDecoder(screen, name, width, height);
}

// Курсор дорисовывается только при показе МОНИТОРА (у захвата окна он свой) и
// только если пользователь этого хочет. Пустой прямоугольник = не рисовать,
// поэтому переключение на лету не требует перезапуска захвата.
void VideoEngine::applyCursorSetting() {
    if (!m_scrCapture) return;
    const bool on = m_settings->screenCursor();
    // Курсор рисует система, а не мы: раньше здесь передавался физический
    // прямоугольник монитора, по которому воркер сам накладывал стрелку —
    // со своим масштабированием и своими ошибками в нём.
    QMetaObject::invokeMethod(m_scrCapture, [this, on] { m_scrCapture->setCursorEnabled(on); },
                              Qt::QueuedConnection);
}

// Окно свернули: кадров не будет, пока его не развернут. Отпускать слот
// демонстрации при этом неправильно — человек свернул окно на секунду, — но и
// молчать нельзя: у зрителей сцена замрёт на последнем кадре без объяснений.
// Поэтому говорим им текстом и перестаём слать повторы (слать один и тот же
// кадр в никуда незачем), а как развернут — поток пойдёт сам.
void VideoEngine::onScreenSuspended(bool suspended) {
    if (m_scrSuspended == suspended) return;
    m_scrSuspended = suspended;
    if (suspended)
        emit screenError(QStringLiteral(
            "Окно свёрнуто — демонстрация приостановлена. Разверните окно."));
}

// Повтор последнего кадра. WGC присылает кадр только на изменение картинки:
// на неподвижном экране поток бы прерывался совсем, а это ровно то, из-за чего
// у аппаратного кодировщика застревают внутри последние два кадра, и зритель
// продолжает видеть картинку до остановки. Поэтому досылаем последний кадр по
// расписанию пейсера — он же и решит, не рано ли.
void VideoEngine::onScreenRepeat() {
    if (!m_scrCapturing || m_scrSuspended || !m_scrLastFrame.isValid()) return;
    sendScreenFrame(m_scrLastFrame);
}

void VideoEngine::resetScreenRate() {
    m_scrRateLevel = 0;
    m_scrBusySamples = 0;
    m_scrCleanSamples = 0;
    m_scrRateSampleMs = 0;
    m_scrRemoteBusyAt = 0;
    m_scrRemoteStepAt = 0;
}

// Битрейт ступени: множитель пресета, но не ниже общего пола (и не выше
// самого пресета, если он и так ниже пола).
static int levelBitrate(int presetBitrate, int level) {
    return qMax(int(presetBitrate * kScreenRateLevels[level]),
                qMin(presetBitrate, kScreenRateFloor));
}

// Затор у ПОЛУЧАТЕЛЯ.
//
// Регулятор ниже смотрит на нашу собственную исходящую очередь, и этого мало:
// наш канал может быть вдесятеро шире, чем входящий у зрителя. Тогда у нас всё
// чисто, полный битрейт, ноль пропусков — а у него сервер режет поток, и
// картинка стоит. Узнать об этом нам неоткуда, кроме как от сервера: он один
// видит, что получатель не поспевает, и говорит об этом раз в секунду, пока
// это так.
//
// Реакция та же, что на собственный затор, — ступень вниз, — но не чаще раза
// в две секунды: смена ступени доходит до кодировщика не мгновенно (он
// переоткрывается с выдержкой), и спускаться быстрее, чем виден результат
// прошлого спуска, значит проскочить нужную ступень.
//
// Цена решения известна: один зритель на плохой сети опускает качество всем.
// Без раздельных потоков под каждого получателя иначе не бывает, а для
// разговора нескольких человек картинка попроще у всех лучше, чем стоящая у
// одного.
void VideoEngine::onRemoteCongestion(bool screen) {
    if (!screen || !m_scrCapturing) return;      // у камеры ступеней нет
    const qint64 now = QDateTime::currentMSecsSinceEpoch();
    m_scrRemoteBusyAt = now;
    m_scrCleanSamples = 0;                       // подниматься пока рано
    if (now - m_scrRemoteStepAt < 2000) return;
    m_scrRemoteStepAt = now;
    if (m_scrRateLevel >= kScreenRateLevelCount - 1) return;
    ++m_scrRateLevel;
    qInfo() << "VideoEngine: затор у получателя, демонстрация -> ступень" << m_scrRateLevel
            << "битрейт" << levelBitrate(m_settings->screenPreset().bitrate, m_scrRateLevel);
}

// Что делать, когда канал не вмещает то, что мы производим.
//
// Раньше ответ был один: выбросить кадр, как только в сокете накопилось больше
// 350 000 байт. Это плохо с двух сторон. Порог фиксированный: при 3.5 Мбит/с
// один опорный кадр 1080p (до 250 КБ) пробивал его сам, после чего выбрасывалось
// ВСЁ, пока сокет не разгрузится, — отсюда замирания на полсекунды. А реакция
// одна и та же независимо от причины: узкий канал лечился не снижением
// качества, а выбрасыванием кадров, то есть рывками вместо мягкой картинки.
//
// Теперь качество снижается ступенями, а кадры роняются только если очередь
// всё равно не рассасывается. Порог считается из ТЕКУЩЕГО битрейта — полсекунды
// того, что мы сами производим, — поэтому после снижения качества он опускается
// вместе с потоком, а не остаётся прежним.
int VideoEngine::screenBitrate(int presetBitrate, qint64 nowMs, qint64* queueBudget) {
    const int target = levelBitrate(presetBitrate, m_scrRateLevel);
    // Бюджет очереди: полсекунды текущего потока, но не меньше 128 КБ — иначе
    // на низких ступенях в него не влезал бы даже один опорный кадр.
    const qint64 budget = qBound(qint64(128000), qint64(target) / 8 / 2, qint64(1500000));
    if (queueBudget) *queueBudget = budget;

    // Пробы раз в 500 мс: ступень должна двигаться по устойчивой картине, а не
    // по одному всплеску (всплеск как раз и бывает от опорного кадра).
    if (nowMs - m_scrRateSampleMs < 500) return target;
    m_scrRateSampleMs = nowMs;

    const qint64 queued = m_conf->bufferedBytes();
    // Пока сервер говорит о заторе у получателя (он повторяет это раз в
    // секунду), чистая очередь у нас самих ничего не значит.
    const bool remoteBusy = m_scrRemoteBusyAt != 0 && nowMs - m_scrRemoteBusyAt < 3000;
    if (queued > budget)            { ++m_scrBusySamples;  m_scrCleanSamples = 0; }
    else if (remoteBusy)            { m_scrCleanSamples = 0; m_scrBusySamples = 0; }
    else if (queued < budget / 4)   { ++m_scrCleanSamples; m_scrBusySamples = 0; }

    // Несимметрично намеренно: вниз — после 1.5 с затора, вверх — только после
    // 10 с чистой очереди. Ронять качество надо быстро, поднимать осторожно,
    // иначе на канале, который еле держит текущую ступень, получаются качели:
    // поднялись, захлебнулись, упали, поднялись.
    if (m_scrBusySamples >= 3 && m_scrRateLevel < kScreenRateLevelCount - 1) {
        ++m_scrRateLevel;
        m_scrBusySamples = 0;
        qInfo() << "VideoEngine: демонстрация -> ступень" << m_scrRateLevel
                << "битрейт" << levelBitrate(presetBitrate, m_scrRateLevel);
    } else if (m_scrCleanSamples >= 20 && m_scrRateLevel > 0) {
        --m_scrRateLevel;
        m_scrCleanSamples = 0;
        qInfo() << "VideoEngine: демонстрация -> ступень" << m_scrRateLevel
                << "битрейт" << levelBitrate(presetBitrate, m_scrRateLevel);
    }
    return target;
}

// ---------- буферы конвейера ----------

// Настройки — тем, кто держит очереди. Приёму нужен вызов на его потоке? Нет:
// порог — атомик, он для того и сделан, чтобы его можно было трогать откуда
// угодно, не дожидаясь, пока декодер освободится.
void VideoEngine::applyBufferSettings() {
    const int ms = m_settings->rxAutoResetMs();
    if (m_recv) m_recv->setAutoResetMs(ms);
    if (m_scrRecv) m_scrRecv->setAutoResetMs(ms);
    m_capBuffered.store(m_settings->txBuffer(), std::memory_order_relaxed);
}

// Выбросить всё, что уже принято, но не разобрано. Опорный кадр воркер
// попросит сам, увидев смену поколения, — просить его отсюда рано: очередь
// ещё не разошлась, и просьба ушла бы раньше, чем в ней появится смысл.
void VideoEngine::flushReceive() {
    if (m_recv) m_recv->flush();
    if (m_scrRecv) m_scrRecv->flush();
    // Придержанное под звук — тоже прошлое, и его никто не разбирает: оно уже
    // декодировано и просто ждёт своей метки времени. Раз мы объявили прошлое
    // мусором, ждать его тем более незачем.
    for (auto it = m_peers.begin(); it != m_peers.end(); ++it) it->holdQ.clear();
    for (auto it = m_screenPeers.begin(); it != m_screenPeers.end(); ++it) it->holdQ.clear();
    m_stats->noteRxReset();
    qInfo() << "VideoEngine: очередь приёма сброшена вручную";
}

// Воркер сбросил свою очередь сам: кадры лежали в ней дольше порога. Наша
// часть — та же, что у ручного сброса, только для одной полосы: придержанное
// под звук тоже из прошлого, и ждать его после сброса незачем.
void VideoEngine::onAutoReset(bool screen, int lagMs) {
    QHash<quint32, Peer>& peers = screen ? m_screenPeers : m_peers;
    for (auto it = peers.begin(); it != peers.end(); ++it) it->holdQ.clear();
    m_stats->noteRxReset();
    emit bufferReset(screen, lagMs);
}

// То же на своей стороне: кадры, которые захват успел наснимать, пока
// конвейер стоял, отправлять уже поздно.
void VideoEngine::flushCapture() {
    m_capGeneration.fetch_add(1, std::memory_order_release);
    // Пейсер тоже сдвигаем: следующий снятый кадр должен уйти немедленно, а не
    // ждать срока, назначенного выброшенному.
    m_scrNextDueMs = 0;
    m_scrLastFrame = QVideoFrame();
    qInfo() << "VideoEngine: очередь захвата сброшена вручную";
}

void VideoEngine::setScreenPreviewActive(bool on) {
    if (m_screenPreviewActive == on) return;
    m_screenPreviewActive = on;
    emit screenPreviewActiveChanged();
}

// Свежий кадр от захвата. Приезжает queued с потока пула WGC: рисовать превью и
// трогать пейсер можно только здесь, на GUI-потоке.
void VideoEngine::onScreenCapFrame(const QVideoFrame& frame) {
    if (!frame.isValid()) return;
    // Захват уже остановлен, а кадр всё ещё ехал с его потока. Раньше этой
    // строки не было, потому что остановки ждали блокирующим вызовом и такого
    // кадра не бывало; теперь не ждём — значит отсекаем здесь.
    if (!m_scrCapturing) return;

    // Запоминаем для повтора: на неподвижном экране новых кадров не будет,
    // а поток в сеть должен идти ровно (см. onScreenRepeat).
    m_scrLastFrame = frame;

    const qint64 now = QDateTime::currentMSecsSinceEpoch();
    const qint64 period = qMax<qint64>(1, 1000 / m_settings->screenPreset().fps);

    // Своя сцена — сразу и без кодека (как превью камеры): видеть, что именно
    // ты показываешь, нужно немедленно. Но НЕ на каждый кадр захвата: кадр
    // монитора 4К — это ~33 МБ загрузки текстуры, и шестьдесят таких в секунду
    // занимают render-поток целиком, а вместе с ним и GUI-поток, который на
    // него синхронизируется. Быстрее шестнадцатой доли секунды глаз всё равно
    // не просит, а чаще, чем уходит в эфир, показывать попросту незачем.
    const qint64 previewPeriod = qMax<qint64>(66, period);
    if (now >= m_scrPreviewDueMs) {
        m_scrPreviewDueMs = now + previewPeriod;
        if (m_scrPreview) m_scrPreview->setVideoFrame(frame);
    }
    setScreenPreviewActive(true);

    sendScreenFrame(frame);
}

// Один путь для свежего кадра и для повтора: пейсер, регулятор качества,
// отбраковка при заторе и передача воркеру. Повтор отличается только тем, что
// содержимое то же самое — и кодировщик превратит его в считанные байты.
void VideoEngine::sendScreenFrame(const QVideoFrame& frame) {
    if (!frame.isValid()) return;

    const MediaSettings::CamPreset q = m_settings->screenPreset();
    const qint64 now = QDateTime::currentMSecsSinceEpoch();
    const qint64 period = qMax<qint64>(1, 1000 / q.fps);

    if (!m_live) return;
    if (!m_demandScr) return;          // демонстрацию некому смотреть
    if (now < m_scrNextDueMs) return;                           // ещё рано
    m_stats->noteTxAttempt(true);

    // Ступень качества и бюджет очереди считаются вместе — см. screenBitrate.
    qint64 budget = 0;
    const int bitrate = screenBitrate(q.bitrate, now, &budget);

    // Очередь не рассасывается даже после снижения качества — только теперь
    // роняем кадр. Экран уступает дорогу голосу и камере первым: лицо к
    // пропаже кадра чувствительнее, чем слайд, а кадры экрана самые тяжёлые.
    if (m_conf->bufferedBytes() > budget) {
        m_stats->noteTxDrop(true, MediaStats::DropCongestion);
        return;
    }
    if (m_scrWorker->busy()) {                                        // см. onCamFrame
        m_stats->noteTxDrop(true, MediaStats::DropBusy);
        return;
    }
    m_scrNextDueMs = (m_scrNextDueMs < now - period) ? now + period
                                                    : m_scrNextDueMs + period;

    const bool forceKey = m_scrKeyNext;
    m_scrKeyNext = false;
    m_scrWorker->noteQueued();
    m_scrHandedAtMs = now;             // сторож зависшего кодировщика
    emit screenFrameToEncode(frame, q.width, q.height, q.fps, bitrate, forceKey, now);
}
