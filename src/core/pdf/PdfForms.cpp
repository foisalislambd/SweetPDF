#include "core/pdf/PdfForms.h"

#include "core/pdf/Geometry.h"
#include "core/pdf/MuVersion.h"
#include "core/pdf/MuContext.h"
#include "core/pdf/PdfAnnotations.h"
#include "core/pdf/PdfDocument.h"
#include "core/util/Logging.h"

#include <QCoreApplication>

#include <functional>

#include <mupdf/pdf.h>

namespace sweet::core::forms {
namespace {

// Field-flag bits from the PDF specification (Ff). MuPDF names some of
// these; the choice/text bits below are spelled out so the meaning is
// visible where they are used.
constexpr int kTextPassword = 1 << 13;
constexpr int kChoiceEdit = 1 << 18;        ///< Editable combo box.
constexpr int kChoiceMultiSelect = 1 << 21; ///< List box, several choices.

/// The dictionary that carries the field entries. Widgets of a field with
/// several appearances are kids; FT/Ff/MaxLen live on the parent, and
/// writing them on the kid would leave the other widgets unchanged.
pdf_obj *fieldDict(fz_context *ctx, pdf_obj *object)
{
    for (pdf_obj *node = object; node; node = pdf_dict_get(ctx, node, PDF_NAME(Parent))) {
        if (pdf_dict_get(ctx, node, PDF_NAME(FT)))
            return node;
    }
    return object;
}

/// Inheritable integer entry (MaxLen may sit on a parent field).
int inheritableInt(fz_context *ctx, pdf_obj *object, const char *key)
{
    for (pdf_obj *node = object; node; node = pdf_dict_get(ctx, node, PDF_NAME(Parent))) {
        if (pdf_obj *value = pdf_dict_gets(ctx, node, key))
            return pdf_to_int(ctx, value);
    }
    return 0;
}

pdf_obj *inheritableValue(fz_context *ctx, pdf_obj *object)
{
    for (pdf_obj *node = object; node; node = pdf_dict_get(ctx, node, PDF_NAME(Parent))) {
        if (pdf_obj *value = pdf_dict_get(ctx, node, PDF_NAME(V)))
            return value;
    }
    return nullptr;
}

FieldType typeOf(fz_context *ctx, pdf_annot *widget, int flags)
{
    switch (pdf_widget_type(ctx, widget)) {
    case PDF_WIDGET_TYPE_BUTTON:
        return (flags & PDF_BTN_FIELD_IS_PUSHBUTTON) ? FieldType::PushButton : FieldType::Checkbox;
    case PDF_WIDGET_TYPE_CHECKBOX:
        return FieldType::Checkbox;
    case PDF_WIDGET_TYPE_RADIOBUTTON:
        return FieldType::RadioButton;
    case PDF_WIDGET_TYPE_COMBOBOX:
        return FieldType::ComboBox;
    case PDF_WIDGET_TYPE_LISTBOX:
        return FieldType::ListBox;
    case PDF_WIDGET_TYPE_TEXT:
        return FieldType::Text;
    case PDF_WIDGET_TYPE_SIGNATURE:
        return FieldType::Signature;
    case PDF_WIDGET_TYPE_UNKNOWN:
        break;
    }
    return FieldType::Unknown;
}

QString ownedString(fz_context *ctx, char *owned)
{
    if (!owned)
        return {};
    const QString copied = QString::fromUtf8(owned);
    fz_free(ctx, owned);
    return copied;
}

QStringList choicesOf(fz_context *ctx, pdf_annot *widget)
{
    const int count = pdf_choice_widget_options(ctx, widget, 0, nullptr);
    if (count <= 0)
        return {};

    QList<const char *> raw(count, nullptr);
    pdf_choice_widget_options(ctx, widget, 0, raw.data());

    QStringList options;
    options.reserve(count);
    for (const char *option : raw)
        options.append(QString::fromUtf8(option ? option : ""));
    return options;
}

FormField describe(fz_context *ctx, pdf_annot *widget, int pageIndex)
{
    FormField field;
    field.pageIndex = pageIndex;

    pdf_obj *object = pdf_annot_obj(ctx, widget);
    field.objectNumber = pdf_to_num(ctx, object);

    const int flags = pdf_field_flags(ctx, object);
    field.type = typeOf(ctx, widget, flags);
    field.readOnly = (flags & PDF_FIELD_IS_READ_ONLY) != 0 || pdf_widget_is_readonly(ctx, widget);
    field.required = (flags & PDF_FIELD_IS_REQUIRED) != 0;
    field.multiline = (flags & PDF_TX_FIELD_IS_MULTILINE) != 0;
    field.password = (flags & kTextPassword) != 0;
    // The edit/multi-select bits only mean anything on choice fields; the
    // same bits are other flags on text and button fields.
    field.editableCombo = field.type == FieldType::ComboBox && (flags & kChoiceEdit) != 0;
    field.multiSelect = field.type == FieldType::ListBox && (flags & kChoiceMultiSelect) != 0;
    if (field.type == FieldType::Text)
        field.maxLength = qMax(0, inheritableInt(ctx, object, "MaxLen"));

    field.name = ownedString(ctx, pdf_load_field_name(ctx, object));
    if (const char *label = pdf_field_label(ctx, object))
        field.label = QString::fromUtf8(label);
    if (const char *value = pdf_field_value(ctx, object))
        field.value = QString::fromUtf8(value);
    // A multi-select value is an array in /V; pdf_field_value only surfaces
    // one string, so read the array directly to keep every selection.
    if (pdf_obj *stored = inheritableValue(ctx, object); stored && pdf_is_array(ctx, stored)) {
        const int count = pdf_array_len(ctx, stored);
        for (int index = 0; index < count; ++index) {
            if (const char *entry = pdf_to_text_string(ctx, pdf_array_get(ctx, stored, index)))
                field.values.append(QString::fromUtf8(entry));
        }
        if (!field.values.isEmpty())
            field.value = field.values.join(QLatin1Char('\n'));
    } else if (!field.value.isEmpty()) {
        field.values = { field.value };
    }
    field.rect = toQRectF(pdf_bound_widget(ctx, widget));

    if (field.type == FieldType::ComboBox || field.type == FieldType::ListBox)
        field.options = choicesOf(ctx, widget);
    if (field.type == FieldType::Signature) {
        field.signed_ = pdf_widget_is_signed(ctx, widget) != 0;
        if (!field.signed_) {
            field.signature = SignatureStatus::Unsigned;
        } else {
            int status = 0;
            bool checked = false;
            fz_var(status);
            fz_var(checked);
            fz_try(ctx)
            {
#if SWEETPDF_MUPDF_1_28
                status = pdf_validate_signature_widget(ctx, widget);
#else
                status = pdf_validate_signature(ctx, widget);
#endif
                checked = true;
            }
            fz_catch(ctx)
                checked = false;

            if (!checked)
                field.signature = SignatureStatus::Unchecked;
            else if (status == 0)
                field.signature = SignatureStatus::Valid;
            else if (status < 0)
                field.signature = SignatureStatus::BrokenByEdits;
            else
                field.signature = SignatureStatus::Invalid;
        }
    }

    return field;
}

/// Runs `visitor(ctx, page, widget)` on the widget carrying `objectNumber`.
template <typename Visitor>
bool withWidget(const PdfDocument &document, int pageIndex, int objectNumber, Visitor visitor)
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
        for (pdf_annot *widget = pdf_first_widget(ctx, page); widget;
             widget = pdf_next_widget(ctx, widget)) {
            if (pdf_to_num(ctx, pdf_annot_obj(ctx, widget)) != objectNumber)
                continue;
            visitor(ctx, pdf, widget);
            found = true;
            break;
        }
    }
    fz_always(ctx)
        fz_drop_page(ctx, reinterpret_cast<fz_page *>(page));
    fz_catch(ctx) {
        qCWarning(lcPdf) << "Form field access failed:" << MuContext::lastError(ctx);
        return false;
    }

