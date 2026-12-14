#pragma once

#include <QIcon>

class QWidget;

enum class ViewerIcon { Open, Back, Forward, Search, Inspector, Close };

QIcon viewerIcon(ViewerIcon shape, bool dark);
void applyViewerStyle(QWidget &window, bool dark);

