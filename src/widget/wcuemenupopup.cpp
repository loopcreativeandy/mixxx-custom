#include "widget/wcuemenupopup.h"

#include <QHBoxLayout>
#include <QVBoxLayout>

#include "control/controlobject.h"
#include "moc_wcuemenupopup.cpp"
#include "preferences/cuecolorprofile.h"
#include "track/antiloop.h"
#include "track/bargrid.h"
#include "track/track.h"

void CueTypePushButton::mousePressEvent(QMouseEvent* e) {
    if (e->type() == QEvent::MouseButtonPress && e->button() == Qt::RightButton) {
        emit rightClicked();
        return;
    }
    QPushButton::mousePressEvent(e);
}

WCueMenuPopup::WCueMenuPopup(UserSettingsPointer pConfig, QWidget* parent)
        : QWidget(parent),
          m_colorPaletteSettings(ColorPaletteSettings(pConfig)),
          m_pBeatLoopSize(ControlFlag::AllowMissingOrInvalid),
          m_pPlayPos(ControlFlag::AllowMissingOrInvalid),
          m_pTrackSample(ControlFlag::AllowMissingOrInvalid),
          m_pQuantizeEnabled(ControlFlag::AllowMissingOrInvalid) {
    m_pAndyConfig = pConfig; // andy-custom CP146
    QWidget::hide();
    setWindowFlags(Qt::Popup);
    setAttribute(Qt::WA_StyledBackground);
    setObjectName("WCueMenuPopup");

    m_pCueNumber = std::make_unique<QLabel>(this);
    m_pCueNumber->setToolTip(tr("Cue number"));
    m_pCueNumber->setObjectName("CueNumberLabel");
    m_pCueNumber->setAlignment(Qt::AlignLeft);

    m_pCuePosition = std::make_unique<QLabel>(this);
    m_pCuePosition->setToolTip(tr("Cue position"));
    m_pCuePosition->setObjectName("CuePositionLabel");
    m_pCuePosition->setAlignment(Qt::AlignRight);

    m_pEditLabel = std::make_unique<QLineEdit>(this);
    m_pEditLabel->setToolTip(tr("Edit cue label"));
    m_pEditLabel->setObjectName("CueLabelEdit");
    m_pEditLabel->setPlaceholderText(tr("Label..."));
    connect(m_pEditLabel.get(), &QLineEdit::textEdited, this, &WCueMenuPopup::slotEditLabel);
    connect(m_pEditLabel.get(), &QLineEdit::returnPressed, this, &WCueMenuPopup::hide);

    m_pColorPicker =
            std::make_unique<WColorPicker>(WColorPicker::Option::NoOptions,
                    m_colorPaletteSettings.getHotcueColorPalette(),
                    this);
    m_pColorPicker->setObjectName("CueColorPicker");
    connect(m_pColorPicker.get(),
            &WColorPicker::colorPicked,
            this,
            &WCueMenuPopup::slotChangeCueColor);

    m_pDeleteCue = std::make_unique<QPushButton>("", this);
    m_pDeleteCue->setToolTip(tr("Delete this cue"));
    m_pDeleteCue->setObjectName("CueDeleteButton");
    connect(m_pDeleteCue.get(), &QPushButton::clicked, this, &WCueMenuPopup::slotDeleteCue);

    m_pSavedLoopCue = std::make_unique<CueTypePushButton>(this);
    m_pSavedLoopCue->setToolTip(
            tr("Toggle this cue type between normal cue and saved loop") +
            "\n\n" +
            tr("Left-click: Use the old size or the current beatloop size as the loop size") +
            "\n" +
            tr("Right-click: Use the current play position as loop end if it is after the cue"));
    m_pSavedLoopCue->setObjectName("CueSavedLoopButton");
    m_pSavedLoopCue->setCheckable(true);
    connect(m_pSavedLoopCue.get(),
            &CueTypePushButton::clicked,
            this,
            &WCueMenuPopup::slotSavedLoopCueAuto);
    connect(m_pSavedLoopCue.get(),
            &CueTypePushButton::rightClicked,
            this,
            &WCueMenuPopup::slotSavedLoopCueManual);

    // andy-custom CP142: anti-loop toggle (only for saved loops)
    m_pAntiLoopCue = std::make_unique<QPushButton>(andyantiloop::kMarker, this);
    // CP146: small fixed button in the top row; before, the unstyled button
    // sat in the right column and stretched the delete + loop buttons.
    m_pAntiLoopCue->setFixedSize(30, 22);
    m_pAntiLoopCue->setToolTip(
            tr("Anti-loop: skip this section") + "\n\n" +
            tr("Turns this saved loop into an anti-loop. Press its hotcue pad "
               "to arm it (red with stripes): playback jumps from its start "
               "to its end. Press again to disarm (faint red, does nothing). "
               "Always off after loading the track."));
    m_pAntiLoopCue->setObjectName("CueAntiLoopButton");
    m_pAntiLoopCue->setCheckable(true);
    connect(m_pAntiLoopCue.get(),
            &QPushButton::clicked,
            this,
            &WCueMenuPopup::slotAntiLoopToggled);

    // andy-custom IDEA-29 step 3 / A4: marker toggles for plain hotcues
    // (label symbol + type colour; the pad still jumps there). Fast entry:
    // hotcue + letter (A4 type window), the letter is in each tooltip.
    using mixxx::bargrid::MarkerKind;
    const struct {
        MarkerKind kind;
        QString objectName;
        QString key;
        QString tooltip;
    } markerButtons[mixxx::bargrid::kMarkerKindCount] = {
            {MarkerKind::One,
                    QStringLiteral("CueOneMarkerButton"),
                    QString::fromUtf8("\xE2\x86\x93"), // M1: arrow down
                    tr("Downbeat marker: this hotcue is the 1 of a bar") + "\n\n" +
                            tr("As long as the hotcue exists it is a downbeat; moving it moves "
                               "it. It marks a bar only: the phrase count runs on through it. "
                               "Cyan; red when it is off the bar count (then the bars restart "
                               "here). Inside a loop it is that loop's downbeat: the loop's pad "
                               "starts there. Every phrase marker is a downbeat too; add it to "
                               "a marker that is NOT a phrase marker (⊘) to keep it on the bar.")},
            {MarkerKind::KeyChange,
                    QStringLiteral("CueKeyChangeMarkerButton"),
                    QStringLiteral("K"),
                    tr("Key-change marker: the key changes here") + "\n\n" +
                            tr("Shows the key-change warning for this song.")},
            {MarkerKind::TempoChange,
                    QStringLiteral("CueTempoChangeMarkerButton"),
                    QStringLiteral("T"),
                    tr("Tempo-change marker: the tempo changes here") + "\n\n" +
                            tr("Shows the tempo-change warning for this song.")},
            {MarkerKind::Start,
                    QStringLiteral("CueStartMarkerButton"),
                    QStringLiteral("S"),
                    tr("Start marker: the song starts here (past the intro)") + "\n\n" +
                            tr("A phrase marker (ONE) unless ⊘ is set.")},
            {MarkerKind::Chorus,
                    QStringLiteral("CueChorusMarkerButton"),
                    QStringLiteral("C"),
                    tr("Chorus marker") + "\n\n" +
                            tr("A phrase marker (ONE) unless ⊘ is set - no need to set the ONE too.")},
            {MarkerKind::Phrase,
                    QStringLiteral("CuePhraseMarkerButton"),
                    QStringLiteral("1"), // M1 (P still works)
                    tr("ONE marker: a phrase starts here") + "\n\n" +
                            tr("Also a downbeat. The phrase lines count from here; red when it "
                               "is off the bar count or not whole 4-bar phrases after the "
                               "previous phrase marker. Every type except key, tempo and "
                               "alert is a phrase marker too, unless ⊘ is set.")},
            {MarkerKind::Drop,
                    QStringLiteral("CueDropMarkerButton"),
                    QStringLiteral("D"),
                    tr("Drop marker") + "\n\n" +
                            tr("A phrase marker (ONE) unless ⊘ is set.")},
            {MarkerKind::VocalStart,
                    QStringLiteral("CueVocalStartMarkerButton"),
                    QStringLiteral("V"),
                    tr("Vocal start marker: the vocals start here") + "\n\n" +
                            tr("A phrase marker (ONE) unless ⊘ is set; its colour wins over the ONE.")},
            {MarkerKind::Alert,
                    QStringLiteral("CueAlertMarkerButton"),
                    QStringLiteral("W"),
                    tr("Alert marker: something weird happens here")},
            {MarkerKind::EnergyUp,
                    QStringLiteral("CueEnergyUpMarkerButton"),
                    QString::fromUtf8("\xE2\x86\x91"), // arrow up
                    tr("Energy up: things come in here") + "\n\n" +
                            tr("A good point to bring this song in (and leave the other one). "
                               "A phrase marker (ONE) unless ⊘ is set.")},
            {MarkerKind::EnergyDown,
                    QStringLiteral("CueEnergyDownMarkerButton"),
                    QString::fromUtf8("\xE2\x86\x92"), // arrow right
                    tr("Energy down: the energy drops here") + "\n\n" +
                            tr("A good point to mix into the next song from here. "
                               "A phrase marker (ONE) unless ⊘ is set.")},
            {MarkerKind::NoPhrase,
                    QStringLiteral("CueNoPhraseMarkerButton"),
                    QStringLiteral("N"),
                    tr("Not a phrase marker") + "\n\n" +
                            tr("Chorus, start, drop, voice and energy markers are phrase "
                               "markers by default (red off the phrase). With this the marker "
                               "stays where it is: never red, the phrase count runs on. Add "
                               "the downbeat (↓) to keep it on the bar.")},
    };
    for (int i = 0; i < mixxx::bargrid::kMarkerKindCount; ++i) {
        const auto kind = markerButtons[i].kind;
        DEBUG_ASSERT(static_cast<int>(kind) == i + 1);
        auto& pButton = m_pMarkerButtons[i];
        pButton = std::make_unique<QPushButton>(mixxx::bargrid::markerOf(kind), this);
        pButton->setFixedSize(26, 22);
        pButton->setToolTip(mixxx::bargrid::markerName(kind) + QStringLiteral(" (") +
                tr("hotcue + %1").arg(markerButtons[i].key) + QStringLiteral(")\n\n") +
                markerButtons[i].tooltip);
        pButton->setObjectName(markerButtons[i].objectName);
        pButton->setCheckable(true);
        // The type colour as a thin underline, so the menu shows what it will look like.
        const auto color = mixxx::bargrid::markerColor(kind);
        if (color) {
            pButton->setStyleSheet(QStringLiteral("QPushButton { border-bottom: 3px solid %1; }")
                            .arg(mixxx::RgbColor::toQColor(*color).name()));
        }
        connect(pButton.get(), &QPushButton::clicked, this, [this, kind]() {
            slotMarkerClicked(static_cast<int>(kind));
        });
    }

    // andy-custom A4: checked / unchecked (faded) for plain cues without a type.
    m_pCheckedCue = std::make_unique<QPushButton>(QString::fromUtf8("\xE2\x9C\x93"), this); // ✓
    m_pCheckedCue->setFixedSize(26, 22);
    m_pCheckedCue->setObjectName(QStringLiteral("CueCheckedButton"));
    m_pCheckedCue->setCheckable(true);
    m_pCheckedCue->setToolTip(tr("Checked (hotcue + Enter)") + "\n\n" +
            tr("An unchecked cue without a type is drawn faded. Setting a type "
               "checks it too."));
    connect(m_pCheckedCue.get(), &QPushButton::clicked, this, [this]() {
        VERIFY_OR_DEBUG_ASSERT(m_pCue != nullptr) {
            return;
        }
        mixxx::bargrid::setUnchecked(m_pCue.get(), !mixxx::bargrid::isUnchecked(*m_pCue));
        slotUpdate();
    });

    QHBoxLayout* pLabelLayout = new QHBoxLayout();
    pLabelLayout->addWidget(m_pCueNumber.get());
    pLabelLayout->addStretch(1);
    pLabelLayout->addWidget(m_pCuePosition.get());
    pLabelLayout->addWidget(m_pAntiLoopCue.get()); // andy-custom CP146
    // andy-custom IDEA-29 / A4: all marker types in their own row
    QHBoxLayout* pMarkerLayout = new QHBoxLayout();
    pMarkerLayout->setSpacing(2);
    // M1 (Andy 2026-12-09): the ones he uses most first. m_pMarkerButtons stays
    // indexed by MarkerKind; only the shown order differs.
    for (const MarkerKind kind : {MarkerKind::Phrase,
                 MarkerKind::One,
                 MarkerKind::EnergyUp,
                 MarkerKind::EnergyDown,
                 MarkerKind::Chorus,
                 MarkerKind::Start,
                 MarkerKind::Drop,
                 MarkerKind::VocalStart,
                 MarkerKind::NoPhrase,
                 MarkerKind::KeyChange,
                 MarkerKind::TempoChange,
                 MarkerKind::Alert}) {
        pMarkerLayout->addWidget(m_pMarkerButtons[static_cast<int>(kind) - 1].get());
    }
    pMarkerLayout->addSpacing(6);
    pMarkerLayout->addWidget(m_pCheckedCue.get());
    pMarkerLayout->addStretch(1);

    QVBoxLayout* pLeftLayout = new QVBoxLayout();
    pLeftLayout->addLayout(pLabelLayout);
    pLeftLayout->addLayout(pMarkerLayout);
    pLeftLayout->addWidget(m_pEditLabel.get());
    pLeftLayout->addWidget(m_pColorPicker.get());

    QVBoxLayout* pRightLayout = new QVBoxLayout();
    pRightLayout->addWidget(m_pDeleteCue.get());
    pRightLayout->addStretch(1);
    pRightLayout->addWidget(m_pSavedLoopCue.get());

    QHBoxLayout* pMainLayout = new QHBoxLayout();
    pMainLayout->addLayout(pLeftLayout);
    pMainLayout->addSpacing(5);
    pMainLayout->addLayout(pRightLayout);
    setLayout(pMainLayout);
    // we need to update the the layout here since the size is used to
    // calculate the positioning later
    layout()->update();
    layout()->activate();
}

