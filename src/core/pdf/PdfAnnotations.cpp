#include "core/pdf/PdfAnnotations.h"

#include "core/pdf/Geometry.h"
#include "core/pdf/MuContext.h"
#include "core/pdf/PdfDocument.h"
#include "core/util/Logging.h"

#include <QCoreApplication>
#include <QStringList>

#include <algorithm>

#include <mupdf/pdf.h>

namespace sweet::core::annotations {
namespace {

AnnotationType fromMuType(enum pdf_annot_type type)
{
    switch (type) {
    case PDF_ANNOT_HIGHLIGHT:
        return AnnotationType::Highlight;
    case PDF_ANNOT_UNDERLINE:
        return AnnotationType::Underline;
    case PDF_ANNOT_STRIKE_OUT:
        return AnnotationType::StrikeOut;
    case PDF_ANNOT_SQUIGGLY:
        return AnnotationType::Squiggly;
    case PDF_ANNOT_INK:
        return AnnotationType::Ink;
    case PDF_ANNOT_TEXT:
        return AnnotationType::Note;
    case PDF_ANNOT_FREE_TEXT:
        return AnnotationType::FreeText;
    case PDF_ANNOT_SQUARE:
        return AnnotationType::Square;
    case PDF_ANNOT_CIRCLE:
        return AnnotationType::Circle;
    case PDF_ANNOT_LINE:
        return AnnotationType::Line;
    case PDF_ANNOT_REDACT:
        return AnnotationType::Redact;
    case PDF_ANNOT_STAMP:
        return AnnotationType::Stamp;
    case PDF_ANNOT_POLYGON:
        return AnnotationType::Polygon;
    case PDF_ANNOT_POLY_LINE:
        return AnnotationType::PolyLine;
    case PDF_ANNOT_LINK:
        return AnnotationType::Link;
    case PDF_ANNOT_WIDGET:
        return AnnotationType::Widget;
    default:
        return AnnotationType::Other;
    }
}

enum pdf_annot_type toMuType(AnnotationType type)
{
    switch (type) {
    case AnnotationType::Highlight:
        return PDF_ANNOT_HIGHLIGHT;
    case AnnotationType::Underline:
        return PDF_ANNOT_UNDERLINE;
    case AnnotationType::StrikeOut:
        return PDF_ANNOT_STRIKE_OUT;
    case AnnotationType::Squiggly:
        return PDF_ANNOT_SQUIGGLY;
    case AnnotationType::Ink:
        return PDF_ANNOT_INK;
    case AnnotationType::Note:
        return PDF_ANNOT_TEXT;
    case AnnotationType::FreeText:
        return PDF_ANNOT_FREE_TEXT;
    case AnnotationType::Square:
        return PDF_ANNOT_SQUARE;
    case AnnotationType::Circle:
        return PDF_ANNOT_CIRCLE;
    case AnnotationType::Line:
        return PDF_ANNOT_LINE;
    case AnnotationType::Redact:
        return PDF_ANNOT_REDACT;
    case AnnotationType::Stamp:
        return PDF_ANNOT_STAMP;
    case AnnotationType::Polygon:
        return PDF_ANNOT_POLYGON;
    case AnnotationType::PolyLine:
        return PDF_ANNOT_POLY_LINE;
    default:
        return PDF_ANNOT_SQUARE;
    }
}

bool isTextMarkup(AnnotationType type)
{
    return type == AnnotationType::Highlight || type == AnnotationType::Underline
        || type == AnnotationType::StrikeOut || type == AnnotationType::Squiggly;
}

/// PDF colours are component arrays; MuPDF picks the space from the count.
int colorComponents(const QColor &color, float out[4])
{
    if (!color.isValid())
        return 0;
    out[0] = float(color.redF());
    out[1] = float(color.greenF());
    out[2] = float(color.blueF());
    return 3;
}

QColor colorFromComponents(int count, const float components[4])
{
    switch (count) {
    case 1:
        return QColor::fromRgbF(components[0], components[0], components[0]);
    case 3:
        return QColor::fromRgbF(components[0], components[1], components[2]);
    case 4: {
        // CMYK, converted the same naive way MuPDF does for display.
        const float k = components[3];
        return QColor::fromRgbF((1 - components[0]) * (1 - k), (1 - components[1]) * (1 - k),
                                (1 - components[2]) * (1 - k));
    }
    default:
        return {};
    }
}

QColor colorOf(fz_context *ctx, pdf_annot *annot)
{
    int count = 0;
    float components[4] = { 0, 0, 0, 0 };
    fz_try(ctx)
        pdf_annot_color(ctx, annot, &count, components);
    fz_catch(ctx)
        return {};

    return colorFromComponents(count, components);
}

/// FreeText stores the ink colour in the default appearance. `/C` is the box
/// fill, so reading that would report the background instead of the text.
QColor freeTextColor(fz_context *ctx, pdf_annot *annot)
{
    const char *font = nullptr;
    float size = 0;
    int count = 0;
    float components[4] = { 0, 0, 0, 0 };
    fz_try(ctx)
        pdf_annot_default_appearance(ctx, annot, &font, &size, &count, components);
    fz_catch(ctx)
        return {};
    return colorFromComponents(count, components);
}

/// Writes the text colour into `/DA` and drops `/C`. A FreeText `/C` is painted
/// as a solid fill behind the glyphs, so a black text colour becomes a black bar.
void applyFreeTextColor(fz_context *ctx, pdf_annot *annot, const QColor &color, qreal fontSize)
{
    pdf_dict_del(ctx, pdf_annot_obj(ctx, annot), PDF_NAME(C));

    float components[4] = { 0, 0, 0, 0 };
    int count = colorComponents(color, components);
    if (count == 0) {
        count = 3;
    }

    const char *font = nullptr;
    float size = 0;
    int existingCount = 0;
    float existing[4] = { 0, 0, 0, 0 };
    fz_try(ctx)
        pdf_annot_default_appearance(ctx, annot, &font, &size, &existingCount, existing);
    fz_catch(ctx) {
        font = nullptr;
        size = 0;
    }
    if (!font || !font[0])
        font = "Helv";
    if (fontSize > 0)
        size = float(fontSize);
    if (size <= 0)
        size = 11;
    pdf_set_annot_default_appearance(ctx, annot, font, size, count, components);
}

Annotation describe(fz_context *ctx, pdf_annot *annot, int pageIndex)
{
    Annotation described;
    described.pageIndex = pageIndex;
    described.objectNumber = pdf_to_num(ctx, pdf_annot_obj(ctx, annot));
    described.type = fromMuType(pdf_annot_type(ctx, annot));
    described.rect = toQRectF(pdf_bound_annot(ctx, annot));
    described.color = described.type == AnnotationType::FreeText ? freeTextColor(ctx, annot)
                                                                 : colorOf(ctx, annot);
    described.editable = described.type != AnnotationType::Widget
        && described.type != AnnotationType::Other && described.type != AnnotationType::Link;

    fz_try(ctx)
        described.opacity = pdf_annot_opacity(ctx, annot);
    fz_catch(ctx)
        described.opacity = 1.0;

    fz_try(ctx) {
        if (const char *contents = pdf_annot_contents(ctx, annot))
            described.contents = QString::fromUtf8(contents);
        if (const char *author = pdf_annot_author(ctx, annot))
            described.author = QString::fromUtf8(author);
        const int64_t modified = pdf_annot_modification_date(ctx, annot);
        if (modified > 0)
            described.modified = QDateTime::fromSecsSinceEpoch(modified);
    }
    fz_catch(ctx) {
        // Metadata is optional: an annotation without it is still usable.
    }

    if (isTextMarkup(described.type)) {
        fz_try(ctx) {
            const int quads = pdf_annot_quad_point_count(ctx, annot);
            for (int index = 0; index < quads; ++index)
                described.quads.append(toQRectF(pdf_annot_quad_point(ctx, annot, index)));
        }
        fz_catch(ctx) {
            described.quads.clear();
        }
    } else if (described.type == AnnotationType::Ink) {
        // Read back the strokes so deleting a drawing stays undoable.
        fz_try(ctx) {
            const int strokes = pdf_annot_ink_list_count(ctx, annot);
            for (int stroke = 0; stroke < strokes; ++stroke) {
                QPolygonF points;
                const int vertices = pdf_annot_ink_list_stroke_count(ctx, annot, stroke);
                points.reserve(vertices);
                for (int vertex = 0; vertex < vertices; ++vertex) {
                    const fz_point point =
                        pdf_annot_ink_list_stroke_vertex(ctx, annot, stroke, vertex);
                    points.append(QPointF(point.x, point.y));
                }
                described.strokes.append(points);
            }
        }
        fz_catch(ctx) {
            described.strokes.clear();
        }
    } else if (described.type == AnnotationType::Line) {
        fz_try(ctx) {
            fz_point a{};
            fz_point b{};
            pdf_annot_line(ctx, annot, &a, &b);
            described.lineStart = QPointF(a.x, a.y);
            described.lineEnd = QPointF(b.x, b.y);
            enum pdf_line_ending startStyle = PDF_ANNOT_LE_NONE;
            enum pdf_line_ending endStyle = PDF_ANNOT_LE_NONE;
            pdf_annot_line_ending_styles(ctx, annot, &startStyle, &endStyle);
            described.lineStartStyle = static_cast<LineEnding>(startStyle);
            described.lineEndStyle = static_cast<LineEnding>(endStyle);
        }
        fz_catch(ctx) {
            described.lineStart = {};
            described.lineEnd = {};
        }
    } else if (described.type == AnnotationType::Stamp) {
        fz_try(ctx) {
            if (const char *name = pdf_annot_icon_name(ctx, annot))
                described.iconName = QString::fromUtf8(name);
        }
        fz_catch(ctx) {
            described.iconName.clear();
        }
    }

    fz_try(ctx) {
        int count = 0;
        float components[4] = { 0, 0, 0, 0 };
        pdf_annot_interior_color(ctx, annot, &count, components);
        described.interiorColor = colorFromComponents(count, components);
        if (described.type == AnnotationType::FreeText) {
            const char *font = nullptr;
            float size = 0;
            int daCount = 0;
            float daComponents[4] = { 0, 0, 0, 0 };
            pdf_annot_default_appearance(ctx, annot, &font, &size, &daCount, daComponents);
            if (size > 0)
                described.fontSize = size;
        }
        if (described.type == AnnotationType::Polygon
            || described.type == AnnotationType::PolyLine) {
            const int vertices = pdf_annot_vertex_count(ctx, annot);
            for (int index = 0; index < vertices; ++index) {
                const fz_point point = pdf_annot_vertex(ctx, annot, index);
                if (described.strokes.isEmpty())
                    described.strokes.append(QPolygonF());
                described.strokes.first().append(QPointF(point.x, point.y));
            }
        }
    }
    fz_catch(ctx) {
        // Optional detail; the annotation itself is still usable.
    }

    // Separate from the block above: pdf_annot_interior_color throws for
    // types without an interior (notes), and that must not take the reply
    // link, review state and flags down with it.
    fz_try(ctx) {
        pdf_obj *parent = pdf_dict_get(ctx, pdf_annot_obj(ctx, annot), PDF_NAME(IRT));
        if (parent)
            described.inReplyTo = pdf_to_num(ctx, parent);
        if (pdf_obj *state = pdf_dict_gets(ctx, pdf_annot_obj(ctx, annot), "State")) {
            if (const char *name = pdf_to_name(ctx, state))
                described.state = QString::fromUtf8(name);
        }
        described.resolved = described.state == QStringLiteral("Completed")
            || described.state == QStringLiteral("Accepted");
        const int flags = pdf_annot_flags(ctx, annot);
        described.print = (flags & 4) != 0;  // PDF_ANNOT_IS_PRINT
        described.hidden = (flags & 2) != 0; // PDF_ANNOT_IS_HIDDEN
    }
    fz_catch(ctx) {
        // Optional detail; the annotation itself is still usable.
    }

    fz_try(ctx)
        described.borderWidth = pdf_annot_border_width(ctx, annot);
    fz_catch(ctx)
        described.borderWidth = 1.5;

    return described;
}

/// The page's raw /Annots entries. MuPDF's annotation chain drops hidden
/// annotations when a page is (re)loaded, so anything that must still see
/// them - listing, unhiding - has to look here as well.
QList<pdf_obj *> rawAnnots(fz_context *ctx, pdf_document *pdf, int pageIndex)
{
    QList<pdf_obj *> entries;
    pdf_obj *pageObject = pdf_lookup_page_obj(ctx, pdf, pageIndex);
    pdf_obj *annots = pageObject ? pdf_dict_gets(ctx, pageObject, "Annots") : nullptr;
    if (!annots || !pdf_is_array(ctx, annots))
        return entries;
    const int count = pdf_array_len(ctx, annots);
    for (int index = 0; index < count; ++index)
        entries.append(pdf_array_get(ctx, annots, index));
    return entries;
}

/// Enough of an annotation for the panels, read straight from its
/// dictionary. Used for entries MuPDF's chain does not surface (hidden
/// ones); geometry detail is left to the chain path.
Annotation describeRaw(fz_context *ctx, pdf_obj *object, int pageIndex)
{
    Annotation described;
    described.pageIndex = pageIndex;
    described.objectNumber = pdf_to_num(ctx, object);
    if (const char *subtype = pdf_to_name(ctx, pdf_dict_gets(ctx, object, "Subtype")))
        described.type = fromMuType(pdf_annot_type_from_string(ctx, subtype));
    described.editable = described.type != AnnotationType::Widget
        && described.type != AnnotationType::Other && described.type != AnnotationType::Link;
    if (pdf_obj *rect = pdf_dict_gets(ctx, object, "Rect"); rect && pdf_is_array(ctx, rect)
        && pdf_array_len(ctx, rect) == 4) {
        const qreal x0 = pdf_to_real(ctx, pdf_array_get(ctx, rect, 0));
        const qreal y0 = pdf_to_real(ctx, pdf_array_get(ctx, rect, 1));
        const qreal x1 = pdf_to_real(ctx, pdf_array_get(ctx, rect, 2));
        const qreal y1 = pdf_to_real(ctx, pdf_array_get(ctx, rect, 3));
        described.rect = QRectF(QPointF(x0, y0), QPointF(x1, y1)).normalized();
    }
    if (const char *contents = pdf_to_text_string(ctx, pdf_dict_gets(ctx, object, "Contents")))
        described.contents = QString::fromUtf8(contents);
    if (const char *author = pdf_to_text_string(ctx, pdf_dict_gets(ctx, object, "T")))
        described.author = QString::fromUtf8(author);
    if (pdf_obj *parent = pdf_dict_gets(ctx, object, "IRT"))
        described.inReplyTo = pdf_to_num(ctx, parent);
    if (const char *state = pdf_to_name(ctx, pdf_dict_gets(ctx, object, "State")))
        described.state = QString::fromUtf8(state);
    described.resolved = described.state == QStringLiteral("Completed")
        || described.state == QStringLiteral("Accepted");
    const int flags = pdf_to_int(ctx, pdf_dict_gets(ctx, object, "F"));
    described.print = (flags & PDF_ANNOT_IS_PRINT) != 0;
    described.hidden = (flags & PDF_ANNOT_IS_HIDDEN) != 0;
    described.opacity = qBound(0.0, pdf_to_real(ctx, pdf_dict_gets(ctx, object, "CA")), 1.0);
    if (described.opacity == 0.0)
        described.opacity = 1.0; // /CA absent reads as 0; the default is opaque.
    return described;
}

/// Runs `visitor` for the annotation with `objectNumber`, with the page loaded.
/// Returns false when the annotation is not there.
template <typename Visitor>
bool withAnnotation(PdfDocument &document, int pageIndex, int objectNumber, Visitor visitor)
{
    pdf_document *pdf = document.pdfHandle();
    if (!pdf || pageIndex < 0 || pageIndex >= document.pageCount())
        return false;

    fz_context *ctx = MuContext::forThread();
    const std::lock_guard<std::recursive_mutex> guard(document.parseMutex());

    pdf_page *page = nullptr;
    bool found = false;
    fz_var(page);
    fz_var(found);
    fz_try(ctx) {
        page = pdf_load_page(ctx, pdf, pageIndex);
        for (pdf_annot *annot = pdf_first_annot(ctx, page); annot;
             annot = pdf_next_annot(ctx, annot)) {
            if (pdf_to_num(ctx, pdf_annot_obj(ctx, annot)) != objectNumber)
                continue;
            visitor(ctx, page, annot);
            pdf_update_annot(ctx, annot);
            found = true;
            break;
        }
    }
    fz_always(ctx)
        fz_drop_page(ctx, reinterpret_cast<fz_page *>(page));
    fz_catch(ctx) {
        qCWarning(lcPdf) << "Annotation edit failed:" << MuContext::lastError(ctx);
        return false;
    }

    return found;
}

} // namespace

QList<Annotation> onPage(const PdfDocument &document, int pageIndex)
{
    QList<Annotation> found;
    pdf_document *pdf = document.pdfHandle();
    if (!pdf || pageIndex < 0 || pageIndex >= document.pageCount())
        return found;

    fz_context *ctx = MuContext::forThread();
    const std::lock_guard<std::recursive_mutex> guard(document.parseMutex());

    pdf_page *page = nullptr;
    fz_var(page);
    fz_try(ctx) {
        page = pdf_load_page(ctx, pdf, pageIndex);
        QList<int> seen;
        for (pdf_annot *annot = pdf_first_annot(ctx, page); annot;
             annot = pdf_next_annot(ctx, annot)) {
            found.append(describe(ctx, annot, pageIndex));
            seen.append(found.last().objectNumber);
        }
        // Hidden annotations fall out of MuPDF's chain on reload; without
        // this they would vanish from the panels and could never be unhidden.
        for (pdf_obj *entry : rawAnnots(ctx, pdf, pageIndex)) {
            const int number = pdf_to_num(ctx, entry);
            if (number == 0 || seen.contains(number))
                continue;
            const Annotation raw = describeRaw(ctx, entry, pageIndex);
            if (raw.type == AnnotationType::Widget || raw.type == AnnotationType::Link)
                continue; // Widgets and links have their own chains and panels.
            found.append(raw);
        }
    }
    fz_always(ctx)
        fz_drop_page(ctx, reinterpret_cast<fz_page *>(page));
    fz_catch(ctx) {
        qCWarning(lcPdf) << "Could not list annotations on page" << pageIndex + 1 << ":"
                         << MuContext::lastError(ctx);
        return {};
    }

    return found;
}

QList<Annotation> all(const PdfDocument &document)
{
    QList<Annotation> found;
    for (int index = 0; index < document.pageCount(); ++index)
        found.append(onPage(document, index));
    return found;
}

int add(PdfDocument &document, const AnnotationSpec &spec)
{
    document.ensureStructure();
    pdf_document *pdf = document.pdfHandle();
    if (!pdf || spec.pageIndex < 0 || spec.pageIndex >= document.pageCount())
        return 0;
    // Links and widgets have their own creation paths; silently making a
    // Square instead (the old toMuType default) corrupts the caller's intent.
    if (spec.type == AnnotationType::Link || spec.type == AnnotationType::Widget
        || spec.type == AnnotationType::Other)
        return 0;

    fz_context *ctx = MuContext::forThread();
    int objectNumber = 0;

    {
        const std::lock_guard<std::recursive_mutex> guard(document.parseMutex());
        pdf_page *page = nullptr;
        pdf_annot *annot = nullptr;
        fz_var(page);
        fz_var(annot);
        fz_var(objectNumber);
        fz_try(ctx) {
            page = pdf_load_page(ctx, pdf, spec.pageIndex);
            annot = pdf_create_annot(ctx, page, toMuType(spec.type));

            // FreeText `/C` is the box fill, not the ink. Setting it to the text
            // colour (black, for a replacement) paints a solid bar over the line.
            if (spec.type != AnnotationType::FreeText) {
                float components[4] = { 0, 0, 0, 0 };
                if (const int count = colorComponents(spec.color, components))
                    pdf_set_annot_color(ctx, annot, count, components);
            }
            if (spec.opacity < 1.0)
                pdf_set_annot_opacity(ctx, annot, float(qBound(0.0, spec.opacity, 1.0)));
            {
                int flags = pdf_annot_flags(ctx, annot);
                flags = spec.print ? (flags | 4) : (flags & ~4);
                flags = spec.hidden ? (flags | 2) : (flags & ~2);
                pdf_set_annot_flags(ctx, annot, flags);
            }

            if (isTextMarkup(spec.type) || spec.type == AnnotationType::Redact) {
                QList<fz_quad> quads;
                quads.reserve(spec.quads.size());
                for (const QRectF &box : spec.quads)
                    quads.append(fz_quad_from_rect(toFzRect(box)));
                if (!quads.isEmpty())
                    pdf_set_annot_quad_points(ctx, annot, int(quads.size()), quads.constData());
                else if (!spec.rect.isEmpty())
                    pdf_set_annot_rect(ctx, annot, toFzRect(spec.rect));
            } else if (spec.type == AnnotationType::Ink) {
                for (const QPolygonF &stroke : spec.strokes) {
                    if (stroke.isEmpty())
                        continue;
                    pdf_add_annot_ink_list_stroke(ctx, annot);
                    for (const QPointF &point : stroke) {
                        pdf_add_annot_ink_list_stroke_vertex(
                            ctx, annot, fz_make_point(float(point.x()), float(point.y())));
                    }
                }
                pdf_set_annot_border_width(ctx, annot, float(spec.borderWidth));
            } else if (spec.type == AnnotationType::Polygon
                       || spec.type == AnnotationType::PolyLine) {
                QList<fz_point> vertices;
                vertices.reserve(spec.points.size());
                for (const QPointF &point : spec.points)
                    vertices.append(fz_make_point(float(point.x()), float(point.y())));
                if (vertices.size() >= 2)
                    pdf_set_annot_vertices(ctx, annot, int(vertices.size()),
                                           vertices.constData());
                pdf_set_annot_border_width(ctx, annot,
                                           float(qBound(0.0, spec.borderWidth, 32.0)));
                float interior[4] = { 0, 0, 0, 0 };
                if (const int count = colorComponents(spec.interiorColor, interior))
                    pdf_set_annot_interior_color(ctx, annot, count, interior);
            } else if (spec.type == AnnotationType::Note) {
                // Sticky notes are a fixed-size marker wherever they are dropped.
                const QPointF at = spec.rect.topLeft();
                pdf_set_annot_rect(ctx, annot,
                                   toFzRect(QRectF(at, QSizeF(20, 20))));
            } else if (spec.type == AnnotationType::Line) {
                QPointF a = spec.lineStart;
                QPointF b = spec.lineEnd;
                if (!spec.hasLineEndpoints && !spec.rect.isEmpty()) {
                    a = spec.rect.topLeft();
                    b = spec.rect.bottomRight();
                }
                pdf_set_annot_line(ctx, annot, fz_make_point(float(a.x()), float(a.y())),
                                   fz_make_point(float(b.x()), float(b.y())));
                pdf_set_annot_border_width(ctx, annot, float(spec.borderWidth));
                pdf_set_annot_line_ending_styles(
                    ctx, annot, static_cast<enum pdf_line_ending>(spec.lineStartStyle),
                    static_cast<enum pdf_line_ending>(spec.lineEndStyle));
            } else {
                if (!spec.rect.isEmpty())
                    pdf_set_annot_rect(ctx, annot, toFzRect(spec.rect));
                if (spec.type == AnnotationType::Square || spec.type == AnnotationType::Circle) {
                    pdf_set_annot_border_width(ctx, annot, float(spec.borderWidth));
                    float interior[4] = { 0, 0, 0, 0 };
                    if (const int count = colorComponents(spec.interiorColor, interior))
                        pdf_set_annot_interior_color(ctx, annot, count, interior);
                }
                if (spec.type == AnnotationType::Stamp && !spec.iconName.isEmpty())
                    pdf_set_annot_icon_name(ctx, annot, spec.iconName.toUtf8().constData());
                if (spec.type == AnnotationType::FreeText) {
                    applyFreeTextColor(ctx, annot, spec.color, spec.fontSize);
                    // Replacement text should look like page content, not a boxed note.
                    pdf_set_annot_border_width(ctx, annot, float(qMax(0.0, spec.borderWidth)));
                }
            }

            if (!spec.contents.isEmpty())
                pdf_set_annot_contents(ctx, annot, spec.contents.toUtf8().constData());
            if (!spec.author.isEmpty())
                pdf_set_annot_author(ctx, annot, spec.author.toUtf8().constData());

            if (spec.inReplyTo > 0) {
                pdf_obj *parent = pdf_new_indirect(ctx, document.pdfHandle(), spec.inReplyTo, 0);
                pdf_dict_put_drop(ctx, pdf_annot_obj(ctx, annot), PDF_NAME(IRT), parent);
                pdf_dict_put(ctx, pdf_annot_obj(ctx, annot), PDF_NAME(RT), PDF_NAME(R));
            }

            if (!spec.state.isEmpty()) {
                const QByteArray stateName = spec.state.toUtf8();
                pdf_obj *stateKey = pdf_new_name(ctx, "State");
                pdf_obj *stateValue = pdf_new_name(ctx, stateName.constData());
                pdf_dict_put_drop(ctx, pdf_annot_obj(ctx, annot), stateKey, stateValue);
                pdf_drop_obj(ctx, stateKey);
                pdf_obj *modelKey = pdf_new_name(ctx, "StateModel");
                const bool marked = spec.state == QStringLiteral("Marked")
                    || spec.state == QStringLiteral("Unmarked");
                pdf_obj *modelValue = pdf_new_name(ctx, marked ? "Marked" : "Review");
                pdf_dict_put_drop(ctx, pdf_annot_obj(ctx, annot), modelKey, modelValue);
                pdf_drop_obj(ctx, modelKey);
            }

            const int64_t now = QDateTime::currentSecsSinceEpoch();
            pdf_set_annot_creation_date(ctx, annot, now);
            pdf_set_annot_modification_date(ctx, annot, now);

            pdf_update_annot(ctx, annot);
            objectNumber = pdf_to_num(ctx, pdf_annot_obj(ctx, annot));
        }
        fz_always(ctx)
            fz_drop_page(ctx, reinterpret_cast<fz_page *>(page));
        fz_catch(ctx) {
            qCWarning(lcPdf) << "Could not create the annotation:" << MuContext::lastError(ctx);
            // A half-configured annotation must not stay on the page: the
            // caller was told creation failed, so undo would never remove it.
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
        if (auto page = document.page(spec.pageIndex))
            page->discardDisplayList();
    }
    return objectNumber;
}

bool remove(PdfDocument &document, int pageIndex, int objectNumber)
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
        fz_var(page);
        fz_var(removed);
        fz_try(ctx) {
            page = pdf_load_page(ctx, pdf, pageIndex);
            pdf_annot *target = nullptr;
            for (pdf_annot *annot = pdf_first_annot(ctx, page); annot;
                 annot = pdf_next_annot(ctx, annot)) {
                if (pdf_to_num(ctx, pdf_annot_obj(ctx, annot)) == objectNumber)
                    target = annot;
            }
            if (target) {
                // Deleting a widget here orphans its AcroForm field; forms
                // code owns that. Replies lose their parent pointer instead
                // of dangling at a deleted object.
                if (pdf_annot_type(ctx, target) != PDF_ANNOT_WIDGET) {
                    for (pdf_annot *annot = pdf_first_annot(ctx, page); annot;
                         annot = pdf_next_annot(ctx, annot)) {
                        pdf_obj *parent =
                            pdf_dict_get(ctx, pdf_annot_obj(ctx, annot), PDF_NAME(IRT));
                        if (parent && pdf_to_num(ctx, parent) == objectNumber) {
                            pdf_dict_del(ctx, pdf_annot_obj(ctx, annot), PDF_NAME(IRT));
                            pdf_dict_del(ctx, pdf_annot_obj(ctx, annot), PDF_NAME(RT));
                        }
                    }
                    pdf_delete_annot(ctx, page, target);
                    removed = true;
                }
            }
        }
        fz_always(ctx)
            fz_drop_page(ctx, reinterpret_cast<fz_page *>(page));
        fz_catch(ctx) {
            qCWarning(lcPdf) << "Could not delete the annotation:" << MuContext::lastError(ctx);
            return false;
        }
    }

