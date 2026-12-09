#include "widget/andytoast.h"

#include <gtest/gtest.h>

#include <QWidget>

#include "test/mixxxtest.h"

namespace at = mixxx::andytoast;

// andy-custom M2 (Andy 2026-12-09): toasts shown at the same time stack.
TEST(AndyToastStackTest, NothingVisibleUsesTheDefaultPlace) {
    EXPECT_EQ(200, at::stackedTop(200, 40, 900, {}));
}

TEST(AndyToastStackTest, NewToastGoesBelowTheLowestVisible) {
    const QList<at::Span> visible{{200, 240}, {248, 300}};
    EXPECT_EQ(300 + at::kStackGap, at::stackedTop(200, 40, 900, visible));
    // order in the list doesn't matter, the lowest bottom counts
    const QList<at::Span> reversed{{248, 300}, {200, 240}};
    EXPECT_EQ(300 + at::kStackGap, at::stackedTop(200, 40, 900, reversed));
}

TEST(AndyToastStackTest, StaysInsideTheWindow) {
    const QList<at::Span> visible{{200, 580}};
    // would start at 588 and end at 628 > 600 - margin -> pulled up
    EXPECT_EQ(600 - 10 - 40, at::stackedTop(200, 40, 600, visible));
    // a window too small for it at all -> top edge 0
    EXPECT_EQ(0, at::stackedTop(10, 80, 50, visible));
}

class AndyToastTest : public MixxxTest {};

TEST_F(AndyToastTest, SecondToastGoesBelowTheFirstAndResetsWhenAllGone) {
    QWidget window;
    window.resize(1200, 900);
    AndyToast first(&window, QStringLiteral("FirstToast"), 2000);
    AndyToast second(&window, QStringLiteral("SecondToast"), 2000);

    first.show(QStringLiteral("Deck 1: hotcue 3 - type?"));
    const int firstTop = first.shownTop();
    ASSERT_GE(firstTop, 0);
    second.show(QStringLiteral("copied to the stem"));
    EXPECT_GT(second.shownTop(), firstTop);

    // the first one updating its text keeps its place, still above
    first.show(QStringLiteral("Deck 1: hotcue 3 - ONE"));
    EXPECT_EQ(firstTop, first.shownTop());
    EXPECT_GT(second.shownTop(), first.shownTop());

    // first gone: the second stays put, a third goes below the second
    first.hide();
    EXPECT_EQ(-1, first.shownTop());
    const int secondTop = second.shownTop();
    AndyToast third(&window, QStringLiteral("ThirdToast"), 2000);
    third.show(QStringLiteral("Nothing to undo"));
    EXPECT_EQ(secondTop, second.shownTop());
    EXPECT_GT(third.shownTop(), secondTop);

    // all gone: the next one is back at the default place
    second.hide();
    third.hide();
    first.show(QStringLiteral("again"));
    EXPECT_EQ(firstTop, first.shownTop());
    first.hide();
}

TEST_F(AndyToastTest, TallerUpdatePushesTheOnesBelowDown) {
    QWidget window;
    window.resize(400, 900);
    AndyToast first(&window, QStringLiteral("FirstToast"), 2000);
    AndyToast second(&window, QStringLiteral("SecondToast"), 2000);
    first.show(QStringLiteral("short"));
    second.show(QStringLiteral("below"));
    const int firstTop = first.shownTop();
    const int secondBefore = second.shownTop();
    // much longer text wraps (window 400 wide) -> taller first toast
    first.show(QString(QStringLiteral("a very long toast text that wraps ")).repeated(6));
    EXPECT_EQ(firstTop, first.shownTop());
    EXPECT_GT(second.shownTop(), secondBefore);
    first.hide();
    second.hide();
}
