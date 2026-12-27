#pragma once
#include <QHash>
#include <QObject>

class MediaSettings;
class QWinEventNotifier;

// Все окна MeetUp — мимо захвата экрана (в QML — Shield; включатель хранит
// MediaSettings::hideFromCapture).
//
// Картинку экрана для браузера, Discord, OBS и снимков собирает сама Windows, и
// окно с пометкой WDA_EXCLUDEFROMCAPTURE она в неё просто не кладёт: на мониторе
// оно есть, на захвате — то, что под ним. Кто снимает, система не различает,
// поэтому и демонстрация из самого MeetUp его окон не покажет.
//
// Помечается каждое окно отдельно, а забытое выдало бы то, что человек считает
// спрятанным. Поэтому окна не перечислены поимённо: за показом следит хук на весь
// поток, где они живут, — главный (окна Qt, системные меню) и любой другой, в
// котором появилось окно (выбор файла Qt открывает в отдельном потоке).
//
// ОПОЗДАТЬ НЕЛЬЗЯ даже на миллисекунду. Если Windows начала анимацию открытия, пока
// окно без пометки, на захвате она доиграет до конца: главное окно мелькало на
// чужой записи по 200 мс раз на пять показов. Поэтому на время показа окно
// накрыто (DWMWA_CLOAK — система его не рисует), а открывается уже помеченным.
//
// НЕВИДИМОЕ ОКНО НЕ ТРОГАТЬ — ни ставить пометку, ни снимать. В ответ на этот вызов
// Windows принимается окно рисовать, и на экране встаёт пустой призрак: щелчка не
// ловит, в захвате его нет, живёт до выхода из программы. Первая версия помечала
// все окна процесса подряд, и у человека вылезли два служебных окна Qt
// (ThemeChangeObserver и ScreenChangeObserver). На то же наступал Chromium
// (правка 5789117). Поэтому спрятанное окно доводится до нужного вида, только
// когда его снова покажут.
//
// Защита от чужих глаз, а не от взлома: телефон, наведённый на монитор, и карта
// захвата на его кабеле видят всё.
class CaptureShield : public QObject {
    Q_OBJECT
    // Хотя бы одно видимое окно пометить не вышло: молчать об этом нельзя,
    // человек считает себя спрятанным.
    Q_PROPERTY(bool failed READ failed NOTIFY failedChanged)
    // Windows старше 10 (2004) прятать бесследно не умеет: вместо окна на
    // захвате чёрный прямоугольник.
    Q_PROPERTY(bool blackout READ blackout CONSTANT)
public:
    explicit CaptureShield(MediaSettings* settings, QObject* parent = nullptr);
    ~CaptureShield() override;

    bool failed() const { return m_failed; }
    bool blackout() const;

signals:
    void failedChanged();

private:
    friend struct ShieldCallbacks;
    void sync();                    // включили или выключили — все видимые разом
    void watchThread(unsigned long thread);
    void setFailed(bool on);
    void watchSettings();           // выключатель повернули в соседнем MeetUp

    MediaSettings* m_settings;
    bool m_failed = false;
    void* m_events = nullptr;       // HWINEVENTHOOK
    struct Watched { void* handle; void* hook; };
    QHash<unsigned long, Watched> m_threads;
    void* m_key = nullptr;          // HKEY раздела настроек
    void* m_keyEvent = nullptr;
    QWinEventNotifier* m_keyNotifier = nullptr;
};
