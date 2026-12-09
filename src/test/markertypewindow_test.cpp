#include "mixer/markertypewindow.h"

#include <gtest/gtest.h>

#include <QCoreApplication>
#include <QKeyEvent>

#include "test/mixxxtest.h"
#include "track/bargrid.h"
#include "track/track.h"

namespace bg = mixxx::bargrid;

// andy-custom A4: hotcue + letter type window (Andy 2026-12-07).
class MarkerTypeWindowTest : public MixxxTest {
  protected:
    TrackPointer trackWithCue(mixxx::CueType type) {
        TrackPointer pTrack = Track::newTemporary(QStringLiteral("/m/Artist - Title.mp3"));
        pTrack->createAndAddCue(type,
                2,
                mixxx::audio::FramePos(44100),
                type == mixxx::CueType::Loop ? mixxx::audio::FramePos(88200)
                                             : mixxx::audio::kInvalidFramePos,
                bg::kNoTypeColor);
        return pTrack;
    }
};

TEST_F(MarkerTypeWindowTest, LetterTypesTheNewCueAndIsSwallowedOnce) {
    MarkerTypeWindow window(config(), nullptr);
    const TrackPointer pTrack = trackWithCue(mixxx::CueType::HotCue);
    EXPECT_FALSE(window.handleKey(Qt::Key_C, Qt::NoModifier)); // closed: nothing
    window.open(pTrack, 2, QStringLiteral("[Channel1]"));
    ASSERT_TRUE(window.isOpen());
    EXPECT_TRUE(window.handleKey(Qt::Key_C, Qt::NoModifier));
    EXPECT_EQ(bg::MarkerKind::Chorus, bg::markerKindOf(pTrack->findHotcueByIndex(2)->getLabel()));
    EXPECT_EQ(bg::kStartChorusColor, pTrack->findHotcueByIndex(2)->getColor());
    // N4: the window stays open - each letter adds a type, the colour follows the
    // most important one; a letter it already has removes that type
    EXPECT_TRUE(window.isOpen());
    EXPECT_TRUE(window.handleKey(Qt::Key_V, Qt::NoModifier));
    EXPECT_EQ(QList<bg::MarkerKind>({bg::MarkerKind::Chorus, bg::MarkerKind::VocalStart}),
            bg::markerKindsOf(pTrack->findHotcueByIndex(2)->getLabel()));
    EXPECT_EQ(bg::kStartChorusColor, pTrack->findHotcueByIndex(2)->getColor());
    EXPECT_TRUE(window.handleKey(Qt::Key_V, Qt::NoModifier));
    EXPECT_EQ(QList<bg::MarkerKind>({bg::MarkerKind::Chorus}),
            bg::markerKindsOf(pTrack->findHotcueByIndex(2)->getLabel()));
    // CP190: a downbeat (M1: arrow down) on a chorus adds nothing - a chorus is a ONE
    EXPECT_TRUE(window.handleKey(Qt::Key_Down, Qt::NoModifier));
    EXPECT_EQ(QList<bg::MarkerKind>({bg::MarkerKind::Chorus}),
            bg::markerKindsOf(pTrack->findHotcueByIndex(2)->getLabel()));
    EXPECT_EQ(bg::kStartChorusColor, pTrack->findHotcueByIndex(2)->getColor());
    // any other key closes it and goes on as a normal key
    EXPECT_FALSE(window.handleKey(Qt::Key_X, Qt::NoModifier));
    EXPECT_FALSE(window.isOpen());
    EXPECT_FALSE(window.handleKey(Qt::Key_D, Qt::NoModifier));
    EXPECT_EQ(bg::MarkerKind::Chorus, bg::markerKindOf(pTrack->findHotcueByIndex(2)->getLabel()));
}

TEST_F(MarkerTypeWindowTest, OtherKeysAndModifiersCloseSilently) {
    MarkerTypeWindow window(config(), nullptr);
    const TrackPointer pTrack = trackWithCue(mixxx::CueType::HotCue);
    window.open(pTrack, 2, QStringLiteral("[Channel1]"));
    EXPECT_FALSE(window.handleKey(Qt::Key_X, Qt::NoModifier));
    EXPECT_FALSE(window.isOpen());
    window.open(pTrack, 2, QStringLiteral("[Channel1]"));
    EXPECT_FALSE(window.handleKey(Qt::Key_C, Qt::ShiftModifier)); // deck shortcut
    EXPECT_FALSE(window.isOpen());
    EXPECT_EQ(bg::MarkerKind::None, bg::markerKindOf(pTrack->findHotcueByIndex(2)->getLabel()));
    // keypad Enter counts: checked
    bg::setUnchecked(pTrack->findHotcueByIndex(2).get(), true);
    window.open(pTrack, 2, QStringLiteral("[Channel1]"));
    EXPECT_TRUE(window.handleKey(Qt::Key_Enter, Qt::KeypadModifier));
    EXPECT_FALSE(bg::isUnchecked(*pTrack->findHotcueByIndex(2)));
    // no such hotcue → the window doesn't open
    window.open(pTrack, 5, QStringLiteral("[Channel1]"));
    EXPECT_FALSE(window.isOpen());
}

