#pragma once

#include <QString>
#include <QList>
#include <QByteArray>
#include <QJsonArray>

class ClientSession;
class QJsonObject;

// Одно сообщение чата, сохранённое в истории комнаты. Имя фиксируется на
// момент отправки: участник может выйти, а история должна остаться читаемой.
struct ChatEntry
{
    quint32 senderId = 0;
    QString senderName;
    QString text;
    qint64  timestampMs = 0;
    QString image;               // JPEG в base64 (или шифротекст E2E); пусто — нет картинки
    bool    imageDropped = false; // картинка была, но вытеснена из истории (см. appendChat)
};

// Потолки истории чата. Это не удобство, а память: замер показал около 20 МБ
// на одну комнату, набитую картинками до предела, и держатся они ещё десять
// минут после ухода последнего участника. Значения задаёт владелец сервера.
struct ChatLimits
{
    int historySize = 500;     // сообщений в истории
    int historyImages = 24;    // из них с картинками
    // Знаков текста на всю историю. Не настройка, а страховка: пятьсот
    // сообщений предельной длины заняли бы десятки мегабайт. Обычная переписка
    // сюда не упирается (500 сообщений по 2000 знаков — вдвое меньше).
    qsizetype historyText = 2000000;
};

// Одна конференция (комната). Держит список участников и историю чата, умеет
// рассылать им сообщения. Медиа не декодирует — только пересылает байты как есть.
class ConferenceRoom
{
public:
    explicit ConferenceRoom(const QString &code, int ownerId = -1, ChatLimits chat = {});

    QString code() const { return m_code; }

    // Личная комната открыта владельцем: join-правила (пароль, присутствие
    // владельца) сервер проверяет по свежим данным PersonalRoomService.
    // -1 — обычная разовая конференция.
    int ownerId() const { return m_ownerId; }

    bool isEmpty() const { return m_sessions.isEmpty(); }
    const QList<ClientSession *> &sessions() const { return m_sessions; }

    // С какого момента комната стоит пустой (мс эпохи); 0 — внутри есть люди.
    // Свежесозданная комната считается пустой с момента создания. По этой
    // метке RoomRegistry удаляет брошенные комнаты.
    qint64 emptySinceMs() const { return m_emptySinceMs; }

    // С какого момента комната непрерывно не пуста; 0 — сейчас пусто.
    // Главная показывает владельцу «в эфире · длительность».
    qint64 liveSinceMs() const { return m_liveSinceMs; }

    void addParticipant(ClientSession *session);
    void removeParticipant(ClientSession *session);

    // Демонстрации экрана. Сколько их может идти одновременно, решает владелец
    // сервера (media.max_screen_shares); сверх лимита сервер отвечает
    // screen_busy. Кадры экрана от участника, за которым слот не закреплён, не
    // ретранслируются — иначе любой мог бы подмешать свою картинку в чужую
    // полосу. Выход ведущего освобождает слот (removeParticipant).
    const QList<ClientSession *> &screenSharers() const { return m_screenSharers; }
    bool isScreenSharer(ClientSession *session) const
    {
        return m_screenSharers.contains(session);
    }
    // true — слот есть (или уже был за этим участником).
    bool addScreenSharer(ClientSession *session, int limit);
    void removeScreenSharer(ClientSession *session) { m_screenSharers.removeAll(session); }

    // Рассылка всем участникам; except (если задан) пропускается.
    void broadcastJson(const QJsonObject &obj, ClientSession *except = nullptr) const;
    // Служебные кадры (просьба об опорном, жалоба на кодек): всем и всегда,
    // они мелкие, и терять их незачем.
    void broadcastBinary(const QByteArray &data, ClientSession *except = nullptr) const;
    // Звук (lane — ClientSession::Lane): всем, кто на эту полосу подписан.
    // Отстающим тоже: звук чинить нечем, его не роняем.
    void broadcastAudio(const QByteArray &data, ClientSession *from, int lane) const;

    // Что вышло из рассылки видеокадра — по этому сервер решает, о чём
    // сказать отправителю.
    struct VideoRelay
    {
        bool congested = false;   // кому-то кадр не ушёл: его канал уже потока
        bool needKey = false;     // кто-то догнал и ждёт опорный кадр
    };
    // Видеокадр — каждому, кто подписан и поспевает (подробности в .cpp). screen — полоса,
    // keyframe — флаг опорного кадра из открытого заголовка.
    VideoRelay broadcastVideo(const QByteArray &data, ClientSession *from,
                              bool screen, bool keyframe, qint64 nowMs) const;

    // [{ "id": ..., "name": ..., "mic": ..., "cam": ... }, ...] по участникам.
    QJsonArray participantsJson() const;

    // Кто сейчас показывает экран — для join_ok.
    QJsonArray screenIdsJson() const;

    // История чата: хранится последние kMaxHistory сообщений, отдаётся
    // новому участнику в join_ok, чтобы он видел разговор до своего входа.
    void appendChat(const ChatEntry &entry);
    QJsonArray historyJson() const;

    // Порог backpressure для этой комнаты: растёт вместе с числом полос.
    qint64 slowClientBytes() const;

private:
    QString m_code;
    int m_ownerId = -1;
    QList<ClientSession *> m_sessions;        // не владеет сессиями
    QList<ClientSession *> m_screenSharers;   // кто ведёт демонстрации; не владеет
    QList<ChatEntry> m_history;
    qint64 m_emptySinceMs = 0;
    qint64 m_liveSinceMs = 0;

    // Картинки тяжелее текста на порядки: без потолка история могла бы
    // держать сотни мегабайт на комнату. Старые картинки вытесняются
    // (imageDropped), текст сообщений остаётся.
    ChatLimits m_chat;

    // Сколько неотправленного В НАШЕМ буфере означает «получатель не
    // поспевает». Это грубый, запасной признак: основной — сквозная задержка
    // (ClientSession::lagging), потому что наш буфер начинает расти только
    // после того, как заполнились буферы всех звеньев между нами и человеком.
    // Полтора мегабайта заведомо больше любого разумного всплеска (опорный
    // кадр) и заведомо меньше того, что имеет смысл досылать.
    //
    // Считается НА ПОЛОСУ, а не на сокет: очередь у получателя общая, и когда
    // в комнате идут три демонстрации, она наполняется втрое быстрее. Поэтому
    // порог умножается на число живых полос видео — см. slowClientBytes().
    static constexpr qint64 kSlowClientBytesPerLane = 1500000;
};
