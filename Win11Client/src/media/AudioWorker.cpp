#include "AudioWorker.h"
#include "ScreenAudioCapture.h"
#include "Denoiser.h"
#include "AutoGain.h"
#include "EchoCanceller.h"
#include "../net/Protocol.h"
#include "../crypto/E2eCipher.h"
#include <QAudioSource>
#include <QAudioSink>
#include <QAudioFormat>
#include <QIODevice>
#include <QTimer>
#include <QDateTime>
#include <QDebug>
#include <QtMath>
#include <opus.h>

#ifdef Q_OS_WIN
#  define WIN32_LEAN_AND_MEAN
#  define NOMINMAX
#  include <windows.h>
#  include <objbase.h>     // CoInitializeEx: WIN32_LEAN_AND_MEAN его отрезает
#endif

// Формат конференции: 48 кГц, Int16. Микрофон — моно (голос), приём и вывод —
// стерео: моно это или стерео, записано в самом пакете Opus, и декодер на два
// канала понимает оба (моно раздваивает сам). Поэтому музыкальный бот и звук
// демонстрации приходят с панорамой, а голоса — как раньше, по центру.

static const int kRate = 48000;
static const int kFrameSamples = 960;               // 20 мс при 48 кГц
static const int kFrameBytes = kFrameSamples * 2;   // моно: Int16 = 2 байта/сэмпл
static const int kRxChannels = 2;                   // всё принятое декодируем в стерео
static const int kRxSamples = kFrameSamples * kRxChannels;  // сэмплов в принятом кадре
static const int kRxFrameBytes = kFrameBytes * kRxChannels;
// Битрейт звука демонстрации. Было 64 кбит/с на моно; стерео-музыке этого
// мало — на 128 Opus уже неотличим от исходника на бытовой технике.
static const int kScreenAudioBitrate = 128000;
static const int kFrameMs = 20;                     // длительность кадра
// Сколько звука держим в QAudioSink. Наливать его «до упора» нельзя: полный
// буфер — это чистая задержка, разговор уезжает на четверть секунды.
static const int kSinkTargetFrames = 3;             // ~60 мс

// Джиттер-буфер. Предбуфер начинается с минимума и растёт только там, где
// реально рвётся: у собеседника, чей клиент тормозит, или на плохой сети.
static const int kPrebufMin = 3;        // 60 мс — как было всегда
static const int kPrebufMax = 8;        // 160 мс — потолок разумной задержки
static const int kPlcMaxRun = 5;        // до 100 мс подряд досочиняем кадры
static const qint64 kCalmMs = 5000;     // столько играем ровно — и ужимаем запас

// Громкость кадра двумя числами: среднее (RMS) и наибольший сэмпл, оба в долях
// полной шкалы. Один проход: оба нужны в одном и том же месте и об одном и том
// же кадре — среднее ведёт автоусиление к цели, пик держит лимитер.
static void frameStats(const opus_int16* s, int n, qreal* rms, qreal* peak) {
    double sumSq = 0;
    int mx = 0;
    for (int i = 0; i < n; ++i) {
        const int v = qAbs(int(s[i]));
        if (v > mx) mx = v;
        sumSq += double(s[i]) * s[i];
    }
    *rms = qSqrt(sumSq / n) / 32768.0;
    *peak = mx / 32768.0;
}

// Ручная чувствительность: постоянный множитель на весь кадр. Ступенек на
// границах кадров здесь не бывает — число меняется, только когда человек тянет
// ползунок, и между такими событиями проходят не миллисекунды.
static void applyGain(opus_int16* s, int n, qreal g) {
    if (qFuzzyCompare(g, qreal(1.0))) return;
    for (int i = 0; i < n; ++i)
        s[i] = opus_int16(qBound<qint32>(-32768, qint32(s[i] * g), 32767));
}

static QAudioFormat confFormat(int channels = 1) {
    QAudioFormat f;
    f.setSampleRate(kRate);
    f.setChannelCount(channels);
    f.setSampleFormat(QAudioFormat::Int16);
    return f;
}

AudioWorker::AudioWorker(E2eCipher* cipher, QObject* parent)
    : QObject(parent), m_cipher(cipher) {}

AudioWorker::~AudioWorker() { shutdown(); }

// Всё создаётся здесь, а не в конструкторе: конструктор выполняется на
// GUI-потоке (объект ещё не переехал), а таймеры и звуковые устройства должны
// принадлежать своему потоку с рождения.
void AudioWorker::init() {
#ifdef Q_OS_WIN
    // COM для звуковых устройств. Именно STA, хотя захват звука приложений
    // рядом живёт в MTA: там мы вызываем WASAPI сами, а здесь его вызывает Qt —
    // и его QComHelper поднимает STA. Под MTA он получал бы RPC_E_CHANGED_MODE и
    // писал в лог «Failed to initialize COM library» на каждый старт устройства
    // (проверено пробой scratchpad/audioprobe: звук идёт при любом варианте,
    // молча — только при этом). Квартира держится всю жизнь потока, вложенные
    // CoInitializeEx самого Qt в неё просто складываются.
    m_comReady = SUCCEEDED(CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED));
