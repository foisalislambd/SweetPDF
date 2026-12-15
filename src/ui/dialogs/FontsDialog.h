#pragma once

#include "core/pdf/PdfDocument.h"

#include <QDialog>
#include <QList>

namespace sweet::ui {

/// Read-only list of the fonts a document uses, and whether each one travels
/// with the file. A font that is not embedded is substituted by whatever the
/// reader has installed, which is the usual reason a document looks different
/// on another machine.
class FontsDialog : public QDialog
{
    Q_OBJECT

public:
    FontsDialog(const QList<sweet::core::FontInfo> &fonts, bool isPdf,
                QWidget *parent = nullptr);
};

} // namespace sweet::ui
