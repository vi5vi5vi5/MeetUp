#include "core/ClientSession.h"

#include <QWebSocket>
#include <QDateTime>
#include <QJsonDocument>
#include <QJsonObject>

#include <cstring>

ClientSession::ClientSession(QWebSocket *socket, QObject *parent)
    : QObject(parent), m_socket(socket)
{
    // Сессия становится владельцем сокета: удалится вместе с ней.
    m_socket->setParent(this);

    // Самое крупное легитимное сообщение — опорный кадр демонстрации. Клиент
    // разрешает человеку поднять битрейт до 80 Мбит/с, а опорный кадр 4К на
    // таком потоке выходит за два мегабайта; с прежним потолком в 2 МБ сервер
    // в ответ на такой кадр закрывал соединение ведущего. Восемь — с запасом,
    // и всё ещё отсекает попытку завалить сервер гигантским сообщением.
    m_socket->setMaxAllowedIncomingMessageSize(8 * 1024 * 1024);

    connect(m_socket, &QWebSocket::pong, this, &ClientSession::onPong);
    connect(m_socket, &QWebSocket::textMessageReceived,
            this, &ClientSession::onTextMessageReceived);
    connect(m_socket, &QWebSocket::binaryMessageReceived,
            this, &ClientSession::onBinaryMessageReceived);
    connect(m_socket, &QWebSocket::disconnected,
            this, &ClientSession::onSocketDisconnected);
}

ClientSession::~ClientSession() = default;

void ClientSession::sendJson(const QJsonObject &obj)
{
    const QByteArray json = QJsonDocument(obj).toJson(QJsonDocument::Compact);
    m_socket->sendTextMessage(QString::fromUtf8(json));
}

void ClientSession::sendBinary(const QByteArray &data)
{
    m_socket->sendBinaryMessage(data);
}

qint64 ClientSession::pendingBytes() const
{
    // Сервер за TLS не отвечает — его терминирует nginx перед нами, — поэтому
    // здесь обычный TCP, и bytesToWrite() показывает ровно то, что нужно.
    return m_socket->bytesToWrite();
}

void ClientSession::probe(qint64 nowMs)
{
    // Выдержка отставания считается здесь же, по тому же таймеру: так у неё
    // ровный шаг, не зависящий от того, идут ли сейчас кадры.
    if (lagMs(nowMs) > kLagHighMs) {
        if (m_lagHighSinceMs == 0)
            m_lagHighSinceMs = nowMs;
    } else {
        m_lagHighSinceMs = 0;
    }

    if (m_probeSentMs != 0)
        return;                 // прошлый ещё в пути: его возраст и есть замер
    m_probeSentMs = nowMs;
    ++m_probeSeq;
    m_socket->ping(QByteArray(reinterpret_cast<const char *>(&m_probeSeq),
                              sizeof(m_probeSeq)));
}

void ClientSession::onPong(quint64 /*elapsedMs*/, const QByteArray &payload)
{
    // Чужой или опоздавший ответ (номер не наш) замером не считается.
    if (m_probeSentMs == 0 || payload.size() != qsizetype(sizeof(m_probeSeq))
        || memcmp(payload.constData(), &m_probeSeq, sizeof(m_probeSeq)) != 0)
        return;

    m_rttMs = int(qMax<qint64>(0, QDateTime::currentMSecsSinceEpoch() - m_probeSentMs));
    m_probeSentMs = 0;

    // «Обычная задержка» — минимум из виденного, но с медленным подъёмом:
    // человек мог пересесть с Wi-Fi на мобильную сеть, и вчерашний минимум
    // сделал бы его отстающим навсегда. Миллисекунда за замер — это секунды
    // на то, чтобы привыкнуть к новой сети, и слишком медленно, чтобы
    // «привыкнуть» к затору раньше, чем на него среагируют.
    if (m_rttBaseMs < 0 || m_rttMs < m_rttBaseMs)
        m_rttBaseMs = m_rttMs;
    else if (m_rttMs > m_rttBaseMs)
        ++m_rttBaseMs;
}

int ClientSession::lagMs(qint64 nowMs) const
{
    if (m_rttBaseMs < 0)
        return 0;               // ни одного ответа: клиент мог не уметь pong
    // Ответа ещё нет — отставание не меньше, чем возраст самого вопроса.
    const qint64 current = m_probeSentMs != 0
        ? qMax<qint64>(m_rttMs, nowMs - m_probeSentMs)
        : m_rttMs;
    return int(qMax<qint64>(0, current - m_rttBaseMs));
}

void ClientSession::close()
{
    m_socket->close();
}

void ClientSession::onTextMessageReceived(const QString &text)
{
    emit textReceived(this, text);
}

void ClientSession::onBinaryMessageReceived(const QByteArray &data)
{
    emit binaryReceived(this, data);
}

void ClientSession::onSocketDisconnected()
{
    emit disconnected(this);
}
