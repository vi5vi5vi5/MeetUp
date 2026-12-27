#include "config/ServerConfig.h"

#include <optional>

#include <QByteArray>
#include <QByteArrayList>
#include <QDir>
#include <QFile>
#include <QHash>
#include <QSaveFile>
#include <QStringDecoder>
#include <QTextStream>
#include <QUrl>

#ifndef MEETUP_COMMIT
#define MEETUP_COMMIT "unknown"
#endif
#ifndef MEETUP_MODIFIED
#define MEETUP_MODIFIED 0
#endif
#ifndef MEETUP_BUILD_TIME
#define MEETUP_BUILD_TIME ""
#endif

namespace {

const char *kFileName = "meetup.conf";

// Образец конфига: всё закомментировано, значения равны умолчаниям. Человек
// раскомментирует строку — и только тогда что-то меняется. Так файл заодно
// работает справочником: какие ключи вообще есть и что они значат, видно, не
// заглядывая в README.
//
// Из него же берутся новые ключи для файлов, созданных прошлыми версиями
// (addMissingKeys). Поэтому вид строгий: пояснение и сразу под ним
// `#ключ = значение` без пробела после решётки, между ключами — пустая строка.
const char *kSample = R"conf(# MeetUp — настройки сервера.
#
# Файл создан сервером при первом запуске. Он лежит в примонтированной папке
# mount/, поэтому переживает и пересборку образа, и `git pull`.
#
# Все значения ниже равны умолчаниям — раскомментируйте строку, чтобы
# поменять. После правки перезапустите сервер:
#     docker compose restart app
#
# Любой ключ можно переопределить переменной окружения вида
# MEETUP_<СЕКЦИЯ>_<КЛЮЧ>, например MEETUP_WEB_ENABLED=false. Окружение
# сильнее файла.

[server]
# Имя инстанса. Его видят на странице входа и в десктопном клиенте после
# ввода адреса сервера.
#name = MeetUp

# Адрес, по которому сервер виден снаружи, — для ссылок-приглашений.
# Сам сервер стоит за прокси и своего внешнего имени не знает.
#public_url = https://meetup.example.com

[web]
# Раздавать ли веб-клиент. false — на сервере не остаётся ни одной страницы,
# которую можно открыть браузером: только JSON API и WebSocket-релей.
# Десктопные клиенты при этом работают полностью.
#enabled = true

[auth]
# Пускать ли новых людей регистрироваться: open | closed. Закрыли — кнопки
# регистрации не будет и в клиентах: они спрашивают у сервера, что разрешено.
#
# Значением считается ВСЁ после знака равенства, включая решётки и пробелы в
# середине: дописывать комментарий в ту же строку нельзя.
#registration = open

# Пускать ли в комнаты без аккаунта. false вместе с registration = closed даёт
# полностью частный сервер: войти может только тот, кого завели руками.
#allow_anonymous_join = true

# Сколько дней живёт сессия входа (продлевается на половине срока).
#session_ttl_days = 30

# Нижняя граница длины пароля аккаунта.
#min_password_len = 8

# Стоимость PBKDF2. Поднимать безопасно: старые хеши проверяются со своей
# стоимостью и тихо перевариваются при следующем входе. Опускать — ослабление,
# а не ускорение; имеет смысл только на совсем слабом железе.
#pbkdf2_iters = 64000

[rooms]
# Кто может завести разовую комнату:
#   open    — кто угодно (как было всегда)
#   account — только вошедшие
#   off     — никто; работают только личные комнаты
#
# Это главный вентиль против замусоривания. Ручка создания комнат не требует
# ничего: на открытом сервере с неё снимается несколько тысяч комнат в минуту.
#anonymous_create = open

# Потолок живых разовых комнат; 0 — без потолка. Личных комнат не касается: их
# число ограничено числом аккаунтов, и запирать владельца снаружи из-за чужого
# мусора неправильно.
#max_total = 0

# Сколько секунд пустая комната ждёт сборщика мусора. Пауза нужна, чтобы обрыв
# связи последнего участника не убивал комнату вместе с историей чата.
#idle_ttl_s = 600

# Сколько личных комнат человек может держать за собой. Каждая — со своим
# кодом-ссылкой, паролем и приглашениями.
#max_personal_per_user = 1

# Нижняя граница длины кода личной комнаты. На публичном сервере короткие коды
# разбирают первыми.
#code_min_len = 3

# Ссылок-приглашений на одну комнату.
#max_aliases_per_room = 5

[media]
# Сколько демонстраций экрана может идти в комнате одновременно.
#
# Поднимать дороже, чем кажется: сервер рассылает все потоки всем участникам —
# он не знает, кто на что смотрит, — поэтому исходящий трафик растёт кратно.
# Клиент разбирает только ту демонстрацию, которую видит, но получает все.
# Ориентир: три демонстрации в режиме «Источник» на 4K — это около 18 Мбит/с
# входящих каждому участнику.
#max_screen_shares = 1

[chat]
# Сообщений в истории комнаты — её получает каждый вошедший.
#history_size = 500

# Картинок в истории; у более старых данные освобождаются, текст остаётся.
# Это потолок памяти, а не удобство: комната, набитая картинками до предела,
# держит около 20 МБ — и ещё десять минут после ухода последнего участника.
#history_images = 24

# Потолок картинки в чате, КБ.
#image_max_kb = 440

# Самое длинное сообщение, в знаках. Клиент узнаёт предел при входе и длиннее
# не отправляет, а предлагает послать файлом. Вся переписка комнаты в памяти
# ограничена отдельно: как бы ни писали, старые сообщения уступают место новым.
#text_max = 64000

# Предпросмотр ссылок: сервер сам открывает ссылку из чата и показывает
# участникам заголовок, описание и картинку страницы. Сам — чтобы адреса
# участников не увидел тот, кто прислал ссылку, и чтобы работало в браузере.
# Ходит только на публичные адреса, ничего не пишет на диск и в журнал.
# false — карточек нет, ссылки остаются ссылками.
#link_previews = true

[ferry]
# Релей Ferry (github.com/vi5vi5vi5/Ferry) для отправки файлов из чата:
# клиенты предлагают его по умолчанию, человек может выбрать свой. Сервер
# MeetUp к релею не ходит и файлов не видит — в чат уходит только ссылка.
# Пусто — своего релея нет; ссылки Ferry клиенты открывают и без этого.
#relay = https://ferry.example.com

[log]
# Что писать в журнал (docker logs):
#   off     — молчание, включая ошибки
#   errors  — строки старта, предупреждения и ошибки        (умолчание)
#   normal  — плюс события: подключения, вход в комнату, регистрации
#
# Умолчание здесь — единственное, которое отличается от поведения старых
# версий, и это сознательно: события содержат имена участников, коды комнат
# и логины, а MeetUp обещает, что журнала подключений нет.
#level = errors
)conf";