    return found;
}

} // namespace

QList<FormField> onPage(const PdfDocument &document, int pageIndex)
{
    QList<FormField> fields;
    pdf_document *pdf = document.pdfHandle();
    if (!pdf || pageIndex < 0 || pageIndex >= document.pageCount())
        return fields;

    fz_context *ctx = MuContext::forThread();
    const std::lock_guard<std::recursive_mutex> guard(document.parseMutex());

    pdf_page *page = nullptr;
    fz_var(page);
    fz_try(ctx) {
        page = pdf_load_page(ctx, pdf, pageIndex);
        for (pdf_annot *widget = pdf_first_widget(ctx, page); widget;
             widget = pdf_next_widget(ctx, widget)) {
            fields.append(describe(ctx, widget, pageIndex));
        }
    }
    fz_always(ctx)
        fz_drop_page(ctx, reinterpret_cast<fz_page *>(page));
    fz_catch(ctx) {
        qCWarning(lcPdf) << "Could not read the form on page" << pageIndex + 1 << ":"
                         << MuContext::lastError(ctx);
        return {};
    }

    return fields;
}

QList<FormField> all(const PdfDocument &document)
{
    QList<FormField> fields;
    for (int index = 0; index < document.pageCount(); ++index)
        fields.append(onPage(document, index));
    return fields;
}