void WCueMenuPopup::setTrackCueGroup(
        TrackPointer pTrack, const CuePointer& pCue, const QString& group) {
    if (!pTrack || !pCue) {
        return;
    }

    m_pTrack = pTrack;
    m_pCue = pCue;

    if (m_pBeatLoopSize.getKey().group != group) {
        m_pBeatLoopSize = PollingControlProxy(group, "beatloop_size");
    }

    if (m_pPlayPos.getKey().group != group) {
        m_pPlayPos = PollingControlProxy(group, "playposition");
    }

    if (m_pTrackSample.getKey().group != group) {
        m_pTrackSample = PollingControlProxy(group, "track_samples");
    }

    if (m_pQuantizeEnabled.getKey().group != group) {
        m_pQuantizeEnabled = PollingControlProxy(group, "quantize");
    }
    slotUpdate();
}

void WCueMenuPopup::slotUpdate() {
    if (m_pTrack && m_pCue) {
        int hotcueNumber = m_pCue->getHotCue();
        QString hotcueNumberText = "";
        if (hotcueNumber != Cue::kNoHotCue) {
            // Programmers count from 0, but DJs count from 1
            hotcueNumberText = QString(tr("Hotcue #%1")).arg(QString::number(hotcueNumber + 1));
        }
        m_pCueNumber->setText(hotcueNumberText);

        QString positionText = "";
        Cue::StartAndEndPositions pos = m_pCue->getStartAndEndPosition();
        if (pos.startPosition.isValid()) {
            double startPositionSeconds = pos.startPosition.value() / m_pTrack->getSampleRate();
            positionText = mixxx::Duration::formatTime(startPositionSeconds, mixxx::Duration::Precision::CENTISECONDS);
            if (pos.endPosition.isValid() && m_pCue->getType() != mixxx::CueType::HotCue) {
                double endPositionSeconds = pos.endPosition.value() / m_pTrack->getSampleRate();
                positionText = QString("%1 - %2").arg(
                    positionText,
                    mixxx::Duration::formatTime(endPositionSeconds, mixxx::Duration::Precision::CENTISECONDS)
                );
            }
        }
        m_pCuePosition->setText(positionText);

        // andy-custom CP142: the anti-loop marker is not part of the
        // editable label; the toggle button shows it instead.
        // IDEA-29: same for the ONE / key-change / tempo-change markers.
        m_pEditLabel->setText(mixxx::bargrid::withoutUncheckedMark(mixxx::bargrid::plainLabel(
                andyantiloop::plainLabel(m_pCue->getLabel()))));
        m_pColorPicker->setSelectedColor(m_pCue->getColor());
        m_pSavedLoopCue->setChecked(m_pCue->getType() == mixxx::CueType::Loop);
        // CP146: only saved loops can be anti-loops; hidden otherwise.
        m_pAntiLoopCue->setVisible(m_pCue->getType() == mixxx::CueType::Loop);
        m_pAntiLoopCue->setChecked(andyantiloop::isAntiLoop(*m_pCue));
        // IDEA-29: only plain hotcues can be markers.
        const bool plainHotcue = m_pCue->getType() == mixxx::CueType::HotCue;
        const auto currentKind = mixxx::bargrid::markerKindOf(m_pCue->getLabel());
        // A4: "checked" toggle for plain cues without a type.
        // AUTO MARKERS (CP181): also for an unchecked auto marker (✓ = confirm).
        m_pCheckedCue->setVisible(plainHotcue &&
                (currentKind == mixxx::bargrid::MarkerKind::None ||
                        mixxx::bargrid::isUnchecked(*m_pCue)));
        m_pCheckedCue->setChecked(!mixxx::bargrid::isUnchecked(*m_pCue));
        // N4: every type the cue has is lit (several at once).
        const auto kinds = mixxx::bargrid::markerKindsOf(m_pCue->getLabel());
        for (int i = 0; i < mixxx::bargrid::kMarkerKindCount; ++i) {
            m_pMarkerButtons[i]->setVisible(plainHotcue);
            m_pMarkerButtons[i]->setChecked(
                    kinds.contains(static_cast<mixxx::bargrid::MarkerKind>(i + 1)));
        }
    } else {
        m_pTrack.reset();
        m_pCue.reset();
        m_pCueNumber->setText(QString(""));
        m_pCuePosition->setText(QString(""));
        m_pEditLabel->setText(QString(""));
        m_pColorPicker->setSelectedColor(std::nullopt);
    }
}

