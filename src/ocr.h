#pragma once

#include <QImage>
#include <QRect>
#include <QList>
#include <functional>

struct OcrWord {
    QRect pixels;
    QString text;
};

struct OcrResult {
    QString text;
    QList<OcrWord> words;
};

bool recognizePage(const QImage &image, int dpi, const std::function<bool()> &cancelled,
                   OcrResult &result, QString &error);