#endif

    // Насос вывода: 10 мс, точный таймер (обычный на Windows может «плавать»
    // до 15 мс). Здесь, в отличие от GUI-потока, его никто не задерживает.
    m_pumpTimer = new QTimer(this);
    m_pumpTimer->setTimerType(Qt::PreciseTimer);
    m_pumpTimer->setInterval(10);
    connect(m_pumpTimer, &QTimer::timeout, this, &AudioWorker::pump);

    // Сторож второй полосы: ведущий мог выключить звук демонстрации или уйти,
    // и тогда ручка громкости на сцене должна исчезнуть. Тикает только пока
    // звук идёт — в тишине таймера нет.
    m_scrLiveTimer = new QTimer(this);
    m_scrLiveTimer->setInterval(1000);
    connect(m_scrLiveTimer, &QTimer::timeout, this, [this] {
        if (QDateTime::currentMSecsSinceEpoch() - m_scrRxAt > 2000) setScreenLive(false);
        });

    m_scrCapture = new ScreenAudioCapture(this);
    connect(m_scrCapture, &ScreenAudioCapture::pcmFrame, this, &AudioWorker::onScreenPcm);
    connect(m_scrCapture, &ScreenAudioCapture::failed, this, [this](const QString& t) {
        // Поток уже погас сам, поэтому прибираем за ним здесь: иначе кодер
        // остался бы висеть. Тумблер в настройках снимает AudioEngine — он
        // единственный, кому можно трогать настройки.
        stopScreenAudio();
        emit screenFailed(t);
        });
}

// Зовётся дважды: явно перед остановкой потока и ещё раз из деструктора
// (воркер умирает уже после выхода из цикла событий). Поэтому идемпотентно —
// лишний CoUninitialize снял бы чужую ссылку на COM.
void AudioWorker::shutdown() {
    stopCapture();
    stopScreenAudio();
    stopPlayback();
#ifdef Q_OS_WIN
    if (m_comReady) { CoUninitialize(); m_comReady = false; }
#endif
}

// ---------- настройки снаружи ----------

void AudioWorker::setDevices(const QAudioDevice& input, const QAudioDevice& output) {
    if (m_inDev != input) {
        m_inDev = input;
        if (m_source) stopCapture();                    // перезапуск на ходу
        // Не «если шло», а «если должно идти»: устройство могло не открыться в
        // прошлый раз (наушники ещё не воткнули), и тогда именно смена выбора —
        // повод попробовать снова.
        if (m_wantCapture && !m_source) startCapture();
    }
    if (m_outDev != output) {
        m_outDev = output;
        if (m_sink) {
            // Декодеры и буферы участников живут: потеря устройства не повод
            // терять состояние Opus-декодеров.
            m_pumpTimer->stop();
            m_sink->stop();
            m_sink->deleteLater();
            m_sink = nullptr;
            m_out = nullptr;
            // Другие динамики — другой путь до эха: отклик фильтра с нуля.
            if (m_aec) m_aec->dropPlayback();
        }
        if (m_wantPlayback && !m_sink) startPlayback();
    }
}

void AudioWorker::setCapture(bool on) {
    m_wantCapture = on;
    if (on && !m_source)       startCapture();
    else if (!on && m_source)  stopCapture();
}

void AudioWorker::setPlayback(bool on) {
    m_wantPlayback = on;
    if (on && !m_sink)       startPlayback();
    else if (!on && m_sink)  stopPlayback();
}

// pid — чей звук снимать: 0 (показываем монитор) значит «всё, кроме нас»,
// иначе только дерево процессов этого окна. См. ScreenAudioCapture.
void AudioWorker::setScreenAudio(bool on, quint32 pid) {
    const bool pidChanged = (m_scrPid != pid);
    m_wantScreenAudio = on;
    m_scrPid = pid;
    if (!m_scrCapture) return;

    // Ведущий переключил показ на другое окно, не выключая звук. Цель нельзя
    // поменять на лету, поэтому перезапускаем полосу целиком — вместе с
    // кодером и часами: у нового источника своя дорожка, и продолжать чужую
    // нумерацию кадров незачем.
    if (on && m_scrCapture->active() && pidChanged) {
        stopScreenAudio();
        startScreenAudio();
        return;
    }
    if (on && !m_scrCapture->active())       startScreenAudio();
    else if (!on && m_scrCapture->active())  stopScreenAudio();
}

void AudioWorker::setBitrate(int bps) {
    m_bitrate = bps;
    if (m_enc) opus_encoder_ctl(m_enc, OPUS_SET_BITRATE(bps));
}

void AudioWorker::setDenoise(bool on) {
    if (m_wantDenoise == on) return;
    m_wantDenoise = on;
    // Захвата нет — просто запомнили: объект поднимется вместе с ним.
    if (!m_source) return;
    if (on && !m_denoiser)      m_denoiser = std::make_unique<Denoiser>();
    else if (!on && m_denoiser) m_denoiser.reset();
}

void AudioWorker::setAutoGain(bool on) {
    if (m_wantAgc == on) return;
    m_wantAgc = on;
    if (!m_source) return;
    if (on && !m_agc) {
        // Стартуем с текущей ручной чувствительности, а не с единицы: включение
        // тумблера не должно быть слышно скачком громкости, дальше AutoGain
        // сам приведёт множитель куда надо. Сразу же говорим ползунку, где мы, —
        // иначе он показывал бы прошлое значение до первого прореженного тика.
        m_agc = std::make_unique<AutoGain>(m_sensGain);
        m_agcGainAt = 0;
        emit agcGain(m_sensGain);
    } else if (!on && m_agc) {
        m_agc.reset();
    }
}

void AudioWorker::setEchoCancel(bool on) {
    if (m_wantAec == on) return;
    m_wantAec = on;
    if (!m_source) return;                 // поднимется вместе с захватом
    if (on && !m_aec) {
        m_aec = std::make_unique<EchoCanceller>();
    } else if (!on && m_aec) {
        m_aec.reset();
        emit echoStats(false, 0, -1, false, 0);
    }
}

void AudioWorker::setGains(qreal volume, qreal sensitivity) {
    m_volGain = volume;
    m_sensGain = sensitivity;
}

