#include "widget/tooltipmode.h"

#include <gtest/gtest.h>

#include <QDomDocument>
#include <QLabel>
#include <memory>

#include "control/controlobject.h"
#include "library/library_prefs.h"
#include "skin/legacy/skincontext.h"
#include "test/mixxxtest.h"
#include "track/keyutils.h"
#include "widget/wkey.h"
#include "widget/wlabel.h"
#include "widget/wpushbutton.h"

using mixxx::preferences::Tooltips;

// CP211, Andy: "tooltips are annoying when I record videos, especially on the
// waveform ... I only want the tooltip when I hover the key, which key it's in
// and what the new key is."
class TooltipModeTest : public MixxxTest {
  protected:
    TooltipModeTest()
            : m_context(config(), "test"),
              m_keyNotation(mixxx::library::prefs::kKeyNotationConfigKey),
              m_visualKey(ConfigKey("[Channel1]", "visual_key")),
              m_fileKey(ConfigKey("[Channel1]", "file_key")),
              m_touchShift(ConfigKey("[Controls]", "touch_shift")) {
        m_visualKey.set(static_cast<double>(mixxx::track::io::key::A_MINOR));
        m_fileKey.set(static_cast<double>(mixxx::track::io::key::A_MINOR));
    }

    QDomElement node(const QString& xml) {
        EXPECT_TRUE(m_doc.setContent(xml));
        return m_doc.documentElement();
    }

    SkinContext m_context;
    ControlObject m_keyNotation;
    ControlObject m_visualKey;
    ControlObject m_fileKey;
    ControlObject m_touchShift;
    QDomDocument m_doc;
};

TEST_F(TooltipModeTest, KeyOnlyKeepsTheDeckKeyLabel) {
    WKey key(QStringLiteral("[Channel1]"));
    key.setup(node(QStringLiteral("<Key><DisplayOffset>true</DisplayOffset></Key>")),
            m_context);
    key.onConnectedControlChanged(0.0, m_visualKey.get());

    EXPECT_FALSE(tooltipmode::isSuppressed(Tooltips::KeyOnly, &key));
    EXPECT_TRUE(key.toolTip().contains(QStringLiteral("Original key")));
}

TEST_F(TooltipModeTest, KeyOnlyKeepsTheKeyShiftButtons) {
    WPushButton up;
    up.setup(node(QStringLiteral("<PushButton><NumberStates>1</NumberStates>"
                                 "<KeyTooltipSteps>1</KeyTooltipSteps>"
                                 "<KeyTooltipGroup>[Channel1]</KeyTooltipGroup></PushButton>")),
            m_context);

    EXPECT_FALSE(tooltipmode::isSuppressed(Tooltips::KeyOnly, &up));
    EXPECT_TRUE(up.toolTip().contains(QStringLiteral("+1 st")));
}

TEST_F(TooltipModeTest, KeyOnlyHidesEverythingElse) {
    WPushButton play;
    play.setup(node(QStringLiteral(
                       "<PushButton><NumberStates>1</NumberStates></PushButton>")),
            m_context);
    WLabel skinLabel;
    QLabel libraryWidget;

    EXPECT_TRUE(tooltipmode::isSuppressed(Tooltips::KeyOnly, &play));
    EXPECT_TRUE(tooltipmode::isSuppressed(Tooltips::KeyOnly, &skinLabel));
    EXPECT_TRUE(tooltipmode::isSuppressed(Tooltips::KeyOnly, &libraryWidget));
}

TEST_F(TooltipModeTest, OtherModesStayAsTheyWere) {
    WLabel skinLabel;
    QLabel libraryWidget;

    EXPECT_FALSE(tooltipmode::isSuppressed(Tooltips::On, &skinLabel));
    EXPECT_FALSE(tooltipmode::isSuppressed(Tooltips::On, &libraryWidget));
    EXPECT_TRUE(tooltipmode::isSuppressed(Tooltips::OnlyInLibrary, &skinLabel));
    EXPECT_FALSE(tooltipmode::isSuppressed(Tooltips::OnlyInLibrary, &libraryWidget));
    EXPECT_TRUE(tooltipmode::isSuppressed(Tooltips::Off, &skinLabel));
    EXPECT_TRUE(tooltipmode::isSuppressed(Tooltips::Off, &libraryWidget));
}