// Разобранный файл: "секция/ключ" -> значение. Чтение одноразовое, поэтому
// прочитанные ключи отсюда вынимаются — что осталось, то в конфиге лишнее.
class Ini
{
public:
    // Возвращает false, только если файл есть, но не читается.
    bool read(const QString &path, QStringList *warnings)
    {
        QFile f(path);
        if (!f.exists())
            return true;
        if (!f.open(QIODevice::ReadOnly | QIODevice::Text)) {
            warnings->append(QStringLiteral("не удалось прочитать %1").arg(path));
            return false;
        }

        QTextStream in(&f);
        QString section;
        int lineNo = 0;
        while (!in.atEnd()) {
            ++lineNo;
            QString line = in.readLine().trimmed();
            if (line.isEmpty() || line.startsWith(QLatin1Char('#'))
                || line.startsWith(QLatin1Char(';')))
                continue;

            if (line.startsWith(QLatin1Char('[')) && line.endsWith(QLatin1Char(']'))) {
                section = line.mid(1, line.size() - 2).trimmed().toLower();
                continue;
            }

            const int eq = line.indexOf(QLatin1Char('='));
            if (eq <= 0) {
                warnings->append(QStringLiteral("%1:%2 — строка не похожа на «ключ = значение»")
                                     .arg(path).arg(lineNo));
                continue;
            }
            const QString key = line.left(eq).trimmed().toLower();
            const QString value = line.mid(eq + 1).trimmed();
            m_values.insert(section + QLatin1Char('/') + key, value);
        }
        return true;
    }