void AudioWorker::setOutputMuted(bool muted) { m_outputMuted = muted; }

void AudioWorker::setPeerGain(qint64 id, qreal gain) {
    // 1.0 — это «как есть»: не храним, чтобы карта не росла от каждого, кого
    // покрутили туда-обратно.
    if (qFuzzyCompare(gain, qreal(1.0))) m_peerGain.remove(quint32(id));
    else                                 m_peerGain[quint32(id)] = gain;
}

void AudioWorker::setScreenPeerGain(qint64 id, qreal gain) {
    if (qFuzzyCompare(gain, qreal(1.0))) m_scrPeerGain.remove(quint32(id));
    else                                 m_scrPeerGain[quint32(id)] = gain;
}

void AudioWorker::clearPeerGains() { m_peerGain.clear(); m_scrPeerGain.clear(); }

void AudioWorker::setDemand(bool voice, bool screenAudio) {
    m_demandVoice = voice;
    m_demandScrAudio = screenAudio;
}

void AudioWorker::setBots(const QSet<quint32>& ids) { m_bots = ids; }

// ---------- захват микрофона ----------

void AudioWorker::startCapture() {
    if (m_inDev.isNull()) { qWarning() << "AudioWorker: микрофон не найден"; return; }

    const QAudioFormat fmt = confFormat();
    if (!m_inDev.isFormatSupported(fmt)) {
        // Windows в shared-режиме почти всегда умеет 48к/моно/Int16. Если нет —
        // честный warning; ресемплинг — не наша тема.
        qWarning() << "AudioWorker: устройство не умеет 48 кГц/моно/Int16:"
                   << m_inDev.description();
        return;
    }

    int err = 0;
    m_enc = opus_encoder_create(kRate, 1, OPUS_APPLICATION_VOIP, &err);
    if (err != OPUS_OK) {
        qWarning() << "AudioWorker: opus_encoder_create =" << err;
        m_enc = nullptr;
        return;
    }
    opus_encoder_ctl(m_enc, OPUS_SET_BITRATE(m_bitrate));
    // DTX имеет смысл только вместе с шумоподавлением: он молчит на кадрах,
    // которые счёл тишиной, а до шумодава тишины в комнате не бывает вовсе.
    // Кадр всё равно уходит в сеть (Opus отдаёт его одним байтом вместо
    // восьмидесяти): пропуск породил бы у приёмника провал, а провал у нас
    // расширяет джиттер-буфер на 2 чанка — экономию трафика оплатили бы
    // задержкой разговора.
    opus_encoder_ctl(m_enc, OPUS_SET_DTX(1));

    if (m_wantDenoise) m_denoiser = std::make_unique<Denoiser>();
    if (m_wantAgc) m_agc = std::make_unique<AutoGain>(m_sensGain);
    // Свежий, с пустой очередью опорных кадров: первый кадр микрофона возьмёт
    // первый же кадр, записанный в синк после этого момента, — так задаётся
    // выравнивание (см. EchoCanceller.h), и другого способа его задать нет.
    if (m_wantAec) m_aec = std::make_unique<EchoCanceller>();

    m_pcm.clear();
    m_audioClockMs = 0;           // часы меток начнутся с первой пачки
    m_source = new QAudioSource(m_inDev, fmt, this);
    m_mic = m_source->start();    // поехали: source пишет, мы читаем
    connect(m_mic, &QIODevice::readyRead, this, &AudioWorker::onCaptured);
}

void AudioWorker::stopCapture() {
    if (m_source) {
        m_source->stop();
        m_source->deleteLater();  // удалит и свой QIODevice (m_mic)
        m_source = nullptr;
        m_mic = nullptr;
    }
    if (m_enc) {
        opus_encoder_destroy(m_enc);
        m_enc = nullptr;
    }
    m_denoiser.reset();           // рвём поток сэмплов — рвём и его состояние
    m_agc.reset();                // …и накопленный множитель вместе с ним:
                                  // следующий микрофон может быть совсем другим
    if (m_aec) {                  // …и отклик пути до эха: он про этот микрофон
        m_aec.reset();
        emit echoStats(false, 0, -1, false, 0);
    }
    m_echoStatsAt = 0;
    m_pcm.clear();                // недособранный хвост кадра — в мусор
    m_audioClockMs = 0;
    m_micLevelAt = 0;
    m_agcGainAt = 0;
    m_selfSpeech = false;         // иначе следующий захват стартует «говорящим»
    emit micLevel(0);             // индикатор в настройках гаснет
}

