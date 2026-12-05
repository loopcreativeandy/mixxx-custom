#include "track/bargrid.h"

#include <QCryptographicHash>
#include <QStringList>
#include <algorithm>
#include <optional>

#include "track/antiloop.h"
#include "track/cueinfo.h"

namespace mixxx::bargrid {

namespace {

// Half a frame: iteratorFrom(x) returns the first beat >= x, so stepping back
// half a frame from a beat position lands exactly on that beat.
constexpr audio::FrameDiff_t kHalfFrame = 0.5;

bool isFlaggedCue(const Cue& cue) {
    return markerKindOf(cue.getLabel()) != MarkerKind::None ||
            andyantiloop::isAntiLoop(cue);
}

long long floorDiv(long long a, long long b) {
    long long q = a / b;
    if ((a % b != 0) && ((a < 0) != (b < 0))) {
        --q;
    }
    return q;
}

} // namespace

MarkerKind markerKindOf(const QString& label) {
    if (label.startsWith(kOneMarker)) {
        return MarkerKind::One;
    }
    if (label.startsWith(kKeyChangeMarker)) {
        return MarkerKind::KeyChange;
    }
    if (label.startsWith(kTempoChangeMarker)) {
        return MarkerKind::TempoChange;
    }
    return MarkerKind::None;
}

QString markerOf(MarkerKind kind) {
    switch (kind) {
    case MarkerKind::One:
        return kOneMarker;
    case MarkerKind::KeyChange:
        return kKeyChangeMarker;
    case MarkerKind::TempoChange:
        return kTempoChangeMarker;
    case MarkerKind::None:
        break;
    }
    return QString();
}

bool hasNoOnesTag(const QString& comment) {
    static const QString kBeatWaltz = QString::fromUtf8("\xF0\x9F\xA6\x9E" "beatWaltz");
    const QStringList tokens = comment.split(QLatin1Char(','));
    for (const QString& raw : tokens) {
        const QString token = raw.trimmed();
        if (token.compare(QLatin1String("Waltz"), Qt::CaseInsensitive) == 0 ||
                token.compare(QLatin1String("Waltzy"), Qt::CaseInsensitive) == 0 ||
                token.compare(kBeatWaltz, Qt::CaseInsensitive) == 0) {
            return true;
        }
    }
    return false;
}

Resolved resolve(const Row* pRow,
        const QList<CuePointer>& cues,
        const QString& comment,
        const BeatsPointer& pBeats) {
    Resolved result;
    if (pRow) {
        result.mode = pRow->mode;
    } else if (hasNoOnesTag(comment)) {
        result.mode = Mode::NoOnes;
        result.modeFromTag = true;
    }
    if (result.mode == Mode::NoOnes || !pBeats) {
        result.source = Source::None;
        return result;
    }

    // Explicit: table ONEs (not soft) + ONE-marker hotcues.
    if (pRow && !pRow->onesSoft) {
        for (double frame : pRow->ones) {
            result.ones.append(audio::FramePos(frame));
        }
    }
    std::optional<audio::FramePos> hotcue1;
    for (const CuePointer& pCue : cues) {
        if (!pCue) {
            continue;
        }
        const audio::FramePos position = pCue->getPosition();
        if (!position.isValid()) {
            continue;
        }
        if (markerKindOf(pCue->getLabel()) == MarkerKind::One) {
            result.ones.append(position);
        } else if (pCue->getHotCue() == mixxx::kFirstHotCueIndex && !isFlaggedCue(*pCue)) {
            hotcue1 = position;
        }
    }
    if (!result.ones.isEmpty()) {
        result.source = Source::Explicit;
        return result;
    }
    if (hotcue1) {
        result.ones.append(*hotcue1);
        result.source = Source::Hotcue1;
        return result;
    }
    if (pRow && pRow->onesSoft && !pRow->ones.isEmpty()) {
        for (double frame : pRow->ones) {
            result.ones.append(audio::FramePos(frame));
        }
        result.source = Source::Soft;
        return result;
    }
    result.ones.append(*pBeats->cfirstmarker());
    result.source = Source::FirstBeat;
    return result;
}

long long beatIndexOf(const Beats& beats, audio::FramePos position) {
    const audio::FramePos closest = beats.findClosestBeat(position);
    if (!closest.isValid()) {
        return 0;
    }
    const auto it = beats.iteratorFrom(closest - kHalfFrame);
    return static_cast<long long>(it - beats.cfirstmarker());
}

BarCounter::BarCounter(std::vector<long long> oneBeatIndices)
        : m_ones(std::move(oneBeatIndices)) {
    std::sort(m_ones.begin(), m_ones.end());
    m_ones.erase(std::unique(m_ones.begin(), m_ones.end()), m_ones.end());
}

BarCounter BarCounter::fromResolved(const Beats& beats, const Resolved& resolved) {
    if (resolved.mode == Mode::NoOnes) {
        return BarCounter();
    }
    std::vector<long long> indices;
    indices.reserve(resolved.ones.size());
    for (const audio::FramePos& one : resolved.ones) {
        indices.push_back(beatIndexOf(beats, one));
    }
    return BarCounter(std::move(indices));
}

BarCounter::Pos BarCounter::at(long long beatIndex) const {
    Pos pos;
    if (m_ones.empty()) {
        return pos;
    }
    // Governing ONE = the last ONE at or before beatIndex.
    auto it = std::upper_bound(m_ones.begin(), m_ones.end(), beatIndex);
    if (it == m_ones.begin()) {
        // Before the first ONE: count backwards from it.
        const long long offset = beatIndex - m_ones.front(); // < 0
        pos.bar = floorDiv(offset, kBeatsPerBar);
        pos.beatInBar = static_cast<int>(offset - pos.bar * kBeatsPerBar);
        return pos;
    }
    --it;
    const long long offset = beatIndex - *it; // >= 0
    pos.bar = offset / kBeatsPerBar;
    pos.beatInBar = static_cast<int>(offset % kBeatsPerBar);
    return pos;
}

bool BarCounter::isIrregular() const {
    for (size_t i = 1; i < m_ones.size(); ++i) {
        if ((m_ones[i] - m_ones[i - 1]) % kBeatsPerBar != 0) {
            return true;
        }
    }
    return false;
}

QString fingerprint(const Beats& beats, const Resolved& resolved, const BarCounter& counter) {
    QByteArray data;
    data.reserve(64 + 24 * static_cast<int>(beats.getMarkers().size()));
    for (const BeatMarker& marker : beats.getMarkers()) {
        data += QByteArray::number(marker.position().value(), 'f', 3);
        data += ':';
        data += QByteArray::number(marker.beatsTillNextMarker());
        data += ';';
    }
    data += "L";
    data += QByteArray::number(beats.getLastMarkerPosition().value(), 'f', 3);
    data += '@';
    data += QByteArray::number(beats.getLastMarkerBpm().value(), 'f', 6);
    data += "|M";
    data += QByteArray::number(static_cast<int>(resolved.mode));
    data += "|O";
    for (long long one : counter.ones()) {
        data += QByteArray::number(one);
        data += ',';
    }
    return QString::fromLatin1(
            QCryptographicHash::hash(data, QCryptographicHash::Sha1).toHex());
}

} // namespace mixxx::bargrid
