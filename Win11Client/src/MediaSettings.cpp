#include "MediaSettings.h"
#include "HotkeySpec.h"
#include <QMediaDevices>
#include <QSettings>
#include <QDateTime>
#include <QtMath>

// Идентификатор устройства в настройках: id() устройства — бинарный QByteArray,
// в QSettings и QML он ездит как base64-строка.
static QString devId(const QByteArray& id) { return QString::fromLatin1(id.toBase64()); }

static const char* kGroup = "av";
const char* MediaSettings::group() { return kGroup; }

// Потолок битрейта демонстрации: "auto" либо кбит/с строкой. Список закрытый —
// значение приходит из выпадающего списка, а из чужого файла настроек может
// прийти что угодно.
static bool knownScreenBitrate(const QString& b) {
    static const QStringList kAll{ "auto", "500", "1000", "2000", "5000",
                                   "10000", "20000", "40000", "80000" };
    return kAll.contains(b);
}

// Порог авто-сброса приёма: ноль — выключено, иначе в пределах шкалы
// ползунка. Ниже 300 мс хранить незачем: один опорный кадр демонстрации сам
// по себе даёт всплеск в сотни миллисекунд, и порог ниже сбрасывал бы поток
// на каждом из них.
static int clampAutoReset(int ms) {
    if (ms <= 0) return 0;
    return qBound(300, ms, 10000);
}

