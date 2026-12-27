#include "PipHelper.h"

#include <QCursor>
#include <QGuiApplication>
#include <QPlatformSurfaceEvent>
#include <QScreen>
#include <QTimer>
#include <QWindow>
#include <cmath>

#ifdef Q_OS_WIN
#  ifndef NOMINMAX
#    define NOMINMAX
#  endif
#  include <windows.h>
#  include <commctrl.h>
#  include <dwmapi.h>
#endif

namespace {
#ifdef Q_OS_WIN
// Атрибуты DWM из SDK Windows 11. Объявлены здесь, а не взяты из dwmapi.h:
// у старого SDK их нет, а на Windows 10 вызов просто вернёт ошибку — окно
// останется прямоугольным, и это честный откат, а не поломка.
constexpr DWORD kDwmCornerPreference = 33;   // DWMWA_WINDOW_CORNER_PREFERENCE
constexpr DWORD kDwmCornerRound = 2;         // DWMWCP_ROUND
constexpr DWORD kDwmBorderColor = 34;        // DWMWA_BORDER_COLOR

// Номер нашего подкласса у окна (SetWindowSubclass различает подклассы по
// паре «процедура + номер»).
constexpr UINT_PTR kSubclassId = 0x50495031;   // 'PIP1'

// Минимальный размер окна, логические пиксели. Совпадает с minimumWidth и
// minimumHeight в PipWindow.qml: меньше этого кнопки поверх кадра уже не
// помещаются, а сам кадр перестаёт что-либо показывать.
constexpr int kMinW = 240;
constexpr int kMinH = 135;

// Ниже этой непрозрачности окно пропускает клики, что бы ни говорила кнопка:
// его уже не видно, и ловить щелчки ему незачем.
constexpr qreal kGhost = 0.05;

qreal scaleOf(HWND hwnd) {
    const UINT dpi = GetDpiForWindow(hwnd);
    return dpi ? dpi / 96.0 : 1.0;
}
#endif
} // namespace

#ifdef Q_OS_WIN
struct PipSubclass {
    static LRESULT CALLBACK proc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam,
                                 UINT_PTR id, DWORD_PTR data) {
        auto* self = reinterpret_cast<PipHelper*>(data);
        qintptr result = 0;
        if (self && self->handleMessage(reinterpret_cast<quintptr>(hwnd), msg,
                                        quintptr(wParam), qintptr(lParam), &result))
            return LRESULT(result);
        if (msg == WM_NCDESTROY) {
            // Окно умирает — снять подкласс обязательно: иначе система держит
            // указатель на процедуру, которая может пережить хелпер.
            RemoveWindowSubclass(hwnd, &PipSubclass::proc, id);
            if (self) self->nativeGone(reinterpret_cast<quintptr>(hwnd));
        }
        return DefSubclassProc(hwnd, msg, wParam, lParam);
    }
};
#endif

