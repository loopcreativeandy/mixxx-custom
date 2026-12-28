#include "library/trackedits/tagedit.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QRegularExpression>
#include <QSaveFile>
#include <QUuid>
#include <algorithm>

#include "library/drivestems.h"

namespace mixxx::trackedits {

namespace {

const QString kLobster = QStringLiteral("\U0001F99E");

// tag_normalize.py: TIER_RE, DATED_TIER_RE, ANDYS_RE
const QRegularExpression kTierRe(QStringLiteral("^([SABCD])\\1{4}$"));
const QRegularExpression kDatedTierRe(QStringLiteral("^([SABCD])\\1{2}(\\d{6})$"));
const QRegularExpression kAndySRe(QStringLiteral("^AndyST*$"));
// legacy machine pieces without the lobster (MACHINE_TOK_RE)
const QRegularExpression kLegacyMachineRe(QStringLiteral(
        "^(?:clawy[a-z]+\\d{1,3}|mix\\d{1,2}[A-Za-z]compat|fix\\d{1,2}[A-Za-z])$"));
// tag_edits.py: HAND_ENERGY_RE, INFERRED_RE
const QRegularExpression kHandEnergyRe(QStringLiteral(
        "^(\\d)\\1{4}(?: [^,\\x{1F99E}]*?)?(?=,|$|\\s+\\d{3}\\x{1F99E})"));
const QRegularExpression kInferredEnergyRe(QStringLiteral("\\s*\\d{3}\\x{1F99E}energy"));

// tag_edits.ENERGY_LABEL
const char* const kEnergyLabels[] = {"ambient",
        "noBeat",
        "withPulse",
        "low energy",
        "low-mid energy",
        "midlevel energy",
        "raised energy",
        "high energy",
        "peak",
        "party"};

// tag_normalize.TIER_T: number of T's in the AndyS token per main tier
int tierTCount(QChar tier) {
    switch (tier.toLatin1()) {
    case 'S':
        return 4;
    case 'A':
        return 3;
    case 'B':
        return 2;
    case 'C':
        return 1;
    default:
        return 0;
    }
}

QString tagKey(const QString& tag) {
    QString key = tag.trimmed().toLower();
    while (key.endsWith(QChar('!'))) {
        key.chop(1);
    }
    return key;
}

int editDistance(const QString& a, const QString& b) {
    QVector<int> prev(b.size() + 1);
    QVector<int> cur(b.size() + 1);
    for (int j = 0; j <= b.size(); ++j) {
        prev[j] = j;
    }
    for (int i = 1; i <= a.size(); ++i) {
        cur[0] = i;
        for (int j = 1; j <= b.size(); ++j) {
            const int cost = a.at(i - 1) == b.at(j - 1) ? 0 : 1;
            cur[j] = std::min({prev[j] + 1, cur[j - 1] + 1, prev[j - 1] + cost});
        }
        std::swap(prev, cur);
    }
    return prev[b.size()];
}

int indexOfField(const QStringList& fields, const QString& tag) {
    for (int i = 0; i < fields.size(); ++i) {
        if (fields.at(i).compare(tag, Qt::CaseInsensitive) == 0) {
            return i;
        }
    }
    return -1;
}

// New hand fields go in front of the machine block and the AndyS token, which the
// box keeps at the end (tag_normalize.reorder_tokens).
int handInsertPosition(const QStringList& fields) {
    for (int i = 0; i < fields.size(); ++i) {
        if (isMachineField(fields.at(i)) || kAndySRe.match(fields.at(i)).hasMatch()) {
            return i;
        }
    }
    return static_cast<int>(fields.size());
}

} // namespace

QStringList commentFields(const QString& comment) {
    QStringList fields;
    const QStringList parts = comment.split(QChar(','));
    for (const QString& part : parts) {
        const QString field = part.trimmed();
        if (!field.isEmpty()) {
            fields.append(field);
        }
    }
    return fields;
}

bool isMachineField(const QString& field) {
    const QStringList pieces = field.split(QChar(' '), Qt::SkipEmptyParts);
    if (pieces.isEmpty()) {
        return false;
    }
    for (const QString& piece : pieces) {
        // 🦞AIdetected is deliberately not machine: it stays where Andy sees it.
        const bool lobster = piece.startsWith(kLobster) &&
                piece != kLobster + QStringLiteral("AIdetected");
        if (!lobster && !kLegacyMachineRe.match(piece).hasMatch()) {
            return false;
        }
    }
    return true;
}

QStringList handTags(const QString& comment) {
    QStringList tags;
    const QStringList fields = commentFields(comment);
    for (const QString& field : fields) {
        if (!isMachineField(field) && !kAndySRe.match(field).hasMatch() &&
                !tags.contains(field)) {
            tags.append(field);
        }
    }
    return tags;
}

QList<QPair<QString, int>> handTagCounts(const QStringList& comments) {
    QList<QPair<QString, int>> counts;
    for (const QString& comment : comments) {
        const QStringList tags = handTags(comment);
        for (const QString& tag : tags) {
            auto it = std::find_if(counts.begin(), counts.end(), [&tag](const auto& entry) {
                return entry.first == tag;
            });
            if (it == counts.end()) {
                counts.append({tag, 1});
            } else {
                it->second++;
            }
        }
    }
    return counts;
}

void parseTagText(const QString& text, QStringList* pAdd, QStringList* pRemove) {
    const QStringList parts = text.split(QChar(','));
    for (const QString& part : parts) {
        QString tag = part.simplified();
        QStringList* pList = pAdd;
        if (tag.startsWith(QChar('-'))) {
            tag = tag.mid(1).trimmed();
            pList = pRemove;
        }
        if (!tag.isEmpty() && pList && indexOfField(*pList, tag) < 0) {
            pList->append(tag);
        }
    }
}

QString canonicalTag(const QString& typed, const QStringList& tagList) {
    const QString trimmed = typed.trimmed();
    // exact first: "Pop!" in the list wins over a "pop" that differs only in case
    for (const QString& tag : tagList) {
        if (tag == trimmed) {
            return tag;
        }
    }
    for (const QString& tag : tagList) {
        if (tag.compare(trimmed, Qt::CaseInsensitive) == 0) {
            return tag;
        }
    }
    const QString key = tagKey(trimmed);
    for (const QString& tag : tagList) {
        if (tagKey(tag) == key) {
            return tag;
        }
    }
    return trimmed;
}

bool isKnownTag(const QString& tag, const QStringList& tagList) {
    const QString key = tagKey(tag);
    return std::any_of(tagList.begin(), tagList.end(), [&key](const QString& known) {
        return tagKey(known) == key;
    });
}

QString didYouMean(const QString& tag, const QStringList& tagList) {
    if (tag.trimmed().isEmpty() || isKnownTag(tag, tagList)) {
        return {};
    }
    const QString key = tagKey(tag);
    const int allowed = key.size() >= 6 ? 2 : 1;
    QString best;
    int bestDistance = allowed + 1;
    for (const QString& known : tagList) {
        const QString knownKey = tagKey(known);
        if (std::abs(knownKey.size() - key.size()) > allowed) {
            continue;
        }
        const int distance = editDistance(key, knownKey);
        // ties: the earlier tag in the list (= used more often) wins
        if (distance < bestDistance) {
            bestDistance = distance;
            best = known;
        }
    }
    return best;
}

QString applyToComment(const QString& comment, const TagEdit& edit, const QString& date) {
    QStringList fields = commentFields(comment);
    bool mainTierChanged = false;

    if (!edit.rate.isEmpty() && !date.isEmpty()) {
        // one dated rating per day: a re-rate the same day replaces it
        const QString token = edit.rate.repeated(3) + date;
        fields.erase(std::remove_if(fields.begin(),
                             fields.end(),
                             [&date](const QString& field) {
                                 const auto match = kDatedTierRe.match(field);
                                 return match.hasMatch() && match.captured(2) == date;
                             }),
                fields.end());
        fields.insert(handInsertPosition(fields), token);
    }

    for (const QString& tag : edit.remove) {
        if (isMachineField(tag)) {
            continue; // the machine block can't be edited from Mixxx
        }
        int index;
        while ((index = indexOfField(fields, tag)) >= 0) {
            mainTierChanged |= kTierRe.match(fields.at(index)).hasMatch();
            fields.removeAt(index);
        }
    }

    for (const QString& tag : edit.add) {
        if (tag.isEmpty() || isMachineField(tag) || indexOfField(fields, tag) >= 0) {
            continue;
        }
        if (kTierRe.match(tag).hasMatch()) {
            // a 5-letter tier = his ONE main tier: replaces the old one, goes first
            fields.erase(std::remove_if(fields.begin(),
                                 fields.end(),
                                 [](const QString& field) {
                                     return kTierRe.match(field).hasMatch();
                                 }),
                    fields.end());
            fields.prepend(tag);
            mainTierChanged = true;
            continue;
        }
        fields.insert(handInsertPosition(fields), tag);
    }

    if (mainTierChanged) {
        // the AndyS<T..> search token follows the main tier (tag_normalize.tier_token)
        fields.erase(std::remove_if(fields.begin(),
                             fields.end(),
                             [](const QString& field) {
                                 return kAndySRe.match(field).hasMatch();
                             }),
                fields.end());
        for (const QString& field : std::as_const(fields)) {
            if (kTierRe.match(field).hasMatch()) {
                fields.insert(handInsertPosition(fields),
                        QStringLiteral("AndyS") +
                                QString(tierTCount(field.at(0)), QChar('T')));
                break;
            }
        }
    }
    return fields.join(QStringLiteral(", "));
}

QString applyToGrouping(const QString& grouping, const QString& energy) {
    if (energy.size() != 1 || !energy.at(0).isDigit()) {
        return grouping;
    }
    QString rest = grouping;
    rest.remove(kHandEnergyRe);
    rest.remove(kInferredEnergyRe);
    rest = rest.trimmed();
    while (rest.startsWith(QChar(',')) || rest.endsWith(QChar(','))) {
        rest = (rest.startsWith(QChar(',')) ? rest.mid(1) : rest.chopped(1)).trimmed();
    }
    const int digit = energy.at(0).digitValue();
    const QString code = energy.repeated(5) + QChar(' ') + QString::fromLatin1(kEnergyLabels[digit]);
    return rest.isEmpty() ? code : code + QChar(' ') + rest;
}

QString handEnergy(const QString& grouping) {
    const QRegularExpressionMatch match = kHandEnergyRe.match(grouping);
    return match.hasMatch() ? match.captured(1) : QString();
}

QJsonObject makeOutboxEntry(const TagEdit& edit,
        const QString& location,
        const QString& relpath,
        const QString& artist,
        const QString& title,
        const QString& baseComment,
        const QString& baseGrouping,
        const QDateTime& time) {
    QJsonObject entry;
    entry[QStringLiteral("id")] = QUuid::createUuid().toString(QUuid::WithoutBraces);
    entry[QStringLiteral("relpath")] = relpath;
    entry[QStringLiteral("location")] = location;
    entry[QStringLiteral("artist")] = artist;
    entry[QStringLiteral("title")] = title;
    entry[QStringLiteral("time")] = time.toString(QStringLiteral("yyyy-MM-ddTHH:mm:ss"));
    entry[QStringLiteral("source")] = QStringLiteral("mixxx");
    entry[QStringLiteral("add")] = QJsonArray::fromStringList(edit.add);
    entry[QStringLiteral("remove")] = QJsonArray::fromStringList(edit.remove);
    if (!edit.rate.isEmpty()) {
        QJsonObject rates;
        rates[time.toString(QStringLiteral("yyMMdd"))] = edit.rate;
        entry[QStringLiteral("rates")] = rates;
    }
    if (!edit.energy.isEmpty()) {
        entry[QStringLiteral("energy")] = edit.energy;
    }
    entry[QStringLiteral("base_comment")] = baseComment;
    entry[QStringLiteral("base_grouping")] = baseGrouping;
    return entry;
}

QString outboxFilePath(const QString& settingsPath) {
    return QDir(settingsPath).filePath(QStringLiteral("track_edits/outbox.jsonl"));
}

QString archiveFilePath(const QString& settingsPath, const QDate& date) {
    return QDir(settingsPath).filePath(
            QStringLiteral("track_edits/sent/") + date.toString(QStringLiteral("yyyy-MM")) +
            QStringLiteral(".jsonl"));
}

namespace {

bool appendLines(const QString& filePath, const QList<QJsonObject>& lines) {
    QDir().mkpath(QFileInfo(filePath).absolutePath());
    QFile file(filePath);
    if (!file.open(QIODevice::WriteOnly | QIODevice::Append)) {
        return false;
    }
    for (const QJsonObject& line : lines) {
        QByteArray bytes = QJsonDocument(line).toJson(QJsonDocument::Compact);
        bytes.append('\n');
        if (file.write(bytes) != bytes.size()) {
            return false;
        }
    }
    return file.flush();
}

} // namespace

bool appendToOutbox(const QString& settingsPath, const QList<QJsonObject>& entries) {
    return appendLines(outboxFilePath(settingsPath), entries);
}

QList<QJsonObject> readOutbox(const QString& settingsPath, QStringList* pBadLines) {
    QList<QJsonObject> entries;
    QFile file(outboxFilePath(settingsPath));
    if (!file.open(QIODevice::ReadOnly)) {
        return entries;
    }
    while (!file.atEnd()) {
        const QByteArray line = file.readLine().trimmed();
        if (line.isEmpty()) {
            continue;
        }
        QJsonParseError err;
        const QJsonDocument doc = QJsonDocument::fromJson(line, &err);
        if (err.error != QJsonParseError::NoError || !doc.isObject() ||
                doc.object().value(QStringLiteral("id")).toString().isEmpty()) {
            if (pBadLines) {
                pBadLines->append(QString::fromUtf8(line));
            }
            continue;
        }
        entries.append(doc.object());
    }
    return entries;
}

QSet<QString> unsyncedLocations(const QString& settingsPath) {
    QSet<QString> locations;
    const QList<QJsonObject> entries = readOutbox(settingsPath);
    for (const QJsonObject& entry : entries) {
        const QString location = entry.value(QStringLiteral("location")).toString();
        if (!location.isEmpty()) {
            locations.insert(location);
        }
    }
    return locations;
}

int archiveConfirmed(const QString& settingsPath,
        const QHash<QString, QJsonObject>& confirmedResultsById,
        const QDateTime& now) {
    QFile file(outboxFilePath(settingsPath));
    if (!file.open(QIODevice::ReadOnly)) {
        return file.exists() ? -1 : 0;
    }
    QList<QByteArray> keep;
    QList<QJsonObject> archived;
    while (!file.atEnd()) {
        const QByteArray line = file.readLine().trimmed();
        if (line.isEmpty()) {
            continue;
        }
        const QJsonObject entry = QJsonDocument::fromJson(line).object();
        const QString id = entry.value(QStringLiteral("id")).toString();
        if (!id.isEmpty() && confirmedResultsById.contains(id)) {
            QJsonObject done = entry;
            done[QStringLiteral("result")] = confirmedResultsById.value(id);
            done[QStringLiteral("archived")] = now.toString(Qt::ISODate);
            archived.append(done);
        } else {
            keep.append(line); // unconfirmed and unparsable lines stay, byte for byte
        }
    }
    file.close();
    if (archived.isEmpty()) {
        return 0;
    }
    if (!appendLines(archiveFilePath(settingsPath, now.date()), archived)) {
        return -1;
    }
    QSaveFile out(outboxFilePath(settingsPath));
    if (!out.open(QIODevice::WriteOnly)) {
        return -1;
    }
    for (const QByteArray& line : std::as_const(keep)) {
        out.write(line);
        out.write("\n");
    }
    if (!out.commit()) {
        return -1;
    }
    return static_cast<int>(archived.size());
}

bool moveOutboxPaths(const QString& settingsPath, const QHash<QString, NewPlace>& newPlaces) {
    QFile file(outboxFilePath(settingsPath));
    if (newPlaces.isEmpty() || !file.exists()) {
        return true;
    }
    if (!file.open(QIODevice::ReadOnly)) {
        return false;
    }
    QByteArray lines;
    bool changed = false;
    while (!file.atEnd()) {
        QByteArray line = file.readLine().trimmed();
        if (line.isEmpty()) {
            continue;
        }
        QJsonObject entry = QJsonDocument::fromJson(line).object();
        const auto it = newPlaces.constFind(mixxx::drivestems::pathKey(
                entry.value(QStringLiteral("location")).toString()));
        if (!entry.isEmpty() && it != newPlaces.constEnd()) {
            entry[QStringLiteral("location")] = it.value().location;
            entry[QStringLiteral("relpath")] = it.value().relpath;
            line = QJsonDocument(entry).toJson(QJsonDocument::Compact);
            changed = true;
        }
        lines += line + '\n';
    }
    file.close();
    if (!changed) {
        return true;
    }
    QSaveFile out(outboxFilePath(settingsPath));
    return out.open(QIODevice::WriteOnly) && out.write(lines) == lines.size() && out.commit();
}

} // namespace mixxx::trackedits
