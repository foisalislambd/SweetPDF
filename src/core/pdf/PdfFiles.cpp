#include "core/pdf/PdfDocument.h"

#include "core/pdf/MuContext.h"
#include "core/pdf/PdfForms.h"
#include "core/util/Logging.h"

#include <QDateTime>
#include <QSet>

#include <algorithm>
#include <cstring>

namespace sweet::core {
namespace {

/// Walks a PDF name tree, appending embedded file-spec objects. The pointers
/// are borrowed from the document and only valid while the parse lock is held.
struct EmbeddedEntry
{
    QByteArray name; ///< Name-tree key, as stored.
    pdf_obj *spec = nullptr;
};

/// Name trees are attacker-controlled: Kids can point back at an ancestor,
/// which used to recurse until the stack overflowed just by opening the
/// attachments panel. Depth, visited nodes and total entries are all capped.
void collectEmbedded(fz_context *ctx, pdf_obj *node, QList<EmbeddedEntry> &out,
                     QSet<const void *> &visited, int depth = 0)
{
    if (!node || depth > 32 || out.size() >= 10000)
        return;
    const void *identity = node;
    if (visited.contains(identity))
        return;
    visited.insert(identity);

    pdf_obj *names = pdf_dict_get(ctx, node, PDF_NAME(Names));
    if (pdf_is_array(ctx, names)) {
        const int count = pdf_array_len(ctx, names);
        for (int index = 0; index + 1 < count && out.size() < 10000; index += 2) {
            pdf_obj *spec = pdf_array_get(ctx, names, index + 1);
            if (!pdf_is_embedded_file(ctx, spec))
                continue;
            EmbeddedEntry entry;
            const char *key = pdf_to_text_string(ctx, pdf_array_get(ctx, names, index));
            entry.name = key ? QByteArray(key) : QByteArray();
            entry.spec = spec;
            out.append(entry);
        }
    }

    pdf_obj *kids = pdf_dict_get(ctx, node, PDF_NAME(Kids));
    if (pdf_is_array(ctx, kids)) {
        const int count = pdf_array_len(ctx, kids);
        for (int index = 0; index < count; ++index)
            collectEmbedded(ctx, pdf_array_get(ctx, kids, index), out, visited, depth + 1);
    }
}

QList<EmbeddedEntry> collectEmbedded(fz_context *ctx, pdf_obj *node)
{
    QList<EmbeddedEntry> out;
    QSet<const void *> visited;
    collectEmbedded(ctx, node, out, visited);
    return out;
}

pdf_obj *embeddedFilesRoot(fz_context *ctx, pdf_document *pdf)
{
    pdf_obj *root = pdf_dict_get(ctx, pdf_trailer(ctx, pdf), PDF_NAME(Root));
    pdf_obj *names = pdf_dict_get(ctx, root, PDF_NAME(Names));
    return pdf_dict_get(ctx, names, PDF_NAME(EmbeddedFiles));
}

EmbeddedFile describeFile(fz_context *ctx, pdf_obj *spec)
{
    EmbeddedFile file;
    pdf_filespec_params params{};
    pdf_get_filespec_params(ctx, spec, &params);
    if (params.filename)
        file.name = QString::fromUtf8(params.filename);
    if (params.mimetype)
        file.mimeType = QString::fromUtf8(params.mimetype);
    if (params.size >= 0)
        file.size = params.size;
    return file;
}

EmbeddedFile describeNamed(fz_context *ctx, pdf_obj *spec, int index)
{
    EmbeddedFile file;
    fz_try(ctx)
        file = describeFile(ctx, spec);
    fz_catch(ctx)
        file = {};
    file.nameTreeIndex = index;
    return file;
}

void appendPageAttachments(fz_context *ctx, pdf_document *pdf, int pageIndex,
                           QList<EmbeddedFile> &files)
{
    pdf_page *page = nullptr;
    fz_var(page);
    fz_try(ctx) {
        page = pdf_load_page(ctx, pdf, pageIndex);
        for (pdf_annot *annot = pdf_first_annot(ctx, page); annot;
             annot = pdf_next_annot(ctx, annot)) {
            if (pdf_annot_type(ctx, annot) != PDF_ANNOT_FILE_ATTACHMENT)
                continue;
            if (!pdf_annot_has_filespec(ctx, annot))
                continue;
            pdf_obj *spec = pdf_annot_filespec(ctx, annot);
            if (!pdf_is_embedded_file(ctx, spec))
                continue;
            EmbeddedFile file = describeFile(ctx, spec);
            file.pageIndex = pageIndex;
            file.objectNumber = pdf_to_num(ctx, pdf_annot_obj(ctx, annot));
            files.append(std::move(file));
        }
    }
    fz_always(ctx)
        fz_drop_page(ctx, reinterpret_cast<fz_page *>(page));
    fz_catch(ctx)
        qCWarning(lcPdf) << "Could not list attachments on page" << pageIndex + 1 << ":"
                         << MuContext::lastError(ctx);
}

} // namespace

QList<EmbeddedFile> PdfDocument::embeddedFiles() const
{
    if (!m_pdf)
        return {};

    fz_context *ctx = MuContext::forThread();
    const std::lock_guard<std::recursive_mutex> guard(m_parseMutex);

    QList<EmbeddedEntry> entries;
    fz_try(ctx)
        entries = collectEmbedded(ctx, embeddedFilesRoot(ctx, m_pdf));
    fz_catch(ctx)
    {
        qCWarning(lcPdf) << "Could not list embedded files:" << MuContext::lastError(ctx);
        entries.clear();
    }

    QList<EmbeddedFile> files;
    files.reserve(entries.size());
    for (int index = 0; index < entries.size(); ++index)
        files.append(describeNamed(ctx, entries.at(index).spec, index));

    // File-attachment annotations are a second place PDFs keep embedded files.
    // They are not in the name tree, so a panel that only reads that tree hides them.
    for (int pageIndex = 0; pageIndex < m_pageCount; ++pageIndex)
        appendPageAttachments(ctx, m_pdf, pageIndex, files);
    return files;
}

QByteArray PdfDocument::embeddedFileContents(int index) const
{
    if (!m_pdf || index < 0)
        return {};

    const QList<EmbeddedFile> listed = embeddedFiles();
    if (index >= listed.size())
        return {};
    const EmbeddedFile file = listed.at(index);

    fz_context *ctx = MuContext::forThread();
    const std::lock_guard<std::recursive_mutex> guard(m_parseMutex);

    fz_buffer *buffer = nullptr;
    pdf_page *page = nullptr;
    unsigned char *copy = nullptr;
    size_t length = 0;
    fz_var(buffer);
    fz_var(page);
    fz_var(copy);
    fz_var(length);
    fz_try(ctx)
    {
        pdf_obj *spec = nullptr;
        if (file.nameTreeIndex >= 0) {
            const QList<EmbeddedEntry> entries =
                collectEmbedded(ctx, embeddedFilesRoot(ctx, m_pdf));
            if (file.nameTreeIndex < entries.size())
                spec = entries.at(file.nameTreeIndex).spec;
        } else if (file.pageIndex >= 0) {
            page = pdf_load_page(ctx, m_pdf, file.pageIndex);
            for (pdf_annot *annot = pdf_first_annot(ctx, page); annot;
                 annot = pdf_next_annot(ctx, annot)) {
                if (pdf_to_num(ctx, pdf_annot_obj(ctx, annot)) != file.objectNumber)
                    continue;
                if (pdf_annot_has_filespec(ctx, annot))
                    spec = pdf_annot_filespec(ctx, annot);
                break;
            }
        }
        if (spec && pdf_is_embedded_file(ctx, spec))
            buffer = pdf_load_embedded_file_contents(ctx, spec);
        unsigned char *data = nullptr;
        if (buffer)
            length = fz_buffer_storage(ctx, buffer, &data);
        if (data && length > 0) {
            copy = static_cast<unsigned char *>(fz_malloc(ctx, length));
            memcpy(copy, data, length);
        }
    }
    fz_always(ctx) {
        fz_drop_page(ctx, reinterpret_cast<fz_page *>(page));
        fz_drop_buffer(ctx, buffer);
    }
    fz_catch(ctx)
    {
        qCWarning(lcPdf) << "Could not read embedded file" << index << ":"
                         << MuContext::lastError(ctx);
        return {};
    }

    QByteArray bytes;
    if (copy) {
        bytes = QByteArray(reinterpret_cast<const char *>(copy), qsizetype(length));
        fz_free(ctx, copy);
    }
    return bytes;
}

namespace {

/// Rewrites the EmbeddedFiles name tree as one sorted leaf. Inserting into
/// whichever leaf happened to be last left the tree unsorted, so other
/// readers doing a binary search could not find files SweetPDF had added.
/// Caller holds the parse lock and is inside fz_try. Entries' specs are
/// borrowed; each is kept before the old tree is cleared.
void rebuildEmbeddedTree(fz_context *ctx, pdf_document *pdf, QList<EmbeddedEntry> entries)
{
    std::sort(entries.begin(), entries.end(),
              [](const EmbeddedEntry &a, const EmbeddedEntry &b) { return a.name < b.name; });

    pdf_obj *root = pdf_dict_get(ctx, pdf_trailer(ctx, pdf), PDF_NAME(Root));
    pdf_obj *names = pdf_dict_get(ctx, root, PDF_NAME(Names));
    if (!names) {
        names = pdf_new_dict(ctx, pdf, 1);
        pdf_dict_put_drop(ctx, root, PDF_NAME(Names), names);
    }
    pdf_obj *tree = pdf_dict_get(ctx, names, PDF_NAME(EmbeddedFiles));
    if (!tree) {
        tree = pdf_new_dict(ctx, pdf, 1);
        pdf_dict_put_drop(ctx, names, PDF_NAME(EmbeddedFiles), tree);
    }

    for (EmbeddedEntry &entry : entries)
        entry.spec = pdf_keep_obj(ctx, entry.spec);

    pdf_obj *array = pdf_new_array(ctx, pdf, int(entries.size()) * 2);
    for (const EmbeddedEntry &entry : entries) {
        pdf_array_push_drop(ctx, array, pdf_new_text_string(ctx, entry.name.constData()));
        pdf_array_push(ctx, array, entry.spec);
    }
    pdf_dict_del(ctx, tree, PDF_NAME(Kids));
    pdf_dict_put_drop(ctx, tree, PDF_NAME(Names), array);
    if (!entries.isEmpty()) {
        pdf_obj *limits = pdf_new_array(ctx, pdf, 2);
        pdf_array_push_drop(ctx, limits,
                            pdf_new_text_string(ctx, entries.first().name.constData()));
        pdf_array_push_drop(ctx, limits,
                            pdf_new_text_string(ctx, entries.last().name.constData()));
        pdf_obj *key = pdf_new_name(ctx, "Limits");
        pdf_dict_put_drop(ctx, tree, key, limits);
        pdf_drop_obj(ctx, key);
    } else {
        pdf_dict_dels(ctx, tree, "Limits");
    }
    for (const EmbeddedEntry &entry : entries)
        pdf_drop_obj(ctx, entry.spec);
}

} // namespace

bool PdfDocument::addEmbeddedFile(const QString &name, const QByteArray &data,
                                  const QString &mimeType)
{
    if (!m_pdf || name.trimmed().isEmpty())
        return false;

    ensureStructure();
    fz_context *ctx = MuContext::forThread();
    const QByteArray fileName = name.trimmed().toUtf8();
    const QByteArray mime = (mimeType.trimmed().isEmpty()
                                 ? QStringLiteral("application/octet-stream")
                                 : mimeType.trimmed())
                                .toUtf8();
    const int64_t now = QDateTime::currentSecsSinceEpoch();
    bool added = false;

    {
        const std::lock_guard<std::recursive_mutex> guard(m_parseMutex);
        fz_buffer *buffer = nullptr;
        fz_var(buffer);
        fz_var(added);
        fz_try(ctx) {
            QList<EmbeddedEntry> entries =
                collectEmbedded(ctx, embeddedFilesRoot(ctx, m_pdf));
            for (const EmbeddedEntry &entry : entries) {
                if (entry.name == fileName)
                    fz_throw(ctx, FZ_ERROR_ARGUMENT, "an attachment with that name exists");
            }
            buffer = fz_new_buffer_from_copied_data(
                ctx, reinterpret_cast<const unsigned char *>(data.constData()),
                size_t(data.size()));
            // The checksum lets a reader notice a truncated attachment.
            pdf_obj *spec = pdf_add_embedded_file(ctx, m_pdf, fileName.constData(),
                                                  mime.constData(), buffer, now, now, 1);
            entries.append(EmbeddedEntry{ fileName, spec });
            rebuildEmbeddedTree(ctx, m_pdf, entries);
            pdf_drop_obj(ctx, spec);
            added = true;
        }
        fz_always(ctx)
            fz_drop_buffer(ctx, buffer);
        fz_catch(ctx) {
            qCWarning(lcPdf) << "Could not embed" << name << ":" << MuContext::lastError(ctx);
            return false;
        }
    }

    if (!added)
        return false;
    markEdited();
    return true;
}

bool PdfDocument::removeEmbeddedFile(const QString &name)
{
    if (!m_pdf || name.trimmed().isEmpty())
        return false;

    ensureStructure();
    fz_context *ctx = MuContext::forThread();
    const QByteArray fileName = name.trimmed().toUtf8();
    bool removed = false;

    {
        const std::lock_guard<std::recursive_mutex> guard(m_parseMutex);
        fz_var(removed);
        fz_try(ctx) {
            QList<EmbeddedEntry> entries =
                collectEmbedded(ctx, embeddedFilesRoot(ctx, m_pdf));
            const int before = int(entries.size());
            entries.erase(std::remove_if(entries.begin(), entries.end(),
                                         [&](const EmbeddedEntry &entry) {
                                             return entry.name == fileName;
                                         }),
                          entries.end());
            if (int(entries.size()) != before) {
                rebuildEmbeddedTree(ctx, m_pdf, entries);
                removed = true;
            }
        }
        fz_catch(ctx) {
            qCWarning(lcPdf) << "Could not remove attachment" << name << ":"
                             << MuContext::lastError(ctx);
            return false;
        }
    }

    if (removed)
        markEditedRequiringFullRewrite();
    return removed;
}

bool PdfDocument::renameEmbeddedFile(const QString &oldName, const QString &newName)
{
    if (!m_pdf || oldName.trimmed().isEmpty() || newName.trimmed().isEmpty())
        return false;
    if (oldName.trimmed() == newName.trimmed())
        return true;

    ensureStructure();
    fz_context *ctx = MuContext::forThread();
    const QByteArray from = oldName.trimmed().toUtf8();
    const QByteArray to = newName.trimmed().toUtf8();
    bool renamed = false;

    {
        const std::lock_guard<std::recursive_mutex> guard(m_parseMutex);
        fz_var(renamed);
        fz_try(ctx) {
            QList<EmbeddedEntry> entries =
                collectEmbedded(ctx, embeddedFilesRoot(ctx, m_pdf));
            EmbeddedEntry *target = nullptr;
            for (EmbeddedEntry &entry : entries) {
                if (entry.name == to)
                    fz_throw(ctx, FZ_ERROR_ARGUMENT, "an attachment with that name exists");
                if (entry.name == from)
                    target = &entry;
            }
            if (target) {
                target->name = to;
                // The name-tree key and the file spec's own F/UF entries
                // are separate copies; updating only the key leaves other
                // readers showing the old name.
                pdf_dict_put_text_string(ctx, target->spec, PDF_NAME(F), to.constData());
                pdf_obj *unicodeKey = pdf_new_name(ctx, "UF");
                pdf_dict_put_text_string(ctx, target->spec, unicodeKey, to.constData());
                pdf_drop_obj(ctx, unicodeKey);
                rebuildEmbeddedTree(ctx, m_pdf, entries);
                renamed = true;
            }
        }
        fz_catch(ctx) {
            qCWarning(lcPdf) << "Could not rename attachment" << oldName << ":"
                             << MuContext::lastError(ctx);
            return false;
        }
    }

    if (renamed)
        markEdited();
    return renamed;
}


// --- XMP, viewer preferences, preflight stats, embedded images ------------

namespace {

pdf_obj *catalog(fz_context *ctx, pdf_document *pdf)
{
    return pdf_dict_get(ctx, pdf_trailer(ctx, pdf), PDF_NAME(Root));
}

void putName(fz_context *ctx, pdf_obj *dict, const char *key, const char *value)
{
    pdf_obj *keyObj = pdf_new_name(ctx, key);
    pdf_dict_put_drop(ctx, dict, keyObj, pdf_new_name(ctx, value));
    pdf_drop_obj(ctx, keyObj);
}

void putBool(fz_context *ctx, pdf_obj *dict, const char *key, bool value)
{
    pdf_obj *keyObj = pdf_new_name(ctx, key);
    pdf_dict_put(ctx, dict, keyObj, value ? PDF_TRUE : PDF_FALSE);
    pdf_drop_obj(ctx, keyObj);
}

bool dictBool(fz_context *ctx, pdf_obj *dict, const char *key)
{
    pdf_obj *value = dict ? pdf_dict_gets(ctx, dict, key) : nullptr;
    return value && pdf_to_bool(ctx, value) != 0;
}

QString dictName(fz_context *ctx, pdf_obj *dict, const char *key)
{
    pdf_obj *value = dict ? pdf_dict_gets(ctx, dict, key) : nullptr;
    const char *name = value ? pdf_to_name(ctx, value) : nullptr;
    return name ? QString::fromUtf8(name) : QString();
}

/// Resources are inheritable from the Pages node.
pdf_obj *inheritableDict(fz_context *ctx, pdf_obj *pageObject, const char *key)
{
    for (pdf_obj *node = pageObject; node; node = pdf_dict_gets(ctx, node, "Parent")) {
        if (pdf_obj *value = pdf_dict_gets(ctx, node, key))
            return value;
    }
    return nullptr;
}

struct ResourceWalk
{
    QSet<int> visitedObjects;
    QStringList fonts;
    QList<EmbeddedImage> images;
    bool decodeImages = false;
    qint64 maxPixels = 0;
    int pageIndex = -1;
};

QImage pixmapToQImage(fz_context *ctx, fz_pixmap *pixmap, const QString &colorSpace)
{
    const int width = fz_pixmap_width(ctx, pixmap);
    const int height = fz_pixmap_height(ctx, pixmap);
    const int components = fz_pixmap_components(ctx, pixmap);
    const int alpha = fz_pixmap_alpha(ctx, pixmap);
    const int stride = fz_pixmap_stride(ctx, pixmap);
    const unsigned char *samples = fz_pixmap_samples(ctx, pixmap);
    if (width <= 0 || height <= 0 || !samples || components <= 0)
        return {};

    const int colour = components - alpha;
    const bool cmyk = colorSpace.contains(QStringLiteral("CMYK"), Qt::CaseInsensitive)
        || colour == 4;
    QImage image(width, height, QImage::Format_ARGB32);
    for (int y = 0; y < height; ++y) {
        const unsigned char *row = samples + qsizetype(y) * stride;
        auto *out = reinterpret_cast<QRgb *>(image.scanLine(y));
        for (int x = 0; x < width; ++x) {
            const unsigned char *pixel = row + qsizetype(x) * components;
            int r = 0, g = 0, b = 0;
            if (cmyk && colour >= 4) {
                r = 255 - qMin(255, pixel[0] + pixel[3]);
                g = 255 - qMin(255, pixel[1] + pixel[3]);
                b = 255 - qMin(255, pixel[2] + pixel[3]);
            } else if (colour >= 3) {
                const bool bgr = colorSpace.contains(QStringLiteral("BGR"), Qt::CaseInsensitive);
                r = bgr ? pixel[2] : pixel[0];
                g = pixel[1];
                b = bgr ? pixel[0] : pixel[2];
            } else {
                r = g = b = pixel[0];
            }
            const int a = alpha ? pixel[components - 1] : 255;
            out[x] = qRgba(r, g, b, a);
        }
    }
    return image;
}

void walkResources(fz_context *ctx, pdf_document *pdf, pdf_obj *resources, ResourceWalk &walk,
                   int depth = 0)
{
    if (!resources || depth > 16)
        return;

    if (pdf_obj *fonts = pdf_dict_gets(ctx, resources, "Font")) {
        const int count = pdf_dict_len(ctx, fonts);
        for (int index = 0; index < count; ++index) {
            pdf_obj *font = pdf_dict_get_val(ctx, fonts, index);
            QString base = dictName(ctx, font, "BaseFont");
            // Subset fonts carry a six-letter tag: ABCDEF+Helvetica.
            if (base.size() > 7 && base.at(6) == QLatin1Char('+'))
                base = base.mid(7);
            if (!base.isEmpty() && !walk.fonts.contains(base))
                walk.fonts.append(base);
        }
    }

    pdf_obj *xobjects = pdf_dict_gets(ctx, resources, "XObject");
    if (!xobjects)
        return;
    const int count = pdf_dict_len(ctx, xobjects);
    for (int index = 0; index < count; ++index) {
        pdf_obj *object = pdf_dict_get_val(ctx, xobjects, index);
        const int number = pdf_to_num(ctx, object);
        if (number != 0) {
            if (walk.visitedObjects.contains(number))
                continue;
            walk.visitedObjects.insert(number);
        }
        const QString subtype = dictName(ctx, object, "Subtype");
        if (subtype == QStringLiteral("Form")) {
            walkResources(ctx, pdf, pdf_dict_gets(ctx, object, "Resources"), walk, depth + 1);
            continue;
        }
        if (subtype != QStringLiteral("Image"))
            continue;

        EmbeddedImage info;
        info.pageIndex = walk.pageIndex;
        info.objectNumber = number;
        info.width = pdf_to_int(ctx, pdf_dict_gets(ctx, object, "Width"));
        info.height = pdf_to_int(ctx, pdf_dict_gets(ctx, object, "Height"));
        info.bitsPerComponent = pdf_to_int(ctx, pdf_dict_gets(ctx, object, "BitsPerComponent"));
        pdf_obj *space = pdf_dict_gets(ctx, object, "ColorSpace");
        if (space && pdf_is_name(ctx, space))
            info.colorSpace = QString::fromUtf8(pdf_to_name(ctx, space));
        else if (space && pdf_is_array(ctx, space) && pdf_array_len(ctx, space) > 0)
            info.colorSpace = QString::fromUtf8(pdf_to_name(ctx, pdf_array_get(ctx, space, 0)));

        if (walk.decodeImages && info.width > 0 && info.height > 0
            && qint64(info.width) * info.height <= walk.maxPixels) {
            fz_image *image = nullptr;
            fz_pixmap *pixmap = nullptr;
            fz_var(image);
            fz_var(pixmap);
            fz_try(ctx) {
                image = pdf_load_image(ctx, pdf, object);
                if (image)
                    pixmap = fz_get_unscaled_pixmap_from_image(ctx, image);
            }
            fz_catch(ctx)
                pixmap = nullptr;
            if (pixmap) {
                info.image = pixmapToQImage(ctx, pixmap, info.colorSpace);
                fz_drop_pixmap(ctx, pixmap);
            }
            if (image)
                fz_drop_image(ctx, image);
        }
        walk.images.append(info);
    }
}

} // namespace

QByteArray PdfDocument::xmpMetadata() const
{
    if (!m_pdf)
        return {};
    fz_context *ctx = MuContext::forThread();
    const std::lock_guard<std::recursive_mutex> guard(m_parseMutex);

    fz_buffer *buffer = nullptr;
    unsigned char *copy = nullptr;
    size_t length = 0;
    fz_var(buffer);
    fz_var(copy);
    fz_var(length);
    fz_try(ctx) {
        pdf_obj *metadata = pdf_dict_get(ctx, catalog(ctx, m_pdf), PDF_NAME(Metadata));
        if (metadata && pdf_is_stream(ctx, metadata)) {
            buffer = pdf_load_stream(ctx, metadata);
            unsigned char *data = nullptr;
            length = fz_buffer_storage(ctx, buffer, &data);
            if (data && length > 0) {
                copy = static_cast<unsigned char *>(fz_malloc(ctx, length));
                memcpy(copy, data, length);
            }
        }
    }
    fz_always(ctx)
        fz_drop_buffer(ctx, buffer);
    fz_catch(ctx)
        return {};

    QByteArray bytes;
    if (copy) {
        bytes = QByteArray(reinterpret_cast<const char *>(copy), qsizetype(length));
        fz_free(ctx, copy);
    }
    return bytes;
}

void PdfDocument::setXmpMetadata(const QByteArray &xmp)
{
    pdf_document *pdf = requirePdf();
    fz_context *ctx = MuContext::forThread();
    {
        const std::lock_guard<std::recursive_mutex> guard(m_parseMutex);
        fz_buffer *buffer = nullptr;
        fz_var(buffer);
        fz_try(ctx) {
            pdf_obj *root = catalog(ctx, pdf);
            if (xmp.isEmpty()) {
                pdf_dict_del(ctx, root, PDF_NAME(Metadata));
            } else {
                buffer = fz_new_buffer_from_copied_data(
                    ctx, reinterpret_cast<const unsigned char *>(xmp.constData()),
                    size_t(xmp.size()));
                pdf_obj *stream = pdf_add_stream(ctx, pdf, buffer, nullptr, 0);
                putName(ctx, stream, "Type", "Metadata");
                putName(ctx, stream, "Subtype", "XML");
                pdf_dict_put_drop(ctx, root, PDF_NAME(Metadata), stream);
            }
        }
        fz_always(ctx)
            fz_drop_buffer(ctx, buffer);
        fz_catch(ctx)
            MuContext::raise(ctx, QStringLiteral("Could not update XMP metadata"));
    }
    markEdited();
}

ViewerPreferences PdfDocument::viewerPreferences() const
{
    ViewerPreferences preferences;
    if (!m_pdf)
        return preferences;
    fz_context *ctx = MuContext::forThread();
    const std::lock_guard<std::recursive_mutex> guard(m_parseMutex);
    fz_try(ctx) {
        pdf_obj *root = catalog(ctx, m_pdf);
        const QString mode = dictName(ctx, root, "PageMode");
        if (mode == QStringLiteral("UseOutlines"))
            preferences.pageMode = ViewerPreferences::PageMode::Outline;
        else if (mode == QStringLiteral("UseThumbs"))
            preferences.pageMode = ViewerPreferences::PageMode::Thumbnails;
        else if (mode == QStringLiteral("FullScreen"))
            preferences.pageMode = ViewerPreferences::PageMode::FullScreen;
        else if (mode == QStringLiteral("UseOC"))
            preferences.pageMode = ViewerPreferences::PageMode::Layers;
        else if (mode == QStringLiteral("UseAttachments"))
            preferences.pageMode = ViewerPreferences::PageMode::Attachments;

        const QString layout = dictName(ctx, root, "PageLayout");
        if (layout == QStringLiteral("OneColumn"))
            preferences.pageLayout = ViewerPreferences::PageLayout::OneColumn;
        else if (layout == QStringLiteral("TwoColumnLeft"))
            preferences.pageLayout = ViewerPreferences::PageLayout::TwoColumnLeft;
        else if (layout == QStringLiteral("TwoColumnRight"))
            preferences.pageLayout = ViewerPreferences::PageLayout::TwoColumnRight;
        else if (layout == QStringLiteral("TwoPageLeft"))
            preferences.pageLayout = ViewerPreferences::PageLayout::TwoPageLeft;
        else if (layout == QStringLiteral("TwoPageRight"))
            preferences.pageLayout = ViewerPreferences::PageLayout::TwoPageRight;

        pdf_obj *prefs = pdf_dict_gets(ctx, root, "ViewerPreferences");
        preferences.displayDocTitle = dictBool(ctx, prefs, "DisplayDocTitle");
        preferences.hideToolbar = dictBool(ctx, prefs, "HideToolbar");
        preferences.hideMenuBar = dictBool(ctx, prefs, "HideMenubar");
        preferences.fitWindow = dictBool(ctx, prefs, "FitWindow");
        preferences.centerWindow = dictBool(ctx, prefs, "CenterWindow");
    }
    fz_catch(ctx) {
        qCWarning(lcPdf) << "Could not read viewer preferences:" << MuContext::lastError(ctx);
    }
    return preferences;
}

void PdfDocument::setViewerPreferences(const ViewerPreferences &preferences)
{
    pdf_document *pdf = requirePdf();
    fz_context *ctx = MuContext::forThread();
    {
        const std::lock_guard<std::recursive_mutex> guard(m_parseMutex);
        fz_try(ctx) {
            pdf_obj *root = catalog(ctx, pdf);
            const char *mode = nullptr;
            switch (preferences.pageMode) {
            case ViewerPreferences::PageMode::None: mode = "UseNone"; break;
            case ViewerPreferences::PageMode::Outline: mode = "UseOutlines"; break;
            case ViewerPreferences::PageMode::Thumbnails: mode = "UseThumbs"; break;
            case ViewerPreferences::PageMode::FullScreen: mode = "FullScreen"; break;
            case ViewerPreferences::PageMode::Layers: mode = "UseOC"; break;
            case ViewerPreferences::PageMode::Attachments: mode = "UseAttachments"; break;
            }
            putName(ctx, root, "PageMode", mode);

            const char *layout = nullptr;
            switch (preferences.pageLayout) {
            case ViewerPreferences::PageLayout::Single: layout = "SinglePage"; break;
            case ViewerPreferences::PageLayout::OneColumn: layout = "OneColumn"; break;
            case ViewerPreferences::PageLayout::TwoColumnLeft: layout = "TwoColumnLeft"; break;
            case ViewerPreferences::PageLayout::TwoColumnRight: layout = "TwoColumnRight"; break;
            case ViewerPreferences::PageLayout::TwoPageLeft: layout = "TwoPageLeft"; break;
            case ViewerPreferences::PageLayout::TwoPageRight: layout = "TwoPageRight"; break;
            }
            putName(ctx, root, "PageLayout", layout);

            pdf_obj *prefs = pdf_dict_gets(ctx, root, "ViewerPreferences");
            if (!prefs) {
                prefs = pdf_new_dict(ctx, pdf, 5);
                pdf_obj *key = pdf_new_name(ctx, "ViewerPreferences");
                pdf_dict_put_drop(ctx, root, key, prefs);
                pdf_drop_obj(ctx, key);
                // put_drop dropped our reference; fetch the stored dict back.
                prefs = pdf_dict_gets(ctx, root, "ViewerPreferences");
            }
            putBool(ctx, prefs, "DisplayDocTitle", preferences.displayDocTitle);
            putBool(ctx, prefs, "HideToolbar", preferences.hideToolbar);
            putBool(ctx, prefs, "HideMenubar", preferences.hideMenuBar);
            putBool(ctx, prefs, "FitWindow", preferences.fitWindow);
            putBool(ctx, prefs, "CenterWindow", preferences.centerWindow);
        }
        fz_catch(ctx)
            MuContext::raise(ctx, QStringLiteral("Could not update viewer preferences"));
    }
    markEdited();
}

QList<EmbeddedImage> PdfDocument::embeddedImages(int pageIndex, qint64 maxPixels) const
{
    if (!m_pdf || pageIndex < 0 || pageIndex >= m_pageCount)
        return {};
    fz_context *ctx = MuContext::forThread();
    const std::lock_guard<std::recursive_mutex> guard(m_parseMutex);

    ResourceWalk walk;
    walk.decodeImages = true;
    walk.maxPixels = maxPixels;
    walk.pageIndex = pageIndex;
    fz_try(ctx) {
        pdf_obj *pageObject = pdf_lookup_page_obj(ctx, m_pdf, pageIndex);
        walkResources(ctx, m_pdf, inheritableDict(ctx, pageObject, "Resources"), walk);
        // Stamp pictures live in annotation appearance resources, not the
        // page's, and extracting those is half the point of the feature.
        pdf_page *page = nullptr;
        fz_var(page);
        fz_try(ctx) {
            page = pdf_load_page(ctx, m_pdf, pageIndex);
            for (pdf_annot *annot = pdf_first_annot(ctx, page); annot;
                 annot = pdf_next_annot(ctx, annot)) {
                pdf_obj *appearance =
                    pdf_dict_gets(ctx, pdf_annot_obj(ctx, annot), "AP");
                pdf_obj *normal = appearance ? pdf_dict_gets(ctx, appearance, "N") : nullptr;
                if (normal && pdf_is_dict(ctx, normal))
                    walkResources(ctx, m_pdf, pdf_dict_gets(ctx, normal, "Resources"), walk);
                else if (normal && pdf_is_stream(ctx, normal))
                    walkResources(ctx, m_pdf, pdf_dict_gets(ctx, normal, "Resources"), walk);
            }
        }
        fz_always(ctx)
            fz_drop_page(ctx, reinterpret_cast<fz_page *>(page));
        fz_catch(ctx)
            fz_rethrow(ctx);
    }
    fz_catch(ctx) {
        qCWarning(lcPdf) << "Could not list images on page" << pageIndex + 1 << ":"
                         << MuContext::lastError(ctx);
    }
    return walk.images;
}

DocumentStats PdfDocument::stats() const
{
    DocumentStats result;
    result.pageCount = m_pageCount;
    result.encrypted = m_encrypted;
    result.hasOutline = !m_outline.isEmpty();
    for (const QSizeF &size : m_pageSizes) {
        if (!result.pageSizes.contains(size))
            result.pageSizes.append(size);
    }
    if (!m_pdf)
        return result;

    result.embeddedFileCount = int(embeddedFiles().size());
    result.layerCount = int(layers().size());
    result.formFieldCount = int(forms::all(*this).size());

    fz_context *ctx = MuContext::forThread();
    const std::lock_guard<std::recursive_mutex> guard(m_parseMutex);

    ResourceWalk walk;
    fz_try(ctx) {
        pdf_obj *root = catalog(ctx, m_pdf);
        pdf_obj *names = pdf_dict_get(ctx, root, PDF_NAME(Names));
        result.hasJavaScript = pdf_dict_get(ctx, names, PDF_NAME(JavaScript)) != nullptr
            || pdf_dict_gets(ctx, root, "OpenAction") != nullptr;

        int index = 0;
        fz_var(index);
        for (; index < m_pageCount; ++index) {
            pdf_obj *pageObject = pdf_lookup_page_obj(ctx, m_pdf, index);
            walk.pageIndex = index;
            walkResources(ctx, m_pdf, inheritableDict(ctx, pageObject, "Resources"), walk);

            pdf_page *page = nullptr;
            fz_var(page);
            fz_try(ctx) {
                page = pdf_load_page(ctx, m_pdf, index);
                for (pdf_annot *annot = pdf_first_annot(ctx, page); annot;
                     annot = pdf_next_annot(ctx, annot))
                    ++result.annotationCount;
            }
            fz_always(ctx)
                fz_drop_page(ctx, reinterpret_cast<fz_page *>(page));
            fz_catch(ctx)
                fz_rethrow(ctx);
        }
    }
    fz_catch(ctx) {
        qCWarning(lcPdf) << "Could not collect document statistics:" << MuContext::lastError(ctx);
    }
    result.fonts = walk.fonts;
    result.fonts.sort();
    result.imageCount = int(walk.images.size());
    return result;
}



// --- Fonts ------------------------------------------------------------------

namespace {

bool fontIsEmbedded(fz_context *ctx, pdf_obj *font)
{
    pdf_obj *descriptor = pdf_dict_gets(ctx, font, "FontDescriptor");
    if (!descriptor) {
        // Type0 fonts keep the descriptor on their CID descendant.
        pdf_obj *descendants = pdf_dict_gets(ctx, font, "DescendantFonts");
        if (descendants && pdf_is_array(ctx, descendants) && pdf_array_len(ctx, descendants) > 0)
            descriptor = pdf_dict_gets(ctx, pdf_array_get(ctx, descendants, 0), "FontDescriptor");
    }
    if (!descriptor)
        return false;
    return pdf_dict_gets(ctx, descriptor, "FontFile") != nullptr
        || pdf_dict_gets(ctx, descriptor, "FontFile2") != nullptr
        || pdf_dict_gets(ctx, descriptor, "FontFile3") != nullptr;
}

void walkFonts(fz_context *ctx, pdf_obj *resources, QList<FontInfo> &out,
               QSet<int> &visited, int depth = 0)
{
    if (!resources || depth > 16)
        return;
    if (pdf_obj *fonts = pdf_dict_gets(ctx, resources, "Font")) {
        const int count = pdf_dict_len(ctx, fonts);
        for (int index = 0; index < count; ++index) {
            pdf_obj *font = pdf_dict_get_val(ctx, fonts, index);
            const int number = pdf_to_num(ctx, font);
            if (number != 0) {
                if (visited.contains(number))
                    continue;
                visited.insert(number);
            }
            FontInfo info;
            QString base = dictName(ctx, font, "BaseFont");
            if (base.size() > 7 && base.at(6) == QLatin1Char('+')) {
                info.subset = true;
                base = base.mid(7);
            }
            info.name = base;
            info.type = dictName(ctx, font, "Subtype");
            info.embedded = fontIsEmbedded(ctx, font);
            if (info.name.isEmpty())
                continue;
            const bool duplicate = std::any_of(
                out.cbegin(), out.cend(), [&info](const FontInfo &other) {
                    return other.name == info.name && other.type == info.type
                        && other.embedded == info.embedded && other.subset == info.subset;
                });
            if (!duplicate)
                out.append(info);
        }
    }
    pdf_obj *xobjects = pdf_dict_gets(ctx, resources, "XObject");
    if (!xobjects)
        return;
    const int count = pdf_dict_len(ctx, xobjects);
    for (int index = 0; index < count; ++index) {
        pdf_obj *object = pdf_dict_get_val(ctx, xobjects, index);
        if (dictName(ctx, object, "Subtype") == QStringLiteral("Form"))
            walkFonts(ctx, pdf_dict_gets(ctx, object, "Resources"), out, visited, depth + 1);
    }
}

} // namespace

QList<FontInfo> PdfDocument::fonts() const
{
    QList<FontInfo> result;
    if (!m_pdf)
        return result;
    fz_context *ctx = MuContext::forThread();
    const std::lock_guard<std::recursive_mutex> guard(m_parseMutex);
    QSet<int> visited;
    fz_try(ctx) {
        for (int index = 0; index < m_pageCount; ++index) {
            pdf_obj *pageObject = pdf_lookup_page_obj(ctx, m_pdf, index);
            walkFonts(ctx, inheritableDict(ctx, pageObject, "Resources"), result, visited);
        }
        // Form fields draw with the AcroForm default resources, which no
        // page references until a field is filled in.
        pdf_obj *root = catalog(ctx, m_pdf);
        pdf_obj *acroform = pdf_dict_get(ctx, root, PDF_NAME(AcroForm));
        if (acroform)
            walkFonts(ctx, pdf_dict_gets(ctx, acroform, "DR"), result, visited);
    }
    fz_catch(ctx) {
        qCWarning(lcPdf) << "Could not list fonts:" << MuContext::lastError(ctx);
    }
    std::sort(result.begin(), result.end(), [](const FontInfo &a, const FontInfo &b) {
        return a.name.compare(b.name, Qt::CaseInsensitive) < 0;
    });
    return result;
}

// --- Document JavaScript ------------------------------------------------------

namespace {

struct ScriptEntry
{
    QByteArray name;
    pdf_obj *action = nullptr; ///< Borrowed; keep before rebuilding the tree.
};

QList<ScriptEntry> collectScripts(fz_context *ctx, pdf_document *pdf)
{
    QList<ScriptEntry> entries;
    pdf_obj *root = catalog(ctx, pdf);
    pdf_obj *names = pdf_dict_get(ctx, root, PDF_NAME(Names));
    pdf_obj *tree = names ? pdf_dict_get(ctx, names, PDF_NAME(JavaScript)) : nullptr;
    pdf_obj *array = tree ? pdf_dict_get(ctx, tree, PDF_NAME(Names)) : nullptr;
    if (array && pdf_is_array(ctx, array)) {
        const int count = pdf_array_len(ctx, array);
        for (int index = 0; index + 1 < count && entries.size() < 10000; index += 2) {
            const char *key = pdf_to_text_string(ctx, pdf_array_get(ctx, array, index));
            entries.append(ScriptEntry{ key ? QByteArray(key) : QByteArray(),
                                        pdf_array_get(ctx, array, index + 1) });
        }
    }
    return entries;
}

/// Rewrites the JavaScript name tree as one sorted leaf, like the
/// embedded-files tree. Caller holds the parse lock and is inside fz_try.
void rebuildScriptTree(fz_context *ctx, pdf_document *pdf, QList<ScriptEntry> entries)
{
    std::sort(entries.begin(), entries.end(),
              [](const ScriptEntry &a, const ScriptEntry &b) { return a.name < b.name; });
    pdf_obj *root = catalog(ctx, pdf);
    pdf_obj *names = pdf_dict_get(ctx, root, PDF_NAME(Names));
    if (!names) {
        names = pdf_new_dict(ctx, pdf, 1);
        pdf_dict_put_drop(ctx, root, PDF_NAME(Names), names);
        names = pdf_dict_get(ctx, root, PDF_NAME(Names));
    }
    pdf_obj *tree = pdf_dict_get(ctx, names, PDF_NAME(JavaScript));
    if (!tree) {
        tree = pdf_new_dict(ctx, pdf, 1);
        pdf_dict_put_drop(ctx, names, PDF_NAME(JavaScript), tree);
        tree = pdf_dict_get(ctx, names, PDF_NAME(JavaScript));
    }
    for (ScriptEntry &entry : entries)
        entry.action = pdf_keep_obj(ctx, entry.action);
    pdf_obj *array = pdf_new_array(ctx, pdf, int(entries.size()) * 2);
    for (const ScriptEntry &entry : entries) {
        pdf_array_push_drop(ctx, array, pdf_new_text_string(ctx, entry.name.constData()));
        pdf_array_push(ctx, array, entry.action);
    }
    pdf_dict_del(ctx, tree, PDF_NAME(Kids));
    pdf_dict_put_drop(ctx, tree, PDF_NAME(Names), array);
    for (const ScriptEntry &entry : entries)
        pdf_drop_obj(ctx, entry.action);
}

QString scriptCode(fz_context *ctx, pdf_obj *action)
{
    if (!action)
        return {};
    pdf_obj *js = pdf_dict_gets(ctx, action, "JS");
    if (!js)
        return {};
    if (const char *text = pdf_to_text_string(ctx, js))
        return QString::fromUtf8(text);
    if (pdf_is_stream(ctx, js)) {
        fz_buffer *buffer = pdf_load_stream(ctx, js);
        unsigned char *data = nullptr;
        const size_t length = buffer ? fz_buffer_storage(ctx, buffer, &data) : 0;
        const QString code = data ? QString::fromUtf8(reinterpret_cast<const char *>(data),
                                                      qsizetype(length))
                                  : QString();
        fz_drop_buffer(ctx, buffer);
        return code;
    }
    return {};
}

} // namespace

QList<JavaScriptAction> PdfDocument::javaScriptActions() const
{
    QList<JavaScriptAction> result;
    if (!m_pdf)
        return result;
    fz_context *ctx = MuContext::forThread();
    const std::lock_guard<std::recursive_mutex> guard(m_parseMutex);
    fz_try(ctx) {
        for (const ScriptEntry &entry : collectScripts(ctx, m_pdf)) {
            JavaScriptAction action;
            action.name = QString::fromUtf8(entry.name);
            action.code = scriptCode(ctx, entry.action);
            result.append(action);
        }
    }
    fz_catch(ctx) {
        qCWarning(lcPdf) << "Could not list JavaScript:" << MuContext::lastError(ctx);
        return {};
    }
    return result;
}

bool PdfDocument::addJavaScript(const QString &name, const QString &code)
{
    if (!m_pdf || name.trimmed().isEmpty())
        return false;
    ensureStructure();
    fz_context *ctx = MuContext::forThread();
    const QByteArray key = name.trimmed().toUtf8();
    const QByteArray source = code.toUtf8();
    bool added = false;
    {
        const std::lock_guard<std::recursive_mutex> guard(m_parseMutex);
        fz_var(added);
        fz_try(ctx) {
            QList<ScriptEntry> entries = collectScripts(ctx, m_pdf);
            entries.erase(std::remove_if(entries.begin(), entries.end(),
                                         [&](const ScriptEntry &entry) {
                                             return entry.name == key;
                                         }),
                          entries.end());
            pdf_obj *action = pdf_add_new_dict(ctx, m_pdf, 2);
            pdf_obj *typeKey = pdf_new_name(ctx, "S");
            pdf_dict_put_drop(ctx, action, typeKey, pdf_new_name(ctx, "JavaScript"));
            pdf_drop_obj(ctx, typeKey);
            pdf_obj *jsKey = pdf_new_name(ctx, "JS");
            pdf_dict_put_text_string(ctx, action, jsKey, source.constData());
            pdf_drop_obj(ctx, jsKey);
            entries.append(ScriptEntry{ key, action });
            rebuildScriptTree(ctx, m_pdf, entries);
            pdf_drop_obj(ctx, action);
            added = true;
        }
        fz_catch(ctx) {
            qCWarning(lcPdf) << "Could not add JavaScript:" << MuContext::lastError(ctx);
            return false;
        }
    }
    if (added)
        markEdited();
    return added;
}

bool PdfDocument::removeJavaScript(const QString &name)
{
    if (!m_pdf || name.trimmed().isEmpty())
        return false;
    ensureStructure();
    fz_context *ctx = MuContext::forThread();
    const QByteArray key = name.trimmed().toUtf8();
    bool removed = false;
    {
        const std::lock_guard<std::recursive_mutex> guard(m_parseMutex);
        fz_var(removed);
        fz_try(ctx) {
            QList<ScriptEntry> entries = collectScripts(ctx, m_pdf);
            const int before = int(entries.size());
            entries.erase(std::remove_if(entries.begin(), entries.end(),
                                         [&](const ScriptEntry &entry) {
                                             return entry.name == key;
                                         }),
                          entries.end());
            if (int(entries.size()) != before) {
                rebuildScriptTree(ctx, m_pdf, entries);
                removed = true;
            }
        }
        fz_catch(ctx) {
            qCWarning(lcPdf) << "Could not remove JavaScript:" << MuContext::lastError(ctx);
            return false;
        }
    }
    if (removed)
        markEditedRequiringFullRewrite();
    return removed;
}

int PdfDocument::removeAllJavaScript()
{
    if (!m_pdf)
        return 0;
    ensureStructure();
    fz_context *ctx = MuContext::forThread();
    int removed = 0;
    {
        const std::lock_guard<std::recursive_mutex> guard(m_parseMutex);
        fz_var(removed);
        fz_try(ctx) {
            removed = int(collectScripts(ctx, m_pdf).size());
            pdf_obj *root = catalog(ctx, m_pdf);
            pdf_obj *names = pdf_dict_get(ctx, root, PDF_NAME(Names));
            if (names)
                pdf_dict_del(ctx, names, PDF_NAME(JavaScript));
            // Scripts also hide in open/additional actions; removing only
            // the name tree would leave them running on open.
            pdf_dict_dels(ctx, root, "OpenAction");
            pdf_dict_del(ctx, root, PDF_NAME(AA));
            for (int index = 0; index < m_pageCount; ++index) {
                pdf_obj *pageObject = pdf_lookup_page_obj(ctx, m_pdf, index);
                if (pageObject)
                    pdf_dict_del(ctx, pageObject, PDF_NAME(AA));
            }
        }
        fz_catch(ctx) {
            qCWarning(lcPdf) << "Could not remove JavaScript:" << MuContext::lastError(ctx);
            return 0;
        }
    }
    if (removed > 0)
        markEditedRequiringFullRewrite();
    return removed;
}

} // namespace sweet::core