#ifdef Q_OS_WIN
// Подогнать прямоугольник, который тянут за край edge (WMSZ_*), под пропорции a.
static void keepAspect(HWND hwnd, qreal a, int edge, RECT& r) {
    const qreal k = scaleOf(hwnd);
    int w = r.right - r.left;
    int h = r.bottom - r.top;

    switch (edge) {
    case WMSZ_LEFT:
    case WMSZ_RIGHT:
        h = int(std::lround(w / a));           // тянут вбок — ведёт ширина
        break;
    case WMSZ_TOP:
    case WMSZ_BOTTOM:
        w = int(std::lround(h * a));           // тянут вверх-вниз — высота
        break;
    default: {
        // Угол: ведёт та сторона, которую потянули сильнее. Иначе мелкое
        // движение по вертикали при широком жесте вбок дёргало бы окно.
        RECT cur{};
        GetWindowRect(hwnd, &cur);
        const qreal cw = qMax<LONG>(1, cur.right - cur.left);
        const qreal ch = qMax<LONG>(1, cur.bottom - cur.top);
        if (std::abs(w - cw) / cw >= std::abs(h - ch) / ch)
            h = int(std::lround(w / a));
        else
            w = int(std::lround(h * a));
        break;
    }
    }

    // Нижняя граница — с сохранением пропорций: упёрлись в минимум по
    // одной стороне — вторая подтягивается следом.
    const int minW = int(std::lround(kMinW * k));
    const int minH = int(std::lround(kMinH * k));
    if (w < minW) { w = minW; h = int(std::lround(w / a)); }
    if (h < minH) { h = minH; w = int(std::lround(h * a)); }

    // Верхняя — рабочая область монитора: окно, растянутое за экран,
    // нельзя ни увидеть целиком, ни ухватить за дальний край.
    HMONITOR mon = MonitorFromRect(&r, MONITOR_DEFAULTTONEAREST);
    MONITORINFO mi{};
    mi.cbSize = sizeof(mi);
    if (GetMonitorInfoW(mon, &mi)) {
        const int maxW = mi.rcWork.right - mi.rcWork.left;
        const int maxH = mi.rcWork.bottom - mi.rcWork.top;
        if (w > maxW) { w = maxW; h = int(std::lround(w / a)); }
        if (h > maxH) { h = maxH; w = int(std::lround(h * a)); }
    }

    // Противоположные стороны стоят на месте — двигается только та, за
    // которую тянут (у бокового края — заодно нижняя).
    switch (edge) {
    case WMSZ_LEFT:        r.left = r.right - w;  r.bottom = r.top + h;  break;
    case WMSZ_RIGHT:       r.right = r.left + w;  r.bottom = r.top + h;  break;
    case WMSZ_TOP:         r.top = r.bottom - h;  r.right = r.left + w;  break;
    case WMSZ_BOTTOM:      r.bottom = r.top + h;  r.right = r.left + w;  break;
    case WMSZ_TOPLEFT:     r.left = r.right - w;  r.top = r.bottom - h;  break;
    case WMSZ_TOPRIGHT:    r.right = r.left + w;  r.top = r.bottom - h;  break;
    case WMSZ_BOTTOMLEFT:  r.left = r.right - w;  r.bottom = r.top + h;  break;
    case WMSZ_BOTTOMRIGHT: r.right = r.left + w;  r.bottom = r.top + h;  break;
    default: break;
    }
}
#endif

PipHelper::PipHelper(QObject* parent) : QObject(parent) {
    // Qt сам переносит окна с пропавшего экрана, но место оставляет прежнее, а
    // его больше нет. Ждём, пока система и Qt договорят про новые экраны.
    if (qGuiApp)
        connect(qGuiApp, &QGuiApplication::screenRemoved, this,
                [this] { QTimer::singleShot(600, this, &PipHelper::rescueOffscreen); });
}

PipHelper::~PipHelper() {
#ifdef Q_OS_WIN
    // Окна «картинки в картинке» живут меньше хелпера (он на стеке main), но
    // если какое-то пережило — пусть не зовёт процедуру мёртвого объекта.
    for (auto it = m_windows.cbegin(); it != m_windows.cend(); ++it)
        RemoveWindowSubclass(reinterpret_cast<HWND>(it.key()), &PipSubclass::proc, kSubclassId);
#endif
}

void PipHelper::attach(QWindow* w, const QColor& borderColor) {
    if (!w) return;
    // winId() создаёт нативное окно, если его ещё нет: атрибуты DWM нужно
    // выставить до первого показа, иначе окно мелькнёт прямоугольным.
    if (!w->winId()) return;

    Entry e;
    bool known = false;
    for (auto it = m_windows.begin(); it != m_windows.end() && !known; ++it)
        if (it->window == w) { e = *it; known = true; }
    e.window = w;
    if (borderColor.isValid()) e.border = borderColor;
    if (!known) {
        w->installEventFilter(this);
        // Пересозданное окно Qt показывает заново — пусть не становится при
        // этом активным: человек в это время работает в другой программе.
        w->setProperty("_q_showWithoutActivating", true);
    }
    bind(e);
    if (!known) emit countChanged();
}

