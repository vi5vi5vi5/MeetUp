#pragma once
#include <QObject>
#include <QAudioDevice>
#include <QByteArray>
#include <QHash>
#include <QList>
#include <QMutex>
#include <QSet>
#include <memory>
#include "SpeechGate.h"

class QAudioSink;
class QAudioSource;
class QIODevice;
class QTimer;
class ScreenAudioCapture;
class E2eCipher;
class Denoiser;
class AutoGain;
class EchoCanceller;
struct OpusEncoder;   // C-структуры из opus.h — вперёд объявляются как struct
struct OpusDecoder;

// Звук целиком: захват микрофона, кодек, приём и декод, джиттер-буфер, микс и
// вывод в динамики. Живёт на ОТДЕЛЬНОМ потоке; GUI-поток сюда не заходит.
//
// Зачем поток. Насос вывода тикает каждые 10 мс и держит в звуковой карте всего
// ~60 мс запаса. На GUI-потоке этот тик не переживает ни модальный цикл размера
// окна у Windows (таймеры Qt доставляются сообщениями, а они в этом цикле
// голодают), ни блокирующую синхронизацию Qt Quick на ресайзе. Пауза длиннее
// запаса — это опустевший буфер устройства, то есть щелчок в динамиках. Ровно
// по этой же причине кодирование видео уже вынесено в VideoSendWorker.
//
// Наружу — только сигналы и слоты: кто и когда включает захват, решает
// AudioEngine на GUI-потоке, здесь лежит сам звук. Единственное исключение —
// playheadMs(): его синхронно спрашивает VideoEngine, поэтому часы публикуются
// снимком под мьютексом.
class AudioWorker : public QObject {
    Q_OBJECT
public:
    // cipher — общий на всё приложение и потокобезопасен; пустой ключ означает
    // «шифрование выключено», и тракт работает как раньше.
    explicit AudioWorker(E2eCipher* cipher, QObject* parent = nullptr);
    ~AudioWorker() override;

    // Где сейчас «играющий» звук участника в шкале часов ОТПРАВИТЕЛЯ (мс):
    // метка последнего чанка минус то, что ещё лежит в очереди и в синке, плюс
    // прошедшее с тех пор время. 0 — звука нет или он устарел; тогда видео не
    // придерживают. По этому значению VideoEngine синхронизирует губы.
    // Зовётся с GUI-потока — читает снимок под мьютексом.
    qint64 playheadMs(quint32 id) const;
    // То же для полосы демонстрации. Отдельные часы, а не общие: голос и
    // фонограмма идут разными потоками, со своими очередями и своими метками,
    // и картинку экрана надо равнять по ЕГО звуку, а не по чужому голосу.
    qint64 screenPlayheadMs(quint32 id) const;

public slots:
    void init();         // поток стартовал: COM, таймеры, захват звука машины
    void shutdown();     // поток останавливается: закрыть устройства

    // Устройства выбирает GUI (QMediaDevices — только оттуда) и присылает
    // готовыми значениями. Изменилось — перезапускаем ту сторону, которой оно
    // касается; декодеры участников при смене динамиков живут дальше.
    void setDevices(const QAudioDevice& input, const QAudioDevice& output);
    void setCapture(bool on);        // микрофон: снимать или нет
    void setPlayback(bool on);       // вывод: играть или нет
    // Звук демонстрации: снимать или нет и чей именно (0 — всё, кроме нас;
    // иначе PID окна, которое показываем). См. ScreenAudioCapture.
    void setScreenAudio(bool on, quint32 pid);
    void setBitrate(int bps);        // Opus голоса — на лету, без пересоздания
    // Шумоподавление микрофона. Переключается на лету и НЕ трогает
    // QAudioSource: тумблер, который на полсекунды глушит разговор ради
    // перезапуска устройства, никто трогать не станет.
    void setDenoise(bool on);
    // Автоусиление микрофона. Пока включено, чувствительность из настроек не
    // применяется вовсе: множитель считает AutoGain, а ползунок показывает
    // то, что он насчитал. Переключается на лету, как и шумоподавление.
    void setAutoGain(bool on);
    // Эхоподавление: вычитать из микрофона то, что сами сыграли в динамики
    // (см. EchoCanceller.h). Живёт с захватом, переключается на лету.
    void setEchoCancel(bool on);
    void setGains(qreal volume, qreal sensitivity);
    void setOutputMuted(bool muted);
    // Личная громкость участника (множитель 0..2). Только голос: у звука
    // демонстрации своя ручка на сцене, и она про фонограмму, а не про человека.
    void setPeerGain(qint64 id, qreal gain);
    // То же для полосы экрана: у одного человека громкость голоса и
    // громкость его демонстрации — разные величины.
    void setScreenPeerGain(qint64 id, qreal gain);
    void clearPeerGains();
    // Нужен ли наш звук хоть кому-то (см. SignalingClient::demand). Нет —
    // захват и индикаторы живут, а кодер и сеть отдыхают.
    void setDemand(bool voice, bool screenAudio);
    // Участники-программы: в их звуке речь не ищем — музыка зажигала бы
    // детектор как попало. Рамку им зажигает сам факт звука.
    void setBots(const QSet<quint32>& ids);

