#pragma once
#include <QObject>
#include <QString>
#include <QStringList>

class QWinEventNotifier;

// Запуск MeetUp, когда он уже работает, но главного окна не видно (в QML —
// Relaunch).
//
// Главное окно можно закрыть, оставив звонок жить в вынесенных окнах. Значка в
// панели задач тогда нет, и первое, что человек сделает, чтобы вернуть MeetUp, —
// запустит его снова. Второй экземпляр был бы худшим ответом: войдя тем же
// аккаунтом, он выкинул бы из звонка первый, а тот остался бы невидимкой.
// Поэтому новый запуск зовёт спрятанного и уходит.
//
// Два MeetUp рядом при этом по-прежнему можно: зовём только СПРЯТАННОГО, а
// обычный — видимый или свёрнутый — вторую копию запустить не мешает.
//
// Связь — именованные события Windows, без сокетов и файлов: событие живёт,
// пока жив его хозяин, и после падения не остаётся ничего, что пришлось бы
// подчищать.
class Relaunch : public QObject {
    Q_OBJECT
public:
    explicit Relaunch(QObject* parent = nullptr);
    ~Relaunch() override;

    // Есть спрятанный экземпляр — позвать его; true значит «нам делать нечего».
    // room — комната из ярлыка: пусто — зовём любого, иначе только того, кто
    // сидит именно в ней (в другую комнату человек идёт сознательно).
    static bool callHidden(const QString& room);

    // Мы спрятались (звонок в комнате room) и ждём, когда позовут.
    Q_INVOKABLE void wait(const QString& room);
    Q_INVOKABLE void stop();

signals:
    void called();

private:
    static QStringList names(const QString& room);
    struct Listener { void* event; QWinEventNotifier* notifier; };
    QList<Listener> m_listeners;
};
