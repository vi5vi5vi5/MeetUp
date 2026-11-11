#include "SignalingLink.h"
#include "Protocol.h"
#include <QWebSocket>
#include <QSslSocket>
#include <QTcpSocket>
#include <QNetworkRequest>
#include <QTimer>
#include <QDateTime>
#include <QSslError>
#include <QDebug>

// Сколько байт лежит в сокете и ещё не отдано системе.
//
// Число берём у самого сокета, а не считаем сами. Раньше считали: отправка
// прибавляла размер сообщения, сигнал bytesWritten вычитал ушедшее. Разность
// копит любую ошибку, а ошибка была встроенной: у wss-соединения QWebSocket
// отдаёт в bytesWritten ЗАШИФРОВАННЫЕ байты (он подключён к
// QSslSocket::encryptedBytesWritten), то есть всегда больше, чем мы положили.
//
// Лечили это сверкой раз в секунду: «ушло хотя бы 87 % положенного — значит
// очереди нет, обнуляем». И вот это уже была не погрешность, а дыра. Канал,
// который держит от 87 до 99 % потока, — самый обычный затор: очередь растёт
// на несколько процентов потока в секунду. Сверка каждую секунду объявляла её
// пустой, регулятор качества и отбраковка кадров молчали, а настоящая очередь
// росла без предела (буфер QSslSocket не ограничен ничем) — и вместе с ней
// опаздывало всё, что мы отправляем, включая голос.
//
// Сам QWebSocket нужного числа не даёт: его bytesToWrite() у wss показывает
// только то, что ещё не зашифровано, а зашифрованное лежит глубже. Поэтому
// достаём сокет, на котором он стоит: QWebSocket создаёт его своим дочерним
// объектом. Не нашёлся (другая версия Qt устроена иначе) — берём то, что даёт
// QWebSocket: для ws:// это то же самое число, для wss:// — заниженное, но
// хотя бы не выдуманное.
qint64 SignalingLink::queuedNow() {
    if (!m_ws) return 0;
    if (!m_tcp) {
        m_ssl = m_ws->findChild<QSslSocket*>(QString(), Qt::FindDirectChildrenOnly);
        m_tcp = m_ssl ? static_cast<QTcpSocket*>(m_ssl.data())
                      : m_ws->findChild<QTcpSocket*>(QString(), Qt::FindDirectChildrenOnly);
    }
    // У шифрованного сокета очередей две: ещё не зашифрованное и уже
    // зашифрованное, но не отданное системе.
    if (m_ssl) return m_ssl->bytesToWrite() + m_ssl->encryptedBytesToWrite();
    if (m_tcp) return m_tcp->bytesToWrite();
    return m_ws->bytesToWrite();
}

void SignalingLink::publishQueue() {
    m_buffered.store(queuedNow(), std::memory_order_relaxed);
}

SignalingLink::SignalingLink(QObject* parent) : QObject(parent) {}

SignalingLink::~SignalingLink() { /* сокет — child, удалится сам */ }

