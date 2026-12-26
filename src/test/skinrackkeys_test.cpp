#include <gtest/gtest.h>

#include <QAction>
#include <QDir>
#include <QDomDocument>
#include <QFile>
#include <QMap>
#include <QSet>

#include "control/controlpushbutton.h"
#include "skin/legacy/skincontext.h"
#include "test/mixxxtest.h"
#include "widget/wmainmenubar.h"

namespace {
const QStringList kRacks = {QStringLiteral("show_effectrack"),
        QStringLiteral("show_samplers"),
        QStringLiteral("show_microphones")};
const QStringList kViews = {QStringLiteral("show_waveforms"),
        QStringLiteral("show_4effectunits"),
        QStringLiteral("show_superknobs")};
} // namespace

// Audit 2026-12-24, part 8: one visit to Andy Video switched the effects,
// sampler and mic racks off in LateNight and in official Mixxx, because all
// skins shared the same stored settings. Andy Video has its own three now.
class SkinRackKeysTest : public MixxxTest {
  protected:
    struct Keys {
        // control -> value it is created with
        QMap<QString, QString> defaults;
        // controls set to a fixed value at every skin load
        QSet<QString> forced;
        // controls used anywhere in the skin
        QSet<QString> used;
        // settings without a name: "template: variable that is not set"
        QStringList unnamed;
    };

    static QDomElement load(const QString& path) {
        QFile file(path);
        EXPECT_TRUE(file.open(QIODevice::ReadOnly)) << qPrintable(path);
        QDomDocument doc;
        EXPECT_TRUE(doc.setContent(&file)) << qPrintable(path);
        return doc.documentElement();
    }

    // Official Mixxx leaves these two empty on purpose where a button or a
    // waveform doesn't need them.
    static bool isOptionalInStock(const QString& entry) {
        return entry == QStringLiteral("LateNight/controls/button_4state_display.xml: ConfigKey") ||
                entry.endsWith(QStringLiteral("/waveform.xml: Highlight"));
    }

    // Walks a skin like LegacySkinParser: templates are followed with the
    // variables that are set at that place.
    void walk(const QDomElement& parent,
            const QString& file,
            SkinContext* pContext,
            Keys* pKeys) {
        for (QDomElement e = parent.firstChildElement(); !e.isNull();
                e = e.nextSiblingElement()) {
            const QString name = e.tagName();
            if (name == QStringLiteral("SetVariable")) {
                pContext->updateVariable(e);
            } else if (name == QStringLiteral("attribute")) {
                const QString key = e.attribute(QStringLiteral("config_key"));
                pKeys->defaults.insert(key, e.text());
                if (e.attribute(QStringLiteral("persist")) != QStringLiteral("true")) {
                    pKeys->forced.insert(key);
                }
            } else if (name == QStringLiteral("ConfigKey")) {
                const QString key = pContext->nodeToString(e).trimmed();
                if (key.isEmpty()) {
                    const QString entry = file + QStringLiteral(": ") +
                            e.firstChildElement(QStringLiteral("Variable"))
                                    .attribute(QStringLiteral("name"));
                    if (!isOptionalInStock(entry)) {
                        pKeys->unnamed.append(entry);
                    }
                }
                pKeys->used.insert(key);
            } else if (name == QStringLiteral("Template")) {
                QString path = e.attribute(QStringLiteral("src"));
                if (!path.startsWith(QStringLiteral("skins:"))) {
                    continue;
                }
                SkinContext child(pContext);
                child.updateVariables(e);
                path = path.mid(6);
                walk(load(m_skins.filePath(path)), path, &child, pKeys);
            } else {
                walk(e, file, pContext, pKeys);
            }
        }
    }

    Keys keysOf(const QString& skin) {
        Keys keys;
        SkinContext context(config(), m_skins.filePath(skin));
        const QString file = skin + QStringLiteral("/skin.xml");
        walk(load(m_skins.filePath(file)), file, &context, &keys);
        return keys;
    }

    const QDir m_skins{getTestDir().filePath(QStringLiteral("../../res/skins"))};
};