    if (removed) {
        if (auto page = document.page(pageIndex))
            page->discardDisplayList();
    }
    return removed;
}

bool update(PdfDocument &document, int pageIndex, int objectNumber, const QColor &color,
            qreal opacity, const QString &contents)
{
    document.ensureStructure();
    const bool changed = withAnnotation(
        document, pageIndex, objectNumber, [&](fz_context *ctx, pdf_page *, pdf_annot *annot) {
            if (pdf_annot_type(ctx, annot) == PDF_ANNOT_FREE_TEXT)
                applyFreeTextColor(ctx, annot, color, 0);
            else {
                float components[4] = { 0, 0, 0, 0 };
                if (const int count = colorComponents(color, components))
                    pdf_set_annot_color(ctx, annot, count, components);
            }
            pdf_set_annot_opacity(ctx, annot, float(qBound(0.0, opacity, 1.0)));
            pdf_set_annot_contents(ctx, annot, contents.toUtf8().constData());
            pdf_set_annot_modification_date(ctx, annot, QDateTime::currentSecsSinceEpoch());
        });

    if (changed) {
        if (auto page = document.page(pageIndex))
            page->discardDisplayList();
    }
    return changed;
}

namespace {

/// Scales/translates every (x, y) pair in a flat number array from the old
/// annotation rect to the new one. QuadPoints, Line and Vertices are all
/// stored that way; InkList is an array of such arrays.
void transformPairs(fz_context *ctx, pdf_obj *array, const QRectF &from, const QRectF &to)
{
    if (!array || !pdf_is_array(ctx, array))
        return;
    const int count = pdf_array_len(ctx, array);
    const qreal scaleX = from.width() > 0 ? to.width() / from.width() : 1.0;
    const qreal scaleY = from.height() > 0 ? to.height() / from.height() : 1.0;
    for (int index = 0; index + 1 < count; index += 2) {
        const qreal x = pdf_to_real(ctx, pdf_array_get(ctx, array, index));
        const qreal y = pdf_to_real(ctx, pdf_array_get(ctx, array, index + 1));
        pdf_array_put_drop(ctx, array, index,
                           pdf_new_real(ctx, float(to.left() + (x - from.left()) * scaleX)));
        pdf_array_put_drop(ctx, array, index + 1,
                           pdf_new_real(ctx, float(to.top() + (y - from.top()) * scaleY)));
    }
}

} // namespace

