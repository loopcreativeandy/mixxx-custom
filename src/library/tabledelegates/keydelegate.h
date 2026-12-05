#pragma once

#include <QObject>

#include "library/tabledelegates/tableitemdelegate.h"

class QModelIndex;
class QPainter;
class QStyleOptionViewItem;

class KeyDelegate : public TableItemDelegate {
    Q_OBJECT
  public:
    explicit KeyDelegate(QTableView* pTableView)
            : TableItemDelegate(pTableView) {
        repaintOnBarWarnings(); // andy-custom step 5 (IDEA-32)
    }

    void paintItem(
            QPainter* painter,
            const QStyleOptionViewItem& option,
            const QModelIndex& index) const override;

    /// andy-custom step 5 (IDEA-32): key-change tooltip on a red Key cell.
    bool helpEvent(QHelpEvent* pEvent,
            QAbstractItemView* pView,
            const QStyleOptionViewItem& option,
            const QModelIndex& index) override;
};
