#include "ChatMarkup.h"

#include <QHash>
#include <QJsonDocument>
#include <QRegularExpression>
#include <QSet>
#include <QVariantMap>

namespace {

// ---------------------------------------------------------------- мелочи

bool isWord(QChar c) { return c.isLetterOrNumber() || c == QLatin1Char('_'); }
bool isIdentStart(QChar c) { return c.isLetter() || c == QLatin1Char('_'); }

QString esc(const QString& s) {
    QString out;
    out.reserve(s.size() + 16);
    for (const QChar c : s) {
        switch (c.unicode()) {
        case '&': out += QLatin1String("&amp;");  break;
        case '<': out += QLatin1String("&lt;");   break;
        case '>': out += QLatin1String("&gt;");   break;
        case '"': out += QLatin1String("&quot;"); break;
        // Управляющие символы QTextDocument понимает по-своему (0xFDD0 и
        // соседи — границы кадров); из чужого сообщения они не нужны.
        default:
            if (c.unicode() >= 0xFDD0 && c.unicode() <= 0xFDEF) break;
            if (c.unicode() < 0x20 && c != '\n' && c != '\t') break;
            out += c;
        }
    }
    return out;
}

// QColor -> "#rrggbb": с альфой ("#aarrggbb") QTextDocument не справляется.
QString hex(const QColor& c) { return c.name(QColor::HexRgb); }

const QRegularExpression& urlRe() {
    static const QRegularExpression re(
        QStringLiteral("(?:https?://|www\\.)[^\\s<>\"'`]+"),
        QRegularExpression::CaseInsensitiveOption);
    return re;
}

// Адрес без хвостовой пунктуации: «example.com/a.» — конец предложения, а не
// часть адреса. Скобку забираем, только если её внутри адреса не открывали:
// «(см. example.com/a)» и «example.com/wiki/Foo_(bar)» — разные случаи, и оба
// встречаются. Звёздочки и тильды на конце — закрывающая разметка вокруг.
QString trimUrl(QString url) {
    while (!url.isEmpty()) {
        const QChar last = url.back();
        if (QStringLiteral(".,;:!?»*~").contains(last)
            || (last == ')' && !url.contains('('))) {
            url.chop(1);
            continue;
        }
        break;
    }
    return url;
}

QString hrefOf(const QString& url) {
    return url.startsWith(QLatin1String("www."), Qt::CaseInsensitive)
               ? QStringLiteral("https://") + url : url;
}

// ---------------------------------------------------------------- блоки

struct Block { bool code = false; QString lang; QString body; };

// Имя языка сразу после «```»: буквы, цифры и «+ # - . _» (c++, c#, objective-c).
int langLength(QStringView s) {
    int n = 0;
    while (n < s.size() && n < 24) {
        const QChar c = s.at(n);
        const bool ok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z')
                        || (c >= '0' && c <= '9')
                        || QStringLiteral("+#-._").contains(c);
        if (!ok) break;
        ++n;
    }
    return n;
}

QList<Block> splitBlocks(const QString& raw) {
    static const QString kFence = QStringLiteral("```");
    QList<Block> out;
    int pos = 0;
    auto text = [&out](QString t) {
        // Перенос строки у самого блока кода — не пустая строка сообщения.
        while (t.startsWith('\n')) t.remove(0, 1);
        while (t.endsWith('\n') || t.endsWith(' ')) t.chop(1);
        if (!t.trimmed().isEmpty()) out.append({ false, QString(), t });
    };
    while (pos < raw.size()) {
        const int open = raw.indexOf(kFence, pos);
        if (open < 0) break;
        const int close = raw.indexOf(kFence, open + 3);
        if (close < 0) break;                      // не закрыли — это просто текст
        QString body = raw.mid(open + 3, close - open - 3);
        QString lang;
        const int n = langLength(body);
        // Язык — только если он один на своей строке: «```int x```» — это код,
        // а не язык «int».
        int after = n;
        while (after < body.size() && (body.at(after) == ' ' || body.at(after) == '\r')) ++after;
        if (after < body.size() && body.at(after) == '\n') {
            lang = body.left(n);
            body.remove(0, after + 1);
        }
        while (body.startsWith('\n')) body.remove(0, 1);
        while (body.endsWith('\n') || body.endsWith(' ') || body.endsWith('\r')) body.chop(1);
        if (body.trimmed().isEmpty()) {            // «``````» — не блок
            pos = close + 3;
            continue;
        }
        text(raw.left(open).mid(out.isEmpty() ? 0 : pos));
        out.append({ true, lang, body });
        pos = close + 3;
    }
    if (out.isEmpty()) return { { false, QString(), raw } };
    text(raw.mid(pos));
    return out;
}

// ---------------------------------------------------------------- строчная разметка

struct Style { QColor link, codeBg, codeFg; QString mono; };

class Inline {
public:
    Inline(const QString& s, const Style* style) : m_s(s), m_style(style) {}

