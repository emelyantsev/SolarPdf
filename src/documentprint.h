#pragma once

class PdfDocument;
class QWidget;

void printDocument(const PdfDocument &document, int currentPage, QWidget *parent);