bool hasFields(const PdfDocument &document)
{
    for (int index = 0; index < document.pageCount(); ++index) {
        if (!onPage(document, index).isEmpty())
            return true;
    }
    return false;
}

bool setValue(PdfDocument &document, int pageIndex, int objectNumber, const QString &value)
{
    document.ensureStructure();
    const QByteArray utf8 = value.toUtf8();
    bool accepted = false;

    const bool found = withWidget(document, pageIndex, objectNumber,
                                  [&](fz_context *ctx, pdf_document *pdf, pdf_annot *widget) {
        if (pdf_widget_is_readonly(ctx, widget)
            || (pdf_field_flags(ctx, pdf_annot_obj(ctx, widget)) & PDF_FIELD_IS_READ_ONLY) != 0)
            return;

        const int fieldFlags = pdf_field_flags(ctx, pdf_annot_obj(ctx, widget));
        const enum pdf_widget_type widgetType = pdf_widget_type(ctx, widget);
        if (widgetType == PDF_WIDGET_TYPE_TEXT) {
            const int maxLength =
                inheritableInt(ctx, pdf_annot_obj(ctx, widget), "MaxLen");
            // MaxLen counts characters, not bytes or UTF-16 units.
            if (maxLength > 0 && int(value.toUcs4().size()) > maxLength)
                return;
        }
        if ((widgetType == PDF_WIDGET_TYPE_COMBOBOX
             || widgetType == PDF_WIDGET_TYPE_LISTBOX)
            && !value.isEmpty()) {
            const bool editable = widgetType == PDF_WIDGET_TYPE_COMBOBOX
                && (fieldFlags & kChoiceEdit) != 0;
            const bool multi = widgetType == PDF_WIDGET_TYPE_LISTBOX
                && (fieldFlags & kChoiceMultiSelect) != 0;
            if (!editable) {
                // A closed choice field can only hold its own options.
                // MuPDF would store anything, leaving a value no reader
                // can display as selected.
                const QStringList options = choicesOf(ctx, widget);
                const QStringList wanted =
                    multi ? value.split(QLatin1Char('\n'), Qt::SkipEmptyParts)
                          : QStringList{ value };
                for (const QString &entry : wanted) {
                    if (!options.contains(entry))
                        return;
                }
            }
        }

        switch (widgetType) {
        case PDF_WIDGET_TYPE_SIGNATURE:
        case PDF_WIDGET_TYPE_UNKNOWN:
            // Writing a value into a signature field corrupts the signature
            // dictionary; unknown widgets have no value semantics at all.
            return;
        case PDF_WIDGET_TYPE_TEXT:
            accepted = pdf_set_text_field_value(ctx, widget, utf8.constData()) != 0;
            break;
        case PDF_WIDGET_TYPE_COMBOBOX:
        case PDF_WIDGET_TYPE_LISTBOX: {
            if (widgetType == PDF_WIDGET_TYPE_LISTBOX
                && (fieldFlags & kChoiceMultiSelect) != 0
                && value.contains(QLatin1Char('\n'))) {
                // Several selections are an array in /V plus the /I index
                // list; a single string would collapse them into one
                // bogus option that matches nothing.
                const QStringList wanted =
                    value.split(QLatin1Char('\n'), Qt::SkipEmptyParts);
                const QStringList options = choicesOf(ctx, widget);
                pdf_obj *field = fieldDict(ctx, pdf_annot_obj(ctx, widget));
                pdf_obj *stored = pdf_new_array(ctx, pdf, int(wanted.size()));
                pdf_obj *indices = pdf_new_array(ctx, pdf, int(wanted.size()));
                for (const QString &entry : wanted) {
                    pdf_array_push_text_string(ctx, stored, entry.toUtf8().constData());
                    pdf_array_push_int(ctx, indices, int(options.indexOf(entry)));
                }
                pdf_dict_put_drop(ctx, field, PDF_NAME(V), stored);
                pdf_obj *indexKey = pdf_new_name(ctx, "I");
                pdf_dict_put_drop(ctx, field, indexKey, indices);
                pdf_drop_obj(ctx, indexKey);
                accepted = true;
            } else {
                accepted = pdf_set_choice_field_value(ctx, widget, utf8.constData()) != 0;
            }
            break;
        }
        case PDF_WIDGET_TYPE_BUTTON: {
            // A pushbutton runs an action; it has no value. Checkboxes and
            // radio buttons share the button type in some files, told apart
            // by their field flags.
            const int flags = pdf_field_flags(ctx, pdf_annot_obj(ctx, widget));
            if ((flags & PDF_BTN_FIELD_IS_PUSHBUTTON) != 0)
                return;
            accepted = pdf_set_field_value(ctx, pdf, pdf_annot_obj(ctx, widget), utf8.constData(),
                                           0)
                != 0;
            break;
        }
        default:
            accepted = pdf_set_field_value(ctx, pdf, pdf_annot_obj(ctx, widget), utf8.constData(),
                                           0)
                != 0;
            break;
        }

        if (accepted) {
            pdf_update_widget(ctx, widget);
            // Calculated fields must follow the value just typed, not lag
            // until the file is reopened.
            fz_try(ctx)
                pdf_calculate_form(ctx, pdf);
            fz_catch(ctx) {
            }
        }
    });

    if (found && accepted) {
        // Widget appearances live in the page content, so the cached raster and
        // the text layer both go stale.
        if (auto page = document.page(pageIndex)) {
            page->discardDisplayList();
            page->discardTextLayer();
        }
    }
    return found && accepted;
}