void WCueMenuPopup::slotEditLabel() {
    VERIFY_OR_DEBUG_ASSERT(m_pCue != nullptr) {
        return;
    }
    const auto markerKinds = mixxx::bargrid::markerKindsOf(m_pCue->getLabel());
    if (andyantiloop::isAntiLoop(*m_pCue)) {
        m_pCue->setLabel(andyantiloop::markedLabel(m_pEditLabel->text().trimmed()));
    } else if (!markerKinds.isEmpty()) {
        // andy-custom IDEA-29 / N4: keep the marker symbol(s) in front.
        const QString marked = mixxx::bargrid::markedLabel(
                markerKinds, m_pEditLabel->text().trimmed());
        // AUTO MARKERS (CP181): an unchecked auto marker stays unchecked.
        m_pCue->setLabel(mixxx::bargrid::isUnchecked(*m_pCue)
                        ? mixxx::bargrid::uncheckedLabel(marked)
                        : marked);
    } else if (mixxx::bargrid::isUnchecked(*m_pCue)) {
        // andy-custom A4: keep the unchecked mark in front.
        m_pCue->setLabel(mixxx::bargrid::uncheckedLabel(m_pEditLabel->text().trimmed()));
    } else {
        m_pCue->setLabel(m_pEditLabel->text());
    }
}