bool setRect(PdfDocument &document, int pageIndex, int objectNumber, const QRectF &rect)
{
    if (rect.isEmpty() || !rect.isValid())
        return false;
    document.ensureStructure();
    const bool changed = withAnnotation(
        document, pageIndex, objectNumber, [&](fz_context *ctx, pdf_page *, pdf_annot *annot) {
            // Moving only /Rect left ink strokes, markup quads and line
            // endpoints behind, so the next pdf_update_annot snapped the
            // annotation back. Transform the stored geometry with it.
            const QRectF from = toQRectF(pdf_bound_annot(ctx, annot));
            pdf_obj *object = pdf_annot_obj(ctx, annot);
            transformPairs(ctx, pdf_dict_get(ctx, object, PDF_NAME(QuadPoints)), from, rect);
            transformPairs(ctx, pdf_dict_gets(ctx, object, "Line"), from, rect);
            transformPairs(ctx, pdf_dict_gets(ctx, object, "Vertices"), from, rect);
            if (pdf_obj *ink = pdf_dict_gets(ctx, object, "InkList")) {
                const int strokes = pdf_array_len(ctx, ink);
                for (int stroke = 0; stroke < strokes; ++stroke)
                    transformPairs(ctx, pdf_array_get(ctx, ink, stroke), from, rect);
            }
            // Geometry-driven types derive /Rect from their points and
            // MuPDF rejects a direct rect write for them (Ink: "no Rect
            // property"); pdf_update_annot recomputes it from the geometry.
            const enum pdf_annot_type type = pdf_annot_type(ctx, annot);
            if (type != PDF_ANNOT_INK && type != PDF_ANNOT_LINE
                && type != PDF_ANNOT_POLYGON && type != PDF_ANNOT_POLY_LINE)
                pdf_set_annot_rect(ctx, annot, toFzRect(rect));
            pdf_set_annot_modification_date(ctx, annot, QDateTime::currentSecsSinceEpoch());
        });

    if (changed) {
        if (auto page = document.page(pageIndex))
            page->discardDisplayList();
    }
    return changed;
}