    // style == nullptr — выдать голый текст без значков (для цитаты).
    QString run(int from, int to, int depth = 0) const {
        QString out;
        int i = from;
        while (i < to) {
            const QChar c = m_s.at(i);

            // «\*» — сама звёздочка.
            if (c == '\\' && i + 1 < to && QStringLiteral("\\*_~`>").contains(m_s.at(i + 1))) {
                out += put(m_s.mid(i + 1, 1));
                i += 2;
                continue;
            }
            // Код — раньше всего остального: внутри него значки не работают.
            if (c == '`') {
                int ticks = 1;
                while (i + ticks < to && m_s.at(i + ticks) == '`' && ticks < 2) ++ticks;
                const QString mark(ticks, '`');
                const int end = m_s.indexOf(mark, i + ticks);
                if (end > i + ticks && end + ticks <= to
                    && !m_s.mid(i + ticks, end - i - ticks).trimmed().isEmpty()) {
                    out += code(m_s.mid(i + ticks, end - i - ticks));
                    i = end + ticks;
                    continue;
                }
                out += put(mark);
                i += ticks;
                continue;
            }
            // Адрес: подчёркивания и звёздочки в нём — часть адреса.
            if (c == 'h' || c == 'H' || c == 'w' || c == 'W') {
                const auto m = urlRe().match(m_s, i, QRegularExpression::NormalMatch,
                                             QRegularExpression::AnchorAtOffsetMatchOption);
                if (m.hasMatch()) {
                    const QString url = trimUrl(m.captured().left(to - i));
                    if (url.size() > 8 || (url.size() > 4 && url.at(0).toLower() == 'w')) {
                        out += link(url);
                        i += url.size();
                        continue;
                    }
                }
            }
            // Парные значки. Длинные — раньше коротких.
            if (depth < 6 && (c == '*' || c == '_' || c == '~')) {
                const bool twin = i + 1 < to && m_s.at(i + 1) == c;
                if (twin && c != '~' && i + 2 < to && m_s.at(i + 2) == c) {
                    const int end = closing(i, 3, to);           // ***жирный курсив***
                    if (end > 0) {
                        const QString in = run(i + 3, end, depth + 1);
                        out += c == '*' ? wrap("b", wrap("i", in)) : wrap("u", wrap("i", in));
                        i = end + 3;
                        continue;
                    }
                }
                if (twin) {
                    const int end = closing(i, 2, to);
                    if (end > 0) {
                        const char* tag = c == '*' ? "b" : c == '_' ? "u" : "s";
                        out += wrap(tag, run(i + 2, end, depth + 1));
                        i = end + 2;
                        continue;
                    }
                    out += put(m_s.mid(i, 2));
                    i += 2;
                    continue;
                }
                if (c != '~') {
                    const int end = closing(i, 1, to);
                    if (end > 0) {
                        out += wrap("i", run(i + 1, end, depth + 1));
                        i = end + 1;
                        continue;
                    }
                }
            }
            out += put(m_s.mid(i, 1));
            ++i;
        }
        return out;
    }

private:
    // Где закрывается значок длины n, открытый в i; -1 — это не разметка.
    //
    // Значок работает, только если прижат к словам снаружи и к тексту внутри:
    // «2 * 3 * 4», «a*b*c», «snake_case_name» и «2**3**4» остаются как есть.
    // У Discord правила мягче, но здесь перекидываются кодом, и съеденные
    // звёздочки умножения — худшее, что может сделать разметка.
    int closing(int i, int n, int to) const {
        const QChar c = m_s.at(i);
        if (i > 0 && isWord(m_s.at(i - 1)) && c != '~') return -1;
        const int from = i + n;
        if (from >= to || m_s.at(from).isSpace()) return -1;
        for (int k = from + 1; k + n <= to; ++k) {
            if (m_s.at(k) == '\\') { ++k; continue; }
            if (m_s.at(k) == '`') {                  // код внутри — перешагнуть
                const int e = m_s.indexOf('`', k + 1);
                if (e > 0 && e < to) { k = e; continue; }
            }
            if (m_s.at(k) != c) continue;
            int run = 0;
            while (k + run < to && m_s.at(k + run) == c) ++run;
            const bool tail = k + run >= m_s.size() || !isWord(m_s.at(k + run)) || c == '~';
            if (run == n || (run > n && n == 1 && run == 3) || (run > n && n == 2)) {
                const int at = k + run - n;          // «**a *b***»: закрывает хвост
                if (tail && !m_s.at(k - 1).isSpace()) return at;
            }
            k += run - 1;
        }
        return -1;
    }

    QString put(const QString& t) const {
        if (!m_style) return t;
        return esc(t).replace(QLatin1Char('\n'), QLatin1String("<br>"));
    }
    QString wrap(const char* tag, const QString& in) const {
        if (!m_style) return in;
        return QLatin1Char('<') + QLatin1String(tag) + QLatin1Char('>') + in
             + QLatin1String("</") + QLatin1String(tag) + QLatin1Char('>');
    }
    QString code(const QString& t) const {
        if (!m_style) return t;
        // Узкие неразрывные пробелы по краям — поля плашки: padding у строчных
        // элементов QTextDocument не поддерживает.
        return QStringLiteral("<span style=\"font-family:'%1';background-color:%2;color:%3\">"
                              "&#8239;%4&#8239;</span>")
            .arg(m_style->mono, hex(m_style->codeBg), hex(m_style->codeFg),
                 esc(t).replace(QLatin1Char('\n'), QLatin1String("<br>")));
    }
    QString link(const QString& url) const {
        if (!m_style) return url;
        return QStringLiteral("<a href=\"%1\" style=\"color:%2\">%3</a>")
            .arg(esc(hrefOf(url)), hex(m_style->link), esc(url));
    }