    // Значение ключа: сначала окружение, потом файл. Найденный ключ считается
    // разобранным и из остатка исчезает.
    std::optional<QString> take(const char *section, const char *key)
    {
        const QByteArray env = qgetenv(QByteArrayLiteral("MEETUP_") + QByteArray(section).toUpper()
                                       + '_' + QByteArray(key).toUpper());
        const QString path = QLatin1String(section) + QLatin1Char('/') + QLatin1String(key);
        const auto it = m_values.find(path);
        std::optional<QString> fromFile;
        if (it != m_values.end()) {
            fromFile = it.value();
            m_values.erase(it);
        }
        if (!env.isNull())
            return QString::fromUtf8(env).trimmed();
        return fromFile;
    }

    // Ключи, которых сервер не знает: почти всегда это опечатка, и молчать о
    // ней нельзя — человек будет уверен, что настройка применилась.
    QStringList leftovers() const
    {
        QStringList out = m_values.keys();
        out.sort();
        return out;
    }

private:
    QHash<QString, QString> m_values;
};

// ---- Дополнение файла от прошлой версии ----
//
// Образец пишется один раз, а ключи появляются и потом. Без этого человек,
// обновивший сервер, жил бы на умолчаниях, не зная, что их можно поменять.
//
// Работаем с байтами, а не через Ini: файл принадлежит человеку, и всё, что в
// нём было, — порядок, заметки, концы строк — должно остаться как было.