MediaSettings::MediaSettings(QObject* parent) : QObject(parent) {
    QSettings s;
    s.beginGroup(kGroup);
    m_micId = s.value("micId").toString();
    m_camId = s.value("camId").toString();
    m_outId = s.value("outId").toString();
    m_volume = qBound(0, s.value("volume", 100).toInt(), 200);
    m_sensitivity = qBound(0, s.value("sens", 100).toInt(), 200);
    m_noiseSuppression = s.value("noiseSuppression", true).toBool();
    m_autoGain = s.value("autoGain", true).toBool();
    m_echoCancel = s.value("echoCancel", true).toBool();
    // Ползунок при включённом автоусилении показывает не сохранённое число, а
    // то, что насчитает AutoGain на живом звуке. До первого кадра показать
    // нечего — берём ручное значение, с него автоусиление и стартует.
    m_agcSensitivity = m_sensitivity;
    const QStringList levels{"low", "med", "high"};
    m_camQuality = s.value("qCam", "med").toString();
    if (!levels.contains(m_camQuality)) m_camQuality = "med";
    m_audioQuality = s.value("qAudio", "med").toString();
    if (!levels.contains(m_audioQuality)) m_audioQuality = "med";
    const QStringList resList{"360", "480", "720", "1080", "src"};
    m_screenRes = s.value("screenRes", "720").toString();
    if (!resList.contains(m_screenRes)) m_screenRes = "720";
    // ЗАМЕТКА НА БУДУЩЕЕ: частота «Источник», по образцу разрешения. Свой
    // захват (ScreenCapturer) отдаёт кадры с частотой обновления монитора, а не
    // по таймеру, — значит на мониторе 144 или 240 Гц он честно даст столько же.
    // Само по себе это красиво, но включать такое вслепую нельзя: битрейт уйдёт
    // на уровень облачного гейминга, а приёмник (особенно веб) столько кадров в
    // секунду не разберёт. Делать вместе с этим: потолок частоты по возможностям
    // приёмников и предупреждение в интерфейсе, что это режим «для своих».
    // Пункт из разряда «когда всё остальное готово».
    m_screenFps = s.value("screenFps", 30).toInt();
    if (m_screenFps != 15 && m_screenFps != 30 && m_screenFps != 60) m_screenFps = 30;
    m_screenBitrate = s.value("screenBitrate", "auto").toString();
    if (!knownScreenBitrate(m_screenBitrate)) m_screenBitrate = "auto";
    m_screenCursor = s.value("screenCursor", true).toBool();
    // Кодеки. Значение — имя кодировщика FFmpeg; проверять его здесь не надо,
    // незнакомое просто не найдётся в каталоге и сработает как «Авто». Ключи
    // новые (codecScreen/codecCam), а не прежний screenCodec: у того значения
    // были другого рода («auto», «hevc», «av1»), и прочитать их как имена
    // кодировщиков значило бы тихо подсунуть человеку не тот выбор.
    m_screenCodec = s.value("codecScreen", "auto").toString();
    m_camCodec = s.value("codecCam", "auto").toString();
    m_txBuffer = s.value("txBuffer", true).toBool();
    // Ключ rxBuffer прежних версий не читаем: выключателя больше нет, а его
    // «выкл» означало бы теперь совсем другое поведение.
    m_rxAutoResetMs = clampAutoReset(s.value("rxAutoResetMs", 1000).toInt());
    m_screenAudio = s.value("screenAudio", false).toBool();
    // Общей громкости демонстрации больше нет: ручку на сцене переделали на
    // личную громкость ведущего, а старое значение осталось множителем без
    // единого места в интерфейсе. Кто однажды нажал «выкл» на старой сцене,
    // слышал тишину навсегда. Подчищаем ключ, чтобы не всплыл снова.
    s.remove("screenVolume");
    m_uiSounds = s.value("uiSounds", true).toBool();
    m_mirrorSelf = s.value("mirrorSelf", true).toBool();
    m_perPage = s.value("perPage", 9).toInt();
    if (m_perPage != 6 && m_perPage != 9 && m_perPage != 12) m_perPage = 9;
    m_showSelf = s.value("showSelf", true).toBool();
    m_hideNoVideo = s.value("hideNoVideo", false).toBool();
    m_recvCameras = s.value("recvCameras", true).toBool();
    m_recvScreens = s.value("recvScreens", true).toBool();
    m_autoPip = s.value("autoPip", false).toBool();
    m_linkPreviews = s.value("linkPreviews", true).toBool();
    m_linkPreviewsE2E = s.value("linkPreviewsE2E", false).toBool();
    // Через normalize — в файле может лежать текст QKeySequence от прежней
    // версии ("Ctrl+D", "Num+5"); что переносится, то переносится, остальное
    // молча очищается и назначается заново.
    m_keyMic = HotkeySpec::normalize(s.value("keyMic").toString());
    m_keySound = HotkeySpec::normalize(s.value("keySound").toString());
    m_keyCam = HotkeySpec::normalize(s.value("keyCam").toString());
    m_keyShare = HotkeySpec::normalize(s.value("keyShare").toString());
    m_keyFull = HotkeySpec::normalize(s.value("keyFull").toString());
    m_keyLeave = HotkeySpec::normalize(s.value("keyLeave").toString());
    // Значение по умолчанию — только пока ключа нет вовсе: очищенный человеком
    // бинд лежит пустой строкой и таким и остаётся.
    m_keyFade = HotkeySpec::normalize(s.value("keyFade", "Ctrl+Alt").toString());
    m_keyThrough = HotkeySpec::normalize(s.value("keyThrough").toString());
    m_keyDim = HotkeySpec::normalize(s.value("keyDim").toString());
    m_keyShow = HotkeySpec::normalize(s.value("keyShow").toString());
    m_keyTheme = HotkeySpec::normalize(s.value("keyTheme").toString());
    m_pipOpacity = qBound(0, s.value("pipOpacity", 100).toInt(), 100);
    m_enterSends = s.value("enterSends", true).toBool();
    m_foldCode = s.value("foldCode", true).toBool();
    m_hideFromCapture = s.value("hideFromCapture", false).toBool();
    m_pushToTalk = s.value("pushToTalk", false).toBool();
    // Режим разработчика не наследуется от «когда-то включал»: он сохраняется,
    // как и всё остальное, но по умолчанию выключен — иначе первый же запуск у
    // нового человека встречал бы его кодеками и диагностикой.
    m_devMode = s.value("devMode", false).toBool();
    s.endGroup();

    // Горячее подключение/отключение устройств: списки в модалке живые.
    m_devices = new QMediaDevices(this);
    connect(m_devices, &QMediaDevices::audioInputsChanged, this, &MediaSettings::devicesChanged);
    connect(m_devices, &QMediaDevices::audioOutputsChanged, this, &MediaSettings::devicesChanged);
    connect(m_devices, &QMediaDevices::videoInputsChanged, this, &MediaSettings::devicesChanged);
}