    const QString& m_s;
    const Style* m_style;
};

// ---------------------------------------------------------------- языки

struct Lang {
    const char* id;
    const char* label;
    const char* aliases;            // через пробел, строчными
    const char* keywords;           // через пробел
    const char* types;              // встроенные типы и значения
    const char* line1;              // строчный комментарий
    const char* line2;
    const char* blockOpen;
    const char* blockClose;
    const char* quotes;             // какие кавычки открывают строку
    enum Flag {
        None = 0, Pre = 1,          // «#include» — препроцессор
        Triple = 2,                 // """…""" и '''…'''
        At = 4,                     // @декоратор / @атрибут
        Dollar = 8,                 // $переменная
        NoCase = 16,                // ключевые слова в любом регистре
        Caps = 32,                  // Имя с заглавной — тип
        Keys = 64,                  // «ключ:» / "ключ": — подсветить ключ
        KeysEq = 128,               // «ключ=»
        CharLit = 256,              // '…' — символ, а не строка (C, Rust: 'a)
        MultiTick = 512,            // `…` через несколько строк
    };
    int flags;
};

const char* const kCppKeywords =
    "alignas alignof and and_eq asm auto bitand bitor break case catch class compl concept "
    "const consteval constexpr constinit const_cast continue co_await co_return co_yield "
    "decltype default delete do dynamic_cast else enum explicit export extern final for friend "
    "goto if import inline module mutable namespace new noexcept not not_eq operator or or_eq "
    "override private protected public register reinterpret_cast requires return sizeof static "
    "static_assert static_cast struct switch template this thread_local throw try typedef "
    "typeid typename union using virtual volatile while xor xor_eq signals slots emit foreach "
    "Q_OBJECT Q_PROPERTY Q_INVOKABLE Q_SIGNALS Q_SLOTS Q_EMIT";
const char* const kCppTypes =
    "bool char char8_t char16_t char32_t double float int long short signed unsigned void "
    "wchar_t size_t ssize_t ptrdiff_t intptr_t uintptr_t int8_t int16_t int32_t int64_t "
    "uint8_t uint16_t uint32_t uint64_t string string_view wstring vector map set list deque "
    "array pair tuple optional variant any function unique_ptr shared_ptr weak_ptr "
    "unordered_map unordered_set queue stack span thread mutex lock_guard unique_lock "
    "scoped_lock atomic future promise chrono qint64 quint64 quint32 quint16 quint8 qint32 "
    "qint16 qint8 qreal true false nullptr NULL TRUE FALSE HRESULT HWND DWORD WORD BYTE UINT "
    "LRESULT WPARAM LPARAM BOOL HANDLE std";

const Lang kLangs[] = {
    { "cpp", "C++", "c++ cc cxx hpp hxx h++ hh ino arduino qt", kCppKeywords, kCppTypes,
      "//", "", "/*", "*/", "\"'", Lang::Pre | Lang::Caps | Lang::CharLit },
    { "c", "C", "h",
      "auto break case const continue default do else enum extern for goto if inline register "
      "restrict return sizeof static struct switch typedef union volatile while _Atomic "
      "_Bool _Generic _Noreturn _Static_assert _Thread_local",
      "bool char double float int long short signed unsigned void size_t ssize_t ptrdiff_t "
      "intptr_t uintptr_t int8_t int16_t int32_t int64_t uint8_t uint16_t uint32_t uint64_t "
      "FILE NULL true false TRUE FALSE HWND DWORD HANDLE",
      "//", "", "/*", "*/", "\"'", Lang::Pre | Lang::CharLit },
    { "csharp", "C#", "cs c#",
      "abstract as async await base break case catch checked class const continue default "
      "delegate do else enum event explicit extern finally fixed for foreach get goto if "
      "implicit in init interface internal is lock namespace new operator out override params "
      "partial private protected public readonly record ref return sealed select set sizeof "
      "stackalloc static struct switch this throw try typeof unchecked unsafe using var "
      "virtual volatile when where while with yield from orderby group into let join",
      "bool byte char decimal double dynamic float int long nint nuint object sbyte short "
      "string uint ulong ushort void true false null",
      "//", "", "/*", "*/", "\"'", Lang::Pre | Lang::Caps | Lang::CharLit },
    { "java", "Java", "",
      "abstract assert break case catch class const continue default do else enum exports "
      "extends final finally for goto if implements import instanceof interface module native "
      "new non-sealed package permits private protected public record return sealed static "
      "strictfp super switch synchronized this throw throws transient try var volatile while yield",
      "boolean byte char double float int long short void true false null",
      "//", "", "/*", "*/", "\"'",
      Lang::Triple | Lang::At | Lang::Caps | Lang::CharLit },
    { "kotlin", "Kotlin", "kt kts",
      "abstract actual annotation as break by catch class companion const constructor continue "
      "crossinline data do dynamic else enum expect external final finally for fun get if "
      "import in infix init inline inner interface internal is lateinit noinline object open "
      "operator out override package private protected public reified return sealed set super "
      "suspend tailrec this throw try typealias val var vararg when where while",
      "true false null",
      "//", "", "/*", "*/", "\"'", Lang::Triple | Lang::At | Lang::Caps | Lang::CharLit },
    { "swift", "Swift", "",
      "associatedtype async await break case catch class continue convenience default defer "
      "deinit do dynamic else enum extension fallthrough fileprivate final for func get guard "
      "if import in indirect infix init inout internal is lazy let mutating nonisolated open "
      "operator optional override postfix precedencegroup prefix private protocol public "
      "repeat required rethrows return self set some static struct subscript super switch "
      "throw throws try typealias unowned var weak where while actor any",
      "true false nil", "//", "", "/*", "*/", "\"", Lang::Triple | Lang::At | Lang::Caps },
    { "js", "JavaScript", "javascript jsx mjs cjs node",
      "as async await break case catch class const continue debugger default delete do else "
      "export extends finally for from function get if import in instanceof let new of return "
      "set static super switch this throw try typeof var void while with yield",
      "true false null undefined NaN Infinity console window document Math JSON Object Array "
      "String Number Boolean Promise Map Set Symbol Error Date RegExp",
      "//", "", "/*", "*/", "\"'`", Lang::At | Lang::Caps | Lang::MultiTick },
    { "ts", "TypeScript", "typescript tsx mts",
      "abstract any as asserts async await break case catch class const constructor continue "
      "debugger declare default delete do else enum export extends finally for from function "
      "get if implements import in infer instanceof interface is keyof let namespace new of "
      "override private protected public readonly return satisfies set static super switch "
      "this throw try type typeof unique var void while with yield",
      "true false null undefined NaN Infinity string number boolean object symbol never "
      "unknown bigint console window document Math JSON Promise Array Record Partial",
      "//", "", "/*", "*/", "\"'`", Lang::At | Lang::Caps | Lang::MultiTick },
    { "qml", "QML", "",
      "alias as break case component const continue default delete do else enum export for "
      "function if import in instanceof let new of on pragma property readonly required return "
      "signal switch this throw try typeof var void while id",
      "true false null undefined bool int real double string url color date font point rect "
      "size list variant parent root Qt",
      "//", "", "/*", "*/", "\"'`", Lang::Caps | Lang::Keys | Lang::MultiTick },
    { "python", "Python", "py py3 python3 pyw",
      "and as assert async await break case class continue def del elif else except finally "
      "for from global if import in is lambda match nonlocal not or pass raise return try "
      "while with yield self cls",
      "True False None int float str bool bytes list dict set tuple object type range len "
      "print super enumerate zip map filter open isinstance Exception ValueError TypeError "
      "KeyError RuntimeError",
      "#", "", "", "", "\"'", Lang::Triple | Lang::At | Lang::Caps },
    { "go", "Go", "golang",
      "break case chan const continue default defer else fallthrough for func go goto if "
      "import interface map package range return select struct switch type var",
      "any bool byte comparable complex64 complex128 error float32 float64 int int8 int16 "
      "int32 int64 rune string uint uint8 uint16 uint32 uint64 uintptr true false nil iota "
      "append cap close copy delete len make new panic print println recover",
      "//", "", "/*", "*/", "\"'`", Lang::Caps | Lang::MultiTick },
    { "rust", "Rust", "rs",
      "as async await break const continue crate dyn else enum extern fn for if impl in let "
      "loop match mod move mut pub ref return self Self static struct super trait type union "
      "unsafe use where while",
      "bool char f32 f64 i8 i16 i32 i64 i128 isize str u8 u16 u32 u64 u128 usize String Vec "
      "Option Result Box Rc Arc Some None Ok Err true false",
      "//", "", "/*", "*/", "\"'", Lang::Caps | Lang::CharLit },
    { "php", "PHP", "",
      "abstract and array as break callable case catch class clone const continue declare "
      "default do echo else elseif empty enddeclare endfor endforeach endif endswitch endwhile "
      "enum extends final finally fn for foreach function global goto if implements include "
      "include_once instanceof insteadof interface isset list match namespace new or print "
      "private protected public readonly require require_once return static switch throw trait "
      "try unset use var while xor yield",
      "bool int float string object mixed void null true false self parent",
      "//", "#", "/*", "*/", "\"'", Lang::Dollar | Lang::Caps },
    { "ruby", "Ruby", "rb",
      "alias and begin break case class def defined? do else elsif end ensure for if in module "
      "next not or redo rescue retry return self super then undef unless until when while "
      "yield require require_relative attr_accessor attr_reader attr_writer puts",
      "true false nil", "#", "", "", "", "\"'", Lang::At | Lang::Caps },
    { "lua", "Lua", "",
      "and break do else elseif end for function goto if in local not or repeat return then "
      "until while",
      "true false nil print pairs ipairs require table string math io os self",
      "--", "", "--[[", "]]", "\"'", Lang::None },
    { "json", "JSON", "json5 jsonc", "", "true false null", "//", "", "/*", "*/", "\"",
      Lang::Keys },
    { "bash", "Bash", "sh shell zsh console terminal",
      "if then else elif fi for while until do done case esac function in select return break "
      "continue exit export local readonly declare set unset source alias trap shift eval exec",
      "echo cd ls cat grep sed awk find sudo apt git docker npm node python pip curl wget rm "
      "cp mv mkdir touch chmod chown tar ssh scp kill ps true false",
      "#", "", "", "", "\"'", Lang::Dollar },
    { "powershell", "PowerShell", "ps ps1 pwsh",
      "begin break catch class continue data do dynamicparam else elseif end enum exit filter "
      "finally for foreach from function hidden if in param process return static switch throw "
      "trap try until using while",
      "true false null",
      "#", "", "<#", "#>", "\"'", Lang::Dollar | Lang::NoCase },
    { "batch", "Batch", "bat cmd",
      "call cd copy del dir do echo else endlocal errorlevel exist exit for goto if in md mkdir "
      "move not off on pause rd rem ren rmdir set setlocal shift start type", "",
      "::", "", "", "", "\"", Lang::NoCase },
    { "sql", "SQL", "mysql postgres postgresql sqlite tsql plsql",
      "add all alter and any as asc between by case check column commit constraint create cross "
      "database default delete desc distinct drop else end except exists false foreign from "
      "full group having if in index inner insert intersect into is join key left like limit "
      "not null offset on or order outer over partition primary references returning right "
      "rollback select set table then transaction trigger true truncate union unique update "
      "using values view when where with begin",
      "bigint binary bit blob boolean char date datetime decimal double float int integer "
      "json jsonb money nvarchar numeric real serial smallint text time timestamp tinyint "
      "uuid varchar count sum avg min max coalesce now",
      "--", "", "/*", "*/", "'\"", Lang::NoCase },
    { "css", "CSS", "scss sass less",
      "important media import keyframes supports font-face from to include mixin extend use", "",
      "", "", "/*", "*/", "\"'", Lang::Keys | Lang::At },
    { "yaml", "YAML", "yml", "", "true false null yes no on off", "#", "", "", "", "\"'",
      Lang::Keys },
    { "ini", "INI", "toml conf cfg env properties dotenv", "", "true false yes no on off",
      "#", ";", "", "", "\"'", Lang::KeysEq },
    { "cmake", "CMake", "cmakelists",
      "if else elseif endif foreach endforeach while endwhile function endfunction macro "
      "endmacro return include set unset option project add_executable add_library "
      "add_subdirectory target_link_libraries target_include_directories target_sources "
      "target_compile_definitions target_compile_options find_package cmake_minimum_required "
      "message install configure_file add_custom_command add_custom_target list string file",
      "ON OFF TRUE FALSE PUBLIC PRIVATE INTERFACE REQUIRED COMPONENTS CONFIG STATIC SHARED "
      "VERSION LANGUAGES CXX C", "#", "", "", "", "\"", Lang::Dollar | Lang::NoCase },
    { "docker", "Dockerfile", "dockerfile",
      "from run cmd label expose env add copy entrypoint volume user workdir arg onbuild "
      "stopsignal healthcheck shell as", "", "#", "", "", "", "\"'",
      Lang::Dollar | Lang::NoCase },
    { "glsl", "GLSL", "hlsl shader vert frag wgsl",
      "attribute break case const continue default discard do else for if in inout layout "
      "out precision return struct switch uniform varying while highp mediump lowp cbuffer "
      "register",
      "bool int uint float double void vec2 vec3 vec4 ivec2 ivec3 ivec4 mat2 mat3 mat4 "
      "float2 float3 float4 float4x4 sampler2D samplerCube texture texture2D true false",
      "//", "", "/*", "*/", "\"", Lang::Pre },
    { "asm", "Assembly", "assembly nasm masm s",
      "mov lea push pop call ret jmp je jne jz jnz jg jl jge jle ja jb cmp test add sub mul "
      "imul div idiv inc dec and or xor not shl shr sar nop int syscall section global extern "
      "db dw dd dq resb",
      "eax ebx ecx edx esi edi esp ebp rax rbx rcx rdx rsi rdi rsp rbp r8 r9 r10 r11 r12 r13 "
      "r14 r15 al ah bl bh cl ch dl dh ax bx cx dx xmm0 xmm1 xmm2 xmm3 byte word dword qword ptr",
      ";", "", "", "", "\"'", Lang::NoCase },
    // Эти два разбираются отдельно (см. tokenizeXml/tokenizeDiff).
    { "html", "HTML", "htm xhtml vue svelte", "", "", "", "", "", "", "", Lang::None },
    { "xml", "XML", "svg xaml plist rss xsd", "", "", "", "", "", "", "", Lang::None },
    { "diff", "Diff", "patch", "", "", "", "", "", "", "", Lang::None },
    { "text", "Текст", "txt plain plaintext log none", "", "", "", "", "", "", "", Lang::None },
    { "markdown", "Markdown", "md", "", "", "", "", "", "", "", Lang::None },
};

const Lang* findLang(const QString& name) {
    static const QHash<QString, const Lang*> index = [] {
        QHash<QString, const Lang*> h;
        for (const Lang& l : kLangs) {
            h.insert(QLatin1String(l.id), &l);
            const auto names = QString::fromLatin1(l.aliases).split(' ', Qt::SkipEmptyParts);
            for (const QString& a : names) h.insert(a, &l);
        }
        return h;
    }();
    return index.value(name.toLower(), nullptr);
}

const QSet<QString>& wordSet(const char* words) {
    static QHash<const char*, QSet<QString>> cache;   // зовём только с GUI-потока
    auto it = cache.find(words);
    if (it == cache.end()) {
        const QStringList l = QString::fromLatin1(words).split(' ', Qt::SkipEmptyParts);
        it = cache.insert(words, QSet<QString>(l.begin(), l.end()));
    }
    return it.value();
}

using Tok = ChatMarkup::Tok;
using Span = ChatMarkup::Span;

class Lexer {
public:
    Lexer(const QString& s, const Lang& l)
        : m_s(s), m_l(l), m_kw(wordSet(l.keywords)), m_ty(wordSet(l.types)),
          m_line1(QLatin1String(l.line1)), m_line2(QLatin1String(l.line2)),
          m_bo(QLatin1String(l.blockOpen)), m_bc(QLatin1String(l.blockClose)),
          m_quotes(QLatin1String(l.quotes)) {
        if (l.flags & Lang::NoCase) {
            // Слова сравниваем строчными — и таблицу держим такой же.
            for (const QString& w : m_ty) m_tyLow.insert(w.toLower());
        }
    }

