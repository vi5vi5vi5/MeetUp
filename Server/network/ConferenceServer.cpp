#include "network/ConferenceServer.h"
#include "config/Log.h"
#include "config/ServerConfig.h"
#include "core/ClientSession.h"
#include "core/ConferenceRoom.h"
#include "core/RoomRegistry.h"
#include "network/HttpRequest.h"
#include "services/AuthService.h"
#include "services/PersonalRoomService.h"

#include <QWebSocketServer>
#include <QWebSocket>
#include <QTcpServer>
#include <QTcpSocket>
#include <QHostAddress>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QDateTime>
#include <QTimer>
#include <QDebug>

namespace {
// Имя куки сессии — то же, что ставит HTTP API (см. network/HttpApi.cpp).
const QByteArray kSessionCookieName = QByteArrayLiteral("meetup_session");
} // namespace

ConferenceServer::ConferenceServer(quint16 port, RoomRegistry *registry,
                                   std::shared_ptr<AuthService> auth,
                                   std::shared_ptr<PersonalRoomService> personalRooms,
                                   const ServerConfig &config, QObject *parent)
    : QObject(parent), m_registry(registry), m_auth(std::move(auth)),
      m_personalRooms(std::move(personalRooms)), m_config(config), m_port(port)
{
    m_server = new QWebSocketServer(QStringLiteral("MeetUp"),
                                    QWebSocketServer::NonSecureMode, this);
    connect(m_server, &QWebSocketServer::newConnection,
            this, &ConferenceServer::onNewConnection);

    // Порт слушаем сами, а QWebSocketServer отдаём уже принятый сокет
    // (handleConnection). Причина одна: до сокета, который QWebSocketServer
    // принял сам, не добраться, а настроить его надо.
    m_tcp = new QTcpServer(this);
    connect(m_tcp, &QTcpServer::newConnection, this, &ConferenceServer::onTcpConnection);

    if (m_tcp->listen(QHostAddress::Any, port)) {
        qCInfo(lcApp).noquote() << QStringLiteral("WebSocket: порт %1").arg(port);
    } else {
        qCritical().noquote() << QStringLiteral("Failed to listen on port %1: %2")
                                     .arg(port).arg(m_tcp->errorString());
    }

    // Замер отставания получателей (см. ClientSession::probe).
    auto *probeTimer = new QTimer(this);
    connect(probeTimer, &QTimer::timeout, this, &ConferenceServer::probeSessions);
    probeTimer->start(ClientSession::kProbeIntervalMs);

    auto *purgeTimer = new QTimer(this);
    connect(purgeTimer, &QTimer::timeout, this, &ConferenceServer::purgeIdleRooms);
    purgeTimer->start(kPurgeIntervalMs);
}

ConferenceServer::~ConferenceServer()
{
    m_tcp->close();
}

bool ConferenceServer::isListening() const
{
    return m_tcp->isListening();
}

void ConferenceServer::onTcpConnection()
{
    while (QTcpSocket *socket = m_tcp->nextPendingConnection()) {
        // Без задержки Нейгла. Qt включает это сам только на клиентской
        // стороне WebSocket; на принятых сокетах алгоритм остаётся, и мелкие
        // пакеты — кадр звука раз в 20 мс, замер отставания — ждут
        // подтверждения предыдущих и уходят пачками.
        socket->setSocketOption(QAbstractSocket::LowDelayOption, 1);
        socket->setSocketOption(QAbstractSocket::KeepAliveOption, 1);
        // Буфер отправки в ядре — с потолком. По умолчанию ядро растит его до
        // нескольких мегабайт, и всё, что в нём лежит, мы уже считаем
        // отправленным: pendingBytes() этих байт не видит. Полмегабайта
        // хватает на любой опорный кадр, а дальше затор виден нам сразу.
        socket->setSocketOption(QAbstractSocket::SendBufferSizeSocketOption, 512 * 1024);
        m_server->handleConnection(socket);
    }
}