// Ключ в строке, действующей или закомментированной. Пусто — строка не о ключе.
QByteArray keyIn(const QByteArray &line)
{
    qsizetype from = 0;
    while (from < line.size() && (line[from] == '#' || line[from] == ';'
                                  || line[from] == ' ' || line[from] == '\t'))
        ++from;
    const qsizetype eq = line.indexOf('=', from);
    if (eq < 0)
        return {};
    const QByteArray key = line.mid(from, eq - from).trimmed().toLower();
    for (const char c : key) {
        if (!((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_'))
            return {};                      // «# Закрыли = …» — это проза
    }
    return key;
}

// Имя секции, если строка — её заголовок.
QByteArray sectionIn(const QByteArray &line)
{
    const QByteArray t = line.trimmed();
    return t.startsWith('[') && t.endsWith(']') ? t.mid(1, t.size() - 2).trimmed().toLower()
                                                : QByteArray();
}

// Настройка из образца: где живёт и строки, которыми описана.
struct SampleKey
{
    QByteArray section;
    QByteArray key;
    QByteArrayList lines;       // пояснение и `#ключ = значение`
};

QList<SampleKey> sampleKeys()
{
    QList<SampleKey> out;
    QByteArray section;
    QByteArrayList block;
    for (QByteArray line : QByteArray(kSample).split('\n')) {
        if (line.endsWith('\r'))
            line.chop(1);
        if (const QByteArray s = sectionIn(line); !s.isEmpty()) {
            section = s;
            block.clear();
        } else if (line.isEmpty()) {
            block.clear();
        } else {
            block.append(line);
            const QByteArray key = keyIn(line);
            if (!section.isEmpty() && !key.isEmpty() && line.size() > 1 && line[1] != ' ')
                out.append({section, key, block});
        }
    }
    return out;
}

// Где в файле кончается секция. Конец — последняя строка с ключом, а не
// следующий заголовок: между ними может стоять заметка к следующей секции, и
// вклиниваться между ней и её заголовком нельзя.
struct SectionSpot
{
    qsizetype last = -1;        // -1 — секции в файле нет
    bool empty = true;          // под заголовком ещё ни одного ключа
    QByteArrayList keys;
};

SectionSpot findSection(const QByteArrayList &lines, const QByteArray &name)
{
    SectionSpot spot;
    QByteArray section;
    for (qsizetype i = 0; i < lines.size(); ++i) {
        const QByteArray line = lines[i].trimmed();
        if (const QByteArray s = sectionIn(line); !s.isEmpty()) {
            section = s;
            if (section == name) {
                spot.last = i;
                spot.empty = true;
            }
            continue;
        }
        if (section != name || line.isEmpty())
            continue;
        const QByteArray key = keyIn(line);
        // Непонятная, но действующая строка тоже держит место: вставить перед
        // ней заголовок значило бы унести её в чужую секцию.
        if (key.isEmpty() && (line.startsWith('#') || line.startsWith(';')))
            continue;
        spot.last = i;
        spot.empty = false;
        spot.keys.append(key);
    }
    return spot;
}

// Дописывает недостающее в текст файла; в added — «секция.ключ».
QByteArray withMissingKeys(const QByteArray &text, QStringList *added)
{
    const QList<SampleKey> sample = sampleKeys();
    const QByteArray cr = text.contains("\r\n") ? QByteArray("\r") : QByteArray();

    QByteArray bom;
    QByteArray body = text;
    if (body.startsWith("\xEF\xBB\xBF")) {
        bom = body.left(3);
        body.remove(0, 3);
    }
    QByteArrayList lines = body.split('\n');

    for (const SampleKey &want : sample) {
        SectionSpot spot = findSection(lines, want.section);
        if (spot.keys.contains(want.key))
            continue;

        QByteArrayList fresh;
        const bool newSection = spot.last < 0;
        if (newSection) {
            // Новую секцию ставим туда же, где она в образце, — за ближайшей
            // предыдущей, что есть в файле. Не нашлась — в конец.
            for (const SampleKey &other : sample) {
                if (other.section == want.section)
                    break;
                if (const SectionSpot s = findSection(lines, other.section); s.last >= 0)
                    spot = s;
            }
            if (spot.last < 0) {
                spot.last = lines.size() - 1;
                while (spot.last >= 0 && lines[spot.last].trimmed().isEmpty())
                    --spot.last;
            }
        }
        // Пустая строка сверху не нужна началу файла и первому ключу секции.
        if (spot.last >= 0 && (newSection || !spot.empty))
            fresh.append(cr);
        if (newSection)
            fresh.append('[' + want.section + ']' + cr);
        for (const QByteArray &line : want.lines)
            fresh.append(line + cr);

        // Последней строке файла могло не хватать перевода строки.
        if (spot.last >= 0 && !lines[spot.last].endsWith(cr))
            lines[spot.last] += cr;
        const qsizetype next = spot.last + 1;
        if (next >= lines.size())
            fresh.append(QByteArray());             // файл кончается переводом строки
        else if (!lines[next].trimmed().isEmpty())
            fresh.append(cr);
        for (qsizetype i = 0; i < fresh.size(); ++i)
            lines.insert(next + i, fresh[i]);
        added->append(QString::fromLatin1(want.section + '.' + want.key));
    }
    return bom + lines.join('\n');
}

// Дополняет файл на диске. Возвращает, что дописано; пусто — всё уже было или
// не вышло (о чём сказано в warnings: сервер при этом работает как работал).
QStringList addMissingKeys(const QString &path, QStringList *warnings)
{
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly))
        return {};                                  // об этом скажет Ini::read
    const QByteArray old = f.readAll();
    f.close();

    // Блокнот умеет сохранить файл в UTF-16; наши байты его бы испортили.
    QStringDecoder utf8(QStringDecoder::Utf8);
    const QString decoded = utf8(old);
    if (utf8.hasError() || decoded.contains(QChar(u'\0'))) {
        warnings->append(QStringLiteral("%1: файл не в UTF-8, новые настройки в него не "
                                        "дописываю — пересохраните в UTF-8").arg(path));
        return {};
    }

    QStringList added;
    const QByteArray fresh = withMissingKeys(old, &added);
    if (added.isEmpty())
        return {};

    const auto giveUp = [&](QString why) {
        while (why.endsWith(QLatin1Char('.')))
            why.chop(1);
        warnings->append(QStringLiteral("%1: есть новые настройки (%2), но дописать их не вышло: "
                                        "%3. Описание — в config/README.md")
                             .arg(path, added.join(QLatin1String(", ")), why));
        return QStringList();
    };

    // Пишем в тот же файл, а не подменяем новым: в докере сервер работает от
    // root, и подмена отобрала бы файл у того, кто правит его без sudo.
    // Открываем без усечения и до копии — нет прав, значит, не тронем ничего.
    if (!f.open(QIODevice::ReadWrite))
        return giveUp(f.errorString());
    const QString backup = path + QLatin1String(".bak");
    QFile::remove(backup);
    if (!QFile::copy(path, backup))
        return giveUp(QStringLiteral("не создаётся копия %1").arg(backup));

    if (f.write(fresh) != fresh.size() || !f.flush()) {
        // Кончилось место: новое всегда длиннее старого, поэтому под старое
        // место на диске уже есть.
        const QString why = f.errorString();
        f.seek(0);
        f.write(old);
        f.flush();
        f.resize(old.size());
        return giveUp(why);
    }
    return added;
}

bool parseBool(const QString &raw, bool fallback, const char *where, QStringList *warnings)
{
    const QString v = raw.trimmed().toLower();
    if (v == QLatin1String("true") || v == QLatin1String("yes")
        || v == QLatin1String("on") || v == QLatin1String("1"))
        return true;
    if (v == QLatin1String("false") || v == QLatin1String("no")
        || v == QLatin1String("off") || v == QLatin1String("0"))
        return false;
    warnings->append(QStringLiteral("%1: «%2» — не да и не нет, оставляю %3")
                         .arg(QLatin1String(where), raw,
                              fallback ? QStringLiteral("true") : QStringLiteral("false")));
    return fallback;
}

// Целое с границами. Выход за границы — это не «поправим молча», а повод
// сказать вслух: человек, написавший 0 там, где 0 ломает сервер, должен об
// этом узнать, а не гадать, почему ничего не изменилось.
int parseInt(const QString &raw, int fallback, int min, int max,
             const char *where, QStringList *warnings)
{
    bool ok = false;
    const int v = raw.trimmed().toInt(&ok);
    if (!ok) {
        warnings->append(QStringLiteral("%1: «%2» — не число, оставляю %3")
                             .arg(QLatin1String(where), raw, QString::number(fallback)));
        return fallback;
    }
    if (v < min || v > max) {
        warnings->append(QStringLiteral("%1: %2 вне разумных границ (%3…%4), оставляю %5")
                             .arg(QLatin1String(where), QString::number(v),
                                  QString::number(min), QString::number(max),
                                  QString::number(fallback)));
        return fallback;
    }
    return v;
}

} // namespace