    QVector<Span> run() {
        while (m_i < m_s.size()) step();
        return m_out;
    }

private:
    bool at(const QString& t) const {
        return !t.isEmpty() && QStringView(m_s).mid(m_i).startsWith(t);
    }
    QChar ch(int k = 0) const { return m_i + k < m_s.size() ? m_s.at(m_i + k) : QChar(); }
    void push(int start, Tok kind) {
        if (m_i > start) m_out.append({ start, m_i - start, kind });
    }
    int lineEnd() const {
        const int e = m_s.indexOf('\n', m_i);
        return e < 0 ? m_s.size() : e;
    }
    // Первый непробельный символ строки — здесь?
    bool lineStart() const {
        for (int k = m_i - 1; k >= 0; --k) {
            if (m_s.at(k) == '\n') return true;
            if (!m_s.at(k).isSpace()) return false;
        }
        return true;
    }

    void step() {
        const int start = m_i;
        const QChar c = ch();

        if (at(m_bo)) {                                     // /* … */
            const int e = m_s.indexOf(m_bc, m_i + m_bo.size());
            m_i = e < 0 ? m_s.size() : e + m_bc.size();
            push(start, ChatMarkup::Comment);
            return;
        }
        // «#» в bash — комментарий только в начале слова: ${#arr}, a#b — нет.
        if ((at(m_line1) && !(c == '#' && m_i > 0 && !m_s.at(m_i - 1).isSpace()
                              && (m_l.flags & Lang::Dollar)))
            || at(m_line2)) {
            m_i = lineEnd();
            push(start, ChatMarkup::Comment);
            return;
        }
        if ((m_l.flags & Lang::Pre) && c == '#' && lineStart()) { preproc(); return; }

        if (cppRawString()) return;
        if (m_quotes.contains(c) && !c.isNull()) { if (string()) return; }

        if (c.isDigit() || (c == '.' && ch(1).isDigit())) {
            number();
            push(start, ChatMarkup::Number);
            return;
        }
        if (c == '@' && (m_l.flags & Lang::At) && isIdentStart(ch(1))) {
            ++m_i;
            while (isWord(ch()) || ch() == '.' || ch() == '-') ++m_i;
            push(start, ChatMarkup::Preproc);
            return;
        }
        if (c == '$' && (m_l.flags & Lang::Dollar)) {
            ++m_i;
            if (ch() == '{') {
                const int e = m_s.indexOf('}', m_i);
                m_i = e < 0 ? m_s.size() : e + 1;
            } else {
                while (isWord(ch()) || ch() == ':') ++m_i;
                if (m_i == start + 1 && !ch().isSpace() && !ch().isNull()) ++m_i;   // $? $1
            }
            push(start, ChatMarkup::Type);
            return;
        }
        if (isIdentStart(c)) { word(); return; }
        ++m_i;
    }