void WCueMenuPopup::slotAntiLoopToggled() {
    VERIFY_OR_DEBUG_ASSERT(m_pCue != nullptr) {
        return;
    }
    if (m_pCue->getType() != mixxx::CueType::Loop) {
        slotUpdate();
        return;
    }
    const bool enable = !andyantiloop::isAntiLoop(*m_pCue);
    andyantiloop::setAntiLoop(m_pCue.get(), enable);
    // CP146: un-marking gives the loop its normal loop color back, so a
    // former anti-loop doesn't stay red and look like one.
    if (!enable && m_pCue->getColor() == andyantiloop::kColor) {
        m_pCue->setColor(defaultLoopColor());
    }
    slotUpdate();
}

void WCueMenuPopup::slotMarkerClicked(int kind) {
    VERIFY_OR_DEBUG_ASSERT(m_pCue != nullptr) {
        return;
    }
    const auto clicked = static_cast<mixxx::bargrid::MarkerKind>(kind);
    // N4 (Andy 2026-12-08 12:40): the type buttons are on/off toggles - a cue can
    // have several types. AUTO MARKERS (CP181): on an unchecked auto marker a lit
    // button confirms it (type kept, ◌ gone) instead of removing the type.
    if (mixxx::bargrid::isUnchecked(*m_pCue) &&
            mixxx::bargrid::hasMarkerKind(m_pCue->getLabel(), clicked)) {
        mixxx::bargrid::setUnchecked(m_pCue.get(), false);
    } else {
        mixxx::bargrid::toggleMarker(m_pCue.get(), clicked, defaultHotcueColor());
    }
    slotUpdate();
}

