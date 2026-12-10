#include "recording/recordingname.h"

#include <QRegularExpression>

namespace recordingname {

QString camelCaseTitle(const QString& title) {
    static const QRegularExpression kBracketed(QStringLiteral("[\\(\\[\\{][^\\)\\]\\}]*[\\)\\]\\}]"));
    static const QRegularExpression kFeat(
            QStringLiteral("\\s(feat\\.?|ft\\.|featuring)\\s.*$"),
            QRegularExpression::CaseInsensitiveOption);
    // "Song - Radio Edit", "Song - 2011 Remaster", "Song - Kizomba Remix"
    static const QRegularExpression kVersionSuffix(
            QStringLiteral("\\s-\\s[^-]*\\b(mix|edit|remix|version|remaster(ed)?|"
                           "rmx|bootleg|cover)\\b[^-]*$"),
            QRegularExpression::CaseInsensitiveOption);
    QString cleaned = title;
    cleaned.remove(kBracketed);
    cleaned.remove(kFeat);
    cleaned.remove(kVersionSuffix);
    // Strip accents: decompose, then drop the combining marks.
    cleaned = cleaned.normalized(QString::NormalizationForm_KD);

    QString result;
    bool startOfWord = true;
    for (const QChar ch : std::as_const(cleaned)) {
        if (ch.isMark()) {
            continue;
        }
        if (ch == QChar('\'') || ch == QChar(0x2019)) {
            // "Don't" -> "Dont", not "DonT"
            continue;
        }
        if (!ch.isLetterOrNumber()) {
            startOfWord = true;
            continue;
        }
        result.append(startOfWord ? ch.toUpper() : ch);
        startOfWord = false;
    }
    return result;
}

QString buildBaseName(const QString& dateTimeBase,
        bool zoukMode,
        const QStringList& trackTitles,
        int maxLength) {
    QString name = dateTimeBase +
            (zoukMode ? QStringLiteral("_Zouk_X") : QStringLiteral("_Fusion_X"));
    bool first = true;
    for (const QString& title : trackTitles) {
        const QString part = camelCaseTitle(title);
        if (part.isEmpty()) {
            continue;
        }
        const QString sep = first ? QStringLiteral("__") : QStringLiteral("_");
        if (name.size() + sep.size() + part.size() > maxLength) {
            break;
        }
        name += sep + part;
        first = false;
    }
    return name;
}

QString fileNamePart(const QString& text) {
    const QString decomposed = text.normalized(QString::NormalizationForm_KD);
    QString result;
    bool pendingSeparator = false;
    for (const QChar ch : decomposed) {
        if (ch.isMark()) {
            continue;
        }
        if (ch == QChar('\'') || ch == QChar(0x2019)) {
            // "Rosa's Party" -> "Rosas_Party"
            continue;
        }
        if (!ch.isLetterOrNumber()) {
            pendingSeparator = !result.isEmpty();
            continue;
        }
        if (pendingSeparator) {
            result.append(QChar('_'));
            pendingSeparator = false;
        }
        result.append(ch);
    }
    return result;
}

QString buildLiveBaseName(const QString& dateTimeBase,
        const QString& style,
        const QString& eventName,
        int maxLength) {
    const QString stylePart = fileNamePart(style);
    QString eventPart = fileNamePart(eventName);
    if (stylePart.isEmpty() && eventPart.isEmpty()) {
        return QString();
    }
    QString name = dateTimeBase;
    if (!stylePart.isEmpty()) {
        name += QChar('_') + stylePart;
    }
    if (!eventPart.isEmpty()) {
        const int room = maxLength - static_cast<int>(name.size()) - 1;
        if (room > 0) {
            eventPart.truncate(room);
            while (eventPart.endsWith(QChar('_'))) {
                eventPart.chop(1);
            }
            if (!eventPart.isEmpty()) {
                name += QChar('_') + eventPart;
            }
        }
    }
    return name;
}

} // namespace recordingname
