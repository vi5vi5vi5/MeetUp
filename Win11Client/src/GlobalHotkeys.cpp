#include "GlobalHotkeys.h"
#include "MediaSettings.h"
#include "WheelHook.h"
#include <QGuiApplication>

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>

namespace {

const wchar_t* kSinkClass = L"MeetUpHotkeySink";

// «Нажали клавишу, которую держу я» — второму MeetUp.
UINT relayMessage() {
    static const UINT msg = RegisterWindowMessageW(L"MeetUpHotkeyRelay");
    return msg;
}

// Приёмники других MeetUp этого пользователя.
template <typename F> void forOtherSinks(HWND own, F&& f) {
    HWND h = nullptr;
    while ((h = FindWindowExW(HWND_MESSAGE, h, kSinkClass, nullptr)))
        if (h != own) f(h);
}

// Модификаторы бинда на языке RegisterHotKey — сторон он не различает.
UINT modsOf(const HotkeySpec& s) {
    const quint32 any = HotkeySpec::anySide(s.mods);
    return (any & HotkeySpec::AnyCtrl ? MOD_CONTROL : 0) | (any & HotkeySpec::AnyShift ? MOD_SHIFT : 0)
         | (any & HotkeySpec::AnyAlt ? MOD_ALT : 0) | (any & HotkeySpec::AnyWin ? MOD_WIN : 0);
}

// Пометка на окне-приёмнике «эту клавишу держу я»: по ней второй MeetUp отличает
// нас от чужой программы.
QString ownMark(const HotkeySpec& s) {
    return QStringLiteral("MeetUpKey.%1.%2").arg(modsOf(s)).arg(s.vk);
}
const wchar_t* wide(const QString& s) { return reinterpret_cast<const wchar_t*>(s.utf16()); }

// На сколько процентов меняют видимость щелчок колеса и одно нажатие.
constexpr int kFadeStep = 5;

LRESULT CALLBACK sinkWndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    if (msg == WM_NCCREATE) {
        auto* cs = reinterpret_cast<CREATESTRUCTW*>(lp);
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(cs->lpCreateParams));
    } else if (msg == WM_INPUT) {
        auto* self = reinterpret_cast<GlobalHotkeys*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
        if (self) self->handleRawInput(reinterpret_cast<void*>(lp));
        // WM_INPUT обязан дойти до DefWindowProc: на нём система освобождает
        // свой буфер под событие.
    } else if (msg == WM_HOTKEY) {
        auto* self = reinterpret_cast<GlobalHotkeys*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
        if (self) self->handleHotkey(int(wp) - 1);
        return 0;
    } else if (msg == relayMessage()) {
        auto* self = reinterpret_cast<GlobalHotkeys*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
        if (self) self->handleRelay(unsigned(wp));
        return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

} // namespace

GlobalHotkeys::GlobalHotkeys(MediaSettings* settings, QObject* parent)
    : QObject(parent), m_settings(settings) {
    m_clock.start();
    connect(settings, &MediaSettings::keyMicChanged,     this, &GlobalHotkeys::reloadBindings);
    connect(settings, &MediaSettings::keySoundChanged,   this, &GlobalHotkeys::reloadBindings);
    connect(settings, &MediaSettings::keyCamChanged,     this, &GlobalHotkeys::reloadBindings);
    connect(settings, &MediaSettings::keyShareChanged,   this, &GlobalHotkeys::reloadBindings);
    connect(settings, &MediaSettings::keyFullChanged,    this, &GlobalHotkeys::reloadBindings);
    connect(settings, &MediaSettings::keyLeaveChanged,   this, &GlobalHotkeys::reloadBindings);
    connect(settings, &MediaSettings::pushToTalkChanged, this, &GlobalHotkeys::reloadBindings);
    connect(settings, &MediaSettings::keyFadeChanged,    this, &GlobalHotkeys::reloadBindings);
    connect(settings, &MediaSettings::keyThroughChanged, this, &GlobalHotkeys::reloadBindings);
    connect(settings, &MediaSettings::keyDimChanged,     this, &GlobalHotkeys::reloadBindings);
    connect(settings, &MediaSettings::keyShowChanged,    this, &GlobalHotkeys::reloadBindings);
    connect(settings, &MediaSettings::keyThemeChanged,   this, &GlobalHotkeys::reloadBindings);

    m_wheel = new WheelHook(this);
    connect(m_wheel, &WheelHook::wheel, this, &GlobalHotkeys::onWheel);
    connect(m_wheel, &WheelHook::middleClick, this, [this] {
        m_chordDirty = true;            // аккорд потрачен: на отпускании не бинд
        emit throughHotkey();
    });
    reloadBindings();
}