ServerConfig ServerConfig::load(const QString &dataDir)
{
    ServerConfig cfg;
    cfg.path = QDir(dataDir).filePath(QLatin1String(kFileName));

    // Файла нет — кладём образец: он избавляет человека от поиска «а где вообще
    // настройки». Есть — дописываем ключи, появившиеся с тех пор.
    if (!QFile::exists(cfg.path)) {
        QSaveFile sample(cfg.path);
        if (sample.open(QIODevice::WriteOnly | QIODevice::Text)) {
            sample.write(kSample);
            cfg.createdNow = sample.commit();
        }
        if (!cfg.createdNow)
            cfg.warnings.append(QStringLiteral("не удалось создать %1").arg(cfg.path));
    } else {
        cfg.addedKeys = addMissingKeys(cfg.path, &cfg.warnings);
    }

    Ini ini;
    ini.read(cfg.path, &cfg.warnings);

    if (const auto v = ini.take("server", "name"))
        cfg.name = v->isEmpty() ? cfg.name : *v;
    if (const auto v = ini.take("server", "public_url"))
        cfg.publicUrl = *v;

    if (const auto v = ini.take("web", "enabled"))
        cfg.webEnabled = parseBool(*v, cfg.webEnabled, "web.enabled", &cfg.warnings);

    if (const auto v = ini.take("auth", "registration")) {
        const QString mode = v->trimmed().toLower();
        if (mode == QLatin1String("open"))
            cfg.registrationOpen = true;
        else if (mode == QLatin1String("closed"))
            cfg.registrationOpen = false;
        else
            cfg.warnings.append(QStringLiteral("auth.registration: «%1» — не open и не "
                                               "closed, оставляю open").arg(*v));
    }
    if (const auto v = ini.take("auth", "allow_anonymous_join"))
        cfg.allowAnonymousJoin = parseBool(*v, cfg.allowAnonymousJoin,
                                           "auth.allow_anonymous_join", &cfg.warnings);
    if (const auto v = ini.take("auth", "session_ttl_days"))
        cfg.sessionTtlDays = parseInt(*v, cfg.sessionTtlDays, 1, 3650,
                                      "auth.session_ttl_days", &cfg.warnings);
    if (const auto v = ini.take("auth", "min_password_len"))
        cfg.minPasswordLen = parseInt(*v, cfg.minPasswordLen, 1, 128,
                                      "auth.min_password_len", &cfg.warnings);
    if (const auto v = ini.take("auth", "pbkdf2_iters"))
        cfg.pbkdf2Iters = parseInt(*v, cfg.pbkdf2Iters, 1000, 10000000,
                                   "auth.pbkdf2_iters", &cfg.warnings);

    if (const auto v = ini.take("rooms", "anonymous_create")) {
        const QString mode = v->trimmed().toLower();
        if (mode == QLatin1String("open"))
            cfg.anonymousCreate = RoomCreate::Open;
        else if (mode == QLatin1String("account"))
            cfg.anonymousCreate = RoomCreate::Account;
        else if (mode == QLatin1String("off"))
            cfg.anonymousCreate = RoomCreate::Off;
        else
            cfg.warnings.append(QStringLiteral("rooms.anonymous_create: «%1» — не "
                                               "open/account/off, оставляю open").arg(*v));
    }
    if (const auto v = ini.take("rooms", "max_total"))
        cfg.maxTotalRooms = parseInt(*v, cfg.maxTotalRooms, 0, 10000000,
                                     "rooms.max_total", &cfg.warnings);
    if (const auto v = ini.take("rooms", "idle_ttl_s"))
        cfg.roomIdleTtlS = parseInt(*v, cfg.roomIdleTtlS, 10, 86400,
                                    "rooms.idle_ttl_s", &cfg.warnings);
    if (const auto v = ini.take("rooms", "max_personal_per_user"))
        cfg.maxPersonalPerUser = parseInt(*v, cfg.maxPersonalPerUser, 1, 100,
                                          "rooms.max_personal_per_user", &cfg.warnings);
    if (const auto v = ini.take("rooms", "code_min_len"))
        cfg.codeMinLen = parseInt(*v, cfg.codeMinLen, 1, 32,
                                  "rooms.code_min_len", &cfg.warnings);
    if (const auto v = ini.take("rooms", "max_aliases_per_room"))
        cfg.maxAliasesPerRoom = parseInt(*v, cfg.maxAliasesPerRoom, 0, 1000,
                                         "rooms.max_aliases_per_room", &cfg.warnings);

    if (const auto v = ini.take("media", "max_screen_shares"))
        cfg.maxScreenShares = parseInt(*v, cfg.maxScreenShares, 1, 16,
                                       "media.max_screen_shares", &cfg.warnings);

    if (const auto v = ini.take("chat", "history_size"))
        cfg.chatHistorySize = parseInt(*v, cfg.chatHistorySize, 0, 100000,
                                       "chat.history_size", &cfg.warnings);
    if (const auto v = ini.take("chat", "history_images"))
        cfg.chatHistoryImages = parseInt(*v, cfg.chatHistoryImages, 0, 10000,
                                         "chat.history_images", &cfg.warnings);
    if (const auto v = ini.take("chat", "image_max_kb"))
        cfg.chatImageMaxKb = parseInt(*v, cfg.chatImageMaxKb, 1, 100000,
                                      "chat.image_max_kb", &cfg.warnings);
    // Снизу — 2000: ровно столько вправе прислать клиент, который о пределе не
    // знает. Сверху — чтобы сообщение заведомо помещалось в кадр WebSocket.
    if (const auto v = ini.take("chat", "text_max"))
        cfg.chatTextMax = parseInt(*v, cfg.chatTextMax, 2000, 1000000,
                                   "chat.text_max", &cfg.warnings);
    if (const auto v = ini.take("chat", "link_previews"))
        cfg.chatLinkPreviews = parseBool(*v, cfg.chatLinkPreviews,
                                         "chat.link_previews", &cfg.warnings);

    if (const auto v = ini.take("ferry", "relay")) {
        // Клиенты склеивают адрес с путями API («<релей>/api/transfers»), и
        // хвостовой слэш дал бы двойной. Адрес без схемы или с путём —
        // почти наверняка опечатка: молча отдать его клиентам значило бы
        // сломать отправку у всех сразу.
        QString relay = v->trimmed();
        while (relay.endsWith(QLatin1Char('/')))
            relay.chop(1);
        const QUrl url(relay, QUrl::StrictMode);
        const bool ok = url.isValid() && !url.host().isEmpty()
                        && (url.scheme() == QLatin1String("https") || url.scheme() == QLatin1String("http"))
                        && url.path().isEmpty() && !url.hasQuery() && !url.hasFragment()
                        && url.userInfo().isEmpty();
        if (relay.isEmpty() || ok)
            cfg.ferryRelay = relay;
        else
            cfg.warnings.append(QStringLiteral("ferry.relay: «%1» — не адрес релея "
                                               "(нужно https://имя[:порт]), пропущено").arg(*v));
    }

    if (const auto v = ini.take("log", "level")) {
        bool ok = false;
        const Log::Level level = Log::levelFromString(*v, &ok);
        if (ok)
            cfg.logLevel = level;
        else
            cfg.warnings.append(QStringLiteral("log.level: «%1» — не off/errors/normal, "
                                               "оставляю errors").arg(*v));
    }

    for (const QString &key : ini.leftovers())
        cfg.warnings.append(QStringLiteral("%1: ключ «%2» серверу неизвестен — опечатка?")
                                .arg(cfg.path, key));
    return cfg;
}

QString ServerConfig::buildCommit()
{
    const QString commit = QString::fromLatin1(MEETUP_COMMIT).trimmed();
    return commit.isEmpty() ? QStringLiteral("unknown") : commit;
}

bool ServerConfig::buildModified()
{
    return MEETUP_MODIFIED != 0;
}

QString ServerConfig::buildTime()
{
    return QString::fromLatin1(MEETUP_BUILD_TIME);
}

QString ServerConfig::anonymousCreateName() const
{
    switch (anonymousCreate) {
    case RoomCreate::Account: return QStringLiteral("account");
    case RoomCreate::Off:     return QStringLiteral("off");
    case RoomCreate::Open:    break;
    }
    return QStringLiteral("open");
}

int ServerConfig::chatImageMaxB64() const
{
    // КБ -> байты -> символы base64 (4 символа на 3 байта). Округляем вверх:
    // потолок должен быть не меньше обещанного человеку, а не на байт меньше.
    return int((qint64(chatImageMaxKb) * 1024 + 2) / 3 * 4);
}