bool setValues(PdfDocument &document, int pageIndex, int objectNumber,
               const QStringList &values)
{
    // One value still goes through setValue so validation stays in one place.
    return setValue(document, pageIndex, objectNumber, values.join(QLatin1Char('\n')));
}

namespace {

bool writeFieldProperty(PdfDocument &document, int pageIndex, int objectNumber,
                        const std::function<void(fz_context *, pdf_obj *)> &write)
{
    document.ensureStructure();
    bool written = false;
    const bool found = withWidget(
        document, pageIndex, objectNumber,
        [&](fz_context *ctx, pdf_document *, pdf_annot *widget) {
            write(ctx, fieldDict(ctx, pdf_annot_obj(ctx, widget)));
            pdf_update_widget(ctx, widget);
            written = true;
        });
    if (found && written) {
        if (auto page = document.page(pageIndex))
            page->discardDisplayList();
    }
    return found && written;
}

void writeFlag(fz_context *ctx, pdf_obj *field, int bit, bool on)
{
    const int flags = pdf_dict_get_int(ctx, field, PDF_NAME(Ff));
    pdf_dict_put_int(ctx, field, PDF_NAME(Ff), on ? (flags | bit) : (flags & ~bit));
}

} // namespace

bool setMaxLength(PdfDocument &document, int pageIndex, int objectNumber, int maxLength)
{
    if (maxLength < 0)
        return false;
    return writeFieldProperty(document, pageIndex, objectNumber,
                              [maxLength](fz_context *ctx, pdf_obj *field) {
                                  pdf_obj *key = pdf_new_name(ctx, "MaxLen");
                                  if (maxLength == 0)
                                      pdf_dict_del(ctx, field, key);
                                  else
                                      pdf_dict_put_int(ctx, field, key, maxLength);
                                  pdf_drop_obj(ctx, key);
                              });
}

