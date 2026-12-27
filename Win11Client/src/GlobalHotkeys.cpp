#include "GlobalHotkeys.h"
#include "MediaSettings.h"
#include "WheelHook.h"
#include <QGuiApplication>

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>

namespace {

const wchar_t* kSinkClass = L"MeetUpHotkeySink";

LRESULT CALLBACK sinkWndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    if (msg == WM_NCCREATE) {
        auto* cs = reinterpret_cast<CREATESTRUCTW*>(lp);
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(cs->lpCreateParams));
    } else if (msg == WM_INPUT) {
        auto* self = reinterpret_cast<GlobalHotkeys*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
        if (self) self->handleRawInput(reinterpret_cast<void*>(lp));
        // WM_INPUT обязан дойти до DefWindowProc: на нём система освобождает
        // свой буфер под событие.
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

    m_wheel = new WheelHook(this);
    connect(m_wheel, &WheelHook::wheel, this, &GlobalHotkeys::onWheel);
    connect(m_wheel, &WheelHook::middleClick, this, [this] {
        m_chordDirty = true;            // аккорд потрачен: на отпускании не бинд
        emit throughHotkey();
    });
    reloadBindings();
}

GlobalHotkeys::~GlobalHotkeys() {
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
    m_ptt = m_settings->pushToTalk();
    refreshListener();
}

// ---------- приёмник сырого ввода ----------

void GlobalHotkeys::refreshListener() {
    bool anyBound = false;
    for (int i = 0; i < Fade; ++i)
        if (!m_specs[i].isEmpty()) { anyBound = true; break; }
    const bool popBound = !m_specs[Fade].isEmpty() || !m_specs[Through].isEmpty();
    // Вне конференции и без единого бинда слушать нечего: чужие нажатия нам
    // тогда не нужны, и просить их у системы незачем.
    if (m_capture || (m_active && anyBound) || (m_popouts && popBound)) startListening();
    else stopListening();
    // Рацию гасим здесь, а не в каждом вызывающем: сюда сходятся все причины,
    // по которым она могла перестать действовать, — ушли из конференции, начали
    // назначать клавишу, выключили сам режим.
    syncPtt();
    syncFade();
}

bool GlobalHotkeys::startListening() {
    if (m_listening) return true;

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
void GlobalHotkeys::dropStale(quint32 pressedBit) {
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
    // Нумпад не спрашиваем: при выключенном NumLock его коды — наши, а не
    // системы (см. handleRawInput), и она честно ответит «не нажата».
    const auto ours = [](quint32 vk) {
        return (vk >= VK_NUMPAD0 && vk <= VK_NUMPAD9) || vk == VK_DECIMAL || vk == VK_SEPARATOR;
    };
    for (auto it = m_keysDown.begin(); it != m_keysDown.end();)
        it = !ours(*it) && up(int(*it)) ? m_keysDown.erase(it) : std::next(it);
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
        return;
    }

    if (!down) { m_keysDown.remove(vk); return; }

    // Обычная клавиша портит аккорд из модификаторов: RCtrl+C — это копирование,
    // а не бинд на правом Ctrl.
    m_chordDirty = true;
    if (m_keysDown.contains(vk)) return;        // автоповтор зажатой клавиши
    m_keysDown.insert(vk);

    if (m_capture) {
        HotkeySpec spec;
        // Сторону у сочетания не запоминаем: Ctrl+D должен работать любым Ctrl.
        spec.mods = HotkeySpec::anySide(m_modsDown);
        spec.vk = vk;
        finishCapture(spec);
        return;
    }
    if (typingInOurWindow()) return;

    HotkeySpec pressed;
    pressed.mods = m_modsDown;
    pressed.vk = vk;
    fire(pressed);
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

void GlobalHotkeys::fire(const HotkeySpec& pressed) {
    for (int i = 0; i < ActionCount; ++i) {
        // В режиме рации клавиша микрофона — не выключатель: её состояние
        // целиком ведёт syncPtt(), и разовое срабатывание тут только сбивало бы
        // микрофон в противоход удержанию.
        if (i == Mic && m_ptt) continue;
        if (i == Fade) continue;      // на удержание — ею ведает syncFade()
        // Микрофон и прочее — пока идёт звонок и курсор не в чате; «клики
        // насквозь» — пока есть чему их пропускать.
        if (!(i == Through ? m_popouts : m_active)) continue;
        const HotkeySpec& s = m_specs[i];
        if (s.isEmpty() || s.vk != pressed.vk) continue;
        if (!s.modsMatch(pressed.mods)) continue;
        switch (i) {
        case Mic:   emit micHotkey();        break;
        case Sound: emit soundHotkey();      break;
        case Cam:   emit camHotkey();        break;
        case Share: emit shareHotkey();      break;
        case Full:  emit fullScreenHotkey(); break;
        case Leave: emit leaveHotkey();      break;
        case Through: emit throughHotkey();  break;
        }
        return;                       // одно нажатие — одно действие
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
    const bool held = m_popouts && !m_capture && heldNow(s);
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
    // Пять процентов на щелчок. Плавные колёса и тачпады шлют доли щелчка —
    // их копим, а не выбрасываем.
    m_wheelRest += delta * 5;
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
