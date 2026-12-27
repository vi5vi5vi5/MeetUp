#pragma once
#include <QHash>
#include <QObject>
#include <QPointer>
#include <QColor>
#include <QPoint>
#include <QRect>

class QWindow;

// Нативная обвязка окон «картинка в картинке» (QML: PipHelper).
//
// Само окно — обычный QML Window без рамки; всё, что умеет только Windows,
// живёт здесь:
//
//   * скругление углов Windows 11 и системная тень — без них окно без рамки
//     выглядит вырезанным ножницами прямоугольником поверх чужого приложения;
//   * пропорции кадра при растягивании (WM_SIZING): окно тянется за край и
//     сразу держит 16:9 или что там у демонстрации, без полос по краям и без
//     догоняющего «доворота» после того, как кнопку отпустили;
//   * конец перетаскивания (WM_EXITSIZEMOVE) — QML запоминает место и размер;
//   * прозрачность и «клики насквозь» — см. ниже;
//   * фокус: вынесенное окно не забирает его НИКОГДА, кроме одного случая —
//     человек сам щёлкнул в поле сообщения (takeFocus).
//
// ПРОЗРАЧНОСТЬ одна на все окна (её крутят колесом сразу для всех), «КЛИКИ
// НАСКВОЗЬ» — у каждого окна свои. И то и другое — стили самой Windows
// (WS_EX_LAYERED и WS_EX_TRANSPARENT): сквозь такое окно система проводит клик
// ещё при поиске окна под курсором, до нас он не доходит вовсе. Поэтому ни
// фокус, ни активное окно от него не меняются: для программы под чатом это
// обычный щелчок по ней самой. Пересылать клики руками (SendInput, PostMessage)
// значило бы дёргать фокус на каждом — ровно то, чего здесь быть не должно.
//
// Почти невидимое окно (5 % и меньше) пропускает клики само, что бы ни стояло
// на его кнопке: ловить щелчки чем-то, чего не видно, — значит сломать
// человеку рабочий стол и не сказать об этом.
//
// Перемещение — без магнита к краям, сознательно: окно оставляют где угодно,
// в том числе на стыке мониторов, а прилипание к краю мешало перетащить его
// с одного монитора на другой (жалоба после первой версии).
//
// Сообщения ловятся подклассом оконной процедуры (SetWindowSubclass), а не
// нативным фильтром Qt: Qt 6 пропускает через фильтры только те сообщения,
// которые знает сам, а WM_SIZING среди них нет — проба scratchpad/piptest
// видела WM_ENTERSIZEMOVE и WM_EXITSIZEMOVE в фильтре, но ни одного
// WM_SIZING за всё растягивание.
//
// Перетаскивание и растягивание — свои (startMove, startResize), а не
// QWindow::startSystemMove/startSystemResize. Системный цикл, заканчиваясь,
// рассылает EVENT_SYSTEM_FOREGROUND с нашим окном,
// хотя активным оно не становится и фокус у чужой программы никто не отбирал
// (намерено журналом SetWinEventHook рядом с опросом GetForegroundWindow).
// Человеку это не видно, а вот программа учёта рабочего времени, которая
// слушает эти события, записала бы ему лишнее переключение на каждый сдвиг.
// Системный цикл остался запасным — для пальца и пера.
//
// НОМЕР ОКНА (HWND) меняется под нами: когда монитор отключается или засыпает,
// Qt переносит окна на другой экран и пересоздаёт их. Стили, подкласс и
// прозрачность остаются у старого, уже мёртвого, — и окно переставало слушаться
// колеса и «кликов насквозь», да ещё начинало забирать фокус щелчком. Поэтому
// хозяин записи — QWindow, а новый номер подхватывает eventFilter.
class PipHelper : public QObject {
    Q_OBJECT
    // Непрозрачность всех вынесенных окон, 0..1. Хранит её MediaSettings
    // (pipOpacity), здесь — только действующее значение.
    Q_PROPERTY(qreal opacity READ opacity WRITE setOpacity NOTIFY opacityChanged)
    // Сколько окон сейчас под опекой и пропускает ли клики хоть одно.
    Q_PROPERTY(int count READ count NOTIFY countChanged)
    Q_PROPERTY(bool anyThrough READ anyThrough NOTIFY anyThroughChanged)
public:
    explicit PipHelper(QObject* parent = nullptr);
    ~PipHelper() override;

    // Взять окно под опеку: скругление, тень и пропорции. Повторный
    // вызов безвреден (окно могло пересоздать нативный хендл).
    // border — цвет рамки окна; без него — в тон тёмного видео.
    Q_INVOKABLE void attach(QWindow* w, const QColor& border = QColor());
    Q_INVOKABLE void detach(QWindow* w);
    // Пропорции кадра (ширина/высота); 0 — тянется свободно.
    Q_INVOKABLE void setAspect(QWindow* w, qreal aspect);

