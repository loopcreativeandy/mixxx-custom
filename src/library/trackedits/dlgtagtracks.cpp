#include "library/trackedits/dlgtagtracks.h"

#include <QDialogButtonBox>
#include <QKeySequence>
#include <QLabel>
#include <QLineEdit>
#include <QPushButton>
#include <QRegularExpression>
#include <QShortcut>
#include <QUrl>
#include <QVBoxLayout>

#include "library/trackedits/trackeditlog.h"

namespace mixxx::trackedits {

namespace {

const QString kWarningColor = QStringLiteral("#e07000"); // orange: warn, never block
const char* const kEnergyNames[] = {"ambient",
        "noBeat",
        "withPulse",
        "low energy",
        "low-mid energy",
        "midlevel energy",
        "raised energy",
        "high energy",
        "peak",
        "party"};

QString ownSpelling(const QString& tag, const QStringList& ownTags) {
    for (const QString& own : ownTags) {
        if (own.compare(tag, Qt::CaseInsensitive) == 0) {
            return own;
        }
    }
    return {};
}

} // namespace

DlgTagTracks::DlgTagTracks(QWidget* pParent,
        const QString& subject,
        const QStringList& comments,
        const QStringList& tagList)
        : QDialog(pParent),
          m_tagList(tagList) {
    setWindowTitle(tr("Tag"));
    setMinimumWidth(560);
    auto* pLayout = new QVBoxLayout(this);

    auto* pSubject = new QLabel(subject.toHtmlEscaped(), this);
    pSubject->setTextFormat(Qt::RichText);
    pSubject->setText(QStringLiteral("<b>%1</b>").arg(subject.toHtmlEscaped()));
    pSubject->setWordWrap(true);
    pLayout->addWidget(pSubject);

    const QList<QPair<QString, int>> counts = handTagCounts(comments);
    for (const auto& entry : counts) {
        m_ownTags.append(entry.first);
    }

    m_pTagField = new QLineEdit(this);
    m_pTagField->setPlaceholderText(tr("add: Pop, Chill   remove: -Sad"));
    pLayout->addWidget(m_pTagField);

    m_pWarning = new QLabel(this);
    m_pWarning->setTextFormat(Qt::RichText);
    m_pWarning->setWordWrap(true);
    m_pWarning->setStyleSheet(QStringLiteral("color: %1;").arg(kWarningColor));
    m_pWarning->setTextInteractionFlags(Qt::LinksAccessibleByMouse);
    m_pWarning->hide();
    connect(m_pWarning, &QLabel::linkActivated, this, &DlgTagTracks::takeSuggestion);
    pLayout->addWidget(m_pWarning);

    m_pRateLabel = new QLabel(this);
    m_pEnergyLabel = new QLabel(this);
    pLayout->addWidget(m_pRateLabel);
    pLayout->addWidget(m_pEnergyLabel);

    auto* pOwnTitle = new QLabel(comments.size() > 1
                    ? tr("Tags on these %1 songs:").arg(comments.size())
                    : tr("Tags on this song:"),
            this);
    pLayout->addWidget(pOwnTitle);
    QStringList ownText;
    for (const auto& entry : counts) {
        ownText << (comments.size() > 1 ? QStringLiteral("%1 %2/%3")
                                                  .arg(entry.first)
                                                  .arg(entry.second)
                                                  .arg(comments.size())
                                        : entry.first);
    }
    auto* pOwnTags = new QLabel(ownText.isEmpty() ? tr("(none)") : ownText.join(QStringLiteral(", ")),
            this);
    pOwnTags->setWordWrap(true);
    pOwnTags->setTextInteractionFlags(Qt::TextSelectableByMouse);
    pLayout->addWidget(pOwnTags);

    auto* pButtons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, this);
    pButtons->button(QDialogButtonBox::Ok)->setText(tr("Save"));
    pButtons->button(QDialogButtonBox::Ok)->setDefault(true);
    connect(pButtons, &QDialogButtonBox::accepted, this, &QDialog::accept);
    connect(pButtons, &QDialogButtonBox::rejected, this, &QDialog::reject);
    pLayout->addWidget(pButtons);

