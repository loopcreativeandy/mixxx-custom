#include "library/stemretire.h"

#include <QDateTime>
#include <QDir>
#include <QFileInfo>
#include <QHash>
#include <QSqlError>
#include <QSqlQuery>
#include <algorithm>
#include <cmath>

#include "library/stempairfollower.h"
#include "util/logger.h"

namespace mixxx::stemretire {

namespace {

const Logger kLogger("StemRetire");

/// Two analyses of the same song land a hundredth apart (77.84 vs 77.83) -
/// that is not a different BPM (Andy's analysis 2026-12-08 used 0.05 too).
constexpr double kSameBpmTolerance = 0.05;

/// Same cue type at the same place (labels and colours may differ).
bool samePlace(const stemoriginal::HotcueSlot& a,
        const stemoriginal::HotcueSlot& b,
        double toleranceSeconds) {
    if (!a.used || !b.used || a.type != b.type) {
        return false;
    }
    if (std::abs(a.startSeconds - b.startSeconds) > toleranceSeconds) {
        return false;
    }
    if ((a.endSeconds < 0) != (b.endSeconds < 0)) {
        return false;
    }
    return a.endSeconds < 0 || std::abs(a.endSeconds - b.endSeconds) <= toleranceSeconds;
}

QString folderAndFile(const QString& location) {
    const QFileInfo info(location);
    return info.dir().dirName() + QLatin1Char('/') + info.fileName();
}

QString normalizedDir(const QString& dir) {
    QString out = QDir::fromNativeSeparators(dir);
    while (out.endsWith(QLatin1Char('/')) && out.size() > 1) {
        out.chop(1);
    }
    return out;
}

bool isInside(const QString& path, const QString& dir) {
    return path.startsWith(dir + QLatin1Char('/'), Qt::CaseInsensitive) ||
            path.compare(dir, Qt::CaseInsensitive) == 0;
}

} // namespace

void planCues(RetirePlan* pPlan,
        const stemoriginal::HotcueBank& original,
        const stemoriginal::HotcueBank& keep,
        const stemoriginal::HotcueBank& retire,
        double originalBpm,
        double retireBpm,
        double toleranceSeconds) {
    if (originalBpm > 0 && retireBpm > 0 &&
            std::abs(originalBpm - retireBpm) > kSameBpmTolerance) {
        pPlan->conflicts.append(QStringLiteral("BPM: old stem %1, original %2")
                        .arg(retireBpm, 0, 'f', 2)
                        .arg(originalBpm, 0, 'f', 2));
    }
    for (int i = 0; i < stemoriginal::kSharedHotcueCount; ++i) {
        const auto& r = retire[i];
        if (!r.used) {
            continue;
        }
        // Where is this cue on the original? Its own slot first.
        int found = samePlace(r, original[i], toleranceSeconds) ? i : -1;
        for (int j = 0; found < 0 && j < stemoriginal::kSharedHotcueCount; ++j) {
            if (samePlace(r, original[j], toleranceSeconds)) {
                found = j;
            }
        }
        if (found >= 0) {
            const QString& have = original[found].label;
            if (r.label == have || r.label.isEmpty() || have.contains(r.label)) {
                continue; // nothing the original doesn't know
            }
            if (found == i && r.label.contains(have)) {
                pPlan->toOriginal.append(i); // a longer marker label: his newer edit
                continue;
            }
            pPlan->conflicts.append(QStringLiteral("label: old stem %1, original \"%2\"")
                            .arg(stempair::slotText(i, r), have));
            continue;
        }
        if (original[i].used) {
            pPlan->conflicts.append(QStringLiteral("old stem %1, original %2")
                            .arg(stempair::slotText(i, r),
                                    stempair::slotText(i, original[i])));
            continue;
        }
        if (keep[i].used && !samePlace(r, keep[i], toleranceSeconds)) {
            pPlan->conflicts.append(QStringLiteral("old stem %1, kept stem %2")
                            .arg(stempair::slotText(i, r), stempair::slotText(i, keep[i])));
            continue;
        }
        pPlan->toOriginal.append(i);
    }
    QStringList parts;
    parts << QStringLiteral("hide %1").arg(folderAndFile(pPlan->retireLocation));
    if (!pPlan->toOriginal.isEmpty()) {
        QStringList slotNumbers;
        for (int slot : std::as_const(pPlan->toOriginal)) {
            slotNumbers << QString::number(slot + 1);
        }
        parts << QStringLiteral("hotcue %1 to original + kept stem")
                         .arg(slotNumbers.join(QStringLiteral(", ")));
    }
    pPlan->line = QStringLiteral("%1: %2").arg(pPlan->label, parts.join(QStringLiteral("; ")));
    if (!pPlan->conflicts.isEmpty()) {
        pPlan->line = QStringLiteral("SKIPPED %1: %2")
                              .arg(pPlan->label, pPlan->conflicts.join(QStringLiteral("; ")));
    }
}

QList<RetirePlan> planRetirements(const QSqlDatabase& db) {
    const QList<stempair::Pair> pairs = stempair::loadPairs(db);
    QHash<TrackId, QList<stempair::Pair>> byOriginal;
    for (const auto& pair : pairs) {
        byOriginal[pair.original.id].append(pair);
    }
    QHash<TrackId, QDateTime> added;
    {
        QSqlQuery query(db);
        if (!query.exec(QStringLiteral("SELECT id, datetime_added FROM library"))) {
            kLogger.warning() << "could not read the library:" << query.lastError().text();
            return {};
        }
        while (query.next()) {
            added.insert(TrackId(query.value(0)), query.value(1).toDateTime());
        }
    }
    const auto banks = stempair::loadHotcueBanks(db);
    QList<RetirePlan> plans;
    for (auto it = byOriginal.cbegin(); it != byOriginal.cend(); ++it) {
        if (it->size() < 2) {
            continue;
        }
        // The newest stem stays (the newer tool's stems came later).
        const auto newest = std::max_element(it->cbegin(),
                it->cend(),
                [&added](const stempair::Pair& a, const stempair::Pair& b) {
                    const QDateTime ta = added.value(a.stem.id);
                    const QDateTime tb = added.value(b.stem.id);
                    if (ta != tb) {
                        return ta < tb;
                    }
                    return a.stem.id.toVariant().toInt() < b.stem.id.toVariant().toInt();
                });
        const stempair::Pair& keep = *newest;
        for (const auto& pair : *it) {
            if (pair.stem.id == keep.stem.id) {
                continue;
            }
            RetirePlan plan;
            plan.original = pair.original.id;
            plan.keep = keep.stem.id;
            plan.retire = pair.stem.id;
            plan.label = pair.original.label;
            plan.keepLocation = keep.stem.location;
            plan.retireLocation = pair.stem.location;
            planCues(&plan,
                    banks.value(pair.original.id),
                    banks.value(keep.stem.id),
                    banks.value(pair.stem.id),
                    pair.original.bpm,
                    pair.stem.bpm,
                    stempair::kLinkToleranceSeconds);
            plans.append(plan);
        }
    }
    std::sort(plans.begin(), plans.end(), [](const RetirePlan& a, const RetirePlan& b) {
        if (a.ready() != b.ready()) {
            return a.ready();
        }
        return a.label.compare(b.label, Qt::CaseInsensitive) < 0;
    });
    return plans;
}

QString archivePathFor(const QString& location,
        const QStringList& libraryDirs,
        QString* pError) {
    const QString file = QDir::fromNativeSeparators(location);
    QString root;
    for (const auto& dir : libraryDirs) {
        const QString d = normalizedDir(dir);
        if (isInside(file, d) && d.size() > root.size()) {
            root = d;
        }
    }
    if (root.isEmpty()) {
        if (pError) {
            *pError = QStringLiteral("not inside a library folder");
        }
        return {};
    }
    const QFileInfo rootInfo(root);
    const QString archiveRoot = normalizedDir(rootInfo.dir().path()) +
            QStringLiteral("/retiredStems/") + rootInfo.fileName();
    for (const auto& dir : libraryDirs) {
        if (isInside(archiveRoot, normalizedDir(dir))) {
            if (pError) {
                *pError = QStringLiteral("the archive %1 would be inside the library folder %2")
                                  .arg(archiveRoot, dir);
            }
            return {};
        }
    }
    return archiveRoot + file.mid(root.size());
}

} // namespace mixxx::stemretire