bool setRequired(PdfDocument &document, int pageIndex, int objectNumber, bool required)
{
    return writeFieldProperty(document, pageIndex, objectNumber,
                              [required](fz_context *ctx, pdf_obj *field) {
                                  writeFlag(ctx, field, PDF_FIELD_IS_REQUIRED, required);
                              });
}

bool setReadOnly(PdfDocument &document, int pageIndex, int objectNumber, bool readOnly)
{
    return writeFieldProperty(document, pageIndex, objectNumber,
                              [readOnly](fz_context *ctx, pdf_obj *field) {
                                  writeFlag(ctx, field, PDF_FIELD_IS_READ_ONLY, readOnly);
                              });
}

namespace {

/// Writes a choice flag only when the widget really is that kind of choice
/// field, so the bit is never stored where a reader would read it as a
/// different flag.
bool setChoiceFlag(PdfDocument &document, int pageIndex, int objectNumber,
                   enum pdf_widget_type kind, int bit, bool on)
{
    document.ensureStructure();
    bool written = false;
    const bool found = withWidget(
        document, pageIndex, objectNumber,
        [&](fz_context *ctx, pdf_document *, pdf_annot *widget) {
            if (pdf_widget_type(ctx, widget) != kind)
                return;
            writeFlag(ctx, fieldDict(ctx, pdf_annot_obj(ctx, widget)), bit, on);
            pdf_update_widget(ctx, widget);
            written = true;
        });
    if (found && written) {
        if (auto page = document.page(pageIndex))
            page->discardDisplayList();
    }
    return found && written;
}

} // namespace

bool setEditableCombo(PdfDocument &document, int pageIndex, int objectNumber, bool editable)
{
    return setChoiceFlag(document, pageIndex, objectNumber, PDF_WIDGET_TYPE_COMBOBOX,
                         kChoiceEdit, editable);
}

bool setMultiSelect(PdfDocument &document, int pageIndex, int objectNumber, bool multiSelect)
{
    return setChoiceFlag(document, pageIndex, objectNumber, PDF_WIDGET_TYPE_LISTBOX,
                         kChoiceMultiSelect, multiSelect);
}

QString onStateOf(const PdfDocument &document, int pageIndex, int objectNumber)
{
    QString state;
    withWidget(document, pageIndex, objectNumber,
               [&](fz_context *ctx, pdf_document *, pdf_annot *widget) {
                   if (pdf_obj *on = pdf_button_field_on_state(ctx, pdf_annot_obj(ctx, widget)))
                       state = QString::fromUtf8(pdf_to_name(ctx, on));
               });
    return state.isEmpty() ? QStringLiteral("Yes") : state;
}

bool resetAll(PdfDocument &document)
{
    document.ensureStructure();
    pdf_document *pdf = document.pdfHandle();
    if (!pdf)
        return false;

    fz_context *ctx = MuContext::forThread();
    {
        const std::lock_guard<std::recursive_mutex> guard(document.parseMutex());
        fz_try(ctx) {
            pdf_reset_form(ctx, pdf, nullptr, 0);
            pdf_calculate_form(ctx, pdf);
        }
        fz_catch(ctx) {
            qCWarning(lcPdf) << "Could not reset the form:" << MuContext::lastError(ctx);
            return false;
        }
    }

    document.discardPageCaches(-1);
    return true;
}