bool setState(PdfDocument &document, int pageIndex, int objectNumber, const QString &state)
{
    static const QStringList known = { QStringLiteral("Completed"),
                                       QStringLiteral("Accepted"),
                                       QStringLiteral("Rejected"),
                                       QStringLiteral("Cancelled"),
                                       QStringLiteral("None"),
                                       QStringLiteral("Marked"),
                                       QStringLiteral("Unmarked") };
    if (!state.isEmpty() && !known.contains(state))
        return false;
    document.ensureStructure();
    const bool changed = withAnnotation(
        document, pageIndex, objectNumber, [&](fz_context *ctx, pdf_page *, pdf_annot *annot) {
            pdf_obj *object = pdf_annot_obj(ctx, annot);
            pdf_obj *stateKey = pdf_new_name(ctx, "State");
            pdf_obj *modelKey = pdf_new_name(ctx, "StateModel");
            if (state.isEmpty()) {
                pdf_dict_del(ctx, object, stateKey);
                pdf_dict_del(ctx, object, modelKey);
            } else {
                // /State without /StateModel is ignored by Acrobat: the
                // model says which vocabulary the state belongs to.
                const bool marked = state == QStringLiteral("Marked")
                    || state == QStringLiteral("Unmarked");
                pdf_dict_put_drop(ctx, object, stateKey,
                                  pdf_new_name(ctx, state.toUtf8().constData()));
                pdf_dict_put_drop(ctx, object, modelKey,
                                  pdf_new_name(ctx, marked ? "Marked" : "Review"));
            }
            pdf_drop_obj(ctx, stateKey);
            pdf_drop_obj(ctx, modelKey);
            pdf_set_annot_modification_date(ctx, annot, QDateTime::currentSecsSinceEpoch());
        });
    if (changed) {
        if (auto page = document.page(pageIndex))
            page->discardDisplayList();
    }
    return changed;
}