void ConferenceServer::probeSessions()
{
    const qint64 now = QDateTime::currentMSecsSinceEpoch();
    for (ClientSession *s : std::as_const(m_sessions))
        if (s->room())
            s->probe(now);
}

void ConferenceServer::onNewConnection()
{
    while (m_server->hasPendingConnections()) {
        QWebSocket *socket = m_server->nextPendingConnection();
        auto *session = new ClientSession(socket, this);
        m_sessions.insert(session);

        // Живая сессия аккаунта в куке хендшейка — запоминаем, кто это:
        // join получит постоянный id и имя из профиля.
        const QString token = QString::fromLatin1(HttpRequest::cookieValue(
            socket->request().rawHeader(QByteArrayLiteral("Cookie")), kSessionCookieName));
        if (!token.isEmpty()) {
            if (const std::optional<User> user = m_auth->userByToken(token))
                session->setAccount(user->id, user->login, user->displayName, user->avatarVer);
        }

        connect(session, &ClientSession::textReceived,
                this, &ConferenceServer::onText);
        connect(session, &ClientSession::binaryReceived,
                this, &ConferenceServer::onBinary);
        connect(session, &ClientSession::disconnected,
                this, &ConferenceServer::onDisconnected);

        qInfo() << "New connection, active sessions:" << m_sessions.size();
    }
}

void ConferenceServer::onText(ClientSession *session, const QString &text)
{
    const QJsonDocument doc = QJsonDocument::fromJson(text.toUtf8());
    if (!doc.isObject()) {
        sendError(session, QStringLiteral("invalid_json"));
        return;
    }

    const QJsonObject msg = doc.object();
    const QString type = msg.value(QStringLiteral("type")).toString();

    if (type == QLatin1String("join"))
        handleJoin(session, msg);
    else if (type == QLatin1String("chat"))
        handleChat(session, msg);
    else if (type == QLatin1String("state"))
        handleState(session, msg);
    else if (type == QLatin1String("screen"))
        handleScreen(session, msg);
    else if (type == QLatin1String("recv"))
        handleRecv(session, msg);
    else if (type == QLatin1String("ping"))
        // Замер задержки: клиент шлёт свою метку времени, сервер возвращает
        // её как есть — RTT считается на клиенте.
        session->sendJson(QJsonObject{
            {"type", "pong"},
            {"t", msg.value(QStringLiteral("t"))},
        });
    else
        sendError(session, QStringLiteral("unknown_type"));
}