GlobalHotkeys::~GlobalHotkeys() {
    m_popouts = false;
    syncOwned();
    stopListening();
    if (m_hwnd) DestroyWindow(HWND(m_hwnd));
}

void GlobalHotkeys::setActive(bool active) {
    if (m_active == active) return;
    m_active = active;
    refreshListener();
}

void GlobalHotkeys::setPopouts(bool any) {
    if (m_popouts == any) return;
    m_popouts = any;
    refreshListener();
}

void GlobalHotkeys::startCapture() {
    if (m_capture) return;
    m_capture = true;
    resetChord();
    refreshListener();
}

void GlobalHotkeys::stopCapture() {
    if (!m_capture) return;
    m_capture = false;
    resetChord();
    refreshListener();
}

QString GlobalHotkeys::label(const QString& text) const {
    return HotkeySpec::display(text);
}

void GlobalHotkeys::reloadBindings() {
    m_specs[Mic]   = HotkeySpec::parse(m_settings->keyMic());
    m_specs[Sound] = HotkeySpec::parse(m_settings->keySound());
    m_specs[Cam]   = HotkeySpec::parse(m_settings->keyCam());
    m_specs[Share] = HotkeySpec::parse(m_settings->keyShare());
    m_specs[Full]  = HotkeySpec::parse(m_settings->keyFull());
    m_specs[Leave] = HotkeySpec::parse(m_settings->keyLeave());
    m_specs[Fade]  = HotkeySpec::parse(m_settings->keyFade());
    m_specs[Through] = HotkeySpec::parse(m_settings->keyThrough());
    m_specs[Dim]   = HotkeySpec::parse(m_settings->keyDim());
    m_specs[Show]  = HotkeySpec::parse(m_settings->keyShow());
    m_specs[Theme] = HotkeySpec::parse(m_settings->keyTheme());
    m_ptt = m_settings->pushToTalk();
    refreshListener();
}

// ---------- приёмник сырого ввода ----------

void GlobalHotkeys::refreshListener() {
    bool anyBound = !m_specs[Theme].isEmpty(), popBound = false;
    for (int i = 0; i < ActionCount; ++i)
        if (!m_specs[i].isEmpty()) (i < Fade ? anyBound : popBound) = true;
    // Вне конференции и без единого бинда слушать нечего: чужие нажатия нам
    // тогда не нужны, и просить их у системы незачем.
    if (m_capture || (m_active && anyBound) || (m_popouts && popBound)) startListening();
    else stopListening();
    syncOwned();
    // Рацию гасим здесь, а не в каждом вызывающем: сюда сходятся все причины,
    // по которым она могла перестать действовать, — ушли из конференции, начали
    // назначать клавишу, выключили сам режим.
    syncPtt();
    syncFade();
}

bool GlobalHotkeys::ensureWindow() {
    if (!m_hwnd) {
        const HINSTANCE inst = GetModuleHandleW(nullptr);
        static bool classReady = false;
        if (!classReady) {
            WNDCLASSEXW wc{};
            wc.cbSize = sizeof(wc);
            wc.lpfnWndProc = sinkWndProc;
            wc.hInstance = inst;
            wc.lpszClassName = kSinkClass;
            if (!RegisterClassExW(&wc) && GetLastError() != ERROR_CLASS_ALREADY_EXISTS) {
                qWarning("GlobalHotkeys: не создать класс окна-приёмника (%lu)", GetLastError());
                return false;
            }
            classReady = true;
        }
        // Приёмнику сырого ввода нужен адресат-окно, но показывать нечего:
        // HWND_MESSAGE даёт окно без экрана, без оформления и без места в
        // Alt+Tab — оно существует только ради очереди сообщений.
        m_hwnd = CreateWindowExW(0, kSinkClass, L"MeetUp hotkeys", 0, 0, 0, 0, 0,
                                 HWND_MESSAGE, nullptr, inst, this);
        if (!m_hwnd) {
            qWarning("GlobalHotkeys: не создать окно-приёмник (%lu)", GetLastError());
            return false;
        }
    }
    return true;
}

