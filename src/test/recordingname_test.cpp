#include "recording/recordingname.h"

#include <gtest/gtest.h>

using namespace recordingname;

TEST(RecordingNameTest, CamelCasesPlainTitles) {
    EXPECT_EQ(QStringLiteral("VelvetHarbour"), camelCaseTitle(QStringLiteral("Velvet Harbour")));
    EXPECT_EQ(QStringLiteral("CountTheQuietHours"), camelCaseTitle(QStringLiteral("count the quiet hours")));
    // The rest of a word is kept as it is.
    EXPECT_EQ(QStringLiteral("ZANZIBO"), camelCaseTitle(QStringLiteral("ZANZIBO")));
    EXPECT_EQ(QStringLiteral("7PM"), camelCaseTitle(QStringLiteral("7PM")));
}

TEST(RecordingNameTest, StripsAccentsAndPunctuation) {
    EXPECT_EQ(QStringLiteral("FarolAzulPraVoce"),
            camelCaseTitle(QStringLiteral("Farol Azul Pra Você")));
    EXPECT_EQ(QStringLiteral("MananaEnRio"),
            camelCaseTitle(QStringLiteral("Mañana En Río")));
    EXPECT_EQ(QStringLiteral("DontWakeTheNeighbours"),
            camelCaseTitle(QStringLiteral("Don't Wake The Neighbours")));
    EXPECT_EQ(QStringLiteral("LunarPicnic"), camelCaseTitle(QStringLiteral("Lunar Picnic!")));
}

TEST(RecordingNameTest, DropsFeaturingAndVersionParts) {
    EXPECT_EQ(QStringLiteral("GlassRivers"),
            camelCaseTitle(QStringLiteral("Glass Rivers (feat. Nora Vell)")));
    EXPECT_EQ(QStringLiteral("Marejada"),
            camelCaseTitle(QStringLiteral("Marejada feat. Tico Lunar")));
    EXPECT_EQ(QStringLiteral("Paperweight"),
            camelCaseTitle(QStringLiteral("Paperweight [Zouk Remix]")));
    EXPECT_EQ(QStringLiteral("Undertow"), camelCaseTitle(QStringLiteral("Undertow - Kizomba Remix")));
    EXPECT_EQ(QStringLiteral("AutumnStatic"),
            camelCaseTitle(QStringLiteral("Autumn Static - Radio Edit")));
    // "with" inside a title is a word, not a featuring marker.
    EXPECT_EQ(QStringLiteral("StayWithTheTide"), camelCaseTitle(QStringLiteral("Stay With The Tide")));
    // A plain dash part that is not a version stays.
    EXPECT_EQ(QStringLiteral("BlueHourLookBack"),
            camelCaseTitle(QStringLiteral("Blue Hour - Look Back")));
}

TEST(RecordingNameTest, BuildsAndysConvention) {
    EXPECT_EQ(QStringLiteral("2001-02-03_21h15m30s_Zouk_X__Paperweight_Farol_LunarPicnic_Undertow"),
            buildBaseName(QStringLiteral("2001-02-03_21h15m30s"),
                    true,
                    {QStringLiteral("Paperweight"),
                            QStringLiteral("Farol"),
                            QStringLiteral("Lunar Picnic"),
                            QStringLiteral("Undertow (feat. X)")}));
    EXPECT_EQ(QStringLiteral("2002-03-04_19h45m10s_Fusion_X__Saffron_MrMarmalade"),
            buildBaseName(QStringLiteral("2002-03-04_19h45m10s"),
                    false,
                    {QStringLiteral("Saffron"), QStringLiteral("Mr. Marmalade")}));
}

TEST(RecordingNameTest, SkipsEmptyTitlesAndCutsAtWholeTitles) {
    EXPECT_EQ(QStringLiteral("D_Zouk_X__One_Two"),
            buildBaseName(QStringLiteral("D"),
                    true,
                    {QStringLiteral("One"), QStringLiteral("(intro)"), QStringLiteral("Two")}));
    // "D_Zouk_X__One_Two" is 17 chars; "_Three" would make 23.
    EXPECT_EQ(QStringLiteral("D_Zouk_X__One_Two"),
            buildBaseName(QStringLiteral("D"),
                    true,
                    {QStringLiteral("One"), QStringLiteral("Two"), QStringLiteral("Three")},
                    20));
}
