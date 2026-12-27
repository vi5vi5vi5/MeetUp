#pragma once
#include <QColor>
#include <QObject>
#include <QString>
#include <QStringList>
#include <QVariantList>
#include <QVector>
#include <functional>

// Разметка сообщений чата — как в Discord (в QML: Markup).
//
//   **жирный**  *курсив*  __подчёркнутый__  ~~зачёркнутый~~  `код`
//   ```cpp … ```   блок кода с подсветкой
//   > цитата       она же — ответ на сообщение («> Автор: текст»)
//
// По проводу едет ОБЫЧНЫЙ ТЕКСТ с этими значками, а не разметка: протокол
// чата не меняется, сервер ничего не знает, а клиент постарше (и веб) покажет
// сообщение как есть — со звёздочками, но читаемо.
//
// Всё, что пришло по сети, сначала экранируется и только потом размечается:
// сообщение пишет другой человек, и «<b>» в нём обязано остаться видимым
// текстом, а не стать разметкой.
class ChatMarkup : public QObject {
    Q_OBJECT
public:
    using QObject::QObject;

    // Сообщение -> части в порядке показа:
    //   { kind: "bubble", quoteAuthor, quote, text }  — пузырь: цитата и текст
    //   { kind: "code", lang, label, code, lines, cols } — блок кода; cols —
    //     знаков в самой длинной строке
    // Незакрытая «```» блоком не становится — остаётся текстом, как в Discord.
    Q_INVOKABLE QVariantList parse(const QString& raw) const;

    // Строчная разметка -> HTML для TextEdit.RichText. Цвета приходят из темы:
    // на лаймовом пузыре и на сером они разные.
    Q_INVOKABLE QString toHtml(const QString& text, const QColor& link,
                               const QColor& codeBg, const QColor& codeFg,
                               const QString& monoFont) const;
    // Код с подсветкой. lang — как написали после «```»; пусто — угадываем.
    // maxLines — сколько строк нужно (0 — все): сложенный блок красит только
    // видимое, но язык угадывает по всему коду — цвета при раскрытии не меняются.
    Q_INVOKABLE QString codeHtml(const QString& code, const QString& lang, bool dark,
                                 int maxLines = 0) const;

    // Первая ссылка вне кода: для предпросмотра и карточки Ferry. Адрес внутри
    // блока кода — часть программы, а не то, чем человек поделился.
    Q_INVOKABLE QString firstUrl(const QString& raw) const;
    // Одна строка без значков — для цитаты в ответе.
    Q_INVOKABLE QString preview(const QString& raw) const;
    // Ответ на сообщение: цитата первой строкой, дальше сам текст.
    Q_INVOKABLE QString reply(const QString& author, const QString& quoted,
                              const QString& text) const;
    // Стоит ли курсор внутри незакрытой «```» — тогда Enter переносит строку,
    // а не отправляет недописанную функцию.
    Q_INVOKABLE bool insideFence(const QString& text, int pos) const;

    // Сообщение длиннее предела — на несколько. Нужно только старому серверу:
    // он молча обрезает текст на двух тысячах знаков, у функции пропал бы
    // хвост, а зашифрованное сообщение после такой обрезки не расшифровать
    // вовсе. Режем по строкам, а блок кода на стыке закрываем и открываем
    // заново — подсветка есть в каждой части.
    // cost — «сколько весит» строка (знаки или байты UTF-8), limit — предел.
    static QStringList split(const QString& text, int limit,
                             const std::function<int(const QString&)>& cost);

    // ---- подсветка ----
    enum Tok { Plain, Keyword, Type, String, Number, Comment, Function, Preproc,
               Tag, Added, Removed };
    struct Span { int start; int len; Tok kind; };
    // Раскраска кода; промежутки между отрезками — обычный текст.
    static QVector<Span> tokenize(const QString& code, const QString& lang);
    static QString canonicalLang(const QString& lang);   // "c++" -> "cpp"; "" — не знаем
    static QString langLabel(const QString& lang);       // "cpp" -> "C++"
    static QString guessLang(const QString& code);
};