// Порция сэмплов от микрофона: копим и отрезаем ровно по кадру.
void AudioWorker::onCaptured() {
    if (!m_mic || !m_enc) return;
    m_pcm += m_mic->readAll();

    // Метки времени. Устройство отдаёт сэмплы пачками, и если проштамповать
    // всю пачку одним «сейчас», у приёмника поедут аудио-часы — а по ним он
    // синхронизирует губы. Поэтому ведём монотонные часы (+20 мс на кадр) и
    // подтягиваем их к стенным, только если разошлись (пауза, смена устройства).
    const qint64 nowMs = QDateTime::currentMSecsSinceEpoch();
    const int pending = int(m_pcm.size() / kFrameBytes);
    if (pending > 0) {
        const qint64 batchStart = nowMs - qint64(pending - 1) * kFrameMs;
        if (m_audioClockMs == 0 || qAbs(batchStart - m_audioClockMs) > 200)
            m_audioClockMs = batchStart;
    }

    unsigned char packet[1500];   // Opus при 32 кбит/с даёт ~80 байт, запас велик
    while (m_pcm.size() >= kFrameBytes) {
        opus_int16* samples = reinterpret_cast<opus_int16*>(m_pcm.data());

        // Эхоподавление — самым первым: RNNoise и автоусиление должны видеть
        // микрофон уже без голосов собеседников из колонок (см. EchoCanceller.h).
        if (m_aec) m_aec->capture(samples, kFrameSamples);

        // Шумоподавление — следом, и до гейна чувствительности: RNNoise обучен
        // на естественных уровнях, и накрученные до 200 % сэмплы сбивают ему
        // оценку полос.
        // Кадр 960 сэмплов ложится на RNNoise ровно двумя блоками по 480.
        // Тот же вызов попутно отдаёт вероятность речи; -1 — шумодав выключен,
        // и считать её нечем.
        const float vad = m_denoiser ? m_denoiser->process(samples, kFrameSamples) : -1.f;

        // Громкость ИСХОДНОГО кадра, до всякого усиления. Именно о ней
        // спрашивают оба следующих шага: детектор речи — «громче ли это, чем
        // здесь обычно», автоусиление — «насколько человек не дотягивает до
        // цели». Мерить после гейна значило бы спрашивать их про свою же
        // работу: автоусиление увидело бы, что цель уже достигнута, и застыло
        // бы на том множителе, с которого начало.
        qreal rms = 0, peak = 0;
        frameStats(samples, kFrameSamples, &rms, &peak);

        // Говорим ли мы — решает вероятность речи, а не громкость. Порог по
        // RMS мерил не то: громкость и речь — разные вещи, и он одинаково
        // пропускал тихую фразу (её уровень ниже порога) и принимал за голос
        // любой достаточно громкий стук. Сеть отвечает на нужный вопрос, и
        // ответ достаётся тем же вызовом, что чистит кадр, — то есть даром.
        //
        // Порогов два: у самой границы одиночный порог мигал бы на каждом
        // вдохе между словами. Верхний зажигает, нижний — только удерживает,
        // поэтому начатая фраза не гаснет на паузах внутри себя.
        //
        // Шумодав выключен — вероятности нет, и остаётся громкость. Но не
        // абсолютным порогом, а превышением над своей же шумовой полкой:
        // см. SpeechGate, там про то, почему фиксированное число тут врёт.
        // Полоска уровня ниже остаётся по RMS: она показывает, насколько
        // громко, и это честно — вопрос там другой.
        const bool speech = vad < 0
            ? m_selfGate.feed(rms)
            : (m_selfSpeech ? vad > 0.20f : vad > 0.60f);
        m_selfSpeech = speech;
        if (speech && nowMs - m_selfSpokeAt >= 150) {
            m_selfSpokeAt = nowMs;      // подсветка держится 450 мс — хватает
            emit selfSpeaking();
        }

        // Усиление: либо считает автоусиление, либо ползунок из настроек. Не
        // вместе — иначе ползунок, который сам же и показывает результат
        // автоусиления, входил бы в собственную обратную связь.
        //
        // Ответ на вопрос «идёт ли речь» автоусилению обязателен: без него оно
        // в паузах видит «слишком тихо» и за пару секунд вытягивает шумовую
        // полку на передний план. Здесь он уже посчитан строкой выше и
        // достаётся даром: настройки не дают включить автоусиление без
        // шумоподавления (см. MediaSettings::autoGain), поэтому у m_agc всегда
        // есть вероятность от RNNoise — та самая, что вернул вызов, чистивший
        // кадр. Сам AutoGain об этом не знает и одинаково примет любой ответ.
        if (m_agc) m_agc->process(samples, kFrameSamples, rms, peak, speech);
        else       applyGain(samples, kFrameSamples, m_sensGain);

        // Индикатор уровня и множитель автоусиления — на GUI-поток. Будить его
        // на каждый двадцатимиллисекундный кадр незачем: у полоски 60 мс (не
        // 100, потому что у самих настроек стоит ещё один фильтр в 100 мс, и
        // два одинаковых порога гасили бы через раз), у ползунка 100 — он и
        // движется медленно. Уровень считаем повторно и после усиления: полоска
        // показывает то, что реально уходит собеседникам.
        if (nowMs - m_micLevelAt >= 60) {
            m_micLevelAt = nowMs;
            qreal outRms = 0, outPeak = 0;
            frameStats(samples, kFrameSamples, &outRms, &outPeak);
            emit micLevel(outRms);
        }
        if (m_agc && nowMs - m_agcGainAt >= 100) {
            m_agcGainAt = nowMs;
            emit agcGain(m_agc->gain());
        }
        if (m_aec && nowMs - m_echoStatsAt >= 1000) {
            m_echoStatsAt = nowMs;
            emit echoStats(true, m_aec->suppressionDb(), m_aec->echoDelayMs(),
                           m_aec->farActive(), m_aec->driftPpm());
        }

        // Слушать нас некому (одни в комнате, или все отключили приём) —
        // кадр не кодируем и не шлём: сервер всё равно его выбросит. Всё, что
        // выше, отработало: полоска уровня и своя рамка «говорит» живут, а
        // шумодав и автоусиление не теряют нить к моменту, когда слушатель
        // появится. Часы меток идут дальше, будто кадр ушёл.
        if (!m_demandVoice) {
            m_pcm.remove(0, kFrameBytes);
            m_audioClockMs += kFrameMs;
            continue;
        }

        const int bytes = opus_encode(m_enc, samples, kFrameSamples,
            packet, int(sizeof(packet)));
        m_pcm.remove(0, kFrameBytes);
        if (bytes <= 0) { qWarning() << "AudioWorker: opus_encode =" << bytes; continue; }

        // Шифруется только payload: заголовок сервер обязан читать, чтобы
        // понять, кому релеить полосу. Не смогли запечатать — молчим: отдать
        // голос открытым при включённом шифровании хуже, чем не отдать вовсе.
        QByteArray body(reinterpret_cast<const char*>(packet), bytes);
        quint8 flags = 0;
        if (m_cipher->active()) {
            body = m_cipher->seal(Proto::AUDIO_CODED, Proto::CODEC_OPUS, body);
            if (body.isEmpty()) { m_audioClockMs += kFrameMs; continue; }
            flags = Proto::FLAG_ENCRYPTED;
        }

        // Заголовок: тип AUDIO_CODED, кодек OPUS, часы — мс эпохи
        // (общая шкала аудио/видео — §5.3, не выдумывать свою!).
        const QByteArray frame = Proto::pack(
            Proto::AUDIO_CODED, flags, Proto::CODEC_OPUS,
            quint64(m_audioClockMs), body);
        emit packetReady(frame);
        emit txAudio(false, frame.size());
        m_audioClockMs += kFrameMs;   // следующий кадр — ровно на 20 мс позже
    }
}

