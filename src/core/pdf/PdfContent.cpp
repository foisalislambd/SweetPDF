#include "core/pdf/PdfContent.h"

#include "core/pdf/Geometry.h"
#include "core/pdf/MuContext.h"
#include "core/pdf/PdfDocument.h"
#include "core/util/Logging.h"

#include <QDateTime>
#include <QRegularExpression>

#include <mupdf/pdf.h>

namespace sweet::core::content {
namespace {

/// Copies a QImage into a MuPDF image. The caller owns the result and must drop
/// it. MuPDF wants tightly packed RGB or RGBA samples, so anything else is
/// converted first.
fz_image *toFzImage(fz_context *ctx, const QImage &source)
{
    // MuPDF pixmaps hold premultiplied samples, and Qt can convert to exactly
    // that layout, so the copy below is a plain row-by-row memcpy.
    const bool transparent = source.hasAlphaChannel();
    const QImage converted =
        source.convertToFormat(transparent ? QImage::Format_RGBA8888_Premultiplied
                                           : QImage::Format_RGB888);
    if (converted.isNull())
        return nullptr;

    fz_pixmap *pixmap = nullptr;
    fz_image *image = nullptr;
    fz_var(pixmap);
    fz_var(image);
    fz_try(ctx) {
        pixmap = fz_new_pixmap(ctx, fz_device_rgb(ctx), converted.width(), converted.height(),
                               nullptr, transparent ? 1 : 0);
        unsigned char *samples = fz_pixmap_samples(ctx, pixmap);
        const int stride = fz_pixmap_stride(ctx, pixmap);
        const qsizetype rowBytes = qsizetype(converted.width()) * (transparent ? 4 : 3);
        for (int y = 0; y < converted.height(); ++y)
            memcpy(samples + qsizetype(y) * stride, converted.constScanLine(y), size_t(rowBytes));

        image = fz_new_image_from_pixmap(ctx, pixmap, nullptr);
    }
    fz_always(ctx)
        fz_drop_pixmap(ctx, pixmap);
    fz_catch(ctx)
        fz_rethrow(ctx);

    return image;
}

/// Links are followed by whatever opens the file next, so a document this
/// app writes must not carry script or local-file actions. Internal
/// destinations (starting with '#') and ordinary web/mail schemes pass.
bool acceptableUri(const QString &uri, QByteArray &encoded)
{
    const QString trimmed = uri.trimmed();
    if (trimmed.isEmpty())
        return false;
    if (trimmed.startsWith(QLatin1Char('#'))) {
        encoded = trimmed.toUtf8();
        return true;
    }
    static const QRegularExpression schemePattern(
        QStringLiteral("^([A-Za-z][A-Za-z0-9+.-]*):"));
    const QRegularExpressionMatch match = schemePattern.match(trimmed);
    if (match.hasMatch()) {
        const QString scheme = match.captured(1).toLower();
        static const QStringList allowed = { QStringLiteral("http"), QStringLiteral("https"),
                                             QStringLiteral("mailto"), QStringLiteral("tel"),
                                             QStringLiteral("ftp") };
        if (!allowed.contains(scheme))
            return false;
    }
    // Percent-encode anything a URI cannot carry raw (spaces, non-ASCII,
    // delimiters) instead of writing it verbatim into the action.
    const QByteArray utf8 = trimmed.toUtf8();
    encoded.clear();
    for (const unsigned char byte : utf8) {
        const bool raw = byte > 0x20 && byte < 0x7f && byte != '<' && byte != '>'
            && byte != '"' && byte != '{' && byte != '}' && byte != '|' && byte != '\\'
            && byte != '^' && byte != '`';
        if (raw)
            encoded.append(char(byte));
        else
            encoded.append('%').append(QByteArray::number(byte, 16).rightJustified(2, '0').toUpper());
    }
    return true;
}

} // namespace

QRectF fitToAspect(const QSizeF &imageSize, const QRectF &rect)
{
    if (imageSize.isEmpty() || rect.isEmpty())
        return rect;

    const QSizeF fitted = imageSize.scaled(rect.size(), Qt::KeepAspectRatio);
    return QRectF(rect.topLeft(), fitted);
}

int addImage(PdfDocument &document, int pageIndex, const QImage &image, const QRectF &rect)
{
    document.ensureStructure();
    pdf_document *pdf = document.pdfHandle();
    if (!pdf || image.isNull() || rect.isEmpty() || !rect.isValid() || pageIndex < 0
        || pageIndex >= document.pageCount()
        || qint64(image.width()) * image.height() > 100'000'000) {
        return 0;
    }

    fz_context *ctx = MuContext::forThread();
    int objectNumber = 0;

    {
        const std::lock_guard<std::recursive_mutex> guard(document.parseMutex());
        pdf_page *page = nullptr;
        pdf_annot *annot = nullptr;
        fz_image *stamp = nullptr;
        fz_var(page);
        fz_var(annot);
        fz_var(stamp);
        fz_var(objectNumber);
        fz_try(ctx) {
            stamp = toFzImage(ctx, image);
            if (!stamp)
                fz_throw(ctx, FZ_ERROR_GENERIC, "could not convert the image");
            page = pdf_load_page(ctx, pdf, pageIndex);
            annot = pdf_create_annot(ctx, page, PDF_ANNOT_STAMP);
            pdf_set_annot_rect(ctx, annot, toFzRect(rect));
            pdf_set_annot_stamp_image(ctx, annot, stamp);

            const int64_t now = QDateTime::currentSecsSinceEpoch();
            pdf_set_annot_creation_date(ctx, annot, now);
            pdf_set_annot_modification_date(ctx, annot, now);
            pdf_update_annot(ctx, annot);
            objectNumber = pdf_to_num(ctx, pdf_annot_obj(ctx, annot));
        }
        fz_always(ctx) {
            fz_drop_image(ctx, stamp);
            fz_drop_page(ctx, reinterpret_cast<fz_page *>(page));
        }
        fz_catch(ctx) {
            qCWarning(lcPdf) << "Could not place the image:" << MuContext::lastError(ctx);
            if (annot && page) {
                fz_try(ctx)
                    pdf_delete_annot(ctx, page, annot);
                fz_catch(ctx) {
                }
            }
            return 0;
        }
    }

    if (objectNumber != 0) {
        if (auto page = document.page(pageIndex))
            page->discardDisplayList();
    }
    return objectNumber;
}

bool addLink(PdfDocument &document, int pageIndex, const QRectF &rect, const QString &uri)
{
    document.ensureStructure();
    pdf_document *pdf = document.pdfHandle();
    if (!pdf || rect.isEmpty() || uri.isEmpty() || pageIndex < 0
        || pageIndex >= document.pageCount()) {
        return false;
    }

    QByteArray target;
    if (!acceptableUri(uri, target))
        return false;
    fz_context *ctx = MuContext::forThread();

    {
        const std::lock_guard<std::recursive_mutex> guard(document.parseMutex());
        pdf_page *page = nullptr;
        fz_link *link = nullptr;
        fz_var(page);
        fz_var(link);
        fz_try(ctx) {
            page = pdf_load_page(ctx, pdf, pageIndex);
            link = pdf_create_link(ctx, page, toFzRect(rect), target.constData());
        }
        fz_always(ctx) {
            fz_drop_link(ctx, link);
            fz_drop_page(ctx, reinterpret_cast<fz_page *>(page));
        }
        fz_catch(ctx) {
            qCWarning(lcPdf) << "Could not create the link:" << MuContext::lastError(ctx);
            return false;
        }
    }

    if (auto page = document.page(pageIndex))
        page->discardDisplayList();
    return true;
}

QList<Link> linksOnPage(const PdfDocument &document, int pageIndex)
{
    QList<Link> links;
    if (pageIndex < 0 || pageIndex >= document.pageCount())
        return links;

    fz_context *ctx = MuContext::forThread();
    const std::lock_guard<std::recursive_mutex> guard(document.parseMutex());

    fz_page *page = nullptr;
    fz_link *first = nullptr;
    fz_var(page);
    fz_var(first);
    fz_try(ctx) {
        page = fz_load_page(ctx, document.handle(), pageIndex);
        first = fz_load_links(ctx, page);
        for (fz_link *link = first; link; link = link->next)
            links.append({ toQRectF(link->rect), QString::fromUtf8(link->uri ? link->uri : "") });
    }
    fz_always(ctx) {
        fz_drop_link(ctx, first);
        fz_drop_page(ctx, page);
    }
    fz_catch(ctx) {
        qCWarning(lcPdf) << "Could not read the links on page" << pageIndex + 1 << ":"
                         << MuContext::lastError(ctx);
        return {};
    }

    return links;
}

bool removeLinkAt(PdfDocument &document, int pageIndex, const QPointF &at)
{
    document.ensureStructure();
    pdf_document *pdf = document.pdfHandle();
    if (!pdf || pageIndex < 0 || pageIndex >= document.pageCount())
        return false;

    fz_context *ctx = MuContext::forThread();
    bool removed = false;

    {
        const std::lock_guard<std::recursive_mutex> guard(document.parseMutex());
        pdf_page *page = nullptr;
        fz_link *first = nullptr;
        fz_var(page);
        fz_var(first);
        fz_var(removed);
        fz_try(ctx) {
            page = pdf_load_page(ctx, pdf, pageIndex);
            first = fz_load_links(ctx, reinterpret_cast<fz_page *>(page));
            for (fz_link *link = first; link; link = link->next) {
                if (!toQRectF(link->rect).contains(at))
                    continue;
                pdf_delete_link(ctx, page, link);
                removed = true;
                break;
            }
        }
        fz_always(ctx) {
            fz_drop_link(ctx, first);
            fz_drop_page(ctx, reinterpret_cast<fz_page *>(page));
        }
        fz_catch(ctx) {
            qCWarning(lcPdf) << "Could not remove the link:" << MuContext::lastError(ctx);
            return false;
        }
    }

    if (removed) {
        if (auto page = document.page(pageIndex))
            page->discardDisplayList();
    }
    return removed;
}

QString internalUri(const PdfDocument &document, int pageIndex)
{
    if (!document.isPdf() || pageIndex < 0 || pageIndex >= document.pageCount())
        return {};

    fz_context *ctx = MuContext::forThread();
    const std::lock_guard<std::recursive_mutex> guard(document.parseMutex());

    char *uri = nullptr;
    fz_var(uri);
    fz_try(ctx) {
        const fz_link_dest dest = fz_make_link_dest_xyz(0, pageIndex, 0, 0, 0);
        uri = fz_format_link_uri(ctx, document.handle(), dest);
    }
    fz_catch(ctx) {
        qCWarning(lcPdf) << "Could not build a link target:" << MuContext::lastError(ctx);
        return {};
    }

    const QString formatted = QString::fromUtf8(uri ? uri : "");
    fz_free(ctx, uri);
    return formatted;
}

int pageForUri(const PdfDocument &document, const QString &uri)
{
    if (uri.isEmpty())
        return -1;
    // Anything with a scheme leads outside; only MuPDF's internal
    // destinations (no scheme, or a bare fragment) resolve to a page.
    static const QRegularExpression schemePattern(
        QStringLiteral("^[A-Za-z][A-Za-z0-9+.-]*:"));
    if (schemePattern.match(uri).hasMatch())
        return -1;

    fz_context *ctx = MuContext::forThread();
    const std::lock_guard<std::recursive_mutex> guard(document.parseMutex());
    const QByteArray target = uri.toUtf8();

    int pageIndex = -1;
    fz_var(pageIndex);
    fz_try(ctx) {
        const fz_link_dest dest = fz_resolve_link_dest(ctx, document.handle(), target.constData());
        pageIndex = dest.loc.page;
    }
    fz_catch(ctx)
        return -1;

    return pageIndex >= 0 && pageIndex < document.pageCount() ? pageIndex : -1;
}

int removeAllLinks(PdfDocument &document)
{
    document.ensureStructure();
    pdf_document *pdf = document.pdfHandle();
    if (!pdf)
        return 0;

    fz_context *ctx = MuContext::forThread();
    int removed = 0;
    {
        const std::lock_guard<std::recursive_mutex> guard(document.parseMutex());
        fz_var(removed);
        for (int index = 0; index < document.pageCount(); ++index) {
            pdf_page *page = nullptr;
            fz_var(page);
            fz_try(ctx) {
                page = pdf_load_page(ctx, pdf, index);
                // Delete one, reload the list: the list nodes belong to the
                // page and are invalidated by each deletion.
                for (;;) {
                    fz_link *first = fz_load_links(ctx, reinterpret_cast<fz_page *>(page));
                    if (!first)
                        break;
                    const bool had = first != nullptr;
                    fz_try(ctx)
                        pdf_delete_link(ctx, page, first);
                    fz_always(ctx)
                        fz_drop_link(ctx, first);
                    fz_catch(ctx)
                        fz_rethrow(ctx);
                    if (!had)
                        break;
                    ++removed;
                }
            }
            fz_always(ctx)
                fz_drop_page(ctx, reinterpret_cast<fz_page *>(page));
            fz_catch(ctx) {
                qCWarning(lcPdf) << "Could not clear links on page" << index + 1 << ":"
                                 << MuContext::lastError(ctx);
            }
        }
    }
    if (removed > 0)
        document.discardPageCaches(-1);
    return removed;
}

} // namespace sweet::core::content
