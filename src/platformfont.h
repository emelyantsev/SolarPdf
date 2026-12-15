#pragma once

#include <QByteArray>
#include <QStringList>

enum class FontFamily { Sans, Serif, Monospace };

QStringList fallbackFontFamilies(FontFamily family);
QByteArray systemFontData(const QString &family, bool bold, bool italic, FontFamily category);
