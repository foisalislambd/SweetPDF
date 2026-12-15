/// Editing test, no UI involved.
///
/// Exercises the paths where a mistake corrupts a document rather than just
/// looking wrong: annotations survive a save/reopen round trip, page operations
/// keep the page tree consistent, structural undo restores exactly what was
/// there, and export produces real files.
///
/// Usage: sweetpdf_edit_test <document> [workdir]

#include "core/pdf/PdfAnnotations.h"
#include "core/pdf/PdfContent.h"
#include "core/pdf/PdfDocument.h"
#include "core/pdf/PdfExport.h"
#include "core/pdf/OfficeExchange.h"
#include "core/pdf/PdfForms.h"
#include "core/session/DocumentSession.h"

#include <QCoreApplication>
#include <QDir>
#include <QFileInfo>
#include <QImage>
#include <QTemporaryDir>
#include <QEventLoop>
#include <QFile>
#include <QTimer>

#include <algorithm>
#include <cstdio>
#include <stdexcept>

using namespace sweet::core;

namespace {

int failures = 0;

void check(bool condition, const char *what)
{
    if (condition) {
        std::printf("  ok    %s\n", what);
        return;
    }
    std::printf("  FAIL  %s\n", what);
    ++failures;
}

template <typename Value>
void checkEqual(Value actual, Value expected, const char *what)
{
    if (actual == expected) {
        std::printf("  ok    %s\n", what);
        return;
    }
    std::printf("  FAIL  %s (got %lld, expected %lld)\n", what, static_cast<long long>(actual),
                static_cast<long long>(expected));
    ++failures;
}

AnnotationSpec highlightSpec(int pageIndex)
{
    AnnotationSpec spec;
    spec.type = AnnotationType::Highlight;
    spec.pageIndex = pageIndex;
    spec.quads = { QRectF(72, 90, 220, 14) };
    spec.color = QColor(0xFF, 0xDD, 0x4A);
    spec.opacity = 0.45;
    spec.contents = QStringLiteral("test highlight");
    spec.author = QStringLiteral("SweetPDF test");
    return spec;
}

AnnotationSpec inkSpec(int pageIndex)
{
    AnnotationSpec spec;
    spec.type = AnnotationType::Ink;
    spec.pageIndex = pageIndex;
    spec.color = QColor(0xE0, 0x3C, 0x3C);
    spec.borderWidth = 2.0;
    spec.strokes = { QPolygonF({ QPointF(100, 300), QPointF(140, 330), QPointF(180, 300) }) };
    return spec;
}

} // namespace