void GlobalHotkeys::syncOwned() {
    HotkeySpec want[ActionCount];
    // Пока клавишу назначают, все клавиши — у того, кто назначает.
    if (m_popouts && !m_capture)
        for (int i = Through; i < ActionCount; ++i)
            if (m_specs[i].exclusive()) want[i] = m_specs[i];

    const auto same = [](const HotkeySpec& a, const HotkeySpec& b) {
        return a.vk == b.vk && a.mods == b.mods;
    };
    // Сначала вернуть все лишние, потом забирать новые: клавиши могли просто
    // поменяться местами.
    for (int i = 0; i < ActionCount; ++i) {
        if (m_owned[i].isEmpty() || same(m_owned[i], want[i])) continue;
        UnregisterHotKey(HWND(m_hwnd), i + 1);
        RemovePropW(HWND(m_hwnd), wide(ownMark(m_owned[i])));
        m_owned[i] = HotkeySpec();
    }
    for (int i = 0; i < ActionCount; ++i) {
        if (want[i].isEmpty() || same(m_owned[i], want[i]) || !ensureWindow()) continue;
        // Держат клавишу — видимость едет дальше; переключателям повтор вреден.
        const UINT mods = modsOf(want[i]) | (i == Dim || i == Show ? 0 : MOD_NOREPEAT);
        // Отказ — не ошибка: её держит второй MeetUp (он нам передаст) или
        // чужая программа (об этом скажут настройки).
        if (!RegisterHotKey(HWND(m_hwnd), i + 1, mods, want[i].vk)) continue;
        m_owned[i] = want[i];
        SetPropW(HWND(m_hwnd), wide(ownMark(want[i])), HANDLE(1));
    }
}

void GlobalHotkeys::handleHotkey(int action) {
    if (action < 0 || action >= ActionCount || m_owned[action].isEmpty()) return;
    // Система не различает сторон: забрав «правый Ctrl + F6», мы получаем и левый.
    constexpr quint32 kAny = HotkeySpec::AnyCtrl | HotkeySpec::AnyShift
                           | HotkeySpec::AnyAlt | HotkeySpec::AnyWin;
    if ((m_owned[action].mods & ~kAny) && !m_owned[action].modsMatch(m_modsDown)) return;
    const WPARAM vk = m_owned[action].vk;
    act(action);
    forOtherSinks(HWND(m_hwnd), [vk](HWND h) { PostMessageW(h, relayMessage(), vk, 0); });
}

void GlobalHotkeys::handleRelay(unsigned vk) {
    if (m_capture) return;
    HotkeySpec pressed;
    pressed.mods = m_modsDown;      // модификаторы никто не забирает, их слышно
    pressed.vk = vk;
    fire(pressed, false, typingInOurWindow());
}

bool GlobalHotkeys::taken(const QString& seq) {
    const HotkeySpec s = HotkeySpec::parse(seq);
    if (!s.exclusive() || !ensureWindow()) return false;
    for (const HotkeySpec& o : m_owned)
        if (o.vk == s.vk && o.mods == s.mods) return false;
    // Держит второй MeetUp — это не помеха, нажатие он передаст.
    bool ours = false;
    const QString mark = ownMark(s);
    forOtherSinks(HWND(m_hwnd), [&](HWND h) { ours = ours || GetPropW(h, wide(mark)); });
    if (ours) return false;
    // Спросить систему можно только попыткой: взять и сразу вернуть.
    constexpr int kProbeId = ActionCount + 1;
    if (!RegisterHotKey(HWND(m_hwnd), kProbeId, modsOf(s), s.vk)) return true;
    UnregisterHotKey(HWND(m_hwnd), kProbeId);
    return false;
}

