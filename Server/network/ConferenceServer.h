#pragma once

#include <QObject>
#include <QSet>

#include <memory>

class QWebSocketServer;
class QTcpServer;
class QJsonObject;
class AuthService;
class ClientSession;
class ConferenceRoom;
class PersonalRoomService;
class RoomRegistry;
struct ServerConfig;

// Ядро сервера. Принимает WebSocket-соединения, заворачивает каждое в
// ClientSession, разбирает входящие сообщения и маршрутизирует их по комнатам:
//   - текст (JSON): join / chat / state;
//   - бинарь: медиа-кадры, релеятся остальным участникам комнаты.
// Комнаты создаёт HTTP API (POST /api/rooms) — join возможен только в
// существующую. Исключение — личная комната: её открывает join владельца.
// Реестром владеет main, он общий с HttpFileServer.
//
// Кука meetup_session в WS-хендшейке привязывает соединение к аккаунту:
// авторизованный участник получает постоянный id (kAccountIdBase + user id)
// и имя из профиля, аноним — очередной id со счётчика.
class ConferenceServer : public QObject
{
    Q_OBJECT
public:
    ConferenceServer(quint16 port, RoomRegistry *registry,
                     std::shared_ptr<AuthService> auth,
                     std::shared_ptr<PersonalRoomService> personalRooms,
                     const ServerConfig &config, QObject *parent = nullptr);
    ~ConferenceServer() override;

    bool isListening() const;
    quint16 port() const { return m_port; }

private slots:
    void onTcpConnection();             // принят TCP: настроить сокет, отдать на хендшейк
    void onNewConnection();             // хендшейк WebSocket пройден
    void probeSessions();               // замер отставания получателей
    void onText(ClientSession *session, const QString &text);
    void onBinary(ClientSession *session, const QByteArray &data);
    void onDisconnected(ClientSession *session);
    void purgeIdleRooms();

private:
    void handleJoin(ClientSession *session, const QJsonObject &msg);
    void handleChat(ClientSession *session, const QJsonObject &msg);
    void handleState(ClientSession *session, const QJsonObject &msg);
    void handleScreen(ClientSession *session, const QJsonObject &msg);
    void handleRecv(ClientSession *session, const QJsonObject &msg);
    // Разобрать подписку (поле recv в join или сообщение recv целиком) и
    // записать в сессию. Отсутствующее поле — «слать»: сообщение несёт
    // состояние целиком, а не поправку к прежнему.
    static void applyRecv(ClientSession *session, const QJsonObject &recv);
    // Пересчитать спрос на полосы каждого участника комнаты и сказать тем, у
    // кого он изменился (сообщение demand). Зовётся после входа, выхода и
    // смены чьей-либо подписки.
    void updateDemand(ConferenceRoom *room);
    void sendError(ClientSession *session, const QString &reason);

    // Выгнать из комнаты участника с тем же id (повторный вход с аккаунта:
    // другая вкладка или реконнект, пока старый сокет ещё не умер).
    // true — дубликат был: это реконнект, а не новый вход.
    bool dropDuplicate(ConferenceRoom *room, quint32 id);

    QTcpServer *m_tcp;                  // слушает порт (см. конструктор)
    QWebSocketServer *m_server;         // только хендшейк, сам не слушает
    RoomRegistry *m_registry;           // не владеет (общий с HTTP API)
    std::shared_ptr<AuthService> m_auth;
    std::shared_ptr<PersonalRoomService> m_personalRooms;
    const ServerConfig &m_config;       // не владеет: живёт в main дольше нас
    QSet<ClientSession *> m_sessions;   // все живые сессии (сервер — владелец)
    quint16 m_port;
    quint32 m_nextId = 1;               // раздаётся анонимам при join

    // id авторизованных живут в верхней половине диапазона quint32 —
    // счётчик анонимов туда не дотянется, коллизий нет.
    static constexpr quint32 kAccountIdBase = 0x80000000;

    // Бинарные типы кадров демонстрации экрана (см. web/assets/meetup-media.js):
    // ретранслируются только от участника, за которым закреплена демонстрация.
    static constexpr quint8 kMsgScreenCoded = 5;
    static constexpr quint8 kMsgScreenJpeg = 7;
    // Звук демонстрации (Opus, 48 кГц моно): та же полоса — то же правило.
    // Иначе любой участник мог бы подмешивать в комнату свой системный звук,
    // и никто бы не понял, откуда он берётся.
    static constexpr quint8 kMsgScreenAudio = 8;

    // Полосы видео. Их — и только их — можно уронить у получателя, который не
    // успевает забирать (см. ConferenceRoom::broadcastBinary): пропущенный
    // кадр он починит просьбой об опорном, а звук чинить нечем.
    static constexpr quint8 kMsgVideoJpeg = 1;
    static constexpr quint8 kMsgAudioPcm = 2;
    static constexpr quint8 kMsgAudioCoded = 4;
    // Потолок поимённого списка в подписке — на полосу. Больше, чем людей в
    // любой разумной комнате, и достаточно мало, чтобы списком нельзя было
    // занять память сервера.
    static constexpr int kMaxRecvMuted = 512;
    static constexpr quint8 kMsgVideoCoded = 3;
    // Просьба об опорном кадре — сервер шлёт её отправителю сам, когда
    // получатель, которому поток прерывали, догнал (см. onBinary).
    static constexpr quint8 kMsgKeyframeReq = 6;
    // Бит «опорный кадр» в байте flags клиентского заголовка.
    static constexpr quint8 kFlagKeyframe = 1;
    // Как часто можно беспокоить одного отправителя по одной полосе.
    static constexpr int kKeyReqGapMs = 2000;
    static constexpr int kCongestionGapMs = 1000;

    // Потолок картинки в чате и то, сколько пустая комната ждёт сборщика,
    // задаёт владелец сервера (chat.image_max_kb, rooms.idle_ttl_s).
    // Пауза перед сборкой нужна, чтобы обрыв связи последнего участника или
    // пауза между созданием комнаты и первым join не убивали комнату.
    static constexpr int kPurgeIntervalMs = 60 * 1000;
};