void MediaSettings::save(const QString& key, const QVariant& value) {
    QSettings s;
    s.beginGroup(kGroup);
    s.setValue(key, value);
    s.endGroup();
}

// ---------- списки устройств ----------

template <typename Dev>
static QVariantList listDevices(const QList<Dev>& devs, const QString& defaultLabel) {
    QVariantList out;
    QVariantMap def;
    def["id"] = "";
    def["label"] = defaultLabel;
    out.append(def);
    for (const Dev& d : devs) {
        QVariantMap m;
        m["id"] = devId(d.id());
        m["label"] = d.description();
        out.append(m);
    }
    return out;
}

QVariantList MediaSettings::micDevices() const {
    return listDevices(QMediaDevices::audioInputs(), QStringLiteral("Системный по умолчанию"));
}
QVariantList MediaSettings::camDevices() const {
    return listDevices(QMediaDevices::videoInputs(), QStringLiteral("Системная по умолчанию"));
}
QVariantList MediaSettings::outDevices() const {
    return listDevices(QMediaDevices::audioOutputs(), QStringLiteral("Системные по умолчанию"));
}

// ---------- сеттеры ----------

void MediaSettings::setMicId(const QString& id) {
    if (m_micId == id) return;
    m_micId = id;
    save("micId", id);
    emit micIdChanged();
}
void MediaSettings::setCamId(const QString& id) {
    if (m_camId == id) return;
    m_camId = id;
    save("camId", id);
    emit camIdChanged();
}
void MediaSettings::setOutId(const QString& id) {
    if (m_outId == id) return;
    m_outId = id;
    save("outId", id);
    emit outIdChanged();
}
void MediaSettings::setVolume(int v) {
    v = qBound(0, v, 200);
    if (m_volume == v) return;
    m_volume = v;
    save("volume", v);
    emit volumeChanged();
}
void MediaSettings::setSensitivity(int v) {
    v = qBound(0, v, 200);
    if (m_sensitivity == v) return;
    m_sensitivity = v;
    save("sens", v);
    emit sensitivityChanged();
}
void MediaSettings::setCamQuality(const QString& q) {
    if (m_camQuality == q || (q != "low" && q != "med" && q != "high")) return;
    m_camQuality = q;
    save("qCam", q);
    emit camQualityChanged();
}
void MediaSettings::setScreenRes(const QString& r) {
    if (m_screenRes == r) return;
    if (r != "360" && r != "480" && r != "720" && r != "1080" && r != "src") return;
    m_screenRes = r;
    save("screenRes", r);
    emit screenResChanged();
}
void MediaSettings::setScreenFps(int fps) {
    if (m_screenFps == fps) return;
    if (fps != 15 && fps != 30 && fps != 60) return;
    m_screenFps = fps;
    save("screenFps", fps);
    emit screenFpsChanged();
}

void MediaSettings::setScreenBitrate(const QString& b) {
    if (m_screenBitrate == b || !knownScreenBitrate(b)) return;
    m_screenBitrate = b;
    save("screenBitrate", b);
    emit screenBitrateChanged();
}

void MediaSettings::setScreenCodec(const QString& id) {
    if (m_screenCodec == id) return;
    m_screenCodec = id;
    save("codecScreen", id);
    emit screenCodecChanged();
}

void MediaSettings::setCamCodec(const QString& id) {
    if (m_camCodec == id) return;
    m_camCodec = id;
    save("codecCam", id);
    emit camCodecChanged();
}

void MediaSettings::setTxBuffer(bool on) {
    if (m_txBuffer == on) return;
    m_txBuffer = on;
    save("txBuffer", on);
    emit txBufferChanged();
}

void MediaSettings::setRxAutoResetMs(int ms) {
    ms = clampAutoReset(ms);
    if (m_rxAutoResetMs == ms) return;
    m_rxAutoResetMs = ms;
    save("rxAutoResetMs", ms);
    emit rxAutoResetMsChanged();
}

void MediaSettings::setScreenCursor(bool on) {
    if (m_screenCursor == on) return;
    m_screenCursor = on;
    save("screenCursor", on);
    emit screenCursorChanged();
}