bool GlobalHotkeys::startListening() {
    if (m_listening) return true;
    if (!ensureWindow()) return false;

    RAWINPUTDEVICE rid{};
    rid.usUsagePage = 0x01;            // generic desktop
    rid.usUsage = 0x06;                // keyboard
    // INPUTSINK — «отдавай и когда окно не в фокусе»; ради этого всё и затеяно.
    // Клавиши при этом остаются общими: копия события достаётся нам, оригинал
    // как шёл в активную программу, так и идёт.
    rid.dwFlags = RIDEV_INPUTSINK;
    rid.hwndTarget = HWND(m_hwnd);
    if (!RegisterRawInputDevices(&rid, 1, sizeof(rid))) {
        qWarning("GlobalHotkeys: не подписаться на сырой ввод (%lu)", GetLastError());
        return false;
    }
    m_listening = true;
    resetChord();
    return true;
}

void GlobalHotkeys::stopListening() {
    if (!m_listening) return;
    RAWINPUTDEVICE rid{};
    rid.usUsagePage = 0x01;
    rid.usUsage = 0x06;
    rid.dwFlags = RIDEV_REMOVE;
    rid.hwndTarget = nullptr;          // при снятии подписки обязан быть пуст
    RegisterRawInputDevices(&rid, 1, sizeof(rid));
    m_listening = false;
    resetChord();
}

void GlobalHotkeys::resetChord() {
    m_modsDown = 0;
    m_chordPeak = 0;
    m_chordDirty = false;
    m_keysDown.clear();
    m_ctrlDownBit = 0;
}

void GlobalHotkeys::handleRawInput(void* rawInputHandle) {
    RAWINPUT ri{};
    UINT size = sizeof(ri);
    if (GetRawInputData(HRAWINPUT(rawInputHandle), RID_INPUT, &ri, &size,
                        sizeof(RAWINPUTHEADER)) == UINT(-1)) return;
    if (ri.header.dwType != RIM_TYPEKEYBOARD) return;
    const RAWKEYBOARD& kb = ri.data.keyboard;

    // 0xFF драйвер шлёт под собственные нужды (так помечена, например, добавка
    // к Ctrl+NumLock) — это не клавиша.
    if (kb.VKey == 0xFF) return;

    quint32 vk = kb.VKey;
    const bool e0 = (kb.Flags & RI_KEY_E0) != 0;
    const bool up = (kb.Flags & RI_KEY_BREAK) != 0;

    // Сторона клавиши. Общие VK_SHIFT/VK_CONTROL/VK_MENU разводим сами: правую
    // половину клавиатуры помечает префикс E0, а у Shift сторону знает только
    // скан-код (0x2A слева, 0x36 справа) — его и спрашиваем.
    switch (vk) {
    case VK_SHIFT: {
        const UINT sided = MapVirtualKeyW(kb.MakeCode, MAPVK_VSC_TO_VK_EX);
        vk = sided ? sided : VK_LSHIFT;
        break;
    }
    case VK_CONTROL: vk = e0 ? VK_RCONTROL : VK_LCONTROL; break;
    case VK_MENU:    vk = e0 ? VK_RMENU : VK_LMENU; break;
    default: break;
    }

    // Нумпад. При выключенном NumLock его клавиши приходят кодами навигации, и
    // отличить их от настоящих Home/End можно ровно одним признаком: у
    // настоящих есть префикс E0, у нумпада его нет. Без этого бинд на «Num 7»
    // срабатывал бы и на Home.
    if (!e0) {
        switch (vk) {
        case VK_HOME:   vk = VK_NUMPAD7; break;
        case VK_UP:     vk = VK_NUMPAD8; break;
        case VK_PRIOR:  vk = VK_NUMPAD9; break;
        case VK_LEFT:   vk = VK_NUMPAD4; break;
        case VK_CLEAR:  vk = VK_NUMPAD5; break;
        case VK_RIGHT:  vk = VK_NUMPAD6; break;
        case VK_END:    vk = VK_NUMPAD1; break;
        case VK_DOWN:   vk = VK_NUMPAD2; break;
        case VK_NEXT:   vk = VK_NUMPAD3; break;
        case VK_INSERT: vk = VK_NUMPAD0; break;
        case VK_DELETE: vk = VK_DECIMAL; break;
        default: break;
        }
    } else if (vk == VK_RETURN) {
        vk = VK_SEPARATOR;               // Enter на нумпаде (см. HotkeySpec.cpp)
    }

    // Клавиши, которыми управляют самим назначением (отмена, очистка) и полным
    // экраном: их разбирает QML, назначать их биндом нельзя.
    if (m_capture && (vk == VK_ESCAPE || vk == VK_BACK || vk == VK_DELETE || vk == VK_F11))
        return;

    onKey(vk, !up);
    // Состояние клавиш только что изменилось — рация смотрит именно на него.
    syncPtt();
    syncFade();
}

