#pragma once

#include <QList>
#include <QString>
#include <vector>

#include "audio/frame.h"
#include "track/beats.h"
#include "track/cue.h"
#include "util/color/rgbcolor.h"

/// andy-custom (IDEA-29/32/33): bar grid with ONEs (downbeats) on top of Mixxx's beats.
///
/// Mixxx's beats blob only knows beats. The ONEs live in our own table
/// (library/bargrid, `andy_bar_grid`) or come from flagged hotcues; this header
/// is the pure logic: which ONEs a track effectively has and how every beat
/// counts 1-2-3-4 from them. Nothing here touches the database.
///
/// Counting rule (Andy 2026-12-05): each ONE snaps to the nearest beat; from a
/// ONE the beats count 1-2-3-4-1-2-... until the next ONE, which restarts the
/// count (that is how a 2-beat bar is expressed). Before the first ONE the
/// count runs backwards from it.
namespace mixxx::bargrid {

constexpr int kBeatsPerBar = 4;

enum class Mode : int {
    Bars = 0,   // 4/4 with ONEs
    NoOnes = 1, // "Not 4/4": plain grid, no ONEs
};

/// Flagged hotcues (CP142 anti-loop style): the label starts with a symbol,
/// the cue stays a plain Mixxx cue (no schema change, official Mixxx just
/// shows the label).
enum class MarkerKind {
    None,
    One,
    KeyChange,
    TempoChange,
};

inline const QString kOneMarker = QString::fromUtf8("\xE2\x9D\xB6");            // U+2776 ❶
inline const QString kKeyChangeMarker = QString::fromUtf8("\xF0\x9F\x94\x91");  // U+1F511 🔑
inline const QString kTempoChangeMarker = QString::fromUtf8("\xE2\x8F\xB1");    // U+23F1 ⏱
/// All flagged marker hotcues are red, like anti-loops (Andy 2026-12-05 10:54).
inline constexpr mixxx::RgbColor kMarkerColor = mixxx::RgbColor(0xC50A08);

MarkerKind markerKindOf(const QString& label);
QString markerOf(MarkerKind kind);

/// One row of `andy_bar_grid` (see library/bargrid/bargridstore.h).
struct Row {
    Mode mode = Mode::Bars;
    QList<double> ones; // frame positions
    bool onesSoft = false; // ones are assumed (first cue), not set by Andy
    bool approved = false;
    QString gridSig; // fingerprint at approval
};

/// Comment tokens (comma separated) that mean "not 4/4": Waltz, Waltzy, 🦞beatWaltz.
bool hasNoOnesTag(const QString& comment);

enum class Source {
    None,      // mode NoOnes or no beats: no ONEs
    Explicit,  // table ONEs and/or ONE-marker hotcues
    Hotcue1,   // default: hotcue 1 (assumed)
    Soft,      // default: stored soft ONE (first cue he set; assumed)
    FirstBeat, // fallback: grid's first marker (assumed)
};

struct Resolved {
    Mode mode = Mode::Bars;
    bool modeFromTag = false; // NoOnes because of a Waltz tag (no row says so)
    Source source = Source::None;
    QList<audio::FramePos> ones;
    bool assumed() const {
        return source == Source::Hotcue1 || source == Source::Soft ||
                source == Source::FirstBeat;
    }
};

/// The effective ONEs of a track. pRow = its table row (nullptr = none).
/// Mode 0: table ONEs (not soft) + ONE-marker hotcues; none → hotcue 1 (unflagged);
/// none → stored soft ONEs; none → the grid's first marker. Mode: the row's mode,
/// or without a row NoOnes when the comment carries a waltz tag.
Resolved resolve(const Row* pRow,
        const QList<CuePointer>& cues,
        const QString& comment,
        const BeatsPointer& pBeats);

/// Index of the beat nearest to `position`, counted from the grid's first marker
/// (iterator distance: exact for beat maps too).
long long beatIndexOf(const Beats& beats, audio::FramePos position);

/// 1-2-3-4 counting over beat indices.
class BarCounter {
  public:
    struct Pos {
        int beatInBar = -1; // 0 = the ONE, 1..3; -1 = no bars
        long long bar = 0;  // bar number relative to the governing ONE (negative before the first)
        bool isOne() const {
            return beatInBar == 0;
        }
    };

    BarCounter() = default;
    /// Sorted + de-duplicated here.
    explicit BarCounter(std::vector<long long> oneBeatIndices);
    static BarCounter fromResolved(const Beats& beats, const Resolved& resolved);

    bool isEmpty() const {
        return m_ones.empty();
    }
    Pos at(long long beatIndex) const;
    /// Two consecutive ONEs whose distance is not a multiple of four beats.
    bool isIrregular() const;
    const std::vector<long long>& ones() const {
        return m_ones;
    }

  private:
    std::vector<long long> m_ones;
};

/// Fingerprint of the grid + its ONEs: beat markers, last marker + BPM, mode and the
/// ONE beat indices. Stored at approval; any later change → no longer approved.
QString fingerprint(const Beats& beats, const Resolved& resolved, const BarCounter& counter);

} // namespace mixxx::bargrid
