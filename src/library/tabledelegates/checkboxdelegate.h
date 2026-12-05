#pragma once

#include "library/tabledelegates/tableitemdelegate.h"
#include "util/parented_ptr.h"

class QCheckBox;

class CheckboxDelegate : public TableItemDelegate {
    Q_OBJECT
  public:
    explicit CheckboxDelegate(QTableView* pTableView, const QString& checkboxName);

    void paintItem(QPainter* painter,
            const QStyleOptionViewItem& option,
            const QModelIndex& index) const override;

  protected:
    /// andy-custom CP162: true → this cell's text is drawn dimmed (IDEA-27: a BPM
    /// Andy hasn't approved).
    virtual bool dimItemText(const QModelIndex& index) const {
        Q_UNUSED(index);
        return false;
    }
    /// andy-custom step 5 (IDEA-32): background tint over the cell; invalid = none.
    virtual QColor cellTint(const QModelIndex& index) const {
        Q_UNUSED(index);
        return QColor();
    }

  private:
    QCheckBox* m_pCheckBox;
    const QString m_checkboxName;
    mutable QColor m_cachedTextColor;
    // A second hidden checkbox for dimmed cells: each keeps its own stylesheet, so
    // alternating rows don't re-set a stylesheet on every paint.
    QCheckBox* m_pDimCheckBox = nullptr;
    mutable QColor m_cachedDimTextColor;
};