// ---------- разбор аккорда ----------

// Клавиши, отпускания которых мы не увидели. Экран блокировки (Win+L) и окна с
// правами администратора сырой ввод нам не отдают: Win и L там нажали при нас, а
// отпустили уже без нас — и набор «зажатого» врал бы до следующего нажатия той же
// клавиши, то есть ни один аккорд больше не совпал бы. Для клавиши прозрачности
// это особенно зло: ею возвращают невидимое окно. Поэтому на каждом нажатии
// сверяемся с системой; саму нажатую клавишу не спрашиваем — о ней мы и узнали.
void GlobalHotkeys::dropStale(quint32 pressedBit, quint32 pressedVk) {
    static const struct { quint32 bit; int vk; } kMods[] = {
        { HotkeySpec::LCtrl, VK_LCONTROL },  { HotkeySpec::RCtrl, VK_RCONTROL },
        { HotkeySpec::LShift, VK_LSHIFT },   { HotkeySpec::RShift, VK_RSHIFT },
        { HotkeySpec::LAlt, VK_LMENU },      { HotkeySpec::RAlt, VK_RMENU },
        { HotkeySpec::LWin, VK_LWIN },       { HotkeySpec::RWin, VK_RWIN },
    };
    const auto up = [](int vk) { return !(GetAsyncKeyState(vk) & 0x8000); };
    const quint32 before = m_modsDown;
    for (const auto& m : kMods)
        if ((m_modsDown & m.bit) && m.bit != pressedBit && up(m.vk)) m_modsDown &= ~m.bit;
    if (m_modsDown != before) {
        m_chordPeak = m_modsDown;
        if (!m_modsDown) m_chordDirty = false;
    }
    // Коды нумпада — наши, а не системы (см. handleRawInput): при выключенном
    // NumLock она знает ту же клавишу под именем навигации, а Enter нумпада —
    // просто под именем Enter. Не нажата — только если не нажаты оба.
    const auto twin = [](quint32 vk) -> int {
        switch (vk) {
        case VK_NUMPAD7: return VK_HOME;    case VK_NUMPAD8: return VK_UP;
        case VK_NUMPAD9: return VK_PRIOR;   case VK_NUMPAD4: return VK_LEFT;
        case VK_NUMPAD5: return VK_CLEAR;   case VK_NUMPAD6: return VK_RIGHT;
        case VK_NUMPAD1: return VK_END;     case VK_NUMPAD2: return VK_DOWN;
        case VK_NUMPAD3: return VK_NEXT;    case VK_NUMPAD0: return VK_INSERT;
        case VK_DECIMAL: return VK_DELETE;  case VK_SEPARATOR: return VK_RETURN;
        default: return int(vk);
        }
    };
    for (auto it = m_keysDown.begin(); it != m_keysDown.end();)
        it = *it != pressedVk && up(int(*it)) && up(twin(*it)) ? m_keysDown.erase(it)
                                                               : std::next(it);
}