// ---------- звук демонстрации ----------

void AudioWorker::startScreenAudio() {
    int err = 0;
    // Не VOIP: здесь музыка и видео, а не речь. OPUS_APPLICATION_AUDIO с
    // сигналом «музыка» и большим битрейтом — иначе фонограмма превращается в
    // кашу, ради которой всё и затевалось. Стерео: приёмник, который умеет
    // только моно, сведёт его сам — так устроен декодер Opus.
    m_scrEnc = opus_encoder_create(kRate, kRxChannels, OPUS_APPLICATION_AUDIO, &err);
    if (err != OPUS_OK || !m_scrEnc) {
        qWarning() << "AudioWorker: opus_encoder_create (экран) =" << err;
        m_scrEnc = nullptr;
        return;
    }
    opus_encoder_ctl(m_scrEnc, OPUS_SET_BITRATE(kScreenAudioBitrate));
    opus_encoder_ctl(m_scrEnc, OPUS_SET_SIGNAL(OPUS_SIGNAL_MUSIC));
    m_scrClockMs = 0;
    // Цель задаём ДО запуска: она читается при активации клиента WASAPI.
    m_scrCapture->setTarget(m_scrPid);
    m_scrCapture->start();
}

void AudioWorker::stopScreenAudio() {
    if (m_scrCapture) m_scrCapture->stop();
    if (m_scrEnc) {
        opus_encoder_destroy(m_scrEnc);
        m_scrEnc = nullptr;
    }
    m_scrClockMs = 0;
}

// Готовый кадр 20 мс от захвата: стерео, уже нарезан по 960 отсчётов.
void AudioWorker::onScreenPcm(const QByteArray& pcm, qint64 wallMs) {
    if (!m_scrEnc || pcm.size() != kRxFrameBytes) return;
    // Фонограмму никто не принимает (см. onCaptured про m_demandVoice). Часы
    // этой полосы подтянутся к стенным сами, когда кадры пойдут снова.
    if (!m_demandScrAudio) return;

    // Отправляем как есть, ничего не приглушая: громкость этой полосы крутит
    // КАЖДЫЙ слушатель у себя (screenVolume, см. mixInto). Пока ручка была
    // здесь, ведущий решал за всю комнату сразу — а расслышать за фонограммой
    // разговор хотят не все и не одновременно.
    const opus_int16* samples = reinterpret_cast<const opus_int16*>(pcm.constData());

    // Метки — та же монотонная схема, что у микрофона: кадр ровно на 20 мс
    // позже предыдущего, подтяжка к стенным часам только при расхождении.
    if (m_scrClockMs == 0 || qAbs(wallMs - m_scrClockMs) > 200) m_scrClockMs = wallMs;

    unsigned char packet[1500];
    const int bytes = opus_encode(m_scrEnc, samples, kFrameSamples,
                                  packet, int(sizeof(packet)));
    if (bytes <= 0) { qWarning() << "AudioWorker: opus_encode (экран) =" << bytes; return; }

    QByteArray body(reinterpret_cast<const char*>(packet), bytes);
    quint8 flags = 0;
    if (m_cipher->active()) {                       // см. onCaptured
        body = m_cipher->seal(Proto::SCREEN_AUDIO, Proto::CODEC_OPUS, body);
        if (body.isEmpty()) { m_scrClockMs += kFrameMs; return; }
        flags = Proto::FLAG_ENCRYPTED;
    }

    const QByteArray frame = Proto::pack(
        Proto::SCREEN_AUDIO, flags, Proto::CODEC_OPUS, quint64(m_scrClockMs), body);
    emit packetReady(frame);
    emit txAudio(true, frame.size());   // цена демонстрации — вместе со звуком
    m_scrClockMs += kFrameMs;
}

void AudioWorker::setScreenLive(bool on) {
    if (m_scrLive == on) return;
    m_scrLive = on;
    if (on) m_scrLiveTimer->start();
    else    m_scrLiveTimer->stop();
    emit screenLive(on);
}

// ---------- воспроизведение ----------

void AudioWorker::startPlayback() {
    if (m_outDev.isNull()) { qWarning() << "AudioWorker: устройств вывода нет"; return; }

    // Стерео, если устройство его умеет (в shared-режиме Windows умеет почти
    // всегда); иначе сводим в моно сами, в mixOneFrame.
    m_outCh = m_outDev.isFormatSupported(confFormat(2)) ? 2 : 1;
    m_sink = new QAudioSink(m_outDev, confFormat(m_outCh), this);
    // Потолок задержки вывода ~200 мс (10 кадров). Больше — эхо-канал
    // разговора «на секунду позже»; меньше — хрупко к загрузке системы.
    m_sink->setBufferSize(outFrameBytes() * 10);
    m_out = m_sink->start();          // push-режим: мы пишем, синк играет
    m_pumpTimer->start();
}

