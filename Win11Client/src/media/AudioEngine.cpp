#include "AudioEngine.h"
#include "AudioWorker.h"
#include "MediaStats.h"
#include "../MediaSettings.h"
#include "../ScreenSources.h"
#include "../net/SignalingClient.h"
#include "../net/SignalingLink.h"
#include <QThread>

AudioEngine::AudioEngine(SignalingClient* conf, MediaSettings* settings,
                         ScreenSources* sources, MediaStats* stats,
                         E2eCipher* cipher, QObject* parent)
    : QObject(parent), m_conf(conf), m_settings(settings), m_sources(sources),
      m_stats(stats)
{
    // ---- поток звука ----
    m_thread = new QThread(this);
    m_thread->setObjectName("audio");
    m_worker = new AudioWorker(cipher);      // без parent: переезжает на свой поток
    m_worker->moveToThread(m_thread);
    connect(m_thread, &QThread::finished, m_worker, &QObject::deleteLater);

    // Кадры звука идут из транспорта прямо сюда, минуя GUI-поток, и уходят той
    // же дорогой обратно. Это и есть весь смысл затеи: пока пользователь тянет
    // рамку окна, разговор не должен ждать интерфейс.
    SignalingLink* link = conf->mediaLink();
    connect(link, &SignalingLink::audioFrame, m_worker, &AudioWorker::onFrame);
    connect(m_worker, &AudioWorker::packetReady, link, &SignalingLink::sendBinary);

    // Обратно на GUI — только то, что видит человек: индикаторы и числа.
    connect(m_worker, &AudioWorker::txAudio, this, [this](bool screen, int bytes) {
        m_stats->noteTxAudio(screen, bytes);
        });
    connect(m_worker, &AudioWorker::micLevel, this, [this](qreal level) {
        m_settings->reportMicLevel(level);
        });
    connect(m_worker, &AudioWorker::agcGain, this, [this](qreal gain) {
        m_settings->reportAgcGain(gain);
        });
    connect(m_worker, &AudioWorker::echoStats, this,
            [this](bool on, qreal db, int delayMs, bool far, int drift) {
        m_stats->noteEcho(on, db, delayMs, far, drift);
        });
    connect(m_worker, &AudioWorker::selfSpeaking, this, [this] {
        m_conf->markSelfSpeaking();
        });
    connect(m_worker, &AudioWorker::speaking, this, [this](qint64 id) {
        m_conf->markSpeaking(id);
        });
    connect(m_worker, &AudioWorker::screenLive, this, &AudioEngine::setScreenLive);
    connect(m_worker, &AudioWorker::peerLocked, this, &AudioEngine::peerLocked);
    connect(m_worker, &AudioWorker::screenFailed, this, [this](const QString& t) {
        m_settings->setScreenAudio(false);   // не оставляем тумблер обманкой
        emit screenAudioError(t);
        });

    m_thread->start();
    QMetaObject::invokeMethod(m_worker, &AudioWorker::init, Qt::QueuedConnection);

    // ---- состояние комнаты ----
    connect(conf, &SignalingClient::phaseChanged, this, &AudioEngine::onPhase);
    connect(conf, &SignalingClient::localStateChanged, this, &AudioEngine::onLocalState);
    connect(conf, &SignalingClient::left, this, &AudioEngine::onLeft);
    connect(conf, &SignalingClient::joinOk, this, [this] {
        QMetaObject::invokeMethod(m_worker, &AudioWorker::resetPeers, Qt::QueuedConnection);
        // Личные громкости — тоже мусор: после реконнекта у анонимов новые id
        // (§2.3), и приглушённый час назад собеседник достался бы другому.
        forgetPeerVolumes();
        });
    // Спрос на наш звук и список ботов — воркеру (см. AudioWorker::setDemand).
    connect(conf, &SignalingClient::demandChanged, this, &AudioEngine::pushDemand);
    connect(conf, &SignalingClient::participantsChanged, this, &AudioEngine::pushBots);
    connect(conf, &SignalingClient::participantLeft, this, [this](qint64 id) {
        QMetaObject::invokeMethod(m_worker, [this, id] { m_worker->dropPeer(id); },
                                  Qt::QueuedConnection);
        });

    // ---- настройки на лету ----
    // Смена устройств перезапускает соответствующую сторону, битрейт Opus
    // меняется без пересоздания кодера, громкость и чувствительность — просто
    // числа в воркере. Устройства выбираем ЗДЕСЬ: QMediaDevices работает только
    // на GUI-потоке, воркеру они уезжают готовыми значениями.
    connect(settings, &MediaSettings::micIdChanged, this, &AudioEngine::pushDevices);
    connect(settings, &MediaSettings::outIdChanged, this, &AudioEngine::pushDevices);
    connect(settings, &MediaSettings::audioQualityChanged, this, [this] {
        const int bps = m_settings->audioBitrate();
        QMetaObject::invokeMethod(m_worker, [this, bps] { m_worker->setBitrate(bps); },
                                  Qt::QueuedConnection);
        });
    connect(settings, &MediaSettings::volumeChanged, this, &AudioEngine::pushGains);
    connect(settings, &MediaSettings::sensitivityChanged, this, &AudioEngine::pushGains);
    connect(settings, &MediaSettings::noiseSuppressionChanged, this, &AudioEngine::pushDenoise);
    connect(settings, &MediaSettings::autoGainChanged, this, &AudioEngine::pushAutoGain);
    connect(settings, &MediaSettings::echoCancelChanged, this, &AudioEngine::pushEchoCancel);

    // Звук демонстрации: захватываем, только пока слот демонстрации наш и
    // настройка включена. Судья один — updateScreenAudio().
    connect(conf, &SignalingClient::screenChanged, this, &AudioEngine::updateScreenAudio);
    connect(settings, &MediaSettings::screenAudioChanged, this, &AudioEngine::updateScreenAudio);
    // Сменили показываемое окно (или ушли с окна на монитор) — звук надо
    // переснимать с другого процесса. Без этой подписки ведущий продолжал бы
    // делиться звуком того, что уже не показывает.
    if (sources)
        connect(sources, &ScreenSources::selectedChanged, this,
                &AudioEngine::updateScreenAudio);

    pushDevices();
    pushGains();
    pushDenoise();
    pushAutoGain();
    pushEchoCancel();
    const int bps = m_settings->audioBitrate();
    QMetaObject::invokeMethod(m_worker, [this, bps] { m_worker->setBitrate(bps); },
                              Qt::QueuedConnection);
}

