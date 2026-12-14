#pragma once

#include "pdfdocument.h"

#include <QDockWidget>
#include <functional>

class QLabel;
class QPushButton;
class QTreeWidget;
class QTreeWidgetItem;

class ObjectInspector final : public QDockWidget
{
public:
    explicit ObjectInspector(std::function<void(const QPolygonF &)> highlight,
                             std::function<void(int, bool)> edit, QWidget *parent);
    void showPage(const PdfDocument *document, int page);
    void retranslate();
    void selectObject(int index);

private:
    void updateLabels();
    void updateEditActions();
    int selectedTextIndex() const;
    void populate(const QList<PdfPageObject> &objects, QTreeWidgetItem *parent, const QString &prefix);
    void translateItem(QTreeWidgetItem *item);

    QLabel *pageLabel_;
    QTreeWidget *tree_;
    QPushButton *editText_;
    QPushButton *deleteText_;
    int page_ = -1;
};

