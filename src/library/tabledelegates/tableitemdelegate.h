#pragma once

class QAbstractItemView;
class QHelpEvent;

#include "library/tabledelegates/defaultdelegate.h"
#include "track/bargrid.h"

class TableItemDelegate : public DefaultDelegate {
    Q_OBJECT
  public:
    explicit TableItemDelegate(QTableView* pTableView);
    ~TableItemDelegate() override = default;

    void paint(
            QPainter* painter,
            const QStyleOptionViewItem& option,
            const QModelIndex& index) const override;

    virtual void paintItem(
            QPainter* painter,
            const QStyleOptionViewItem& option,
            const QModelIndex& index) const;

    static void drawBorder(
            QPainter* painter,
            const QColor borderColor,
            const QRect& rect);

  protected:
    static void paintItemBackground(
            QPainter* painter,
            const QStyleOptionViewItem& option,
            const QModelIndex& index);

    /// andy-custom step 5 (IDEA-32): warnings of the row's track for the BPM / Key cell
    /// tints (comment + BPM from the row, markers/approval from the bar-grid Store).
    static mixxx::bargrid::Warnings barWarnings(const QModelIndex& index);
    /// Fills `tint` over the cell (call right after paintItemBackground). Invalid = nothing.
    static void paintTint(QPainter* painter, const QStyleOptionViewItem& option, const QColor& tint);
    /// Tooltip for a tinted cell; false = not handled (no text).
    static bool showCellTooltip(QHelpEvent* pEvent, QAbstractItemView* pView, const QString& text);
    /// Repaint the view when bar-grid / BPM-approval data changes.
    void repaintOnBarWarnings();

    // Only used by LocationDelegate's text elide.
    // Having this here avoids including QTableView there.
    int columnWidth(const QModelIndex &index) const;

    QTableView* m_pTableView;
    QColor m_focusBorderColor;
};
