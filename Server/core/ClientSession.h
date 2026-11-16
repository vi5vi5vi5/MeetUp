#pragma once

#include <QObject>
#include <QString>
#include <QByteArray>
#include <QSet>

class QWebSocket;
class QJsonObject;
class ConferenceRoom;

// Одна сессия = одно WebSocket-соединение с клиентом.
// Оборачивает QWebSocket, хранит присвоенный сервером id, имя и текущую комнату.
// Сигналы сессии транслируют события сокета серверу, добавляя указатель на себя,
// чтобы сервер знал, от кого пришло сообщение.
class ClientSession : public QObject
{
    Q_OBJECT
public:
    explicit ClientSession(QWebSocket *socket, QObject *parent = nullptr);
    ~ClientSession() override;

    quint32 id() const { return m_id; }
    void setId(quint32 id) { m_id = id; }

    QString name() const { return m_name; }
    void setName(const QString &name) { m_name = name; }

    // Аккаунт, привязанный к соединению по куке сессии из WS-хендшейка.
    // -1 — аноним. Авторизованный получает постоянный id и имя из профиля.
    int userId() const { return m_userId; }
    QString accountName() const { return m_accountName; }
    QString login() const { return m_login; }
    int avatarVer() const { return m_avatarVer; }
    void setAccount(int userId, const QString &login,
                    const QString &displayName, int avatarVer)
    {
        m_userId = userId;
        m_login = login;
        m_accountName = displayName;
        m_avatarVer = avatarVer;
    }

    ConferenceRoom *room() const { return m_room; }
    void setRoom(ConferenceRoom *room) { m_room = room; }

    // Состояние медиа участника (сообщение "state" от клиента); раздаётся
    // остальным, чтобы вместо пустой плитки показывать заглушку и mic-off.
    bool micOn() const { return m_micOn; }
    void setMicOn(bool on) { m_micOn = on; }
    bool camOn() const { return m_camOn; }
    void setCamOn(bool on) { m_camOn = on; }

    // Кто это: пусто — человек, "bot" — программа (музыкальный бот, колонка).
    // Клиент объявляет себя сам в join; сервер только раздаёт пометку
    // остальным, чтобы те рисовали его иначе и не искали в его звуке речь.
    QString kind() const { return m_kind; }
    void setKind(const QString &kind) { m_kind = kind; }

    // ---- Подписка: что этот клиент согласен ПРИНИМАТЬ ----
    //
    // Без неё сервер шлёт всё всем. Это честно для человека за компьютером и
    // расточительно для остальных: колонке-боту чужое видео не нужно вовсе, а
    // человеку на слабом канале — камеры дороже разговора. Клиент называет,
    // какие полосы ему слать (recvMask) и чьи полосы не слать поимённо
    // (muted). Чат, список участников и служебные кадры идут всегда.
    //
    // Полос четыре, а не три: у звука демонстрации в клиентах своя громкость,
    // и выкрученный в ноль фильм не должен отнимать ещё и картинку.
    enum Lane { LaneAudio = 0, LaneCamera = 1, LaneScreen = 2, LaneScreenAudio = 3, LaneCount = 4 };
    static constexpr quint8 kAllLanes = 0x0F;

    bool wants(Lane lane, quint32 sender) const
    {
        return ((m_recvMask >> lane) & 1) && !m_recvMuted[lane].contains(sender);
    }
    quint8 recvMask() const { return m_recvMask; }
    void setRecv(quint8 mask, const QSet<quint32> muted[LaneCount])
    {
        m_recvMask = mask & kAllLanes;
        for (int i = 0; i < LaneCount; ++i)
            m_recvMuted[i] = muted[i];
    }

    // Спрос на полосы ЭТОЙ сессии как отправителя: бит стоит, пока полосу
    // хочет хотя бы один получатель. Храним последнее сказанное клиенту,
    // чтобы сообщать только перемены (см. ConferenceServer::updateDemand).
    quint8 demandMask() const { return m_demandMask; }
    void setDemandMask(quint8 mask) { m_demandMask = mask; }

    // Отправка сообщений этому клиенту.
    void sendJson(const QJsonObject &obj);
    void sendBinary(const QByteArray &data);

    // Сколько байт мы уже отдали сокету, а он ещё не сумел отправить. Это
    // единственная честная мера того, поспевает ли КОНКРЕТНЫЙ получатель:
    // канал у всех разный, а релеим мы всем одно и то же.
    qint64 pendingBytes() const;

