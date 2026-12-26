#include "recording/maindeck.h"

#include <algorithm>

namespace maindeck {

namespace {
constexpr double kLowWeight = 0.5;
constexpr double kMidWeight = 0.3;
constexpr double kHighWeight = 0.2;

double clampBand(double gain) {
    return std::clamp(gain, 0.0, 1.0);
}
} // namespace

double bandWeightedGain(double low, double mid, double high) {
    return kLowWeight * clampBand(low) + kMidWeight * clampBand(mid) +
            kHighWeight * clampBand(high);
}

void Tracker::tick(const QList<Level>& levels, qint64 tickStartMillis, qint64 nowMillis) {
    // The same song on two decks counts with its louder one.
    QHash<int, double> gainByKey;
    double maxGain = 0.0;
    for (const Level& level : levels) {
        if (level.gain <= 0.0) {
            continue;
        }
        gainByKey[level.key] = std::max(gainByKey.value(level.key, 0.0), level.gain);
        maxGain = std::max(maxGain, level.gain);
    }
    for (auto it = m_candidateSince.begin(); it != m_candidateSince.end();) {
        if (gainByKey.value(it.key(), 0.0) < maxGain * kTieRatio || maxGain <= 0.0) {
            it = m_candidateSince.erase(it);
        } else {
            ++it;
        }
    }
    if (maxGain <= 0.0) {
        return;
    }
    for (auto it = gainByKey.cbegin(); it != gainByKey.cend(); ++it) {
        if (it.value() < maxGain * kTieRatio) {
            continue;
        }
        if (!m_candidateSince.contains(it.key())) {
            m_candidateSince.insert(it.key(), tickStartMillis);
        }
        const qint64 since = m_candidateSince.value(it.key());
        if (nowMillis - since >= kHoldMillis && !m_mainSince.contains(it.key())) {
            m_mainSince.insert(it.key(), since);
        }
    }
}

qint64 Tracker::mainSince(int key) const {
    return m_mainSince.value(key, -1);
}

void Tracker::clear() {
    m_candidateSince.clear();
    m_mainSince.clear();
}

} // namespace maindeck