void SignalingLink::open(const QUrl& url, const QString& sessionToken) {
    // Пересоздаём сокет на каждую попытку (переиспользовать закрытый нельзя).
    if (m_ws) { m_ws->deleteLater(); m_ws = nullptr; }
    m_connected.store(false, std::memory_order_relaxed);
    m_buffered.store(0, std::memory_order_relaxed);
    // Прежний сокет ещё жив до возврата в цикл событий (deleteLater) — его
    // очередь нас больше не интересует, новый найдём при первом обращении.
    m_tcp.clear();
    m_ssl.clear();

    m_ws = new QWebSocket(QString(), QWebSocketProtocol::VersionLatest, this);

    connect(m_ws, &QWebSocket::connected, this, [this]() {
        m_connected.store(true, std::memory_order_relaxed);
        emit opened();
        });
    connect(m_ws, &QWebSocket::disconnected, this, [this]() {
        m_connected.store(false, std::memory_order_relaxed);
        emit closed();
        });
    connect(m_ws, &QWebSocket::textMessageReceived, this, &SignalingLink::textMessage);
    connect(m_ws, &QWebSocket::binaryMessageReceived, this, &SignalingLink::onBinary);
    // Система забрала очередную порцию — очередь стала короче. Само число
    // из сигнала нам не нужно (см. queuedNow), нужен только повод перечитать.
    connect(m_ws, &QWebSocket::bytesWritten, this, [this](qint64) { publishQueue(); });
    // Диагностика: молча падающий сокет выглядит как вечное «переподключение»,
    // а причина (DNS, TLS, отказ сервера) видна только здесь.
    connect(m_ws, &QWebSocket::errorOccurred, this, [this](QAbstractSocket::SocketError e) {
        qWarning() << "SignalingLink: ошибка сокета:" << e << m_ws->errorString();
        });
    connect(m_ws, &QWebSocket::sslErrors, this, [](const QList<QSslError>& errors) {
        for (const QSslError& e : errors)
            qWarning() << "SignalingLink: TLS:" << e.errorString();
        });

    // Хендшейк-запрос: URL + (для аккаунта) кука сессии.
    QNetworkRequest req{ url };
    if (!sessionToken.isEmpty())
        req.setRawHeader("Cookie", QByteArray("meetup_session=") + sessionToken.toUtf8());
    m_ws->open(req);
}

// Развилка на входе: каждая полоса уезжает на свой поток, и только служебные
// кадры — на GUI. Тип лежит в первом байте заголовка (§5.3), разбирать кадр
// целиком незачем — это делает уже тот, кто будет его декодировать.
void SignalingLink::onBinary(const QByteArray& d) {
    m_rxBytes.fetch_add(d.size(), std::memory_order_relaxed);
    switch (d.isEmpty() ? 0 : quint8(d[0])) {
    case Proto::AUDIO_CODED:
    case Proto::SCREEN_AUDIO:
        emit audioFrame(d);
        break;
    case Proto::VIDEO_CODED:
    case Proto::SCREEN_CODED:
    case Proto::VIDEO_JPEG:
    case Proto::SCREEN_JPEG:
        emit videoFrame(d);
        break;
    default:
        emit binaryFrame(d);
        break;
    }
}

void SignalingLink::sendText(const QString& text) {
    if (m_ws && m_ws->state() == QAbstractSocket::ConnectedState) {
        // Текст занимает тот же канал: чат с картинкой — это сотни килобайт,
        // то есть заметно больше любого кадра.
        m_ws->sendTextMessage(text);
        publishQueue();
    }
}

void SignalingLink::sendBinary(const QByteArray& frame) {
    if (m_ws && m_ws->state() == QAbstractSocket::ConnectedState) {
        m_ws->sendBinaryMessage(frame);
        publishQueue();
    }
}

void SignalingLink::close() {
    if (m_ws) m_ws->close();
}

// Выход из комнаты. Удаление сразу после close() рвёт соединение, не дав уйти
// close-фрейму: сервер видит не «участник вышел», а «пропал», и выносит нас из
// комнаты только по таймауту. Отпускаем сокет по disconnected, со страховкой на
// случай, если ответ не придёт вовсе.
void SignalingLink::closeGracefully() {
    if (!m_ws) return;
    QWebSocket* ws = m_ws;
    detachSocket();
    connect(ws, &QWebSocket::disconnected, ws, &QObject::deleteLater);
    QTimer::singleShot(3000, ws, [ws]() { ws->deleteLater(); });
    ws->close();
}

void SignalingLink::shutdown() {
    if (!m_ws) return;
    QWebSocket* ws = m_ws;
    detachSocket();
    delete ws;              // поток вот-вот встанет: deleteLater уже не сработает
}

void SignalingLink::detachSocket() {
    disconnect(m_ws, nullptr, this, nullptr);   // дохлый сокет нас больше не касается
    m_ws = nullptr;
    m_connected.store(false, std::memory_order_relaxed);
    m_buffered.store(0, std::memory_order_relaxed);
    m_tcp.clear();
    m_ssl.clear();
}