mixxx::RgbColor WCueMenuPopup::defaultHotcueColor() const {
    return andycuecolor::newCueColor(m_pAndyConfig, false, m_pCue ? m_pCue->getHotCue() : 0);
}

mixxx::RgbColor WCueMenuPopup::defaultLoopColor() const {
    return andycuecolor::newCueColor(m_pAndyConfig, true, m_pCue ? m_pCue->getHotCue() : 0);
}

void WCueMenuPopup::slotChangeCueColor(mixxx::RgbColor::optional_t color) {
    VERIFY_OR_DEBUG_ASSERT(m_pCue != nullptr) {
        return;
    }
    VERIFY_OR_DEBUG_ASSERT(color) {
        return;
    }
    m_pCue->setColor(*color);
    m_pColorPicker->setSelectedColor(color);
    hide();
}

void WCueMenuPopup::slotDeleteCue() {
    VERIFY_OR_DEBUG_ASSERT(m_pCue != nullptr) {
        return;
    }
    VERIFY_OR_DEBUG_ASSERT(m_pTrack != nullptr) {
        return;
    }
    m_pTrack->removeCue(m_pCue);
    hide();
}

void WCueMenuPopup::slotSavedLoopCueAuto() {
    VERIFY_OR_DEBUG_ASSERT(m_pCue != nullptr) {
        return;
    }
    VERIFY_OR_DEBUG_ASSERT(m_pTrack != nullptr) {
        return;
    }
    VERIFY_OR_DEBUG_ASSERT(m_pBeatLoopSize.valid()) {
        return;
    }
    if (m_pCue->getType() == mixxx::CueType::Loop) {
        if (andyantiloop::isAntiLoop(*m_pCue)) {
            andyantiloop::setAntiLoop(m_pCue.get(), false); // andy-custom CP142
        }
        m_pCue->setType(mixxx::CueType::HotCue);
    } else {
        auto cueStartEnd = m_pCue->getStartAndEndPosition();
        if (!cueStartEnd.endPosition.isValid() ||
                cueStartEnd.endPosition <= cueStartEnd.startPosition) {
            double beatloopSize = m_pBeatLoopSize.get();
            const mixxx::BeatsPointer pBeats = m_pTrack->getBeats();
            if (beatloopSize <= 0 || !pBeats) {
                return;
            }
            auto position = pBeats->findNBeatsFromPosition(
                    cueStartEnd.startPosition, beatloopSize);
            if (position <= m_pCue->getPosition()) {
                return;
            }
            m_pCue->setEndPosition(position);
        }
        // andy-custom IDEA-29: a saved loop can't be a ONE / key / tempo marker.
        mixxx::bargrid::setMarker(m_pCue.get(), mixxx::bargrid::MarkerKind::None, defaultLoopColor());
        m_pCue->setType(mixxx::CueType::Loop);
    }
    slotUpdate();
}