bool flatten(PdfDocument &document, bool annotationsToo, bool widgetsToo)
{
    document.ensureStructure();
    pdf_document *pdf = document.pdfHandle();
    if (!pdf || (!annotationsToo && !widgetsToo))
        return false;

    // Baking a pending redaction paints its black box into the content while
    // the text underneath stays extractable — the exact leak redaction
    // exists to prevent. A signed widget baked away destroys the signature
    // silently. Both must be resolved first, not flattened over.
    if (annotationsToo) {
        for (const Annotation &annotation : annotations::all(document)) {
            if (annotation.type == AnnotationType::Redact) {
                qCWarning(lcPdf) << "Refusing to flatten: pending redactions remain";
                return false;
            }
        }
    }
    if (widgetsToo) {
        for (const FormField &field : all(document)) {
            if (field.type == FieldType::Signature && field.signed_) {
                qCWarning(lcPdf) << "Refusing to flatten: a signed field would be destroyed";
                return false;
            }
        }
    }

    fz_context *ctx = MuContext::forThread();
    {
        const std::lock_guard<std::recursive_mutex> guard(document.parseMutex());
        fz_try(ctx)
            pdf_bake_document(ctx, pdf, annotationsToo ? 1 : 0, widgetsToo ? 1 : 0);
        fz_catch(ctx) {
            qCWarning(lcPdf) << "Could not flatten the document:" << MuContext::lastError(ctx);
            return false;
        }
    }

    // Baked content replaces annotation appearances; drop every cached display
    // list so the next render shows the baked page, not the old overlay.
    document.discardPageCaches(-1);
    return true;
}

QString displayName(FieldType type)
{
    switch (type) {
    case FieldType::PushButton:
        return QCoreApplication::translate("FormField", "Button");
    case FieldType::Checkbox:
        return QCoreApplication::translate("FormField", "Checkbox");
    case FieldType::RadioButton:
        return QCoreApplication::translate("FormField", "Radio button");
    case FieldType::ComboBox:
        return QCoreApplication::translate("FormField", "Dropdown");
    case FieldType::ListBox:
        return QCoreApplication::translate("FormField", "List");
    case FieldType::Text:
        return QCoreApplication::translate("FormField", "Text field");
    case FieldType::Signature:
        return QCoreApplication::translate("FormField", "Signature");
    case FieldType::Unknown:
        break;
    }
    return QCoreApplication::translate("FormField", "Field");
}