void PipHelper::bind(const Entry& entry) {
#ifdef Q_OS_WIN
    const HWND hwnd = reinterpret_cast<HWND>(entry.window->winId());
    if (!hwnd) return;

    // Скругление Windows 11. Окно без рамки система по умолчанию не скругляет:
    // для неё это «всплывашка», а не окно. Просьба явная — и DWM скругляет его
    // так же, как обычные окна (проверено пробой scratchpad/piptest).
    const DWORD corner = kDwmCornerRound;
    DwmSetWindowAttribute(hwnd, kDwmCornerPreference, &corner, sizeof(corner));
    // Рамку — в тон тёмного фона окна: системная светлая обводка вокруг
    // видео читается как выделение, а не как край.
    const COLORREF border = entry.border.isValid()
        ? RGB(entry.border.red(), entry.border.green(), entry.border.blue())
        : RGB(0x33, 0x33, 0x3a);
    DwmSetWindowAttribute(hwnd, kDwmBorderColor, &border, sizeof(border));

    const quintptr key = reinterpret_cast<quintptr>(hwnd);
    Entry& e = m_windows[key];
    e = entry;
    // Повторный вызов с тем же номером лишь обновляет данные подкласса.
    SetWindowSubclass(hwnd, &PipSubclass::proc, kSubclassId, reinterpret_cast<DWORD_PTR>(this));
    // До первого показа: окно, открытое при половинной прозрачности, не должно
    // мигнуть непрозрачным.
    applyStyle(key, e);
#else
    m_windows[quintptr(entry.window->winId())] = entry;
#endif
}

// Нативного окна больше нет. Само окно живо — ждём, когда Qt создаст ему новое.
void PipHelper::nativeGone(quintptr hwnd) {
    const auto it = m_windows.find(hwnd);
    if (it == m_windows.end()) return;
    if (m_moving == hwnd) endMove();
    const Entry e = *it;
    m_windows.erase(it);
    if (e.window) m_homeless.append(e);
    else emit countChanged();
}

bool PipHelper::eventFilter(QObject* watched, QEvent* event) {
    if (event->type() == QEvent::PlatformSurface
        && static_cast<QPlatformSurfaceEvent*>(event)->surfaceEventType()
               == QPlatformSurfaceEvent::SurfaceCreated) {
        for (qsizetype i = 0; i < m_homeless.size(); ++i) {
            if (m_homeless[i].window != watched) continue;
            bind(m_homeless.takeAt(i));
            break;
        }
    }
    return QObject::eventFilter(watched, event);
}

void PipHelper::rescueOffscreen() {
    QScreen* home = QGuiApplication::primaryScreen();
    if (!home) return;
    const QRect wa = home->availableGeometry();
    for (const Entry& e : std::as_const(m_windows)) {
        QWindow* w = e.window;
        if (!w || QGuiApplication::screenAt(w->geometry().center())) continue;
        const QSize s = w->size().boundedTo(wa.size() - QSize(32, 32));
        w->setGeometry(QRect(QPoint(wa.right() - s.width() - 15, wa.bottom() - s.height() - 15), s));
    }
}

void PipHelper::detach(QWindow* w) {
    if (!w) return;
    const int before = count();
    const bool wasThrough = anyThrough();
    for (auto it = m_windows.begin(); it != m_windows.end();) {
        if (it->window == w || it->window.isNull()) {
#ifdef Q_OS_WIN
            RemoveWindowSubclass(reinterpret_cast<HWND>(it.key()), &PipSubclass::proc, kSubclassId);
#endif
            it = m_windows.erase(it);
        } else {
            ++it;
        }
    }
    m_homeless.removeIf([w](const Entry& e) { return e.window == w || e.window.isNull(); });
    w->removeEventFilter(this);
    if (count() != before) emit countChanged();
    if (anyThrough() != wasThrough) emit anyThroughChanged();
}