void GlobalHotkeys::onKey(quint32 vk, bool down) {
    const quint32 modBit = HotkeySpec::modBitForVk(vk);

    if (modBit) {
        if (!down) {
            m_modsDown &= ~modBit;
            if (modBit == m_ctrlDownBit) m_ctrlDownBit = 0;
            if (m_modsDown == 0) endChord();
            return;
        }
        dropStale(modBit);
        if (m_modsDown & modBit) return;        // автоповтор зажатого модификатора

        // Раскладки с AltGr (US-International, немецкая и прочие) шлют перед
        // правым Alt фальшивый Ctrl. Он неотличим от настоящего ничем, кроме
        // времени: приходит тем же пакетом ввода, то есть в ту же миллисекунду.
        // Не убрать его — и бинд на правом Alt не сработает никогда.
        if (vk == VK_RMENU && m_ctrlDownBit && m_clock.elapsed() - m_ctrlDownAt <= 2) {
            m_modsDown &= ~m_ctrlDownBit;
            m_chordPeak &= ~m_ctrlDownBit;
            m_ctrlDownBit = 0;
        }
        if (modBit == HotkeySpec::LCtrl || modBit == HotkeySpec::RCtrl) {
            m_ctrlDownBit = modBit;
            m_ctrlDownAt = m_clock.elapsed();
        }
        m_modsDown |= modBit;
        m_chordPeak |= modBit;
        m_modAt = m_clock.elapsed();
        return;
    }

    if (!down) { m_keysDown.remove(vk); return; }

    // Обычная клавиша портит аккорд из модификаторов: RCtrl+C — это копирование,
    // а не бинд на правом Ctrl.
    m_chordDirty = true;
    // Залипший модификатор (Win+L: отпускание досталось экрану блокировки) не
    // дал бы сработать одиночной клавише. Только что нажатые не трогаем: в
    // быстром Ctrl+D к этому моменту Ctrl уже могли отпустить.
    if (m_modsDown && m_clock.elapsed() - m_modAt > 400) dropStale(0, vk);
    const bool repeat = m_keysDown.contains(vk);
    m_keysDown.insert(vk);
    if (repeat && m_capture) return;

    if (m_capture) {
        HotkeySpec spec;
        // Сторону у сочетания не запоминаем: Ctrl+D должен работать любым Ctrl.
        spec.mods = HotkeySpec::anySide(m_modsDown);
        spec.vk = vk;
        finishCapture(spec);
        return;
    }
    HotkeySpec pressed;
    pressed.mods = m_modsDown;
    pressed.vk = vk;
    fire(pressed, repeat, typingInOurWindow());
}

void GlobalHotkeys::endChord() {
    const quint32 peak = m_chordPeak;
    const bool dirty = m_chordDirty;
    m_chordPeak = 0;
    m_chordDirty = false;
    if (!peak) return;

    if (m_capture) {
        // Аккорд с обычной клавишей захват уже закончил на её нажатии — сюда
        // доходят только чистые сочетания модификаторов.
        if (!dirty) {
            HotkeySpec spec;
            spec.mods = peak;
            finishCapture(spec);
        }
        return;
    }
    if (dirty) return;

    HotkeySpec pressed;
    pressed.mods = peak;              // vk == 0 — бинд из одних модификаторов
    fire(pressed);
}

void GlobalHotkeys::fire(const HotkeySpec& pressed, bool repeat, bool typing) {
    for (int i = 0; i < ActionCount; ++i) {
        // В режиме рации клавиша микрофона — не выключатель: её состояние
        // целиком ведёт syncPtt(), и разовое срабатывание тут только сбивало бы
        // микрофон в противоход удержанию.
        if (i == Mic && m_ptt) continue;
        if (i == Fade) continue;      // на удержание — ею ведает syncFade()
        if (!m_owned[i].isEmpty()) continue;   // придёт своим путём (handleHotkey)
        if (repeat && i != Dim && i != Show) continue;
        // Микрофон и прочее — пока идёт звонок и курсор не в чате; клавиши
        // вынесенных окон — пока эти окна есть.
        const bool listening = i < Fade ? m_active : m_popouts || (i == Theme && m_active);
        if (!listening) continue;
        // F-клавишей не печатают: видимость чата меняют, и пока пишут в него.
        if (typing && (i < Fade || !m_specs[i].exclusive())) continue;
        const HotkeySpec& s = m_specs[i];
        if (s.isEmpty() || s.vk != pressed.vk) continue;
        if (!s.modsMatch(pressed.mods)) continue;
        // Услышали сами — значит, больше её никто не держит (второй MeetUp
        // закрыли): пора забрать.
        if (i > Fade && m_popouts && m_specs[i].exclusive()) syncOwned();
        act(i);
        return;                       // одно нажатие — одно действие
    }
}

void GlobalHotkeys::act(int action) {
    switch (action) {
    case Mic:   emit micHotkey();        break;
    case Sound: emit soundHotkey();      break;
    case Cam:   emit camHotkey();        break;
    case Share: emit shareHotkey();      break;
    case Full:  emit fullScreenHotkey(); break;
    case Leave: emit leaveHotkey();      break;
    case Through: emit throughHotkey();  break;
    case Dim:   emit fadeWheel(-kFadeStep); break;
    case Show:  emit fadeWheel(kFadeStep);  break;
    case Theme: emit themeHotkey();      break;
    }
}