void ConferenceServer::handleJoin(ClientSession *session, const QJsonObject &msg)
{
    const QString roomCode = msg.value(QStringLiteral("room")).toString().trimmed();
    const bool account = session->userId() >= 0;

    // Имя авторизованного берётся из профиля: оно авторитетнее присланного,
    // и клиенту не нужно спрашивать его на гейте.
    const QString name = account
        ? session->accountName()
        : msg.value(QStringLiteral("name")).toString().trimmed().left(64);

    if (roomCode.isEmpty() || name.isEmpty()) {
        sendError(session, QStringLiteral("invalid_join"));
        return;
    }

    // Сервер «только для своих»: без аккаунта внутрь нельзя. Проверяем до
    // всего остального — человеку незачем узнавать, существует ли комната,
    // если войти в неё он всё равно не может.
    if (!account && !m_config.allowAnonymousJoin) {
        sendError(session, QStringLiteral("anonymous_forbidden"));
        return;
    }
    if (session->room()) {
        sendError(session, QStringLiteral("already_joined"));
        return;
    }

    // Начальное состояние микрофона/камеры можно указать прямо в join — тогда
    // participant_joined уйдёт остальным сразу с верными флагами. Если полей
    // нет (старые клиенты), остаётся умолчание сессии. Так десктоп входит с
    // выключенной камерой, и никто не видит ложное «камера включается».
    if (msg.contains(QStringLiteral("mic")))
        session->setMicOn(msg.value(QStringLiteral("mic")).toBool(session->micOn()));
    if (msg.contains(QStringLiteral("cam")))
        session->setCamOn(msg.value(QStringLiteral("cam")).toBool(session->camOn()));

    // Подписка прямо в join: иначе между join_ok и отдельным сообщением клиент
    // успел бы получить пачку кадров, от которых собирался отказаться, — а
    // для колонки на слабом Wi-Fi это и есть весь смысл подписки.
    if (msg.value(QStringLiteral("recv")).isObject())
        applyRecv(session, msg.value(QStringLiteral("recv")).toObject());
    // Кто это. Пока известен один вид — "bot"; прочее молча не принимаем,
    // чтобы завтрашнее значение не стало сегодняшней пометкой у всех.
    if (msg.value(QStringLiteral("kind")).toString() == QLatin1String("bot"))
        session->setKind(QStringLiteral("bot"));

    // Alias-ссылка ведёт в личную комнату, но правила входа у неё свои:
    // кастомный пароль, список допущенных логинов, лимит использований.
    // Выключенный алиас неотличим от несуществующего.
    std::optional<RoomAlias> alias = m_personalRooms->aliasByCode(roomCode);
    if (alias.has_value() && !alias->enabled)
        alias.reset();
    const QString realCode = alias.has_value()
        ? m_personalRooms->byId(alias->roomId).value_or(PersonalRoom{}).code
        : roomCode;
    if (realCode.isEmpty()) {
        sendError(session, QStringLiteral("room_not_found"));
        return;
    }

    // Комнату создаёт HTTP API — опечатка в коде не плодит комнат-призраков.
    // Личная комната — исключение: её открывает join владельца.
    ConferenceRoom *room = m_registry->find(realCode);
    if (!room) {
        const std::optional<PersonalRoom> personal = m_personalRooms->byCode(realCode);
        if (personal.has_value())
            room = m_registry->find(personal->code);   // код мог отличаться регистром
        if (!room) {
            if (!personal.has_value()) {
                sendError(session, QStringLiteral("room_not_found"));
                return;
            }
            if (!account || session->userId() != personal->ownerId) {
                // Личная комната без владельца не существует: гости ждут,
                // пока владелец её откроет.
                sendError(session, QStringLiteral("room_offline"));
                return;
            }
            room = m_registry->createPersonal(personal->code, personal->ownerId);
        }
    }

    // Правила личной комнаты проверяются по свежим данным сервиса: пароль
    // и код могли поменяться, пока комната в эфире.
    QString roomTitle;
    bool consumeUse = false;
    if (room->ownerId() >= 0) {
        const std::optional<PersonalRoom> personal = m_personalRooms->byCode(room->code());
        if (!personal.has_value() || personal->ownerId != room->ownerId()) {
            // Комнату удалили или сменили ей код: по старому коду больше
            // никого не пускаем, участники внутри остаются.
            sendError(session, QStringLiteral("room_not_found"));
            return;
        }
        const bool isOwner = account && session->userId() == personal->ownerId;
        if (!isOwner) {
            // Активной комнату делает вход владельца; дальше она живёт, пока
            // в ней кто-то есть — гости входят и без владельца. Опустевшую
            // заново открывает только владелец.
            if (room->isEmpty()) {
                sendError(session, QStringLiteral("room_offline"));
                return;
            }
            if (alias.has_value()) {
                // Список допущенных: только перечисленные логины, анонимов
                // список отсекает всегда — у них логина нет.
                if (!alias->logins.isEmpty()
                    && (!account || !alias->logins.contains(session->login()))) {
                    sendError(session, QStringLiteral("alias_forbidden"));
                    return;
                }
                if (!alias->password.isEmpty()
                    && msg.value(QStringLiteral("password")).toString() != alias->password) {
                    sendError(session, QStringLiteral("wrong_password"));
                    return;
                }
                consumeUse = true;
            } else if (!personal->password.isEmpty()
                && msg.value(QStringLiteral("password")).toString() != personal->password) {
                sendError(session, QStringLiteral("wrong_password"));
                return;
            }
        }
        roomTitle = personal->title;
    }

    bool replaced = false;
    if (account) {
        // Постоянный id: тот же пользователь — тот же id в любой конференции.
        session->setId(kAccountIdBase + quint32(session->userId()));
        replaced = dropDuplicate(room, session->id());
    } else {
        session->setId(m_nextId++);
    }
    session->setName(name);

    // Использование ссылки тратится на состоявшийся вход; реконнект того же
    // аккаунта (replaced) — не новый вход.
    if (consumeUse && !replaced)
        m_personalRooms->consumeAlias(*alias);

    // join_ok — только вошедшему: список присутствующих и история чата,
    // чтобы новый участник видел разговор, который шёл до него.
    QJsonObject joinOk{
        {"type", "join_ok"},
        {"sender_id", qint64(session->id())},
        {"participants", room->participantsJson()},
        {"history", room->historyJson()},
        // Что этот сервер умеет сверх базового протокола. Клиенту это нужно,
        // чтобы не обещать человеку экономию канала на сервере, который
        // подписку просто не поймёт.
        {"features", QJsonArray{QStringLiteral("recv"), QStringLiteral("demand"),
                                QStringLiteral("kind")}},
        // Сколько знаков помещается в одно сообщение. Клиент, не нашедший
        // поля, знает, что говорит со старым сервером: тот молча резал текст
        // на двух тысячах.
        {"chat_text_max", m_config.chatTextMax},
    };
    if (!roomTitle.isEmpty())
        joinOk.insert(QStringLiteral("room_title"), roomTitle);
    // Кто сейчас показывает экран. screen_ids — список; screen_id оставлен
    // рядом и несёт первого из них: клиент, выпущенный до нескольких
    // демонстраций, читает его и показывает одну, как раньше.
    const QJsonArray screenIds = room->screenIdsJson();
    if (!screenIds.isEmpty()) {
        joinOk.insert(QStringLiteral("screen_ids"), screenIds);
        joinOk.insert(QStringLiteral("screen_id"), screenIds.first());
    }
    session->sendJson(joinOk);

    // Теперь добавляем в комнату и уведомляем остальных.
    room->addParticipant(session);
    session->setRoom(room);

    QJsonObject joined{
        {"type", "participant_joined"},
        {"id", qint64(session->id())},
        {"name", session->name()},
        {"mic", session->micOn()},
        {"cam", session->camOn()},
    };
    if (!session->kind().isEmpty())
        joined.insert(QStringLiteral("kind"), session->kind());
    if (session->userId() >= 0) {
        // Аватарка авторизованного: клиент строит URL по user_id и версии.
        joined.insert(QStringLiteral("user_id"), session->userId());
        if (session->avatarVer() > 0)
            joined.insert(QStringLiteral("avatar"), session->avatarVer());
    }
    room->broadcastJson(joined, session);

    // Спрос: вошедшему — нужен ли он кому-нибудь (в пустой комнате — нет),
    // остальным — если он первый, кто готов их слушать и смотреть.
    updateDemand(room);

    qInfo().noquote() << QStringLiteral("join: %1 (id=%2) -> room '%3', participants: %4")
                             .arg(name).arg(session->id()).arg(roomCode)
                             .arg(room->sessions().size());
}