// IDEA-39: the first letter on a cue typed by its pad replaces that type;
// later letters add / remove (N4).
TEST_F(MarkerTypeWindowTest, Idea39FirstLetterReplacesThePadType) {
    MarkerTypeWindow window(config(), nullptr);
    const TrackPointer pTrack = trackWithCue(mixxx::CueType::HotCue);
    const CuePointer pCue = pTrack->findHotcueByIndex(2);
    pCue->setLabel(bg::markedLabel(bg::MarkerKind::Chorus, QString()));
    pCue->setColor(bg::kStartChorusColor);
    window.open(pTrack, 2, QStringLiteral("[Channel1]"));
    EXPECT_TRUE(window.handleKey(Qt::Key_1, Qt::NoModifier));
    EXPECT_EQ(QList<bg::MarkerKind>({bg::MarkerKind::Phrase}),
            bg::markerKindsOf(pCue->getLabel()));
    EXPECT_EQ(bg::kPhraseColor, pCue->getColor());
    // energy markers (2026-12-09): a voice marker is a phrase marker - ❶ is implied
    EXPECT_TRUE(window.handleKey(Qt::Key_V, Qt::NoModifier));
    EXPECT_EQ(QList<bg::MarkerKind>({bg::MarkerKind::VocalStart}),
            bg::markerKindsOf(pCue->getLabel()));
    EXPECT_EQ(bg::kVocalStartColor, pCue->getColor());
    // arrow keys are type keys while the window is open
    EXPECT_TRUE(window.handleKey(Qt::Key_Right, Qt::NoModifier));
    EXPECT_EQ(QList<bg::MarkerKind>({bg::MarkerKind::EnergyDown, bg::MarkerKind::VocalStart}),
            bg::markerKindsOf(pCue->getLabel()));
    EXPECT_EQ(bg::kEnergyDownColor, pCue->getColor());
}

TEST_F(MarkerTypeWindowTest, EnterMakesALoopSafe) {
    MarkerTypeWindow window(config(), nullptr);
    const TrackPointer pTrack = trackWithCue(mixxx::CueType::Loop);
    window.open(pTrack, 2, QStringLiteral("[Channel2]"));
    EXPECT_FALSE(window.handleKey(Qt::Key_C, Qt::NoModifier)); // letters: not for loops
    EXPECT_EQ(bg::kNoTypeColor, pTrack->findHotcueByIndex(2)->getColor());
    window.open(pTrack, 2, QStringLiteral("[Channel2]"));
    EXPECT_TRUE(window.handleKey(Qt::Key_Return, Qt::NoModifier));
    EXPECT_EQ(bg::kSafeLoopColor, pTrack->findHotcueByIndex(2)->getColor());
}

TEST_F(MarkerTypeWindowTest, TimesOut) {
    MarkerTypeWindow window(config(), nullptr);
    const TrackPointer pTrack = trackWithCue(mixxx::CueType::HotCue);
    window.open(pTrack, 2, QStringLiteral("[Channel1]"));
    window.close(); // what the 3-s timer calls
    EXPECT_FALSE(window.handleKey(Qt::Key_C, Qt::NoModifier));
}

TEST_F(MarkerTypeWindowTest, M1ArrowDownIsTheDownbeatEvenWhereTablesEatArrows) {
    // Andy 2026-12-09: 1 = ONE, arrow down = downbeat. Arrow down reaches the
    // window through the application-wide filter (the track table would eat it).
    MarkerTypeWindow window(config(), nullptr);
    const TrackPointer pTrack = trackWithCue(mixxx::CueType::HotCue);
    QObject anyReceiver;
    QKeyEvent down(QEvent::KeyPress, Qt::Key_Down, Qt::NoModifier);
    QCoreApplication::sendEvent(&anyReceiver, &down); // closed: not touched
    EXPECT_EQ(bg::MarkerKind::None, bg::markerKindOf(pTrack->findHotcueByIndex(2)->getLabel()));
    window.open(pTrack, 2, QStringLiteral("[Channel1]"));
    QKeyEvent down2(QEvent::KeyPress, Qt::Key_Down, Qt::NoModifier);
    QCoreApplication::sendEvent(&anyReceiver, &down2);
    EXPECT_EQ(QList<bg::MarkerKind>({bg::MarkerKind::One}),
            bg::markerKindsOf(pTrack->findHotcueByIndex(2)->getLabel()));
    EXPECT_TRUE(window.isOpen()); // N4: more types may follow
    // 1 adds ONE (it implies the downbeat, so only ONE stays)
    EXPECT_TRUE(window.handleKey(Qt::Key_1, Qt::NoModifier));
    EXPECT_TRUE(bg::markerKindsOf(pTrack->findHotcueByIndex(2)->getLabel())
                    .contains(bg::MarkerKind::Phrase));
    window.close();
    // closed again: arrow down is an ordinary key, the label stays
    const QString label = pTrack->findHotcueByIndex(2)->getLabel();
    QKeyEvent down3(QEvent::KeyPress, Qt::Key_Down, Qt::NoModifier);
    QCoreApplication::sendEvent(&anyReceiver, &down3);
    EXPECT_EQ(label, pTrack->findHotcueByIndex(2)->getLabel());
}
