#pragma once

#include "core/pdf/PdfDocument.h"

#include <QList>
#include <QWidget>

class QCheckBox;
class QComboBox;
class QDoubleSpinBox;
class QLabel;
class QLineEdit;
class QListWidget;
class QPlainTextEdit;
class QPushButton;
class QSlider;
class QStackedWidget;
class QToolButton;

namespace sweet::core {
class DocumentSession;
}

namespace sweet::ui {

/// Right-hand inspector, in the three panes a desktop PDF editor uses.
///
/// File holds the description and security of the document. Page describes the
/// page on screen. Selection edits the comment, shape or text box that is
/// picked on the page: colour, opacity and the note, which are what the
/// properties bar in Acrobat and Foxit is for.
class PropertiesPanel : public QWidget
{
    Q_OBJECT

public:
    explicit PropertiesPanel(QWidget *parent = nullptr);

    void setSession(sweet::core::DocumentSession *session);

Q_SIGNALS:
    /// The user picked something on the page, so the inspector should be open
    /// on the Selection pane.
    void revealRequested();

    /// A command offered for the selection, by action id.
    void commandRequested(const QString &actionId);

protected:
    bool eventFilter(QObject *watched, QEvent *event) override;

private:
    enum class Pane { File, Page, Selection };

    void refresh();
    void showPane(Pane pane);
    void commitMetadata();
    void commitSelection();
    void inspectContents();
    void applyViewerPreferences();
    void editXmp();
    void loadPageImages();
    void savePageImage(bool all);

    void setValue(QLabel *label, const QString &text);
    void setEditor(QLineEdit *editor, const QString &text);

    sweet::core::DocumentSession *m_session = nullptr;
    bool m_writing = false;
    int m_shownObject = 0;

    QStackedWidget *m_panes = nullptr;
    QList<QToolButton *> m_tabs;

    QLineEdit *m_title = nullptr;
    QLineEdit *m_author = nullptr;
    QLineEdit *m_subject = nullptr;
    QLineEdit *m_keywords = nullptr;
    QLabel *m_fileName = nullptr;
    QLabel *m_location = nullptr;
    QLabel *m_fileSize = nullptr;
    QLabel *m_format = nullptr;
    QLabel *m_pageCount = nullptr;
    QLabel *m_creator = nullptr;
    QLabel *m_producer = nullptr;
    QLabel *m_created = nullptr;
    QLabel *m_modified = nullptr;
    QLabel *m_saved = nullptr;
    QLabel *m_encryption = nullptr;
    QLabel *m_permPrint = nullptr;
    QLabel *m_permEdit = nullptr;
    QLabel *m_permCopy = nullptr;
    QLabel *m_permComment = nullptr;
    QLabel *m_permForm = nullptr;
    QLabel *m_permAssemble = nullptr;
    QLabel *m_metaStatus = nullptr;
    QWidget *m_metaEditors = nullptr;

    // Contents (preflight), filled on demand: stats() walks every page.
    QPushButton *m_inspect = nullptr;
    QLabel *m_statAnnotations = nullptr;
    QLabel *m_statForms = nullptr;
    QLabel *m_statFiles = nullptr;
    QLabel *m_statLayers = nullptr;
    QLabel *m_statImages = nullptr;
    QLabel *m_statFonts = nullptr;
    QLabel *m_statSizes = nullptr;
    QLabel *m_statOutline = nullptr;
    QLabel *m_statJavaScript = nullptr;
    QLabel *m_statStatus = nullptr;
    const void *m_statsDocument = nullptr;

    // Viewer preferences (how the file asks to be opened).
    QWidget *m_viewerPrefs = nullptr;
    QComboBox *m_prefPageMode = nullptr;
    QComboBox *m_prefPageLayout = nullptr;
    QCheckBox *m_prefDocTitle = nullptr;
    QCheckBox *m_prefHideToolbar = nullptr;
    QCheckBox *m_prefHideMenuBar = nullptr;
    QCheckBox *m_prefFitWindow = nullptr;
    QCheckBox *m_prefCenterWindow = nullptr;
    QPushButton *m_prefApply = nullptr;
    QLabel *m_prefStatus = nullptr;
    const void *m_prefsDocument = nullptr;

    // XMP metadata packet.
    QLabel *m_xmpState = nullptr;
    QPushButton *m_xmpEdit = nullptr;
    QPushButton *m_xmpRemove = nullptr;
    const void *m_xmpDocument = nullptr;

    QLabel *m_pageNumber = nullptr;
    QLabel *m_paper = nullptr;
    QLabel *m_pageMillimetres = nullptr;
    QLabel *m_pagePoints = nullptr;
    QLabel *m_pageRotation = nullptr;
    QLabel *m_viewRotation = nullptr;

    // Images embedded in the current page, decoded on demand.
    QPushButton *m_imagesLoad = nullptr;
    QListWidget *m_images = nullptr;
    QPushButton *m_imageSave = nullptr;
    QPushButton *m_imagesSaveAll = nullptr;
    QLabel *m_imagesStatus = nullptr;
    QList<sweet::core::EmbeddedImage> m_pageImages;
    const void *m_imagesDocument = nullptr;
    int m_imagesPage = -1;

    QLabel *m_selectionEmpty = nullptr;
    QWidget *m_selectionBody = nullptr;
    QLabel *m_selType = nullptr;
    QLabel *m_selPage = nullptr;
    QLabel *m_selAuthor = nullptr;
    QLabel *m_selModified = nullptr;
    QLabel *m_selExtra = nullptr;
    QPlainTextEdit *m_selContents = nullptr;
    QToolButton *m_selColor = nullptr;
    QSlider *m_selOpacity = nullptr;
    QLabel *m_selOpacityValue = nullptr;
    QLabel *m_selBorder = nullptr;
    QCheckBox *m_selPrint = nullptr;
    QCheckBox *m_selHidden = nullptr;
    QDoubleSpinBox *m_selX = nullptr;
    QDoubleSpinBox *m_selY = nullptr;
    QDoubleSpinBox *m_selW = nullptr;
    QDoubleSpinBox *m_selH = nullptr;
    QPushButton *m_selReply = nullptr;
    QPushButton *m_selDelete = nullptr;
    QLabel *m_selStatus = nullptr;
};

} // namespace sweet::ui