void WCueMenuPopup::slotSavedLoopCueManual() {
    VERIFY_OR_DEBUG_ASSERT(m_pCue != nullptr) {
        return;
    }
    VERIFY_OR_DEBUG_ASSERT(m_pTrack != nullptr) {
        return;
    }
    VERIFY_OR_DEBUG_ASSERT(m_pBeatLoopSize.valid()) {
        return;
    }
    const mixxx::BeatsPointer pBeats = m_pTrack->getBeats();
    auto position = mixxx::audio::FramePos::fromEngineSamplePos(
            m_pPlayPos.get() * m_pTrackSample.get());
    if (m_pQuantizeEnabled.toBool() && pBeats) {
        mixxx::audio::FramePos nextBeatPosition, prevBeatPosition;
        pBeats->findPrevNextBeats(position, &prevBeatPosition, &nextBeatPosition, false);
        position = (nextBeatPosition - position > position - prevBeatPosition)
                ? prevBeatPosition
                : nextBeatPosition;
    }
    if (position <= m_pCue->getPosition()) {
        return;
    }
    // andy-custom IDEA-29: a saved loop can't be a ONE / key / tempo marker.
    mixxx::bargrid::setMarker(m_pCue.get(), mixxx::bargrid::MarkerKind::None, defaultLoopColor());
    m_pCue->setEndPosition(position);
    m_pCue->setType(mixxx::CueType::Loop);
    slotUpdate();
}

void WCueMenuPopup::closeEvent(QCloseEvent* event) {
    if (m_pTrack && m_pCue) {
        // Check if this is a hotcue, and -if yes- if it has an end position
        // from previous loop cue or temporary state.
        // If yes, remove it.
        if (m_pCue->getType() == mixxx::CueType::HotCue && m_pCue->getEndPosition().isValid()) {
            m_pCue->setEndPosition(mixxx::audio::FramePos());
        }
    }
    emit aboutToHide();
    QWidget::closeEvent(event);
}