    void onFrame(const QByteArray& frame);   // входящий кадр v2 (полоса звука)
    void resetPeers();                       // join_ok/выход: буферы — мусор
    void dropPeer(qint64 id);                // участник ушёл

signals:
    void packetReady(const QByteArray& frame);   // готовый кадр v2 -> транспорт
    void txAudio(bool screen, int bytes);        // -> MediaStats
    void micLevel(qreal level);                  // -> индикатор в настройках
    // Множитель, который сейчас держит автоусиление (1.0 = «как есть»).
    // Прорежен до ~10 Гц: ползунок в настройках не обязан знать про каждый
    // двадцатимиллисекундный кадр, а QSettings — тем более (см. MediaSettings).
    void agcGain(qreal gain);
    // Эхоподавитель — для «Диагностики», раз в секунду: включён ли, подавление
    // (дБ), где нашёл эхо (мс; −1 — не сошёлся), звучали ли динамики, найденный
    // дрейф часов (ppm).
    void echoStats(bool on, qreal suppressionDb, int delayMs, bool farActive, int driftPpm);
    void selfSpeaking();                         // мы говорим (подсветка плитки)
    void speaking(qint64 id);                    // говорит участник
    void screenLive(bool on);                    // звук демонстрации идёт
    void screenFailed(const QString& text);      // захват звука машины не поднялся
    // Кадры участника не открываются нашим ключом (или открылись снова).
    // Сигнал только на переходах: на каждый кадр будить GUI незачем.
    void peerLocked(qint64 id, bool locked);

private:
    // Приёмная сторона одного участника: декодер + джиттер-буфер.
    struct Peer {
        OpusDecoder* dec = nullptr;
        QList<QByteArray> queue;    // декодированные кадры: 20 мс стерео, 3840 байт
        bool playing = false;       // предбуфер пройден
        qint64 lastTs = 0;          // метка последнего принятого чанка
        qint64 lastTsAt = 0;        // когда он к нам пришёл (локальные мс)
        qint64 lastSpokeAt = 0;     // когда в последний раз зажигали «говорит»
        SpeechGate gate;            // «говорит» по превышению над ЕГО фоном
        // Адаптивный запас. Держать всегда «на всякий случай» побольше — значит
        // всегда разговаривать с задержкой; поэтому запас растёт только когда
        // буфер реально опустел, и медленно сползает обратно, когда тихо.
        int prebuf = 3;             // кадров копим перед стартом (60 мс)
        int plcRun = 0;             // подряд синтезированных кадров (PLC)
        qint64 calmSince = 0;       // играем без провалов с этого момента
        int cryptoFails = 0;        // подряд не открывшихся кадров
        bool locked = false;        // …и вывод: у него другой ключ
    };

    // Часы звука наружу: то, что VideoEngine читает с GUI-потока.
    struct Playhead {
        qint64 lastTs = 0;
        qint64 lastTsAt = 0;
        int bufMs = 0;              // ещё не прозвучало: очередь + синк
    };

    void startCapture();
    void stopCapture();
    void startPlayback();
    void stopPlayback();
    void startScreenAudio();
    void stopScreenAudio();
    void onCaptured();                          // микрофон принёс сэмплы
    void onScreenPcm(const QByteArray& pcm, qint64 wallMs);
    void pump();                                // насос: подкормить синк миксом
    // Один кадр микса всех участников в формате вывода (m_outCh каналов).
    // Попутно кладёт в monoRef его моно-сведение — опорный сигнал эхоподавителю.
    QByteArray mixOneFrame(QByteArray* monoRef);
    int outFrameBytes() const;                  // байт в кадре 20 мс на выводе
    // perPeer — учитывать ли личную громкость отправителя (у голосов да, у
    // полосы демонстрации нет: там своя ручка).
    // perPeer — карта личных множителей полосы (nullptr, если их нет).
    void mixInto(qint32* acc, QHash<quint32, Peer>& peers, qreal gain, qint64 now,
                 bool perPeer, bool screenLane = false);
    int  sinkQueuedMs() const;                  // сколько звука лежит в QAudioSink
    void publishPlayheads();                    // обновить снимок часов
    void forgetPlayhead(quint32 id);
    // Арифметика часов, одна на обе полосы (см. playheadMs).
    static qint64 headOf(const QHash<quint32, Playhead>& map, QMutex& lock, quint32 id);
    void setScreenLive(bool on);
    void destroyPeers(QHash<quint32, Peer>& peers);
    void setLocked(Peer& p, quint32 sender, bool locked);

