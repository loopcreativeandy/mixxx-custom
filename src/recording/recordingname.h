#pragma once

#include <QString>
#include <QStringList>

/// Andy's set-recording file names (CP124):
///   <date>_<time>_<Zouk|Fusion>_X__<TrackOne>_<TrackTwo>...
/// e.g. 2001-02-03_21h15m30s_Zouk_X__Paperweight_Farol_LunarPicnic_Undertow.mp3
/// X = not rated yet; he replaces it (S/A/B/C/D) and adds a set title by hand.
namespace recordingname {

/// Short recordings with at most this many tracks get renamed.
constexpr int kMaxTracksForAutoName = 10;

/// "Farol Azul Pra Você (feat. X) [Remix]" -> "FarolAzulPraVoce".
/// Drops (...) / [...] parts and anything from " feat." / " ft." on,
/// strips accents, keeps letters and digits only, capitalises each word
/// (the rest of a word stays as it was, so "ZANZIBO" stays "ZANZIBO").
QString camelCaseTitle(const QString& title);

/// Base name without extension. Track titles are camel-cased; empty ones are
/// skipped. The track part is cut at a whole title so the base name stays
/// within maxLength (Windows paths).
QString buildBaseName(const QString& dateTimeBase,
        bool zoukMode,
        const QStringList& trackTitles,
        int maxLength = 200);

} // namespace recordingname
