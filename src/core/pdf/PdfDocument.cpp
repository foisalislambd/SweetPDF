#include "core/pdf/PdfDocument.h"

#include "core/pdf/Geometry.h"
#include "core/pdf/MuContext.h"
#include "core/pdf/MuVersion.h"
#include "core/pdf/PdfAnnotations.h"
#include "core/util/Logging.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QSaveFile>
#include <QTemporaryFile>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>

namespace sweet::core {
namespace {

QString metadataValue(fz_context *ctx, fz_document *document, const char *key)
{
    // Long titles and keyword lists exist; a fixed 1 KiB buffer silently
    // truncated them, and a later setInfo() wrote the truncation back.
    QByteArray buffer(1024, '\0');
    for (;;) {
        int written = 0;
        fz_var(written);
        fz_try(ctx)
            written = fz_lookup_metadata(ctx, document, key, buffer.data(), int(buffer.size()));
        fz_catch(ctx)
            written = -1;
        if (written <= 0)
            return {};
        if (written < buffer.size())
            return QString::fromUtf8(buffer.constData());
        if (buffer.size() >= 1024 * 1024)
            return QString::fromUtf8(buffer.constData());
        buffer.resize(buffer.size() * 4);
    }
}

int resolveOutlinePage(fz_context *ctx, fz_document *document, fz_outline *item)
{
    if (item->page.page >= 0)
        return item->page.page;
    if (!item->uri)
        return -1;

    fz_link_dest dest{};
    fz_try(ctx)
        dest = fz_resolve_link_dest(ctx, document, item->uri);
    fz_catch(ctx)
        return -1;
    return dest.loc.page;
}

QList<OutlineNode> convertOutline(fz_context *ctx, fz_document *document, fz_outline *first,
                                  int depth = 0)
{
    QList<OutlineNode> nodes;
    // Outline nesting is attacker-controlled; unbounded recursion overflows
    // the stack on a crafted file. Real outlines are nowhere near this deep.
    if (depth > 64)
        return nodes;
    for (fz_outline *item = first; item; item = item->next) {
        OutlineNode node;
        node.title = item->title ? QString::fromUtf8(item->title) : QString();
        node.uri = item->uri ? QString::fromUtf8(item->uri) : QString();
        node.openByDefault = item->is_open != 0;
        node.bold = (item->flags & FZ_OUTLINE_FLAG_BOLD) != 0;
        node.italic = (item->flags & FZ_OUTLINE_FLAG_ITALIC) != 0;
        if (item->r != 0 || item->g != 0 || item->b != 0)
            node.color = QColor(int(item->r), int(item->g), int(item->b));
        node.pageIndex = resolveOutlinePage(ctx, document, item);
        node.pageOffset = QPointF(item->x, item->y);
        node.children = convertOutline(ctx, document, item->down, depth + 1);
        nodes.append(std::move(node));
    }
    return nodes;
}

} // namespace

PdfDocument::PdfDocument(fz_document *document, QString path, QByteArray backingBytes,
                         bool encrypted)
    : m_document(document)
    , m_backingBytes(std::move(backingBytes))
    , m_filePath(std::move(path))
    , m_encrypted(encrypted)
{
    fz_context *ctx = MuContext::forThread();
    m_pdf = pdf_specifics(ctx, m_document);

    fz_try(ctx)
        m_pageCount = fz_count_pages(ctx, m_document);
    fz_catch(ctx)
        MuContext::raise(ctx, QStringLiteral("Could not count the pages of the document"));

    // Encryption state is captured by the caller before authentication:
    // fz_needs_password() reports "not yet authenticated", so asking here,
    // after open() already supplied the password, would say "not encrypted"
    // for a document that very much is.
    if (!m_encrypted)
        m_encrypted = fz_needs_password(ctx, m_document) != 0;
    m_pages.resize(m_pageCount);

    readPageSizes();
    readPermissions();
    readInfo();
    readOutline();
}

PdfDocument::~PdfDocument()
{
    {
        const std::lock_guard<std::mutex> guard(m_pageMutex);
        m_pages.clear();
    }
    if (m_document) {
        fz_drop_document(MuContext::forThread(), m_document);
        m_document = nullptr;
    }
}

std::shared_ptr<PdfDocument> PdfDocument::open(const QString &path, const QString &password)
{
    fz_context *ctx = MuContext::forThread();
    const QByteArray nativePath = path.toUtf8();

    fz_document *document = nullptr;
    fz_try(ctx)
        document = fz_open_document(ctx, nativePath.constData());
    fz_catch(ctx)
        MuContext::raise(ctx, QStringLiteral("Could not open %1").arg(QFileInfo(path).fileName()));

    const bool encrypted = fz_needs_password(ctx, document) != 0;
    if (encrypted) {
        const QByteArray utf8 = password.toUtf8();
        if (!fz_authenticate_password(ctx, document, utf8.constData())) {
            fz_drop_document(ctx, document);
            throw MuError(QStringLiteral("The document is password protected"));
        }
    }

    return adopt(document, path, {}, encrypted);
}

std::shared_ptr<PdfDocument> PdfDocument::adopt(fz_document *document, QString path,
                                                QByteArray backingBytes, bool encrypted)
{
    // Cannot use make_shared: the constructor is private. The constructor
    // reads page sizes, metadata and the outline, any of which can throw;
    // the MuPDF document must not leak when it does.
    try {
        return std::shared_ptr<PdfDocument>(
            new PdfDocument(document, std::move(path), std::move(backingBytes), encrypted));
    } catch (...) {
        fz_drop_document(MuContext::forThread(), document);
        throw;
    }
}

std::shared_ptr<PdfDocument> PdfDocument::openFromBytes(QByteArray bytes, QString displayPath,
                                                        const QString &password)
{
    fz_context *ctx = MuContext::forThread();

    fz_buffer *buffer = nullptr;
    fz_stream *stream = nullptr;
    fz_document *document = nullptr;
    fz_var(buffer);
    fz_var(stream);
    fz_var(document);
    fz_try(ctx) {
        // The buffer borrows the QByteArray, which the document keeps alive.
        buffer = fz_new_buffer_from_shared_data(
            ctx, reinterpret_cast<const unsigned char *>(bytes.constData()), size_t(bytes.size()));
        stream = fz_open_buffer(ctx, buffer);
        document = fz_open_document_with_stream(ctx, "application/pdf", stream);
    }
    fz_always(ctx) {
        fz_drop_stream(ctx, stream);
        fz_drop_buffer(ctx, buffer);
    }
    fz_catch(ctx)
        MuContext::raise(ctx, QStringLiteral("Could not re-open the edited document"));

    // Structural-edit snapshots of an encrypted document are still encrypted;
    // without authenticating here every such edit failed to re-open.
    const bool encrypted = fz_needs_password(ctx, document) != 0;
    if (encrypted) {
        const QByteArray utf8 = password.toUtf8();
        if (!fz_authenticate_password(ctx, document, utf8.constData())) {
            fz_drop_document(ctx, document);
            throw MuError(QStringLiteral("The document is password protected"));
        }
    }
    return adopt(document, std::move(displayPath), std::move(bytes), encrypted);
}

std::shared_ptr<PdfDocument> PdfDocument::createEmpty(const QSizeF &pageSizePoints)
{
    if (!(pageSizePoints.width() >= 36.0 && pageSizePoints.width() <= 14400.0
          && pageSizePoints.height() >= 36.0 && pageSizePoints.height() <= 14400.0))
        throw MuError(QStringLiteral("A page must be between half an inch and 200 inches "
                                     "on each side"));
    fz_context *ctx = MuContext::forThread();

    pdf_document *pdf = nullptr;
    pdf_obj *pageObject = nullptr;
    fz_var(pdf);
    fz_var(pageObject);
    fz_try(ctx) {
        pdf = pdf_create_document(ctx);
        const fz_rect mediabox = fz_make_rect(0, 0, float(pageSizePoints.width()),
                                              float(pageSizePoints.height()));
        pageObject = pdf_add_page(ctx, pdf, mediabox, 0, nullptr, nullptr);
        pdf_insert_page(ctx, pdf, 0, pageObject);
    }
    fz_always(ctx)
        pdf_drop_obj(ctx, pageObject);
    fz_catch(ctx) {
        pdf_drop_document(ctx, pdf);
        MuContext::raise(ctx, QStringLiteral("Could not create an empty document"));
    }

    auto created = adopt(reinterpret_cast<fz_document *>(pdf), QString());
    created->m_edited = true;
    return created;
}

void PdfDocument::convertToGrayscale()
{
    pdf_document *pdf = requirePdf();
    fz_context *ctx = MuContext::forThread();
    pdf_recolor_options options{};
    options.num_comp = 1;

    {
        const std::lock_guard<std::recursive_mutex> guard(m_parseMutex);
        fz_try(ctx) {
            for (int index = 0; index < m_pageCount; ++index)
                pdf_recolor_page(ctx, pdf, index, &options);
        }
        fz_catch(ctx) {
            // Pages before the failing one are already recolored.
            markEdited();
            discardPageCaches(-1);
            MuContext::raise(ctx, QStringLiteral("Could not convert the document to grayscale"));
        }
    }
    markEdited();
    discardPageCaches(-1);
}

bool PdfDocument::needsPassword(const QString &path)
{
    fz_context *ctx = MuContext::forThread();
    const QByteArray nativePath = path.toUtf8();

    fz_document *document = nullptr;
    fz_try(ctx)
        document = fz_open_document(ctx, nativePath.constData());
    fz_catch(ctx)
        return false;

    const bool needs = fz_needs_password(ctx, document) != 0;
    fz_drop_document(ctx, document);
    return needs;
}

void PdfDocument::readPageSizes()
{
    fz_context *ctx = MuContext::forThread();
    m_pageSizes.reserve(m_pageCount);

    for (int i = 0; i < m_pageCount; ++i) {
        fz_rect bounds = fz_empty_rect;
        fz_page *page = nullptr;
        fz_var(bounds);
        fz_var(page);
        fz_try(ctx) {
            page = fz_load_page(ctx, m_document, i);
            bounds = fz_bound_page(ctx, page);
        }
        fz_always(ctx)
            fz_drop_page(ctx, page);
        fz_catch(ctx)
            bounds = fz_make_rect(0, 0, 612, 792); // US Letter fallback

        const QSizeF size = sizeOf(bounds);
        m_pageSizes.append(size);
        m_maxPageSize.setWidth(qMax(m_maxPageSize.width(), size.width()));
        m_maxPageSize.setHeight(qMax(m_maxPageSize.height(), size.height()));
    }
}

void PdfDocument::readPermissions()
{
    fz_context *ctx = MuContext::forThread();
    m_permissions.print = fz_has_permission(ctx, m_document, FZ_PERMISSION_PRINT) != 0;
    m_permissions.modify = fz_has_permission(ctx, m_document, FZ_PERMISSION_EDIT) != 0;
    m_permissions.copy = fz_has_permission(ctx, m_document, FZ_PERMISSION_COPY) != 0;
    m_permissions.annotate = fz_has_permission(ctx, m_document, FZ_PERMISSION_ANNOTATE) != 0;
    m_permissions.form = fz_has_permission(ctx, m_document, FZ_PERMISSION_FORM) != 0;
    m_permissions.assemble = fz_has_permission(ctx, m_document, FZ_PERMISSION_ASSEMBLE) != 0;
}

void PdfDocument::readInfo()
{
    // Callers must not hold the parse lock; metadata reads parse the file and
    // must not race render workers doing the same.
    const std::lock_guard<std::recursive_mutex> guard(m_parseMutex);
    fz_context *ctx = MuContext::forThread();
    m_info.title = metadataValue(ctx, m_document, FZ_META_INFO_TITLE);
    m_info.author = metadataValue(ctx, m_document, FZ_META_INFO_AUTHOR);
    m_info.subject = metadataValue(ctx, m_document, FZ_META_INFO_SUBJECT);
    m_info.keywords = metadataValue(ctx, m_document, FZ_META_INFO_KEYWORDS);
    m_info.creator = metadataValue(ctx, m_document, FZ_META_INFO_CREATOR);
    m_info.producer = metadataValue(ctx, m_document, FZ_META_INFO_PRODUCER);
    m_info.format = metadataValue(ctx, m_document, FZ_META_FORMAT);
    m_info.creationDate = metadataValue(ctx, m_document, FZ_META_INFO_CREATIONDATE);
    m_info.modificationDate = metadataValue(ctx, m_document, FZ_META_INFO_MODIFICATIONDATE);
    m_info.fileSize = QFileInfo(m_filePath).size();
}

void PdfDocument::readOutline()
{
    const std::lock_guard<std::recursive_mutex> guard(m_parseMutex);
    fz_context *ctx = MuContext::forThread();

    fz_outline *outline = nullptr;
    fz_var(outline);
    fz_try(ctx)
        outline = fz_load_outline(ctx, m_document);
    fz_catch(ctx) {
        qCWarning(lcPdf) << "Could not read the outline:" << MuContext::lastError(ctx);
        return;
    }

    if (!outline)
        return;

    m_outline = convertOutline(ctx, m_document, outline);
    fz_drop_outline(ctx, outline);
}

QSizeF PdfDocument::pageSizePoints(int index) const
{
    if (index < 0 || index >= m_pageSizes.size())
        return {};
    return m_pageSizes.at(index);
}

// --- Editing ---------------------------------------------------------------

namespace {

int permissionBits(const DocumentPermissions &permissions)
{
    int bits = 0;
    if (permissions.print)
        bits |= PDF_PERM_PRINT | PDF_PERM_PRINT_HQ;
    if (permissions.modify)
        bits |= PDF_PERM_MODIFY;
    if (permissions.copy)
        bits |= PDF_PERM_COPY;
    if (permissions.annotate)
        bits |= PDF_PERM_ANNOTATE;
    if (permissions.form)
        bits |= PDF_PERM_FORM;
    if (permissions.assemble)
        bits |= PDF_PERM_ASSEMBLE;
    return bits;
}

pdf_write_options toWriteOptions(const SaveOptions &options)
{
    pdf_write_options write = pdf_default_write_options;
    write.do_incremental = options.incremental ? 1 : 0;
    // MuPDF 1.26 removed linearisation and later versions throw if asked for it.
    write.do_linear = 0;
    write.do_compress = options.compressStreams ? 1 : 0;
    write.do_compress_images = options.compressStreams ? 1 : 0;
    write.do_compress_fonts = options.compressStreams ? 1 : 0;
    write.do_decompress = options.decompressStreams ? 1 : 0;
    write.do_clean = options.cleanContentStreams ? 1 : 0;
    write.do_sanitize = options.cleanContentStreams ? 1 : 0;
    // Garbage collection renumbers objects, which an incremental save cannot do.
    write.do_garbage = (options.garbageCollect && !options.incremental) ? 3 : 0;
    // Object streams and fresh appearance streams belong on a full rewrite.
    // An incremental save must leave existing objects, including appearances, alone.
    write.do_use_objstms = (options.garbageCollect && !options.incremental) ? 1 : 0;
    write.do_appearance = options.incremental ? 0 : 1;
    write.compression_effort = qBound(0, options.compressionEffort, 100);
#if SWEETPDF_MUPDF_REPRODUCIBLE
    // Keeps the producer string and file id stable, which is what makes two
    // compressions of the same document byte-identical.
    write.reproducible = options.reproducible ? 1 : 0;
#endif

    switch (options.encryption) {
    case SaveOptions::Encryption::Keep:
        write.do_encrypt = PDF_ENCRYPT_KEEP;
        break;
    case SaveOptions::Encryption::None:
        write.do_encrypt = PDF_ENCRYPT_NONE;
        break;
    case SaveOptions::Encryption::Aes128:
        write.do_encrypt = PDF_ENCRYPT_AES_128;
        break;
    case SaveOptions::Encryption::Aes256:
        write.do_encrypt = PDF_ENCRYPT_AES_256;
        break;
    }

    if (options.encryption != SaveOptions::Encryption::Keep
        && options.encryption != SaveOptions::Encryption::None) {
        write.permissions = permissionBits(options.permissions);
        const QByteArray user = options.userPassword.toUtf8();
        const QByteArray owner = options.ownerPassword.toUtf8();
        qstrncpy(write.upwd_utf8, user.constData(), sizeof(write.upwd_utf8));
        qstrncpy(write.opwd_utf8, owner.constData(), sizeof(write.opwd_utf8));
    }

    return write;
}

/// Serialises `pdf` into a QByteArray.
QByteArray writeToBytes(fz_context *ctx, pdf_document *pdf, const pdf_write_options &options)
{
    fz_buffer *buffer = nullptr;
    fz_output *output = nullptr;
    fz_var(buffer);
    fz_var(output);

    QByteArray bytes;
    fz_try(ctx) {
        buffer = fz_new_buffer(ctx, 64 * 1024);
        output = fz_new_output_with_buffer(ctx, buffer);
        pdf_write_document(ctx, pdf, output, &options);
        fz_close_output(ctx, output);

        unsigned char *data = nullptr;
        const size_t size = fz_buffer_storage(ctx, buffer, &data);
        bytes = QByteArray(reinterpret_cast<const char *>(data), qsizetype(size));
    }
    fz_always(ctx) {
        fz_drop_output(ctx, output);
        fz_drop_buffer(ctx, buffer);
    }
    fz_catch(ctx)
        MuContext::raise(ctx, QStringLiteral("Could not write the document"));

    return bytes;
}

} // namespace

void PdfDocument::ensureStructure() const
{
    if (!m_pdf)
        return;
    // Two threads editing at once must not both run the repair, and a thread
    // must not proceed to edit while another is still repairing.
    const std::lock_guard<std::mutex> structureGuard(m_structureMutex);
    if (m_structureChecked)
        return;

    fz_context *ctx = MuContext::forThread();
    int repaired = 0;
    {
        const std::lock_guard<std::recursive_mutex> guard(m_parseMutex);
        fz_var(repaired);
        fz_try(ctx)
        {
#if SWEETPDF_MUPDF_1_28
            repaired = pdf_check_document(ctx, m_pdf);
#else
            pdf_check_document(ctx, m_pdf);
#endif
        }
        fz_catch(ctx)
        {
            // Do not latch the failure: the next edit retries the check
            // instead of proceeding forever on a known-damaged document.
            m_structureWarning = MuContext::lastError(ctx);
            qCWarning(lcPdf) << "Structure check failed:" << m_structureWarning;
            return;
        }
    }

    m_structureChecked = true;
    m_structureWarning.clear();
    m_structureRepaired = repaired != 0;
    if (m_structureRepaired) {
        qCWarning(lcPdf) << "MuPDF repaired the PDF structure before editing";
        discardPageCaches(-1);
    }
}

pdf_document *PdfDocument::requirePdf() const
{
    ensureStructure();
    if (!m_pdf) {
        throw MuError(QStringLiteral("This file format can be viewed but not edited. "
                                     "Save it as a PDF first."));
    }
    return m_pdf;
}

void PdfDocument::markEdited()
{
    m_edited = true;
}

void PdfDocument::markEditedRequiringFullRewrite()
{
    m_edited = true;
    m_requiresFullRewrite = true;
}

bool PdfDocument::hasUnsavedChanges() const
{
    if (m_edited)
        return true;
    if (!m_pdf)
        return false;
    const std::lock_guard<std::recursive_mutex> guard(m_parseMutex);
    return pdf_has_unsaved_changes(MuContext::forThread(), m_pdf) != 0;
}

bool PdfDocument::canSaveIncrementally() const
{
    if (!m_pdf || m_filePath.isEmpty() || !m_backingBytes.isEmpty() || m_requiresFullRewrite)
        return false;
    if (m_encrypted)
        return false;

    fz_context *ctx = MuContext::forThread();
    const std::lock_guard<std::recursive_mutex> guard(m_parseMutex);
    int ok = 0;
    fz_var(ok);
    fz_try(ctx)
        ok = pdf_can_be_saved_incrementally(ctx, m_pdf);
    fz_catch(ctx)
        ok = 0;
    return ok != 0;
}

namespace {

/// MuPDF's password buffers are fixed-size; a longer password would be
/// silently truncated, so the file would not open with what the user typed.
void checkPasswordLengths(const SaveOptions &options)
{
    if (options.encryption == SaveOptions::Encryption::Keep
        || options.encryption == SaveOptions::Encryption::None)
        return;
    if (options.userPassword.toUtf8().size() > 127
        || options.ownerPassword.toUtf8().size() > 127)
        throw MuError(QStringLiteral("Passwords are limited to 127 bytes when encrypting"));
}

} // namespace

QByteArray PdfDocument::toBytes(const SaveOptions &options) const
{
    checkPasswordLengths(options);
    pdf_document *pdf = requirePdf();
    const std::lock_guard<std::recursive_mutex> guard(m_parseMutex);

    // An incremental write only makes sense against a file; in memory there is
    // nothing to append to.
    SaveOptions inMemory = options;
    inMemory.incremental = false;
    return writeToBytes(MuContext::forThread(), pdf, toWriteOptions(inMemory));
}

void PdfDocument::saveToFile(const QString &path, const SaveOptions &options) const
{
    checkPasswordLengths(options);
    pdf_document *pdf = requirePdf();
    fz_context *ctx = MuContext::forThread();
    const std::lock_guard<std::recursive_mutex> guard(m_parseMutex);

    SaveOptions effective = options;
    if (effective.incremental) {
        // Incremental appends keep the original bytes in the file. That is
        // wrong after redaction/strip/deletion (the removed content would
        // still be recoverable), impossible when encryption changes, and
        // only meaningful over the exact file this document was opened from.
        if (path != m_filePath || !m_backingBytes.isEmpty() || m_encrypted
            || m_requiresFullRewrite
            || effective.encryption != SaveOptions::Encryption::Keep) {
            effective.incremental = false;
        } else {
            int ok = 0;
            fz_var(ok);
            fz_try(ctx)
                ok = pdf_can_be_saved_incrementally(ctx, pdf);
            fz_catch(ctx)
                ok = 0;
            if (ok == 0)
                effective.incremental = false;
        }
    }

    const pdf_write_options write = toWriteOptions(effective);

    if (!effective.incremental) {
        // Serialise fully, then commit through QSaveFile, which writes beside
        // the target and renames over it: a crash, power loss or full disk
        // mid-save cannot truncate the user's only copy.
        const QByteArray bytes = writeToBytes(ctx, pdf, write);
        QSaveFile file(path);
        file.setDirectWriteFallback(false);
        if (!file.open(QIODevice::WriteOnly) || file.write(bytes) != bytes.size()
            || !file.commit())
            throw MuError(QStringLiteral("Could not save %1").arg(QFileInfo(path).fileName()));
        return;
    }

    // Incremental: append to a byte-identical copy beside the target and
    // rename it over, for the same reason. Renaming over a file MuPDF still
    // has open can fail on Windows; only then append in place.
    const QFileInfo target(path);
    QTemporaryFile temporary(QDir(target.absolutePath())
                                 .filePath(QStringLiteral(".sweetpdf-save-XXXXXX.pdf")));
    temporary.setAutoRemove(false);
    QString writePath = path;
    bool viaTemporary = false;
    fz_var(viaTemporary);
    if (temporary.open()) {
        writePath = temporary.fileName();
        temporary.close();
        QFile::remove(writePath);
        viaTemporary = QFile::copy(path, writePath);
        if (!viaTemporary)
            writePath = path;
    }

    const QByteArray nativePath = writePath.toUtf8();
    fz_try(ctx)
        pdf_save_document(ctx, pdf, nativePath.constData(), &write);
    fz_catch(ctx) {
        if (viaTemporary)
            QFile::remove(writePath);
        MuContext::raise(ctx, QStringLiteral("Could not save %1").arg(target.fileName()));
    }

    if (viaTemporary) {
        // std::rename replaces the target atomically on POSIX. On Windows it
        // refuses while the target exists, so fall through to appending in
        // place with the original still untouched.
        if (std::rename(writePath.toUtf8().constData(), path.toUtf8().constData()) != 0) {
            QFile::remove(writePath);
            const QByteArray directPath = path.toUtf8();
            fz_try(ctx)
                pdf_save_document(ctx, pdf, directPath.constData(), &write);
            fz_catch(ctx)
                MuContext::raise(ctx,
                                 QStringLiteral("Could not save %1").arg(target.fileName()));
        }
    }
}

void PdfDocument::setInfo(const DocumentInfo &info)
{
    requirePdf();
    fz_context *ctx = MuContext::forThread();
    {
        const std::lock_guard<std::recursive_mutex> guard(m_parseMutex);
        // Byte arrays are built before fz_try: a longjmp out of the try block
        // would skip their destructors.
        const QByteArray title = info.title.toUtf8();
        const QByteArray author = info.author.toUtf8();
        const QByteArray subject = info.subject.toUtf8();
        const QByteArray keywords = info.keywords.toUtf8();
        const QByteArray creator = info.creator.toUtf8();
        const QByteArray producer = info.producer.toUtf8();
        const QByteArray creation = info.creationDate.toUtf8();
        const QByteArray modification = info.modificationDate.toUtf8();
        fz_try(ctx) {
            fz_set_metadata(ctx, m_document, FZ_META_INFO_TITLE, title.constData());
            fz_set_metadata(ctx, m_document, FZ_META_INFO_AUTHOR, author.constData());
            fz_set_metadata(ctx, m_document, FZ_META_INFO_SUBJECT, subject.constData());
            fz_set_metadata(ctx, m_document, FZ_META_INFO_KEYWORDS, keywords.constData());
            fz_set_metadata(ctx, m_document, FZ_META_INFO_CREATOR, creator.constData());
            fz_set_metadata(ctx, m_document, FZ_META_INFO_PRODUCER, producer.constData());
            fz_set_metadata(ctx, m_document, FZ_META_INFO_CREATIONDATE, creation.constData());
            fz_set_metadata(ctx, m_document, FZ_META_INFO_MODIFICATIONDATE,
                            modification.constData());
        }
        fz_catch(ctx)
            MuContext::raise(ctx, QStringLiteral("Could not update document metadata"));
    }
    markEdited();
    readInfo();
}

int PdfDocument::pageRotation(int index) const
{
    if (!m_pdf || index < 0 || index >= m_pageCount)
        return 0;

    fz_context *ctx = MuContext::forThread();
    const std::lock_guard<std::recursive_mutex> guard(m_parseMutex);

    int rotation = 0;
    fz_var(rotation);
    fz_try(ctx) {
        pdf_obj *pageObject = pdf_lookup_page_obj(ctx, m_pdf, index);
        rotation = pdf_dict_get_inheritable_int(ctx, pageObject, PDF_NAME(Rotate));
    }
    fz_catch(ctx)
        rotation = 0;
    return ((rotation % 360) + 360) % 360;
}

void PdfDocument::setPageRotation(int index, int degrees)
{
    pdf_document *pdf = requirePdf();
    if (index < 0 || index >= m_pageCount)
        return;

    fz_context *ctx = MuContext::forThread();
    // /Rotate is only meaningful in multiples of 90; other values are ignored
    // by readers, so snap instead of writing a value nothing honours.
    const int snapped = int(std::lround(degrees / 90.0)) * 90;
    const int normalised = ((snapped % 360) + 360) % 360;
    {
        const std::lock_guard<std::recursive_mutex> guard(m_parseMutex);
        fz_try(ctx) {
            pdf_obj *pageObject = pdf_lookup_page_obj(ctx, pdf, index);
            pdf_dict_put_int(ctx, pageObject, PDF_NAME(Rotate), normalised);
        }
        fz_catch(ctx)
            MuContext::raise(ctx, QStringLiteral("Could not rotate page %1").arg(index + 1));
    }
    markEdited();

    {
        const std::lock_guard<std::mutex> guard(m_pageMutex);
        if (index < m_pages.size()) {
            if (auto cached = m_pages.at(index).lock())
                cached->refreshBounds();
        }
    }
    updateCachedPageSize(index);
}

namespace {

/// MediaBox/CropBox are inheritable: many producers put them on the Pages
/// node, where a plain dict lookup on the page finds nothing.
fz_rect inheritableBox(fz_context *ctx, pdf_obj *pageObject, const char *key)
{
    for (pdf_obj *node = pageObject; node; node = pdf_dict_gets(ctx, node, "Parent")) {
        pdf_obj *value = pdf_dict_gets(ctx, node, key);
        const fz_rect box = value ? pdf_to_rect(ctx, value) : fz_empty_rect;
        if (!fz_is_empty_rect(box))
            return box;
    }
    return fz_empty_rect;
}

bool validPageSize(const QSizeF &size)
{
    return size.width() >= 36.0 && size.width() <= 14400.0 && size.height() >= 36.0
        && size.height() <= 14400.0;
}

} // namespace

void PdfDocument::cropPage(int index, qreal left, qreal top, qreal right, qreal bottom)
{
    pdf_document *pdf = requirePdf();
    if (index < 0 || index >= m_pageCount)
        throw MuError(QStringLiteral("That page is not in the document"));
    if (!(left >= 0.0 && top >= 0.0 && right >= 0.0 && bottom >= 0.0))
        throw MuError(QStringLiteral("Crop margins cannot be negative"));

    fz_context *ctx = MuContext::forThread();
    {
        const std::lock_guard<std::recursive_mutex> guard(m_parseMutex);
        fz_try(ctx) {
            pdf_obj *pageObject = pdf_lookup_page_obj(ctx, pdf, index);
            fz_rect box = inheritableBox(ctx, pageObject, "CropBox");
            if (fz_is_empty_rect(box))
                box = inheritableBox(ctx, pageObject, "MediaBox");
            if (fz_is_empty_rect(box))
                fz_throw(ctx, FZ_ERROR_ARGUMENT, "page has no media box");
            box.x0 += float(left);
            box.x1 -= float(right);
            box.y0 += float(bottom);
            box.y1 -= float(top);
            if (box.x1 - box.x0 < 36.0f || box.y1 - box.y0 < 36.0f)
                fz_throw(ctx, FZ_ERROR_ARGUMENT, "crop leaves less than half an inch of page");
            pdf_dict_put_rect(ctx, pageObject, PDF_NAME(CropBox), box);
        }
        fz_catch(ctx)
            MuContext::raise(ctx, QStringLiteral("Could not crop page %1").arg(index + 1));
    }
    markEdited();
    discardPageCaches(index);
    {
        const std::lock_guard<std::mutex> guard(m_pageMutex);
        if (index < m_pages.size()) {
            if (auto cached = m_pages.at(index).lock())
                cached->refreshBounds();
        }
    }
    updateCachedPageSize(index);
}

namespace {

QByteArray escapePdfLiteral(const QByteArray &text)
{
    QByteArray escaped;
    escaped.reserve(text.size());
    for (unsigned char byte : text) {
        if (byte == '(' || byte == ')' || byte == '\\') {
            escaped.append('\\');
            escaped.append(char(byte));
        } else if (byte < 32 || byte > 126) {
            escaped.append('\\');
            escaped.append(QByteArray::number(int(byte), 8).rightJustified(3, '0'));
        } else {
            escaped.append(char(byte));
        }
    }
    return escaped;
}

void appendStreamBytes(fz_context *ctx, pdf_obj *stream, fz_buffer *into)
{
    fz_buffer *raw = nullptr;
    fz_var(raw);
    fz_try(ctx) {
        raw = pdf_load_stream(ctx, stream);
        unsigned char *data = nullptr;
        const size_t length = fz_buffer_storage(ctx, raw, &data);
        fz_append_data(ctx, into, data, length);
        fz_append_byte(ctx, into, '\n');
    }
    fz_always(ctx)
        fz_drop_buffer(ctx, raw);
    fz_catch(ctx)
        fz_rethrow(ctx);
}

} // namespace

void PdfDocument::setPageSize(int index, const QSizeF &sizePoints)
{
    pdf_document *pdf = requirePdf();
    if (index < 0 || index >= m_pageCount)
        throw MuError(QStringLiteral("That page is not in the document"));
    if (!validPageSize(sizePoints))
        throw MuError(QStringLiteral("A page must be between half an inch and 200 inches "
                                     "on each side"));

    fz_context *ctx = MuContext::forThread();
    {
        const std::lock_guard<std::recursive_mutex> guard(m_parseMutex);
        fz_try(ctx) {
            pdf_obj *pageObject = pdf_lookup_page_obj(ctx, pdf, index);
            fz_rect box = inheritableBox(ctx, pageObject, "MediaBox");
            if (fz_is_empty_rect(box))
                box = fz_make_rect(0, 0, float(sizePoints.width()), float(sizePoints.height()));
            else {
                box.x1 = box.x0 + float(sizePoints.width());
                box.y1 = box.y0 + float(sizePoints.height());
            }
            pdf_dict_put_rect(ctx, pageObject, PDF_NAME(MediaBox), box);
            // Drop any crop box, as the header promises, so the new size is
            // the visible size.
            pdf_dict_del(ctx, pageObject, PDF_NAME(CropBox));
        }
        fz_catch(ctx)
            MuContext::raise(ctx, QStringLiteral("Could not resize page %1").arg(index + 1));
    }
    markEdited();
    discardPageCaches(index);
    {
        const std::lock_guard<std::mutex> guard(m_pageMutex);
        if (index < m_pages.size()) {
            if (auto cached = m_pages.at(index).lock())
                cached->refreshBounds();
        }
    }
    updateCachedPageSize(index);
}

void PdfDocument::rotatePageContent(int index, qreal degrees)
{
    pdf_document *pdf = requirePdf();
    if (index < 0 || index >= m_pageCount)
        throw MuError(QStringLiteral("That page is not in the document"));
    if (!std::isfinite(degrees) || qAbs(degrees) > 360.0)
        throw MuError(QStringLiteral("Rotation must be between -360 and 360 degrees"));
    if (qAbs(degrees) < 0.05)
        return;

    fz_context *ctx = MuContext::forThread();
    const double radians = degrees * 3.14159265358979323846 / 180.0;
    const double cosine = std::cos(radians);
    const double sine = std::sin(radians);

    {
        const std::lock_guard<std::recursive_mutex> guard(m_parseMutex);
        fz_buffer *wrapped = nullptr;
        pdf_obj *stream = nullptr;
        fz_var(wrapped);
        fz_var(stream);
        fz_try(ctx) {
            pdf_obj *pageObject = pdf_lookup_page_obj(ctx, pdf, index);
            fz_rect box = inheritableBox(ctx, pageObject, "CropBox");
            if (fz_is_empty_rect(box))
                box = inheritableBox(ctx, pageObject, "MediaBox");
            const double cx = (box.x0 + box.x1) * 0.5;
            const double cy = (box.y0 + box.y1) * 0.5;
            const double a = cosine;
            const double b = sine;
            const double c = -sine;
            const double d = cosine;
            const double e = cx - a * cx - c * cy;
            const double f = cy - b * cx - d * cy;

            wrapped = fz_new_buffer(ctx, 1024);
            fz_append_printf(ctx, wrapped, "q\n%.6f %.6f %.6f %.6f %.6f %.6f cm\n", a, b, c, d, e,
                             f);
            pdf_obj *contents = pdf_dict_get(ctx, pageObject, PDF_NAME(Contents));
            if (pdf_is_array(ctx, contents)) {
                const int count = pdf_array_len(ctx, contents);
                for (int part = 0; part < count; ++part)
                    appendStreamBytes(ctx, pdf_array_get(ctx, contents, part), wrapped);
            } else if (contents) {
                appendStreamBytes(ctx, contents, wrapped);
            }
            fz_append_string(ctx, wrapped, "Q\n");
            stream = pdf_add_stream(ctx, pdf, wrapped, nullptr, 0);
            pdf_dict_put(ctx, pageObject, PDF_NAME(Contents), stream);
        }
        fz_always(ctx) {
            fz_drop_buffer(ctx, wrapped);
            pdf_drop_obj(ctx, stream);
        }
        fz_catch(ctx)
            MuContext::raise(ctx, QStringLiteral("Could not straighten page %1").arg(index + 1));
    }
    markEdited();
    discardPageCaches(index);
}

bool PdfDocument::replaceTextLiteral(int index, const QString &from, const QString &to)
{
    pdf_document *pdf = requirePdf();
    if (index < 0 || index >= m_pageCount || from.isEmpty() || from == to)
        return false;

    const QByteArray needle = '(' + escapePdfLiteral(from.toUtf8()) + ')';
    const QByteArray replacement = '(' + escapePdfLiteral(to.toUtf8()) + ')';
    fz_context *ctx = MuContext::forThread();

    // Collect the page's content streams first. C++ containers are built
    // outside fz_try: a longjmp would skip their destructors, and a throwing
    // allocation inside the try block would unbalance MuPDF's error stack.
    QList<pdf_obj *> streams;
    {
        const std::lock_guard<std::recursive_mutex> guard(m_parseMutex);
        pdf_obj *contents = nullptr;
        int count = 0;
        fz_var(contents);
        fz_var(count);
        fz_try(ctx) {
            pdf_obj *pageObject = pdf_lookup_page_obj(ctx, pdf, index);
            contents = pdf_dict_get(ctx, pageObject, PDF_NAME(Contents));
            count = pdf_is_array(ctx, contents) ? pdf_array_len(ctx, contents) : 0;
        }
        fz_catch(ctx)
            return false;
        if (count > 0) {
            int part = 0;
            fz_var(part);
            for (; part < count; ++part) {
                pdf_obj *stream = nullptr;
                fz_var(stream);
                fz_try(ctx)
                    stream = pdf_array_get(ctx, contents, part);
                fz_catch(ctx)
                    return false;
                streams.append(stream);
            }
        } else if (contents) {
            streams.append(contents);
        }
    }

    pdf_obj *hit = nullptr;
    QByteArray hitBytes;
    int hits = 0;
    fz_var(hit);
    fz_var(hits);
    int streamIndex = 0;
    fz_var(streamIndex);
    for (; streamIndex < streams.size(); ++streamIndex) {
        pdf_obj *stream = streams.at(streamIndex);
        QByteArray bytes;
        {
            const std::lock_guard<std::recursive_mutex> guard(m_parseMutex);
            fz_buffer *raw = nullptr;
            unsigned char *copy = nullptr;
            size_t length = 0;
            fz_var(raw);
            fz_var(copy);
            fz_var(length);
            fz_try(ctx) {
                raw = pdf_load_stream(ctx, stream);
                unsigned char *data = nullptr;
                length = fz_buffer_storage(ctx, raw, &data);
                if (data && length > 0) {
                    copy = static_cast<unsigned char *>(fz_malloc(ctx, length));
                    memcpy(copy, data, length);
                }
            }
            fz_always(ctx)
                fz_drop_buffer(ctx, raw);
            fz_catch(ctx)
                return false;
            if (copy) {
                bytes = QByteArray(reinterpret_cast<const char *>(copy), qsizetype(length));
                fz_free(ctx, copy);
            }
        }
        hits += int(bytes.count(needle));
        if (bytes.contains(needle)) {
            hit = stream;
            hitBytes = bytes;
        }
        if (hits > 1)
            return false;
    }
    if (hits != 1 || !hit)
        return false;

    hitBytes.replace(needle, replacement);
    {
        const std::lock_guard<std::recursive_mutex> guard(m_parseMutex);
        fz_buffer *updated = nullptr;
        fz_var(updated);
        const unsigned char *hitData =
            reinterpret_cast<const unsigned char *>(hitBytes.constData());
        size_t hitSize = size_t(hitBytes.size());
        fz_var(hitData);
        fz_var(hitSize);
        fz_try(ctx) {
            updated = fz_new_buffer_from_copied_data(ctx, hitData, hitSize);
            pdf_update_stream(ctx, pdf, hit, updated, 0);
        }
        fz_always(ctx)
            fz_drop_buffer(ctx, updated);
        fz_catch(ctx)
            return false;
    }

    // The old wording must not survive in an appended incremental revision.
    markEditedRequiringFullRewrite();
    discardPageCaches(index);
    return true;
}

void PdfDocument::stripHiddenData()
{
    pdf_document *pdf = requirePdf();
    fz_context *ctx = MuContext::forThread();
    {
        const std::lock_guard<std::recursive_mutex> guard(m_parseMutex);
        fz_try(ctx) {
            pdf_obj *trailer = pdf_trailer(ctx, pdf);
            pdf_obj *info = pdf_dict_get(ctx, trailer, PDF_NAME(Info));
            if (info) {
                pdf_obj *keys[] = { PDF_NAME(Title), PDF_NAME(Author), PDF_NAME(Subject),
                                    PDF_NAME(Keywords), PDF_NAME(Creator), PDF_NAME(Producer) };
                for (pdf_obj *key : keys)
                    pdf_dict_del(ctx, info, key);
                // Dates identify when the file was made and last touched;
                // they are hidden data too.
                pdf_dict_dels(ctx, info, "CreationDate");
                pdf_dict_dels(ctx, info, "ModDate");
                pdf_dict_dels(ctx, info, "Trapped");
            }
            pdf_obj *root = pdf_dict_get(ctx, trailer, PDF_NAME(Root));
            if (!root)
                fz_throw(ctx, FZ_ERROR_FORMAT, "document has no catalog");
            pdf_dict_del(ctx, root, PDF_NAME(Metadata));
            pdf_dict_dels(ctx, root, "PieceInfo");
            pdf_dict_dels(ctx, root, "Perms");
            // OpenAction is a real catalog key, but MuPDF 1.27 (the version
            // Ubuntu 26.04 ships) does not intern it, so PDF_NAME() will not compile.
            pdf_dict_dels(ctx, root, "OpenAction");
            pdf_dict_del(ctx, root, PDF_NAME(AA));
            pdf_obj *names = pdf_dict_get(ctx, root, PDF_NAME(Names));
            if (names) {
                pdf_dict_del(ctx, names, PDF_NAME(JavaScript));
                pdf_dict_del(ctx, names, PDF_NAME(EmbeddedFiles));
            }
            const int count = pdf_count_pages(ctx, pdf);
            for (int index = 0; index < count; ++index) {
                pdf_obj *pageObject = pdf_lookup_page_obj(ctx, pdf, index);
                pdf_dict_del(ctx, pageObject, PDF_NAME(AA));
            }
        }
        fz_catch(ctx)
            MuContext::raise(ctx, QStringLiteral("Could not strip hidden data"));
    }
    markEditedRequiringFullRewrite();
    readInfo();
}

void PdfDocument::deletePages(QList<int> indices)
{
    pdf_document *pdf = requirePdf();
    if (indices.isEmpty())
        return;

    std::sort(indices.begin(), indices.end());
    indices.erase(std::unique(indices.begin(), indices.end()), indices.end());
    indices.erase(std::remove_if(indices.begin(), indices.end(),
                                 [this](int index) { return index < 0 || index >= m_pageCount; }),
                  indices.end());
    if (indices.isEmpty())
        return;
    if (indices.size() >= m_pageCount)
        throw MuError(QStringLiteral("A document must keep at least one page"));

    fz_context *ctx = MuContext::forThread();
    {
        const std::lock_guard<std::recursive_mutex> guard(m_parseMutex);
        fz_try(ctx) {
            // Back to front, so each removal leaves the earlier indices valid.
            for (auto it = indices.crbegin(); it != indices.crend(); ++it)
                pdf_delete_page(ctx, pdf, *it);
        }
        fz_catch(ctx) {
            // Some pages may already be gone; state must say so.
            markEditedRequiringFullRewrite();
            refreshStructure();
            MuContext::raise(ctx, QStringLiteral("Could not delete the selected pages"));
        }
    }
    markEditedRequiringFullRewrite();
    // The page tree has already shrunk. Later edits in the same call (and the
    // bounds check above, on a second call) must see the new count.
    refreshStructure();
}

void PdfDocument::insertBlankPage(int at, const QSizeF &sizePoints)
{
    pdf_document *pdf = requirePdf();
    if (!validPageSize(sizePoints))
        throw MuError(QStringLiteral("A page must be between half an inch and 200 inches "
                                     "on each side"));
    fz_context *ctx = MuContext::forThread();
    const int position = qBound(0, at, m_pageCount);

    {
        const std::lock_guard<std::recursive_mutex> guard(m_parseMutex);
        pdf_obj *pageObject = nullptr;
        fz_var(pageObject);
        fz_try(ctx) {
            const fz_rect mediabox = fz_make_rect(0, 0, float(sizePoints.width()),
                                                  float(sizePoints.height()));
            pageObject = pdf_add_page(ctx, pdf, mediabox, 0, nullptr, nullptr);
            pdf_insert_page(ctx, pdf, position, pageObject);
        }
        fz_always(ctx)
            pdf_drop_obj(ctx, pageObject);
        fz_catch(ctx)
            MuContext::raise(ctx, QStringLiteral("Could not insert a page"));
    }
    markEdited();
    // Several pages are often inserted in one edit. Clamping the next index
    // against the old count would drop them in the wrong place.
    refreshStructure();
}

void PdfDocument::movePage(int from, int to)
{
    pdf_document *pdf = requirePdf();
    if (from < 0 || from >= m_pageCount || from == to)
        return;

    fz_context *ctx = MuContext::forThread();
    const int target = qBound(0, to, m_pageCount - 1);

    {
        const std::lock_guard<std::recursive_mutex> guard(m_parseMutex);
        pdf_obj *pageObject = nullptr;
        fz_var(pageObject);
        fz_try(ctx) {
            // Keep a reference: deleting the page drops the tree's own.
            pageObject = pdf_keep_obj(ctx, pdf_lookup_page_obj(ctx, pdf, from));
            pdf_delete_page(ctx, pdf, from);
            pdf_insert_page(ctx, pdf, target, pageObject);
        }
        fz_always(ctx)
            pdf_drop_obj(ctx, pageObject);
        fz_catch(ctx) {
            markEdited();
            refreshStructure();
            MuContext::raise(ctx, QStringLiteral("Could not move page %1").arg(from + 1));
        }
    }
    markEdited();
    // Cached page sizes and page objects are indexed by position; without
    // this the page at each index still renders the pre-move page.
    refreshStructure();
}

void PdfDocument::reorderPages(const QList<int> &newOrder)
{
    requirePdf();
    if (newOrder.size() != m_pageCount)
        throw MuError(QStringLiteral("The new page order does not cover every page"));

    // `current` tracks where each original page sits now, so each page is moved
    // at most once and no index goes stale.
    {
        QList<int> seen(m_pageCount, 0);
        for (const int wanted : newOrder) {
            if (wanted < 0 || wanted >= m_pageCount || seen.at(wanted))
                throw MuError(QStringLiteral("The new page order is not a permutation"));
            seen[wanted] = 1;
        }
    }
    QList<int> current(m_pageCount);
    for (int index = 0; index < m_pageCount; ++index)
        current[index] = index;

    for (int target = 0; target < m_pageCount; ++target) {
        const int wanted = newOrder.at(target);
        const int at = int(current.indexOf(wanted));
        if (at < 0 || at == target)
            continue;
        movePage(at, target);
        current.move(at, target);
    }
}

QByteArray PdfDocument::extractPages(const QList<int> &indices) const
{
    pdf_document *source = requirePdf();
    if (indices.isEmpty())
        throw MuError(QStringLiteral("No pages were selected"));

    fz_context *ctx = MuContext::forThread();
    const std::lock_guard<std::recursive_mutex> guard(m_parseMutex);

    pdf_document *destination = nullptr;
    pdf_graft_map *map = nullptr;
    fz_var(destination);
    fz_var(map);

    int grafted = 0;
    fz_var(grafted);
    fz_try(ctx) {
        destination = pdf_create_document(ctx);
        map = pdf_new_graft_map(ctx, destination);
        for (const int index : indices) {
            if (index >= 0 && index < m_pageCount) {
                pdf_graft_mapped_page(ctx, map, -1, source, index);
                ++grafted;
            }
        }
    }
    fz_catch(ctx) {
        pdf_drop_graft_map(ctx, map);
        pdf_drop_document(ctx, destination);
        MuContext::raise(ctx, QStringLiteral("Could not extract the selected pages"));
    }
    if (grafted == 0) {
        pdf_drop_graft_map(ctx, map);
        pdf_drop_document(ctx, destination);
        throw MuError(QStringLiteral("No pages were selected"));
    }
    // Serialising is C++-throwing code; it must not run inside fz_try, where
    // the throw would skip the always/catch cleanup and unbalance MuPDF's
    // error stack.
    QByteArray bytes;
    try {
        bytes = writeToBytes(ctx, destination, pdf_default_write_options);
    } catch (...) {
        pdf_drop_graft_map(ctx, map);
        pdf_drop_document(ctx, destination);
        throw;
    }
    pdf_drop_graft_map(ctx, map);
    pdf_drop_document(ctx, destination);
    return bytes;
}

void PdfDocument::duplicatePage(int index)
{
    if (index < 0 || index >= m_pageCount)
        return;

    // Round-tripping through a one-page document avoids grafting a document into
    // itself, which MuPDF's graft map is not built for.
    const QByteArray single = extractPages({ index });
    pdf_document *destination = requirePdf();
    fz_context *ctx = MuContext::forThread();

    {
        const std::lock_guard<std::recursive_mutex> guard(m_parseMutex);
        fz_buffer *buffer = nullptr;
        fz_stream *stream = nullptr;
        pdf_document *source = nullptr;
        pdf_graft_map *map = nullptr;
        fz_var(buffer);
        fz_var(stream);
        fz_var(source);
        fz_var(map);
        fz_try(ctx) {
            buffer = fz_new_buffer_from_copied_data(
                ctx, reinterpret_cast<const unsigned char *>(single.constData()),
                size_t(single.size()));
            stream = fz_open_buffer(ctx, buffer);
            source = pdf_open_document_with_stream(ctx, stream);
            map = pdf_new_graft_map(ctx, destination);
            pdf_graft_mapped_page(ctx, map, index + 1, source, 0);
        }
        fz_always(ctx) {
            pdf_drop_graft_map(ctx, map);
            pdf_drop_document(ctx, source);
            fz_drop_stream(ctx, stream);
            fz_drop_buffer(ctx, buffer);
        }
        fz_catch(ctx) {
            markEdited();
            refreshStructure();
            MuContext::raise(ctx, QStringLiteral("Could not duplicate page %1").arg(index + 1));
        }
    }
    markEdited();
    refreshStructure();
}

void PdfDocument::appendPagesFrom(const QString &path, const QString &password)
{
    pdf_document *destination = requirePdf();
    fz_context *ctx = MuContext::forThread();
    const QByteArray nativePath = path.toUtf8();

    {
        const std::lock_guard<std::recursive_mutex> guard(m_parseMutex);
        fz_document *opened = nullptr;
        pdf_graft_map *map = nullptr;
        fz_var(opened);
        fz_var(map);
        fz_try(ctx) {
            opened = fz_open_document(ctx, nativePath.constData());
            if (fz_needs_password(ctx, opened)) {
                const QByteArray utf8 = password.toUtf8();
                if (!fz_authenticate_password(ctx, opened, utf8.constData()))
                    fz_throw(ctx, FZ_ERROR_GENERIC, "wrong password");
            }

            pdf_document *source = pdf_specifics(ctx, opened);
            if (!source)
                fz_throw(ctx, FZ_ERROR_GENERIC, "not a PDF");

            map = pdf_new_graft_map(ctx, destination);
            const int count = pdf_count_pages(ctx, source);
            for (int index = 0; index < count; ++index)
                pdf_graft_mapped_page(ctx, map, -1, source, index);
        }
        fz_always(ctx) {
            pdf_drop_graft_map(ctx, map);
            fz_drop_document(ctx, opened);
        }
        fz_catch(ctx) {
            // A partial graft may already have appended some pages.
            markEdited();
            refreshStructure();
            MuContext::raise(ctx, QStringLiteral("Could not merge %1")
                                      .arg(QFileInfo(path).fileName()));
        }
    }
    markEdited();
    refreshStructure();
}

bool PdfDocument::applyRedactions(int pageIndex, const RedactOptions &options)
{
    pdf_document *pdf = requirePdf();
    if (pageIndex < 0 || pageIndex >= m_pageCount)
        return false;

    fz_context *ctx = MuContext::forThread();
    bool changed = false;
    {
        const std::lock_guard<std::recursive_mutex> guard(m_parseMutex);
        pdf_page *page = nullptr;
        fz_var(page);
        fz_var(changed);
        fz_try(ctx) {
            page = pdf_load_page(ctx, pdf, pageIndex);
            pdf_redact_options redact{};
            redact.black_boxes = options.blackBoxes ? 1 : 0;
            switch (options.images) {
            case RedactOptions::ImageMethod::None:
                redact.image_method = PDF_REDACT_IMAGE_NONE;
                break;
            case RedactOptions::ImageMethod::Remove:
                redact.image_method = PDF_REDACT_IMAGE_REMOVE;
                break;
            case RedactOptions::ImageMethod::Pixels:
                redact.image_method = PDF_REDACT_IMAGE_PIXELS;
                break;
            }
            switch (options.lineArt) {
            case RedactOptions::LineArt::None:
                redact.line_art = PDF_REDACT_LINE_ART_NONE;
                break;
            case RedactOptions::LineArt::RemoveIfCovered:
                redact.line_art = PDF_REDACT_LINE_ART_REMOVE_IF_COVERED;
                break;
            case RedactOptions::LineArt::RemoveIfTouched:
                redact.line_art = PDF_REDACT_LINE_ART_REMOVE_IF_TOUCHED;
                break;
            }
            redact.text = PDF_REDACT_TEXT_REMOVE;
            changed = pdf_redact_page(ctx, pdf, page, &redact) != 0;
        }
        fz_always(ctx)
            fz_drop_page(ctx, reinterpret_cast<fz_page *>(page));
        fz_catch(ctx) {
            markEditedRequiringFullRewrite();
            discardPageCaches(pageIndex);
            MuContext::raise(ctx, QStringLiteral("Could not apply redactions on page %1")
                                      .arg(pageIndex + 1));
        }
    }

    if (changed) {
        // Redacted content must not remain recoverable in an appended
        // incremental revision.
        markEditedRequiringFullRewrite();
        discardPageCaches(pageIndex);
    }
    return changed;
}

void PdfDocument::discardPageCaches(int pageIndex) const
{
    const std::lock_guard<std::mutex> guard(m_pageMutex);
    auto discard = [](const std::weak_ptr<PdfPage> &weak) {
        if (auto page = weak.lock())
            page->discardDisplayList();
    };
    if (pageIndex < 0) {
        for (const auto &weak : m_pages)
            discard(weak);
        return;
    }
    if (pageIndex < m_pages.size())
        discard(m_pages.at(pageIndex));
}

void PdfDocument::updateCachedPageSize(int index)
{
    if (index < 0 || index >= m_pageCount)
        return;

    QSizeF size;
    {
        const std::lock_guard<std::mutex> guard(m_pageMutex);
        if (index < m_pages.size()) {
            if (auto cached = m_pages.at(index).lock())
                size = cached->sizePoints();
        }
    }
    if (!size.isValid() || size.isEmpty()) {
        fz_context *ctx = MuContext::forThread();
        const std::lock_guard<std::recursive_mutex> guard(m_parseMutex);
        fz_page *page = nullptr;
        fz_rect bounds = fz_empty_rect;
        fz_var(page);
        fz_var(bounds);
        fz_try(ctx) {
            page = fz_load_page(ctx, m_document, index);
            bounds = fz_bound_page(ctx, page);
        }
        fz_always(ctx)
            fz_drop_page(ctx, page);
        fz_catch(ctx)
            bounds = fz_make_rect(0, 0, 612, 792);
        size = sizeOf(bounds);
    }

    if (index < m_pageSizes.size())
        m_pageSizes[index] = size;
    else
        m_pageSizes.append(size);

    m_maxPageSize = QSizeF();
    for (const QSizeF &pageSize : m_pageSizes) {
        m_maxPageSize.setWidth(qMax(m_maxPageSize.width(), pageSize.width()));
        m_maxPageSize.setHeight(qMax(m_maxPageSize.height(), pageSize.height()));
    }
}

namespace {

/// Moves `iter` onto the outline item addressed by `path`. The iterator starts
/// on the first top-level item when the document has one.
bool seekOutline(fz_context *ctx, fz_outline_iterator *iter, const QList<int> &path)
{
    if (path.isEmpty() || !fz_outline_iterator_item(ctx, iter))
        return false;

    for (int depth = 0; depth < path.size(); ++depth) {
        if (path.at(depth) < 0)
            return false;
        if (depth > 0 && fz_outline_iterator_down(ctx, iter) != 0)
            return false;
        for (int step = 0; step < path.at(depth); ++step) {
            if (fz_outline_iterator_next(ctx, iter) != 0)
                return false;
        }
    }
    return fz_outline_iterator_item(ctx, iter) != nullptr;
}

} // namespace

bool PdfDocument::addBookmark(const QString &title, int pageIndex)
{
    if (!m_pdf || title.isEmpty() || pageIndex < 0 || pageIndex >= m_pageCount)
        return false;

    ensureStructure();
    fz_context *ctx = MuContext::forThread();
    const QByteArray titleUtf8 = title.toUtf8();
    bool added = false;

    {
        const std::lock_guard<std::recursive_mutex> guard(m_parseMutex);
        fz_outline_iterator *iter = nullptr;
        char *uri = nullptr;
        fz_var(iter);
        fz_var(uri);
        fz_var(added);
        fz_try(ctx) {
            const fz_link_dest dest = fz_make_link_dest_xyz(0, pageIndex, 0, 0, 0);
            uri = fz_format_link_uri(ctx, m_document, dest);
            iter = fz_new_outline_iterator(ctx, m_document);
            if (fz_outline_iterator_item(ctx, iter)) {
                while (fz_outline_iterator_next(ctx, iter) == 0) {
                }
            }
            fz_outline_item item{};
            item.title = const_cast<char *>(titleUtf8.constData());
            item.uri = uri;
            fz_outline_iterator_insert(ctx, iter, &item);
            added = true;
        }
        fz_always(ctx) {
            fz_drop_outline_iterator(ctx, iter);
            fz_free(ctx, uri);
        }
        fz_catch(ctx) {
            qCWarning(lcPdf) << "Could not add a bookmark:" << MuContext::lastError(ctx);
            return false;
        }
    }

    if (!added)
        return false;
    markEdited();
    readOutline();
    return true;
}

bool PdfDocument::addChildBookmark(const QList<int> &parentPath, const QString &title, int pageIndex)
{
    if (!m_pdf || parentPath.isEmpty() || title.isEmpty() || pageIndex < 0 || pageIndex >= m_pageCount)
        return false;

    ensureStructure();
    fz_context *ctx = MuContext::forThread();
    const QByteArray titleUtf8 = title.toUtf8();
    bool added = false;

    {
        const std::lock_guard<std::recursive_mutex> guard(m_parseMutex);
        fz_outline_iterator *iter = nullptr;
        char *uri = nullptr;
        fz_var(iter);
        fz_var(uri);
        fz_var(added);
        fz_try(ctx) {
            const fz_link_dest dest = fz_make_link_dest_xyz(0, pageIndex, 0, 0, 0);
            uri = fz_format_link_uri(ctx, m_document, dest);
            iter = fz_new_outline_iterator(ctx, m_document);
            if (!seekOutline(ctx, iter, parentPath))
                fz_throw(ctx, FZ_ERROR_ARGUMENT, "bookmark not found");
            // Down onto the child list. Failure means there is no child yet;
            // insert then creates the first one.
            fz_outline_iterator_down(ctx, iter);
            if (fz_outline_iterator_item(ctx, iter)) {
                while (fz_outline_iterator_next(ctx, iter) == 0) {
                }
            }
            fz_outline_item item{};
            item.title = const_cast<char *>(titleUtf8.constData());
            item.uri = uri;
            fz_outline_iterator_insert(ctx, iter, &item);
            added = true;
        }
        fz_always(ctx) {
            fz_drop_outline_iterator(ctx, iter);
            fz_free(ctx, uri);
        }
        fz_catch(ctx) {
            qCWarning(lcPdf) << "Could not add a nested bookmark:" << MuContext::lastError(ctx);
            return false;
        }
    }

    if (!added)
        return false;
    markEdited();
    readOutline();
    return true;
}

bool PdfDocument::renameBookmark(const QList<int> &path, const QString &title)
{
    if (!m_pdf || path.isEmpty() || title.isEmpty())
        return false;

    ensureStructure();
    fz_context *ctx = MuContext::forThread();
    const QByteArray titleUtf8 = title.toUtf8();
    bool renamed = false;

    {
        const std::lock_guard<std::recursive_mutex> guard(m_parseMutex);
        fz_outline_iterator *iter = nullptr;
        fz_var(iter);
        fz_var(renamed);
        fz_try(ctx) {
            iter = fz_new_outline_iterator(ctx, m_document);
            if (!seekOutline(ctx, iter, path))
                fz_throw(ctx, FZ_ERROR_ARGUMENT, "bookmark not found");
            fz_outline_item *current = fz_outline_iterator_item(ctx, iter);
            fz_outline_item item = *current;
            item.title = const_cast<char *>(titleUtf8.constData());
            fz_outline_iterator_update(ctx, iter, &item);
            renamed = true;
        }
        fz_always(ctx)
            fz_drop_outline_iterator(ctx, iter);
        fz_catch(ctx) {
            qCWarning(lcPdf) << "Could not rename a bookmark:" << MuContext::lastError(ctx);
            return false;
        }
    }

    if (!renamed)
        return false;
    markEdited();
    readOutline();
    return true;
}

bool PdfDocument::removeBookmark(const QList<int> &path)
{
    if (!m_pdf || path.isEmpty())
        return false;

    ensureStructure();
    fz_context *ctx = MuContext::forThread();
    bool removed = false;

    {
        const std::lock_guard<std::recursive_mutex> guard(m_parseMutex);
        fz_outline_iterator *iter = nullptr;
        fz_var(iter);
        fz_var(removed);
        fz_try(ctx) {
            iter = fz_new_outline_iterator(ctx, m_document);
            if (!seekOutline(ctx, iter, path))
                fz_throw(ctx, FZ_ERROR_ARGUMENT, "bookmark not found");
            fz_outline_iterator_delete(ctx, iter);
            removed = true;
        }
        fz_always(ctx)
            fz_drop_outline_iterator(ctx, iter);
        fz_catch(ctx) {
            qCWarning(lcPdf) << "Could not remove a bookmark:" << MuContext::lastError(ctx);
            return false;
        }
    }

    if (!removed)
        return false;
    markEdited();
    readOutline();
    return true;
}

namespace {

/// Writes `nodes` at the iterator's current level. The iterator is left just
/// after the last node, which is where the next sibling insert appends.
void writeOutlineLevel(fz_context *ctx, fz_document *document, fz_outline_iterator *iter,
                       const QList<OutlineNode> &nodes)
{
    // Called from inside fz_try. Strings are MuPDF-owned copies so a later
    // longjmp does not skip a QByteArray destructor. Insert copies them.
    for (const OutlineNode &node : nodes) {
        char *title = fz_strdup(ctx, node.title.toUtf8().constData());
        char *uri = nullptr;
        if (!node.uri.isEmpty())
            uri = fz_strdup(ctx, node.uri.toUtf8().constData());
        else if (node.pageIndex >= 0) {
            const fz_link_dest dest = fz_make_link_dest_xyz(
                0, node.pageIndex, float(node.pageOffset.x()), float(node.pageOffset.y()), 0);
            uri = fz_format_link_uri(ctx, document, dest);
        }

        fz_outline_item item{};
        item.title = title;
        item.uri = uri;
        item.is_open = node.openByDefault ? 1 : 0;
        if (node.bold)
            item.flags |= FZ_OUTLINE_FLAG_BOLD;
        if (node.italic)
            item.flags |= FZ_OUTLINE_FLAG_ITALIC;
        // MuPDF stores these as 0–255 and skips the color array when all are 0,
        // which is how an entry with no color of its own is written.
        if (node.color.isValid()) {
            item.r = float(node.color.red());
            item.g = float(node.color.green());
            item.b = float(node.color.blue());
        }

        fz_outline_iterator_insert(ctx, iter, &item);
        fz_free(ctx, title);
        fz_free(ctx, uri);
        // Insert leaves the iterator in "after this item". Step back onto it
        // so children can be written underneath, then step past it again.
        fz_outline_iterator_prev(ctx, iter);
        if (!node.children.isEmpty() && fz_outline_iterator_down(ctx, iter) >= 0) {
            writeOutlineLevel(ctx, document, iter, node.children);
            fz_outline_iterator_up(ctx, iter);
        }
        fz_outline_iterator_next(ctx, iter);
    }
}

} // namespace

bool PdfDocument::replaceOutline(const QList<OutlineNode> &nodes)
{
    if (!m_pdf)
        return false;

    ensureStructure();
    fz_context *ctx = MuContext::forThread();
    bool replaced = false;

    {
        const std::lock_guard<std::recursive_mutex> guard(m_parseMutex);
        fz_outline_iterator *iter = nullptr;
        fz_var(iter);
        fz_var(replaced);
        fz_try(ctx) {
            iter = fz_new_outline_iterator(ctx, m_document);
            if (!iter)
                fz_throw(ctx, FZ_ERROR_GENERIC, "no outline iterator");
            // Climb to the top and walk back to the first sibling, then delete
            // until the level is empty. Deleting the last item parks the
            // iterator where an insert creates the first entry.
            while (fz_outline_iterator_up(ctx, iter) == 0) {
            }
            while (fz_outline_iterator_prev(ctx, iter) == 0) {
            }
            while (fz_outline_iterator_item(ctx, iter))
                fz_outline_iterator_delete(ctx, iter);
            writeOutlineLevel(ctx, m_document, iter, nodes);
            replaced = true;
        }
        fz_always(ctx)
            fz_drop_outline_iterator(ctx, iter);
        fz_catch(ctx) {
            qCWarning(lcPdf) << "Could not rewrite bookmarks:" << MuContext::lastError(ctx);
            return false;
        }
    }

    if (!replaced)
        return false;
    markEdited();
    readOutline();
    return true;
}

bool PdfDocument::moveBookmark(const QList<int> &path, int delta)
{
    if (!m_pdf || path.isEmpty() || delta == 0)
        return false;

    QList<OutlineNode> tree = m_outline;
    QList<OutlineNode> *siblings = &tree;
    for (int depth = 0; depth < path.size() - 1; ++depth) {
        const int index = path.at(depth);
        if (index < 0 || index >= siblings->size())
            return false;
        siblings = &(*siblings)[index].children;
    }
    const int index = path.last();
    const int target = index + delta;
    if (index < 0 || target < 0 || index >= siblings->size() || target >= siblings->size())
        return false;
    siblings->move(index, target);
    return replaceOutline(tree);
}


namespace {

void exportOutlineLevel(const QList<OutlineNode> &nodes, int depth, QStringList &lines)
{
    for (const OutlineNode &node : nodes) {
        QString title = node.title;
        // Tabs and newlines are the format's structure; a title carrying
        // them would not survive the round trip.
        title.replace(QLatin1Char('\t'), QLatin1Char(' '));
        title.replace(QLatin1Char('\n'), QLatin1Char(' '));
        lines.append(QString(depth, QLatin1Char('\t')) + title + QLatin1Char('\t')
                     + QString::number(node.pageIndex + 1));
        exportOutlineLevel(node.children, depth + 1, lines);
    }
}

} // namespace

QString PdfDocument::exportOutline() const
{
    QStringList lines;
    exportOutlineLevel(m_outline, 0, lines);
    return lines.join(QLatin1Char('\n'));
}

bool PdfDocument::importOutline(const QString &text)
{
    if (!m_pdf)
        return false;

    QList<OutlineNode> roots;
    // Stack of child lists by depth; pointers stay valid because each list
    // is only appended to at its own depth before going deeper.
    QList<QList<OutlineNode> *> stack;
    stack.append(&roots);
    int previousDepth = -1;
    for (const QString &rawLine : text.split(QLatin1Char('\n'))) {
        if (rawLine.trimmed().isEmpty())
            continue;
        int depth = 0;
        while (depth < rawLine.size() && rawLine.at(depth) == QLatin1Char('\t'))
            ++depth;
        const QStringList parts = rawLine.mid(depth).split(QLatin1Char('\t'));
        if (parts.size() != 2 || parts.first().trimmed().isEmpty())
            return false;
        bool pageOk = false;
        const int page = parts.at(1).trimmed().toInt(&pageOk);
        if (!pageOk || page < 1 || page > m_pageCount)
            return false;
        if (depth > previousDepth + 1)
            return false; // A child needs a parent line above it.

        while (int(stack.size()) > depth + 1)
            stack.removeLast();
        OutlineNode node;
        node.title = parts.first().trimmed();
        node.pageIndex = page - 1;
        node.openByDefault = true;
        stack.last()->append(node);
        // Descend into the node just added for the next line.
        QList<OutlineNode> *children = &stack.last()->last().children;
        if (int(stack.size()) == depth + 1)
            stack.append(children);
        else
            stack[depth + 1] = children;
        previousDepth = depth;
    }
    return replaceOutline(roots);
}

QRectF PdfDocument::pageCropBox(int index) const
{
    if (!m_pdf || index < 0 || index >= m_pageCount)
        return {};
    fz_context *ctx = MuContext::forThread();
    const std::lock_guard<std::recursive_mutex> guard(m_parseMutex);
    QRectF box;
    fz_try(ctx) {
        pdf_obj *pageObject = pdf_lookup_page_obj(ctx, m_pdf, index);
        fz_rect crop = inheritableBox(ctx, pageObject, "CropBox");
        if (fz_is_empty_rect(crop))
            crop = inheritableBox(ctx, pageObject, "MediaBox");
        if (!fz_is_empty_rect(crop))
            box = toQRectF(crop);
    }
    fz_catch(ctx) {
        qCWarning(lcPdf) << "Could not read crop box:" << MuContext::lastError(ctx);
        return {};
    }
    return box;
}

void PdfDocument::setPageCropBox(int index, const QRectF &box)
{
    pdf_document *pdf = requirePdf();
    if (index < 0 || index >= m_pageCount)
        throw MuError(QStringLiteral("That page is not in the document"));
    if (box.width() < 36.0 || box.height() < 36.0)
        throw MuError(QStringLiteral("A crop box must leave at least half an inch of page"));

    fz_context *ctx = MuContext::forThread();
    {
        const std::lock_guard<std::recursive_mutex> guard(m_parseMutex);
        fz_try(ctx) {
            pdf_obj *pageObject = pdf_lookup_page_obj(ctx, pdf, index);
            const fz_rect media = inheritableBox(ctx, pageObject, "MediaBox");
            if (fz_is_empty_rect(media))
                fz_throw(ctx, FZ_ERROR_ARGUMENT, "page has no media box");
            // A crop outside the media box shows area that does not
            // exist; readers clamp it differently, so refuse it here.
            if (box.left() < media.x0 || box.top() < media.y0 || box.right() > media.x1
                || box.bottom() > media.y1)
                fz_throw(ctx, FZ_ERROR_ARGUMENT, "crop box lies outside the media box");
            pdf_dict_put_rect(ctx, pageObject, PDF_NAME(CropBox), toFzRect(box));
        }
        fz_catch(ctx)
            MuContext::raise(ctx, QStringLiteral("Could not crop page %1").arg(index + 1));
    }
    markEdited();
    discardPageCaches(index);
    {
        const std::lock_guard<std::mutex> guard(m_pageMutex);
        if (index < m_pages.size()) {
            if (auto cached = m_pages.at(index).lock())
                cached->refreshBounds();
        }
    }
    updateCachedPageSize(index);
}

DocumentSearchResult PdfDocument::searchDocument(const QString &needle,
                                                 const PdfPage::FindOptions &options,
                                                 const ScanProgress &progress) const
{
    DocumentSearchResult result;
    if (needle.isEmpty())
        return result;
    for (int index = 0; index < m_pageCount; ++index) {
        if (progress && !progress(index, m_pageCount)) {
            result.cancelled = true;
            break;
        }
        auto page = this->page(index);
        if (!page)
            continue;
        const PdfPage::FindResult found = page->findText(needle, options);
        ++result.pagesScanned;
        if (!found.error.isEmpty()) {
            result.error = found.error;
            break;
        }
        if (!found.ranges.isEmpty()) {
            result.totalHits += int(found.ranges.size());
            result.hits.append(DocumentSearchHit{ index, found.ranges });
        }
    }
    return result;
}

TextStats PdfDocument::textStats(const ScanProgress &progress) const
{
    TextStats stats;
    for (int index = 0; index < m_pageCount; ++index) {
        if (progress && !progress(index, m_pageCount)) {
            stats.cancelled = true;
            break;
        }
        auto page = this->page(index);
        if (!page)
            continue;
        ++stats.pagesScanned;
        bool inWord = false;
        for (const QChar character : page->text()) {
            if (character.isSpace()) {
                inWord = false;
            } else {
                ++stats.characters;
                if (!inWord) {
                    ++stats.words;
                    inWord = true;
                }
            }
        }
    }
    return stats;
}

QString PdfDocument::pageLabel(int index) const
{
    if (!m_pdf || index < 0 || index >= m_pageCount)
        return {};

    fz_context *ctx = MuContext::forThread();
    const std::lock_guard<std::recursive_mutex> guard(m_parseMutex);
    char buffer[128] = { 0 };
    fz_try(ctx)
        pdf_page_label(ctx, m_pdf, index, buffer, sizeof(buffer));
    fz_catch(ctx)
        buffer[0] = '\0';
    return QString::fromUtf8(buffer);
}

void PdfDocument::setPageLabels(int fromPage, PageLabelStyle style, const QString &prefix, int start)
{
    pdf_document *pdf = requirePdf();
    if (fromPage < 0 || fromPage >= m_pageCount || start < 1)
        throw MuError(QStringLiteral("Page labels need a page in the document and a start of at least 1."));

    pdf_page_label_style muStyle = PDF_PAGE_LABEL_DECIMAL;
    switch (style) {
    case PageLabelStyle::Decimal:
        muStyle = PDF_PAGE_LABEL_DECIMAL;
        break;
    case PageLabelStyle::RomanUpper:
        muStyle = PDF_PAGE_LABEL_ROMAN_UC;
        break;
    case PageLabelStyle::RomanLower:
        muStyle = PDF_PAGE_LABEL_ROMAN_LC;
        break;
    case PageLabelStyle::AlphaUpper:
        muStyle = PDF_PAGE_LABEL_ALPHA_UC;
        break;
    case PageLabelStyle::AlphaLower:
        muStyle = PDF_PAGE_LABEL_ALPHA_LC;
        break;
    }

    fz_context *ctx = MuContext::forThread();
    const QByteArray prefixUtf8 = prefix.toUtf8();
    {
        const std::lock_guard<std::recursive_mutex> guard(m_parseMutex);
        fz_try(ctx)
            pdf_set_page_labels(ctx, pdf, fromPage, muStyle, prefixUtf8.constData(), start);
        fz_catch(ctx)
            MuContext::raise(ctx, QStringLiteral("Could not set page labels"));
    }
    markEdited();
}

int PdfDocument::markMatchingRedactions(const QString &needle, bool matchCase, bool wholeWords,
                                        bool regularExpression)
{
    if (!m_pdf || needle.isEmpty())
        return 0;

    ensureStructure();
    int marked = 0;
    for (int index = 0; index < m_pageCount; ++index) {
        const std::shared_ptr<PdfPage> loaded = page(index);
        if (!loaded)
            continue;
        const std::shared_ptr<const PageText> text = loaded->textLayer();
        PdfPage::FindOptions options;
        options.matchCase = matchCase;
        options.wholeWords = wholeWords && !regularExpression;
        options.regularExpression = regularExpression;
        const PdfPage::FindResult found = loaded->findText(needle, options);
        if (!found.error.isEmpty())
            throw MuError(found.error);
        for (const TextRange &range : found.ranges) {
            if (!text)
                break;
            AnnotationSpec spec;
            spec.type = AnnotationType::Redact;
            spec.pageIndex = index;
            spec.quads = text->boxes(range);
            spec.color = QColor(0, 0, 0);
            if (annotations::add(*this, spec) != 0)
                ++marked;
        }
    }
    return marked;
}

void PdfDocument::refreshStructure()
{
    fz_context *ctx = MuContext::forThread();

    {
        const std::lock_guard<std::mutex> guard(m_pageMutex);
        m_pages.clear();
    }

    fz_try(ctx)
        m_pageCount = fz_count_pages(ctx, m_document);
    fz_catch(ctx)
        m_pageCount = 0;

    m_pages.resize(m_pageCount);
    m_pageSizes.clear();
    m_maxPageSize = QSizeF();
    m_outline.clear();

    readPageSizes();
    readInfo();
    readOutline();
}

std::shared_ptr<PdfPage> PdfDocument::page(int index) const
{
    if (index < 0 || index >= m_pageCount)
        return nullptr;

    {
        const std::lock_guard<std::mutex> guard(m_pageMutex);
        if (index < m_pages.size()) {
            if (auto cached = m_pages.at(index).lock())
                return cached;
        }
    }

    // Loading takes the parse lock and can be slow; holding the page mutex
    // across it serialised every other page lookup behind one load. Two
    // threads racing the same page may both load it; the loser is dropped.
    std::shared_ptr<const void> owner;
    try {
        owner = weak_from_this().lock();
    } catch (const std::bad_weak_ptr &) {
        owner.reset();
    }
    auto loaded = std::make_shared<PdfPage>(m_document, index, m_parseMutex, owner);

    const std::lock_guard<std::mutex> guard(m_pageMutex);
    if (index < m_pages.size()) {
        if (auto cached = m_pages.at(index).lock())
            return cached;
        m_pages[index] = loaded;
    }
    return loaded;
}

void PdfDocument::reversePages()
{
    requirePdf();
    QList<int> order;
    order.reserve(m_pageCount);
    for (int index = m_pageCount - 1; index >= 0; --index)
        order.append(index);
    reorderPages(order);
}

} // namespace sweet::core