bool setResolved(PdfDocument &document, int pageIndex, int objectNumber, bool resolved)
{
    return setState(document, pageIndex, objectNumber,
                    resolved ? QStringLiteral("Completed") : QStringLiteral("None"));
}

bool setFlags(PdfDocument &document, int pageIndex, int objectNumber, bool print, bool hidden)
{
    document.ensureStructure();
    pdf_document *pdf = document.pdfHandle();
    if (!pdf || pageIndex < 0 || pageIndex >= document.pageCount() || objectNumber == 0)
        return false;

    fz_context *ctx = MuContext::forThread();
    const std::lock_guard<std::recursive_mutex> guard(document.parseMutex());
    bool changed = false;
    fz_var(changed);
    fz_try(ctx) {
        // Write /F on the dictionary itself, found through the raw /Annots
        // array: pdf_set_annot_flags alone does not survive a save, and a
        // hidden annotation is not in MuPDF's chain to be found at all.
        // Read-modify-write keeps the bits this API does not model
        // (invisible, no-zoom, read-only, locked, ...).
        for (pdf_obj *entry : rawAnnots(ctx, pdf, pageIndex)) {
            if (pdf_to_num(ctx, entry) != objectNumber)
                continue;
            int flags = pdf_to_int(ctx, pdf_dict_gets(ctx, entry, "F"));
            flags = print ? (flags | PDF_ANNOT_IS_PRINT) : (flags & ~PDF_ANNOT_IS_PRINT);
            flags = hidden ? (flags | PDF_ANNOT_IS_HIDDEN) : (flags & ~PDF_ANNOT_IS_HIDDEN);
            pdf_dict_puts_drop(ctx, entry, "F", pdf_new_int(ctx, flags));
            changed = true;
            break;
        }
        if (changed) {
            // Keep the in-memory chain in step where the annotation is in
            // it, so rendering and describe() agree without a reload. No
            // pdf_update_annot: flags need no new appearance.
            pdf_page *page = pdf_load_page(ctx, pdf, pageIndex);
            for (pdf_annot *annot = pdf_first_annot(ctx, page); annot;
                 annot = pdf_next_annot(ctx, annot)) {
                if (pdf_to_num(ctx, pdf_annot_obj(ctx, annot)) == objectNumber) {
                    int flags = pdf_annot_flags(ctx, annot);
                    flags = print ? (flags | PDF_ANNOT_IS_PRINT)
                                  : (flags & ~PDF_ANNOT_IS_PRINT);
                    flags = hidden ? (flags | PDF_ANNOT_IS_HIDDEN)
                                   : (flags & ~PDF_ANNOT_IS_HIDDEN);
                    pdf_set_annot_flags(ctx, annot, flags);
                    pdf_set_annot_modification_date(ctx, annot,
                                                    QDateTime::currentSecsSinceEpoch());
                    break;
                }
            }
            fz_drop_page(ctx, reinterpret_cast<fz_page *>(page));
        }
    }
    fz_catch(ctx) {
        qCWarning(lcPdf) << "Annotation flag edit failed:" << MuContext::lastError(ctx);
        return false;
    }
    if (changed) {
        if (auto page = document.page(pageIndex))
            page->discardDisplayList();
    }
    return changed;
}
bool hasPendingRedactions(const PdfDocument &document, int pageIndex)
{
    const QList<Annotation> found = onPage(document, pageIndex);
    return std::any_of(found.cbegin(), found.cend(), [](const Annotation &annotation) {
        return annotation.type == AnnotationType::Redact;
    });
}