bool ConferenceServer::dropDuplicate(ConferenceRoom *room, quint32 id)
{
    ClientSession *dup = nullptr;
    for (ClientSession *s : room->sessions()) {
        if (s->id() == id) {
            dup = s;
            break;
        }
    }
    if (!dup)
        return false;

    // Старое соединение вытесняется новым: session_replaced говорит клиенту
    // не переподключаться (иначе две вкладки выбивали бы друг друга вечно).
    sendError(dup, QStringLiteral("session_replaced"));
    const bool wasSharer = room->isScreenSharer(dup);
    room->removeParticipant(dup);
    dup->setRoom(nullptr);
    dup->close();
    room->broadcastJson(QJsonObject{
        {"type", "participant_left"},
        {"id", qint64(id)},
    });
    if (wasSharer)
        room->broadcastJson(QJsonObject{
            {"type", "screen"},
            {"id", qint64(id)},
            {"on", false},
        });

    qInfo().noquote() << QStringLiteral("join: id=%1 replaced by a new connection in room '%2'")
                             .arg(id).arg(room->code());
    return true;
}

void ConferenceServer::handleChat(ClientSession *session, const QJsonObject &msg)
{
    ConferenceRoom *room = session->room();
    if (!room) {
        sendError(session, QStringLiteral("not_in_room"));
        return;
    }

    // Лишнее не отрезаем, а отказываем: обрубок функции хуже ошибки, а
    // обрезанный шифротекст не расшифровывается вовсе.
    const QString text = msg.value(QStringLiteral("text")).toString();
    if (text.size() > m_config.chatTextMax) {
        sendError(session, QStringLiteral("text_too_long"));
        return;
    }
    const QString image = msg.value(QStringLiteral("image")).toString();
    if (image.size() > m_config.chatImageMaxB64()) {
        sendError(session, QStringLiteral("image_too_large"));
        return;
    }
    if (text.isEmpty() && image.isEmpty())
        return;

    const qint64 now = QDateTime::currentMSecsSinceEpoch();
    ChatEntry entry{session->id(), session->name(), text, now};
    entry.image = image;
    room->appendChat(entry);

    // Рассылаем всем, включая отправителя — единая лента у всех. Имя дублируем
    // в сообщении: получатель мог зайти позже отправителя и не знать его id.
    QJsonObject out{
        {"type", "chat"},
        {"sender_id", qint64(session->id())},
        {"sender_name", session->name()},
        {"text", text},
        {"timestamp_ms", now},
    };
    if (!image.isEmpty())
        out.insert(QStringLiteral("image"), image);
    room->broadcastJson(out);
}