// ---------- прозрачность и клики насквозь ----------

quintptr PipHelper::wantedExStyle(const Entry& e, quintptr current) const {
#ifdef Q_OS_WIN
    // Не активируется щелчком — у всех вынесенных окон, включая чат, которому
    // Qt.WindowDoesNotAcceptFocus не поставить (в нём печатают).
    quintptr s = current | WS_EX_NOACTIVATE;
    const bool through = e.through || m_opacity <= kGhost;
    // WS_EX_LAYERED, однажды поставленный, оставляем: снятие и возврат стиля
    // перерисовывают окно с морганием, а стоит он почти ничего.
    if (e.layered || through || m_opacity < 0.999) s |= WS_EX_LAYERED;
    // Без LAYERED одинокий TRANSPARENT пропускает клики только к окнам своего
    // же потока — то есть никуда.
    if (through) s |= WS_EX_TRANSPARENT; else s &= ~quintptr(WS_EX_TRANSPARENT);
    return s;
#else
    Q_UNUSED(e)
    return current;
#endif
}

void PipHelper::applyStyle(quintptr key, Entry& e) {
#ifdef Q_OS_WIN
    const HWND hwnd = reinterpret_cast<HWND>(key);
    const quintptr cur = quintptr(GetWindowLongPtrW(hwnd, GWL_EXSTYLE));
    const quintptr want = wantedExStyle(e, cur);
    if (want & WS_EX_LAYERED) e.layered = true;
    if (want != cur) {
        SetWindowLongPtrW(hwnd, GWL_EXSTYLE, LONG_PTR(want));
        // Без SWP_FRAMECHANGED система держит прежние стили в кеше. И ни
        // порядка, ни активности окна эта операция касаться не должна.
        SetWindowPos(hwnd, nullptr, 0, 0, 0, 0,
                     SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE
                         | SWP_NOOWNERZORDER | SWP_FRAMECHANGED);
    }
    // Слоистое окно без заданной непрозрачности не рисуется вовсе — задаём
    // всегда, даже когда она полная.
    if (e.layered)
        SetLayeredWindowAttributes(hwnd, 0, BYTE(qBound(0, qRound(m_opacity * 255), 255)), LWA_ALPHA);
#else
    Q_UNUSED(key) Q_UNUSED(e)
#endif
}

void PipHelper::setOpacity(qreal v) {
    v = qBound(0.0, v, 1.0);
    if (qFuzzyCompare(1 + v, 1 + m_opacity)) return;
    m_opacity = v;
    for (auto it = m_windows.begin(); it != m_windows.end(); ++it) applyStyle(it.key(), *it);
    emit opacityChanged();
}

bool PipHelper::anyThrough() const {
    for (const Entry& e : m_windows)
        if (e.through) return true;
    return false;
}

void PipHelper::setThrough(QWindow* w, bool on) {
    if (!w) return;
    for (auto it = m_windows.begin(); it != m_windows.end(); ++it) {
        if (it->window != w || it->through == on) continue;
        const bool any = anyThrough();
        it->through = on;
        applyStyle(it.key(), *it);
        emit throughChanged(w, on);
        if (anyThrough() != any) emit anyThroughChanged();
        return;
    }
}

bool PipHelper::isThrough(QWindow* w) const {
    for (const Entry& e : m_windows)
        if (e.window == w) return e.through;
    return false;
}

bool PipHelper::toggleThroughAll() {
    const bool on = !anyThrough();
    // Список — копией: обработчик throughChanged в QML волен закрыть окно.
    QList<QPointer<QWindow>> all;
    for (const Entry& e : std::as_const(m_windows)) all << e.window;
    for (const auto& w : all) setThrough(w, on);
    return on && !all.isEmpty();
}

// ---------- фокус ----------