bool createField(PdfDocument &document, int pageIndex, NewFieldKind kind, const QString &name,
                 const QRectF &rect, const QStringList &choices)
{
    document.ensureStructure();
    pdf_document *pdf = document.pdfHandle();
    if (!pdf || name.trimmed().isEmpty() || rect.isEmpty() || pageIndex < 0
        || pageIndex >= document.pageCount()) {
        return false;
    }

    fz_context *ctx = MuContext::forThread();
    const QByteArray fieldName = name.trimmed().toUtf8();
    bool created = false;
    bool began = false;

    {
        const std::lock_guard<std::recursive_mutex> guard(document.parseMutex());
        pdf_page *page = nullptr;
        pdf_annot *annot = nullptr;
        fz_var(page);
        fz_var(annot);
        fz_var(began);
        fz_var(created);
        fz_try(ctx) {
            page = pdf_load_page(ctx, pdf, pageIndex);
            pdf_begin_operation(ctx, pdf, "Create field");
            began = true;
            annot = pdf_create_annot_raw(ctx, page, PDF_ANNOT_WIDGET);
            pdf_obj *obj = pdf_annot_obj(ctx, annot);
            pdf_obj *root = pdf_dict_get(ctx, pdf_trailer(ctx, pdf), PDF_NAME(Root));
            pdf_obj *acroform = pdf_dict_get(ctx, root, PDF_NAME(AcroForm));
            if (!acroform) {
                acroform = pdf_new_dict(ctx, pdf, 2);
                pdf_dict_put_drop(ctx, root, PDF_NAME(AcroForm), acroform);
            }
            pdf_obj *fields = pdf_dict_get(ctx, acroform, PDF_NAME(Fields));
            if (!fields) {
                fields = pdf_new_array(ctx, pdf, 1);
                pdf_dict_put_drop(ctx, acroform, PDF_NAME(Fields), fields);
            }
            // A field name identifies the field: a second field with the
            // same name silently shares the first one's value. Radio groups
            // are the one deliberate exception (kids of one parent).
            if (kind != NewFieldKind::Radio) {
                const int existing = pdf_array_len(ctx, fields);
                for (int fieldIndex = 0; fieldIndex < existing; ++fieldIndex) {
                    const char *existingName = pdf_to_text_string(
                        ctx, pdf_dict_get(ctx, pdf_array_get(ctx, fields, fieldIndex),
                                          PDF_NAME(T)));
                    if (existingName && fieldName == existingName)
                        fz_throw(ctx, FZ_ERROR_ARGUMENT, "a field with that name exists");
                }
            }
            // Default resources so other readers can render appearances
            // without regenerating them, and SigFlags so a signature field
            // is announced as one.
            if (!pdf_dict_gets(ctx, acroform, "DR")) {
                pdf_obj *font = pdf_new_dict(ctx, pdf, 1);
                pdf_obj *helv = pdf_new_dict(ctx, pdf, 3);
                pdf_dict_put(ctx, helv, PDF_NAME(Type), PDF_NAME(Font));
                pdf_dict_put(ctx, helv, PDF_NAME(Subtype), PDF_NAME(Type1));
                pdf_obj *baseFont = pdf_new_name(ctx, "Helvetica");
                pdf_dict_put_drop(ctx, helv, PDF_NAME(BaseFont), baseFont);
                pdf_obj *helvKey = pdf_new_name(ctx, "Helv");
                pdf_dict_put_drop(ctx, font, helvKey, helv);
                pdf_drop_obj(ctx, helvKey);
                pdf_obj *resources = pdf_new_dict(ctx, pdf, 1);
                pdf_dict_put_drop(ctx, resources, PDF_NAME(Font), font);
                pdf_obj *drKey = pdf_new_name(ctx, "DR");
                pdf_dict_put_drop(ctx, acroform, drKey, resources);
                pdf_drop_obj(ctx, drKey);
            }
            if (kind == NewFieldKind::Signature) {
                pdf_obj *sigKey = pdf_new_name(ctx, "SigFlags");
                pdf_dict_put_int(ctx, acroform, sigKey, 3);
                pdf_drop_obj(ctx, sigKey);
            }

            pdf_set_annot_rect(ctx, annot, toFzRect(rect));
            pdf_dict_put_int(ctx, obj, PDF_NAME(F), PDF_ANNOT_IS_PRINT);
            pdf_dict_put_text_string(ctx, obj, PDF_NAME(T), fieldName.constData());
            pdf_dict_put_text_string(ctx, obj, PDF_NAME(DA), "/Helv 12 Tf 0 g");
            char radioOn[16] = { 0 };

            if (kind == NewFieldKind::Checkbox) {
                pdf_dict_put(ctx, obj, PDF_NAME(FT), PDF_NAME(Btn));
                pdf_dict_put_name(ctx, obj, PDF_NAME(V), "Off");
                pdf_dict_put_name(ctx, obj, PDF_NAME(AS), "Off");
            } else if (kind == NewFieldKind::Radio) {
                pdf_obj *parent = nullptr;
                pdf_obj *ownedParent = nullptr;
                const int fieldCount = pdf_array_len(ctx, fields);
                for (int fieldIndex = 0; fieldIndex < fieldCount; ++fieldIndex) {
                    pdf_obj *field = pdf_array_get(ctx, fields, fieldIndex);
                    const char *existing =
                        pdf_to_text_string(ctx, pdf_dict_get(ctx, field, PDF_NAME(T)));
                    pdf_obj *fieldType = pdf_dict_get(ctx, field, PDF_NAME(FT));
                    const int flags = pdf_dict_get_int(ctx, field, PDF_NAME(Ff));
                    if (existing && fieldName == existing && pdf_name_eq(ctx, fieldType, PDF_NAME(Btn))
                        && (flags & PDF_BTN_FIELD_IS_RADIO) != 0)
                        parent = field;
                }
                if (!parent) {
                    ownedParent = pdf_add_new_dict(ctx, pdf, 4);
                    parent = ownedParent;
                    pdf_dict_put(ctx, parent, PDF_NAME(FT), PDF_NAME(Btn));
                    pdf_dict_put_int(ctx, parent, PDF_NAME(Ff), PDF_BTN_FIELD_IS_RADIO);
                    pdf_dict_put_text_string(ctx, parent, PDF_NAME(T), fieldName.constData());
                    pdf_dict_put_name(ctx, parent, PDF_NAME(V), "Off");
                    pdf_dict_put_drop(ctx, parent, PDF_NAME(Kids), pdf_new_array(ctx, pdf, 2));
                    pdf_array_push(ctx, fields, parent);
                    pdf_drop_obj(ctx, ownedParent);
                }
                pdf_dict_del(ctx, obj, PDF_NAME(T));
                pdf_dict_put(ctx, obj, PDF_NAME(Parent), parent);
                pdf_dict_put_name(ctx, obj, PDF_NAME(AS), "Off");
                pdf_obj *kids = pdf_dict_get(ctx, parent, PDF_NAME(Kids));
                // Unique per widget: counting kids collides after a kid is
                // deleted, and two radios sharing an on-state select together.
                fz_snprintf(radioOn, sizeof(radioOn), "Ch%d", pdf_to_num(ctx, obj));
                pdf_array_push(ctx, kids, obj);
            } else if (kind == NewFieldKind::Signature) {
                pdf_dict_put(ctx, obj, PDF_NAME(FT), PDF_NAME(Sig));
            } else if (kind == NewFieldKind::Combo || kind == NewFieldKind::EditableCombo
                       || kind == NewFieldKind::ListBox
                       || kind == NewFieldKind::MultiSelectListBox) {
                pdf_dict_put(ctx, obj, PDF_NAME(FT), PDF_NAME(Ch));
                int choiceFlags = 0;
                if (kind == NewFieldKind::Combo || kind == NewFieldKind::EditableCombo)
                    choiceFlags |= PDF_CH_FIELD_IS_COMBO;
                if (kind == NewFieldKind::EditableCombo)
                    choiceFlags |= kChoiceEdit;
                if (kind == NewFieldKind::MultiSelectListBox)
                    choiceFlags |= kChoiceMultiSelect;
                pdf_dict_put_int(ctx, obj, PDF_NAME(Ff), choiceFlags);
                pdf_obj *options = pdf_new_array(ctx, pdf, choices.size());
                for (const QString &choice : choices) {
                    const QByteArray utf8 = choice.toUtf8();
                    pdf_array_push_text_string(ctx, options, utf8.constData());
                }
                pdf_dict_put_drop(ctx, obj, PDF_NAME(Opt), options);
            } else {
                pdf_dict_put(ctx, obj, PDF_NAME(FT), PDF_NAME(Tx));
                pdf_dict_put_text_string(ctx, obj, PDF_NAME(V), "");
            }

            if (kind != NewFieldKind::Radio)
                pdf_array_push(ctx, fields, obj);
            pdf_update_annot(ctx, annot);
            if (radioOn[0] != '\0') {
                // The generated appearance is named Yes. Each radio in a group needs
                // its own on-state, otherwise selecting one selects all of them.
                pdf_obj *normal = pdf_dict_get(ctx, pdf_dict_get(ctx, obj, PDF_NAME(AP)), PDF_NAME(N));
                pdf_obj *yes = pdf_dict_get(ctx, normal, PDF_NAME(Yes));
                if (yes) {
                    pdf_obj *key = pdf_new_name(ctx, radioOn);
                    pdf_dict_put(ctx, normal, key, yes);
                    pdf_drop_obj(ctx, key);
                    pdf_dict_del(ctx, normal, PDF_NAME(Yes));
                }
            }
            pdf_end_operation(ctx, pdf);
            created = true;
        }
        fz_always(ctx) {
            if (created)
                pdf_drop_annot(ctx, annot);
            else if (began)
                pdf_abandon_operation(ctx, pdf);
            if (!created && annot)
                pdf_delete_annot(ctx, page, annot);
            fz_drop_page(ctx, reinterpret_cast<fz_page *>(page));
        }
        fz_catch(ctx) {
            qCWarning(lcPdf) << "Could not create the form field:" << MuContext::lastError(ctx);
            return false;
        }
    }

    if (created) {
        if (auto page = document.page(pageIndex))
            page->discardDisplayList();
    }
    return created;
}

} // namespace sweet::core::forms
