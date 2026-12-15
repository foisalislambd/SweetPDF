#include "core/pdf/PdfDocument.h"

#include "core/pdf/MuContext.h"
#include "core/util/Logging.h"

namespace sweet::core {
namespace {

/// The catalog's OCProperties, or null. Caller holds the parse lock.
pdf_obj *ocProperties(fz_context *ctx, pdf_document *pdf)
{
    pdf_obj *root = pdf_dict_get(ctx, pdf_trailer(ctx, pdf), PDF_NAME(Root));
    return root ? pdf_dict_gets(ctx, root, "OCProperties") : nullptr;
}

/// Object numbers of the OCGs in array order, which is MuPDF's layer order.
QList<int> ocgObjectNumbers(fz_context *ctx, pdf_document *pdf)
{
    QList<int> numbers;
    pdf_obj *properties = ocProperties(ctx, pdf);
    pdf_obj *ocgs = properties ? pdf_dict_gets(ctx, properties, "OCGs") : nullptr;
    if (ocgs && pdf_is_array(ctx, ocgs)) {
        const int count = pdf_array_len(ctx, ocgs);
        for (int index = 0; index < count; ++index)
            numbers.append(pdf_to_num(ctx, pdf_array_get(ctx, ocgs, index)));
    }
    return numbers;
}

/// Object numbers in the default configuration's /Locked list. MuPDF has
/// no locked-state API, so this reads the configuration directly.
QList<int> lockedObjectNumbers(fz_context *ctx, pdf_document *pdf)
{
    QList<int> numbers;
    pdf_obj *properties = ocProperties(ctx, pdf);
    pdf_obj *config = properties ? pdf_dict_gets(ctx, properties, "D") : nullptr;
    pdf_obj *locked = config ? pdf_dict_gets(ctx, config, "Locked") : nullptr;
    if (locked && pdf_is_array(ctx, locked)) {
        const int count = pdf_array_len(ctx, locked);
        for (int index = 0; index < count; ++index)
            numbers.append(pdf_to_num(ctx, pdf_array_get(ctx, locked, index)));
    }
    return numbers;
}

bool layerIsLocked(fz_context *ctx, pdf_document *pdf, int index)
{
    const QList<int> ocgs = ocgObjectNumbers(ctx, pdf);
    if (index < 0 || index >= ocgs.size())
        return false;
    return lockedObjectNumbers(ctx, pdf).contains(ocgs.at(index));
}

LayerConfig readConfig(fz_context *ctx, pdf_document *pdf, int index)
{
    LayerConfig config;
    config.index = index;
    fz_try(ctx) {
        if (const char *name = pdf_layer_config_name(ctx, pdf, index))
            config.name = QString::fromUtf8(name);
    }
    fz_catch(ctx)
        config.name.clear();
    if (config.name.isEmpty())
        config.name = QStringLiteral("Configuration %1").arg(index + 1);
    return config;
}

OptionalLayer readLayer(fz_context *ctx, pdf_document *pdf, int index)
{
    OptionalLayer layer;
    layer.index = index;
    fz_try(ctx)
    {
        if (const char *name = pdf_layer_name(ctx, pdf, index))
            layer.name = QString::fromUtf8(name);
        layer.enabled = pdf_layer_is_enabled(ctx, pdf, index) != 0;
    }
    fz_catch(ctx)
    {
        qCWarning(lcPdf) << "Could not read layer" << index << ":" << MuContext::lastError(ctx);
        layer.index = -1;
    }
    if (layer.name.isEmpty() && layer.index >= 0)
        layer.name = QStringLiteral("Layer %1").arg(index + 1);
    return layer;
}

} // namespace

QList<OptionalLayer> PdfDocument::layers() const
{
    if (!m_pdf)
        return {};

    fz_context *ctx = MuContext::forThread();
    const std::lock_guard<std::recursive_mutex> guard(m_parseMutex);

    QList<OptionalLayer> layers;
    int count = 0;
    fz_var(count);
    fz_try(ctx)
        count = pdf_count_layers(ctx, m_pdf);
    fz_catch(ctx)
    {
        qCWarning(lcPdf) << "Could not read optional content:" << MuContext::lastError(ctx);
        return {};
    }

    const QList<int> ocgs = ocgObjectNumbers(ctx, m_pdf);
    const QList<int> locked = lockedObjectNumbers(ctx, m_pdf);
    for (int index = 0; index < count; ++index) {
        OptionalLayer layer = readLayer(ctx, m_pdf, index);
        if (layer.index >= 0) {
            layer.locked = index < ocgs.size() && locked.contains(ocgs.at(index));
            layers.append(std::move(layer));
        }
    }
    return layers;
}

QList<LayerConfig> PdfDocument::layerConfigs() const
{
    if (!m_pdf)
        return {};

    fz_context *ctx = MuContext::forThread();
    const std::lock_guard<std::recursive_mutex> guard(m_parseMutex);

    int count = 0;
    fz_var(count);
    fz_try(ctx)
        count = pdf_count_layer_configs(ctx, m_pdf);
    fz_catch(ctx)
    {
        qCWarning(lcPdf) << "Could not read layer configurations:" << MuContext::lastError(ctx);
        return {};
    }

    QList<LayerConfig> configs;
    for (int index = 0; index < count; ++index)
        configs.append(readConfig(ctx, m_pdf, index));
    return configs;
}

bool PdfDocument::selectLayerConfig(int index)
{
    if (!m_pdf || index < 0)
        return false;

    ensureStructure();
    fz_context *ctx = MuContext::forThread();
    bool applied = false;
    {
        const std::lock_guard<std::recursive_mutex> guard(m_parseMutex);
        int count = 0;
        fz_var(count);
        fz_var(applied);
        fz_try(ctx) {
            count = pdf_count_layer_configs(ctx, m_pdf);
            if (index < count) {
                pdf_select_layer_config(ctx, m_pdf, index);
                applied = true;
            }
        }
        fz_catch(ctx) {
            qCWarning(lcPdf) << "Could not apply layer configuration" << index << ":"
                             << MuContext::lastError(ctx);
            return false;
        }
    }
    if (!applied)
        return false;
    markEdited();
    discardPageCaches(-1);
    return true;
}

bool PdfDocument::setLayerEnabled(int index, bool enabled)
{
    if (!m_pdf || index < 0)
        return false;

    ensureStructure();

    fz_context *ctx = MuContext::forThread();
    bool applied = false;
    {
        const std::lock_guard<std::recursive_mutex> guard(m_parseMutex);
        int count = 0;
        fz_var(count);
        fz_var(applied);
        fz_try(ctx)
        {
            count = pdf_count_layers(ctx, m_pdf);
            // A locked layer is the author saying "do not toggle this";
            // honouring it here keeps every caller honest, not just the panel.
            if (index < count && !layerIsLocked(ctx, m_pdf, index)
                && (pdf_layer_is_enabled(ctx, m_pdf, index) != 0) != enabled) {
                pdf_enable_layer(ctx, m_pdf, index, enabled ? 1 : 0);
                applied = true;
            }
        }
        fz_catch(ctx)
        {
            qCWarning(lcPdf) << "Could not change layer" << index << ":"
                             << MuContext::lastError(ctx);
            return false;
        }
    }

    if (!applied)
        return false;

    markEdited();
    discardPageCaches(-1);
    return true;
}


int PdfDocument::addLayer(const QString &name)
{
    if (!m_pdf || name.trimmed().isEmpty())
        return -1;
    ensureStructure();
    fz_context *ctx = MuContext::forThread();
    const QByteArray utf8 = name.trimmed().toUtf8();
    int index = -1;
    {
        const std::lock_guard<std::recursive_mutex> guard(m_parseMutex);
        fz_var(index);
        fz_try(ctx) {
            pdf_obj *root = pdf_dict_get(ctx, pdf_trailer(ctx, m_pdf), PDF_NAME(Root));
            pdf_obj *properties = pdf_dict_gets(ctx, root, "OCProperties");
            if (!properties) {
                properties = pdf_new_dict(ctx, m_pdf, 2);
                pdf_obj *key = pdf_new_name(ctx, "OCProperties");
                pdf_dict_put_drop(ctx, root, key, properties);
                pdf_drop_obj(ctx, key);
                properties = pdf_dict_gets(ctx, root, "OCProperties");
            }
            pdf_obj *ocgs = pdf_dict_gets(ctx, properties, "OCGs");
            if (!ocgs) {
                ocgs = pdf_new_array(ctx, m_pdf, 1);
                pdf_obj *key = pdf_new_name(ctx, "OCGs");
                pdf_dict_put_drop(ctx, properties, key, ocgs);
                pdf_drop_obj(ctx, key);
                ocgs = pdf_dict_gets(ctx, properties, "OCGs");
            }
            pdf_obj *ocg = pdf_add_new_dict(ctx, m_pdf, 2);
            pdf_obj *typeKey = pdf_new_name(ctx, "Type");
            pdf_dict_put_drop(ctx, ocg, typeKey, pdf_new_name(ctx, "OCG"));
            pdf_drop_obj(ctx, typeKey);
            pdf_dict_put_text_string(ctx, ocg, PDF_NAME(Name), utf8.constData());
            index = pdf_array_len(ctx, ocgs);
            pdf_array_push(ctx, ocgs, ocg);
            pdf_drop_obj(ctx, ocg);

            // The default configuration's Order is what panels display;
            // without an entry there the new layer is invisible in Acrobat.
            pdf_obj *config = pdf_dict_gets(ctx, properties, "D");
            if (!config) {
                config = pdf_new_dict(ctx, m_pdf, 2);
                pdf_obj *key = pdf_new_name(ctx, "D");
                pdf_dict_put_drop(ctx, properties, key, config);
                pdf_drop_obj(ctx, key);
                config = pdf_dict_gets(ctx, properties, "D");
            }
            pdf_obj *order = pdf_dict_gets(ctx, config, "Order");
            if (!order) {
                order = pdf_new_array(ctx, m_pdf, 1);
                pdf_obj *key = pdf_new_name(ctx, "Order");
                pdf_dict_put_drop(ctx, config, key, order);
                pdf_drop_obj(ctx, key);
                order = pdf_dict_gets(ctx, config, "Order");
            }
            pdf_array_push(ctx, order, pdf_array_get(ctx, ocgs, index));
        }
        fz_catch(ctx) {
            qCWarning(lcPdf) << "Could not add layer:" << MuContext::lastError(ctx);
            return -1;
        }
    }
    if (index >= 0)
        markEdited();
    return index;
}

bool PdfDocument::setLayerLocked(int index, bool locked)
{
    if (!m_pdf || index < 0)
        return false;
    ensureStructure();
    fz_context *ctx = MuContext::forThread();
    bool changed = false;
    {
        const std::lock_guard<std::recursive_mutex> guard(m_parseMutex);
        fz_var(changed);
        fz_try(ctx) {
            const QList<int> ocgs = ocgObjectNumbers(ctx, m_pdf);
            if (index >= ocgs.size())
                fz_throw(ctx, FZ_ERROR_ARGUMENT, "no such layer");
            pdf_obj *properties = ocProperties(ctx, m_pdf);
            pdf_obj *config = properties ? pdf_dict_gets(ctx, properties, "D") : nullptr;
            if (!config)
                fz_throw(ctx, FZ_ERROR_FORMAT, "no default layer configuration");
            const int target = ocgs.at(index);
            QList<int> kept;
            for (const int number : lockedObjectNumbers(ctx, m_pdf)) {
                if (number != target)
                    kept.append(number);
            }
            if (locked)
                kept.append(target);
            pdf_obj *array = pdf_new_array(ctx, m_pdf, int(kept.size()));
            for (const int number : kept) {
                pdf_obj *ref = pdf_new_indirect(ctx, m_pdf, number, 0);
                pdf_array_push_drop(ctx, array, ref);
            }
            pdf_obj *key = pdf_new_name(ctx, "Locked");
            pdf_dict_put_drop(ctx, config, key, array);
            pdf_drop_obj(ctx, key);
            changed = true;
        }
        fz_catch(ctx) {
            qCWarning(lcPdf) << "Could not change layer lock:" << MuContext::lastError(ctx);
            return false;
        }
    }
    if (changed)
        markEdited();
    return changed;
}

} // namespace sweet::core
