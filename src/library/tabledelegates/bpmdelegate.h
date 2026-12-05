#pragma once

#include "library/tabledelegates/checkboxdelegate.h"

class BPMDelegate : public CheckboxDelegate {
    Q_OBJECT
  public:
    explicit BPMDelegate(QTableView* pTableView);

  protected:
    /// andy-custom CP162 (IDEA-27): a BPM Andy hasn't approved is drawn dimmed.
    bool dimItemText(const QModelIndex& index) const override;

  private:
    QItemEditorFactory* m_pFactory;
};