    // Повести окно за курсором, пока зажата левая кнопка. Конец — moveFinished.
    Q_INVOKABLE void startMove(QWindow* w);
    // …и потянуть за край или угол (edges — Qt.LeftEdge | Qt.TopEdge и т. п.).
    Q_INVOKABLE void startResize(QWindow* w, int edges);

    qreal opacity() const { return m_opacity; }
    void setOpacity(qreal v);
    int count() const { return int(m_windows.size() + m_homeless.size()); }
    bool anyThrough() const;

    // «Клики насквозь» у одного окна…
    Q_INVOKABLE void setThrough(QWindow* w, bool on);
    Q_INVOKABLE bool isThrough(QWindow* w) const;
    // …и у всех разом (клавиша): пропускает хоть одно — перестают все, иначе
    // начинают все. Возвращает, что вышло.
    Q_INVOKABLE bool toggleThroughAll();

    // Отдать окну клавиатуру: человек щёлкнул в поле сообщения. Запоминает,
    // чей фокус забрали, — returnFocus() вернёт его туда же.
    Q_INVOKABLE void takeFocus(QWindow* w);
    Q_INVOKABLE void returnFocus(QWindow* w);

    // Рабочая область экрана, на котором стоит окно (без панели задач), в
    // логических пикселях Qt. По ней QML ставит окно в угол при первом показе.
    Q_INVOKABLE QRect workArea(QWindow* w) const;
    // Рабочая область экрана, которому принадлежит точка; пустая, если точка
    // не попадает ни на один экран (монитор отключили с прошлого раза).
    Q_INVOKABLE QRect workAreaAt(int x, int y) const;
    // …и экрана, на котором сейчас курсор: туда смотрит человек.
    Q_INVOKABLE QRect workAreaAtCursor() const;

    // Вернуть окно на передний план — из свёрнутого в то состояние, в котором
    // его сворачивали (развёрнутое остаётся развёрнутым: showNormal() тут
    // ошибся бы), и сделать активным.
    Q_INVOKABLE void bringToFront(QWindow* w);
    // Вернуть спрятанное окно в панель задач, ничего не заслоняя и не трогая
    // фокус, и помигать значком.
    Q_INVOKABLE void showQuietly(QWindow* w);

protected:
    bool eventFilter(QObject* watched, QEvent* event) override;

signals:
    // Человек отпустил окно после перетаскивания или растягивания.
    void moveFinished(QWindow* window);
    void opacityChanged();
    void countChanged();
    void anyThroughChanged();
    void throughChanged(QWindow* window, bool on);

private:
    // Оконная процедура-подкласс; data — указатель на PipHelper. Возвращает
    // true, если сообщение обработано и result заполнен.
    bool handleMessage(quintptr hwnd, unsigned msg, quintptr wParam, qintptr lParam,
                       qintptr* result);
    friend struct PipSubclass;

    struct Entry {
        QPointer<QWindow> window;
        QColor border;            // цвет рамки: пересозданному окну — тот же
        qreal aspect = 0;
        bool through = false;     // так велел человек
        bool layered = false;     // стиль прозрачности уже ставили
    };
    // Оформить нативное окно и начать слушать его сообщения.
    void bind(const Entry& entry);
    void nativeGone(quintptr hwnd);
    void rescueOffscreen();       // экран пропал — вернуть окна на видимое место
    // Привести стили окна в соответствие с прозрачностью и «кликами насквозь».
    void applyStyle(quintptr hwnd, Entry& e);
    quintptr wantedExStyle(const Entry& e, quintptr current) const;

    qreal m_opacity = 1.0;
    quintptr m_focusFrom = 0;     // чьё окно было активным до takeFocus
    quintptr m_moving = 0;        // окно, которое сейчас тащат или тянут
    int m_edge = 0;               // за какой край тянут (WMSZ_*); 0 — тащат целиком
    QPoint m_press;               // где нажали левую кнопку…
    QRect m_startRect;            // …и каким окно было, когда потянули, в пикселях экрана
    qreal m_grabX = 0;            // за какую точку окна взялись: доля ширины…
    qreal m_grabY = 0;            // …и высоты
    void followCursor();
    void endMove();
    // Ключ — HWND: в оконную процедуру приходит голое сообщение Windows.
    QHash<quintptr, Entry> m_windows;
    // Окна между двумя номерами: старый уже уничтожен, нового ещё нет.
    QList<Entry> m_homeless;
};
