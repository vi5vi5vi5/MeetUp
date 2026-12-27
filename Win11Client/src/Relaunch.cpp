#include "Relaunch.h"

#include <QCoreApplication>
#include <QCryptographicHash>
#include <QWinEventNotifier>

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>

Relaunch::Relaunch(QObject* parent) : QObject(parent) {}
Relaunch::~Relaunch() { stop(); }

QStringList Relaunch::names(const QString& room) {
    // «Local\» — только этот сеанс Windows: чужого пользователя не зовём.
    const QString base = QStringLiteral("Local\\%1.hidden").arg(QCoreApplication::organizationName());
    QStringList out{ base };
    // Код комнаты — не в открытую: имена событий видны любой программе.
    if (!room.isEmpty())
        out << base + QLatin1Char('.')
                 + QString::fromLatin1(QCryptographicHash::hash(room.toUtf8(),
                                       QCryptographicHash::Sha256).toHex().left(24));
    return out;
}

bool Relaunch::callHidden(const QString& room) {
    const HANDLE ev = OpenEventW(EVENT_MODIFY_STATE, FALSE,
                                 reinterpret_cast<const wchar_t*>(names(room).constLast().utf16()));
    if (!ev) return false;
    // Право выйти на передний план сейчас у нас — нас только что запустил
    // человек. Без передачи позванное окно лишь мигнуло бы в панели задач.
    AllowSetForegroundWindow(ASFW_ANY);
    const bool ok = SetEvent(ev);
    CloseHandle(ev);
    return ok;
}

void Relaunch::wait(const QString& room) {
    stop();
    for (const QString& name : names(room)) {
        const HANDLE ev = CreateEventW(nullptr, FALSE, FALSE,
                                       reinterpret_cast<const wchar_t*>(name.utf16()));
        if (!ev) {
            qWarning("Relaunch: не создать событие (%lu)", GetLastError());
            continue;
        }
        auto* n = new QWinEventNotifier(ev, this);
        connect(n, &QWinEventNotifier::activated, this, &Relaunch::called);
        m_listeners.append({ ev, n });
    }
}

void Relaunch::stop() {
    for (const Listener& l : std::as_const(m_listeners)) {
        l.notifier->setEnabled(false);
        l.notifier->deleteLater();      // нас могли позвать из его же сигнала
        CloseHandle(HANDLE(l.event));
    }
    m_listeners.clear();
}
