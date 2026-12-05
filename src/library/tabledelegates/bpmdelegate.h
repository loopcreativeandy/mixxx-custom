#pragma once

#include "library/tabledelegates/checkboxdelegate.h"

class BPMDelegate : public CheckboxDelegate {
    Q_OBJECT
  public:
    explicit BPMDelegate(QTableView* pTableView);

  protected:
    /// andy-custom CP162 (IDEA-27): a BPM Andy hasn't approved is drawn dimmed.
    bool dimItemText(const QModelIndex& index) const override;
    /// andy-custom step 5 (IDEA-32): red = tempo change, orange = approved grid with
    /// irregular ONEs, blue = approved grid.
    QColor cellTint(const QModelIndex& index) const override;

  public:
    bool helpEvent(QHelpEvent* pEvent,
            QAbstractItemView* pView,
            const QStyleOptionViewItem& option,
            const QModelIndex& index) override;

  private:
    QItemEditorFactory* m_pFactory;
};