AudioEngine::~AudioEngine() {
    // Устройства закрываются на своём потоке: разрушать QAudioSink из чужого
    // нельзя. Блокирующий вызов безопасен — поток крутит свой цикл событий.
    QMetaObject::invokeMethod(m_worker, &AudioWorker::shutdown, Qt::BlockingQueuedConnection);
    m_thread->quit();
    m_thread->wait();               // finished -> deleteLater воркера
}

qint64 AudioEngine::playheadMs(quint32 id) const { return m_worker->playheadMs(id); }
qint64 AudioEngine::screenPlayheadMs(quint32 id) const { return m_worker->screenPlayheadMs(id); }

int AudioEngine::peerVolume(qint64 id) const { return m_peerVolume.value(id, 100); }

int AudioEngine::screenVolume(qint64 id) const {
    return m_screenVolume.value(id, 100);
}

void AudioEngine::pushDemand() {
    const bool voice = m_conf->demand(SignalingClient::RecvAudio);
    const bool screen = m_conf->demand(SignalingClient::RecvScreenAudio);
    QMetaObject::invokeMethod(m_worker, [this, voice, screen] {
        m_worker->setDemand(voice, screen);
        }, Qt::QueuedConnection);
}

// participantsChanged летит на каждый чужой щелчок микрофоном — воркера будим,
// только когда состав ботов действительно изменился.
void AudioEngine::pushBots() {
    QSet<quint32> bots;
    for (qint64 id : m_conf->botIds()) bots.insert(quint32(id));
    if (bots == m_bots) return;
    m_bots = bots;
    QMetaObject::invokeMethod(m_worker, [this, bots] { m_worker->setBots(bots); },
                              Qt::QueuedConnection);
}

void AudioEngine::setScreenVolume(qint64 id, int percent) {
    const int v = qBound(0, percent, 200);
    if (screenVolume(id) == v) return;
    if (v == 100) m_screenVolume.remove(id);
    else          m_screenVolume[id] = v;
    // Ноль — это «не слышу вовсе»: тогда и скачивать незачем (подписка).
    m_conf->setRecvMuted(SignalingClient::RecvScreenAudio, id, v == 0);
    const qreal gain = v / 100.0;
    QMetaObject::invokeMethod(m_worker, [this, id, gain] { m_worker->setScreenPeerGain(id, gain); },
                              Qt::QueuedConnection);
    emit screenVolumeChanged(id, v);
}

void AudioEngine::setPeerVolume(qint64 id, int percent) {
    const int v = qBound(0, percent, 200);
    if (peerVolume(id) == v) return;
    if (v == 100) m_peerVolume.remove(id);
    else          m_peerVolume[id] = v;
    // Выкрученного в ноль участника просим сервер не слать вовсе: канал занят
    // звуком, который никто не услышит. Плата — у него гаснет рамка «говорит»
    // (судить о речи не по чему); значок «приглушён вами» на плитке остаётся.
    m_conf->setRecvMuted(SignalingClient::RecvAudio, id, v == 0);
    const qreal gain = v / 100.0;
    QMetaObject::invokeMethod(m_worker, [this, id, gain] { m_worker->setPeerGain(id, gain); },
                              Qt::QueuedConnection);
    emit peerVolumeChanged(id, v);
}

void AudioEngine::setOutputMuted(bool muted) {
    if (m_outputMuted == muted) return;
    m_outputMuted = muted;
    QMetaObject::invokeMethod(m_worker, [this, muted] { m_worker->setOutputMuted(muted); },
                              Qt::QueuedConnection);
    emit outputMutedChanged();
}