    E2eCipher* m_cipher;                // не владеем: общий на все потоки медиа
    QAudioDevice m_inDev, m_outDev;
    bool m_comReady = false;            // COM на этом потоке подняли мы
    bool m_wantCapture = false, m_wantPlayback = false, m_wantScreenAudio = false;
    bool m_wantDenoise = true;          // настройка; сам объект живёт с захватом
    bool m_wantAgc = true;              // то же для автоусиления
    bool m_wantAec = true;              // …и для эхоподавления
    bool m_outputMuted = false;
    bool m_demandVoice = true;          // наш голос кому-то нужен
    bool m_demandScrAudio = true;       // …и звук нашей демонстрации
    QSet<quint32> m_bots;               // участники-программы
    int  m_outCh = 2;                   // каналов на выводе: 2, а не умеет — 1
    int  m_bitrate = 32000;
    qreal m_volGain = 1.0, m_sensGain = 1.0;

    QAudioSource* m_source = nullptr;   // захват (жив только пока говорим)
    QIODevice* m_mic = nullptr;         // поток сэмплов (принадлежит m_source)
    QByteArray m_pcm;                   // накопитель до полного кадра
    // Шумодав. Состояние рекуррентное — значит один экземпляр обязан видеть
    // непрерывный поток сэмплов; живёт ровно столько же, сколько захват.
    // Только микрофон: у полосы демонстрации там музыка, а не голос.
    std::unique_ptr<Denoiser> m_denoiser;
    // Автоусиление. Тоже с памятью (текущий множитель, шумовая полка) и тоже
    // только про микрофон: фонограмма демонстрации — это чужой сведённый звук,
    // и выравнивать его по речевой цели незачем.
    std::unique_ptr<AutoGain> m_agc;
    // Эхоподавитель. В цепочке стоит ПЕРВЫМ — до RNNoise и автоусиления: обоим
    // нужен микрофон без голосов из колонок, иначе шумодав примет эхо за речь
    // и сохранит его, а автоусиление — подтянет. Опорный сигнал ему отдаёт
    // насос вывода (pump), поэтому он единственный из троих знает про синк.
    std::unique_ptr<EchoCanceller> m_aec;
    OpusEncoder* m_enc = nullptr;       // кодер (жив вместе с захватом)
    qint64 m_audioClockMs = 0;          // монотонные часы меток отправки
    qint64 m_micLevelAt = 0;            // прореживание индикатора уровня
    qint64 m_agcGainAt = 0;             // …и множителя автоусиления
    qint64 m_echoStatsAt = 0;           // …и показателей эхоподавителя
    qint64 m_selfSpokeAt = 0;           // прореживание «говорит» для себя
    bool m_selfSpeech = false;          // речь идёт: нижний порог VAD держит её
    SpeechGate m_selfGate;              // …когда шумодава нет и VAD взять негде

    ScreenAudioCapture* m_scrCapture = nullptr;   // захват звука машины
    quint32 m_scrPid = 0;                         // чей звук снимаем (0 — всё, кроме нас)
    OpusEncoder* m_scrEnc = nullptr;              // свой кодер: музыка, не голос
    qint64 m_scrClockMs = 0;                      // монотонные метки этой полосы
    bool m_scrLive = false;                       // звук демонстрации приходит
    qint64 m_scrRxAt = 0;                         // когда пришёл последний кадр
    QTimer* m_scrLiveTimer = nullptr;             // тикает, только пока идёт звук

    QHash<quint32, Peer> m_peers;       // ключ — sender из заголовка кадра
    // Звук демонстрации приходит отдельным потоком и от того же участника, что
    // и его голос, — поэтому вторая карта, а не общая: у них свои декодеры,
    // свои буферы, и по ним НЕ синхронизируются губы (там нет губ).
    QHash<quint32, Peer> m_scrPeers;
    // Личная громкость: ключ — тот же sender. Нет записи = 1.0, поэтому карта
    // пуста, пока никого не трогали.
    QHash<quint32, qreal> m_peerGain;
    QHash<quint32, qreal> m_scrPeerGain;

    QAudioSink* m_sink = nullptr;
    QIODevice* m_out = nullptr;         // куда пишем микс (принадлежит m_sink)
    QTimer* m_pumpTimer = nullptr;

    mutable QMutex m_phLock;
    QHash<quint32, Playhead> m_playheads;      // голос
    QHash<quint32, Playhead> m_scrPlayheads;   // звук демонстрации
};
