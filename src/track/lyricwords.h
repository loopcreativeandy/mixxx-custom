#pragma once

#include <QString>
#include <memory>
#include <vector>

/// When each word of the lyrics is sung (andy-custom, CP242). Shown at the edge of
/// the waveform. Only in memory: it comes from lyrics.sqlite each time a song is loaded.
struct LyricWord {
    /// Seconds in this very file, as Mixxx counts them.
    double startSeconds = 0.0;
    double endSeconds = 0.0;
    /// Words with the same number share a band.
    int phrase = 0;
    QString text;
};

struct LyricWords {
    /// Sorted by start, no word lasts longer than until the next one.
    std::vector<LyricWord> words;
    /// The text comes from speech recognition and may hold wrong words.
    bool heard = false;
};

typedef std::shared_ptr<const LyricWords> LyricWordsPointer;