    attachTagCompleter(m_pTagField, m_tagList, m_ownTags);
    connect(m_pTagField, &QLineEdit::textChanged, this, &DlgTagTracks::updateWarnings);

    // Alt, not Ctrl: Ctrl+A / Ctrl+C keep their text-editing meaning in the field
    // (Andy 08:21). Top-row digits only (numpad Alt+digits are Windows Alt codes);
    // CP207 (Andy: Alt and AltGr always do the same): AltGr arrives as Ctrl+Alt on
    // Windows, so every key also gets a Ctrl+Alt shortcut (AltGr+7..0 no longer type { [ ] } here).
    const QList<Qt::KeyboardModifiers> altMods = {
            Qt::AltModifier, Qt::ControlModifier | Qt::AltModifier};
    for (int digit = 0; digit <= 9; ++digit) {
        for (const auto& mods : altMods) {
            auto* pShortcut = new QShortcut(
                    QKeySequence(mods | static_cast<Qt::Key>(Qt::Key_0 + digit)), this);
            connect(pShortcut, &QShortcut::activated, this, [this, digit] {
                const QString value = QString::number(digit);
                setEnergy(m_energy == value ? QString() : value);
            });
        }
    }
    const QList<QPair<Qt::Key, QString>> tiers = {{Qt::Key_S, QStringLiteral("S")},
            {Qt::Key_A, QStringLiteral("A")},
            {Qt::Key_B, QStringLiteral("B")},
            {Qt::Key_C, QStringLiteral("C")},
            {Qt::Key_D, QStringLiteral("D")}};
    for (const auto& tier : tiers) {
        for (const auto& mods : altMods) {
            auto* pShortcut = new QShortcut(
                    QKeySequence(mods | tier.first), this);
            const QString letter = tier.second;
            connect(pShortcut, &QShortcut::activated, this, [this, letter] {
                setRate(m_rate == letter ? QString() : letter);
            });
        }
    }
    updateRateEnergyLabels();
    m_pTagField->setFocus();
}

void DlgTagTracks::setRate(const QString& rate) {
    m_rate = rate;
    updateRateEnergyLabels();
}

void DlgTagTracks::setEnergy(const QString& energy) {
    m_energy = energy;
    updateRateEnergyLabels();
}

void DlgTagTracks::updateRateEnergyLabels() {
    const QString date = QDate::currentDate().toString(QStringLiteral("yyMMdd"));
    m_pRateLabel->setText(m_rate.isEmpty()
                    ? tr("Rating: unchanged   (Alt+S / A / B / C / D)")
                    : tr("Rating: %1   (same key again = unchanged)")
                              .arg(m_rate.repeated(3) + date));
    m_pEnergyLabel->setText(m_energy.isEmpty()
                    ? tr("Energy: unchanged   (Alt+0 ... 9)")
                    : tr("Energy: %1 %2   (same key again = unchanged)")
                              .arg(m_energy.repeated(5),
                                      QString::fromLatin1(
                                              kEnergyNames[m_energy.toInt()])));
}

QString DlgTagTracks::warningText() const {
    return m_pWarning->isHidden() ? QString() : m_pWarning->text();
}