void PipHelper::takeFocus(QWindow* w) {
    if (!w) return;
#ifdef Q_OS_WIN
    const HWND hwnd = reinterpret_cast<HWND>(w->winId());
    const HWND now = GetForegroundWindow();
    if (now == hwnd) return;
    m_focusFrom = reinterpret_cast<quintptr>(now);
    // Передний план Windows отдаёт процессу, получившему последний ввод, а это
    // мы: щёлкнули по нашему полю.
    SetForegroundWindow(hwnd);
#endif
    w->requestActivate();
}

void PipHelper::returnFocus(QWindow* w) {
#ifdef Q_OS_WIN
    if (!w || GetForegroundWindow() != reinterpret_cast<HWND>(w->winId())) return;
    const HWND back = reinterpret_cast<HWND>(m_focusFrom);
    m_focusFrom = 0;
    if (back && IsWindow(back) && IsWindowVisible(back) && !IsIconic(back))
        SetForegroundWindow(back);
#else
    Q_UNUSED(w)
#endif
}

// ---------- перетаскивание ----------

void PipHelper::startMove(QWindow* w) {
    if (!w) return;
#ifdef Q_OS_WIN
    const HWND hwnd = reinterpret_cast<HWND>(w->winId());
    // Пальцем или пером: сообщений мыши не будет, ведёт система.
    if (GetKeyState(VK_LBUTTON) >= 0 || !m_windows.contains(reinterpret_cast<quintptr>(hwnd))) {
        w->startSystemMove();
        return;
    }
    RECT r{};
    GetWindowRect(hwnd, &r);
    // Долей, а не пикселями: на мониторе с другим масштабом окно меняет размер
    // на ходу, и точка хвата должна остаться под курсором.
    m_edge = 0;
    m_grabX = qreal(m_press.x() - r.left) / qMax<LONG>(1, r.right - r.left);
    m_grabY = qreal(m_press.y() - r.top) / qMax<LONG>(1, r.bottom - r.top);
    m_moving = reinterpret_cast<quintptr>(hwnd);
    // Обычно захват уже наш (Qt берёт его на нажатии); без него курсор,
    // обогнавший окно, увёл бы мышь к чужому.
    if (GetCapture() != hwnd) SetCapture(hwnd);
#else
    w->startSystemMove();
#endif
}

void PipHelper::startResize(QWindow* w, int edges) {
    if (!w) return;
#ifdef Q_OS_WIN
    const HWND hwnd = reinterpret_cast<HWND>(w->winId());
    const bool l = edges & Qt::LeftEdge, t = edges & Qt::TopEdge;
    const bool r = edges & Qt::RightEdge, b = edges & Qt::BottomEdge;
    if (GetKeyState(VK_LBUTTON) >= 0 || !m_windows.contains(reinterpret_cast<quintptr>(hwnd))) {
        w->startSystemResize(Qt::Edges(edges));
        return;
    }
    RECT rc{};
    GetWindowRect(hwnd, &rc);
    m_edge = t ? (l ? WMSZ_TOPLEFT : r ? WMSZ_TOPRIGHT : WMSZ_TOP)
           : b ? (l ? WMSZ_BOTTOMLEFT : r ? WMSZ_BOTTOMRIGHT : WMSZ_BOTTOM)
           : l ? WMSZ_LEFT : WMSZ_RIGHT;
    m_startRect = QRect(QPoint(rc.left, rc.top), QSize(rc.right - rc.left, rc.bottom - rc.top));
    m_moving = reinterpret_cast<quintptr>(hwnd);
    if (GetCapture() != hwnd) SetCapture(hwnd);
#else
    w->startSystemResize(Qt::Edges(edges));
#endif
}