void MediaSettings::setNoiseSuppression(bool on) {
    if (m_noiseSuppression == on) return;
    m_noiseSuppression = on;
    save("noiseSuppression", on);
    emit noiseSuppressionChanged();
    // Автоусиление гаснет и загорается вместе с шумоподавлением (см.
    // autoGain()). Сообщить об этом надо, только если человек его выбирал:
    // иначе ничего и не изменилось.
    if (m_autoGain) {
        resetAgcReadout();
        emit autoGainChanged();
    }
}

void MediaSettings::setAutoGain(bool on) {
    if (m_autoGain == on) return;
    m_autoGain = on;
    save("autoGain", on);
    resetAgcReadout();
    emit autoGainChanged();
}

void MediaSettings::setEchoCancel(bool on) {
    if (m_echoCancel == on) return;
    m_echoCancel = on;
    save("echoCancel", on);
    emit echoCancelChanged();
}

void MediaSettings::resetAgcReadout() {
    if (autoGain() || m_agcSensitivity == m_sensitivity) return;
    m_agcSensitivity = m_sensitivity;
    emit agcSensitivityChanged();
}

void MediaSettings::setUiSounds(bool on) {
    if (m_uiSounds == on) return;
    m_uiSounds = on;
    save("uiSounds", on);
    emit uiSoundsChanged();
}

void MediaSettings::setScreenAudio(bool on) {
    if (m_screenAudio == on) return;
    m_screenAudio = on;
    save("screenAudio", on);
    emit screenAudioChanged();
}

void MediaSettings::setLinkPreviews(bool on) {
    if (m_linkPreviews == on) return;
    m_linkPreviews = on;
    save("linkPreviews", on);
    emit linkPreviewsChanged();
}

void MediaSettings::setLinkPreviewsE2E(bool on) {
    if (m_linkPreviewsE2E == on) return;
    m_linkPreviewsE2E = on;
    save("linkPreviewsE2E", on);
    emit linkPreviewsE2EChanged();
}

void MediaSettings::setAutoPip(bool on) {
    if (m_autoPip == on) return;
    m_autoPip = on;
    save("autoPip", on);
    emit autoPipChanged();
}

void MediaSettings::setMirrorSelf(bool on) {
    if (m_mirrorSelf == on) return;
    m_mirrorSelf = on;
    save("mirrorSelf", on);
    emit mirrorSelfChanged();
}

// Бинды приводим к каноническому виду на входе, а не при чтении: так в файле
// настроек и в интерфейсе всегда одно и то же написание, откуда бы значение ни
// пришло (см. HotkeySpec).
void MediaSettings::setKeyMic(const QString& s) {
    const QString v = HotkeySpec::normalize(s);
    if (m_keyMic == v) return;
    const bool pttWas = pushToTalk();
    m_keyMic = v;
    save("keyMic", v);
    emit keyMicChanged();
    // Клавишу микрофона очистили или назначили заново — рация вместе с ней
    // погасла или ожила (см. pushToTalk()). Молча этого делать нельзя: тумблер
    // в настройках должен погаснуть, а GlobalHotkeys — отпустить микрофон.
    if (pushToTalk() != pttWas) emit pushToTalkChanged();
}
void MediaSettings::setKeySound(const QString& s) {
    const QString v = HotkeySpec::normalize(s);
    if (m_keySound == v) return;
    m_keySound = v;
    save("keySound", v);
    emit keySoundChanged();
}
void MediaSettings::setKeyCam(const QString& s) {
    const QString v = HotkeySpec::normalize(s);
    if (m_keyCam == v) return;
    m_keyCam = v;
    save("keyCam", v);
    emit keyCamChanged();
}
void MediaSettings::setKeyShare(const QString& s) {
    const QString v = HotkeySpec::normalize(s);
    if (m_keyShare == v) return;
    m_keyShare = v;
    save("keyShare", v);
    emit keyShareChanged();
}
void MediaSettings::setKeyFull(const QString& s) {
    const QString v = HotkeySpec::normalize(s);
    if (m_keyFull == v) return;
    m_keyFull = v;
    save("keyFull", v);
    emit keyFullChanged();
}
void MediaSettings::setKeyLeave(const QString& s) {
    const QString v = HotkeySpec::normalize(s);
    if (m_keyLeave == v) return;
    m_keyLeave = v;
    save("keyLeave", v);
    emit keyLeaveChanged();
}

