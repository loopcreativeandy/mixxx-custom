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
        int empty = 0;
    };

    static QDomElement load(const QString& path) {
        QFile file(path);
        EXPECT_TRUE(file.open(QIODevice::ReadOnly)) << qPrintable(path);
        QDomDocument doc;
        EXPECT_TRUE(doc.setContent(&file)) << qPrintable(path);
        return doc.documentElement();
    }

    // Walks a skin like LegacySkinParser: templates are followed with the
    // variables that are set at that place.
    void walk(const QDomElement& parent, SkinContext* pContext, Keys* pKeys) {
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
                    pKeys->empty++;
                }
                pKeys->used.insert(key);
            } else if (name == QStringLiteral("Template")) {
                QString path = e.attribute(QStringLiteral("src"));
                if (!path.startsWith(QStringLiteral("skins:"))) {
                    continue;
                }
                SkinContext child(pContext);
                child.updateVariables(e);
                walk(load(m_skins.filePath(path.mid(6))), &child, pKeys);
            } else {
                walk(e, pContext, pKeys);
            }
        }
    }

    Keys keysOf(const QString& skin) {
        Keys keys;
        SkinContext context(config(), m_skins.filePath(skin));
        walk(load(m_skins.filePath(skin + QStringLiteral("/skin.xml"))), &context, &keys);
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

TEST_F(SkinRackKeysTest, LateNightKeepsTheStockSettings) {
    for (const QString& skin : {QStringLiteral("LateNight"),
                 QStringLiteral("LateNight (64 Samplers)")}) {
        const Keys keys = keysOf(skin);
        for (const QString& rack : kRacks) {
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
