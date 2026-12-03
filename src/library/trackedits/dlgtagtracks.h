#pragma once

#include <QDialog>
#include <QStringList>
#include <optional>

#include "library/trackedits/tagedit.h"

class QLabel;
class QLineEdit;

namespace mixxx::trackedits {

/// andy-custom CP152: the Ctrl+T tag box (Andy, TAG_IN_MIXXX_PLAN 2026-12-03).
///
/// - The cursor starts in the tag field, which starts EMPTY: what is typed is added.
///   "-tag" removes; after a "-" the suggestions are the selected songs' own tags.
/// - Suggestions from search_tags.txt (popup; Enter / Tab / Right take one and add ", ").
/// - A tag not in the list is accepted but shown orange, with "did you mean ...?"
///   (click it to take the suggestion).
/// - Alt+0..9 = hand energy (77777 high energy), Alt+S/A/B/C/D = today's rating
///   (AAA261203); the same key again clears it. Unset = unchanged.
/// - Below: the songs' own tags (machine 🦞 tags hidden); several songs: each with how
///   many of them carry it.
class DlgTagTracks : public QDialog {
  public:
    /// comments: the current COMMENT of each selected song.
    DlgTagTracks(QWidget* pParent,
            const QString& subject,
            const QStringList& comments,
            const QStringList& tagList);

    /// The edit after OK (list spellings, machine tags dropped); empty if nothing set.
    TagEdit edit() const;

    QLineEdit* tagField() const {
        return m_pTagField;
    }
    QString rate() const {
        return m_rate;
    }
    QString energy() const {
        return m_energy;
    }
    void setRate(const QString& rate);
    void setEnergy(const QString& energy);
    /// The warning line as shown (rich text), for tests.
    QString warningText() const;

    /// Runs the dialog; nullopt if cancelled or nothing entered.
    static std::optional<TagEdit> ask(QWidget* pParent,
            const QString& subject,
            const QStringList& comments,
            const QStringList& tagList);

  private:
    void updateWarnings();
    void updateRateEnergyLabels();
    void takeSuggestion(const QString& link);

    const QStringList m_tagList;
    QStringList m_ownTags; // union of the selected songs' hand tags
    QLineEdit* m_pTagField;
    QLabel* m_pWarning;
    QLabel* m_pRateLabel;
    QLabel* m_pEnergyLabel;
    QString m_rate;
    QString m_energy;
};

} // namespace mixxx::trackedits