void MediaSettings::setKeyFade(const QString& s) {
    const QString v = HotkeySpec::normalize(s);
    if (m_keyFade == v) return;
    m_keyFade = v;
    save("keyFade", v);
    emit keyFadeChanged();
}

void MediaSettings::setKeyThrough(const QString& s) {
    const QString v = HotkeySpec::normalize(s);
    if (m_keyThrough == v) return;
    m_keyThrough = v;
    save("keyThrough", v);
    emit keyThroughChanged();
}

void MediaSettings::setKeyDim(const QString& s) {
    const QString v = HotkeySpec::normalize(s);
    if (m_keyDim == v) return;
    m_keyDim = v;
    save("keyDim", v);
    emit keyDimChanged();
}

void MediaSettings::setKeyShow(const QString& s) {
    const QString v = HotkeySpec::normalize(s);
    if (m_keyShow == v) return;
    m_keyShow = v;
    save("keyShow", v);
    emit keyShowChanged();
}

void MediaSettings::setKeyTheme(const QString& s) {
    const QString v = HotkeySpec::normalize(s);
    if (m_keyTheme == v) return;
    m_keyTheme = v;
    save("keyTheme", v);
    emit keyThemeChanged();
}

void MediaSettings::setPipOpacity(int percent) {
    percent = qBound(0, percent, 100);
    if (m_pipOpacity == percent) return;
    m_pipOpacity = percent;
    save("pipOpacity", percent);
    emit pipOpacityChanged();
}

void MediaSettings::setEnterSends(bool on) {
    if (m_enterSends == on) return;
    m_enterSends = on;
    save("enterSends", on);
    emit enterSendsChanged();
}

void MediaSettings::setFoldCode(bool on) {
    if (m_foldCode == on) return;
    m_foldCode = on;
    save("foldCode", on);
    emit foldCodeChanged();
}

void MediaSettings::setHideFromCapture(bool on) {
    if (m_hideFromCapture == on) return;
    m_hideFromCapture = on;
    save("hideFromCapture", on);
    emit hideFromCaptureChanged();
}

void MediaSettings::rereadHideFromCapture() {
    QSettings s;
    s.beginGroup(kGroup);
    const bool on = s.value("hideFromCapture", false).toBool();
    if (m_hideFromCapture == on) return;
    m_hideFromCapture = on;
    emit hideFromCaptureChanged();
}

void MediaSettings::setPushToTalk(bool on) {
    if (m_pushToTalk == on) return;
    m_pushToTalk = on;
    save("pushToTalk", on);
    emit pushToTalkChanged();
}

// Только три значения: сетка считает столбцы как корень из числа плиток, и
// 6 / 9 / 12 дают ровные 3×2, 3×3 и 4×3. Чужое число из файла — обратно к 9.
void MediaSettings::setPerPage(int n) {
    if (n != 6 && n != 9 && n != 12) n = 9;
    if (m_perPage == n) return;
    m_perPage = n;
    save("perPage", n);
    emit perPageChanged();
}

void MediaSettings::setShowSelf(bool on) {
    if (m_showSelf == on) return;
    m_showSelf = on;
    save("showSelf", on);
    emit showSelfChanged();
}

void MediaSettings::setHideNoVideo(bool on) {
    if (m_hideNoVideo == on) return;
    m_hideNoVideo = on;
    save("hideNoVideo", on);
    emit hideNoVideoChanged();
}

void MediaSettings::setRecvCameras(bool on) {
    if (m_recvCameras == on) return;
    m_recvCameras = on;
    save("recvCameras", on);
    emit recvCamerasChanged();
}

void MediaSettings::setRecvScreens(bool on) {
    if (m_recvScreens == on) return;
    m_recvScreens = on;
    save("recvScreens", on);
    emit recvScreensChanged();
}

void MediaSettings::setDevMode(bool on) {
    if (m_devMode == on) return;
    m_devMode = on;
    save("devMode", on);
    emit devModeChanged();
}