void ConferenceServer::handleState(ClientSession *session, const QJsonObject &msg)
{
    ConferenceRoom *room = session->room();
    if (!room) {
        sendError(session, QStringLiteral("not_in_room"));
        return;
    }

    if (msg.contains(QStringLiteral("mic")))
        session->setMicOn(msg.value(QStringLiteral("mic")).toBool(session->micOn()));
    if (msg.contains(QStringLiteral("cam")))
        session->setCamOn(msg.value(QStringLiteral("cam")).toBool(session->camOn()));

    room->broadcastJson(QJsonObject{
        {"type", "participant_state"},
        {"id", qint64(session->id())},
        {"mic", session->micOn()},
        {"cam", session->camOn()},
    }, session);
}

// Демонстрация экрана: клиент просит закрепить её за собой ({"on": true})
// или отпускает ({"on": false}). Подтверждение — то же сообщение "screen"
// всем участникам, включая просившего; занято — error screen_busy.
void ConferenceServer::handleScreen(ClientSession *session, const QJsonObject &msg)
{
    ConferenceRoom *room = session->room();
    if (!room) {
        sendError(session, QStringLiteral("not_in_room"));
        return;
    }

    const bool on = msg.value(QStringLiteral("on")).toBool();
    if (on) {
        // Свободных слотов нет. Код ошибки прежний: старый клиент знает
        // screen_busy и говорит «демонстрацию уже ведёт другой участник» —
        // при лимите 1 это ровно то, что произошло.
        if (!room->addScreenSharer(session, m_config.maxScreenShares)) {
            sendError(session, QStringLiteral("screen_busy"));
            return;
        }
    } else {
        if (!room->isScreenSharer(session))
            return;
        room->removeScreenSharer(session);
    }

    room->broadcastJson(QJsonObject{
        {"type", "screen"},
        {"id", qint64(session->id())},
        {"on", on},
    });
}

// Подписка на полосы (см. ClientSession::wants). Сообщение несёт состояние
// целиком: {"type":"recv","audio":true,"camera":false,"screen":true,
// "screen_audio":true,"mute":{"audio":[7],"camera":[7,9]}}.
void ConferenceServer::handleRecv(ClientSession *session, const QJsonObject &msg)
{
    ConferenceRoom *room = session->room();
    if (!room) {
        sendError(session, QStringLiteral("not_in_room"));
        return;
    }
    applyRecv(session, msg);
    // Вновь включённое видео начнётся с опорного кадра само: пока полоса была
    // выключена, broadcastVideo держал поток помеченным как прерванный.
    updateDemand(room);
}