    void preproc() {
        // Директива и то, что в <…> или "…", — разным цветом; продолжение
        // строки обратной чертой остаётся директивой.
        int start = m_i;
        ++m_i;
        while (ch() == ' ') ++m_i;
        const int nameAt = m_i;
        while (isWord(ch())) ++m_i;
        const QString name = m_s.mid(nameAt, m_i - nameAt);
        push(start, ChatMarkup::Preproc);
        if (name == QLatin1String("include") || name == QLatin1String("import")) {
            while (ch() == ' ') ++m_i;
            if (ch() == '<') {
                start = m_i;
                const int e = m_s.indexOf('>', m_i), nl = lineEnd();
                m_i = e < 0 || e > nl ? nl : e + 1;
                push(start, ChatMarkup::String);
            }
        }
    }

    bool cppRawString() {
        if (!(m_l.flags & Lang::Pre) || ch() != 'R' || ch(1) != '"') return false;
        if (m_i > 0 && isWord(m_s.at(m_i - 1))) return false;
        const int par = m_s.indexOf('(', m_i + 2);
        if (par < 0 || par - m_i > 18) return false;
        const QString end = QLatin1Char(')') + m_s.mid(m_i + 2, par - m_i - 2) + QLatin1Char('"');
        const int start = m_i, e = m_s.indexOf(end, par + 1);
        m_i = e < 0 ? m_s.size() : e + end.size();
        push(start, ChatMarkup::String);
        return true;
    }

    bool string() {
        const int start = m_i;
        const QChar q = ch();
        if ((m_l.flags & Lang::Triple) && ch(1) == q && ch(2) == q) {
            const int e = m_s.indexOf(QString(3, q), m_i + 3);
            m_i = e < 0 ? m_s.size() : e + 3;
            push(start, ChatMarkup::String);
            return true;
        }
        if (q == '\'' && (m_l.flags & Lang::CharLit)) {
            // 'a', '\n', '\x1F' — символ; одинокий апостроф (Rust: 'static,
            // опечатка) строку до конца кода открывать не должен.
            const int e = m_s.indexOf('\'', m_i + (ch(1) == '\\' ? 3 : 2));
            if (e < 0 || e - m_i > 12 || e > lineEnd()) return false;
            // 'abcd' бывает только в C; в Rust второй апостроф — чужой: <'a>(x: &'a
            if (e - m_i > 2 && ch(1) != '\\' && !(m_l.flags & Lang::Pre)) return false;
            m_i = e + 1;
            push(start, ChatMarkup::String);
            return true;
        }
        const bool multi = q == '`' && (m_l.flags & Lang::MultiTick);
        int k = m_i + 1;
        while (k < m_s.size()) {
            const QChar c = m_s.at(k);
            if (c == '\\') { k += 2; continue; }
            if (c == q) { ++k; break; }
            if (c == '\n' && !multi) break;
            ++k;
        }
        m_i = qMin(k, int(m_s.size()));
        // "ключ": в JSON — это имя поля, а не значение.
        Tok kind = ChatMarkup::String;
        if (m_l.flags & Lang::Keys) {
            int n = m_i;
            while (n < m_s.size() && (m_s.at(n) == ' ' || m_s.at(n) == '\t')) ++n;
            if (n < m_s.size() && m_s.at(n) == ':') kind = ChatMarkup::Function;
        }
        push(start, kind);
        return true;
    }

    void number() {
        const bool hexLike = ch() == '0' && (ch(1).toLower() == 'x' || ch(1).toLower() == 'b');
        if (hexLike) m_i += 2;
        while (m_i < m_s.size()) {
            const QChar c = ch();
            // 1'000'000 — разделитель разрядов C++, а не начало символа.
            if (c.isLetterOrNumber() || c == '_' || c == '.'
                || (c == '\'' && ch(1).isLetterOrNumber() && (m_l.flags & Lang::CharLit))) {
                ++m_i;
                continue;
            }
            if ((c == '+' || c == '-') && !hexLike && m_i > 0
                && m_s.at(m_i - 1).toLower() == 'e' && ch(1).isDigit()) { ++m_i; continue; }
            break;
        }
    }

