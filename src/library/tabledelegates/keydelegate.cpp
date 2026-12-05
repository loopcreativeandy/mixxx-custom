#include "library/tabledelegates/keydelegate.h"

#include <QHelpEvent>
#include <QPainter>
#include <QStyle>
#include <QTableView>

#include "moc_keydelegate.cpp"

void KeyDelegate::paintItem(
        QPainter* painter,
        const QStyleOptionViewItem& option,
        const QModelIndex& index) const {
    paintItemBackground(painter, option, index);
    // andy-custom step 5 (IDEA-32): dark muted red = key change (tag or marker)
    paintTint(painter, option, mixxx::bargrid::tintColor(mixxx::bargrid::keyTint(barWarnings(index))));

    const QString keyText = index.data().value<QString>();
    const QColor keyColor = index.data(Qt::DecorationRole).value<QColor>();
    int rectWidth = 0;

    if (keyColor.isValid()) {
        // Draw the colored rectangle next to the key label
        rectWidth = 8; //  4px width + 4px right padding
        painter->fillRect(
                option.rect.x(),
                option.rect.y() + 2,
                4, // width
                option.rect.height() - 4,
                keyColor);
    }

    // Display the key text with the user-provided notation
    QString elidedText = option.fontMetrics.elidedText(
            keyText,
            Qt::ElideRight,
            columnWidth(index) - rectWidth);

    // This is not picking up the 'missing' or 'played' text color via
    // ForegroundRole from BaseTrackTableModel::data().
    // Set the palette colors manually and select the appropriate one.
    QStyleOptionViewItem opt = option;
    setTextColor(opt, index);
    if (opt.state & QStyle::State_Selected) {
        painter->setPen(QPen(opt.palette.highlightedText().color()));
    } else {
        painter->setPen(QPen(opt.palette.text().color()));
    }

    painter->drawText(option.rect.x() + rectWidth,
            option.rect.y(),
            option.rect.width() - rectWidth,
            option.rect.height(),
            Qt::AlignVCenter,
            elidedText);

    // Draw a border if the key cell has focus
    if (option.state & QStyle::State_HasFocus) {
        drawBorder(painter, m_focusBorderColor, option.rect);
    }
}

bool KeyDelegate::helpEvent(QHelpEvent* pEvent,
        QAbstractItemView* pView,
        const QStyleOptionViewItem& option,
        const QModelIndex& index) {
    if (showCellTooltip(pEvent, pView, mixxx::bargrid::keyTooltip(barWarnings(index)))) {
        return true;
    }
    return TableItemDelegate::helpEvent(pEvent, pView, option, index);
}