void ConferenceServer::applyRecv(ClientSession *session, const QJsonObject &recv)
{
    static const QLatin1String kNames[ClientSession::LaneCount] = {
        QLatin1String("audio"), QLatin1String("camera"),
        QLatin1String("screen"), QLatin1String("screen_audio"),
    };
    const QJsonObject mute = recv.value(QLatin1String("mute")).toObject();
    quint8 mask = 0;
    QSet<quint32> muted[ClientSession::LaneCount];
    for (int i = 0; i < ClientSession::LaneCount; ++i) {
        if (recv.value(kNames[i]).toBool(true))
            mask |= quint8(1 << i);
        const QJsonArray ids = mute.value(kNames[i]).toArray();
        for (const QJsonValue &v : ids) {
            if (muted[i].size() >= kMaxRecvMuted)
                break;
            // id аккаунтов живут выше 2^31 — через double, не через toInt.
            const double d = v.toDouble(-1);
            if (d >= 1 && d <= 4294967295.0)
                muted[i].insert(quint32(d));
        }
    }
    session->setRecv(mask, muted);
}

// Спрос на полосы отправителя: нужна ли его камера (звук, экран) хоть кому-то.
//
// Отправитель без этого знания кодирует и выгружает поток, который сервер тут
// же выбрасывает: один в комнате, или все собеседники отключили приём камер,
// или в комнате кроме него только бот. Сказать ему об этом может только
// сервер — чужих подписок клиент не видит. Клиент, не знающий сообщения
// demand, его пропустит и продолжит слать, как раньше.
void ConferenceServer::updateDemand(ConferenceRoom *room)
{
    for (ClientSession *s : room->sessions()) {
        quint8 mask = 0;
        for (ClientSession *r : room->sessions()) {
            if (r == s)
                continue;
            for (int i = 0; i < ClientSession::LaneCount; ++i)
                if (r->wants(ClientSession::Lane(i), s->id()))
                    mask |= quint8(1 << i);
            if (mask == ClientSession::kAllLanes)
                break;
        }
        if (mask == s->demandMask())
            continue;
        s->setDemandMask(mask);
        s->sendJson(QJsonObject{
            {"type", "demand"},
            {"audio", bool(mask & (1 << ClientSession::LaneAudio))},
            {"camera", bool(mask & (1 << ClientSession::LaneCamera))},
            {"screen", bool(mask & (1 << ClientSession::LaneScreen))},
            {"screen_audio", bool(mask & (1 << ClientSession::LaneScreenAudio))},
        });
    }
}

