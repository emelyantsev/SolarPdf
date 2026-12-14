#pragma once

#include <memory>

class PdfDocument;
class QWidget;

void exportText(const PdfDocument &source, QWidget *parent);
std::unique_ptr<PdfDocument> recognizeDocumentText(const PdfDocument &source, QWidget *parent);