void AudioWorker::stopPlayback() {
    if (m_pumpTimer) m_pumpTimer->stop();
    if (m_sink) {
        m_sink->stop();
        m_sink->deleteLater();
        m_sink = nullptr;
        m_out = nullptr;
    }
    if (m_aec) m_aec->dropPlayback();   // динамики замолчали — отклик с нуля
    resetPeers();
}

void AudioWorker::destroyPeers(QHash<quint32, Peer>& peers) {
    for (auto it = peers.begin(); it != peers.end(); ++it) {
        if (it->dec) opus_decoder_destroy(it->dec);
        // Замок снимаем явно: участник мог уйти запертым, а его плитка в
        // интерфейсе живёт своей жизнью и сама об этом не узнает.
        setLocked(*it, it.key(), false);
    }
    peers.clear();
}

void AudioWorker::setLocked(Peer& p, quint32 sender, bool locked) {
    if (p.locked == locked) return;
    p.locked = locked;
    emit peerLocked(qint64(sender), locked);
}

// Каждый join_ok — в т.ч. РЕКОННЕКТ: всё накопленное до обрыва — мусор,
// а у анонимов после реконнекта ещё и все id новые (§2.3 гайда).
void AudioWorker::resetPeers() {
    destroyPeers(m_peers);
    destroyPeers(m_scrPeers);
    setScreenLive(false);
    QMutexLocker lock(&m_phLock);
    m_playheads.clear();
    m_scrPlayheads.clear();
}

void AudioWorker::dropPeer(qint64 id) {
    const quint32 key = quint32(id);
    auto it = m_peers.find(key);
    if (it != m_peers.end()) {
        if (it->dec) opus_decoder_destroy(it->dec);
        setLocked(*it, key, false);
        m_peers.erase(it);
    }
    auto sit = m_scrPeers.find(key);
    if (sit != m_scrPeers.end()) {
        if (sit->dec) opus_decoder_destroy(sit->dec);
        setLocked(*sit, key, false);
        m_scrPeers.erase(sit);
    }
    forgetPlayhead(key);
}

void AudioWorker::onFrame(const QByteArray& d) {
    Proto::FrameV2 f;
    if (!Proto::unpack(d, f)) return;                 // мусор короче заголовка

    // Две звуковые полосы: голос участника и звук его демонстрации. Всё
    // остальное сюда не доезжает — транспорт развёл полосы по потокам.
    const bool isScreen = (f.type == Proto::SCREEN_AUDIO);
    if (f.type != Proto::AUDIO_CODED && !isScreen) return;
    if (f.codec != Proto::CODEC_OPUS) return;         // незнакомый кодек — молча мимо
    if (!m_out) return;                               // не играем — не тратим CPU

    QHash<quint32, Peer>& peers = isScreen ? m_scrPeers : m_peers;
    Peer& p = peers[f.sender];                        // operator[] создаст пустого

    // Сквозное шифрование. Не открылось — у собеседника другой ключ (или его
    // нет вовсе): три кадра подряд, и об этом говорим наверх, чтобы человек
    // видел причину тишины, а не гадал. Кадр без флага — просто открытый:
    // собеседник вещает без шифрования, и «замок» тут ни при чём.
    if (f.flags & Proto::FLAG_ENCRYPTED) {
        const QByteArray plain = m_cipher->open(f.type, f.codec, f.payload);
        if (plain.isEmpty()) {
            if (++p.cryptoFails >= 3) setLocked(p, f.sender, true);
            return;
        }
        f.payload = plain;
    }
    p.cryptoFails = 0;
    setLocked(p, f.sender, false);

    if (!p.dec) {
        int err = 0;
        p.dec = opus_decoder_create(kRate, kRxChannels, &err);
        if (err != OPUS_OK) { peers.remove(f.sender); return; }
    }

    // Счёт opus_decode — в отсчётах НА КАНАЛ: 960 и для моно, и для стерео.
    QByteArray chunk(kRxFrameBytes, 0);
    const int samples = opus_decode(p.dec,
        reinterpret_cast<const unsigned char*>(f.payload.constData()),
        f.payload.size(),
        reinterpret_cast<opus_int16*>(chunk.data()), kFrameSamples, 0);
    if (samples != kFrameSamples) return;             // битый/нестандартный кадр

    const qint64 now = QDateTime::currentMSecsSinceEpoch();

    // Подсветка говорящего: RMS по кадру (каждый 16-й сэмпл — достаточно).
    // Только для голоса: громкая музыка из демонстрации не должна зажигать
    // рамку «говорит» вокруг плитки ведущего.
    //
    // Вероятности речи здесь взять негде — звук приезжает кодированным, а
    // гонять каждого участника через сеть RNNoise значило бы платить
    // процентом ядра за человека. Поэтому громкость, но относительно ЕГО
    // шумовой полки: абсолютный порог не знает ни как громко говорит этот
    // конкретный собеседник, ни какой у него фон, а участники все разные.
    if (!isScreen) {
        const qint16* s = reinterpret_cast<const qint16*>(chunk.constData());
        double sum = 0; int n = 0;
        for (int i = 0; i < kFrameSamples; i += 16) {
            // Полусумма каналов: у голоса они равны, у стерео-музыки один
            // канал может молчать, пока играет другой.
            const double v = (qint32(s[i * 2]) + s[i * 2 + 1]) / 65536.0;
            sum += v * v; ++n;
        }
        const qreal rms = n ? qSqrt(sum / n) : 0;
        // Кадр в пару байт — это Opus, ужавший молчание (DTX): вердикт самого
        // отправителя о собственном сигнале, и он вернее любого измерения на
        // нашей стороне. Полку при этом кормим дальше — распакованный кадр
        // несёт комфортный шум, то есть ровно уровень его комнаты.
        const bool dtx = f.payload.size() <= 2;
        // У бота речи нет — есть музыка, и детектор «громче своей же полки» на
        // ней врёт: ровный трек сам становится полкой, и рамка гаснет посреди
        // песни. Поэтому вопрос проще: звучит или нет (порог около −50 дБ).
        const bool speech = m_bots.contains(f.sender)
            ? (rms > 0.003 && !dtx)
            : (n && p.gate.feed(rms) && !dtx);
        if (dtx) p.gate.reset();
        // Окно подсветки — 450 мс, поэтому дёргать GUI чаще, чем раз в 150 мс,
        // смысла нет (а кадров приходит полсотни в секунду).
        if (speech && now - p.lastSpokeAt >= 150) {
            p.lastSpokeAt = now;
            emit speaking(qint64(f.sender));
        }
    }

    // Часы звука этого участника — по ним VideoEngine придержит обогнавшее видео.
    p.lastTs = qint64(f.ts);
    p.lastTsAt = now;
    if (isScreen) { m_scrRxAt = now; setScreenLive(true); }

    p.queue.append(chunk);
    // Лаг раздулся (сеть отдала пачку, отправитель залип) — срезаем, оставляя
    // ровно текущий запас: копить дальше значит разговаривать с задержкой.
    if (p.queue.size() > p.prebuf + 9)
        while (p.queue.size() > p.prebuf + 3)
            p.queue.removeFirst();

    // Часы обеих полос обновляем на каждом кадре: pump() делает это раз в
    // 10 мс, но кадр, только что приехавший по сети, несёт более свежую метку,
    // а по ней придерживается картинка.
    publishPlayheads();
}