    void word() {
        const int start = m_i;
        const bool css = qstrcmp(m_l.id, "css") == 0, yaml = qstrcmp(m_l.id, "yaml") == 0;
        while (isWord(ch()) || ((css || yaml || (m_l.flags & Lang::KeysEq))
                                && ch() == '-' && isWord(ch(1)))) ++m_i;
        QString w = m_s.mid(start, m_i - start);
        const bool low = m_l.flags & Lang::NoCase;
        const QString key = low ? w.toLower() : w;

        // Префикс строки: u8"…", L"…", f"…", r"…" — часть литерала.
        if (w.size() <= 2 && (ch() == '"' || ch() == '\'') && m_quotes.contains(ch())
            && !m_kw.contains(key)) {
            const int at = m_out.size();
            if (string()) { if (m_out.size() > at) { m_out[at].start = start; m_out[at].len = m_i - start; } return; }
        }

        int n = m_i;
        while (n < m_s.size() && (m_s.at(n) == ' ' || m_s.at(n) == '\t')) ++n;
        const QChar next = n < m_s.size() ? m_s.at(n) : QChar();

        if ((m_l.flags & Lang::Keys) && next == ':' && !(n + 1 < m_s.size() && m_s.at(n + 1) == ':')
            && !m_kw.contains(key) && m_l.keywords != kCppKeywords) {
            push(start, ChatMarkup::Function);
            return;
        }
        if ((m_l.flags & Lang::KeysEq) && next == '=' && lineStartAt(start)) {
            push(start, ChatMarkup::Function);
            return;
        }
        if (m_kw.contains(key)) {
            push(start, ChatMarkup::Keyword);
            static const QSet<QString> decl{ "fn", "def", "func", "fun", "function" };
            m_declared = decl.contains(key);           // следующее слово — имя функции
            return;
        }
        if (m_declared) { m_declared = false; push(start, ChatMarkup::Function); return; }
        if (m_ty.contains(w) || (low && m_tyLow.contains(key))) {
            push(start, ChatMarkup::Type);
            return;
        }
        const bool scoped = next == ':' && n + 1 < m_s.size() && m_s.at(n + 1) == ':';
        if (scoped) { push(start, ChatMarkup::Type); return; }
        // Все заглавные с подчёркиванием — константа или макрос.
        if (next == '(') { push(start, ChatMarkup::Function); return; }
        if ((m_l.flags & Lang::Caps) && w.size() > 1 && w.at(0).isUpper()) {
            bool allCaps = true;
            for (const QChar c : w) if (c.isLetter() && !c.isUpper()) { allCaps = false; break; }
            push(start, allCaps ? ChatMarkup::Number : ChatMarkup::Type);
        }
    }

    bool lineStartAt(int pos) const {
        for (int k = pos - 1; k >= 0; --k) {
            if (m_s.at(k) == '\n') return true;
            if (!m_s.at(k).isSpace()) return false;
        }
        return true;
    }

    const QString& m_s;
    const Lang& m_l;
    const QSet<QString>& m_kw;
    const QSet<QString>& m_ty;
    QSet<QString> m_tyLow;
    const QString m_line1, m_line2, m_bo, m_bc, m_quotes;
    int m_i = 0;
    bool m_declared = false;
    QVector<Span> m_out;
};

// <тег атрибут="значение"> и <!-- комментарий -->
QVector<Span> tokenizeXml(const QString& s) {
    QVector<Span> out;
    int i = 0;
    while (i < s.size()) {
        const int lt = s.indexOf('<', i);
        if (lt < 0) break;
        if (QStringView(s).mid(lt).startsWith(QLatin1String("<!--"))) {
            const int e = s.indexOf(QLatin1String("-->"), lt);
            i = e < 0 ? s.size() : e + 3;
            out.append({ lt, i - lt, ChatMarkup::Comment });
            continue;
        }
        int k = lt + 1;
        while (k < s.size() && (s.at(k) == '/' || s.at(k) == '!' || s.at(k) == '?')) ++k;
        const int nameEnd = [&] {
            int n = k;
            while (n < s.size() && (isWord(s.at(n)) || QStringLiteral("-:.").contains(s.at(n)))) ++n;
            return n;
        }();
        if (nameEnd == k) { i = lt + 1; continue; }          // «a < b» — не тег
        out.append({ lt, nameEnd - lt, ChatMarkup::Tag });
        k = nameEnd;
        while (k < s.size() && s.at(k) != '>') {
            const QChar c = s.at(k);
            if (c == '"' || c == '\'') {
                const int e = s.indexOf(c, k + 1), end = e < 0 ? s.size() : e + 1;
                out.append({ k, end - k, ChatMarkup::String });
                k = end;
            } else if (isIdentStart(c)) {
                int n = k;
                while (n < s.size() && (isWord(s.at(n)) || QStringLiteral("-:.@").contains(s.at(n)))) ++n;
                out.append({ k, n - k, ChatMarkup::Function });
                k = n;
            } else {
                ++k;
            }
        }
        if (k < s.size()) {
            const int from = k > 0 && (s.at(k - 1) == '/' || s.at(k - 1) == '?') ? k - 1 : k;
            out.append({ from, k + 1 - from, ChatMarkup::Tag });
            ++k;
        }
        i = k;
    }
    return out;
}

QVector<Span> tokenizeDiff(const QString& s) {
    QVector<Span> out;
    int i = 0;
    while (i < s.size()) {
        int e = s.indexOf('\n', i);
        if (e < 0) e = s.size();
        const QStringView line = QStringView(s).mid(i, e - i);
        Tok k = ChatMarkup::Plain;
        if (line.startsWith(QLatin1String("@@"))) k = ChatMarkup::Keyword;
        else if (line.startsWith(QLatin1String("+++")) || line.startsWith(QLatin1String("---"))
                 || line.startsWith(QLatin1String("diff ")) || line.startsWith(QLatin1String("index ")))
            k = ChatMarkup::Comment;
        else if (line.startsWith('+')) k = ChatMarkup::Added;
        else if (line.startsWith('-')) k = ChatMarkup::Removed;
        if (k != ChatMarkup::Plain && e > i) out.append({ i, e - i, k });
        i = e + 1;
    }
    return out;
}

const char* colorOf(Tok k, bool dark) {
    // Второй цвет системы (фиолетовый) — ключевым словам, лайм — строкам;
    // остальное подобрано к ним с контрастом не ниже 4.5:1 на фоне блока.
    switch (k) {
    case ChatMarkup::Keyword:  return dark ? "#b9a3ff" : "#6d3fd6";
    case ChatMarkup::Type:     return dark ? "#6fd3e0" : "#0b6f7d";
    case ChatMarkup::String:   return dark ? "#c1e87a" : "#3f6f00";
    case ChatMarkup::Number:   return dark ? "#ffb27a" : "#a94c00";
    case ChatMarkup::Comment:  return dark ? "#85858f" : "#73736a";
    case ChatMarkup::Function: return dark ? "#8fb8ff" : "#1c58c4";
    case ChatMarkup::Preproc:  return dark ? "#ff93ac" : "#b01e56";
    case ChatMarkup::Tag:      return dark ? "#b9a3ff" : "#6d3fd6";
    case ChatMarkup::Added:    return dark ? "#a6e86a" : "#2f6f00";
    case ChatMarkup::Removed:  return dark ? "#ff8a9d" : "#b3123f";
    default:                   return nullptr;
    }
}

} // namespace