// Поставить окно, которое тащат или тянут, туда, куда ушёл курсор.
void PipHelper::followCursor() {
#ifdef Q_OS_WIN
    const auto it = m_windows.constFind(m_moving);
    if (it == m_windows.cend()) return;
    const HWND hwnd = reinterpret_cast<HWND>(m_moving);
    POINT c{};
    RECT r{};
    GetCursorPos(&c);
    GetWindowRect(hwnd, &r);
    if (m_edge) {
        // Растягивание: стороны, за которые тянут, идут за курсором от
        // исходного прямоугольника — так ошибка округления не копится.
        const RECT now = r;
        r = RECT{ m_startRect.left(), m_startRect.top(),
                  m_startRect.left() + m_startRect.width(),
                  m_startRect.top() + m_startRect.height() };
        const int dx = c.x - m_press.x(), dy = c.y - m_press.y();
        const qreal k = scaleOf(hwnd);
        const QSize least = it->window ? it->window->minimumSize() : QSize(kMinW, kMinH);
        const int minW = int(std::lround(least.width() * k));
        const int minH = int(std::lround(least.height() * k));
        const int e = m_edge;
        if (e == WMSZ_LEFT || e == WMSZ_TOPLEFT || e == WMSZ_BOTTOMLEFT)
            r.left = qMin<LONG>(r.left + dx, r.right - minW);
        if (e == WMSZ_RIGHT || e == WMSZ_TOPRIGHT || e == WMSZ_BOTTOMRIGHT)
            r.right = qMax<LONG>(r.right + dx, r.left + minW);
        if (e == WMSZ_TOP || e == WMSZ_TOPLEFT || e == WMSZ_TOPRIGHT)
            r.top = qMin<LONG>(r.top + dy, r.bottom - minH);
        if (e == WMSZ_BOTTOM || e == WMSZ_BOTTOMLEFT || e == WMSZ_BOTTOMRIGHT)
            r.bottom = qMax<LONG>(r.bottom + dy, r.top + minH);
        if (it->aspect > 0) keepAspect(hwnd, it->aspect, e, r);
        if (!EqualRect(&r, &now))
            SetWindowPos(hwnd, nullptr, r.left, r.top, r.right - r.left, r.bottom - r.top,
                         SWP_NOZORDER | SWP_NOOWNERZORDER | SWP_NOACTIVATE);
        return;
    }
    const int x = c.x - int(std::lround(m_grabX * (r.right - r.left)));
    const int y = c.y - int(std::lround(m_grabY * (r.bottom - r.top)));
    if (x != r.left || y != r.top)
        SetWindowPos(hwnd, nullptr, x, y, 0, 0,
                     SWP_NOSIZE | SWP_NOZORDER | SWP_NOOWNERZORDER | SWP_NOACTIVATE);
#endif
}

void PipHelper::endMove() {
    const auto it = m_windows.constFind(m_moving);
    m_moving = 0;
    m_edge = 0;
    if (it != m_windows.cend() && it->window) emit moveFinished(it->window);
}

void PipHelper::setAspect(QWindow* w, qreal aspect) {
    if (!w) return;
    for (auto it = m_windows.begin(); it != m_windows.end(); ++it) {
        if (it->window == w) {
            it->aspect = aspect > 0.1 && aspect < 10 ? aspect : 0;
            return;
        }
    }
}

QRect PipHelper::workArea(QWindow* w) const {
    QScreen* s = w && w->screen() ? w->screen() : QGuiApplication::primaryScreen();
    return s ? s->availableGeometry() : QRect();
}

QRect PipHelper::workAreaAt(int x, int y) const {
    QScreen* s = QGuiApplication::screenAt(QPoint(x, y));
    return s ? s->availableGeometry() : QRect();
}

QRect PipHelper::workAreaAtCursor() const {
    QScreen* s = QGuiApplication::screenAt(QCursor::pos());
    if (!s) s = QGuiApplication::primaryScreen();
    return s ? s->availableGeometry() : QRect();
}

