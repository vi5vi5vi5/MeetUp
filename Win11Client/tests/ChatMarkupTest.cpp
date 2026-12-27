// Проверки разметки чата: разбор, подсветка, разрезание длинных сообщений.
//   cmake --build out/build/debug --target chat-markup-test
//
// Без QtTest сознательно: в клиенте его нет, и тянуть модуль ради одного
// файла незачем. Ноль — всё сошлось, иначе число провалов.
#include "../src/ChatMarkup.h"

#include <QCoreApplication>
#include <QRegularExpression>
#include <QTextStream>
#include <QVariantMap>

static int g_fail = 0, g_all = 0;
static QTextStream& err() { static QTextStream s(stdout); return s; }

static void check(bool ok, const char* what, const QString& got = QString()) {
    ++g_all;
    if (ok) return;
    ++g_fail;
    err() << "FAIL " << what;
    if (!got.isEmpty()) err() << "\n     вышло: " << got;
    err() << "\n";
}
#define EQ(a, b) do { const QString x = (a), y = (b); check(x == y, #a, x + "\n     ждали: " + y); } while (0)

static ChatMarkup M;

// Только содержимое, без обёртки и цветов.
static QString h(const char* s) {
    QString r = M.toHtml(QString::fromUtf8(s), QColor("#010203"), QColor("#040506"),
                         QColor("#070809"), "Mono");
    r.remove("<p style=\"white-space:pre-wrap;margin:0\">").remove("</p>");
    r.replace("<a href=\"", "[").replace("\" style=\"color:#010203\">", "|").replace("</a>", "]");
    r.replace("<span style=\"font-family:'Mono';background-color:#040506;color:#070809\">&#8239;", "{");
    r.replace("&#8239;</span>", "}");
    return r;
}
static QString kinds(const QString& code, const char* lang) {
    static const char* n[] = { "-", "kw", "ty", "str", "num", "com", "fn", "pre", "tag", "add", "del" };
    QStringList l;
    for (const auto& s : ChatMarkup::tokenize(code, lang))
        l << QString("%1:%2").arg(n[s.kind], code.mid(s.start, s.len));
    return l.join(" ");
}
static QVariantMap at(const QVariantList& l, int i) { return l.value(i).toMap(); }