QString displayName(AnnotationType type)
{
    switch (type) {
    case AnnotationType::Highlight:
        return QCoreApplication::translate("Annotation", "Highlight");
    case AnnotationType::Underline:
        return QCoreApplication::translate("Annotation", "Underline");
    case AnnotationType::StrikeOut:
        return QCoreApplication::translate("Annotation", "Strikeout");
    case AnnotationType::Squiggly:
        return QCoreApplication::translate("Annotation", "Squiggly");
    case AnnotationType::Ink:
        return QCoreApplication::translate("Annotation", "Drawing");
    case AnnotationType::Note:
        return QCoreApplication::translate("Annotation", "Note");
    case AnnotationType::FreeText:
        return QCoreApplication::translate("Annotation", "Text box");
    case AnnotationType::Square:
        return QCoreApplication::translate("Annotation", "Rectangle");
    case AnnotationType::Circle:
        return QCoreApplication::translate("Annotation", "Ellipse");
    case AnnotationType::Line:
        return QCoreApplication::translate("Annotation", "Line");
    case AnnotationType::Redact:
        return QCoreApplication::translate("Annotation", "Redaction");
    case AnnotationType::Stamp:
        return QCoreApplication::translate("Annotation", "Stamp");
    case AnnotationType::Polygon:
        return QCoreApplication::translate("Annotation", "Polygon");
    case AnnotationType::PolyLine:
        return QCoreApplication::translate("Annotation", "Polyline");
    case AnnotationType::Link:
        return QCoreApplication::translate("Annotation", "Link");
    case AnnotationType::Widget:
        return QCoreApplication::translate("Annotation", "Form field");
    case AnnotationType::Other:
        break;
    }
    return QCoreApplication::translate("Annotation", "Annotation");
}