// ---------------------------------------------------------------- наружу

QVariantList ChatMarkup::parse(const QString& raw) const {
    QVariantList out;
    auto bubble = [&out](const QString& author, const QString& quote, QString text) {
        while (text.startsWith('\n')) text.remove(0, 1);
        while (text.endsWith('\n')) text.chop(1);
        if (quote.isEmpty() && text.trimmed().isEmpty()) return;
        QVariantMap m;
        m["kind"] = "bubble";
        m["quoteAuthor"] = author;
        m["quote"] = quote;
        m["text"] = text;
        out.append(m);
    };

    for (const Block& b : splitBlocks(raw)) {
        if (b.code) {
            QVariantMap m;
            QString code = b.body;
            code.replace(QLatin1String("\r\n"), QLatin1String("\n"));
            m["kind"] = "code";
            m["lang"] = b.lang;
            // Незнакомый язык подписываем как назвал его автор, без языка —
            // просто «Код»: догадку за утверждение не выдаём.
            m["label"] = b.lang.isEmpty() ? QStringLiteral("Код") : langLabel(b.lang);
            m["code"] = code;
            int lines = 1, cols = 0, col = 0;
            for (const QChar c : std::as_const(code)) {
                if (c == QLatin1Char('\n')) { ++lines; cols = qMax(cols, col); col = 0; }
                else col += c == QLatin1Char('\t') ? 4 : 1;      // как в codeHtml
            }
            m["lines"] = lines;
            m["cols"] = qMax(cols, col);
            out.append(m);
            continue;
        }

        // Цитаты: подряд идущие строки «> …». Каждая цитата открывает новый
        // пузырь — текст под ней отвечает именно на неё.
        QString author, quote, text;
        const QStringList lines = b.body.split('\n');
        for (int i = 0; i < lines.size(); ++i) {
            const QString& line = lines.at(i);
            if (!line.startsWith(QLatin1String("> "))) {
                text += (text.isEmpty() ? QString() : QStringLiteral("\n")) + line;
                continue;
            }
            bubble(author, quote, text);
            author.clear(); quote.clear(); text.clear();
            QStringList q;
            for (; i < lines.size() && lines.at(i).startsWith(QLatin1String("> ")); ++i)
                q << lines.at(i).mid(2);
            --i;
            quote = q.join('\n');
            // «> Кореш: привет» — ответ: имя отдельно, жирным.
            static const QRegularExpression who(QStringLiteral("^([^:\\n]{1,40}): (.+)$"),
                                                QRegularExpression::DotMatchesEverythingOption);
            const auto m = who.match(quote);
            if (m.hasMatch() && !m.captured(1).contains(QLatin1String("http"))) {
                author = m.captured(1).trimmed();
                quote = m.captured(2);
            }
        }
        bubble(author, quote, text);
    }
    return out;
}

QString ChatMarkup::toHtml(const QString& text, const QColor& link, const QColor& codeBg,
                           const QColor& codeFg, const QString& monoFont) const {
    const Style st{ link, codeBg, codeFg, monoFont };
    // pre-wrap: два пробела подряд и отступы строк остаются как написаны.
    return QStringLiteral("<p style=\"white-space:pre-wrap;margin:0\">")
         + Inline(text, &st).run(0, text.size()) + QStringLiteral("</p>");
}

QString ChatMarkup::codeHtml(const QString& code, const QString& lang, bool dark,
                             int maxLines) const {
    QString src = maxLines > 0 ? code.section('\n', 0, maxLines - 1) : code;
    src.replace('\t', QLatin1String("    "));
    const QVector<Span> spans = tokenize(src, lang.isEmpty() ? guessLang(code) : lang);
    QString out = QStringLiteral("<pre style=\"margin:0\">");
    int pos = 0;
    for (const Span& sp : spans) {
        if (sp.start < pos) continue;                 // отрезки не пересекаются
        out += esc(src.mid(pos, sp.start - pos));
        const char* col = colorOf(sp.kind, dark);
        const QString t = esc(src.mid(sp.start, sp.len));
        out += col ? QStringLiteral("<span style=\"color:%1\">%2</span>")
                         .arg(QLatin1String(col), t) : t;
        pos = sp.start + sp.len;
    }
    out += esc(src.mid(pos));
    return out + QStringLiteral("</pre>");
}

QString ChatMarkup::firstUrl(const QString& raw) const {
    for (const Block& b : splitBlocks(raw)) {
        if (b.code) continue;
        QString s = b.body;
        // Строчный код — тоже код.
        static const QRegularExpression tick(QStringLiteral("`[^`\\n]+`"));
        s.replace(tick, QStringLiteral(" "));
        const auto m = urlRe().match(s);
        if (!m.hasMatch()) continue;
        const QString url = trimUrl(m.captured());
        if (!url.isEmpty()) return hrefOf(url);
    }
    return QString();
}

QString ChatMarkup::preview(const QString& raw) const {
    QStringList parts;
    for (const Block& b : splitBlocks(raw)) {
        if (b.code) {
            const QString first = b.body.section('\n', 0, 0).trimmed();
            parts << QStringLiteral("[%1] %2").arg(
                b.lang.isEmpty() ? QStringLiteral("код") : langLabel(b.lang), first);
            continue;
        }
        QStringList lines;
        // Цитату внутри цитаты не тащим: важен ответ, а не то, на что отвечали.
        const auto all = b.body.split('\n');
        for (const QString& l : all)
            if (!l.startsWith(QLatin1String("> "))) lines << l;
        const QString t = lines.join(' ');
        parts << Inline(t, nullptr).run(0, t.size());
    }
    QString s = parts.join(' ').simplified();
    if (s.size() > 140) {
        int cut = 139;
        if (s.at(cut - 1).isHighSurrogate()) --cut;   // не резать эмодзи пополам
        s = s.left(cut).trimmed() + QChar(0x2026);
    }
    return s;
}

QString ChatMarkup::reply(const QString& author, const QString& quoted,
                          const QString& text) const {
    QString who = author.simplified();
    who.remove(':');
    if (who.size() > 40) who = who.left(40).trimmed();
    QString q = preview(quoted);
    // Значки внутри цитаты уже сняты; «```» обрезанного кода сюда не пройдёт.
    q.remove(QLatin1String("```"));
    return QStringLiteral("> %1: %2\n%3").arg(who, q, text);
}

bool ChatMarkup::insideFence(const QString& text, int pos) const {
    int n = 0, i = 0;
    while ((i = text.indexOf(QLatin1String("```"), i)) >= 0 && i + 3 <= pos) { ++n; i += 3; }
    return n % 2 == 1;
}