void DlgTagTracks::updateWarnings() {
    QStringList add;
    QStringList remove;
    parseTagText(m_pTagField->text(), &add, &remove);
    QStringList lines;
    for (const QString& tag : std::as_const(add)) {
        if (isMachineField(tag)) {
            lines << tr("%1: machine tags can't be set here").arg(tag.toHtmlEscaped());
            continue;
        }
        if (isKnownTag(tag, m_tagList) || !ownSpelling(tag, m_ownTags).isEmpty()) {
            continue;
        }
        const QString suggestion = didYouMean(tag, m_tagList);
        if (suggestion.isEmpty()) {
            lines << tr("%1: new tag, not in your list").arg(tag.toHtmlEscaped());
        } else {
            const QString link = QStringLiteral("fix:") +
                    QString::fromLatin1(QUrl::toPercentEncoding(tag)) + QChar('|') +
                    QString::fromLatin1(QUrl::toPercentEncoding(suggestion));
            lines << tr("%1: not in your list - did you mean %2?")
                             .arg(tag.toHtmlEscaped(),
                                     QStringLiteral("<a href=\"%1\">%2</a>")
                                             .arg(link, suggestion.toHtmlEscaped()));
        }
    }
    for (const QString& tag : std::as_const(remove)) {
        if (ownSpelling(tag, m_ownTags).isEmpty()) {
            lines << tr("-%1: none of the selected songs has it").arg(tag.toHtmlEscaped());
        }
    }
    m_pWarning->setText(lines.join(QStringLiteral("<br>")));
    m_pWarning->setVisible(!lines.isEmpty());
    // the whole field turns orange while something in it is not a known tag
    m_pTagField->setStyleSheet(lines.isEmpty()
                    ? QString()
                    : QStringLiteral("QLineEdit { color: %1; }").arg(kWarningColor));
}

void DlgTagTracks::takeSuggestion(const QString& link) {
    if (!link.startsWith(QStringLiteral("fix:"))) {
        return;
    }
    const QStringList parts = link.mid(4).split(QChar('|'));
    if (parts.size() != 2) {
        return;
    }
    const QString typo = QUrl::fromPercentEncoding(parts.at(0).toLatin1());
    const QString suggestion = QUrl::fromPercentEncoding(parts.at(1).toLatin1());
    QStringList entries = m_pTagField->text().split(QChar(','));
    for (QString& entry : entries) {
        if (entry.simplified() == typo) {
            int lead = 0;
            while (lead < entry.size() && entry.at(lead).isSpace()) {
                ++lead;
            }
            entry = entry.left(lead) + suggestion;
        }
    }
    m_pTagField->setText(entries.join(QChar(',')));
    m_pTagField->setFocus();
    m_pTagField->end(false);
}

TagEdit DlgTagTracks::edit() const {
    TagEdit result;
    QStringList add;
    QStringList remove;
    parseTagText(m_pTagField->text(), &add, &remove);
    for (const QString& tag : std::as_const(add)) {
        if (isMachineField(tag)) {
            continue;
        }
        // the list's spelling ("pop" -> "Pop!"), else the song's own, else as typed
        QString spelled = canonicalTag(tag, m_tagList);
        if (!isKnownTag(tag, m_tagList)) {
            const QString own = ownSpelling(tag, m_ownTags);
            spelled = own.isEmpty() ? tag : own;
        }
        if (!result.add.contains(spelled)) {
            result.add.append(spelled);
        }
    }
    for (const QString& tag : std::as_const(remove)) {
        if (isMachineField(tag)) {
            continue;
        }
        // the box removes exact fields: send the song's own spelling
        const QString own = ownSpelling(tag, m_ownTags);
        const QString spelled = own.isEmpty() ? canonicalTag(tag, m_tagList) : own;
        if (!result.remove.contains(spelled)) {
            result.remove.append(spelled);
        }
    }
    result.rate = m_rate;
    result.energy = m_energy;
    return result;
}

std::optional<TagEdit> DlgTagTracks::ask(QWidget* pParent,
        const QString& subject,
        const QStringList& comments,
        const QStringList& tagList) {
    DlgTagTracks dialog(pParent, subject, comments, tagList);
    if (dialog.exec() != QDialog::Accepted) {
        return std::nullopt;
    }
    const TagEdit result = dialog.edit();
    if (result.isEmpty()) {
        return std::nullopt;
    }
    return result;
}

} // namespace mixxx::trackedits
