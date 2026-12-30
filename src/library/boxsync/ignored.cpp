#include "library/boxsync/ignored.h"

#include <QJsonArray>
#include <algorithm>

namespace {

/// The key of a box file in `map`. Under an old place of it: moved to the new one.
template<typename T>
bool findFile(QMap<QString, T>* pMap, const QJsonObject& file) {
    const QString relpath = file.value(QStringLiteral("relpath")).toString();
    if (pMap->contains(relpath)) {
        return true;
    }
    const auto oldPaths = file.value(QStringLiteral("old_paths")).toArray();
    for (const auto& oldPath : oldPaths) {
        const auto it = pMap->constFind(oldPath.toString());
        if (it != pMap->constEnd()) {
            const T value = it.value();
            pMap->erase(it);
            pMap->insert(relpath, value);
            return true;
        }
    }
    return false;
}

} // namespace

namespace boxsync {

void IgnoreList::read(const QJsonObject& state) {
    m_ignored.clear();
    m_offerAgain.clear();
    m_asked.clear();
    const QJsonObject ignored = state.value(QStringLiteral("ignored")).toObject();
    for (auto it = ignored.constBegin(); it != ignored.constEnd(); ++it) {
        const QJsonObject file = it.value().toObject();
        m_ignored.insert(it.key(),
                IgnoredFile{it.key(),
                        file.value(QStringLiteral("name")).toString(),
                        file.value(QStringLiteral("size")).toInteger(),
                        file.value(QStringLiteral("rev")).toInteger()});
    }
    const QJsonObject offerAgain = state.value(QStringLiteral("offer_again")).toObject();
    for (auto it = offerAgain.constBegin(); it != offerAgain.constEnd(); ++it) {
        m_offerAgain.insert(it.key(), it.value().toInteger());
    }
}

void IgnoreList::write(QJsonObject* pState) const {
    QJsonObject ignored;
    for (auto it = m_ignored.constBegin(); it != m_ignored.constEnd(); ++it) {
        ignored.insert(it.key(),
                QJsonObject{{QStringLiteral("name"), it->name},
                        {QStringLiteral("size"), it->size},
                        {QStringLiteral("rev"), it->rev}});
    }
    pState->insert(QStringLiteral("ignored"), ignored);
    QJsonObject offerAgain;
    for (auto it = m_offerAgain.constBegin(); it != m_offerAgain.constEnd(); ++it) {
        offerAgain.insert(it.key(), it.value());
    }
    pState->insert(QStringLiteral("offer_again"), offerAgain);
}

void IgnoreList::add(const IgnoredFile& file) {
    m_ignored.insert(file.relpath, file);
    m_offerAgain.remove(file.relpath);
}

void IgnoreList::offerAgain(const QString& relpath) {
    const auto it = m_ignored.constFind(relpath);
    if (it == m_ignored.constEnd()) {
        return;
    }
    m_offerAgain.insert(relpath, it->rev);
    m_ignored.erase(it);
}

void IgnoreList::arrived(const QString& relpath) {
    m_offerAgain.remove(relpath);
}

bool IgnoreList::isIgnored(const QJsonObject& file) {
    const bool found = findFile(&m_ignored, file);
    if (found) {
        const QString relpath = file.value(QStringLiteral("relpath")).toString();
        m_ignored[relpath].relpath = relpath;
    }
    return found;
}

bool IgnoreList::isWantedAgain(const QJsonObject& file) {
    return findFile(&m_offerAgain, file);
}

qint64 IgnoreList::fetchSince(qint64 lastRev) {
    m_asked = m_offerAgain;
    qint64 since = lastRev;
    for (const qint64 rev : std::as_const(m_asked)) {
        since = std::min(since, std::max<qint64>(rev - 1, 0));
    }
    return since;
}

void IgnoreList::dropReread(QList<QJsonObject>* pSongs, qint64 lastRev) {
    if (m_asked.isEmpty()) {
        return;
    }
    pSongs->removeIf([this, lastRev](const QJsonObject& song) {
        bool wanted = false;
        const auto files = song.value(QStringLiteral("files")).toArray();
        for (const auto& value : files) {
            const QJsonObject file = value.toObject();
            if (isWantedAgain(file)) {
                wanted = true;
                m_asked.remove(file.value(QStringLiteral("relpath")).toString());
                const auto oldPaths = file.value(QStringLiteral("old_paths")).toArray();
                for (const auto& oldPath : oldPaths) {
                    m_asked.remove(oldPath.toString());
                }
            }
        }
        return !wanted && newestRevOf(song) <= lastRev;
    });
    for (auto it = m_asked.constBegin(); it != m_asked.constEnd(); ++it) {
        m_offerAgain.remove(it.key());
    }
    m_asked.clear();
}

qint64 newestRevOf(const QJsonObject& song) {
    qint64 rev = song.value(QStringLiteral("rev")).toInteger();
    const auto files = song.value(QStringLiteral("files")).toArray();
    for (const auto& file : files) {
        rev = std::max(rev, file.toObject().value(QStringLiteral("rev")).toInteger());
    }
    return rev;
}

} // namespace boxsync
