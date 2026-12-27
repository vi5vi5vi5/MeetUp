#include "core/ConferenceRoom.h"
#include "core/ClientSession.h"

#include <QDateTime>
#include <QDebug>
#include <QJsonObject>
#include <QJsonArray>

ConferenceRoom::ConferenceRoom(const QString &code, int ownerId, ChatLimits chat)
    : m_code(code),
      m_ownerId(ownerId),
      m_chat(chat),
      m_emptySinceMs(QDateTime::currentMSecsSinceEpoch())
{
}

void ConferenceRoom::addParticipant(ClientSession *session)
{
    if (m_sessions.isEmpty())
        m_liveSinceMs = QDateTime::currentMSecsSinceEpoch();
    if (!m_sessions.contains(session))
        m_sessions.append(session);
    m_emptySinceMs = 0;
}

bool ConferenceRoom::addScreenSharer(ClientSession *session, int limit)
{
    // Повторная просьба того же участника — не повод отказать: клиент мог не
    // услышать подтверждение и спросить ещё раз.
    if (m_screenSharers.contains(session))
        return true;
    if (limit > 0 && m_screenSharers.size() >= limit)
        return false;
    m_screenSharers.append(session);
    return true;
}

void ConferenceRoom::removeParticipant(ClientSession *session)
{
    m_screenSharers.removeAll(session);
    m_sessions.removeAll(session);
    if (m_sessions.isEmpty()) {
        m_emptySinceMs = QDateTime::currentMSecsSinceEpoch();
        m_liveSinceMs = 0;
    }
}

void ConferenceRoom::broadcastJson(const QJsonObject &obj, ClientSession *except) const
{
    for (ClientSession *s : m_sessions)
        if (s != except)
            s->sendJson(obj);
}

void ConferenceRoom::broadcastBinary(const QByteArray &data, ClientSession *except) const
{
    for (ClientSession *s : m_sessions)
        if (s != except)
            s->sendBinary(data);
}

void ConferenceRoom::broadcastAudio(const QByteArray &data, ClientSession *from, int lane) const
{
    const quint32 sender = from->id();
    for (ClientSession *s : m_sessions)
        if (s != from && s->wants(ClientSession::Lane(lane), sender))
            s->sendBinary(data);
}

// Ретрансляция видеокадра.
//
// Получателю, чей канал уже потока, кадр не отдаём: иначе очередь к нему
// растёт без границы, кадры доезжают все, но со всё большим опозданием, и
// через минуту демонстрации человек смотрит прошлое. А вместе с картинкой в
// той же очереди стоят звук и ответ на его пинг — поэтому «пинг в секундах» и
// «плохо слышно» при тяжёлой демонстрации были одной и той же бедой.
//
// Два правила, без которых выброс кадра делал хуже, чем его доставка.
//
// 1. Уронили один — роняем все до опорного. Номеров кадров в протоколе нет, и
//    приёмник о пропуске не узнаёт: следующую дельту декодер разберёт поверх
//    не той опоры и молча покажет мусор. У демонстрации опорный кадр идёт раз
//    в тридцать секунд — столько человек и смотрел на рассыпанную картинку.
//    Теперь поток для него прерывается целиком (streamBroken) и возобновляется
//    только с опорного кадра.
//
// 2. Опорный кадр просим мы сами и только когда получатель догнал. Просить
//    раньше бессмысленно: четвертьмегабайтный кадр встал бы в ту же забитую
//    очередь. Просьба уходит отправителю, а не всей комнате.
//
// Отстаёт ли получатель, решают два признака. Наш буфер (pendingBytes) —
// быстрый, но близорукий: он видит только первое звено пути. Сквозная задержка
// (ClientSession::lagging) — честная при любом числе прокси между нами и
// человеком.
ConferenceRoom::VideoRelay ConferenceRoom::broadcastVideo(const QByteArray &data,
                                                          ClientSession *from, bool screen,
                                                          bool keyframe, qint64 nowMs) const
{
    VideoRelay out;
    const quint32 sender = from->id();
    const qint64 slow = slowClientBytes();
    const ClientSession::Lane lane = screen ? ClientSession::LaneScreen
                                            : ClientSession::LaneCamera;
    for (ClientSession *s : m_sessions) {
        if (s == from)
            continue;
        // Получатель от полосы отказался. Поток для него помечаем прерванным:
        // когда он подпишется снова, первым кадром обязан стать опорный, и
        // пометка сама приведёт к просьбе о нём (ветка needKey ниже).
        if (!s->wants(lane, sender)) {
            s->setStreamBroken(sender, screen, true);
            continue;
        }
        const qint64 pending = s->pendingBytes();

        if (s->streamBroken(sender, screen)) {
            // Догнал — значит и наш буфер почти пуст, и сквозная задержка
            // вернулась к обычной. Порог буфера вчетверо ниже того, с которого
            // начали ронять: иначе возобновились бы на самой границе и тут же
            // прервались снова.
            const bool caughtUp = pending <= slow / 4 && s->caughtUp(nowMs);
            if (caughtUp && keyframe) {
                s->setStreamBroken(sender, screen, false);
                s->sendBinary(data);
                qInfo().noquote() << QStringLiteral(
                    "relay: получатель id=%1 догнал — поток от id=%2 возобновлён с опорного кадра")
                    .arg(s->id()).arg(sender);
                continue;
            }
            if (caughtUp)
                out.needKey = true;
            else
                out.congested = true;
            continue;
        }

        if (pending > slow || s->lagging(nowMs)) {
            s->setStreamBroken(sender, screen, true);
            out.congested = true;
            qInfo().noquote() << QStringLiteral(
                "relay: получатель id=%1 не поспевает за %2 от id=%3 "
                "(в буфере %4 КБ, отставание %5 мс) — поток прерван до опорного кадра")
                .arg(s->id()).arg(screen ? QStringLiteral("экраном") : QStringLiteral("камерой"))
                .arg(sender).arg(pending / 1000).arg(s->lagMs(nowMs));
            continue;
        }
        s->sendBinary(data);
    }
    return out;
}

