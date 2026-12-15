#include "core/pdf/PdfExport.h"

#include "core/pdf/MuContext.h"
#include "core/pdf/PdfAnnotations.h"
#include "core/pdf/PdfDocument.h"
#include "core/util/Logging.h"

#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QImage>
#include <QRegularExpression>
#include <QSaveFile>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QTextStream>

#include <memory>

#include <mupdf/pdf.h>

#if defined(SWEETPDF_HAS_OCR)
#  include <tesseract/baseapi.h>
#  include <tesseract/renderer.h>
#endif

namespace sweet::core::exporter {
namespace {

/// Calls `progress` and reports whether the caller wants to keep going.
bool keepGoing(const ProgressCallback &progress, int pageIndex, int pageCount)
{
    return !progress || progress(pageIndex, pageCount);
}

QString escapeHtml(const QString &text)
{
    QString escaped = text;
    escaped.replace(QLatin1Char('&'), QLatin1String("&amp;"));
    escaped.replace(QLatin1Char('<'), QLatin1String("&lt;"));
    escaped.replace(QLatin1Char('>'), QLatin1String("&gt;"));
    return escaped;
}

void writeAll(const QString &path, const QString &contents)
{
    QSaveFile file(path);
    if (!file.open(QIODevice::WriteOnly | QIODevice::Text))
        throw MuError(QStringLiteral("Could not write %1").arg(QFileInfo(path).fileName()));

    QTextStream stream(&file);
    stream.setEncoding(QStringConverter::Utf8);
    stream << contents;
    stream.flush();
    if (stream.status() != QTextStream::Ok)
        throw MuError(QStringLiteral("Could not write %1").arg(QFileInfo(path).fileName()));

    if (!file.commit())
        throw MuError(QStringLiteral("Could not write %1").arg(QFileInfo(path).fileName()));
}

QStringList tessdataSearchPaths()
{
    QStringList paths;
    const QByteArray fromEnv = qgetenv("TESSDATA_PREFIX");
    if (!fromEnv.isEmpty()) {
        const QString root = QFile::decodeName(fromEnv);
        // TESSDATA_PREFIX is either the tessdata folder itself or its parent.
        paths << root;
        paths << QDir(root).filePath(QStringLiteral("tessdata"));
    }
    paths << QStringLiteral("/usr/share/tesseract-ocr/5/tessdata")
          << QStringLiteral("/usr/share/tesseract-ocr/4.00/tessdata")
          << QStringLiteral("/usr/share/tesseract-ocr/tessdata")
          << QStringLiteral("/usr/share/tessdata")
          << QStringLiteral("/opt/homebrew/share/tessdata")
          << QStringLiteral("/usr/local/share/tessdata");
#ifdef Q_OS_WIN
    paths << QStringLiteral("C:/Program Files/Tesseract-OCR/tessdata")
          << QStringLiteral("C:/Program Files (x86)/Tesseract-OCR/tessdata")
          << QStringLiteral("C:/msys64/ucrt64/share/tessdata")
          << QStringLiteral("C:/msys64/mingw64/share/tessdata");
#endif
    // Package managers (MSYS2, Homebrew, distro prefixes) put tessdata in
    // share/ beside bin/. Deriving it from the tesseract executable and
    // from our own install prefix finds those without a hard-coded list —
    // the Windows CI install was invisible to the old list, so OCR silently
    // skipped there.
    const QString executable = QStandardPaths::findExecutable(QStringLiteral("tesseract"));
    if (!executable.isEmpty()) {
        const QDir binDir = QFileInfo(executable).absoluteDir();
        paths << binDir.filePath(QStringLiteral("../share/tessdata"))
              << binDir.filePath(QStringLiteral("../share/tesseract-ocr/tessdata"));
    }
    const QDir appDir(QCoreApplication::applicationDirPath());
    paths << appDir.filePath(QStringLiteral("../share/tessdata"))
          << appDir.filePath(QStringLiteral("tessdata"));
    return paths;
}

} // namespace

QString defaultTessdataDir()
{
    for (const QString &path : tessdataSearchPaths()) {
        const QDir directory(path);
        if (!directory.exists())
            continue;
        if (!directory.entryList({ QStringLiteral("*.traineddata") }, QDir::Files).isEmpty())
            return path;
    }
    return {};
}

QStringList installedOcrLanguages(const QString &tessdataDir)
{
    const QString root = tessdataDir.isEmpty() ? defaultTessdataDir() : tessdataDir;
    if (root.isEmpty())
        return {};

    QStringList found;
    const QDir directory(root);
    const QStringList files =
        directory.entryList({ QStringLiteral("*.traineddata") }, QDir::Files, QDir::Name);
    for (const QString &file : files) {
        const QString code = QFileInfo(file).completeBaseName();
        if (code != QLatin1String("osd") && !found.contains(code))
            found.append(code);
    }
    return found;
}

QStringList pagesToImages(const PdfDocument &document, const QList<int> &indices,
                          const QString &directory, const QString &baseName,
                          const QString &format, int dpi, const ProgressCallback &progress)
{
    QStringList written;
    const QDir target(directory);
    if (!target.exists())
        throw MuError(QStringLiteral("The folder %1 does not exist").arg(directory));

    const qreal scale = qBound(36, dpi, 600) / 72.0;
    const bool jpeg = format.compare(QLatin1String("jpg"), Qt::CaseInsensitive) == 0
        || format.compare(QLatin1String("jpeg"), Qt::CaseInsensitive) == 0;
    if (!jpeg && format.compare(QLatin1String("png"), Qt::CaseInsensitive) != 0)
        throw MuError(QStringLiteral("Page images can be PNG or JPEG, not %1").arg(format));
    const int quality = jpeg ? 92 : -1;

    // The base name becomes part of a path: strip anything that could walk
    // out of the chosen folder, and never write the same page twice.
    QString safeBase = QFileInfo(baseName).fileName();
    safeBase.replace(QRegularExpression(QStringLiteral("[\\/:*?\"<>|]")),
                     QStringLiteral("_"));
    if (safeBase.isEmpty() || safeBase == QStringLiteral(".") || safeBase == QStringLiteral(".."))
        safeBase = QStringLiteral("page");

    QList<int> unique;
    for (const int index : indices) {
        if (!unique.contains(index))
            unique.append(index);
    }

    int done = 0;
    for (const int index : unique) {
        if (!keepGoing(progress, done, int(unique.size())))
            break;

        auto page = document.page(index);
        if (!page)
            continue;

        const QImage image = page->render(scale);
        if (image.isNull())
            continue;

        const QString name = QStringLiteral("%1-%2.%3")
                                 .arg(safeBase)
                                 .arg(index + 1, 3, 10, QLatin1Char('0'))
                                 .arg(jpeg ? QStringLiteral("jpg") : QStringLiteral("png"));
        const QString path = target.filePath(name);
        QSaveFile file(path);
        if (!file.open(QIODevice::WriteOnly)
            || !image.save(&file, jpeg ? "JPEG" : "PNG", quality) || !file.commit())
            throw MuError(QStringLiteral("Could not write %1").arg(name));

        written.append(path);
        ++done;
    }

    return written;
}

QString documentText(const PdfDocument &document, const ProgressCallback &progress)
{
    QString collected;
    const int pages = document.pageCount();
    for (int index = 0; index < pages; ++index) {
        if (!keepGoing(progress, index, pages))
            break;
        if (auto page = document.page(index))
            collected += page->text();
        if (index + 1 < pages)
            collected += QChar(0x000C); // Form feed: the usual page separator.
    }
    return collected;
}

void textToFile(const PdfDocument &document, const QString &path,
                const ProgressCallback &progress)
{
    writeAll(path, documentText(document, progress));
}

void toHtml(const PdfDocument &document, const QString &path, const ProgressCallback &progress)
{
    const QString title = document.info().title.isEmpty()
        ? QFileInfo(document.filePath()).completeBaseName()
        : document.info().title;

    QString html = QStringLiteral(
                       "<!DOCTYPE html>\n<html><head><meta charset=\"utf-8\">\n"
                       "<title>%1</title>\n<style>\n"
                       "body{margin:0;background:#e8ebf1;font:14px/1.5 system-ui,sans-serif;}\n"
                       ".page{background:#fff;max-width:52em;margin:24px auto;padding:48px;\n"
                       "  box-shadow:0 2px 12px rgba(11,20,43,.14);border-radius:3px;\n"
                       "  white-space:pre-wrap;}\n"
                       ".page-number{color:#6a7486;font-size:12px;text-align:right;}\n"
                       "</style></head><body>\n")
                       .arg(escapeHtml(title));

    const int pages = document.pageCount();
    for (int index = 0; index < pages; ++index) {
        if (!keepGoing(progress, index, pages))
            break;

        QString text;
        if (auto page = document.page(index))
            text = page->text();

        html += QStringLiteral("<section class=\"page\"><div class=\"page-number\">%1</div>%2"
                               "</section>\n")
                    .arg(index + 1)
                    .arg(escapeHtml(text));
    }

    html += QStringLiteral("</body></html>\n");
    writeAll(path, html);
}


void pageToSvg(const PdfDocument &document, int pageIndex, const QString &path, bool textAsPath)
{
    auto page = document.page(pageIndex);
    if (!page)
        throw MuError(QStringLiteral("Could not load page %1").arg(pageIndex + 1));

    fz_context *ctx = MuContext::forThread();
    const QSizeF size = page->sizePoints();
    QByteArray svg;
    {
        const std::lock_guard<std::recursive_mutex> guard(document.parseMutex());
        fz_buffer *buffer = nullptr;
        fz_output *output = nullptr;
        fz_device *device = nullptr;
        fz_var(buffer);
        fz_var(output);
        fz_var(device);
        fz_try(ctx) {
            buffer = fz_new_buffer(ctx, 64 * 1024);
            output = fz_new_output_with_buffer(ctx, buffer);
            device = fz_new_svg_device(ctx, output, float(size.width()), float(size.height()),
                                       textAsPath ? FZ_SVG_TEXT_AS_PATH : FZ_SVG_TEXT_AS_TEXT,
                                       1);
            fz_run_page(ctx, page->handle(), device, fz_identity, nullptr);
            fz_close_device(ctx, device);
            fz_close_output(ctx, output);
            unsigned char *data = nullptr;
            const size_t length = fz_buffer_storage(ctx, buffer, &data);
            svg = QByteArray(reinterpret_cast<const char *>(data), qsizetype(length));
        }
        fz_always(ctx) {
            fz_drop_device(ctx, device);
            fz_drop_output(ctx, output);
            fz_drop_buffer(ctx, buffer);
        }
        fz_catch(ctx)
            MuContext::raise(ctx, QStringLiteral("Could not export the page as SVG"));
    }

    QSaveFile file(path);
    if (!file.open(QIODevice::WriteOnly) || file.write(svg) != svg.size() || !file.commit())
        throw MuError(QStringLiteral("Could not write %1").arg(QFileInfo(path).fileName()));
}

QString annotationSummary(const PdfDocument &document)
{
    const QList<Annotation> all = annotations::all(document);
    QStringList lines;
    for (const Annotation &annotation : all) {
        QString line = QStringLiteral("Page %1 — %2")
                           .arg(annotation.pageIndex + 1)
                           .arg(annotations::displayName(annotation.type));
        if (!annotation.author.isEmpty())
            line += QStringLiteral(" (%1)").arg(annotation.author);
        if (!annotation.contents.trimmed().isEmpty())
            line += QStringLiteral(": %1").arg(annotation.contents.trimmed());
        lines.append(line);
    }
    return lines.join(QLatin1Char('\n'));
}

namespace {

#if defined(SWEETPDF_HAS_OCR)

QImage pageBitmap(const PdfDocument &document, int pageIndex, int dpi)
{
    auto page = document.page(pageIndex);
    if (!page)
        throw MuError(QStringLiteral("Could not load page %1").arg(pageIndex + 1));

    const qreal scale = dpi / 72.0;
    const QImage image = page->render(scale);
    if (image.isNull())
        throw MuError(QStringLiteral("Could not render page %1 for OCR").arg(pageIndex + 1));
    return image;
}

#endif

} // namespace

void toSearchablePdf(const PdfDocument &document, const QString &path, const QString &language,
                     const QString &tessdataDir, int dpi, const ProgressCallback &progress)
{
#if !defined(SWEETPDF_HAS_OCR)
    Q_UNUSED(document);
    Q_UNUSED(path);
    Q_UNUSED(language);
    Q_UNUSED(tessdataDir);
    Q_UNUSED(dpi);
    Q_UNUSED(progress);
    throw MuError(QStringLiteral(
        "This build of SweetPDF was compiled without Tesseract. Install Tesseract and rebuild "
        "with SWEETPDF_ENABLE_OCR=ON."));
#else
    const int pages = document.pageCount();
    if (pages <= 0)
        throw MuError(QStringLiteral("The document has no pages"));
    const int effectiveDpi = qBound(72, dpi, 600);

    const QString dataDir = tessdataDir.isEmpty() ? defaultTessdataDir() : tessdataDir;
    if (dataDir.isEmpty()) {
        throw MuError(QStringLiteral(
            "No Tesseract language data was found. Install a language package such as "
            "tesseract-ocr-eng."));
    }

    const QString lang = language.isEmpty() ? QStringLiteral("eng") : language.trimmed();
    // The language becomes a file name under the datapath; anything with a
    // separator in it is a path traversal, not a language.
    static const QRegularExpression languagePattern(QStringLiteral("^[A-Za-z0-9_+-]+$"));
    if (!languagePattern.match(lang).hasMatch())
        throw MuError(QStringLiteral("“%1” is not a Tesseract language code.").arg(lang));
    for (const QString &part : lang.split(QLatin1Char('+'))) {
        if (!QFileInfo::exists(QDir(dataDir).filePath(part + QStringLiteral(".traineddata")))) {
            throw MuError(QStringLiteral("Language data for “%1” is not installed in %2.")
                              .arg(part, dataDir));
        }
    }

    // Tesseract/Leptonica take `const char *` paths and open them with the
    // C runtime, which on Windows means the ANSI code page — unlike MuPDF,
    // which expects UTF-8. QFile::encodeName is therefore the right encoding
    // for a path the code page can represent, and silently lossy ('?') for
    // one it cannot; switching to toUtf8() would break every non-ASCII path
    // instead. So render into an ASCII-safe staging folder and let Qt move
    // the finished file to the exact destination the user picked. Staging
    // also means a cancel or failure never truncates an existing output,
    // and the destination's extension case (.PDF) no longer matters.
    QTemporaryDir staging;
    if (!staging.isValid())
        throw MuError(QStringLiteral("Could not create a temporary folder for OCR"));
    const QString stagingBase = QDir(staging.path()).filePath(QStringLiteral("ocr"));

    QString effectiveDataDir = dataDir;
    if (QFile::encodeName(dataDir).contains('?')) {
        // Datapath itself is not representable: stage the data files the
        // run needs beside the output instead.
        const QString stagedData = QDir(staging.path()).filePath(QStringLiteral("tessdata"));
        QDir().mkpath(stagedData);
        QStringList needed;
        for (const QString &part : lang.split(QLatin1Char('+')))
            needed.append(part + QStringLiteral(".traineddata"));
        needed.append(QStringLiteral("pdf.ttf"));
        needed.append(QStringLiteral("osd.traineddata"));
        for (const QString &name : needed) {
            const QString from = QDir(dataDir).filePath(name);
            if (QFileInfo::exists(from))
                QFile::copy(from, QDir(stagedData).filePath(name));
        }
        effectiveDataDir = stagedData;
    }

    tesseract::TessBaseAPI api;
    const QByteArray dataDirBytes = QFile::encodeName(effectiveDataDir);
    const QByteArray langBytes = lang.toUtf8();
    if (api.Init(dataDirBytes.constData(), langBytes.constData()) != 0) {
        throw MuError(QStringLiteral("Could not start Tesseract with language “%1”.").arg(lang));
    }

    const QByteArray outputBytes = QFile::encodeName(stagingBase);
    auto renderer = std::make_unique<tesseract::TessPDFRenderer>(
        outputBytes.constData(), api.GetDatapath(), false);
    if (!renderer->BeginDocument("SweetPDF OCR")) {
        renderer.reset();
        api.End();
        throw MuError(QStringLiteral("Could not create the searchable PDF"));
    }

    bool cancelled = false;
    QString failure;
    try {
        for (int index = 0; index < pages; ++index) {
            if (!keepGoing(progress, index, pages)) {
                cancelled = true;
                break;
            }

            QImage image = pageBitmap(document, index, effectiveDpi)
                               .convertToFormat(QImage::Format_RGB888);
            image = image.copy();
            api.SetImage(image.constBits(), image.width(), image.height(), 3,
                         image.bytesPerLine());
            api.SetSourceResolution(effectiveDpi);
            if (api.Recognize(nullptr) != 0) {
                failure = QStringLiteral("OCR failed on page %1").arg(index + 1);
                break;
            }
            if (!renderer->AddImage(&api)) {
                failure = QStringLiteral("Could not write OCR page %1").arg(index + 1);
                break;
            }
        }
    } catch (const std::exception &error) {
        failure = QString::fromUtf8(error.what());
    }

    const bool finished = failure.isEmpty() && !cancelled && renderer->EndDocument();
    renderer.reset();
    api.End();

    if (cancelled)
        return; // Staging is discarded; any existing output stays untouched.
    if (!failure.isEmpty() || !finished) {
        throw MuError(failure.isEmpty() ? QStringLiteral("Could not finish the searchable PDF")
                                        : failure);
    }

    QFile staged(stagingBase + QStringLiteral(".pdf"));
    QSaveFile destination(path);
    if (!staged.open(QIODevice::ReadOnly) || !destination.open(QIODevice::WriteOnly)) {
        throw MuError(QStringLiteral("Could not write %1").arg(QFileInfo(path).fileName()));
    }
    char chunk[64 * 1024];
    qint64 read = 0;
    while ((read = staged.read(chunk, sizeof(chunk))) > 0) {
        if (destination.write(chunk, read) != read)
            throw MuError(QStringLiteral("Could not write %1").arg(QFileInfo(path).fileName()));
    }
    if (read < 0 || !destination.commit())
        throw MuError(QStringLiteral("Could not write %1").arg(QFileInfo(path).fileName()));
#endif
}

} // namespace sweet::core::exporter