TEST_F(SkinRackKeysTest, AndyVideoHasItsOwnRackSettings) {
    const Keys keys = keysOf(QStringLiteral("AndyVideo"));
    for (const QString& rack : kRacks) {
        const QString shared = QStringLiteral("[Skin],") + rack;
        const QString own = QStringLiteral("[AndyVideo],") + rack;
        EXPECT_FALSE(keys.defaults.contains(shared)) << qPrintable(shared);
        EXPECT_FALSE(keys.used.contains(shared)) << qPrintable(shared);
        EXPECT_TRUE(keys.used.contains(own)) << qPrintable(own);
        // hidden at first, and what he opens is still open after a restart
        EXPECT_QSTRING_EQ(QStringLiteral("0"), keys.defaults.value(own));
        EXPECT_FALSE(keys.forced.contains(own)) << qPrintable(own);
    }
}

// CP228, Andy's wish: Andy Video doesn't change the waveforms, the number of
// effect units or the super knobs of the other skins either.
TEST_F(SkinRackKeysTest, AndyVideoHasItsOwnViewSettings) {
    const Keys keys = keysOf(QStringLiteral("AndyVideo"));
    for (const QString& view : kViews) {
        const QString shared = QStringLiteral("[Skin],") + view;
        const QString own = QStringLiteral("[AndyVideo],") + view;
        EXPECT_FALSE(keys.defaults.contains(shared)) << qPrintable(shared);
        EXPECT_FALSE(keys.used.contains(shared)) << qPrintable(shared);
        EXPECT_TRUE(keys.used.contains(own)) << qPrintable(own);
    }
    EXPECT_QSTRING_EQ(QString(), keys.unnamed.join(QStringLiteral(", ")));
    // the waveforms are the video: on again at every start
    const QString waveforms = QStringLiteral("[AndyVideo],show_waveforms");
    EXPECT_QSTRING_EQ(QStringLiteral("1"), keys.defaults.value(waveforms));
    EXPECT_TRUE(keys.forced.contains(waveforms));
    // the effect settings start off and stay how he leaves them
    for (const QString& view : {QStringLiteral("[AndyVideo],show_4effectunits"),
                 QStringLiteral("[AndyVideo],show_superknobs")}) {
        EXPECT_QSTRING_EQ(QStringLiteral("0"), keys.defaults.value(view));
        EXPECT_FALSE(keys.forced.contains(view)) << qPrintable(view);
    }
}

TEST_F(SkinRackKeysTest, LateNightKeepsTheStockSettings) {
    const QStringList settings = kRacks + kViews;
    for (const QString& skin : {QStringLiteral("LateNight"),
                 QStringLiteral("LateNight (64 Samplers)")}) {
        const Keys keys = keysOf(skin);
        EXPECT_QSTRING_EQ(QString(), keys.unnamed.join(QStringLiteral(", ")))
                << qPrintable(skin);
        for (const QString& rack : settings) {
            EXPECT_TRUE(keys.used.contains(QStringLiteral("[Skin],") + rack))
                    << qPrintable(skin + rack);
            EXPECT_FALSE(keys.used.contains(QStringLiteral("[AndyVideo],") + rack))
                    << qPrintable(skin + rack);
        }
    }
}

TEST_F(SkinRackKeysTest, MicMenuSwitchesTheRackOnScreen) {
    ControlPushButton shared(ConfigKey("[Skin]", "show_microphones"));
    ControlPushButton own(ConfigKey("[AndyVideo]", "show_microphones"));
    const ConfigKey skinKey("[Config]", "ResizableSkin");
    QAction action;
    action.setCheckable(true);
    VisibilityControlConnection connection(&action, &action, shared.getKey(), config());

    config()->set(skinKey, ConfigValue(QStringLiteral("AndyVideo")));
    connection.slotReconnectControl();
    action.trigger();
    EXPECT_EQ(1.0, own.get());
    EXPECT_EQ(0.0, shared.get());

    // skin change: the menu shows and switches the rack of the other skin
    connection.slotClearControl();
    config()->set(skinKey, ConfigValue(QStringLiteral("LateNight")));
    connection.slotReconnectControl();
    EXPECT_FALSE(action.isChecked());
    action.trigger();
    EXPECT_EQ(1.0, shared.get());
    EXPECT_EQ(1.0, own.get());
}