// ---------- микс и вывод ----------

// Сколько миллисекунд звука ещё не проиграно из QAudioSink.
int AudioWorker::sinkQueuedMs() const {
    if (!m_sink) return 0;
    const int queued = m_sink->bufferSize() - m_sink->bytesFree();
    return queued > 0 ? queued / outFrameBytes() * kFrameMs : 0;
}

int AudioWorker::outFrameBytes() const { return kFrameBytes * m_outCh; }

// Каждые 10 мс: пока синк готов взять целый кадр — отдаём кадр микса.
void AudioWorker::pump() {
    if (!m_sink || !m_out) return;
    // Доливаем не «сколько влезет», а до цели ~60 мс: всё, что лежит в синке
    // сверх этого, — задержка, которую слышно как «собеседник отвечает позже».
    const int frameBytes = outFrameBytes();
    const int target = frameBytes * kSinkTargetFrames;
    while (m_sink->bytesFree() >= frameBytes
           && (m_sink->bufferSize() - m_sink->bytesFree()) < target) {
        QByteArray monoRef;
        const QByteArray frame = mixOneFrame(m_aec ? &monoRef : nullptr);
        m_out->write(frame);
        // Ровно этот кадр — с громкостью и «общим звуком» — услышит микрофон:
        // эхоподавителю он нужен как опорный (см. EchoCanceller.h). Вместе с
        // ним отдаём остаток синка ПОСЛЕ записи: разница «записано минус
        // остаток» — это сэмплы, которые динамики уже отыграли, и по ней
        // эхоподавитель ловит дрейф часов двух устройств.
        //
        // Опорный сигнал — моно-сведение кадра: микрофон один, и эхо в нём —
        // сумма обоих динамиков. Остаток считаем в отсчётах, а не в сэмплах:
        // у стерео на отсчёт уходит четыре байта.
        if (m_aec) {
            const int queued = (m_sink->bufferSize() - m_sink->bytesFree()) / (2 * m_outCh);
            m_aec->playback(monoRef, queued);
        }
    }
    publishPlayheads();
}

// Один кадр (20 мс, стерео) — сумма всех «играющих» участников с клампом.
// Никто не играет — кадр тишины (нули): динамики любят непрерывность.
QByteArray AudioWorker::mixOneFrame(QByteArray* monoRef) {
    qint32 acc[kRxSamples] = {};                      // 32 бита: сумма не переполнится
    const qint64 now = QDateTime::currentMSecsSinceEpoch();

    // Голоса и звук демонстраций подмешиваются одинаково — разница в том, что у
    // второй полосы свои декодеры, свои буферы и своя громкость: фонограмма
    // может заглушать разговор, и убавляет её тот, кому мешает, а не ведущий.
    mixInto(acc, m_peers, 1.0, now, true);
    // Полоса экрана: громкость у каждого ведущего своя (ручка на его сцене),
    // общего множителя полосы нет.
    mixInto(acc, m_scrPeers, 1.0, now, true, true);

    // Громкость воспроизведения из настроек (0..2) — на итоговый микс.
    // «Общий звук» выключен — выход в ноль, но очереди выше мы уже вычерпали:
    // декодеры, часы звука и подсветка «говорит» продолжают жить.
    const qreal vol = m_outputMuted ? 0.0 : m_volGain;

    QByteArray out(outFrameBytes(), 0);
    qint16* o = reinterpret_cast<qint16*>(out.data());
    qint16* ref = nullptr;
    if (monoRef) {
        monoRef->resize(kFrameBytes);
        ref = reinterpret_cast<qint16*>(monoRef->data());
    }
    for (int i = 0; i < kFrameSamples; ++i) {
        const qint32 l = qBound<qint32>(-32768, qint32(acc[i * 2] * vol), 32767);      // кламп в Int16
        const qint32 r = qBound<qint32>(-32768, qint32(acc[i * 2 + 1] * vol), 32767);
        const qint16 mono = qint16((l + r) / 2);
        if (m_outCh == 2) { o[i * 2] = qint16(l); o[i * 2 + 1] = qint16(r); }
        else              o[i] = mono;       // устройство без стерео — сводим сами
        if (ref) ref[i] = mono;
    }
    return out;
}

