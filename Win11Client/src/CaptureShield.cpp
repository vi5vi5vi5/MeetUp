#include "CaptureShield.h"
#include "MediaSettings.h"

#include <QOperatingSystemVersion>
#include <QSettings>
#include <QWinEventNotifier>
#include <atomic>

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <dwmapi.h>

#ifndef WDA_EXCLUDEFROMCAPTURE
#  define WDA_EXCLUDEFROMCAPTURE 0x00000011
#endif

namespace {
CaptureShield* s_self = nullptr;     // хукам и извещениям Windows контекст не передать
std::atomic_bool s_on = false;       // читают хуки, в том числе с чужих потоков

// Привести окно к выключателю. Можно с любого потока; возвращает код ошибки.
DWORD mark(HWND hwnd) {
    // Невидимое — мимо, иначе встанет призраком (см. CaptureShield.h). Пометка бывает
    // только у окон верхнего уровня, вложенные прячутся с ними.
    if (!IsWindowVisible(hwnd) || GetAncestor(hwnd, GA_ROOT) != hwnd) return 0;
    const DWORD want = s_on ? WDA_EXCLUDEFROMCAPTURE : WDA_NONE;
    DWORD now = WDA_NONE;
    if (GetWindowDisplayAffinity(hwnd, &now) && now == want) return 0;
    if (SetWindowDisplayAffinity(hwnd, want) || want == WDA_NONE) return 0;
    const DWORD err = GetLastError();
    wchar_t cls[64] = {};
    GetClassNameW(hwnd, cls, 64);
    qWarning("CaptureShield: окно %ls не спряталось (%lu)", cls, err);
    return err ? err : ERROR_GEN_FAILURE;
}

// Накрыть окно, которое сейчас покажут без пометки. true — накрыли, надо открыть.
bool cover(HWND hwnd) {
    if (!s_on || IsWindowVisible(hwnd) || GetAncestor(hwnd, GA_ROOT) != hwnd) return false;
    DWORD now = WDA_NONE;
    if (GetWindowDisplayAffinity(hwnd, &now) && now == WDA_EXCLUDEFROMCAPTURE) return false;
    const BOOL yes = TRUE;
    return SUCCEEDED(DwmSetWindowAttribute(hwnd, DWMWA_CLOAK, &yes, sizeof(yes)));
}
void uncover(HWND hwnd) {
    const BOOL no = FALSE;
    DwmSetWindowAttribute(hwnd, DWMWA_CLOAK, &no, sizeof(no));
}
}

struct ShieldCallbacks {
    static void check(HWND hwnd) {
        if (mark(hwnd) && s_self)
            QMetaObject::invokeMethod(s_self, [] { s_self->setFailed(true); }, Qt::QueuedConnection);
    }
    // Каждое сообщение, отправленное окнам потока, — ДО самого окна. Показ
    // начинается с WM_WINDOWPOSCHANGING: окно ещё невидимо, накрываем. Дальше первое
    // же сообщение, при котором оно числится видимым, — помечаем и открываем.
    static LRESULT CALLBACK message(int code, WPARAM wParam, LPARAM lParam) {
        thread_local HWND showing = nullptr;
        thread_local bool covered = false;
        auto finish = [] {
            const HWND hwnd = showing;
            showing = nullptr;
            check(hwnd);
            if (covered) uncover(hwnd);
            covered = false;
        };
        if (code == HC_ACTION) {
            const auto* m = reinterpret_cast<const CWPSTRUCT*>(lParam);
            if (m->message == WM_WINDOWPOSCHANGING
                && (reinterpret_cast<const WINDOWPOS*>(m->lParam)->flags & SWP_SHOWWINDOW)) {
                // Показ внутри показа: прежнее окно накрытым не бросаем.
                if (showing && showing != m->hwnd) finish();
                if (!showing) {
                    showing = m->hwnd;
                    covered = cover(showing);
                }
            }
            // WM_WINDOWPOSCHANGED завершает показ, чем бы он ни кончился: накрытое
            // навсегда окно было бы хуже любого мелькания.
            else if (showing && (IsWindowVisible(showing)
                                 || (m->message == WM_WINDOWPOSCHANGED && m->hwnd == showing)))
                finish();
        }
        return CallNextHookEx(nullptr, code, wParam, lParam);
    }
    // Окно процесса создано или показано; приходит через очередь, чуть позже. По
    // созданию успеваем взяться за новый поток: выбор файла собирается сотни
    // миллисекунд. По показу — страховка на случай, если хук окно упустил.
    static void CALLBACK event(HWINEVENTHOOK, DWORD what, HWND hwnd, LONG object, LONG child,
                               DWORD thread, DWORD) {
        if (!s_self || object != OBJID_WINDOW || child != CHILDID_SELF) return;
        if (what == EVENT_OBJECT_CREATE) s_self->watchThread(thread);
        else check(hwnd);
    }
    static BOOL CALLBACK window(HWND hwnd, LPARAM) {
        DWORD pid = 0;
        const DWORD thread = GetWindowThreadProcessId(hwnd, &pid);
        if (pid == GetCurrentProcessId()) {
            s_self->watchThread(thread);
            check(hwnd);
        }
        return TRUE;
    }
};