// ---------- рация ----------

bool GlobalHotkeys::pttHeld() const { return heldNow(m_specs[Mic]); }

bool GlobalHotkeys::heldNow(const HotkeySpec& s) const {
    if (s.isEmpty()) return false;
    if (s.modifierOnly()) {
        // Аккорд из одних модификаторов: он «зажат», пока набор совпадает и
        // обычных клавиш никто не трогает. Иначе RCtrl-рация открывала бы
        // микрофон на каждом RCtrl+C — ровно та беда, ради которой в обычном
        // режиме бинд ждёт отпускания.
        return m_keysDown.isEmpty() && s.modsMatch(m_modsDown);
    }
    return m_keysDown.contains(s.vk) && s.modsMatch(m_modsDown);
}

void GlobalHotkeys::syncPtt() {
    const bool held = m_ptt && m_active && !m_capture && pttHeld();
    if (held == m_pttDown) return;
    // Печатает человек или нет, проверяем только на ОТКРЫТИИ микрофона: буква,
    // назначенная рацией, в чате должна остаться буквой. На закрытии такой
    // проверки быть не может — иначе микрофон залипал бы открытым ровно в тот
    // момент, когда человек ушёл печатать. Аккорд из одних модификаторов в чат
    // ничего не вписывает, поэтому его — как и в обычном режиме (см. endChord)
    // — набор текста не отменяет.
    if (held && !m_specs[Mic].modifierOnly() && typingInOurWindow()) return;
    m_pttDown = held;
    emit pttChanged(held);
}

// ---------- прозрачность вынесенных окон ----------

void GlobalHotkeys::syncFade() {
    const HotkeySpec& s = m_specs[Fade];
    // Клавише из одних модификаторов другие нажатые не мешают, в отличие от
    // рации: само по себе Ctrl+Alt ничего не делает, пока не крутят колесо, — а
    // одна «залипшая» по нашему счёту клавиша отключила бы его совсем.
    const bool held = m_popouts && !m_capture
        && (s.modifierOnly() ? s.modsMatch(m_modsDown) : heldNow(s));
    if (held == m_fadeDown) return;
    // Буква, назначенная прозрачностью, в поле ввода остаётся буквой.
    if (held && !s.modifierOnly() && typingInOurWindow()) return;
    m_fadeDown = held;
    m_wheelRest = 0;
    if (held) m_wheel->arm(s);
    else m_wheel->disarm();
}

void GlobalHotkeys::onWheel(int delta) {
    if (!m_popouts) return;
    // Аккорд потрачен на колесо: если на те же клавиши назначено что-то ещё
    // (одиночным нажатием), на отпускании оно сработать не должно.
    m_chordDirty = true;
    // Плавные колёса и тачпады шлют доли щелчка — их копим, а не выбрасываем.
    m_wheelRest += delta * kFadeStep;
    const int percent = m_wheelRest / WHEEL_DELTA;
    if (!percent) return;
    m_wheelRest -= percent * WHEEL_DELTA;
    emit fadeWheel(percent);
}

void GlobalHotkeys::finishCapture(const HotkeySpec& spec) {
    const QString text = spec.toText();
    // Клавиша, которую мы не умеем назвать, биндом стать не может — ждём
    // следующую, а не выходим из назначения молча.
    if (text.isEmpty()) return;
    stopCapture();
    emit captured(text);
}

bool GlobalHotkeys::typingInOurWindow() const {
    DWORD pid = 0;
    GetWindowThreadProcessId(GetForegroundWindow(), &pid);
    if (pid != GetCurrentProcessId()) return false;
    const QObject* focus = qGuiApp ? qGuiApp->focusObject() : nullptr;
    // Раз клавиша больше не изымается из системы, бинд на букве срабатывал бы
    // прямо во время набора — и в чате, и в любом другом поле. Пока курсор
    // стоит в тексте, обычные клавиши принадлежат тексту.
    return focus && (focus->inherits("QQuickTextInput") || focus->inherits("QQuickTextEdit"));
}
