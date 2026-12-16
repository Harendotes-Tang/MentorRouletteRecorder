// ---------------------------------------------------------------------------
// 副本提醒与导随宏 fixtures.
//
// DutyCommunity against an in-memory library: a handful of local entries, some of them
// written for the duty the mock's live run enters (content 17), and a small public library
// that is listed only after the player allowed it and asked for a refresh. Nothing is sent
// anywhere: this backend has no network client. The posting app is unconfigured, and the
// maintainer review uses a synthetic workflow run that only changes the in-memory snapshot. The local actions refuse what the Collector's
// CommunityWorkspace and CommunityHandlers refuse (the field set, ids, enumerations, lengths, the
// character rule, tags and links, revisions, a reused request_id, an install before the library
// was read), and install brings an entry's linked entries along as the Collector does, so the
// dialog's refusal paths can be reached here too and a test that passes here passes there.
// ---------------------------------------------------------------------------

#include "MockBackend.h"

#include <QJsonArray>
#include <QJsonDocument>
#include <QRegularExpression>
#include <QSet>

#include <algorithm>
#include <cmath>
#include <iterator>
#include <limits>
#include <ranges>
#include <utility>

namespace mr {
namespace {

constexpr int MockDutyId = 17;
constexpr int MaxLocalEntries = 400;

/// The fields of an entry's content (CommunityContent.Fields); a published entry has more.
constexpr const char *DraftFields[] = {"schema_version", "id", "type", "content_id", "region", "language", "title",
                                       "body", "boss", "phase", "role", "tags", "game_version", "links", "source"};

/// CommunityContent.Draft: the content fields of a published entry.
QJsonObject draftOf(const QJsonObject &entry)
{
    QJsonObject draft;
    for (const char *key : DraftFields)
        draft.insert(QString::fromLatin1(key), entry.value(QString::fromLatin1(key)));
    return draft;
}

/// CommunityContent.MacroError: a chat message is one /p or /a line of at most 500 UTF-8 bytes,
/// a macro at most `maxLines` lines of 180 bytes each.
QString macroError(const QString &body, const QString &mode, qsizetype maxLines)
{
    const QStringList lines = QString(body).replace(QStringLiteral("\r\n"), QStringLiteral("\n")).split(QLatin1Char('\n'));
    if (body.contains(QChar(0)) || std::ranges::any_of(lines,
                                                       [](const QString &line) { return line.contains(QLatin1Char('\r')); }))
        return QStringLiteral("invalid_body");
    const bool chat = mode == QLatin1String("chat");
    static const QRegularExpression chatCommand(QStringLiteral("\\A/[pa][ \\t]+\\S"));
    if (chat && (lines.size() != 1 || !chatCommand.match(body).hasMatch()))
        return QStringLiteral("single_chat_required");
    if (lines.size() > maxLines)
        return QStringLiteral("macro_lines");
    const qsizetype limit = chat ? 500 : 180;
    for (const QString &line : lines) {
        if (line.toUtf8().size() > limit)
            return chat ? QStringLiteral("chat_length") : QStringLiteral("macro_length");
    }
    return {};
}

/// CommunityContent.Integer: a JSON number that is a whole `int`.
bool integerValue(const QJsonValue &value, int *out)
{
    if (!value.isDouble())
        return false;
    const double number = value.toDouble();
    if (number != std::floor(number) || number < std::numeric_limits<int>::min()
        || number > std::numeric_limits<int>::max())
        return false;
    *out = static_cast<int>(number);
    return true;
}

/// CommunityContent.IsId: a lower-case GUID in the "D" form, not the empty one.
bool isId(const QString &value)
{
    static const QRegularExpression pattern(
        QStringLiteral("\\A[0-9a-f]{8}-[0-9a-f]{4}-[0-9a-f]{4}-[0-9a-f]{4}-[0-9a-f]{12}\\z"));
    return pattern.match(value).hasMatch() && value != QLatin1String("00000000-0000-0000-0000-000000000000");
}

/// CommunityContent.ValidText: no control character (a multi-line body keeps its line feeds and
/// tabs). `strict` adds the characters refused since audit 2026-11-26 R1-4: bidi controls and the
/// line and paragraph separators everywhere, zero-width characters in a single-line field.
bool validText(const QString &text, bool multiline, bool strict)
{
    const QString normalized = multiline ? QString(text).replace(QStringLiteral("\r\n"), QStringLiteral("\n")) : text;
    return std::ranges::all_of(normalized, [multiline, strict](const QChar c) {
        const char16_t u = c.unicode();
        const bool control = u <= 0x1F || (u >= 0x7F && u <= 0x9F);
        if (control && (!multiline || (u != u'\n' && u != u'\t')))
            return false;
        if (!strict)
            return true;
        if ((u >= 0x202A && u <= 0x202E) || (u >= 0x2066 && u <= 0x2069) || u == 0x2028 || u == 0x2029)
            return false;
        if (!multiline && ((u >= 0x200B && u <= 0x200D) || u == 0x2060 || u == 0xFEFF))
            return false;
        return true;
    });
}

/// CommunityContent.ReminderTitle (DutyCommunityScope.js reminderTitle): a reminder's stored title, its
/// body's first sentence. The first line that keeps a character once each run of JavaScript white space
/// is one space and what no single-line field may hold is left out; up to its first 。！？；!?; (unless
/// the line starts with one); at most 40 code points, cut at the last ，,、 among them when that is the
/// ninth or later; spaces trimmed. Empty for a body with nothing visible.
QString reminderTitle(const QString &body)
{
    const auto scriptSpace = [](char16_t c) {
        return c == u'\t' || c == u'\n' || c == 0x0B || c == 0x0C || c == u'\r' || c == u' ' || c == 0x00A0
            || c == 0x1680 || (c >= 0x2000 && c <= 0x200A) || c == 0x2028 || c == 0x2029 || c == 0x202F
            || c == 0x205F || c == 0x3000 || c == 0xFEFF;
    };
    const auto refused = [](char16_t c) {
        return c <= 0x1F || (c >= 0x7F && c <= 0x9F) || (c >= 0x202A && c <= 0x202E) || (c >= 0x2066 && c <= 0x2069)
            || (c >= 0x200B && c <= 0x200D) || c == 0x2060;
    };
    QString line;
    const QStringList rawLines = body.split(QLatin1Char('\n'));
    for (const QString &raw : rawLines) {
        // split(/\r?\n/): a carriage return right before the line feed belongs to it.
        const QString text = raw.endsWith(QLatin1Char('\r')) ? raw.chopped(1) : raw;
        bool inSpace = false;
        for (const QChar c : text) {
            const bool space = scriptSpace(c.unicode());
            if (space && !inSpace)
                line += QLatin1Char(' ');
            inSpace = space;
            if (!space && !refused(c.unicode()))
                line += c;
        }
        line = line.trimmed();
        if (!line.isEmpty())
            break;
    }
    static const QString ends = QStringLiteral("!?;") + QChar(0x3002) + QChar(0xFF01) + QChar(0xFF1F) + QChar(0xFF1B);
    qsizetype stop = -1;
    for (qsizetype i = 0; i < line.size() && stop < 0; ++i) {
        if (ends.contains(line.at(i)))
            stop = i;
    }
    const QString sentence = stop > 0 ? line.left(stop) : line;
    // Code points, as spread counts them: a surrogate pair is one, a lone surrogate one as well.
    QStringList characters;
    for (qsizetype i = 0; i < sentence.size();) {
        const qsizetype width = sentence.at(i).isHighSurrogate() && i + 1 < sentence.size()
            && sentence.at(i + 1).isLowSurrogate() ? 2 : 1;
        characters << sentence.mid(i, width);
        i += width;
    }
    if (characters.size() > 40) {
        characters = characters.mid(0, 40);
        qsizetype comma = -1;
        for (const QChar mark : {QChar(0xFF0C), QChar(u','), QChar(0x3001)})
            comma = std::max(comma, characters.lastIndexOf(QString(mark)));
        if (comma >= 8)
            characters = characters.mid(0, comma);
    }
    QString title = characters.join(QString());
    while (title.startsWith(QLatin1Char(' ')))
        title.remove(0, 1);
    while (title.endsWith(QLatin1Char(' ')))
        title.chop(1);
    return title;
}

/// CommunityContent.String: `key` as text of at most `limit` characters that the character rule
/// accepts, or false.
bool textValue(const QJsonObject &data, const QString &key, qsizetype limit, bool multiline, bool strict, QString *out)
{
    const QJsonValue value = data.value(key);
    if (!value.isString())
        return false;
    *out = value.toString();
    return out->size() <= limit && validText(*out, multiline, strict);
}

/// CommunityContent.ValidateLocalDraft, field by field and in its order: the refusal, or "".
/// The characters refused since audit 2026-11-26 are refused only in a field whose value differs
/// from `stored`, the entry's saved content (empty for a new entry): published or older local
/// content is not judged again by the newer rule, so an older entry can still be edited (RC-1, RC-6).
/// A `published` entry (ValidateAsPublished) also keeps the rule that a reminder body leaving no
/// title is empty, which only drafts are held to.
QString draftError(const QJsonObject &item, const QJsonObject &stored, bool published = false)
{
    const auto strict = [&](const QString &key) { return stored.isEmpty() || stored.value(key) != item.value(key); };
    const auto refused = [](const QString &key) { return QStringLiteral("invalid_") + key; };
    const auto text = [&](const QString &key, qsizetype limit, QString *out) {
        return textValue(item, key, limit, key == QLatin1String("body"), strict(key), out);
    };
    QString invalid = QStringLiteral("invalid_content");
    if (item.size() != static_cast<qsizetype>(std::size(DraftFields))
        || !std::ranges::all_of(DraftFields, [&](const char *key) { return item.contains(QLatin1String(key)); }))
        return invalid;
    int number = 0;
    if (!integerValue(item.value(QStringLiteral("schema_version")), &number))
        return refused(QStringLiteral("schema_version"));
    if (number != 1)
        return invalid;
    QString id;
    if (!text(QStringLiteral("id"), 36, &id))
        return refused(QStringLiteral("id"));
    if (!isId(id))
        return invalid;
    const struct { const char *key = nullptr; qsizetype limit = 0; QStringList allowed; } enums[] = {
        {.key = "type", .limit = 8, .allowed = {QStringLiteral("reminder"), QStringLiteral("macro")}},
        {.key = "region", .limit = 6, .allowed = {QStringLiteral("ALL"), QStringLiteral("CN"), QStringLiteral("TC"), QStringLiteral("GLOBAL")}},
        {.key = "language", .limit = 7, .allowed = {QStringLiteral("zh-Hans"), QStringLiteral("zh-Hant"), QStringLiteral("en"), QStringLiteral("ja")}},
    };
    QString value;
    for (const auto &field : enums) {
        const QString key = QString::fromLatin1(field.key);
        if (!text(key, field.limit, &value))
            return refused(key);
        if (!field.allowed.contains(value))
            return invalid;
    }
    if (!integerValue(item.value(QStringLiteral("content_id")), &number))
        return refused(QStringLiteral("content_id"));
    if (number < 0 || number > 65535)
        return invalid;
    // A reminder's title is its body's first sentence and its form has no title field: a body that
    // leaves none is an empty body, not a missing title (audit 2026-12-06, R1-2).
    const QJsonValue reminderBody = item.value(QStringLiteral("body"));
    if (!published && item.value(QStringLiteral("type")).toString() == QLatin1String("reminder")
        && reminderBody.isString() && reminderTitle(reminderBody.toString()).isEmpty())
        return QStringLiteral("empty_body");
    if (!text(QStringLiteral("title"), 120, &value) || value.trimmed().isEmpty())
        return QStringLiteral("invalid_title");
    for (const char *field : {"boss", "phase", "role", "game_version"}) {
        const QString key = QString::fromLatin1(field);
        if (!text(key, 80, &value))
            return refused(key);
    }
    if (!text(QStringLiteral("source"), 240, &value))
        return refused(QStringLiteral("source"));
    // CommunityContent.Values: at most ten distinct single-line texts that `accept` takes.
    const auto list = [&](const QString &key, const auto &accept) {
        const QJsonValue node = item.value(key);
        const QJsonArray values = node.toArray();
        if (!node.isArray() || values.size() > 10)
            return false;
        QSet<QString> seen;
        for (const auto &entry : values) {
            if (!entry.isString() || !validText(entry.toString(), false, strict(key)) || !accept(entry.toString())
                || seen.contains(entry.toString()))
                return false;
            seen.insert(entry.toString());
        }
        return true;
    };
    if (!list(QStringLiteral("tags"), [](const QString &tag) { return !tag.isEmpty() && tag.size() <= 40; }))
        return refused(QStringLiteral("tags"));
    if (!list(QStringLiteral("links"), [&id](const QString &link) { return isId(link) && link != id; }))
        return refused(QStringLiteral("links"));
    QString body;
    if (!text(QStringLiteral("body"), 1600, &body))
        return QStringLiteral("invalid_body");
    if (body.trimmed().isEmpty())
        return QStringLiteral("empty_body");
    if (item.value(QStringLiteral("type")).toString() == QLatin1String("macro"))
        return macroError(body, QStringLiteral("macro"), std::numeric_limits<qsizetype>::max());
    return {};
}

QString mockId(int number)
{
    return QStringLiteral("00000000-0000-4000-8000-%1").arg(number, 12, 10, QLatin1Char('0'));
}

QJsonObject content(int number, const char *type, int contentId, const char *region, const char *title,
                    const char *body, const char *boss = "", const char *phase = "")
{
    return {{QStringLiteral("schema_version"), 1},
            {QStringLiteral("id"), mockId(number)},
            {QStringLiteral("type"), QString::fromLatin1(type)},
            {QStringLiteral("content_id"), contentId},
            {QStringLiteral("region"), QString::fromLatin1(region)},
            {QStringLiteral("language"), QStringLiteral("zh-Hans")},
            {QStringLiteral("title"), QString::fromUtf8(title)},
            {QStringLiteral("body"), QString::fromUtf8(body)},
            {QStringLiteral("boss"), QString::fromUtf8(boss)},
            {QStringLiteral("phase"), QString::fromUtf8(phase)},
            {QStringLiteral("role"), QString()},
            {QStringLiteral("tags"), QJsonArray()},
            {QStringLiteral("game_version"), QString()},
            {QStringLiteral("links"), QJsonArray()},
            {QStringLiteral("source"), QString()}};
}

QJsonObject localRow(const QJsonObject &item, int position, bool favorite)
{
    return {{QStringLiteral("content"), item},
            {QStringLiteral("revision"), 1},
            {QStringLiteral("position"), position},
            {QStringLiteral("favorite"), favorite}};
}

QJsonArray seededLocal()
{
    return {
        localRow(content(1, "macro", MockDutyId, "CN", "进本先说节奏",
                         "/p 大家好～不熟悉机制的话可以说一声 <se.1>\n/p 小怪我们一波一波拉，不赶时间。", "开场"), 0, true),
        localRow(content(2, "reminder", MockDutyId, "CN", "尾王转场记得集合",
                         "转场读条时全员靠近场地中央，等分摊结束再散开。\n治疗提前铺好群体回复。", "尾王", "转场"), 1, false),
        localRow(content(3, "macro", 0, "ALL", "打完道谢", "/p 辛苦了，谢谢大家！<se.3>"), 2, false),
        localRow(content(4, "reminder", 0, "ALL", "中途加入先问进度",
                         "先问现在打到哪里、有没有需要说明的机制，再开怪。"), 3, false),
        localRow(content(5, "macro", 4, "CN", "等动画", "/p 等大家看完动画再开，先准备一下。", "BOSS 1"), 4, false),
    };
}

QJsonArray seededPublic()
{
    const QJsonObject author{{QStringLiteral("login"), QStringLiteral("aurora-mentor")}, {QStringLiteral("id"), 1001}};
    QJsonArray entries;
    const QJsonObject drafts[] = {
        content(101, "macro", MockDutyId, "CN", "开场拉怪说明", "/p 第一波拉到墙边，坦克开减伤。<se.1>", "开场"),
        content(102, "reminder", MockDutyId, "CN", "BOSS 2 点名分散",
                "被点名的人去场边，其余人留在中间。", "BOSS 2"),
        content(103, "macro", 0, "ALL", "新人说明", "/p 第一次来的话跟着我走就行，不用紧张。"),
        content(104, "macro", 0, "ALL", "中途加入询问", "/p 我是中途加入的，现在进度到哪里？"),
        content(105, "reminder", 4, "CN", "尾王击退", "击退前站到 BOSS 脚下，防击退技能留给第二次。", "尾王"),
        // Reads like 103: the public list folds it under 「另有 1 条相似」.
        content(106, "macro", 0, "ALL", "新人说明（感叹号版）", "/p 第一次来的话跟着我走就行，不用紧张！"),
    };
    int issue = 128;
    for (QJsonObject entry : drafts) {
        // The reminder links a macro, so installing it brings the macro along.
        if (entry.value(QStringLiteral("id")).toString() == mockId(105))
            entry.insert(QStringLiteral("links"), QJsonArray{mockId(104)});
        // Published before the zero-width characters were refused in a title (an emoji joined by
        // U+200D): the library still offers it and its copy can be edited (audit 2026-11-26 RC-1).
        if (entry.value(QStringLiteral("id")).toString() == mockId(106))
            entry.insert(QStringLiteral("title"), entry.value(QStringLiteral("title")).toString()
                                                      + QStringLiteral("\U0001F469\u200D\U0001F373"));
        entry.insert(QStringLiteral("author"), author);
        entry.insert(QStringLiteral("license"), QStringLiteral("CC-BY-4.0"));
        entry.insert(QStringLiteral("status"), issue == 128 ? QStringLiteral("verified") : QStringLiteral("community"));
        entry.insert(QStringLiteral("revision"), 1);
        entry.insert(QStringLiteral("issue"), issue++);
        entry.insert(QStringLiteral("updated_at"), QStringLiteral("2026-11-12"));
        entries.append(entry);
    }
    return entries;
}

/// CommunityLibrary.LikesOf: the 👍 counts of the seeded entries. 104 has no like comment yet (it
/// was published after the workflow's last run); the comment IDs pass 2^31, as GitHub's do.
QJsonObject seededLikes()
{
    const std::pair<int, int> counts[] = {{101, 12}, {102, 3}, {103, 0}, {105, 27}, {106, 1}};
    QJsonObject likes;
    for (const auto &[seed, count] : counts) {
        likes.insert(mockId(seed), QJsonObject{{QStringLiteral("count"), count},
                                               {QStringLiteral("issue"), 128 + seed - 101},
                                               {QStringLiteral("comment"), 2400000000.0 + seed}});
    }
    return likes;
}

QJsonObject status(const QString &value)
{
    return {{QStringLiteral("status"), value}, {QStringLiteral("app_configured"), false}};
}

QJsonObject status(const char *value)
{
    return status(QString::fromLatin1(value));
}

int rowIndex(const QJsonArray &rows, const QString &id)
{
    for (int index = 0; index < rows.size(); ++index) {
        if (rows.at(index).toObject().value(QStringLiteral("content")).toObject().value(QStringLiteral("id")).toString() == id)
            return index;
    }
    return -1;
}

QJsonObject contentAt(const QJsonArray &rows, int index)
{
    return rows.at(index).toObject().value(QStringLiteral("content")).toObject();
}

int publishedIndex(const QJsonArray &entries, const QString &id)
{
    for (int index = 0; index < entries.size(); ++index) {
        if (entries.at(index).toObject().value(QStringLiteral("id")).toString() == id)
            return index;
    }
    return -1;
}

/// The published entry, or an empty object.
QJsonObject publishedEntry(const QJsonArray &entries, const QString &id)
{
    const int index = publishedIndex(entries, id);
    return index >= 0 ? entries.at(index).toObject() : QJsonObject();
}

bool withdrawn(const QJsonObject &entry)
{
    return entry.value(QStringLiteral("status")).toString() == QLatin1String("withdrawn");
}

/// CommunityWorkspace.GetRemoteSet: the entry, then the entries it links to directly that are
/// still offered; nothing while the library was never read or the entry is not offered.
QList<QJsonObject> remoteSet(const QJsonArray &entries, const QString &id, bool fetched)
{
    const QJsonObject entry = fetched ? publishedEntry(entries, id) : QJsonObject();
    if (entry.isEmpty() || withdrawn(entry))
        return {};
    QList<QJsonObject> items{entry};
    const QJsonArray links = entry.value(QStringLiteral("links")).toArray();
    for (const auto &link : links) {
        const QJsonObject target = publishedEntry(entries, link.toString());
        if (!target.isEmpty() && !withdrawn(target))
            items.append(target);
    }
    return items;
}

QJsonValue authorId(const QJsonObject &entry)
{
    return entry.value(QStringLiteral("author")).toObject().value(QStringLiteral("id"));
}

/// The source links available locally or being installed in this transaction, judged against
/// `published`, the library the change reads (CommunityWorkspace.InstalledLinks).
QJsonArray installedLinks(const QJsonArray &local, const QJsonObject &draft, const QSet<QString> &installing,
                          const QJsonArray &published)
{
    QJsonArray kept;
    const QJsonArray links = draft.value(QStringLiteral("links")).toArray();
    for (const auto &link : links) {
        const auto target = publishedEntry(published, link.toString());
        if (!target.isEmpty() && !withdrawn(target)
            && (installing.contains(link.toString()) || rowIndex(local, link.toString()) >= 0))
            kept.append(link);
    }
    return kept;
}

/// CommunityWorkspace.MergeLinks, the links of a "keep" update: a link the player removed stays
/// removed, one they added stays, one new in the source is added, and one the source dropped that
/// the player never touched is dropped. Without a personal edit it is the source's list.
QStringList mergeLinks(const QStringList &adopted, const QStringList &local, const QStringList &offered)
{
    if (local == adopted)
        return offered;
    QStringList merged;
    for (const QString &link : local) {
        if (offered.contains(link) || !adopted.contains(link))
            merged << link;
    }
    for (const QString &link : offered) {
        if (!adopted.contains(link) && !merged.contains(link))
            merged << link;
    }
    return merged;
}

/// CommunityWorkspace.AddMissing: the entries not here yet, unless an entry that is here was not
/// taken from the same author's public entry.
QJsonObject addMissing(QJsonArray &local, const QList<QJsonObject> &items, const QJsonArray &published)
{
    QList<QJsonObject> missing;
    for (const QJsonObject &item : items) {
        if (rowIndex(local, item.value(QStringLiteral("id")).toString()) < 0)
            missing.append(item);
    }
    if (local.size() + missing.size() > MaxLocalEntries)
        return status("local_limit");
    QSet<QString> installing;
    for (const QJsonObject &item : items) {
        const QString itemId = item.value(QStringLiteral("id")).toString();
        installing.insert(itemId);
        const int index = rowIndex(local, itemId);
        if (index < 0)
            continue;
        const QJsonObject existing = local.at(index).toObject();
        const QJsonValue upstream = existing.value(QStringLiteral("upstream"));
        const bool compatible = upstream.isObject() ? authorId(upstream.toObject()) == authorId(item)
            : existing.value(QStringLiteral("content")).toObject() == draftOf(item);
        if (!compatible)
            return status("local_conflict");
    }
    // Saved in reverse so the selected entry appears above its newly installed links; the local
    // copy holds the content alone and the published fields stay with `upstream`.
    for (const QJsonObject &item : std::views::reverse(std::as_const(missing))) {
        QJsonObject draft = draftOf(item);
        const auto links = installedLinks(local, draft, installing, published);
        draft.insert(QStringLiteral("links"), links);
        QJsonObject row = localRow(draft, 0, false);
        row.insert(QStringLiteral("source_links"), links);
        row.insert(QStringLiteral("upstream"), item);
        local.prepend(row);
    }
    return status("installed");
}

/// CommunityWorkspace.ImportFile: a file 导出 wrote ({ schema_version: 1, items: [1 to 20 rows of
/// content, position, favorite, upstream] }) adds its rows, all or none. A malformed file or row
/// sets `thrown` (the Collector's FormatException: no receipt). Close to the Collector, not equal:
/// duplicate JSON keys are not detected, and a published `upstream` is checked by its content and
/// the presence of its author.
QJsonObject importFile(QJsonArray &local, const QJsonObject &payload, bool *thrown)
{
    const auto refuse = [thrown](const QString &value) {
        *thrown = true;
        return status(value);
    };
    QString text;
    if (!textValue(payload, QStringLiteral("file"), 700'000, true, false, &text))
        return refuse(QStringLiteral("invalid_file"));
    const QByteArray bytes = text.toUtf8();
    if (bytes.size() > 700'000)
        return refuse(QStringLiteral("invalid_file"));
    QJsonParseError error{};
    const QJsonDocument document = QJsonDocument::fromJson(bytes, &error);
    if (error.error != QJsonParseError::NoError || !document.isObject())
        return refuse(QStringLiteral("invalid_json"));
    const QJsonObject file = document.object();
    int number = 0;
    const QJsonArray rows = file.value(QStringLiteral("items")).toArray();
    if (file.size() != 2 || !integerValue(file.value(QStringLiteral("schema_version")), &number) || number != 1
        || !file.value(QStringLiteral("items")).isArray() || rows.isEmpty() || rows.size() > 20)
        return refuse(QStringLiteral("invalid_file"));
    QList<QJsonObject> imported;
    QSet<QString> ids;
    for (const auto &value : rows) {
        const QJsonObject row = value.toObject();
        if (!value.isObject() || row.size() != 4)
            return refuse(QStringLiteral("invalid_file"));
        if (!row.value(QStringLiteral("content")).isObject())
            return refuse(QStringLiteral("invalid_content"));
        const QJsonObject draft = row.value(QStringLiteral("content")).toObject();
        if (const QString problem = draftError(draft, {}); !problem.isEmpty())
            return refuse(problem);
        const QJsonValue upstream = row.value(QStringLiteral("upstream"));
        if (upstream.isObject()) {
            const QJsonObject source = upstream.toObject();
            const QJsonObject sourceDraft = draftOf(source);
            if (!draftError(sourceDraft, sourceDraft, true).isEmpty()
                || (sourceDraft.value(QStringLiteral("type")) == QLatin1String("macro")
                    && !macroError(sourceDraft.value(QStringLiteral("body")).toString(), QStringLiteral("macro"), 15).isEmpty())
                || !source.value(QStringLiteral("author")).isObject())
                return refuse(QStringLiteral("invalid_upstream"));
            if (source.value(QStringLiteral("type")) != draft.value(QStringLiteral("type")))
                return refuse(QStringLiteral("invalid_type"));
        } else if (!row.contains(QStringLiteral("upstream")) || !upstream.isNull()) {
            return refuse(QStringLiteral("invalid_file"));
        }
        int position = 0;
        if (!integerValue(row.value(QStringLiteral("position")), &position) || position < -9999 || position > 9999)
            return refuse(QStringLiteral("invalid_position"));
        if (!row.value(QStringLiteral("favorite")).isBool())
            return refuse(QStringLiteral("invalid_favorite"));
        const QString id = draft.value(QStringLiteral("id")).toString();
        if (ids.contains(id))
            return refuse(QStringLiteral("duplicate_id"));
        ids.insert(id);
        QJsonObject stored = localRow(draft, position, row.value(QStringLiteral("favorite")).toBool());
        if (upstream.isObject())
            stored.insert(QStringLiteral("upstream"), upstream);
        imported.append(stored);
    }
    const auto typeOf = [&](const QString &id) -> QJsonValue {
        for (const QJsonObject &row : imported) {
            if (row.value(QStringLiteral("content")).toObject().value(QStringLiteral("id")).toString() == id)
                return row.value(QStringLiteral("content")).toObject().value(QStringLiteral("type"));
        }
        const int index = rowIndex(local, id);
        // A default QJsonValue is Null, not Undefined: name the missing target explicitly.
        return index >= 0 ? contentAt(local, index).value(QStringLiteral("type")) : QJsonValue(QJsonValue::Undefined);
    };
    for (const QJsonObject &row : imported) {
        const QJsonObject item = row.value(QStringLiteral("content")).toObject();
        const QJsonArray links = item.value(QStringLiteral("links")).toArray();
        for (const auto &link : links) {
            const QJsonValue type = typeOf(link.toString());
            if (type.isUndefined() || type == item.value(QStringLiteral("type")))
                return status("invalid_links");
        }
    }
    for (const QString &id : ids) {
        if (rowIndex(local, id) >= 0)
            return status("local_conflict");
    }
    if (local.size() + imported.size() > MaxLocalEntries)
        return status("local_limit");
    for (const QJsonObject &row : std::views::reverse(std::as_const(imported)))
        local.prepend(row);
    return status("installed");
}

/// The local actions of CommunityWorkspace.Change against `local`, the mock's local rows. A
/// refusal the Collector throws as a FormatException (a malformed or missing field) sets `thrown`:
/// it rolls the change back and leaves no receipt.
QJsonObject communityChange(QJsonArray &local, const QJsonArray &published, bool fetched,
                            const QString &action, const QString &id,
                            const QJsonObject &payload, bool *thrown)
{
    const auto refuse = [thrown](const QString &value) {
        *thrown = true;
        return status(value);
    };
    const auto revisionOf = [&](int index) { return local.at(index).toObject().value(QStringLiteral("revision")).toInt(); };
    int revision = 0;
    const auto readInteger = [&](const char *key, int *out) {
        return integerValue(payload.value(QString::fromLatin1(key)), out);
    };
    // CommunityWorkspace.Id for `local_id`: text first, then the id form.
    const auto readLocalId = [&](QString *out) -> QString {
        if (!textValue(payload, QStringLiteral("local_id"), 36, false, true, out))
            return QStringLiteral("invalid_local_id");
        return isId(*out) ? QString() : QStringLiteral("invalid_id");
    };

    if (action == QLatin1String("import_file"))
        return importFile(local, payload, thrown);
    if (action == QLatin1String("save")) {
        const QJsonValue contentValue = payload.value(QStringLiteral("content"));
        if (!contentValue.isObject())
            return refuse(QStringLiteral("invalid_content"));
        const QJsonObject item = contentValue.toObject();
        const int index = rowIndex(local, item.value(QStringLiteral("id")).toString());
        const QJsonObject existing = index >= 0 ? local.at(index).toObject() : QJsonObject();
        if (const QString error = draftError(item, existing.value(QStringLiteral("content")).toObject()); !error.isEmpty())
            return refuse(error);
        if (!readInteger("revision", &revision))
            return refuse(QStringLiteral("invalid_revision"));
        // A new entry is saved at revision 0; an existing one at the revision it was read at.
        if ((index >= 0 ? revisionOf(index) : 0) != revision)
            return status("local_conflict");
        if (index < 0 && local.size() >= MaxLocalEntries)
            return status("local_limit");
        if (index >= 0 && contentAt(local, index).value(QStringLiteral("type")) != item.value(QStringLiteral("type")))
            return status("invalid_type");
        const QJsonArray links = item.value(QStringLiteral("links")).toArray();
        for (const auto &link : links) {
            const int target = rowIndex(local, link.toString());
            if (target < 0 || contentAt(local, target).value(QStringLiteral("type")) == item.value(QStringLiteral("type")))
                return status("invalid_links");
        }
        int position = 0;
        if (!readInteger("position", &position))
            return refuse(QStringLiteral("invalid_position"));
        if (position < -9999 || position > 9999)
            return status("invalid_position");
        const QJsonValue favorite = payload.value(QStringLiteral("favorite"));
        if (!favorite.isBool())
            return refuse(QStringLiteral("invalid_favorite"));
        QJsonObject row{{QStringLiteral("content"), item}, {QStringLiteral("revision"), revision + 1},
                        {QStringLiteral("position"), position}, {QStringLiteral("favorite"), favorite}};
        if (index >= 0) {
            row.insert(QStringLiteral("source_links"), existing.value(QStringLiteral("source_links")));
            const QJsonValue upstream = existing.value(QStringLiteral("upstream"));
            if (!upstream.isUndefined())
                row.insert(QStringLiteral("upstream"), upstream);
            if (existing.value(QStringLiteral("content")).toObject() == item) {
                local.replace(index, row);
                return status("saved");
            }
            local.removeAt(index);
        }
        local.prepend(row);
        return status("saved");
    }
    if (action == QLatin1String("delete")) {
        if (!isId(id))
            return refuse(QStringLiteral("invalid_id"));
        const int index = rowIndex(local, id);
        if (index < 0)
            return status("local_conflict");
        if (!readInteger("revision", &revision))
            return refuse(QStringLiteral("invalid_revision"));
        if (revisionOf(index) != revision)
            return status("local_conflict");
        local.removeAt(index);
        // Entries that linked to it lose the link, and that is a change of theirs.
        for (int other = 0; other < local.size(); ++other) {
            QJsonObject row = local.at(other).toObject();
            QJsonObject item = row.value(QStringLiteral("content")).toObject();
            QJsonArray links = item.value(QStringLiteral("links")).toArray();
            int link = 0;
            while (link < links.size() && links.at(link).toString() != id)
                ++link;
            if (link >= links.size())
                continue;
            links.removeAt(link);
            item.insert(QStringLiteral("links"), links);
            row.insert(QStringLiteral("content"), item);
            row.insert(QStringLiteral("revision"), row.value(QStringLiteral("revision")).toInt() + 1);
            local.replace(other, row);
        }
        return status("deleted");
    }
    if (action == QLatin1String("fork")) {
        if (!isId(id))
            return refuse(QStringLiteral("invalid_id"));
        QString newId;
        if (const QString error = readLocalId(&newId); !error.isEmpty())
            return refuse(error);
        const int index = rowIndex(local, id);
        // Only an entry taken from the public library has a personal version.
        if (index < 0 || !local.at(index).toObject().value(QStringLiteral("upstream")).isObject())
            return status("local_conflict");
        if (!readInteger("revision", &revision))
            return refuse(QStringLiteral("invalid_revision"));
        if (revisionOf(index) != revision || rowIndex(local, newId) >= 0)
            return status("local_conflict");
        if (local.size() >= MaxLocalEntries)
            return status("local_limit");
        QJsonObject row = local.at(index).toObject();
        QJsonObject item = row.value(QStringLiteral("content")).toObject();
        item.insert(QStringLiteral("id"), newId);
        row.insert(QStringLiteral("content"), item);
        row.insert(QStringLiteral("revision"), 1);
        local.prepend(row);
        return status("saved");
    }

    // install and apply take the entry and its linked entries from the library the Collector
    // last read; before any read there is nothing to take.
    const QList<QJsonObject> items = remoteSet(published, id, fetched);
    if (items.isEmpty())
        return status("source_unavailable");
    if (action == QLatin1String("install")) {
        if (rowIndex(local, id) >= 0)
            return status("already_installed");
        return addMissing(local, items, published);
    }
    const QJsonObject &remote = items.constFirst();
    QString localId = id;
    const QJsonValue localValue = payload.value(QStringLiteral("local_id"));
    if (!localValue.isUndefined() && !localValue.isNull()) {
        if (const QString error = readLocalId(&localId); !error.isEmpty())
            return refuse(error);
    }
    const int index = rowIndex(local, localId);
    const QJsonObject old = index >= 0 ? local.at(index).toObject() : QJsonObject();
    const QJsonObject basis = old.value(QStringLiteral("upstream")).toObject();
    if (index < 0 || !old.value(QStringLiteral("upstream")).isObject()
        || basis.value(QStringLiteral("id")).toString() != id)
        return status("local_conflict");
    if (!readInteger("revision", &revision))
        return refuse(QStringLiteral("invalid_revision"));
    if (revisionOf(index) != revision || authorId(basis) != authorId(remote))
        return status("local_conflict");
    const int remoteRevision = remote.value(QStringLiteral("revision")).toInt();
    int sourceRevision = 0;
    if (!readInteger("source_revision", &sourceRevision))
        return refuse(QStringLiteral("invalid_source_revision"));
    if (remoteRevision != sourceRevision || remoteRevision <= basis.value(QStringLiteral("revision")).toInt())
        return status("source_changed");
    QString mode;
    if (!textValue(payload, QStringLiteral("mode"), 8, false, true, &mode)
        || (mode != QLatin1String("keep") && mode != QLatin1String("replace")))
        return refuse(QStringLiteral("invalid_mode"));
    QJsonObject draft = draftOf(remote);
    draft.insert(QStringLiteral("id"), localId);
    // The links the source now offers (withdrawn targets left out), in its order; remembered as
    // adopted even when the player's own links leave some out (CommunityWorkspace.Apply).
    QStringList offered;
    const QList<QJsonObject> linkedItems = items.mid(1);
    for (const QJsonObject &item : linkedItems)
        offered << item.value(QStringLiteral("id")).toString();
    QStringList links = offered;
    if (mode == QLatin1String("keep")) {
        // What the player changed since adopting the source stays theirs.
        const QJsonObject content = old.value(QStringLiteral("content")).toObject();
        for (const char *field : DraftFields) {
            const QString key = QString::fromLatin1(field);
            if (key != QLatin1String("links") && basis.value(key) != content.value(key))
                draft.insert(key, content.value(key));
        }
        // A reminder's title is its body's first sentence: once the player changed the body or the
        // title, it follows the merged body; a copy left alone keeps the source's, a macro its typed
        // one (CommunityWorkspace.Apply, audit 2026-12-06, R1-1).
        const bool untouched = basis.value(QStringLiteral("body")) == content.value(QStringLiteral("body"))
            && basis.value(QStringLiteral("title")) == content.value(QStringLiteral("title"));
        if (!untouched && draft.value(QStringLiteral("type")).toString() == QLatin1String("reminder")) {
            if (const QString title = reminderTitle(draft.value(QStringLiteral("body")).toString()); !title.isEmpty())
                draft.insert(QStringLiteral("title"), title);
        }
        const QJsonValue adoptedValue = old.contains(QStringLiteral("source_links")) && !old.value(QStringLiteral("source_links")).isNull()
            ? old.value(QStringLiteral("source_links")) : basis.value(QStringLiteral("links"));
        const auto strings = [](const QJsonValue &value) {
            QStringList out;
            const QJsonArray entries = value.toArray();
            for (const auto &entry : entries)
                out << entry.toString();
            return out;
        };
        links = mergeLinks(strings(adoptedValue), strings(content.value(QStringLiteral("links"))), offered);
        if (links.size() > 10)
            return status("merge_link_limit");
    }
    // Only the entries the updated draft links to are installed: a linked entry the player deleted
    // or unlinked is not brought back (audit 2026-12-02, R1-1).
    QList<QJsonObject> wanted;
    for (const QJsonObject &item : linkedItems) {
        if (links.contains(item.value(QStringLiteral("id")).toString()))
            wanted.append(item);
    }
    if (const QJsonObject installed = addMissing(local, wanted, published);
        installed.value(QStringLiteral("status")).toString() != QLatin1String("installed"))
        return installed;
    draft.insert(QStringLiteral("links"), QJsonArray::fromStringList(links));
    QJsonObject row = old;
    row.insert(QStringLiteral("source_links"), QJsonArray::fromStringList(offered));
    row.insert(QStringLiteral("content"), draft);
    row.insert(QStringLiteral("revision"), revision + 1);
    row.insert(QStringLiteral("upstream"), remote);
    local.removeAt(rowIndex(local, localId));
    local.prepend(row);
    return status("updated");
}

/// The account the mock signs in as.
QJsonObject mockGithubAccount()
{
    return {{QStringLiteral("login"), QStringLiteral("fixture")}, {QStringLiteral("id"), 123}};
}

} // namespace

QJsonObject MockBackend::communitySubmissionProblems(const QJsonObject &payload) const
{
    const QJsonArray items = payload.value(QStringLiteral("items")).toArray();
    if (items.isEmpty() || items.size() > 20)
        return {};
    const QJsonValue authorValue = payload.value(QStringLiteral("author_id"));
    const bool knownAccount = authorValue.isDouble();
    QJsonArray refused;
    for (const auto &node : items) {
        const QJsonObject draft = node.toObject();
        if (!draft.value(QStringLiteral("id")).isString())
            continue;
        const QString id = draft.value(QStringLiteral("id")).toString();
        const QString title = draft.value(QStringLiteral("title")).toString().left(120);
        const QVariantMap titleArgs{{QStringLiteral("title"), title}};
        QString problem;
        CollectorSentence reason;
        // CommunityContent.Validate as the Issue block applies it: every field held to the newer
        // character rule, and a macro to 15 lines.
        QString error = draftError(draft, {});
        if (error.isEmpty() && draft.value(QStringLiteral("type")).toString() == QLatin1String("macro"))
            error = macroError(draft.value(QStringLiteral("body")).toString(), QStringLiteral("macro"), 15);
        if (error == QLatin1String("macro_lines")) {
            problem = error;
            reason = collectorSentence("community.submission.macro_too_long", titleArgs);
        } else if (!error.isEmpty() && draftError(draft, draft).isEmpty()) {
            // Only the newer character rule refuses it (CommunityContent.NewlyRefused).
            problem = QStringLiteral("invalid_characters");
            reason = collectorSentence("community.submission.invalid_characters", titleArgs);
        } else if (!error.isEmpty()) {
            problem = error;
            reason = collectorSentence("community.submission.entry_invalid", titleArgs);
        }
        // An edited copy of an entry another account published keeps that entry's ID; only that
        // account may revise it. As in CommunityWorkspace.SubmissionProblems, the copy is held back
        // only when its source names a publisher and a different account is signed in; without a
        // known account it goes to the publisher, which refuses that entry alone.
        const int index = rowIndex(m_communityLocal, id);
        const QJsonObject upstream = index >= 0
            ? m_communityLocal.at(index).toObject().value(QStringLiteral("upstream")).toObject() : QJsonObject();
        if (problem.isEmpty() && upstream.value(QStringLiteral("id")).toString() == id && draftOf(upstream) != draft
            && upstream.value(QStringLiteral("author")).isObject() && knownAccount
            && authorId(upstream).toInteger() != authorValue.toInteger()) {
            problem = QStringLiteral("not_original_author");
            reason = collectorSentence("community.submission.not_original_author",
                {{QStringLiteral("title"), title},
                 {QStringLiteral("author"), upstream.value(QStringLiteral("author")).toObject()
                                                .value(QStringLiteral("login")).toString().left(39)}});
        }
        if (problem.isEmpty())
            continue;
        refused.append(QJsonObject{{QStringLiteral("id"), id}, {QStringLiteral("title"), title},
                                   {QStringLiteral("problem"), problem}, {QStringLiteral("message"), reason.chinese},
                                   {QStringLiteral("message_ref"), reason.ref}});
    }
    if (refused.isEmpty())
        return {};
    QJsonObject result = status("items_refused");
    result.insert(QStringLiteral("items"), refused);
    return result;
}

QJsonObject MockBackend::dutyCommunityResult(const QJsonObject &payload)
{
    if (!m_communitySeeded) {
        m_communitySeeded = true;
        m_communityLocal = seededLocal();
        m_communityPublic = seededPublic();
    }
    const QString action = payload.value(QStringLiteral("action")).toString();
    const QString id = payload.value(QStringLiteral("id")).toString();
    // CommunityLibrary.Response: one page of the snapshot from offset; the counts of the whole
    // library ride on the first page only.
    constexpr int pageSize = 40;
    const auto library = [this](int offset = 0) {
        const char *state = "not_refreshed";
        if (!m_communityOnline)
            state = "offline";
        else if (m_communityFetched)
            state = "ready";
        QJsonObject result = status(state);
        result.insert(QStringLiteral("online"), m_communityOnline);
        result.insert(QStringLiteral("cached"), m_communityFetched);
        QJsonArray entries;
        for (qsizetype i = offset; m_communityFetched && i < m_communityPublic.size() && entries.size() < pageSize; ++i)
            entries.append(m_communityPublic.at(i));
        result.insert(QStringLiteral("entries"), entries);
        result.insert(QStringLiteral("next"), entries.size() == pageSize ? QJsonValue(offset + pageSize) : QJsonValue::Null);
        result.insert(QStringLiteral("generation"), m_communityPublicGeneration);
        if (offset == 0)
            result.insert(QStringLiteral("likes"), m_communityFetched ? seededLikes() : QJsonObject());
        return result;
    };
    // CommunityHandlers.Offset.
    const auto requestedOffset = payload.value(QStringLiteral("offset"));
    int offset = 0;
    const bool offsetInvalid = !requestedOffset.isUndefined() && !requestedOffset.isNull()
        && (!integerValue(requestedOffset, &offset) || offset < 0 || offset > MaxLocalEntries);

    if (action == QLatin1String("list")) {
        QJsonObject result = status("ready");
        if (offsetInvalid)
            return status("invalid_offset");
        QJsonArray items;
        for (int i = offset; i < m_communityLocal.size() && items.size() < pageSize; ++i) {
            auto row = m_communityLocal.at(i).toObject();
            row.remove(QStringLiteral("source_links"));
            items.append(row);
        }
        result.insert(QStringLiteral("items"), items);
        result.insert(QStringLiteral("next"), items.size() == pageSize ? QJsonValue(offset + pageSize) : QJsonValue::Null);
        result.insert(QStringLiteral("generation"), m_communityGeneration);
        return result;
    }
    if (action == QLatin1String("browse"))
        return offsetInvalid ? status("invalid_offset") : library(offset);
    if (action == QLatin1String("online")) {
        m_communityOnline = payload.value(QStringLiteral("enabled")).toBool();
        return library();
    }
    if (action == QLatin1String("refresh") || action == QLatin1String("review_refresh")) {
        m_communityFetched = m_communityFetched || m_communityOnline;
        // A finished review reaches the snapshot once the stale copies have run out.
        if (!m_unservedCommunityReview.isEmpty() && m_staleRefreshesLeft-- <= 0) {
            const int position = publishedIndex(m_communityPublic,
                                                m_unservedCommunityReview.value(QStringLiteral("id")).toString());
            if (position >= 0) {
                m_communityPublic[position] = m_unservedCommunityReview;
                ++m_communityPublicGeneration;
            }
            m_unservedCommunityReview = {};
        }
        return library();
    }
    if (action == QLatin1String("review_info"))
        return status("review_ready");
    constexpr qint64 mockReviewRun = 5'000'000'012;
    if (action == QLatin1String("review_dispatch")) {
        if (!m_communityOnline)
            return status("offline");
        const int position = publishedIndex(m_communityPublic, id);
        if (position < 0)
            return status("review_stale");
        auto entry = m_communityPublic.at(position).toObject();
        const auto revision = entry.value(QStringLiteral("revision")).toInt();
        if (revision != payload.value(QStringLiteral("revision")).toInt())
            return status("review_stale");
        const auto target = payload.value(QStringLiteral("target_status")).toString();
        if ((target != QLatin1String("verified") && target != QLatin1String("community"))
            || target == entry.value(QStringLiteral("status")).toString())
            return status("review_invalid");
        entry.insert(QStringLiteral("status"), target);
        entry.insert(QStringLiteral("revision"), revision + 1);
        m_pendingCommunityReview = std::move(entry);
        auto result = status("review_queued");
        result.insert(QStringLiteral("workflow_run_id"), mockReviewRun);
        return result;
    }
    if (action == QLatin1String("review_run")) {
        if (payload.value(QStringLiteral("workflow_run_id")).toInteger() != mockReviewRun)
            return status("review_unavailable");
        if (!m_pendingCommunityReview.isEmpty() && m_communityStaleRefreshes > 0) {
            m_unservedCommunityReview = m_pendingCommunityReview;
            m_staleRefreshesLeft = m_communityStaleRefreshes;
            m_pendingCommunityReview = {};
        }
        if (!m_pendingCommunityReview.isEmpty()) {
            const auto pendingId = m_pendingCommunityReview.value(QStringLiteral("id"));
            const int position = publishedIndex(m_communityPublic, pendingId.toString());
            if (position >= 0) {
                m_communityPublic[position] = m_pendingCommunityReview;
                ++m_communityPublicGeneration;
            }
            m_pendingCommunityReview = {};
        }
        return status("review_succeeded");
    }
    const bool install = action == QLatin1String("install") || action == QLatin1String("apply");
    if (install || action == QLatin1String("save") || action == QLatin1String("delete")
        || action == QLatin1String("fork") || action == QLatin1String("import_file")) {
        // CommunityWorkspace.Change reads the entry id of install and apply before anything else.
        if (install && !isId(id))
            return status("invalid_id");
        // CommunityRepository.Change: a request_id already answered replays that answer, and is
        // refused when it now names another request. A refusal the Collector throws (a malformed
        // field) leaves no receipt.
        const QString requestId = m_requestId;
        if (!requestId.isEmpty()) {
            const auto receipt = m_appliedRequests.constFind(requestId);
            if (receipt != m_appliedRequests.constEnd())
                return receipt->fingerprint == m_requestFingerprint ? receipt->result : status("request_conflict");
        }
        bool thrown = false;
        const QJsonObject result = communityChange(m_communityLocal, m_communityPublic, m_communityFetched, action, id, payload, &thrown);
        if (!thrown)
            ++m_communityGeneration;
        if (!requestId.isEmpty() && !thrown) {
            m_appliedRequests.insert(requestId, AppliedRequest{.messageType = QStringLiteral("DutyCommunity"),
                                                               .fingerprint = m_requestFingerprint,
                                                               .result = result});
        }
        return result;
    }
    if (action == QLatin1String("copy")) {
        // CommunityHandlers.Copy: a chat message and a macro are held to their limits, and the
        // body to the character rule of a multi-line field.
        QString body;
        QString mode;
        if (!textValue(payload, QStringLiteral("body"), 1600, true, true, &body))
            return status("invalid_body");
        if (!textValue(payload, QStringLiteral("mode"), 8, false, true, &mode))
            return status("invalid_mode");
        if (body.trimmed().isEmpty())
            return status("empty_body");
        if (mode != QLatin1String("reminder") && mode != QLatin1String("chat") && mode != QLatin1String("macro"))
            return status("invalid_mode");
        if (mode != QLatin1String("reminder")) {
            if (const QString error = macroError(body, mode, 15); !error.isEmpty())
                return status(error);
        }
        QJsonObject result = status("copy_ready");
        result.insert(QStringLiteral("body"), body);
        return result;
    }
    if (action == QLatin1String("issue_status"))
        return status(payload.value(QStringLiteral("issue")).toInt() == 128 ? "published" : "processing");
    // CommunityWorkspace.SubmissionProblems, before the Issue block is built or GitHub reached:
    // each entry the library would refuse is named with its reason, and nothing is sent.
    if (action == QLatin1String("prepare_issue") || action == QLatin1String("submit")) {
        if (const QJsonObject refused = communitySubmissionProblems(payload); !refused.isEmpty())
            return refused;
    }
    if (action == QLatin1String("prepare_issue")) {
        QJsonObject result = status("prepared");
        result.insert(QStringLiteral("body"), QStringLiteral("mock submission"));
        return result;
    }
    if (action == QLatin1String("prepare_withdrawal")) {
        // CommunityGithub.BuildWithdrawalBody: 1 to 20 stable IDs, each once.
        const QJsonArray ids = payload.value(QStringLiteral("withdraw")).toArray();
        QStringList named;
        for (const auto &withdrawnId : ids) {
            if (!isId(withdrawnId.toString()) || named.contains(withdrawnId.toString()))
                return status("invalid_withdrawal");
            named << withdrawnId.toString();
        }
        if (named.isEmpty() || named.size() > 20)
            return status("invalid_withdrawal");
        QJsonObject result = status("prepared");
        result.insert(QStringLiteral("body"), QStringLiteral("mock withdrawal ") + named.join(QLatin1Char(',')));
        return result;
    }
    // CommunityGithub ends an authorization or the account before it asks whether an App is
    // configured, so these two are answered in every build.
    if (action == QLatin1String("sign_out")) {
        m_communitySignedIn = false;
        m_communityLiked.clear();
        return status("signed_out");
    }
    if (action == QLatin1String("cancel"))
        return status("cancelled");
    if (m_communityGithubConfigured) {
        if (action == QLatin1String("account")) {
            if (!m_communitySignedIn)
                return status("signed_out");
            auto result = status("signed_in");
            result.insert(QStringLiteral("account"), mockGithubAccount());
            return result;
        }
        if (action == QLatin1String("submit")) {
            // CommunityGithub.SubmitAsync: the signed-in account, and the one the preview named.
            if (!m_communitySignedIn)
                return status("signed_out");
            if (payload.value(QStringLiteral("author_id")).toInteger(-1)
                != mockGithubAccount().value(QStringLiteral("id")).toInteger())
                return status("account_changed");
            QJsonObject result = status("submitted");
            result.insert(QStringLiteral("issue"), 129);
            return result;
        }
        if (action == QLatin1String("sign_in")) {
            auto result = status("authorizing");
            result.insert(QStringLiteral("user_code"), QStringLiteral("ABCD-1234"));
            result.insert(QStringLiteral("interval"), 1);
            return result;
        }
        if (action == QLatin1String("poll")) {
            m_communitySignedIn = true;
            auto result = status("signed_in");
            result.insert(QStringLiteral("account"), mockGithubAccount());
            return result;
        }
        if (action == QLatin1String("like_state") || action == QLatin1String("like_set")) {
            if (!m_communityOnline) return status("offline");
            if (!m_communitySignedIn) return status("signed_out");
            const auto like = seededLikes().value(id).toObject();
            if (like.isEmpty()) return status("like_unavailable");
            if (action == QLatin1String("like_set")) {
                if (payload.value(QStringLiteral("liked")).toBool()) m_communityLiked.insert(id);
                else m_communityLiked.remove(id);
            }
            const bool liked = m_communityLiked.contains(id);
            auto result = status("like_ready");
            result.insert(QStringLiteral("liked"), liked);
            result.insert(QStringLiteral("count"), like.value(QStringLiteral("count")).toInt() + (liked ? 1 : 0));
            result.insert(QStringLiteral("comment"), like.value(QStringLiteral("comment")));
            return result;
        }
    }
    // CommunityHandlers: the GitHub actions without an App, and anything else is not an action.
    static const QSet<QString> githubActions{
        QStringLiteral("account"), QStringLiteral("sign_in"), QStringLiteral("poll"), QStringLiteral("submit"),
        QStringLiteral("issue_status"), QStringLiteral("review_info"), QStringLiteral("review_dispatch"),
        QStringLiteral("review_run"), QStringLiteral("like_state"), QStringLiteral("like_set")};
    return status(githubActions.contains(action) ? "app_not_configured" : "invalid_action");
}

} // namespace mr
