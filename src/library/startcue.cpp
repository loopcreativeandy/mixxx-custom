#include "library/startcue.h"

#include <cmath>

#include "library/bargrid/bargridstore.h"
#include "library/stemoriginal.h"
#include "track/bargrid.h"
#include "track/track.h"

namespace mixxx::startcue {

namespace bg = mixxx::bargrid;

Plan plan(const QSet<int>& taken,
        std::optional<double> hotcue1Frame,
        bool hotcue1IsStart,
        std::optional<double> startFrame,
        double toleranceFrames) {
    Plan result;
    if (!startFrame) {
        result.action = Action::NoStart;
        return result;
    }
    if (!taken.contains(0)) {
        result.action = Action::Add;
        return result;
    }
    if (hotcue1IsStart ||
            (hotcue1Frame && std::fabs(*hotcue1Frame - *startFrame) <= toleranceFrames)) {
        result.action = Action::AlreadyThere;
        return result;
    }
    for (int slot = 1; slot < kBankSlots; ++slot) {
        if (!taken.contains(slot)) {
            result.action = Action::Shift;
            result.freeSlot = slot;
            return result;
        }
    }
    result.action = Action::Full;
    return result;
}

std::optional<double> songStartFrame(std::optional<double> mainCueFrame,
        std::optional<double> firstSoundFrame,
        double sampleRate) {
    if (mainCueFrame && firstSoundFrame && sampleRate > 0 &&
            std::fabs(*mainCueFrame - *firstSoundFrame) >
                    kMaxCueToFirstSoundSeconds * sampleRate) {
        return firstSoundFrame;
    }
    return mainCueFrame;
}

double toleranceFrames(double bpm, double sampleRate) {
    if (sampleRate <= 0) {
        return 0;
    }
    if (bpm <= 0) {
        return 0.25 * sampleRate;
    }
    return 0.5 * 60.0 / bpm * sampleRate;
}

QString startMarkerLabel() {
    return bg::autoMarkerLabel(bg::MarkerKind::Start, QString());
}

namespace {

struct TrackLook {
    QSet<int> taken;
    CuePointer pHotcue1;
    std::optional<double> hotcue1Frame;
    std::optional<double> startFrame;
    double tolerance = 0;
};

TrackLook lookAt(const Track& track) {
    TrackLook look;
    const auto cues = track.getCuePoints();
    for (const CuePointer& pCue : cues) {
        if (pCue && pCue->getHotCue() >= 0) {
            look.taken.insert(pCue->getHotCue());
        }
    }
    look.pHotcue1 = track.findHotcueByIndex(mixxx::kFirstHotCueIndex);
    if (look.pHotcue1 && look.pHotcue1->getPosition().isValid()) {
        look.hotcue1Frame = look.pHotcue1->getPosition().value();
    }
    const audio::FramePos start = track.getMainCuePosition();
    const auto sampleRate = track.getSampleRate();
    // Only once the silence analyzer ran (intro / first-sound cue exist): before
    // that the main cue is a default, not the first sound.
    const CuePointer pFirstSound = track.findCueByType(mixxx::CueType::N60dBSound);
    const bool analysed = pFirstSound || track.findCueByType(mixxx::CueType::Intro);
    if (analysed && start.isValid() && sampleRate.isValid()) {
        std::optional<double> firstSoundFrame;
        if (pFirstSound && pFirstSound->getPosition().isValid()) {
            firstSoundFrame = pFirstSound->getPosition().value();
        }
        look.startFrame = songStartFrame(start.value(), firstSoundFrame, sampleRate.value());
    }
    look.tolerance = toleranceFrames(track.getBpm(), sampleRate.isValid() ? sampleRate.value() : 0);
    return look;
}

Plan planFor(const TrackLook& look) {
    const bool isStart = look.pHotcue1 &&
            bg::hasMarkerKind(look.pHotcue1->getLabel(), bg::MarkerKind::Start);
    return plan(look.taken, look.hotcue1Frame, isStart, look.startFrame, look.tolerance);
}

} // namespace

Plan planForTrack(const Track& track) {
    return planFor(lookAt(track));
}

Result applyToTrack(Track& track) {
    const TrackLook look = lookAt(track);
    Result result;
    result.plan = planFor(look);
    if (result.plan.action != Action::Add && result.plan.action != Action::Shift) {
        return result;
    }
    if (result.plan.action == Action::Shift) {
        // A plain hotcue 1 was the song's default ONE (bargrid::resolve) - it
        // stays the ONE after the move (Andy: "my first marker should set the one").
        if (look.pHotcue1 && look.hotcue1Frame &&
                bg::markerKindOf(look.pHotcue1->getLabel()) == bg::MarkerKind::None) {
            result.keepOneAt = audio::FramePos(*look.hotcue1Frame);
        }
        // From the top down, so every target slot is free.
        for (int slot = result.plan.freeSlot - 1; slot >= 0; --slot) {
            if (!mixxx::stemoriginal::moveHotcueSlot(track, slot, slot + 1)) {
                // Cannot happen with a fresh look; leave the rest as it is.
                result.plan.action = Action::Full;
                result.keepOneAt.reset();
                return result;
            }
        }
    }
    const CuePointer pStart = track.createAndAddCue(mixxx::CueType::HotCue,
            mixxx::kFirstHotCueIndex,
            audio::FramePos(*look.startFrame),
            audio::kInvalidFramePos,
            bg::kStartColor);
    if (pStart) {
        pStart->setLabel(startMarkerLabel());
    }
    return result;
}

Result applyAndKeepOne(const TrackPointer& pTrack) {
    if (!pTrack) {
        return Result();
    }
    const Result result = applyToTrack(*pTrack);
    if (result.keepOneAt) {
        bg::keepOneAt(pTrack, *result.keepOneAt);
    }
    return result;
}

} // namespace mixxx::startcue
