#include "mixer/controllermodetoast.h"

#include <gtest/gtest.h>

#include <QWidget>

#include "control/controlobject.h"
#include "test/mixxxtest.h"

namespace cm = mixxx::controllermode;

// andy-custom IDEA-40 (Andy 2026-12-09): a toast says what the controller's
// +/- pads change now.
TEST(ControllerModeNameTest, EverySlotTheScriptUsesHasAName) {
    EXPECT_EQ(QStringLiteral("Beat jump"), cm::modeName(1));
    EXPECT_EQ(QStringLiteral("Move loop"), cm::modeName(2));
    EXPECT_EQ(QStringLiteral("Loop size"), cm::modeName(3));
    EXPECT_EQ(QStringLiteral("Jump size"), cm::modeName(4));
    EXPECT_EQ(QStringLiteral("Tempo"), cm::modeName(5));
    EXPECT_EQ(QStringLiteral("Key (semitones)"), cm::modeName(7));
    EXPECT_EQ(QStringLiteral("Key (fine)"), cm::modeName(8));
    // 0 = frame off, 6 = empty slot, others unknown
    EXPECT_TRUE(cm::modeName(0).isEmpty());
    EXPECT_TRUE(cm::modeName(6).isEmpty());
    EXPECT_TRUE(cm::modeName(9).isEmpty());
}

class ControllerModeToastTest : public MixxxTest {};

TEST_F(ControllerModeToastTest, ANDYS_WISH_ToastShowsTheModeTheControllerPicked) {
    QWidget window;
    window.resize(1200, 900);
    window.show();
    ControllerModeToast toast(&window);
    const ConfigKey key(QStringLiteral("[Skin]"), QStringLiteral("controller_mode_highlight"));
    ASSERT_NE(nullptr, ControlObject::getControl(key)); // exists without a skin

    ControlObject::set(key, 5); // controller script: tempo mode
    EXPECT_GE(toast.toast()->shownTop(), 0); // on screen
    EXPECT_EQ(QStringLiteral("Controller: Tempo"), toast.lastText());

    ControlObject::set(key, 8);
    EXPECT_EQ(QStringLiteral("Controller: Key (fine)"), toast.lastText());

    // the script's frame timer writes 0 -> no new toast
    ControlObject::set(key, 0);
    EXPECT_EQ(QStringLiteral("Controller: Key (fine)"), toast.lastText());
}