// Порог «не поспевает» — на полосу. Полос всегда хотя бы одна (камеры), плюс
// по одной на каждую идущую демонстрацию. Считать точное число говорящих камер
// незачем: важно не ужать порог, когда потоков объективно больше.
qint64 ConferenceRoom::slowClientBytes() const
{
    return kSlowClientBytesPerLane * (1 + m_screenSharers.size());
}

QJsonArray ConferenceRoom::screenIdsJson() const
{
    QJsonArray arr;
    for (ClientSession *s : m_screenSharers)
        arr.append(qint64(s->id()));
    return arr;
}

QJsonArray ConferenceRoom::participantsJson() const
{
    QJsonArray arr;
    for (ClientSession *s : m_sessions) {
        QJsonObject o;
        o["id"] = qint64(s->id());
        o["name"] = s->name();
        o["mic"] = s->micOn();
        o["cam"] = s->camOn();
        if (!s->kind().isEmpty())
            o["kind"] = s->kind();
        if (s->userId() >= 0) {
            // Аватарка авторизованного: клиент строит URL по user_id и версии.
            o["user_id"] = s->userId();
            if (s->avatarVer() > 0)
                o["avatar"] = s->avatarVer();
        }
        arr.append(o);
    }
    return arr;
}

void ConferenceRoom::appendChat(const ChatEntry &entry)
{
    m_history.append(entry);
    if (m_history.size() > m_chat.historySize)
        m_history.removeFirst();

    // Длинные сообщения вытесняют старые раньше срока. Последнее остаётся
    // всегда: его только что разослали всем.
    qsizetype chars = 0;
    for (const ChatEntry &e : std::as_const(m_history))
        chars += e.text.size();
    while (m_history.size() > 1 && chars > m_chat.historyText) {
        chars -= m_history.first().text.size();
        m_history.removeFirst();
    }

    if (entry.image.isEmpty())
        return;

    // Держим только историю на chat.history_images картинок: у более старых
    // освобождаем данные, оставляя пометку — клиент покажет заглушку.
    int images = 0;
    for (int i = m_history.size() - 1; i >= 0; --i) {
        ChatEntry &e = m_history[i];
        if (e.image.isEmpty())
            continue;
        if (++images > m_chat.historyImages) {
            e.image.clear();
            e.imageDropped = true;
        }
    }
}

QJsonArray ConferenceRoom::historyJson() const
{
    QJsonArray arr;
    for (const ChatEntry &e : m_history) {
        QJsonObject o;
        o["sender_id"] = qint64(e.senderId);
        o["sender_name"] = e.senderName;
        o["text"] = e.text;
        o["timestamp_ms"] = e.timestampMs;
        if (!e.image.isEmpty())
            o["image"] = e.image;
        if (e.imageDropped)
            o["image_dropped"] = true;
        arr.append(o);
    }
    return arr;
}