void PipHelper::bringToFront(QWindow* w) {
    if (!w) return;
    // Спрятанное главное окно (звонок живёт в вынесенных). Не show(): тот
    // показал бы его обычным, а прятали, может быть, развёрнутое.
    if (!w->isVisible()) w->setVisible(true);
#ifdef Q_OS_WIN
    const HWND hwnd = reinterpret_cast<HWND>(w->winId());
    // SW_RESTORE возвращает окно в то состояние, из которого его свернули:
    // развёрнутое — развёрнутым. QWindow::showNormal() сделал бы его обычным.
    if (IsIconic(hwnd)) ShowWindow(hwnd, SW_RESTORE);
    // Передний план Windows отдаёт только процессу, который получил последний
    // ввод. Это как раз наш случай: человек только что нажал кнопку в окне
    // «картинки в картинке», то есть ввод пришёл нам.
    SetForegroundWindow(hwnd);
#endif
    w->raise();
    w->requestActivate();
}

void PipHelper::showQuietly(QWindow* w) {
    if (!w) return;
    if (!w->isVisible()) {
        w->setWindowStates(w->windowStates() | Qt::WindowMinimized);
        w->setVisible(true);
    }
    w->alert(0);
}

bool PipHelper::handleMessage(quintptr hwndKey, unsigned message, quintptr wParam,
                              qintptr lParam, qintptr* result) {
#ifdef Q_OS_WIN
    const auto it = m_windows.find(hwndKey);
    if (it == m_windows.end()) return false;
    const HWND hwnd = reinterpret_cast<HWND>(hwndKey);

    switch (message) {
    case WM_SIZING: {
        // Пропорции держит сам системный цикл растягивания: правим
        // предложенный им прямоугольник ДО того, как окно его примет. Тогда
        // окно тянется уже в нужной форме — без полос по краям кадра и без
        // «доворота» после отпускания.
        if (it->aspect <= 0) return false;
        keepAspect(hwnd, it->aspect, int(wParam), *reinterpret_cast<RECT*>(lParam));
        *result = TRUE;
        return true;
    }

    case WM_LBUTTONDOWN:
    case WM_LBUTTONDBLCLK: {
        // За что взялись, запоминаем сейчас: жест QML узнаёт себя только через
        // несколько пикселей, и окно на них отставало бы от курсора.
        POINT c{};
        GetCursorPos(&c);
        m_press = QPoint(c.x, c.y);
        return false;
    }

    case WM_MOUSEMOVE: {
        if (m_moving != hwndKey) return false;
        if (!(wParam & MK_LBUTTON)) { endMove(); return false; }
        followCursor();
        *result = 0;
        return true;           // Qt этих движений не видит: под курсором ничего не меняется
    }

    case WM_LBUTTONUP:
        // Последнее движение могло слиться с отпусканием — доводим.
        if (m_moving == hwndKey) { followCursor(); endMove(); }
        return false;          // отпускание отдаём и Qt — ему заканчивать свой жест

    case WM_CAPTURECHANGED:
        if (m_moving == hwndKey) endMove();
        return false;

    case WM_MOUSEACTIVATE:
        // Щелчок по окну его не активирует — ни по кадру, ни по кнопке, ни при
        // перетаскивании: курсор остаётся там, где человек печатает.
        *result = MA_NOACTIVATE;
        return true;

    case WM_POINTERACTIVATE:                     // то же для пера и пальца
        *result = PA_NOACTIVATE;
        return true;

    case WM_STYLECHANGING:
        // Qt пересобирает расширенный стиль окна сам (смена флагов, полный
        // экран) и о наших битах не знает — дописываем их на лету.
        if (int(wParam) == GWL_EXSTYLE) {
            auto* ss = reinterpret_cast<STYLESTRUCT*>(lParam);
            ss->styleNew = DWORD(wantedExStyle(*it, ss->styleNew));
            if (ss->styleNew & WS_EX_LAYERED) it->layered = true;
        }
        return false;

    case WM_EXITSIZEMOVE:
        // Место и размер — запомнить. Сообщение не съедаем: Qt тоже его ждёт.
        if (it->window) emit moveFinished(it->window);
        return false;

    default:
        return false;
    }
#else
    Q_UNUSED(hwndKey) Q_UNUSED(message) Q_UNUSED(wParam) Q_UNUSED(lParam) Q_UNUSED(result)
    return false;
#endif
}
