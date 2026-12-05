#include "library/tabledelegates/bpmdelegate.h"

#include <QDoubleSpinBox>
#include <QItemEditorCreatorBase>
#include <QItemEditorFactory>
#include <QHelpEvent>
#include <QTableView>

#include "library/bpmapproval/bpmapproval.h"
#include "library/trackmodel.h"

#include "moc_bpmdelegate.cpp"

// We override the typical QDoubleSpinBox editor by registering this class with
// a QItemEditorFactory for the BPMDelegate.
class BpmEditorCreator : public QItemEditorCreatorBase {
  public:
    BpmEditorCreator() {}
    ~BpmEditorCreator() override {
    }

    QWidget* createWidget(QWidget* parent) const override {
        QDoubleSpinBox* pBpmSpinbox = new QDoubleSpinBox(parent);
        pBpmSpinbox->setFrame(false);
        pBpmSpinbox->setMinimum(0);
        pBpmSpinbox->setMaximum(9999);
        pBpmSpinbox->setSingleStep(1e-3);
        pBpmSpinbox->setDecimals(8);
        pBpmSpinbox->setObjectName("LibraryBPMSpinBox");
        return pBpmSpinbox;
    }

    QByteArray valuePropertyName() const override {
        return QByteArray("value");
    }
};

BPMDelegate::BPMDelegate(QTableView* pTableView)
        : CheckboxDelegate(pTableView, QStringLiteral("LibraryBPMButton")) {
    // Register a custom QItemEditorFactory to override the default
    // QDoubleSpinBox editor.
    m_pFactory = new QItemEditorFactory();
#if QT_VERSION >= QT_VERSION_CHECK(6, 0, 0)
    m_pFactory->registerEditor(QMetaType::Double, new BpmEditorCreator());
#else
    m_pFactory->registerEditor(QVariant::Double, new BpmEditorCreator());
#endif
    setItemEditorFactory(m_pFactory);
    // andy-custom CP162 + step 5: repaint when an approval / bar warning changes.
    repaintOnBarWarnings();
}

bool BPMDelegate::dimItemText(const QModelIndex& index) const {
    const auto* pStore = mixxx::bpmapproval::Store::instance();
    if (!pStore) {
        return false;
    }
    const double bpm = index.data(Qt::EditRole).toDouble();
    if (!(bpm > 0)) {
        return false; // no BPM: as always
    }
    const auto* pTrackModel = dynamic_cast<const TrackModel*>(index.model());
    if (!pTrackModel) {
        return false;
    }
    return !pStore->isApproved(pTrackModel->getTrackId(index), bpm);
}

QColor BPMDelegate::cellTint(const QModelIndex& index) const {
    return mixxx::bargrid::tintColor(mixxx::bargrid::bpmTint(barWarnings(index)));
}

bool BPMDelegate::helpEvent(QHelpEvent* pEvent,
        QAbstractItemView* pView,
        const QStyleOptionViewItem& option,
        const QModelIndex& index) {
    if (showCellTooltip(pEvent, pView, mixxx::bargrid::bpmTooltip(barWarnings(index)))) {
        return true;
    }
    return CheckboxDelegate::helpEvent(pEvent, pView, option, index);
}
