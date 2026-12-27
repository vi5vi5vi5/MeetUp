#include "WheelHook.h"

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>

namespace {
constexpr UINT kArm = WM_APP + 1;
constexpr UINT kDisarm = WM_APP + 2;

// Процедуре хука передать указатель некуда — только через статическую
// переменную. Экземпляр у приложения один (им владеет GlobalHotkeys).
std::atomic<WheelHook*> g_self{ nullptr };

LRESULT CALLBACK mouseProc(int code, WPARAM wp, LPARAM lp) {
    if (code == HC_ACTION)
        if (WheelHook* self = g_self.load())
            if (self->onMouse(quintptr(wp), qintptr(lp))) {
                // Событие наше, но не только наше: второй MeetUp тоже ждёт
                // колеса для своих окон. Окну под курсором оно не достанется.
                CallNextHookEx(nullptr, code, wp, lp);
                return 1;
            }
    return CallNextHookEx(nullptr, code, wp, lp);
}
} // namespace

WheelHook::WheelHook(QObject* parent) : QThread(parent) {
    setObjectName(QStringLiteral("MeetUp wheel hook"));
}

WheelHook::~WheelHook() {
    if (const DWORD id = m_threadId.load()) PostThreadMessageW(id, WM_QUIT, 0, 0);
    wait();
}

void WheelHook::arm(const HotkeySpec& spec) {
    m_mods = spec.mods;
    m_vk = spec.vk;
    if (!isRunning()) {
        // Поток заводим при первой надобности: у большинства людей вынесенных
        // окон нет вовсе. Дождаться номера обязательно — сообщение потоку без
        // очереди пропало бы молча.
        start(QThread::TimeCriticalPriority);
        for (int i = 0; i < 200 && !m_threadId.load(); ++i) QThread::msleep(1);
    }
    if (const DWORD id = m_threadId.load()) PostThreadMessageW(id, kArm, 0, 0);
}

void WheelHook::disarm() {
    if (const DWORD id = m_threadId.load()) PostThreadMessageW(id, kDisarm, 0, 0);
}

bool WheelHook::held() const {
    // Спрашиваем систему, а не помним сами: если отпускание потерялось (экран
    // блокировки, окно с правами администратора), хук не должен продолжать
    // отбирать у человека колесо.
    auto down = [](int vk) { return (GetAsyncKeyState(vk) & 0x8000) != 0; };
    quint32 sides = 0;
    if (down(VK_LCONTROL)) sides |= HotkeySpec::LCtrl;
    if (down(VK_RCONTROL)) sides |= HotkeySpec::RCtrl;
    if (down(VK_LSHIFT))   sides |= HotkeySpec::LShift;
    if (down(VK_RSHIFT))   sides |= HotkeySpec::RShift;
    if (down(VK_LMENU))    sides |= HotkeySpec::LAlt;
    if (down(VK_RMENU))    sides |= HotkeySpec::RAlt;
    if (down(VK_LWIN))     sides |= HotkeySpec::LWin;
    if (down(VK_RWIN))     sides |= HotkeySpec::RWin;
    HotkeySpec spec;
    spec.mods = m_mods;
    spec.vk = m_vk;
    if (spec.vk && !down(int(spec.vk))) return false;
    if (spec.modsMatch(sides)) return true;
    // AltGr: система добавляет к правому Alt левый Ctrl, которого не нажимали.
    return (sides & HotkeySpec::RAlt) && (sides & HotkeySpec::LCtrl)
        && spec.modsMatch(sides & ~HotkeySpec::LCtrl);
}

bool WheelHook::onMouse(quintptr message, qintptr data) {
    switch (message) {
    case WM_MOUSEWHEEL: {
        if (!held()) return false;
        const auto* m = reinterpret_cast<const MSLLHOOKSTRUCT*>(data);
        emit wheel(GET_WHEEL_DELTA_WPARAM(m->mouseData));
        return true;
    }
    case WM_MBUTTONDOWN:
        m_eatUp = false;        // прошлое отпускание потерялось — новое не наше
        if (!held()) return false;
        m_eatUp = true;
        emit middleClick();
        return true;
    case WM_MBUTTONUP:
        // Пара к забранному нажатию: окно под курсором нажатия не видело, и
        // одинокое отпускание ему ни к чему.
        if (!m_eatUp) return false;
        m_eatUp = false;
        if (m_leaving) PostThreadMessageW(GetCurrentThreadId(), kDisarm, 0, 0);
        return true;
    default:
        return false;
    }
}

void WheelHook::run() {
    MSG msg;
    PeekMessageW(&msg, nullptr, WM_USER, WM_USER, PM_NOREMOVE);   // завести очередь
    g_self = this;
    m_threadId = GetCurrentThreadId();

    const auto unhook = [this] {
        if (m_giveUp) KillTimer(nullptr, m_giveUp);
        m_giveUp = 0;
        m_leaving = false;
        m_eatUp = false;
        if (m_hook) UnhookWindowsHookEx(HHOOK(m_hook));
        m_hook = nullptr;
    };
    while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
        if (msg.message == kArm) {
            // Ставим заново, даже если хук уже есть: Windows снимает молча тот,
            // чей поток однажды не ответил вовремя, и по указателю этого не
            // видно — колесо перестало бы откликаться до перезапуска.
            unhook();
            m_hook = SetWindowsHookExW(WH_MOUSE_LL, mouseProc, GetModuleHandleW(nullptr), 0);
            if (!m_hook) qWarning("WheelHook: не поставить хук мыши (%lu)", GetLastError());
        } else if (msg.message == kDisarm) {
            if (m_eatUp && !m_leaving) {
                // Ждём отпускания средней кнопки, но не вечно: его могли
                // забрать (экран блокировки, окно с правами администратора).
                m_leaving = true;
                m_giveUp = SetTimer(nullptr, 0, 2000, nullptr);
                continue;
            }
            if (m_eatUp) continue;
            unhook();
        } else if (msg.message == WM_TIMER && m_giveUp && msg.wParam == m_giveUp) {
            unhook();
        }
    }
    unhook();
    m_threadId = 0;
    g_self = nullptr;
}