void ConferenceServer::onBinary(ClientSession *session, const QByteArray &data)
{
    ConferenceRoom *room = session->room();
    if (!room)
        return;

    // Сервер не разбирает содержимое кадра: всё после первого байта (type)
    // для него непрозрачно. Клиент шлёт заголовок 11 байт
    // ([type:1][flags:1][codec:1][timestamp_ms:8]), но проверяем лишь нижнюю
    // границу — минимум type + 8-байтовая метка времени.
    if (data.size() < 9)
        return;

    // Кадры экрана идут только от ведущего демонстрации: остальные могли
    // не услышать отказ и продолжать слать — их кадры молча отбрасываются.
    const quint8 type = quint8(data.at(0));
    if ((type == kMsgScreenCoded || type == kMsgScreenJpeg || type == kMsgScreenAudio)
        && !room->isScreenSharer(session))
        return;

    // Сервер вставляет sender_id (uint32 LE) сразу после message_type и
    // остальное копирует как есть — из клиентских 11 байт получается
    // заголовок 15: [type:1][sender_id:4][flags:1][codec:1][timestamp_ms:8].
    const quint32 id = session->id();
    QByteArray out;
    out.reserve(data.size() + 4);
    out.append(data.at(0));                 // message_type
    out.append(char(id & 0xFF));
    out.append(char((id >> 8) & 0xFF));
    out.append(char((id >> 16) & 0xFF));
    out.append(char((id >> 24) & 0xFF));
    out.append(data.mid(1));                // flags(1) + codec(1) + timestamp_ms(8) + payload

    // Служебные кадры (просьба об опорном, жалоба на кодек) идут всем и
    // всегда; звук — всем, кто на него подписан; видео — тем из подписанных,
    // кто поспевает.
    const bool screen = (type == kMsgScreenCoded || type == kMsgScreenJpeg);
    const bool video = screen || type == kMsgVideoCoded || type == kMsgVideoJpeg;
    if (!video) {
        if (type == kMsgAudioCoded || type == kMsgAudioPcm)
            room->broadcastAudio(out, session, ClientSession::LaneAudio);
        else if (type == kMsgScreenAudio)
            room->broadcastAudio(out, session, ClientSession::LaneScreenAudio);
        else
            room->broadcastBinary(out, session);
        return;
    }

    // Опорный ли кадр, сказано в открытой части заголовка (flags, бит 0) —
    // payload при этом может быть зашифрован, нам он и не нужен. Кадр JPEG
    // самодостаточен всегда.
    const bool jpeg = (type == kMsgVideoJpeg || type == kMsgScreenJpeg);
    const bool keyframe = jpeg || (quint8(data.at(1)) & kFlagKeyframe) != 0;

    const qint64 now = QDateTime::currentMSecsSinceEpoch();
    const ConferenceRoom::VideoRelay relay =
        room->broadcastVideo(out, session, screen, keyframe, now);

    // Кто-то догнал и ждёт опорный кадр — просим его у отправителя сами.
    // Формат тот же, что у просьбы от клиента (KEYFRAME_REQ с полосой в
    // payload), sender_id = 0: просит сервер. Не чаще раза в две секунды на
    // полосу: опорный кадр тяжёл для ВСЕХ получателей, а не только для того,
    // ради кого он заказан.
    if (relay.needKey && session->takeKeyReqSlot(screen, now, kKeyReqGapMs)) {
        QByteArray req(15, char(0));
        req[0] = char(kMsgKeyframeReq);
        req.append(char(screen ? kMsgScreenCoded : kMsgVideoCoded));
        session->sendBinary(req);
    }

    // Кому-то поток не лезет в канал — говорим об этом отправителю: только он
    // может сделать поток уже. Свою исходящую очередь он видит сам, а про
    // чужой входящий канал ему больше узнать неоткуда. Клиент, не знающий
    // этого сообщения, его пропустит.
    if (relay.congested && session->takeCongestionSlot(screen, now, kCongestionGapMs)) {
        session->sendJson(QJsonObject{
            {"type", "congestion"},
            {"lane", screen ? "screen" : "camera"},
        });
    }
}

void ConferenceServer::onDisconnected(ClientSession *session)
{
    ConferenceRoom *room = session->room();
    if (room) {
        const bool wasSharer = room->isScreenSharer(session);
        room->removeParticipant(session);
        room->broadcastJson(QJsonObject{
            {"type", "participant_left"},
            {"id", qint64(session->id())},
        });
        if (wasSharer)
            room->broadcastJson(QJsonObject{
                {"type", "screen"},
                {"id", qint64(session->id())},
                {"on", false},
            });
        // Ушедший мог быть последним, кто кого-то слушал или смотрел.
        updateDemand(room);
        // Опустевшую комнату не удаляем сразу: participants могли отвалиться
        // по сети и вернуться. Брошенные комнаты собирает purgeIdleRooms().
    }

    m_sessions.remove(session);
    session->deleteLater();

    qInfo() << "Client disconnected, active sessions:" << m_sessions.size();
}

void ConferenceServer::purgeIdleRooms()
{
    const int removed = m_registry->purgeIdle(qint64(m_config.roomIdleTtlS) * 1000);
    if (removed > 0)
        qInfo() << "Purged idle rooms:" << removed << "left:" << m_registry->roomCount();
}

void ConferenceServer::sendError(ClientSession *session, const QString &reason)
{
    session->sendJson(QJsonObject{
        {"type", "error"},
        {"reason", reason},
    });
}
