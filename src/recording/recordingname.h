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

/// CP203: a name typed by Andy ("Harbour Night XMas", "Zouk") made safe
/// for a file name: accents stripped, letters and digits kept as typed, every
/// run of anything else becomes one "_" -> "Harbour_Night_XMas".
QString fileNamePart(const QString& text);

/// CP203: recording made during a live session (Ctrl+L) ->
///   <date>_<time>_<Style>_<Event>, e.g. 2001-02-03_21h15m30s_Zouk_Some_Party
/// Empty style or event are left out; empty string if both are empty.
/// The event part is cut to keep the name within maxLength.
QString buildLiveBaseName(const QString& dateTimeBase,
        const QString& style,
        const QString& eventName,
        int maxLength = 200);

} // namespace recordingname
