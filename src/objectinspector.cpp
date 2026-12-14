#include "objectinspector.h"

#include <QApplication>
#include <QHeaderView>
#include <QLabel>
#include <QPushButton>
#include <QSignalBlocker>
#include <QTreeWidget>
#include <QVBoxLayout>

namespace {
enum ItemRole { Outline = Qt::UserRole, Kind, PixelSize, Invisible, Identifier, PageObjectIndex };

QString label(const char *source)
{
    return QCoreApplication::translate("SolarPdf", source);
}
}

ObjectInspector::ObjectInspector(std::function<void(const QPolygonF &)> highlight,
                                 std::function<void(int, bool)> edit, QWidget *parent)
    : QDockWidget(parent)
{
    setObjectName(QStringLiteral("pdfObjectInspector"));
    setAllowedAreas(Qt::LeftDockWidgetArea | Qt::RightDockWidgetArea);
    auto *body = new QWidget;
    auto *layout = new QVBoxLayout(body);
    pageLabel_ = new QLabel;
    tree_ = new QTreeWidget;
    tree_->setObjectName(QStringLiteral("pdfObjectTree"));
    tree_->setColumnCount(2);
    tree_->setAlternatingRowColors(true);
    tree_->setUniformRowHeights(true);
    tree_->setAllColumnsShowFocus(true);
    tree_->header()->setSectionResizeMode(0, QHeaderView::Stretch);
    tree_->header()->setSectionResizeMode(1, QHeaderView::ResizeToContents);
    layout->addWidget(pageLabel_);
    layout->addWidget(tree_);
    auto *actions = new QHBoxLayout;
    editText_ = new QPushButton;
    deleteText_ = new QPushButton;
    actions->addWidget(editText_);
    actions->addWidget(deleteText_);
    actions->addStretch();
    layout->addLayout(actions);
    setWidget(body);
    connect(editText_, &QPushButton::clicked, this, [this, edit] { edit(selectedTextIndex(), false); });
    connect(deleteText_, &QPushButton::clicked, this, [this, edit] { edit(selectedTextIndex(), true); });
    connect(tree_, &QTreeWidget::itemSelectionChanged, this,
            [this, highlight = std::move(highlight)] {
                const auto *item = tree_->selectedItems().value(0);
                highlight(item ? item->data(0, Outline).value<QPolygonF>() : QPolygonF());
                updateEditActions();
            });
    retranslate();
}

void ObjectInspector::showPage(const PdfDocument *document, int page)
{
    const QSignalBlocker blocker(tree_);
    tree_->clear();
    page_ = document ? page : -1;
    if (document)
        populate(document->pageObjects(page), tree_->invisibleRootItem(), {});
    updateLabels();
    updateEditActions();
}

void ObjectInspector::retranslate()
{
    setWindowTitle(label("PDF Object Inspector"));
    tree_->setHeaderLabels({label("Object"), label("Details")});
    editText_->setText(label("Edit Text…"));
    deleteText_->setText(label("Delete Text"));
    for (QTreeWidgetItemIterator item(tree_); *item; ++item)
        translateItem(*item);
    updateLabels();
    updateEditActions();
}

void ObjectInspector::updateLabels()
{
    if (page_ < 0)
        pageLabel_->setText(label("Open a PDF to inspect its objects."));
    else if (!tree_->topLevelItemCount())
        pageLabel_->setText(label("No objects on page %1.").arg(page_ + 1));
    else
        pageLabel_->setText(label("Objects on page %1").arg(page_ + 1));
}

void ObjectInspector::populate(const QList<PdfPageObject> &objects, QTreeWidgetItem *parent,
                               const QString &prefix)
{
    int index = 0;
    for (const auto &object : objects) {
        auto *item = new QTreeWidgetItem(parent);
        const QString id = prefix + QString::number(++index);
        item->setData(0, Identifier, id);
        item->setData(0, PageObjectIndex, object.pageObjectIndex);
        item->setData(0, Outline, QVariant::fromValue(object.outline));
        item->setData(0, Kind, int(object.kind));
        item->setData(0, PixelSize, object.pixels);
        item->setData(0, Invisible, object.invisibleText);
        populate(object.children, item, id + '.');
        translateItem(item);
    }
}

void ObjectInspector::translateItem(QTreeWidgetItem *item)
{
    const char *type = "Unknown object";
    switch (PdfObjectKind(item->data(0, Kind).toInt())) {
    case PdfObjectKind::Unknown: break;
    case PdfObjectKind::Text: type = "Text"; break;
    case PdfObjectKind::Path: type = "Vector path"; break;
    case PdfObjectKind::Image: type = "Image"; break;
    case PdfObjectKind::Shading: type = "Shading"; break;
    case PdfObjectKind::Form: type = "Form (group)"; break;
    case PdfObjectKind::Annotation: type = "Annotation"; break;
    }
    item->setText(0, QStringLiteral("%1  %2").arg(item->data(0, Identifier).toString(), label(type)));
    const QSize pixels = item->data(0, PixelSize).toSize();
    QString detail;
    if (item->data(0, Invisible).toBool())
        detail = label("Invisible text");
    else if (pixels.isValid())
        detail = label("%1 × %2 px").arg(pixels.width()).arg(pixels.height());
    else if (item->childCount())
        detail = QString::number(item->childCount());
    item->setText(1, detail);
}


int ObjectInspector::selectedTextIndex() const
{
    const auto *item = tree_->selectedItems().value(0);
    if (!item || PdfObjectKind(item->data(0, Kind).toInt()) != PdfObjectKind::Text)
        return -1;
    return item->data(0, PageObjectIndex).toInt();
}

void ObjectInspector::updateEditActions()
{
    const bool editable = selectedTextIndex() >= 0;
    editText_->setEnabled(editable);
    deleteText_->setEnabled(editable);
}

void ObjectInspector::selectObject(int index)
{
    for (int row = 0; row < tree_->topLevelItemCount(); ++row) {
        auto *item = tree_->topLevelItem(row);
        if (item->data(0, PageObjectIndex).toInt() == index) {
            tree_->setCurrentItem(item);
            return;
        }
    }
}