void AudioWorker::mixInto(qint32* acc, QHash<quint32, Peer>& peers, qreal gain, qint64 now,
                          bool perPeer, bool screenLane) {
    for (auto it = peers.begin(); it != peers.end(); ++it) {
        Peer& p = it.value();
        // Личная громкость участника — множителем к полосе. Считается ЗДЕСЬ, а
        // не в кодеке: подсветка «говорит» и часы для синхронизации губ берутся
        // до неё, поэтому приглушённый собеседник продолжает подсвечиваться, а
        // его видео не разъезжается со звуком.
        const QHash<quint32, qreal>& gains = screenLane ? m_scrPeerGain : m_peerGain;
        const qreal g = perPeer ? gain * gains.value(it.key(), 1.0) : gain;
        if (!p.playing) {
            if (p.queue.size() >= p.prebuf) {          // предбуфер набран
                p.playing = true;
                p.plcRun = 0;
                p.calmSince = now;
            } else continue;                           // ещё копит — молчит
        }

        QByteArray chunk;
        if (!p.queue.isEmpty()) {
            chunk = p.queue.takeFirst();
            p.plcRun = 0;
            // Давно играем ровно — осторожно возвращаем запас к минимуму:
            // задержка, набранная на одном провале, иначе осталась бы навсегда.
            if (p.prebuf > kPrebufMin && now - p.calmSince > kCalmMs) {
                --p.prebuf;
                p.calmSince = now;
            }
        } else {
            // Очередь пуста. Раньше здесь начиналась тишина и добуферизация —
            // на слух это провал и щелчок. Opus умеет досочинить кадр по
            // предыдущему (packet loss concealment): короткий разрыв становится
            // глухим «пф», которого почти не замечают.
            if (!p.dec || p.plcRun >= kPlcMaxRun || now - p.lastTsAt > 700) {
                p.playing = false;                     // поток и правда кончился
                continue;
            }
            chunk = QByteArray(kRxFrameBytes, 0);
            const int n = opus_decode(p.dec, nullptr, 0,
                reinterpret_cast<opus_int16*>(chunk.data()), kFrameSamples, 0);
            if (n != kFrameSamples) { p.playing = false; continue; }
            if (++p.plcRun == 1) {
                // Первый провал в серии: значит запаса не хватило. Добавляем —
                // и следующий такой же провал уже никто не услышит.
                p.prebuf = qMin(p.prebuf + 2, kPrebufMax);
                p.calmSince = now;
            }
        }

        const qint16* s = reinterpret_cast<const qint16*>(chunk.constData());
        for (int i = 0; i < kRxSamples; ++i)
            acc[i] += qint32(s[i] * g);                // микс = сложение волн
    }
}

// ---------- часы звука наружу ----------

void AudioWorker::publishPlayheads() {
    const int sink = sinkQueuedMs();
    QMutexLocker lock(&m_phLock);
    for (auto it = m_peers.cbegin(); it != m_peers.cend(); ++it)
        m_playheads[it.key()] = { it->lastTs, it->lastTsAt,
                                  int(it->queue.size()) * kFrameMs + sink };
    // Часы демонстрации считаются ровно так же и из тех же составляющих:
    // очередь этой полосы плюс общий буфер звуковой карты. Своя очередь у неё
    // отдельная (m_scrPeers), поэтому и запас не тот, что у голоса.
    for (auto it = m_scrPeers.cbegin(); it != m_scrPeers.cend(); ++it)
        m_scrPlayheads[it.key()] = { it->lastTs, it->lastTsAt,
                                     int(it->queue.size()) * kFrameMs + sink };
}

void AudioWorker::forgetPlayhead(quint32 id) {
    QMutexLocker lock(&m_phLock);
    m_playheads.remove(id);
    m_scrPlayheads.remove(id);
}

// Общая арифметика для обеих полос: какой МЕТКЕ отправителя соответствует
// звук, который слышно прямо сейчас.
qint64 AudioWorker::headOf(const QHash<quint32, Playhead>& map,
                           QMutex& lock, quint32 id) {
    Playhead ph;
    {
        QMutexLocker guard(&lock);
        const auto it = map.constFind(id);
        if (it == map.constEnd()) return 0;
        ph = *it;
    }
    if (ph.lastTs == 0) return 0;
    const qint64 age = QDateTime::currentMSecsSinceEpoch() - ph.lastTsAt;
    if (age > 700) return 0;      // звук иссяк (мик выключили) — не держим видео
    // Всё, что лежит в очереди и в синке, ещё НЕ прозвучало — значит слышимый
    // сейчас звук соответствует более ранней метке отправителя.
    return ph.lastTs - ph.bufMs + age;
}

qint64 AudioWorker::playheadMs(quint32 id) const {
    return headOf(m_playheads, m_phLock, id);
}

qint64 AudioWorker::screenPlayheadMs(quint32 id) const {
    return headOf(m_scrPlayheads, m_phLock, id);
}
