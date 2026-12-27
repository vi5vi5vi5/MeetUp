#pragma once
#include <QObject>
#include <QThread>
#include <atomic>
#include "HotkeySpec.h"

// Колесо мыши, пока зажата клавиша прозрачности (см. GlobalHotkeys, Fade).
//
// Одного сырого ввода здесь мало: он отдаёт КОПИЮ события, а оригинал уходит
// окну под курсором. Ctrl+Alt+колесо над редактором или браузером заодно
// меняло бы масштаб или листало бы страницу — человек делает чат прозрачнее, а
// у него уезжает документ. Забрать событие целиком умеет только низкоуровневый
// хук мыши (WH_MOUSE_LL).
//
// Хук — вещь требовательная: пока его процедура не ответит, система не
// двигает курсор НИ В ОДНОЙ программе. Поэтому:
//   * стоит он только пока клавиша зажата, а не всё время;
//   * живёт на своём потоке — заминка интерфейса мышь не тормозит;
//   * процедура ничего не считает: спросила клавиши, послала сигнал, ответила.
class WheelHook : public QThread {
    Q_OBJECT
public:
    explicit WheelHook(QObject* parent = nullptr);
    ~WheelHook() override;

    // Клавиша зажата — поставить хук; отпущена — снять. Из GUI-потока.
    void arm(const HotkeySpec& spec);
    void disarm();

    // Зовётся процедурой хука, снаружи не нужно. true — событие забрали.
    bool onMouse(quintptr message, qintptr data);

signals:
    void wheel(int delta);      // 120 на «щелчок» колеса, вверх — плюс
    void middleClick();

protected:
    void run() override;

private:
    bool held() const;          // клавиша зажата прямо сейчас, по версии системы

    std::atomic<quint32> m_threadId{ 0 };
    std::atomic<quint32> m_mods{ 0 }, m_vk{ 0 };
    void* m_hook = nullptr;     // только на своём потоке
    bool m_eatUp = false;       // нажатие средней забрали — отпускание тоже наше
    bool m_leaving = false;     // снять хук, как только придёт это отпускание
};