int main(int argc, char *argv[])
{
    QCoreApplication app(argc, argv);
    // Section names have to survive a crash. CTest only keeps stdout when the
    // process exits, and a segfault drops a block-buffered buffer.
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    std::setvbuf(stderr, nullptr, _IONBF, 0);
    const QStringList arguments = QCoreApplication::arguments();
    if (arguments.size() < 2) {
        std::fprintf(stderr, "usage: sweetpdf_edit_test <document> [workdir]\n");
        return 2;
    }

    const QString source = arguments.at(1);
    QTemporaryDir fallback;
    const QString workDir = arguments.size() >= 3 ? arguments.at(2) : fallback.path();

    try {
        // --- Annotations survive a save and reopen ------------------------
        std::printf("annotations\n");
        {
            auto document = PdfDocument::open(source);
            check(document->isPdf(), "the sample opens as a PDF");
            const int pages = document->pageCount();
            check(pages > 1, "the sample has more than one page");

            // The page is held and rendered before the edit, exactly as the viewer
            // does. MuPDF binds annotations to the page object at load time, so a
            // page kept across an edit used to keep rendering the old appearance:
            // a drawing appeared while the pointer was down and vanished as soon
            // as the real render replaced the preview.
            auto heldPage = document->page(0);
            const QImage before = heldPage->render(1.0);
            check(!before.isNull(), "the page renders before the edit");

            const int highlight = annotations::add(*document, highlightSpec(0));
            const int ink = annotations::add(*document, inkSpec(0));
            check(highlight != 0, "a highlight can be created");
            check(ink != 0, "an ink annotation can be created");

            const QImage after = heldPage->render(1.0);
            check(!after.isNull(), "the page still renders after the edit");
            check(after != before, "a new annotation shows up in the very next render");
            checkEqual(annotations::onPage(*document, 0).size(), qsizetype(2),
                       "both annotations are listed");

            const QString saved = QDir(workDir).filePath(QStringLiteral("annotated.pdf"));
            document->saveToFile(saved);
            check(QFileInfo(saved).size() > 0, "the annotated document is written");

            auto reopened = PdfDocument::open(saved);
            const QList<Annotation> found = annotations::onPage(*reopened, 0);
            checkEqual(found.size(), qsizetype(2), "annotations survive a reopen");

            bool foundHighlight = false;
            bool foundInk = false;
            for (const Annotation &annotation : found) {
                if (annotation.type == AnnotationType::Highlight) {
                    foundHighlight = true;
                    check(!annotation.quads.isEmpty(), "the highlight keeps its quads");
                    check(annotation.contents == QStringLiteral("test highlight"),
                          "the highlight keeps its note text");
                } else if (annotation.type == AnnotationType::Ink) {
                    foundInk = true;
                    checkEqual(annotation.strokes.size(), qsizetype(1),
                               "the drawing keeps its stroke");
                }
            }
            check(foundHighlight, "the highlight is recognised after reopening");
            check(foundInk, "the drawing is recognised after reopening");

            check(annotations::remove(*reopened, 0, found.first().objectNumber),
                  "an annotation can be deleted");
            checkEqual(annotations::onPage(*reopened, 0).size(), qsizetype(1),
                       "the deletion is reflected in the list");
        }

        // --- Edited text stays glyphs, not a black bar --------------------
        std::printf("text colour\n");
        {
            auto document = PdfDocument::open(source);
            auto page = document->page(0);

            AnnotationSpec spec;
            spec.type = AnnotationType::FreeText;
            spec.pageIndex = 0;
            // Sits on the light panel of the sample page, clear of the heading.
            spec.rect = QRectF(80, 360, 150, 18);
            spec.contents = QStringLiteral("Edited");
            spec.color = Qt::black;
            spec.fontSize = 12;
            spec.borderWidth = 0;
            const int created = annotations::add(*document, spec);
            check(created != 0, "replacement text can be created");

            const QList<Annotation> found = annotations::onPage(*document, 0);
            const auto text = std::find_if(found.cbegin(), found.cend(), [](const Annotation &a) {
                return a.type == AnnotationType::FreeText;
            });
            check(text != found.cend() && text->color == Qt::black,
                  "the text colour stays black");

            const QImage image = page->render(1.0);
            const QRect area = spec.rect.toRect();
            int dark = 0;
            int pale = 0;
            for (int y = area.top(); y < area.bottom() && y < image.height(); ++y) {
                for (int x = area.left(); x < area.right() && x < image.width(); ++x) {
                    if (qGray(image.pixel(x, y)) < 40)
                        ++dark;
                    else if (qGray(image.pixel(x, y)) > 180)
                        ++pale;
                }
            }
            check(dark > 0, "the replacement glyphs are drawn");
            check(pale > dark, "the replacement is not a solid black bar");
        }

        // --- Page operations ----------------------------------------------
        std::printf("pages\n");
        {
            auto document = PdfDocument::open(source);
            const int original = document->pageCount();

            document->setPageRotation(1, 90);
            checkEqual(document->pageRotation(1), 90, "a page can be rotated");

            document->insertBlankPage(1, QSizeF(612, 792));
            checkEqual(document->pageCount(), original + 1, "the inserted page is counted immediately");

            auto grown = PdfDocument::openFromBytes(document->toBytes(), QString());
            checkEqual(grown->pageCount(), original + 1, "the inserted page is there");
            checkEqual(grown->pageRotation(2), 90, "rotation followed the moved page");

            grown->duplicatePage(0);
            auto duplicated = PdfDocument::openFromBytes(grown->toBytes(), QString());
            checkEqual(duplicated->pageCount(), original + 2, "a page can be duplicated");

            duplicated->deletePages({ 0, 1 });
            auto trimmed = PdfDocument::openFromBytes(duplicated->toBytes(), QString());
            checkEqual(trimmed->pageCount(), original, "pages can be deleted");

            trimmed->movePage(0, trimmed->pageCount() - 1);
            auto moved = PdfDocument::openFromBytes(trimmed->toBytes(), QString());
            checkEqual(moved->pageCount(), original, "moving keeps the page count");

            const QByteArray extracted = moved->extractPages({ 0, 1 });
            auto slice = PdfDocument::openFromBytes(extracted, QString());
            checkEqual(slice->pageCount(), 2, "pages can be extracted into a new document");

            const int before = moved->pageCount();
            moved->appendPagesFrom(source);
            auto merged = PdfDocument::openFromBytes(moved->toBytes(), QString());
            checkEqual(merged->pageCount(), before + original, "documents can be merged");
        }

        // --- Structural undo through the session --------------------------
        std::printf("undo\n");
        {
            DocumentSession session;
            QString error;
            check(session.load(source, QString(), &error), "the session opens the document");
            const int original = session.pageCount();

            QString editError;
            const bool edited = session.applyStructuralEdit(
                QStringLiteral("Delete page"),
                [](PdfDocument &document) { document.deletePages({ 0 }); }, &editError);
            check(edited, "a structural edit runs");
            checkEqual(session.pageCount(), original - 1, "the page is gone");
            check(session.isModified(), "the document is marked modified");

            session.undoStack()->undo();
            checkEqual(session.pageCount(), original, "undo brings the page back");
            session.undoStack()->redo();
            checkEqual(session.pageCount(), original - 1, "redo removes it again");

            // Annotations go through the same stack.
            session.undoStack()->undo();
            check(session.addAnnotation(highlightSpec(0)), "an annotation is added undoably");
            checkEqual(session.annotationsOnPage(0).size(), qsizetype(1), "the annotation is there");
            session.undoStack()->undo();
            checkEqual(session.annotationsOnPage(0).size(), qsizetype(0), "undo removes it");
            session.undoStack()->redo();
            checkEqual(session.annotationsOnPage(0).size(), qsizetype(1), "redo puts it back");

            const QString saved = QDir(workDir).filePath(QStringLiteral("session-save.pdf"));
            SaveOptions options;
            options.garbageCollect = true;
            check(session.saveAs(saved, options, false, &error), "save as writes the document");
            check(!session.isModified(), "saving clears the modified flag");
        }

        // --- Encryption ---------------------------------------------------
        std::printf("encryption\n");
        {
            auto document = PdfDocument::open(source);
            const QString locked = QDir(workDir).filePath(QStringLiteral("locked.pdf"));

            SaveOptions options;
            options.encryption = SaveOptions::Encryption::Aes256;
            options.userPassword = QStringLiteral("open-me");
            options.ownerPassword = QStringLiteral("owner");
            options.permissions.copy = false;
            options.permissions.modify = false;
            document->saveToFile(locked, options);

            check(PdfDocument::needsPassword(locked), "the saved document asks for a password");
            auto unlocked = PdfDocument::open(locked, QStringLiteral("open-me"));
            check(unlocked->pageCount() == document->pageCount(),
                  "the password opens the document");
            check(!unlocked->permissions().copy, "copying is denied as requested");
        }

        // --- Export -------------------------------------------------------
        std::printf("export\n");
        {
            auto document = PdfDocument::open(source);

            const QStringList images = exporter::pagesToImages(*document, { 0 }, workDir,
                                                               QStringLiteral("page"),
                                                               QStringLiteral("png"), 96);
            checkEqual(images.size(), qsizetype(1), "a page is exported as an image");
            check(QFileInfo(images.value(0)).size() > 0, "the image file has content");

            const QString text = exporter::documentText(*document);
            check(text.contains(QStringLiteral("SweetPDF")), "the text export contains page text");

            check(document->addBookmark(QStringLiteral("Start"), 0), "a bookmark can be added");
            check(!document->outline().isEmpty(), "the new bookmark is in the outline");
            check(document->outline().last().title == QStringLiteral("Start"),
                  "the bookmark keeps its title");
            check(document->renameBookmark({ int(document->outline().size()) - 1 },
                                           QStringLiteral("Opening")),
                  "a bookmark can be renamed");
            check(document->outline().last().title == QStringLiteral("Opening"),
                  "the renamed bookmark is what was typed");
            const int bookmarkCount = document->outline().size();
            check(document->removeBookmark({ bookmarkCount - 1 }), "a bookmark can be removed");
            check(document->outline().size() == bookmarkCount - 1, "the bookmark is gone");

            PdfPage::FindOptions pattern;
            pattern.regularExpression = true;
            const PdfPage::FindResult hits = document->page(0)->findText(QStringLiteral("Sweet.*"), pattern);
            check(hits.error.isEmpty() && !hits.ranges.isEmpty(),
                  "a regular expression matches page text");
            const PdfPage::FindResult broken = document->page(0)->findText(QStringLiteral("("), pattern);
            check(!broken.error.isEmpty(), "a broken regular expression is reported");

            const QString html = QDir(workDir).filePath(QStringLiteral("export.html"));
            exporter::toHtml(*document, html);
            check(QFileInfo(html).size() > 0, "an HTML export is written");
        }

        // --- OCR produces a searchable PDF --------------------------------
        std::printf("ocr\n");
        {
            auto document = PdfDocument::open(source);
            const QString tessdata = exporter::defaultTessdataDir();
            const bool hasEng =
                !tessdata.isEmpty()
                && exporter::installedOcrLanguages(tessdata).contains(QStringLiteral("eng"));
            // Language packs are a runtime dependency, not a build one. Skip when
            // they are missing so a machine without tesseract-ocr-eng can still
            // run the rest of the suite; CI installs the eng pack so this path
            // is covered there.
            if (!hasEng) {
                std::printf("  OCR SKIPPED: no eng language data (install tesseract-ocr-eng / tesseract-data-eng)\n");
            } else {
                std::printf("  OCR RAN: eng data found in %s\n", qPrintable(tessdata));
                const QString searchable =
                    QDir(workDir).filePath(QStringLiteral("searchable.pdf"));
                exporter::toSearchablePdf(*document, searchable, QStringLiteral("eng"), tessdata,
                                          150);
                check(QFileInfo(searchable).size() > 1000, "OCR writes a searchable PDF");

                auto reopened = PdfDocument::open(searchable);
                const QString text = exporter::documentText(*reopened);
                check(!text.trimmed().isEmpty(), "the OCR PDF has a selectable text layer");
            }
        }

        // --- Pictures and links -------------------------------------------
        std::printf("content\n");
        {
            auto document = PdfDocument::open(source);

            QImage picture(48, 24, QImage::Format_ARGB32_Premultiplied);
            picture.fill(QColor(0x2E, 0x6B, 0xFF, 0xC0));
            const int stamp =
                content::addImage(*document, 0, picture, QRectF(96, 400, 96, 48));
            check(stamp != 0, "a picture can be placed on a page");

            check(content::addLink(*document, 0, QRectF(72, 500, 180, 16),
                                   QStringLiteral("https://example.org")),
                  "an external link can be added");
            const QString internal = content::internalUri(*document, 1);
            check(!internal.isEmpty(), "an internal destination can be described");
            check(content::addLink(*document, 0, QRectF(72, 530, 180, 16), internal),
                  "a link to another page can be added");

            const QString saved = QDir(workDir).filePath(QStringLiteral("with-content.pdf"));
            document->saveToFile(saved);
            auto reopened = PdfDocument::open(saved);

            int stamps = 0;
            for (const Annotation &annotation : annotations::onPage(*reopened, 0)) {
                if (annotation.type == AnnotationType::Stamp)
                    ++stamps;
            }
            checkEqual(stamps, 1, "the picture survives a reopen");

            const QList<content::Link> links = content::linksOnPage(*reopened, 0);
            checkEqual(links.size(), qsizetype(2), "both links survive a reopen");
            check(std::any_of(links.cbegin(), links.cend(),
                              [](const content::Link &link) {
                                  return link.uri == QStringLiteral("https://example.org");
                              }),
                  "the external link keeps its address");

            check(content::removeLinkAt(*reopened, 0, QPointF(90, 508)),
                  "a link can be removed by pointing at it");
            checkEqual(content::linksOnPage(*reopened, 0).size(), qsizetype(1),
                       "the removal leaves the other link alone");

            const QRectF fitted =
                content::fitToAspect(QSizeF(200, 100), QRectF(0, 0, 100, 100));
            check(qFuzzyCompare(fitted.width(), 100.0) && qFuzzyCompare(fitted.height(), 50.0),
                  "fitting to aspect keeps the picture's proportions");
        }

        // --- Forms ---------------------------------------------------------
        std::printf("forms\n");
        {
            // The sample carries no form, so the interesting checks are that
            // reading one is safe and that flattening a document keeps it valid.
            auto document = PdfDocument::open(source);
            check(forms::all(*document).isEmpty(), "a document without a form lists no fields");
            check(!forms::hasFields(*document), "and reports that it has none");

            annotations::add(*document, highlightSpec(0));
            check(forms::flatten(*document, true, true), "a document can be flattened");

            auto flattened = PdfDocument::openFromBytes(document->toBytes(), QString());
            checkEqual(flattened->pageCount(), document->pageCount(),
                       "flattening keeps every page");
            checkEqual(annotations::onPage(*flattened, 0).size(), qsizetype(0),
                       "the flattened annotation is no longer interactive");
        }

        // --- Unicode file paths -------------------------------------------
        std::printf("unicode paths\n");
        {
            QTemporaryDir unicodeDir;
            if (!unicodeDir.isValid())
                throw std::runtime_error("Could not create temporary directory");

            const QString input = QDir(unicodeDir.path()).filePath(QStringLiteral("Überprüfung.pdf"));
            const QString output = QDir(unicodeDir.path()).filePath(QStringLiteral("Änderung.pdf"));
            const QString html = QDir(unicodeDir.path()).filePath(QStringLiteral("Übersicht.html"));

            if (!QFile::copy(source, input))
                throw std::runtime_error("Could not copy the sample document");

            auto document = PdfDocument::open(input);
            check(document->isPdf(), "a PDF with a Unicode filename can be opened");
            check(document->pageCount() > 0, "the document contains pages");

            document->saveToFile(output);
            check(QFileInfo(output).size() > 0, "a PDF with a Unicode filename is written");

            auto reopened = PdfDocument::open(output);
            checkEqual(reopened->pageCount(), document->pageCount(),
                    "the saved Unicode PDF can be reopened");

            exporter::toHtml(*document, html);
            check(QFileInfo(html).size() > 0, "an HTML export with a Unicode filename is written");
        }

        // --- Bookmarks, attachments, labels, search-and-redact ------------
        std::printf("organise\n");
        {
            auto document = PdfDocument::open(source);
            const int before = document->outline().size();
            check(document->addBookmark(QStringLiteral("Alpha"), 0), "a bookmark can be added");
            check(document->addBookmark(QStringLiteral("Beta"), 1), "a second bookmark can be added");
            check(document->moveBookmark({ before + 1 }, -1), "a bookmark can move up");
            const QList<OutlineNode> moved = document->outline();
            check(moved.size() >= before + 2, "both new bookmarks are still there");
            check(moved.at(before).title == QStringLiteral("Beta"),
                  "moving up swaps it with the previous bookmark");
            check(moved.at(before + 1).title == QStringLiteral("Alpha"),
                  "the displaced bookmark follows it");

            check(document->addEmbeddedFile(QStringLiteral("note.txt"),
                                            QByteArray("hello sweetpdf"),
                                            QStringLiteral("text/plain")),
                  "a file can be embedded");

            document->setPageLabels(0, PdfDocument::PageLabelStyle::Decimal, QStringLiteral("T-"),
                                    3);
            check(document->pageLabel(0) == QStringLiteral("T-3"), "the first page label is T-3");
            check(document->pageLabel(1) == QStringLiteral("T-4"), "numbering continues on the next page");

            const int marked =
                document->markMatchingRedactions(QStringLiteral("SweetPDF"), false, true, false);
            check(marked > 0, "search can mark every match for redaction");
            for (int index = 0; index < document->pageCount(); ++index)
                document->applyRedactions(index);

            SaveOptions tight;
            tight.compressionEffort = 100;
            tight.reproducible = true;
            tight.cleanContentStreams = true;
            auto rewritten = PdfDocument::openFromBytes(document->toBytes(tight), QString());
            bool leftover = false;
            bool foundNote = false;
            const QList<EmbeddedFile> files = rewritten->embeddedFiles();
            for (int index = 0; index < files.size(); ++index) {
                if (files.at(index).name != QStringLiteral("note.txt"))
                    continue;
                foundNote = true;
                check(rewritten->embeddedFileContents(index) == QByteArray("hello sweetpdf"),
                      "the attachment keeps its bytes");
            }
            check(foundNote, "the attachment survives a save");
            check(rewritten->pageLabel(0) == QStringLiteral("T-3"), "page labels survive a save");
            for (int index = 0; index < rewritten->pageCount(); ++index) {
                if (rewritten->page(index)->text().contains(QStringLiteral("SweetPDF"),
                                                           Qt::CaseInsensitive))
                    leftover = true;
            }
            check(!leftover, "applying the marks removes the matched word");
        }

        // --- Audit fixes and new core features ---------------------------
        std::printf("audit features\n");
        {
            auto document = PdfDocument::open(source);
            const int pages = document->pageCount();

            document->reversePages();
            checkEqual(document->pageCount(), pages, "reversing keeps the page count");
            document->reversePages();

            bool threw = false;
            try {
                document->reorderPages({ 0, 0 });
            } catch (const std::exception &) {
                threw = true;
            }
            check(threw, "a non-permutation reorder is rejected");

            document->deletePages({ -1, 9999 });
            checkEqual(document->pageCount(), pages, "deleting invalid pages is a no-op");

            threw = false;
            try {
                (void)document->extractPages({ 9999 });
            } catch (const std::exception &) {
                threw = true;
            }
            check(threw, "extracting only invalid pages is rejected");

            threw = false;
            try {
                document->cropPage(0, -5, 0, 0, 0);
            } catch (const std::exception &) {
                threw = true;
            }
            check(threw, "negative crop margins are rejected");

            document->setPageRotation(0, 46);
            checkEqual(document->pageRotation(0), 90, "rotation snaps to a right angle");
            document->setPageRotation(0, 0);

            DocumentInfo info = document->info();
            info.title = QString(5000, QLatin1Char('x'));
            document->setInfo(info);
            auto infoRoundTrip = PdfDocument::openFromBytes(document->toBytes(), QString());
            checkEqual(int(infoRoundTrip->info().title.size()), 5000,
                       "long metadata is not truncated");

            const QByteArray xmp = QByteArray(
                "<?xpacket begin=\"\"?><x:xmpmeta xmlns:x=\"adobe:ns:meta/\">"
                "<rdf:RDF xmlns:rdf=\"http://www.w3.org/1999/02/22-rdf-syntax-ns#\"/>"
                "</x:xmpmeta><?xpacket end=\"w\"?>");
            document->setXmpMetadata(xmp);
            auto xmpRoundTrip = PdfDocument::openFromBytes(document->toBytes(), QString());
            check(xmpRoundTrip->xmpMetadata() == xmp, "XMP metadata round-trips");

            ViewerPreferences preferences;
            preferences.pageMode = ViewerPreferences::PageMode::Outline;
            preferences.pageLayout = ViewerPreferences::PageLayout::TwoPageRight;
            preferences.displayDocTitle = true;
            preferences.fitWindow = true;
            document->setViewerPreferences(preferences);
            auto prefsRoundTrip = PdfDocument::openFromBytes(document->toBytes(), QString());
            const ViewerPreferences readBack = prefsRoundTrip->viewerPreferences();
            check(readBack.pageMode == ViewerPreferences::PageMode::Outline
                      && readBack.pageLayout == ViewerPreferences::PageLayout::TwoPageRight
                      && readBack.displayDocTitle && readBack.fitWindow,
                  "viewer preferences round-trip");

            const int highlight = annotations::add(*document, highlightSpec(0));
            check(highlight != 0, "highlight for stats/summary");
            const DocumentStats stats = document->stats();
            checkEqual(stats.pageCount, pages, "stats count pages");
            check(stats.annotationCount >= 1, "stats count annotations");
            check(!stats.pageSizes.isEmpty(), "stats list page sizes");
            check(exporter::annotationSummary(*document)
                      .contains(QStringLiteral("test highlight")),
                  "annotation summary carries the note text");

            AnnotationSpec polygon;
            polygon.type = AnnotationType::Polygon;
            polygon.pageIndex = 0;
            polygon.points = { QPointF(100, 100), QPointF(200, 100), QPointF(150, 180) };
            polygon.color = Qt::blue;
            polygon.interiorColor = QColor(200, 220, 255);
            const int polygonNumber = annotations::add(*document, polygon);
            check(polygonNumber != 0, "a polygon annotation can be created");
            bool polygonReadBack = false;
            for (const Annotation &annotation : annotations::onPage(*document, 0)) {
                if (annotation.objectNumber == polygonNumber) {
                    polygonReadBack = annotation.type == AnnotationType::Polygon
                        && !annotation.strokes.isEmpty()
                        && annotation.strokes.first().size() == 3;
                }
            }
            check(polygonReadBack, "polygon vertices read back");

            const int ink = annotations::add(*document, inkSpec(0));
            check(ink != 0, "ink for move test");
            QRectF inkRect;
            for (const Annotation &annotation : annotations::onPage(*document, 0)) {
                if (annotation.objectNumber == ink)
                    inkRect = annotation.rect;
            }
            check(annotations::setRect(*document, 0, ink, inkRect.translated(30, 20)),
                  "an ink annotation can be moved");
            bool inkMoved = false;
            for (const Annotation &annotation : annotations::onPage(*document, 0)) {
                if (annotation.objectNumber == ink && !annotation.strokes.isEmpty()
                    && !annotation.strokes.first().isEmpty()) {
                    inkMoved = qFuzzyCompare(annotation.strokes.first().first().x(), 130.0);
                }
            }
            check(inkMoved, "moving ink moves its strokes, not only its rect");

            check(!content::addLink(*document, 0, QRectF(72, 560, 100, 14),
                                    QStringLiteral("javascript:alert(1)")),
                  "script links are refused");
            check(content::addLink(*document, 0, QRectF(72, 560, 100, 14),
                                   QStringLiteral("https://example.org/a b")),
                  "a web link with a space is accepted and encoded");

            QImage picture(32, 16, QImage::Format_ARGB32_Premultiplied);
            picture.fill(Qt::red);
            check(content::addImage(*document, 0, picture, QRectF(96, 420, 64, 32)) != 0,
                  "picture for image extraction");
            const QList<EmbeddedImage> images = document->embeddedImages(0);
            check(!images.isEmpty(), "embedded images are listed");
            check(std::any_of(images.cbegin(), images.cend(),
                              [](const EmbeddedImage &image) { return !image.image.isNull(); }),
                  "an embedded image decodes");

            check(document->addEmbeddedFile(QStringLiteral("empty.bin"), QByteArray(),
                                            QStringLiteral("application/octet-stream")),
                  "a zero-byte attachment can be embedded");
            check(!document->addEmbeddedFile(QStringLiteral("empty.bin"), QByteArray("x"),
                                             QStringLiteral("text/plain")),
                  "a duplicate attachment name is refused");
            check(document->removeEmbeddedFile(QStringLiteral("empty.bin")),
                  "an attachment can be removed");
            check(!document->removeEmbeddedFile(QStringLiteral("empty.bin")),
                  "removing a missing attachment reports false");

            const QString svg = QDir(workDir).filePath(QStringLiteral("page.svg"));
            exporter::pageToSvg(*document, 0, svg);
            QFile svgFile(svg);
            check(svgFile.open(QIODevice::ReadOnly)
                      && svgFile.readAll().contains("<svg"),
                  "a page exports as SVG");

            const int removedAnnotations = annotations::removeAll(*document, true);
            check(removedAnnotations >= 3, "remove-all clears markup annotations");
            checkEqual(annotations::onPage(*document, 0).size(), qsizetype(0),
                       "no annotations remain after remove-all");
            checkEqual(content::linksOnPage(*document, 0).size(), qsizetype(0),
                       "remove-all with links clears links too");
        }

        std::printf("audit session\n");
        {
            DocumentSession session;
            QString error;
            check(session.load(source, QString(), &error), "session opens for bookmark undo");
            check(session.addBookmark(QStringLiteral("Undoable"), 0),
                  "a bookmark can be added through the session");
            check(session.isModified(), "adding a bookmark marks the document modified");
            session.undoStack()->undo();
            check(!session.isModified(),
                  "undoing the only edit returns to the saved state");
            session.undoStack()->redo();
            check(session.isModified(), "redoing the bookmark marks it modified again");

            check(session.addAnnotation(highlightSpec(0)), "annotation for merge barrier");
            const QList<Annotation> added = session.annotationsOnPage(0);
            checkEqual(added.size(), qsizetype(1), "the annotation is there");
            if (!added.isEmpty()) {
                check(session.modifyAnnotation(added.first(), Qt::green, 0.5,
                                               QStringLiteral("one")),
                      "first modify");
                const QString saved = QDir(workDir).filePath(QStringLiteral("merge-barrier.pdf"));
                SaveOptions options;
                check(session.saveAs(saved, options, false, &error), "save for merge barrier");
                const QList<Annotation> afterSave = session.annotationsOnPage(0);
                const int undoCount = session.undoStack()->count();
                if (!afterSave.isEmpty()) {
                    check(session.modifyAnnotation(afterSave.first(), Qt::blue, 0.5,
                                                   QStringLiteral("two")),
                          "modify after save");
                    checkEqual(session.undoStack()->count(), undoCount + 1,
                               "edits do not merge across a save point");
                }
            }

            checkEqual(session.removeAllAnnotations(true), 1,
                       "session removes all annotations undoably");
            session.undoStack()->undo();
            checkEqual(session.annotationsOnPage(0).size(), qsizetype(1),
                       "undo restores the removed annotations");
        }

        std::printf("audit forms/office/export guards\n");
        {
            auto document = PdfDocument::open(source);
            check(forms::createField(*document, 0, forms::NewFieldKind::Text,
                                     QStringLiteral("name"), QRectF(72, 600, 180, 20), {}),
                  "a text field can be created");
            check(!forms::createField(*document, 0, forms::NewFieldKind::Text,
                                      QStringLiteral("name"), QRectF(72, 630, 180, 20), {}),
                  "a duplicate field name is refused");
            check(forms::createField(*document, 0, forms::NewFieldKind::Signature,
                                     QStringLiteral("sign"), QRectF(72, 660, 180, 30), {}),
                  "a signature field can be created");
            for (const FormField &field : forms::all(*document)) {
                if (field.type == FieldType::Signature) {
                    check(!forms::setValue(*document, field.pageIndex, field.objectNumber,
                                           QStringLiteral("forged")),
                          "a signature field refuses a typed value");
                }
            }

            AnnotationSpec redact;
            redact.type = AnnotationType::Redact;
            redact.pageIndex = 0;
            redact.quads = { QRectF(72, 90, 220, 14) };
            check(annotations::add(*document, redact) != 0, "a redaction can be marked");
            check(!forms::flatten(*document, true, true),
                  "flattening refuses pending redactions");

            const QByteArray docx = office::toDocx(
                QStringLiteral("before\fafter\u0001end"));
            const QStringList paragraphs = office::paragraphsFromDocx(docx);
            check(!paragraphs.isEmpty() && !paragraphs.first().contains(QChar(0x000c))
                      && !paragraphs.first().contains(QChar(0x0001)),
                  "office export strips XML-illegal controls");
            check(office::paragraphsFromDocx(QByteArray("not a zip")).isEmpty(),
                  "a corrupt office package reads as empty");
            const QList<QStringList> rows =
                office::rowsFromXlsx(office::toXlsx({ { QStringLiteral("a") } }));
            checkEqual(rows.size(), qsizetype(1), "xlsx round-trips one row");

            bool threw = false;
            try {
                (void)exporter::pagesToImages(*document, { 0 }, workDir,
                                              QStringLiteral("page"),
                                              QStringLiteral("exe"), 96);
            } catch (const std::exception &) {
                threw = true;
            }
            check(threw, "page image export refuses unknown formats");
            const QStringList escaped = exporter::pagesToImages(
                *document, { 0, 0 }, workDir, QStringLiteral("../evil"),
                QStringLiteral("png"), 72);
            checkEqual(escaped.size(), qsizetype(1),
                       "duplicate pages export once and the name cannot escape");
            check(!escaped.isEmpty()
                      && QFileInfo(escaped.first()).absolutePath()
                             == QFileInfo(workDir).absoluteFilePath(),
                  "the exported image stays in the chosen folder");
        }

        std::printf("audit render queue\n");
        {
            DocumentSession session;
            QString error;
            check(session.load(source, QString(), &error), "session opens for render test");
            const RenderKey key = RenderKey::make(0, 2.0, 0);
            (void)session.renderQueue()->request(0, 2.0, 0);
            session.renderQueue()->discardQueued();
            QEventLoop loop;
            QTimer::singleShot(1500, &loop, &QEventLoop::quit);
            loop.exec();
            check(session.renderQueue()->cached(key).isNull(),
                  "a discarded render never enters the cache");
        }

        std::printf("audit ocr paths\n");
        {
            auto document = PdfDocument::open(source);
            const QString tessdata = exporter::defaultTessdataDir();
            const bool hasEng =
                !tessdata.isEmpty()
                && exporter::installedOcrLanguages(tessdata).contains(QStringLiteral("eng"));
            if (!hasEng) {
                std::printf("  OCR SKIPPED: unicode/cancel checks need eng data\n");
            } else {
                std::printf("  OCR RAN: unicode/cancel checks with eng data\n");
                const QString unicodeOut =
                    QDir(workDir).filePath(QStringLiteral("Résultat OCR.PDF"));
                exporter::toSearchablePdf(*document, unicodeOut, QStringLiteral("eng"),
                                          tessdata, 120);
                check(QFileInfo(unicodeOut).size() > 1000,
                      "OCR writes to a Unicode .PDF destination");

                QFile existing(unicodeOut);
                check(existing.open(QIODevice::WriteOnly | QIODevice::Truncate)
                          && existing.write("keep me") == 7,
                      "seed an existing OCR output");
                existing.close();
                exporter::toSearchablePdf(
                    *document, unicodeOut, QStringLiteral("eng"), tessdata, 120,
                    [](int, int) { return false; });
                QFile kept(unicodeOut);
                check(kept.open(QIODevice::ReadOnly) && kept.readAll() == "keep me",
                      "cancelling OCR preserves the existing output");
            }
        }


        std::printf("wave2 core\n");
        {
            auto document = PdfDocument::open(source);
            const auto fieldNamed = [&document](const QString &name) {
                for (const FormField &field : forms::all(*document)) {
                    if (field.name == name)
                        return field;
                }
                return FormField{};
            };

            // Form field properties: max length, required, choice rules.
            check(forms::createField(*document, 0, forms::NewFieldKind::Text,
                                     QStringLiteral("w2name"), QRectF(72, 500, 180, 20), {}),
                  "wave2 text field created");
            FormField text = fieldNamed(QStringLiteral("w2name"));
            check(forms::setMaxLength(*document, text.pageIndex, text.objectNumber, 3),
                  "max length can be set");
            check(forms::setRequired(*document, text.pageIndex, text.objectNumber, true),
                  "required can be set");
            text = fieldNamed(QStringLiteral("w2name"));
            checkEqual(text.maxLength, 3, "max length reads back");
            check(text.required, "required reads back");
            check(!forms::setValue(*document, text.pageIndex, text.objectNumber,
                                   QStringLiteral("abcd")),
                  "a value over max length is refused");
            check(forms::setValue(*document, text.pageIndex, text.objectNumber,
                                  QStringLiteral("abc")),
                  "a value at max length is accepted");

            check(forms::createField(*document, 0, forms::NewFieldKind::Combo,
                                     QStringLiteral("w2colour"), QRectF(72, 530, 180, 20),
                                     { QStringLiteral("Red"), QStringLiteral("Green") }),
                  "closed combo created");
            FormField combo = fieldNamed(QStringLiteral("w2colour"));
            check(!combo.editableCombo, "closed combo is not editable");
            check(!forms::setValue(*document, combo.pageIndex, combo.objectNumber,
                                   QStringLiteral("Blue")),
                  "closed combo refuses a value outside its options");
            check(forms::setValue(*document, combo.pageIndex, combo.objectNumber,
                                  QStringLiteral("Red")),
                  "closed combo accepts an option");
            check(forms::setEditableCombo(*document, combo.pageIndex, combo.objectNumber,
                                          true),
                  "combo can be made editable after creation");
            check(fieldNamed(QStringLiteral("w2colour")).editableCombo,
                  "editable flag reads back");
            check(forms::setValue(*document, combo.pageIndex, combo.objectNumber,
                                  QStringLiteral("Blue")),
                  "now-editable combo accepts typed text");
            check(forms::setEditableCombo(*document, combo.pageIndex, combo.objectNumber,
                                          false),
                  "combo can be closed again");
            check(!fieldNamed(QStringLiteral("w2colour")).editableCombo,
                  "closed flag reads back");
            check(!forms::setMultiSelect(*document, combo.pageIndex, combo.objectNumber, true),
                  "multi-select is refused on a combo box");

            check(forms::createField(*document, 0, forms::NewFieldKind::EditableCombo,
                                     QStringLiteral("w2city"), QRectF(72, 560, 180, 20),
                                     { QStringLiteral("Dhaka") }),
                  "editable combo created");
            FormField editable = fieldNamed(QStringLiteral("w2city"));
            check(editable.editableCombo, "editable combo reads back as editable");
            check(forms::setValue(*document, editable.pageIndex, editable.objectNumber,
                                  QStringLiteral("Chattogram")),
                  "editable combo accepts typed text");

            check(forms::createField(*document, 0, forms::NewFieldKind::MultiSelectListBox,
                                     QStringLiteral("w2tags"), QRectF(72, 590, 180, 40),
                                     { QStringLiteral("A"), QStringLiteral("B"),
                                       QStringLiteral("C") }),
                  "multi-select list box created");
            FormField tags = fieldNamed(QStringLiteral("w2tags"));
            check(tags.multiSelect, "multi-select reads back");
            check(forms::setValues(*document, tags.pageIndex, tags.objectNumber,
                                   { QStringLiteral("A"), QStringLiteral("C") }),
                  "several values can be selected");
            tags = fieldNamed(QStringLiteral("w2tags"));
            checkEqual(tags.values.size(), qsizetype(2), "both selections read back");
            check(!forms::setValues(*document, tags.pageIndex, tags.objectNumber,
                                    { QStringLiteral("A"), QStringLiteral("Nope") }),
                  "multi-select refuses a value outside its options");
            check(forms::setMultiSelect(*document, tags.pageIndex, tags.objectNumber, false),
                  "list box can be made single-select");
            check(!fieldNamed(QStringLiteral("w2tags")).multiSelect,
                  "single-select flag reads back");
            check(forms::setMultiSelect(*document, tags.pageIndex, tags.objectNumber, true),
                  "list box can be made multi-select again");
            check(fieldNamed(QStringLiteral("w2tags")).multiSelect,
                  "multi-select flag reads back again");
            check(!forms::setEditableCombo(*document, tags.pageIndex, tags.objectNumber, true),
                  "editable-combo is refused on a list box");

            // Attachment rename, including the duplicate guard.
            check(document->addEmbeddedFile(QStringLiteral("w2-a.txt"), QByteArray("data"),
                                            QStringLiteral("text/plain")),
                  "attachment for rename added");
            check(document->addEmbeddedFile(QStringLiteral("w2-c.txt"), QByteArray("x"),
                                            QStringLiteral("text/plain")),
                  "second attachment added");
            check(document->renameEmbeddedFile(QStringLiteral("w2-a.txt"),
                                               QStringLiteral("w2-b.txt")),
                  "attachment can be renamed");
            check(!document->renameEmbeddedFile(QStringLiteral("w2-b.txt"),
                                                QStringLiteral("w2-c.txt")),
                  "renaming onto an existing attachment is refused");
            check(!document->renameEmbeddedFile(QStringLiteral("w2-missing.txt"),
                                                QStringLiteral("w2-d.txt")),
                  "renaming a missing attachment is refused");
            bool renamedListed = false;
            for (const EmbeddedFile &file : document->embeddedFiles())
                renamedListed = renamedListed || file.name == QStringLiteral("w2-b.txt");
            check(renamedListed, "renamed attachment lists under its new name");

            // Annotation reply threading and resolved state.
            AnnotationSpec note;
            note.type = AnnotationType::Note;
            note.pageIndex = 0;
            note.rect = QRectF(500, 90, 20, 20);
            note.contents = QStringLiteral("parent comment");
            const int parent = annotations::add(*document, note);
            check(parent != 0, "parent comment created");
            AnnotationSpec reply;
            reply.type = AnnotationType::Note;
            reply.pageIndex = 0;
            reply.rect = QRectF(500, 120, 20, 20);
            reply.contents = QStringLiteral("a reply");
            reply.inReplyTo = parent;
            const int replyNumber = annotations::add(*document, reply);
            check(replyNumber != 0, "reply comment created");
            check(annotations::setResolved(*document, 0, parent, true),
                  "comment can be resolved");
            bool replyThreaded = false;
            bool parentResolved = false;
            for (const Annotation &annotation : annotations::onPage(*document, 0)) {
                if (annotation.objectNumber == replyNumber)
                    replyThreaded = annotation.inReplyTo == parent;
                if (annotation.objectNumber == parent)
                    parentResolved = annotation.resolved
                        && annotation.state == QStringLiteral("Completed");
            }
            check(replyThreaded, "reply points at its parent");
            check(parentResolved, "resolved state reads back");
            check(!annotations::setState(*document, 0, parent, QStringLiteral("Bogus")),
                  "an unknown review state is refused");

            // Print/hidden flags round-trip through /F.
            check(annotations::setFlags(*document, 0, parent, false, true),
                  "annotation flags can be set");
            bool flagsReadBack = false;
            for (const Annotation &annotation : annotations::onPage(*document, 0)) {
                if (annotation.objectNumber == parent)
                    flagsReadBack = !annotation.print && annotation.hidden;
            }
            check(flagsReadBack, "print/hidden flags read back");
            auto flagsReopened = PdfDocument::openFromBytes(document->toBytes(), QString());
            bool flagsSurviveSave = false;
            for (const Annotation &annotation : annotations::onPage(*flagsReopened, 0)) {
                // Matched by contents, not object number: the default save
                // garbage-collects, which renumbers objects in the output
                // (and in this document), so `parent` no longer names it.
                if (annotation.contents == QStringLiteral("parent comment"))
                    flagsSurviveSave = !annotation.print && annotation.hidden;
            }
            check(flagsSurviveSave, "print/hidden flags survive a save and reopen");
            int parentNow = 0;
            for (const Annotation &annotation : annotations::onPage(*document, 0)) {
                if (annotation.contents == QStringLiteral("parent comment"))
                    parentNow = annotation.objectNumber;
            }
            check(parentNow != 0, "hidden annotation is still listed after a save");
            check(annotations::setFlags(*document, 0, parentNow, true, false),
                  "annotation flags can be restored");
            check(!annotations::setFlags(*document, 0, 999999, true, false),
                  "setting flags on a missing annotation is refused");

            // Fonts, JavaScript, outline text, crop box, search, counts.
            const QList<FontInfo> fonts = document->fonts();
            check(!fonts.isEmpty() && !fonts.first().name.isEmpty(),
                  "document fonts are listed with names");

            check(document->addJavaScript(QStringLiteral("w2script"),
                                          QStringLiteral("app.alert('hi');")),
                  "document JavaScript can be added");
            const QList<JavaScriptAction> scripts = document->javaScriptActions();
            checkEqual(scripts.size(), qsizetype(1), "JavaScript action is listed");
            check(!scripts.isEmpty()
                      && scripts.first().code.contains(QStringLiteral("app.alert")),
                  "JavaScript code reads back");
            check(document->removeJavaScript(QStringLiteral("w2script")),
                  "JavaScript action can be removed");
            check(document->javaScriptActions().isEmpty(), "JavaScript list is empty again");
            check(document->addJavaScript(QStringLiteral("w2again"), QStringLiteral("1;")),
                  "second script added for remove-all");
            checkEqual(document->removeAllJavaScript(), 1, "remove-all removes the script");

            check(document->importOutline(
                      QStringLiteral("Alpha\t1\n\tBeta\t2\nGamma\t1")),
                  "outline text can be imported");
            checkEqual(document->outline().size(), qsizetype(2),
                       "imported outline has two roots");
            check(!document->outline().isEmpty()
                      && document->outline().first().children.size() == 1,
                  "imported outline keeps nesting");
            check(document->exportOutline().contains(QStringLiteral("Beta\t2")),
                  "outline exports back to text");
            check(!document->importOutline(QStringLiteral("Nowhere\t9999")),
                  "outline import refuses a page outside the document");

            const QRectF crop = document->pageCropBox(0);
            check(!crop.isEmpty(), "crop box reads back");
            document->setPageCropBox(0, crop.adjusted(36, 36, -36, -36));
            check(document->pageCropBox(0).width() < crop.width(),
                  "crop box can be set directly");
            bool cropThrew = false;
            try {
                document->setPageCropBox(0, crop.adjusted(-100, -100, 100, 100));
            } catch (const std::exception &) {
                cropThrew = true;
            }
            check(cropThrew, "a crop box outside the media box is refused");

            const DocumentSearchResult found =
                document->searchDocument(QStringLiteral("SweetPDF"), {});
            check(found.totalHits > 0 && !found.cancelled,
                  "document search finds hits on every page scan");
            checkEqual(found.pagesScanned, document->pageCount(),
                       "document search scans all pages");
            const DocumentSearchResult cancelled = document->searchDocument(
                QStringLiteral("SweetPDF"), {}, [](int, int) { return false; });
            check(cancelled.cancelled && cancelled.pagesScanned == 0,
                  "document search can be cancelled before it starts");
            const TextStats stats = document->textStats();
            check(stats.words > 0 && stats.characters >= stats.words,
                  "word and character counts are reported");
            const TextStats cancelledStats =
                document->textStats([](int, int) { return false; });
            check(cancelledStats.cancelled && cancelledStats.words == 0,
                  "word count can be cancelled");
        }

        std::printf("wave2 session/layers\n");
        {
            DocumentSession session;
            QString error;
            check(session.load(source, QString(), &error), "session opens for wave2");
            session.setTool(Tool::Polygon);
            check(session.tool() == Tool::Polygon, "polygon tool exists");
            session.setTool(Tool::PolyLine);
            check(session.tool() == Tool::PolyLine, "polyline tool exists");

            AnnotationSpec polygon;
            polygon.type = AnnotationType::Polygon;
            polygon.pageIndex = 0;
            polygon.points = { QPointF(100, 100), QPointF(200, 100), QPointF(150, 180) };
            polygon.color = Qt::red;
            const int beforeCount = int(session.annotationsOnPage(0).size());
            check(session.addAnnotation(polygon), "polygon added through the session");
            checkEqual(int(session.annotationsOnPage(0).size()), beforeCount + 1,
                       "polygon is on the page");
            session.undoStack()->undo();
            checkEqual(int(session.annotationsOnPage(0).size()), beforeCount,
                       "undo removes the polygon");
            session.undoStack()->redo();
            checkEqual(int(session.annotationsOnPage(0).size()), beforeCount + 1,
                       "redo restores the polygon");

            const int polygonNumber = session.annotationsOnPage(0).last().objectNumber;
            check(session.setAnnotationResolved(0, polygonNumber, true),
                  "session can resolve a comment");
            session.undoStack()->undo();
            bool stillResolved = false;
            for (const Annotation &annotation : session.annotationsOnPage(0)) {
                if (annotation.objectNumber == polygonNumber)
                    stillResolved = annotation.resolved;
            }
            check(!stillResolved, "undo reopens the comment");

            const auto polygonFlags = [&session, polygonNumber] {
                for (const Annotation &annotation : session.annotationsOnPage(0)) {
                    if (annotation.objectNumber == polygonNumber)
                        return annotation.print && !annotation.hidden;
                }
                return false;
            };
            check(polygonFlags(), "polygon starts printable and shown");
            check(session.setAnnotationFlags(0, polygonNumber, false, true),
                  "session can set annotation flags");
            check(!polygonFlags(), "flags change through the session");
            check(!session.setAnnotationFlags(0, polygonNumber, false, true),
                  "setting the same flags again is not an edit");
            session.undoStack()->undo();
            check(polygonFlags(), "undo restores the annotation flags");
            session.undoStack()->redo();
            check(!polygonFlags(), "redo reapplies the annotation flags");
            session.undoStack()->undo();

            check(session.addEmbeddedFile(QStringLiteral("w2-session.txt"),
                                          QByteArray("hi"), QStringLiteral("text/plain")),
                  "session attachment added");
            check(session.renameEmbeddedFile(QStringLiteral("w2-session.txt"),
                                             QStringLiteral("w2-renamed.txt")),
                  "session attachment renamed");
            session.undoStack()->undo();
            bool oldNameBack = false;
            for (const EmbeddedFile &file : session.document()->embeddedFiles())
                oldNameBack = oldNameBack || file.name == QStringLiteral("w2-session.txt");
            check(oldNameBack, "undo restores the attachment name");

            // Locked optional-content layer: create, lock, reopen, refuse.
            auto layered = PdfDocument::createEmpty(QSizeF(595, 842));
            const int layerIndex = layered->addLayer(QStringLiteral("W2 Layer"));
            check(layerIndex >= 0, "a layer can be added");
            check(layered->setLayerLocked(layerIndex, true), "layer can be locked");
            auto reopened = PdfDocument::openFromBytes(layered->toBytes(), QString());
            const QList<OptionalLayer> layers = reopened->layers();
            check(!layers.isEmpty() && layers.first().locked,
                  "locked layer reads back after reopening");
            check(!reopened->setLayerEnabled(0, false),
                  "a locked layer refuses to toggle");
            check(reopened->setLayerLocked(0, false), "layer can be unlocked");
            check(reopened->setLayerEnabled(0, false),
                  "an unlocked layer toggles again");
        }

    } catch (const std::exception &failure) {
        std::fprintf(stderr, "edit test threw: %s\n", failure.what());
        return 1;
    }

    std::printf(failures == 0 ? "all edit checks passed\n" : "%d check(s) failed\n", failures);
    return failures == 0 ? 0 : 1;
}