int main(int argc, char** argv) {
    QCoreApplication app(argc, argv);
    err().setEncoding(QStringConverter::Utf8);

    // ---- строчная разметка ----
    EQ(h("**жир** и *курсив*"), "<b>жир</b> и <i>курсив</i>");
    EQ(h("__под__ ~~зачёрк~~"), "<u>под</u> <s>зачёрк</s>");
    EQ(h("***оба***"), "<b><i>оба</i></b>");
    EQ(h("**a *b* c**"), "<b>a <i>b</i> c</b>");
    EQ(h("**a *b***"), "<b>a <i>b</i></b>");
    EQ(h("_курсив_ snake_case_name"), "<i>курсив</i> snake_case_name");
    EQ(h("2 * 3 * 4, a*b*c, 2**3**4"), "2 * 3 * 4, a*b*c, 2**3**4");
    EQ(h("** пусто ** и ****"), "** пусто ** и ****");
    EQ(h("незакрытая **звезда"), "незакрытая **звезда");
    EQ(h("\\*не курсив\\*"), "*не курсив*");
    EQ(h("`a *b* <c>`"), "{a *b* &lt;c&gt;}");
    EQ(h("``a ` b``"), "{a ` b}");
    EQ(h("`не закрыт"), "`не закрыт");
    EQ(h("<b>чужое</b> & \"\""), "&lt;b&gt;чужое&lt;/b&gt; &amp; &quot;&quot;");
    EQ(h("<img src=x onerror=1>"), "&lt;img src=x onerror=1&gt;");
    EQ(h("a\nb"), "a<br>b");
    EQ(h("**два\nряда**"), "<b>два<br>ряда</b>");
    // ---- ссылки ----
    EQ(h("см. https://a.b/c_d_e."), "см. [https://a.b/c_d_e|https://a.b/c_d_e].");
    EQ(h("(https://a.b/x)"), "([https://a.b/x|https://a.b/x])");
    EQ(h("https://a.b/w_(z)"), "[https://a.b/w_(z)|https://a.b/w_(z)]");
    EQ(h("**https://a.b/x**"), "<b>[https://a.b/x|https://a.b/x]</b>");
    EQ(h("www.a.ru, да"), "[https://www.a.ru|www.a.ru], да");
    EQ(h("https://a.b/?q=1&w=\"2"), "[https://a.b/?q=1&amp;w=|https://a.b/?q=1&amp;w=]&quot;2");
    EQ(h("https:// www."), "https:// www.");
    EQ(M.firstUrl("```\nhttps://code.in/x\n``` и https://out.ru"), "https://out.ru");
    EQ(M.firstUrl("`https://code.in/x`"), "");
    EQ(M.firstUrl("два: www.one.ru https://two.ru"), "https://www.one.ru");

    // ---- блоки ----
    {
        auto p = M.parse(QString::fromUtf8("Глянь:\n```cpp\nint x;\n```\nну как?"));
        check(p.size() == 3, "три части");
        EQ(at(p, 0)["text"].toString(), QString::fromUtf8("Глянь:"));
        EQ(at(p, 1)["kind"].toString(), "code");
        EQ(at(p, 1)["label"].toString(), "C++");
        EQ(at(p, 1)["code"].toString(), "int x;");
        EQ(at(p, 2)["text"].toString(), QString::fromUtf8("ну как?"));
    }
    {
        auto p = M.parse("```int x = 1;```");
        check(p.size() == 1, "однострочный блок");
        EQ(at(p, 0)["code"].toString(), "int x = 1;");
        EQ(at(p, 0)["lang"].toString(), "");
    }
    {
        auto p = M.parse("```py\n  def f():\n\n    pass\n\n```");
        EQ(at(p, 0)["code"].toString(), "  def f():\n\n    pass");
        check(at(p, 0)["lines"].toInt() == 3, "три строки");
        check(at(M.parse("```\nab\n\tabc\nx\n```"), 0)["cols"].toInt() == 7,
              "ширина — по длинной строке, табуляция за четыре");
        const QString all = M.codeHtml("int a;\nint b;\nint c;", "cpp", true);
        const QString two = M.codeHtml("int a;\nint b;\nint c;", "cpp", true, 2);
        check(all.contains(" c;") && !two.contains(" c;") && two.contains(" b;"),
              "сложенный блок красит только видимые строки");
    }
    check(at(M.parse("```cpp\nint x;"), 0)["kind"] == "bubble", "незакрытый — текст");
    check(at(M.parse("``````"), 0)["kind"] == "bubble", "пустой — текст");
    EQ(at(M.parse("```c++\nx\n```"), 0)["label"].toString(), "C++");
    EQ(at(M.parse("```brainfuck\nx\n```"), 0)["label"].toString(), "brainfuck");
    {
        auto p = M.parse(QString::fromUtf8("> Кореш: привет\nсам привет"));
        check(p.size() == 1, "ответ — один пузырь");
        EQ(at(p, 0)["quoteAuthor"].toString(), QString::fromUtf8("Кореш"));
        EQ(at(p, 0)["quote"].toString(), QString::fromUtf8("привет"));
        EQ(at(p, 0)["text"].toString(), QString::fromUtf8("сам привет"));
    }
    {
        auto p = M.parse("a\n> q1\n> q2\nb\n> q3");
        check(p.size() == 3, "цитаты по одной на пузырь");
        EQ(at(p, 1)["quote"].toString(), "q1\nq2");
        EQ(at(p, 1)["text"].toString(), "b");
        EQ(at(p, 2)["quote"].toString(), "q3");
    }
    check(at(M.parse("a > b\n>_<"), 0)["quote"].toString().isEmpty(), "«>_<» не цитата");
    {
        const QString r = M.reply(QString::fromUtf8("Ко:реш"), "```cpp\nint x;\n```", "ok");
        EQ(r, QString::fromUtf8("> Кореш: [C++] int x;\nok"));
        auto p = M.parse(r);
        EQ(at(p, 0)["quoteAuthor"].toString(), QString::fromUtf8("Кореш"));
    }
    EQ(M.preview("**a** `b`\n> old\n~~c~~"), "a b c");
    check(M.preview(QString(500, 'x')).size() <= 141, "предпросмотр короткий");
    check(M.insideFence("```cpp\nint", 10), "внутри блока");
    check(!M.insideFence("```cpp\nint\n```", 14), "после блока");
    check(!M.insideFence("```cpp\nint\n```", 0), "до блока");

    // ---- подсветка ----
    EQ(kinds("#include <vector>", "cpp"), "pre:#include str:<vector>");
    EQ(kinds("int f(const char* s) { return 0x1F'FF; } // да", "cpp"),
       QString::fromUtf8("ty:int fn:f kw:const ty:char kw:return num:0x1F'FF com:// да"));
    EQ(kinds("auto s = u8\"a\\\"b\"; char c = '\\n';", "cpp"),
       "kw:auto str:u8\"a\\\"b\" ty:char str:'\\n'");
    EQ(kinds("R\"x(a \" b)x\" + 1'000", "cpp"), "str:R\"x(a \" b)x\" num:1'000");
    EQ(kinds("std::vector<QString> v; /* a\nb */", "cpp"),
       "ty:std ty:vector ty:QString com:/* a\nb */");
    EQ(kinds("def f(x):\n  '''doc\n  '''\n  return None # c", "python"),
       "kw:def fn:f str:'''doc\n  ''' kw:return ty:None com:# c");
    EQ(kinds("{\"a\": \"b\", \"n\": 1.5e-3, \"t\": true}", "json"),
       "fn:\"a\" str:\"b\" fn:\"n\" num:1.5e-3 fn:\"t\" ty:true");
    EQ(kinds("fn f<'a>(x: &'a str) {}", "rust"), "kw:fn fn:f ty:str");
    EQ(kinds("SELECT id FROM t -- x", "sql"), "kw:SELECT kw:FROM com:-- x");
    EQ(kinds("<a href=\"x\">t</a>", "html"), "tag:<a fn:href str:\"x\" tag:> tag:</a tag:>");
    EQ(kinds("+a\n-b\n c", "diff"), "add:+a del:-b");
    EQ(kinds("echo \"$x\" ${#a} # c", "bash"), "ty:echo str:\"$x\" ty:${#a} com:# c");
    check(ChatMarkup::tokenize("x", "нет такого").isEmpty(), "незнакомый язык — без цвета");
    // Раскраска не имеет права терять или менять текст.
    for (const char* lang : { "cpp", "python", "js", "json", "bash", "html", "css", "yaml", "ini", "rust", "sql", "diff" }) {
        const QString src = "a<b>&\"q' /* x\n# y -- 'z\n\\ `t` ${v} @d 1.2.3 </i> R\"(";
        QString html = M.codeHtml(src, lang, true);
        static const QRegularExpression tags("<[^>]*>");
        html.remove(tags).replace("&lt;", "<").replace("&gt;", ">").replace("&quot;", "\"").replace("&amp;", "&");
        check(html == src, lang, html);
    }
    // ---- догадка о языке ----
    EQ(ChatMarkup::guessLang("int sum(int a, int b) {\n  return a + b;\n}"), "cpp");
    EQ(ChatMarkup::guessLang("#include <x>\n"), "cpp");
    EQ(ChatMarkup::guessLang("def f(a):\n  pass"), "python");
    EQ(ChatMarkup::guessLang("{\"a\": 1}"), "json");
    EQ(ChatMarkup::guessLang("const a = () => { }"), "js");
    EQ(ChatMarkup::guessLang(QString::fromUtf8("просто какой-то текст")), "");

    // ---- разрезание ----
    auto chars = [](const QString& s) { return int(s.size()); };
    auto bytes = [](const QString& s) { return int(s.toUtf8().size()); };
    check(ChatMarkup::split("abc", 10, chars).size() == 1, "короткое не режем");
    {
        const QString big = "```cpp\n" + QString("int x = 1;\n").repeated(5000) + "```";
        const auto whole = ChatMarkup::split(big, 64000, chars);
        check(whole.size() == 1 && whole.first() == big, "пять тысяч строк кода — одно сообщение");
    }
    {
        QString code = "```cpp\n";
        for (int i = 0; i < 200; ++i) code += QString("int value_%1 = %1; // строка\n").arg(i);
        code += "```\nвот";
        const auto parts = ChatMarkup::split(code, 2000, chars);
        check(parts.size() >= 3, "длинный код — несколько частей", QString::number(parts.size()));
        QStringList back;
        for (const QString& p : parts) {
            check(p.size() <= 2000, "часть в пределе", QString::number(p.size()));
            const auto blocks = M.parse(p);
            check(at(blocks, 0)["kind"] == "code", "каждая часть — блок кода", p.left(40));
            EQ(at(blocks, 0)["lang"].toString(), "cpp");
            back << at(blocks, 0)["code"].toString();
        }
        const QString all = back.join("\n");
        check(all.count("int value_") == 200, "ни одной строки не потеряно");
        check(at(M.parse(parts.last()), 1)["text"].toString() == QString::fromUtf8("вот"),
              "хвост на месте", parts.last().right(30));
    }
    {
        const QString one(5000, 'x');
        const auto parts = ChatMarkup::split(one, 2000, chars);
        check(parts.join("") == one, "одна длинная строка цела");
    }
    {
        const QString ru = QString::fromUtf8("Привет, это очень длинное сообщение. ").repeated(120);
        const auto parts = ChatMarkup::split(ru, 1450, bytes);
        bool ok = true;
        for (const QString& p : parts) ok &= bytes(p) <= 1450;
        check(ok, "по байтам — в пределе");
        check(parts.join("") == ru.trimmed() || parts.join("") == ru, "русский текст цел");
    }
    {
        const QString em = QString::fromUtf8("😀").repeated(1500);
        const auto parts = ChatMarkup::split(em, 1999, chars);
        check(parts.join("") == em, "эмодзи не порваны");
        for (const QString& p : parts) check(!p.at(p.size() - 1).isHighSurrogate(), "пара цела");
    }
    {
        // Граница ровно на закрывающей строке — самое скользкое место.
        for (int n = 1960; n <= 2010; ++n) {
            const QString src = "```cpp\n" + QString(n, 'a') + "\n```\nхвост";
            const auto parts = ChatMarkup::split(src, 2000, chars);
            QString code; bool tail = false; bool fits = true;
            for (const QString& p : parts) {
                fits &= p.size() <= 2000;
                for (const QVariant& v : M.parse(p)) {
                    const QVariantMap m = v.toMap();
                    if (m["kind"] == "code") code += m["code"].toString();
                    else tail |= m["text"].toString() == QString::fromUtf8("хвост");
                }
            }
            check(fits && tail && code == QString(n, 'a'), "граница на закрытии",
                  QString("n=%1 частей=%2 кода=%3").arg(n).arg(parts.size()).arg(code.size()));
        }
    }

    err() << (g_fail ? "ПРОВАЛЕНО " : "ok ") << g_all - g_fail << "/" << g_all << "\n";
    err().flush();
    return g_fail;
}
