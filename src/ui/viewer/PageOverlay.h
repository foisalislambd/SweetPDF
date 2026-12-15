#pragma once

#include <QColor>
#include <QList>
#include <QPolygonF>
#include <QRectF>
#include <QtGlobal>

namespace sweet::ui {

/// Everything drawn on top of a page bitmap that is not part of the PDF yet.
///
/// Committed annotations come out of MuPDF inside the page bitmap, so they are
/// not in here. This is only the live, uncommitted layer: what the user has
/// selected, what search found, and the shape or stroke currently being drawn.
/// Coordinates are unrotated page points, the same space the document uses, so
/// the same overlay is correct at any zoom or view rotation.
struct PageOverlay
{
    QList<QRectF> selection;  ///< Selected text, one box per line.
    QList<QRectF> matches;    ///< Search hits on this page.
    QRectF activeMatch;       ///< The hit the view is currently sitting on.
    QRectF selectedAnnotation; ///< Handles are drawn around this.
    QList<QRectF> extraSelected; ///< Further annotations in the same selection.

    QList<QPolygonF> strokes; ///< Freehand stroke in progress.
    QPolygonF pendingPolygon; ///< Polygon/polyline vertices plus the hover point.
    bool pendingPolygonClosed = false; ///< True for a polygon (closing edge shown).
    QRectF pendingShape;      ///< Rectangle, ellipse or redaction being dragged.
    QPointF pendingLineStart; ///< Line / arrow drag start.
    QPointF pendingLineEnd;   ///< Line / arrow drag end.

    enum class PendingShape { None, Rectangle, Ellipse, Redaction, Line };
    PendingShape pendingShapeKind = PendingShape::None;

    QColor toolColor;    ///< Colour of the pending stroke or shape.
    QColor toolFill;     ///< Fill of the pending polygon; invalid means none.
    qreal toolWidth = 2.0;

    bool isEmpty() const
    {
        return selection.isEmpty() && matches.isEmpty() && activeMatch.isNull()
            && selectedAnnotation.isNull() && extraSelected.isEmpty() && strokes.isEmpty()
            && pendingShape.isNull() && pendingShapeKind == PendingShape::None
            && pendingPolygon.isEmpty();
    }

    bool operator==(const PageOverlay &other) const
    {
        return selection == other.selection && matches == other.matches
            && activeMatch == other.activeMatch
            && selectedAnnotation == other.selectedAnnotation
            && extraSelected == other.extraSelected && strokes == other.strokes
            && pendingShape == other.pendingShape
            && pendingLineStart == other.pendingLineStart
            && pendingLineEnd == other.pendingLineEnd
            && pendingShapeKind == other.pendingShapeKind && toolColor == other.toolColor
            && pendingPolygon == other.pendingPolygon
            && pendingPolygonClosed == other.pendingPolygonClosed && toolFill == other.toolFill
            && qFuzzyCompare(toolWidth, other.toolWidth);
    }
};

} // namespace sweet::ui