int removeAll(PdfDocument &document, bool includeLinks)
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
                // Collect first: deleting while walking the list is unsafe.
                QList<pdf_annot *> targets;
                for (pdf_annot *annot = pdf_first_annot(ctx, page); annot;
                     annot = pdf_next_annot(ctx, annot)) {
                    const enum pdf_annot_type type = pdf_annot_type(ctx, annot);
                    if (type == PDF_ANNOT_WIDGET)
                        continue;
                    if (type == PDF_ANNOT_LINK && !includeLinks)
                        continue;
                    targets.append(annot);
                }
                for (pdf_annot *annot : targets) {
                    pdf_delete_annot(ctx, page, annot);
                    ++removed;
                }
                if (includeLinks) {
                    // Link annotations deleted above can leave the page's
                    // link list stale; delete through the link API too.
                    for (;;) {
                        fz_link *first =
                            fz_load_links(ctx, reinterpret_cast<fz_page *>(page));
                        if (!first)
                            break;
                        fz_try(ctx)
                            pdf_delete_link(ctx, page, first);
                        fz_always(ctx)
                            fz_drop_link(ctx, first);
                        fz_catch(ctx)
                            fz_rethrow(ctx);
                    }
                }
            }
            fz_always(ctx)
                fz_drop_page(ctx, reinterpret_cast<fz_page *>(page));
            fz_catch(ctx) {
                qCWarning(lcPdf) << "Could not clear annotations on page" << index + 1 << ":"
                                 << MuContext::lastError(ctx);
            }
        }
    }
    if (removed > 0)
        document.discardPageCaches(-1);
    return removed;
}

} // namespace sweet::core::annotations