QStringList ChatMarkup::split(const QString& text, int limit,
                              const std::function<int(const QString&)>& cost) {
    if (cost(text) <= limit) return { text };

    QStringList out;
    QString cur;            // собираемая часть
    bool fence = false;     // cur сейчас внутри блока кода
    QString fenceOpen;      // чем его открывали: "```cpp"
    static const QString kClose = QStringLiteral("\n```");

    auto flush = [&] {
        if (cur.trimmed().isEmpty() || cur == fenceOpen) return;
        out << (fence ? cur + kClose : cur);
        cur = fence ? fenceOpen : QString();
    };
    auto fits = [&](const QString& s, bool inFence) {
        return cost(inFence ? s + kClose : s) <= limit;
    };

    const QStringList lines = text.split('\n');
    for (QString line : lines) {
        const int marks = int(line.count(QLatin1String("```")));
        const bool after = marks % 2 ? !fence : fence;     // состояние после строки
        const QString joined = cur.isEmpty() ? line : cur + QLatin1Char('\n') + line;
        if (fits(joined, fence || after)) {
            cur = joined;
        } else {
            // Закрывающая строка блока: переносить её в новую часть незачем —
            // flush сам закроет блок, а новая часть началась бы с пустого.
            if (fence && marks == 1 && line.trimmed() == QLatin1String("```")) {
                flush();
                cur.clear();
                fence = false;
                fenceOpen.clear();
                continue;
            }
            flush();
            // Одна строка длиннее предела (минифицированный json) — по кускам.
            for (;;) {
                const QString whole = cur.isEmpty() ? line : cur + QLatin1Char('\n') + line;
                if (fits(whole, fence || after)) { cur = whole; break; }
                int lo = 1, hi = int(line.size());         // сколько знаков влезает
                while (lo < hi) {
                    const int mid = (lo + hi + 1) / 2;
                    const QString probe = (cur.isEmpty() ? QString() : cur + QLatin1Char('\n'))
                                          + line.left(mid);
                    if (fits(probe, fence || after)) lo = mid; else hi = mid - 1;
                }
                int cut = lo;
                // По пробелу, если он недалеко; и не посреди суррогатной пары.
                const int sp = int(line.lastIndexOf(' ', cut - 1));
                if (!fence && sp > cut * 2 / 3) cut = sp + 1;
                if (cut < line.size() && line.at(cut - 1).isHighSurrogate() && cut > 1) --cut;
                cur = (cur.isEmpty() ? QString() : cur + QLatin1Char('\n')) + line.left(cut);
                line.remove(0, cut);
                flush();
            }
        }
        if (marks % 2) {
            fence = after;
            if (fence) {
                // Открывающая строка целиком: «```cpp» — её и повторим.
                const int at = int(line.lastIndexOf(QLatin1String("```")));
                const QString tail = line.mid(at + 3);
                fenceOpen = QStringLiteral("```") + tail.left(langLength(tail));
            } else {
                fenceOpen.clear();
            }
        }
    }
    fence = false;          // хвост — как написан: незакрытое закрывать не нам
    if (!cur.trimmed().isEmpty() && cur != fenceOpen) out << cur;
    return out;
}

QString ChatMarkup::canonicalLang(const QString& lang) {
    const Lang* l = findLang(lang);
    return l ? QLatin1String(l->id) : QString();
}

QString ChatMarkup::langLabel(const QString& lang) {
    const Lang* l = findLang(lang);
    return l ? QString::fromUtf8(l->label) : lang;
}

QVector<ChatMarkup::Span> ChatMarkup::tokenize(const QString& code, const QString& lang) {
    const Lang* l = findLang(lang);
    if (!l) return {};
    const QLatin1String id(l->id);
    if (id == QLatin1String("html") || id == QLatin1String("xml")) return tokenizeXml(code);
    if (id == QLatin1String("diff")) return tokenizeDiff(code);
    if (id == QLatin1String("text") || id == QLatin1String("markdown")) return {};
    return Lexer(code, *l).run();
}

// Язык не назвали. Ищем приметы, которые ни с чем не спутать; сомневаемся —
// не раскрашиваем: чёрно-белый код читается, а раскрашенный невпопад — нет.
QString ChatMarkup::guessLang(const QString& code) {
    const QString t = code.trimmed();
    auto has = [&t](const char* re, QRegularExpression::PatternOptions o =
                                        QRegularExpression::MultilineOption) {
        return QRegularExpression(QLatin1String(re), o).match(t).hasMatch();
    };
    if ((t.startsWith('{') || t.startsWith('['))
        && !QJsonDocument::fromJson(t.toUtf8()).isNull()) return QStringLiteral("json");
    if (has("^\\s*#\\s*(include|define|ifdef|ifndef|pragma)\\b") || has("\\bstd::")
        || has("\\b\\w+::\\w+\\s*\\(") || has("\\bint\\s+main\\s*\\(")) return QStringLiteral("cpp");
    if (has("^(diff --git |@@ -\\d)")) return QStringLiteral("diff");
    if (has("^\\s*using\\s+System\\b") || has("\\bConsole\\.Write")) return QStringLiteral("csharp");
    if (has("^\\s*(def|class)\\s+\\w+.*:\\s*$") || has("^\\s*from\\s+\\w[\\w.]*\\s+import\\b"))
        return QStringLiteral("python");
    if (has("^\\s*import\\s+Qt\\w+")) return QStringLiteral("qml");
    if (has("\\bfn\\s+\\w+\\s*\\(") && has("\\b(let|mut|->|impl)\\b|->")) return QStringLiteral("rust");
    if (has("^\\s*package\\s+\\w+\\s*$") || (has("\\bfunc\\s+") && has(":="))) return QStringLiteral("go");
    if (has("\\bpublic\\s+(static\\s+)?(class|void|interface)\\b")) return QStringLiteral("java");
    if (has("^\\s*(const|let|var)\\s+[\\w{\\[]") || has("=>\\s*[{(]")
        || has("\\bfunction\\s*\\w*\\s*\\(")) return QStringLiteral("js");
    if (has("^\\s*(select\\b.*\\bfrom|insert\\s+into|update\\s+\\w+\\s+set|create\\s+table)\\b",
            QRegularExpression::MultilineOption | QRegularExpression::CaseInsensitiveOption
                | QRegularExpression::DotMatchesEverythingOption)) return QStringLiteral("sql");
    if (has("^\\s*<(!DOCTYPE|html|div|\\?xml|svg|\\w+[^<>]*>.*</)")) return QStringLiteral("html");
    if (has("^#!.*\\b(ba|z)?sh\\b") || has("^\\s*(sudo|apt|cd|git|docker|npm)\\s+\\w"))
        return QStringLiteral("bash");
    // Типичная функция на C/C++ без приметных слов: «int sum(int a, int b) {».
    if (has("^\\s*(static\\s+|inline\\s+|const\\s+|constexpr\\s+)*"
            "(void|int|bool|char|float|double|auto|size_t|unsigned|long)\\b[\\w\\s*&]*\\w+\\s*\\(")
        && t.contains('{')) return QStringLiteral("cpp");
    return QString();
}