    // ---- Замер отставания получателя ----
    //
    // pendingBytes() видит только наш собственный буфер. Между нами и
    // человеком — nginx, а у владельца сервера нередко ещё прокси-другой, и у
    // каждого звена свои буферы в ядре по нескольку мегабайт. Пока они не
    // заполнятся ВСЕ, наш буфер пуст, а человек уже смотрит прошлое.
    //
    // Поэтому меряем сквозную задержку: шлём служебный ping WebSocket, он
    // встаёт в ту же очередь, что и кадры, а pong возвращается по встречному,
    // свободному направлению. Время до ответа — это и есть глубина очереди к
    // получателю, сколько бы звеньев её ни держало. Отвечают на ping и браузер,
    // и QWebSocket сами, клиентам для этого ничего знать не нужно.
    //
    // probe() зовёт сервер по таймеру (раз в kProbeIntervalMs): шлёт ping, если
    // прошлый уже вернулся, и заодно отмечает, как давно держится отставание.
    void probe(qint64 nowMs);
    // На сколько миллисекунд получатель сейчас отстаёт от своей обычной
    // задержки. 0 — не отстаёт или ещё ни разу не ответил (тогда судим только
    // по pendingBytes: клиент, не умеющий pong, не должен остаться без видео).
    int lagMs(qint64 nowMs) const;
    // Отстаёт УСТОЙЧИВО: дольше kLagHoldMs подряд либо сразу очень глубоко.
    // Одного замера мало: опорный кадр демонстрации — это сотни килобайт
    // разом, и на небыстром канале он сам даёт всплеск в те же сотни
    // миллисекунд. Резать поток на каждом таком всплеске значило бы просить
    // новый опорный кадр в ответ на предыдущий — и так по кругу.
    bool lagging(qint64 nowMs) const
    {
        // Текущее отставание сверяем заново: отметку «с какого момента»
        // обновляет таймер, и между его тиками она может быть уже неправдой —
        // получатель догнал, а мы по старой отметке прервали бы ему поток
        // сразу после опорного кадра.
        const int lag = lagMs(nowMs);
        return lag > kLagDeepMs
            || (lag > kLagHighMs && m_lagHighSinceMs != 0
                && nowMs - m_lagHighSinceMs >= kLagHoldMs);
    }
    // Очередь разошлась — можно возобновлять поток с опорного кадра.
    bool caughtUp(qint64 nowMs) const { return lagMs(nowMs) <= kLagCalmMs; }

    static constexpr int kProbeIntervalMs = 100;
    static constexpr int kLagHighMs = 350;    // выше — «отстаёт»…
    static constexpr int kLagHoldMs = 700;    // …если держится столько подряд
    static constexpr int kLagDeepMs = 1500;   // а столько — уже без выдержки
    static constexpr int kLagCalmMs = 150;    // ниже — «догнал»

    // ---- Прерванные потоки видео ----
    //
    // Уронив кадр, обязаны ронять и все следующие до опорного: дельта-кадр без
    // предыдущего декодер разберёт в мусор и не заметит этого (номеров кадров
    // в протоколе нет). Здесь — пометка «этому получателю поток такого-то
    // отправителя прерван». Полос две: камера и экран.
    bool streamBroken(quint32 sender, bool screen) const
    {
        return m_broken.contains(streamKey(sender, screen));
    }
    void setStreamBroken(quint32 sender, bool screen, bool broken)
    {
        if (broken) m_broken.insert(streamKey(sender, screen));
        else        m_broken.remove(streamKey(sender, screen));
    }
    void clearBrokenStreams() { m_broken.clear(); }

    // ---- Ограничители частоты обращений К ЭТОЙ сессии как к отправителю ----
    // true — пора (и отметка времени обновлена); false — ещё рано.
    bool takeKeyReqSlot(bool screen, qint64 nowMs, int gapMs)
    {
        return takeSlot(m_lastKeyReqMs[screen ? 1 : 0], nowMs, gapMs);
    }
    bool takeCongestionSlot(bool screen, qint64 nowMs, int gapMs)
    {
        return takeSlot(m_lastCongestionMs[screen ? 1 : 0], nowMs, gapMs);
    }

    // Вежливое закрытие сокета; disconnected придёт обычным путём.
    void close();

signals:
    void textReceived(ClientSession *self, const QString &text);
    void binaryReceived(ClientSession *self, const QByteArray &data);
    void disconnected(ClientSession *self);

private slots:
    void onTextMessageReceived(const QString &text);
    void onBinaryMessageReceived(const QByteArray &data);
    void onSocketDisconnected();
    void onPong(quint64 elapsedMs, const QByteArray &payload);

private:
    static quint64 streamKey(quint32 sender, bool screen)
    {
        return (quint64(sender) << 1) | (screen ? 1 : 0);
    }
    static bool takeSlot(qint64 &last, qint64 nowMs, int gapMs)
    {
        if (last != 0 && nowMs - last < gapMs)
            return false;
        last = nowMs;
        return true;
    }

    QSet<quint64> m_broken;             // прерванные потоки видео (см. выше)
    qint64 m_lastKeyReqMs[2] = {0, 0};      // [камера, экран]
    qint64 m_lastCongestionMs[2] = {0, 0};

    // Замер отставания. Свой счётчик и своя метка времени, а не elapsedTime из
    // сигнала pong: тот отсчитывается от ПОСЛЕДНЕГО ping, и опоздавший ответ на
    // предыдущий дал бы ложно маленькое число.
    quint32 m_probeSeq = 0;
    qint64 m_probeSentMs = 0;           // 0 — ответ получен, можно слать следующий
    int m_rttMs = 0;                    // последний замер
    int m_rttBaseMs = -1;               // обычная задержка этого человека; -1 — ещё не знаем
    qint64 m_lagHighSinceMs = 0;        // с какого момента отставание выше kLagHighMs; 0 — не выше

    QWebSocket *m_socket;
    quint32 m_id = 0;
    QString m_name;
    int m_userId = -1;                  // id аккаунта; -1 — аноним
    QString m_login;                    // логин аккаунта (списки допуска алиасов)
    QString m_accountName;              // отображаемое имя из профиля
    int m_avatarVer = 0;                // версия аватарки на момент подключения
    ConferenceRoom *m_room = nullptr;   // nullptr до join
    bool m_micOn = true;
    bool m_camOn = true;
    QString m_kind;                     // "" — человек, "bot" — программа
    quint8 m_recvMask = kAllLanes;      // какие полосы слать (бит = Lane)
    QSet<quint32> m_recvMuted[LaneCount];   // чьи полосы не слать поимённо
    // Клиент, не слышавший от нас про спрос, считает, что нужен всем, —
    // с того же и начинаем, иначе первое сообщение было бы лишним.
    quint8 m_demandMask = kAllLanes;
};