void MediaSettings::setAudioQuality(const QString& q) {
    if (m_audioQuality == q || (q != "low" && q != "med" && q != "high")) return;
    m_audioQuality = q;
    save("qAudio", q);
    emit audioQualityChanged();
}

// ---------- разрешение устройств ----------

QAudioDevice MediaSettings::audioInput() const {
    for (const QAudioDevice& d : QMediaDevices::audioInputs())
        if (devId(d.id()) == m_micId) return d;
    return QMediaDevices::defaultAudioInput();
}
QAudioDevice MediaSettings::audioOutput() const {
    for (const QAudioDevice& d : QMediaDevices::audioOutputs())
        if (devId(d.id()) == m_outId) return d;
    return QMediaDevices::defaultAudioOutput();
}
QCameraDevice MediaSettings::camera() const {
    for (const QCameraDevice& d : QMediaDevices::videoInputs())
        if (devId(d.id()) == m_camId) return d;
    return QMediaDevices::defaultVideoInput();
}

// ---------- пресеты (методичка §5.5, как у веба) ----------

MediaSettings::CamPreset MediaSettings::camPreset() const {
    if (m_camQuality == "low")  return { 640, 360, 15, 400000 };
    if (m_camQuality == "high") return { 1920, 1080, 30, 2500000 };
    return { 1280, 720, 24, 1200000 };
}

// Экран. Ширина взята под 16:9, но она — только потолок: кадр вписывается в
// рамку по меньшей стороне, поэтому у монитора 16:10 «720p» даст 1152×720.
// «Источник» = рамка заведомо больше любого экрана, масштабирования нет.
MediaSettings::CamPreset MediaSettings::screenPreset() const {
    int w = 1280, h = 720, base = 1800000;
    if (m_screenRes == "360")       { w = 640;  h = 360;  base = 500000; }
    else if (m_screenRes == "480")  { w = 854;  h = 480;  base = 900000; }
    else if (m_screenRes == "1080") { w = 1920; h = 1080; base = 3500000; }
    else if (m_screenRes == "src")  { w = 7680; h = 4320; base = 6000000; }

    // Битрейт от частоты: вдвое больше кадров — далеко не вдвое больше данных
    // (на экране меняется малая часть картинки), поэтому коэффициенты пологие.
    const double k = m_screenFps <= 15 ? 0.7 : (m_screenFps >= 60 ? 1.6 : 1.0);
    int bitrate = int(base * k);

    // Явно выбранный потолок отменяет весь расчёт выше. Смысл настройки именно
    // в этом: расчёт исходит из «канал дорог, экономим», а у того, кто поднял
    // сервер себе домой, канал как раз дешёвый — и разумнее отдать биты, чем
    // смотреть на замыленный текст. Регулятор качества всё равно опустится
    // ниже этого потолка, если канал вдруг не потянет.
    if (m_screenBitrate != "auto") {
        bool ok = false;
        const int kbps = m_screenBitrate.toInt(&ok);
        if (ok && kbps > 0) bitrate = kbps * 1000;
    }
    return { w, h, m_screenFps, bitrate };
}

int MediaSettings::audioBitrate() const {
    if (m_audioQuality == "low")  return 16000;
    if (m_audioQuality == "high") return 64000;
    return 32000;
}

// ---------- индикатор микрофона ----------

void MediaSettings::reportMicLevel(qreal level) {
    const qint64 now = QDateTime::currentMSecsSinceEpoch();
    if (now - m_micLevelAt < 100 && level > 0) return;   // ~10 Гц достаточно
    // Значение меняем только вместе с уведомлением: присвоение до проверки
    // оставляло QML с новым числом, о котором ему никто не сказал, — полоска
    // замирала на старом делении до следующего разрешённого тика.
    m_micLevelAt = now;
    m_micLevel = level;
    emit micLevelChanged();
}

void MediaSettings::reportAgcGain(qreal gain) {
    // Округляем до шага ползунка: иначе ручка ходила бы на полделения туда-сюда
    // там, где автоусиление, по сути, стоит на месте.
    const int percent = qBound(0, int(qRound(gain * 100 / 5.0)) * 5, 10000);
    if (m_agcSensitivity == percent) return;
    m_agcSensitivity = percent;
    emit agcSensitivityChanged();
}