void AudioEngine::setScreenLive(bool on) {
    if (m_scrLive == on) return;
    m_scrLive = on;
    emit screenAudioLiveChanged();
}

void AudioEngine::onPhase() {
    m_live = (m_conf->phase() == "live");
    updateCapture();
    updatePlayback();
    updateScreenAudio();
}

void AudioEngine::onLocalState(bool mic, bool /*cam*/) {
    m_micOn = mic;
    updateCapture();
}

void AudioEngine::onLeft() {
    m_live = false;         // фаза осталась "live", но комнаты уже нет
    updateCapture();
    updatePlayback();
    updateScreenAudio();
    forgetPeerVolumes();
}

// Сбросить личные громкости и сказать об этом плиткам: они держат своё
// значение и сами бы о сбросе не узнали.
void AudioEngine::forgetPeerVolumes() {
    // Отказы от приёма держались на этих громкостях — уходят вместе с ними.
    m_conf->clearRecvMuted(SignalingClient::RecvAudio);
    m_conf->clearRecvMuted(SignalingClient::RecvScreenAudio);
    if (m_peerVolume.isEmpty() && m_screenVolume.isEmpty()) return;
    const QList<qint64> ids = m_peerVolume.keys();
    // Громкости демонстраций — тоже: воркер стирает обе карты разом, и ручка
    // на сцене иначе показывала бы число, которого в звуке уже нет.
    const QList<qint64> scrIds = m_screenVolume.keys();
    m_peerVolume.clear();
    m_screenVolume.clear();
    QMetaObject::invokeMethod(m_worker, &AudioWorker::clearPeerGains, Qt::QueuedConnection);
    for (qint64 id : ids) emit peerVolumeChanged(id, 100);
    for (qint64 id : scrIds) emit screenVolumeChanged(id, 100);
}

// Захват идёт <=> мы в эфире И микрофон включён. Все дороги ведут сюда.
void AudioEngine::updateCapture() {
    const bool want = m_live && m_micOn;
    QMetaObject::invokeMethod(m_worker, [this, want] { m_worker->setCapture(want); },
                              Qt::QueuedConnection);
}

// Играем <=> мы в эфире.
void AudioEngine::updatePlayback() {
    const bool want = m_live;
    QMetaObject::invokeMethod(m_worker, [this, want] { m_worker->setPlayback(want); },
                              Qt::QueuedConnection);
}

// Захват звука машины идёт <=> мы в эфире, слот демонстрации закреплён за нами
// И настройка включена. Слот спрашиваем у сервера (как и видео экрана): пока он
// не наш, снимать чужой звук незачем.
void AudioEngine::updateScreenAudio() {
    const qint64 me = m_conf->myId();
    // screenSelf(): в комнате может идти несколько демонстраций, наша —
    // не обязательно первая.
    const bool sharing = me != 0 && m_conf->screenSelf();
    const bool want = m_live && sharing && m_settings->screenAudio();
    // Чей звук снимать, решает вид источника. Показываем окно — берём звук
    // только его процесса: делиться музыкой из плеера, показывая документ,
    // человек не просил. Показываем монитор — процесса-источника нет, снимаем
    // всё, кроме себя (0). Спрашиваем каждый раз, а не запоминаем: источник
    // меняется на лету, и на смену мы подписаны.
    const quint32 pid = (want && m_sources && m_sources->isWindow())
                        ? m_sources->selectedWindowPid() : 0;
    QMetaObject::invokeMethod(m_worker, [this, want, pid] {
        m_worker->setScreenAudio(want, pid);
        }, Qt::QueuedConnection);
}

void AudioEngine::pushDevices() {
    const QAudioDevice in = m_settings->audioInput();
    const QAudioDevice out = m_settings->audioOutput();
    QMetaObject::invokeMethod(m_worker, [this, in, out] { m_worker->setDevices(in, out); },
                              Qt::QueuedConnection);
}

void AudioEngine::pushGains() {
    const qreal vol = m_settings->volumeGain();
    const qreal sens = m_settings->sensitivityGain();
    QMetaObject::invokeMethod(m_worker, [this, vol, sens] {
        m_worker->setGains(vol, sens);
        }, Qt::QueuedConnection);
}

void AudioEngine::pushDenoise() {
    const bool on = m_settings->noiseSuppression();
    QMetaObject::invokeMethod(m_worker, [this, on] { m_worker->setDenoise(on); },
                              Qt::QueuedConnection);
}

void AudioEngine::pushAutoGain() {
    const bool on = m_settings->autoGain();
    QMetaObject::invokeMethod(m_worker, [this, on] { m_worker->setAutoGain(on); },
                              Qt::QueuedConnection);
}

void AudioEngine::pushEchoCancel() {
    const bool on = m_settings->echoCancel();
    QMetaObject::invokeMethod(m_worker, [this, on] { m_worker->setEchoCancel(on); },
                              Qt::QueuedConnection);
}