CaptureShield::CaptureShield(MediaSettings* settings, QObject* parent)
    : QObject(parent), m_settings(settings) {
    s_self = this;
    // Главный поток — всегда, а не только при включённом: спрятанное окно меняет
    // пометку лишь при показе, и после выключения её ещё надо будет снять.
    watchThread(GetCurrentThreadId());
    connect(settings, &MediaSettings::hideFromCaptureChanged, this, &CaptureShield::sync);
    sync();
    watchSettings();
}

CaptureShield::~CaptureShield() {
    s_self = nullptr;
    if (m_events) UnhookWinEvent(HWINEVENTHOOK(m_events));
    for (const Watched& w : std::as_const(m_threads)) {
        UnhookWindowsHookEx(HHOOK(w.hook));
        CloseHandle(HANDLE(w.handle));
    }
    if (m_keyNotifier) m_keyNotifier->setEnabled(false);
    if (m_key) RegCloseKey(HKEY(m_key));
    if (m_keyEvent) CloseHandle(HANDLE(m_keyEvent));
}

// Хук ставится только на потоки своего процесса, поэтому DLL ему не нужна.
void CaptureShield::watchThread(unsigned long thread) {
    if (m_threads.contains(thread)) return;
    m_threads.removeIf([](const auto& it) {      // забыть завершившиеся
        if (WaitForSingleObject(HANDLE(it->handle), 0) == WAIT_TIMEOUT) return false;
        UnhookWindowsHookEx(HHOOK(it->hook));
        CloseHandle(HANDLE(it->handle));
        return true;
    });
    // Описатель держим, пока поток в списке: иначе Windows выдала бы его номер
    // новому потоку, и тот сошёл бы за уже взятый — а хука на нём нет.
    const HANDLE handle = OpenThread(SYNCHRONIZE, FALSE, thread);
    const HHOOK hook = handle ? SetWindowsHookExW(WH_CALLWNDPROC, &ShieldCallbacks::message,
                                                  nullptr, thread) : nullptr;
    if (hook) {
        m_threads.insert(thread, { handle, hook });
        return;
    }
    // Поток, успевший закончиться, — не беда: и окон его уже нет.
    if (handle) CloseHandle(handle);
}

bool CaptureShield::blackout() const {
    return QOperatingSystemVersion::current()
         < QOperatingSystemVersion(QOperatingSystemVersion::Windows, 10, 0, 19041);
}

void CaptureShield::sync() {
    const bool on = m_settings->hideFromCapture();
    if (on == s_on) return;
    s_on = on;
    setFailed(false);
    if (on) {
        // Сначала слушать, потом обходить: окно, показанное между этими шагами,
        // иначе не попало бы ни туда, ни туда.
        m_events = SetWinEventHook(EVENT_OBJECT_CREATE, EVENT_OBJECT_SHOW, nullptr,
                                   &ShieldCallbacks::event, GetCurrentProcessId(), 0,
                                   WINEVENT_OUTOFCONTEXT);
        if (!m_events) qWarning("CaptureShield: нет извещений об окнах (%lu)", GetLastError());
    } else {
        if (m_events) UnhookWinEvent(HWINEVENTHOOK(m_events));
        m_events = nullptr;
    }
    EnumWindows(&ShieldCallbacks::window, 0);
}

void CaptureShield::setFailed(bool on) {
    if (m_failed == on) return;
    m_failed = on;
    emit failedChanged();
}

// Рядом может работать второй MeetUp, и «спрятать MeetUp» — это про оба. Настройки
// у них общие, а Windows умеет сообщать, что в разделе реестра что-то поменяли.
void CaptureShield::watchSettings() {
    const QString path = QSettings().fileName().section(QLatin1Char('\\'), 2)
                       + QLatin1Char('\\') + QLatin1String(MediaSettings::group());
    HKEY key = nullptr;
    if (RegCreateKeyExW(HKEY_CURRENT_USER, reinterpret_cast<const wchar_t*>(path.utf16()), 0,
                        nullptr, 0, KEY_NOTIFY, nullptr, &key, nullptr) != ERROR_SUCCESS)
        return;
    m_key = key;
    m_keyEvent = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    // Извещение одноразовое — заводим снова ДО чтения, чтобы не пропустить
    // перемену, случившуюся между ними.
    auto arm = [this] {
        return RegNotifyChangeKeyValue(HKEY(m_key), FALSE, REG_NOTIFY_CHANGE_LAST_SET,
                                       HANDLE(m_keyEvent), TRUE) == ERROR_SUCCESS;
    };
    if (!m_keyEvent || !arm()) return;
    m_keyNotifier = new QWinEventNotifier(HANDLE(m_keyEvent), this);
    connect(m_keyNotifier, &QWinEventNotifier::activated, this, [this, arm] {
        arm();
        m_settings->rereadHideFromCapture();
    });
}
