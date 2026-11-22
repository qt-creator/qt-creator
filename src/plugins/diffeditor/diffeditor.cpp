// Copyright (C) 2016 The Qt Company Ltd.
// SPDX-License-Identifier: LicenseRef-Qt-Commercial OR GPL-3.0-only WITH Qt-GPL-exception-1.0

#include "diffeditor.h"

#include "diffalgorithm.h"
#include "diffeditorconstants.h"
#include "diffeditorcontroller.h"
#include "diffeditordocument.h"
#include "diffeditoricons.h"
#include "diffeditortr.h"
#include "diffenums.h"
#include "sidebysidediffeditorwidget.h"
#include "unifieddiffeditorwidget.h"

#include <coreplugin/actionmanager/command.h>
#include <coreplugin/icore.h>
#include <coreplugin/idocument.h>
#include <coreplugin/editormanager/ieditor.h>
#include <coreplugin/editormanager/ieditorfactory.h>
#include <coreplugin/minisplitter.h>

#include <texteditor/displaysettings.h>
#include <texteditor/fontsettings.h>
#include <texteditor/marginsettings.h>
#include <texteditor/syntaxhighlighter.h>
#include <texteditor/textdocument.h>
#include <texteditor/texteditor.h>

#include <utils/algorithm.h>
#include <utils/ansiescapecodehandler.h>
#include <utils/guard.h>
#include <utils/proxyaction.h>
#include <utils/qtcassert.h>
#include <utils/stylehelper.h>
#include <utils/utilsicons.h>
#include <utils/widgets.h>

#include <QAction>
#include <QComboBox>
#include <QDir>
#include <QHBoxLayout>
#include <QWidgetAction>
#include <QLabel>
#include <QMenu>
#include <QPointer>
#include <QSignalBlocker>
#include <QSpinBox>
#include <QStackedWidget>
#include <QTextBlock>
#include <QTimer>
#include <QToolButton>

static const char settingsGroupC[] = "DiffEditor";
static const char descriptionVisibleKeyC[] = "DescriptionVisible";
static const char descriptionHeightKeyC[] = "DescriptionHeight";
static const char horizontalScrollBarSynchronizationKeyC[] = "HorizontalScrollBarSynchronization";
static const char contextLineCountKeyC[] = "ContextLineNumbers";
static const char ignoreWhitespaceKeyC[] = "IgnoreWhitespace";
static const char highlightChangedCharactersKeyC[] = "HighlightChangedCharacters";
static const char markTrailingWhitespaceKeyC[] = "MarkTrailingWhitespace";

static const char diffViewKeyC[] = "DiffEditorType";

using namespace Core;
using namespace TextEditor;
using namespace Utils;

namespace DiffEditor::Internal {

class IDiffView : public QObject
{
    Q_OBJECT

public:
    IDiffView() = default;

    QIcon icon() const { return m_icon; }
    QString toolTip() const { return m_toolTip; }
    bool supportsSync() const { return m_supportsSync; }
    QString syncToolTip() const { return m_syncToolTip; }
    Utils::Id id() const { return m_id; }

    virtual QWidget *widget() = 0;
    virtual void setDocument(DiffEditorDocument *document) = 0;

    virtual void beginOperation() = 0;
    virtual void setCurrentDiffFileIndex(int index) = 0;
    virtual void setDiff(const QList<FileData> &diffFileList) = 0;
    virtual void setMessage(const QString &message) = 0;
    virtual void endOperation() = 0;

    virtual void setSync(bool) = 0;
    virtual void setHighlightChangedCharacters(bool on) = 0;
    virtual void setMarkTrailingWhitespace(bool on) = 0;

signals:
    void currentDiffFileIndexChanged(int index);

protected:
    void setIcon(const QIcon &icon) { m_icon = icon; }
    void setToolTip(const QString &toolTip) { m_toolTip = toolTip; }
    void setId(const Utils::Id &id) { m_id = id; }
    void setSupportsSync(bool sync) { m_supportsSync = sync; }
    void setSyncToolTip(const QString &text) { m_syncToolTip = text; }

private:
    QIcon m_icon;
    QString m_toolTip;
    Utils::Id m_id;
    bool m_supportsSync = false;
    QString m_syncToolTip;
};

template <typename Widget>
class DiffView final : public IDiffView
{
public:
    DiffView()
    {
        if constexpr (std::is_same_v<Widget, UnifiedDiffEditorWidget>) {
            setId(Constants::UNIFIED_VIEW_ID);
            setIcon(Icons::UNIFIED_DIFF.icon());
            setToolTip(Tr::tr("Switch to Unified Diff Editor"));
        } else if constexpr (std::is_same_v<Widget, SideBySideDiffEditorWidget>) {
            setId(Constants::SIDE_BY_SIDE_VIEW_ID);
            setIcon(Icons::SIDEBYSIDE_DIFF.icon());
            setToolTip(Tr::tr("Switch to Side By Side Diff Editor"));
            setSupportsSync(true);
            setSyncToolTip(Tr::tr("Synchronize Horizontal Scroll Bars"));
        }
    }

    Widget *widget() final
    {
        if (!m_widget) {
            m_widget = new Widget;
            connect(m_widget, &Widget::currentDiffFileIndexChanged,
                    this, &DiffView::currentDiffFileIndexChanged);
        }
        return m_widget;
    }

    void setDocument(DiffEditorDocument *document) final
    {
        QTC_ASSERT(m_widget, return);
        m_widget->setDocument(document);
        if (!document)
            return;

        switch (document->state()) {
        case DiffEditorDocument::Reloading:
            m_widget->clear(Tr::tr("Waiting for data..."));
            break;
        case DiffEditorDocument::LoadFailed:
            m_widget->clear(Tr::tr("Retrieving data failed."));
            break;
        default:
            break;
        }
    }

    void beginOperation() final
    {
        QTC_ASSERT(m_widget, return);
        DiffEditorDocument *document = m_widget->diffDocument();
        if (document && document->state() == DiffEditorDocument::LoadOK)
            m_widget->saveState();
    }

    void setCurrentDiffFileIndex(int index) final
    {
        QTC_ASSERT(m_widget, return);
        m_widget->setCurrentDiffFileIndex(index);
    }

    void setDiff(const QList<FileData> &diffFileList) final
    {
        QTC_ASSERT(m_widget, return);
        m_widget->setDiff(diffFileList);
    }

    void setMessage(const QString &message) final
    {
        QTC_ASSERT(m_widget, return);
        m_widget->clear(message);
    }

    void endOperation() final
    {
        QTC_ASSERT(m_widget, return);
        m_widget->restoreState();
    }

    void setSync(bool sync) final
    {
        if constexpr (std::is_same_v<Widget, SideBySideDiffEditorWidget>) {
            QTC_ASSERT(m_widget, return);
            m_widget->setHorizontalSync(sync);
        }
    }

    void setHighlightChangedCharacters(bool on) final
    {
        QTC_ASSERT(m_widget, return);
        m_widget->setHighlightChangedCharacters(on);
    }

    void setMarkTrailingWhitespace(bool on) final
    {
        QTC_ASSERT(m_widget, return);
        m_widget->setMarkTrailingWhitespace(on);
    }

private:
    Widget *m_widget = nullptr;
};

using UnifiedView = DiffView<UnifiedDiffEditorWidget>;
using SideBySideView = DiffView<SideBySideDiffEditorWidget>;

class DescriptionEditorWidget final : public TextEditorWidget
{
    Q_OBJECT
public:
    DescriptionEditorWidget(QWidget *parent = nullptr);

    QSize sizeHint() const final;

signals:
    void requestResize();

protected:
    void setDisplaySettings(const DisplaySettingsData &ds) final;
    void setMarginSettings(const MarginSettingsData &ms) final;
    void applyFontSettings() final;
};

DescriptionEditorWidget::DescriptionEditorWidget(QWidget *parent)
    : TextEditorWidget(parent)
{
    setupFallBackEditor("DiffEditor.DescriptionEditor");

    DisplaySettingsData settings = displaySettings();
    settings.m_textWrapping = false;
    settings.m_displayLineNumbers = false;
    settings.m_displayFoldingMarkers = false;
    settings.m_markTextChanges = false;
    settings.m_highlightBlocks = false;
    TextEditorWidget::setDisplaySettings(settings);

    setCodeFoldingSupported(true);
    setFrameStyle(QFrame::NoFrame);

    setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Preferred);

    IContext::attach(this, Context(Constants::C_DIFF_EDITOR_DESCRIPTION));

    textDocument()->resetSyntaxHighlighter([] { return new SyntaxHighlighter(); });
}

QSize DescriptionEditorWidget::sizeHint() const
{
    QSize size = TextEditorWidget::sizeHint();
    size.setHeight(size.height() / 5);
    return size;
}

void DescriptionEditorWidget::setDisplaySettings(const DisplaySettingsData &ds)
{
    DisplaySettingsData settings = displaySettings();
    settings.m_visualizeWhitespace = ds.m_visualizeWhitespace;
    settings.m_scrollBarHighlights = ds.m_scrollBarHighlights;
    settings.m_highlightCurrentLine = ds.m_highlightCurrentLine;
    settings.m_displayMinimap = false;
    TextEditorWidget::setDisplaySettings(settings);
}

void DescriptionEditorWidget::setMarginSettings(const MarginSettingsData &ms)
{
    Q_UNUSED(ms)
    TextEditorWidget::setMarginSettings({});
}

void DescriptionEditorWidget::applyFontSettings()
{
    TextEditorWidget::applyFontSettings();
    emit requestResize();
}

static ::DiffEditor::DescriptionEditorProvider defaultDescriptionEditorProvider()
{
    return {
        [](QWidget *parent) {
            auto *editor = new DescriptionEditorWidget(parent);
            editor->setReadOnly(true);
            return editor;
        },
        [](QWidget *editor, const QString &text, bool ansiEnabled) {
            auto *descriptionEditor = qobject_cast<DescriptionEditorWidget *>(editor);
            QTC_ASSERT(descriptionEditor, return);
            if (ansiEnabled)
                AnsiEscapeCodeHandler::setTextInDocument(descriptionEditor->document(), text);
            else
                descriptionEditor->setPlainText(text);
        }
    };
}

///////////////////////////////// DiffEditor //////////////////////////////////

class DiffEditor final : public IEditor
{
public:
    explicit DiffEditor(DiffEditorDocument *doc);
    ~DiffEditor() final;

    IEditor *duplicate() final;
    IDocument *document() const final;
    QWidget *toolBar() final;

private:
    DiffEditor();
    void setDocument(std::shared_ptr<DiffEditorDocument> doc);

    void documentHasChanged();
    void updateDescriptionEditor();
    void updateControllerToolBar();
    void resizeDescription();
    void toggleDescription();
    void updateDescription();
    void foldAllHasChanged();
    void contextLineCountHasChanged(int lines);
    void ignoreWhitespaceHasChanged();
    void highlightChangedCharactersHasChanged();
    void markTrailingWhitespaceHasChanged();
    void diffAlgorithmHasChanged();
    void prepareForReload();
    void reloadHasFinished(bool success);
    void currentIndexChanged(int index);
    void setCurrentDiffFileIndex(int index);
    void documentStateChanged();

    void toggleSync();

    IDiffView *loadSettings();
    void saveSetting(const Utils::Key &key, const QVariant &value) const;
    void updateEntryToolTip();
    void showDiffView(IDiffView *view);
    void setActionVisible(const Utils::Key &id, QAction *action, bool visible);
    void updateDiffEditorSwitcher();
    void addView(IDiffView *view);
    IDiffView *currentView() const;
    void setCurrentView(IDiffView *view);
    IDiffView *nextView();
    void setupView(IDiffView *view);

    std::shared_ptr<DiffEditorDocument> m_document;
    QSplitter *m_splitter = nullptr;
    QWidget *m_descriptionWidget = nullptr;
    ::DiffEditor::DescriptionEditorProvider m_descriptionEditorProvider;
    QPointer<DiffEditorController> m_descriptionEditorController;
    bool m_usingDefaultDescriptionEditor = true;
    UnifiedView *m_unifiedView = nullptr;
    SideBySideView *m_sideBySideView = nullptr;
    QStackedWidget *m_stackedWidget = nullptr;
    QList<IDiffView *> m_views;
    Utils::StyledBar *m_toolBar = nullptr;
    QAction *m_controllerToolBarAction = nullptr;
    QHBoxLayout *m_controllerToolBarLayout = nullptr;
    QComboBox *m_entriesComboBox = nullptr;
    QSpinBox *m_contextSpinBox = nullptr;
    QAction *m_toggleSyncAction = nullptr;
    QAction *m_whitespaceButtonAction = nullptr;
    QAction *m_signsButtonAction = nullptr;
    QAction *m_characterChangesAction = nullptr;
    QAction *m_trailingWhitespaceAction = nullptr;
    QComboBox *m_diffAlgorithmComboBox = nullptr;
    QAction *m_foldAllAction = nullptr;
    QAction *m_toggleDescriptionAction = nullptr;
    QAction *m_reloadAction = nullptr;
    QAction *m_viewSwitcherAction = nullptr;
    QPair<QString, QString> m_currentFileChunk;
    int m_currentViewIndex = -1;
    int m_currentDiffFileIndex = -1;
    int m_descriptionHeight = 8;
    Utils::Guard m_ignoreChanges;
    bool m_sync = false;
    bool m_showDescription = true;
};

const char ENTRIES_ID[] = "Files";
const char CONTROLLER_ID[] = "Controller";
const char CONTEXT_LINES_ID[] = "ContextLines";
const char OPTIONS_ID[] = "Options";
const char DIFF_ALGORITHM_ID[] = "DiffAlgorithm";
const char FOLD_ALL_ID[] = "FoldAll";
const char DESCRIPTION_ID[] = "Description";
const char RELOAD_ID[] = "Reload";
const char SYNC_ID[] = "Sync";
const char VIEW_SWITCHER_ID[] = "ViewSwitcher";

static QString textWithShortcut(const QString &text, const QKeySequence &shortcut)
{
    return Utils::ProxyAction::stringWithAppendedShortcut(text, shortcut);
}

DiffEditor::DiffEditor()
{
    // Editor:
    setDuplicateSupported(true);

    // Widget:
    m_splitter = new MiniSplitter(Qt::Vertical);

    connect(m_splitter, &QSplitter::splitterMoved, this, [this](int pos) {
        if (!m_showDescription)
            return;
        const int lineSpacing = m_splitter->widget(0)->fontMetrics().lineSpacing();
        const int descHeight = (pos + lineSpacing - 1) / lineSpacing; // round up
        if (m_descriptionHeight == descHeight)
            return;
        m_descriptionHeight = descHeight;
        saveSetting(descriptionHeightKeyC, descHeight);
    });
    m_descriptionEditorProvider = defaultDescriptionEditorProvider();
    m_descriptionWidget = m_descriptionEditorProvider.create(m_splitter);
    connect(qobject_cast<DescriptionEditorWidget *>(m_descriptionWidget),
            &DescriptionEditorWidget::requestResize, this, &DiffEditor::resizeDescription);
    m_splitter->addWidget(m_descriptionWidget);

    m_stackedWidget = new QStackedWidget(m_splitter);
    m_splitter->addWidget(m_stackedWidget);

    m_unifiedView = new UnifiedView;
    m_sideBySideView = new SideBySideView;

    addView(m_sideBySideView);
    addView(m_unifiedView);

    setWidget(m_splitter);

    // Toolbar:
    m_toolBar = new StyledBar;
    auto controllerWidget = new QWidget(m_toolBar);
    m_controllerToolBarLayout = new QHBoxLayout(controllerWidget);
    m_controllerToolBarLayout->setContentsMargins(0, 0, 0, 0);
    m_toolBar->addItem(CONTROLLER_ID, Tr::tr("Merge Parent"), controllerWidget);
    m_toolBar->setItemVisible(CONTROLLER_ID, false);

    m_entriesComboBox = new QComboBox;
    m_entriesComboBox->setMinimumContentsLength(20);
    // Make the combo box prefer to expand
    QSizePolicy policy = m_entriesComboBox->sizePolicy();
    policy.setHorizontalPolicy(QSizePolicy::Expanding);
    m_entriesComboBox->setSizePolicy(policy);
    connect(m_entriesComboBox, &QComboBox::currentIndexChanged,
            this, &DiffEditor::currentIndexChanged);
    m_toolBar->addItem(ENTRIES_ID, Tr::tr("Files"), m_entriesComboBox);

    auto contextWidget = new QWidget(m_toolBar);
    auto contextLayout = new QHBoxLayout(contextWidget);
    contextLayout->setContentsMargins(0, 0, 0, 0);
    contextLayout->setSpacing(0);
    QLabel *contextLabel = new QLabel(contextWidget);
    contextLabel->setText(Tr::tr("Context lines:"));
    const int horizontalPadding = StyleHelper::SpacingTokens::PaddingHS;
    contextLabel->setContentsMargins(horizontalPadding, 0, horizontalPadding, 0);
    contextLayout->addWidget(contextLabel);
    m_contextSpinBox = new QSpinBox(contextWidget);
    m_contextSpinBox->setRange(1, 100);
    m_contextSpinBox->setFrame(false);
    m_contextSpinBox->setSizePolicy(QSizePolicy::Minimum, QSizePolicy::Expanding); // Mac Qt5
    contextLayout->addWidget(m_contextSpinBox);
    m_toolBar->addItem(CONTEXT_LINES_ID, Tr::tr("Context Lines"), contextWidget);

    // The actions are added to the bar as well, so that their shortcuts keep
    // working while the user hides their buttons.
    auto addAction = [this](const Key &id, const QIcon &icon, const QString &text,
                            const QString &displayName,
                            const QString &macShortcut, const QString &nonMacShortcut) {
        const QKeySequence shortcut = useMacShortcuts ? macShortcut : nonMacShortcut;
        auto action = new QAction(icon, text, m_toolBar);
        action->setShortcut(shortcut);
        action->setToolTip(textWithShortcut(text, shortcut));
        m_toolBar->addAction(action);
        auto button = new QToolButton(m_toolBar);
        button->setDefaultAction(action);
        m_toolBar->addItem(id, displayName, button);
        return action;
    };

    auto optionsButton = new QToolButton(m_toolBar);
    optionsButton->setObjectName("DiffEditorOptionsButton");
    optionsButton->setText(Tr::tr("Options"));
    optionsButton->setToolButtonStyle(Qt::ToolButtonTextOnly);
    optionsButton->setFocusPolicy(Qt::StrongFocus);
    optionsButton->setPopupMode(QToolButton::InstantPopup);
    auto optionsMenu = new QMenu(optionsButton);
    optionsMenu->setToolTipsVisible(true);
    optionsButton->setMenu(optionsMenu);
    m_toolBar->addItem(OPTIONS_ID, Tr::tr("Options"), optionsButton);

    m_whitespaceButtonAction = optionsMenu->addAction(Tr::tr("Ignore Whitespace"));
    m_whitespaceButtonAction->setShortcut(
        QKeySequence(useMacShortcuts ? Tr::tr("Ctrl+Meta+I") : Tr::tr("Ctrl+Alt+I")));
    m_toolBar->addAction(m_whitespaceButtonAction);
    m_whitespaceButtonAction->setCheckable(true);
    m_signsButtonAction = optionsMenu->addAction(Tr::tr("Show Change Signs"));
    m_signsButtonAction->setObjectName("DiffEditorChangeSignsAction"); // autotest
    m_signsButtonAction->setCheckable(true);
    m_signsButtonAction->setChecked(TextEditor::displaySettings().markDiffChangeSigns());
    m_signsButtonAction->setToolTip(Tr::tr("Mark added, removed, and whitespace-only lines with "
                                           "plus, minus, and dot signs, so changes can be told apart "
                                           "without relying on color."));
    m_characterChangesAction = optionsMenu->addAction(Tr::tr("Highlight Changed Characters"));
    m_characterChangesAction->setObjectName("DiffEditorCharacterChangesAction"); // autotest
    m_characterChangesAction->setCheckable(true);
    m_characterChangesAction->setChecked(true);
    m_characterChangesAction->setToolTip(
        Tr::tr("Highlight the changed characters within changed lines."));
    m_trailingWhitespaceAction = optionsMenu->addAction(Tr::tr("Mark Trailing Whitespace"));
    m_trailingWhitespaceAction->setObjectName("DiffEditorTrailingWhitespaceAction"); // autotest
    m_trailingWhitespaceAction->setCheckable(true);
    m_trailingWhitespaceAction->setChecked(true);
    m_trailingWhitespaceAction->setToolTip(
        Tr::tr("Mark the whitespace at the end of added lines."));
    m_diffAlgorithmComboBox = new QComboBox(m_toolBar);
    m_diffAlgorithmComboBox->setObjectName("DiffEditorAlgorithmComboBox"); // autotest
    populateDiffAlgorithms(m_diffAlgorithmComboBox);
    m_toolBar->addItem(DIFF_ALGORITHM_ID, Tr::tr("Diff Algorithm"), m_diffAlgorithmComboBox);

    m_foldAllAction = addAction(FOLD_ALL_ID, Utils::Icons::EXPAND_ALL_TOOLBAR.icon(),
                                Tr::tr("Fold All"), Tr::tr("Fold All"),
                                Tr::tr("Ctrl+Meta+U"), Tr::tr("Ctrl+Alt+U"));
    m_foldAllAction->setCheckable(true);

    m_toggleDescriptionAction = addAction(DESCRIPTION_ID, Icons::TOP_BAR.icon(), {},
                                          Tr::tr("Show Change Description"),
                                          Tr::tr("Ctrl+Meta+D"), Tr::tr("Ctrl+Alt+D"));
    m_toggleDescriptionAction->setObjectName("DiffEditorToggleDescriptionAction"); // autotest
    m_toggleDescriptionAction->setCheckable(true);

    m_reloadAction = addAction(RELOAD_ID, Utils::Icons::RELOAD_TOOLBAR.icon(),
                               Tr::tr("Reload Diff"), Tr::tr("Reload Diff"),
                               Tr::tr("Ctrl+Meta+R"), Tr::tr("Ctrl+Alt+R"));

    m_toggleSyncAction = addAction(SYNC_ID, Utils::Icons::LINK_TOOLBAR.icon(), {},
                                   Tr::tr("Synchronize Horizontal Scroll Bars"),
                                   Tr::tr("Ctrl+Meta+S"), Tr::tr("Ctrl+Alt+S"));
    m_toggleSyncAction->setCheckable(true);

    m_viewSwitcherAction = addAction(VIEW_SWITCHER_ID, {}, {}, Tr::tr("Switch View"),
                                     Tr::tr("Ctrl+Meta+V"), Tr::tr("Ctrl+Alt+V"));

    m_toolBar->setPermanentItems({ENTRIES_ID, VIEW_SWITCHER_ID});
    m_toolBar->setSettingsKey("DiffEditor/ToolBar");

    connect(m_foldAllAction, &QAction::toggled,
            this, &DiffEditor::foldAllHasChanged);
    connect(m_whitespaceButtonAction, &QAction::toggled,
            this, &DiffEditor::ignoreWhitespaceHasChanged);
    connect(m_characterChangesAction, &QAction::toggled,
            this, &DiffEditor::highlightChangedCharactersHasChanged);
    connect(m_trailingWhitespaceAction, &QAction::toggled,
            this, &DiffEditor::markTrailingWhitespaceHasChanged);
    connect(m_signsButtonAction, &QAction::triggered, this, [](bool on) {
        TextEditor::displaySettings().markDiffChangeSigns.setValue(on);
        TextEditor::displaySettings().writeSettings();
    });
    connect(&TextEditor::displaySettings(), &DisplaySettings::changed,
            m_signsButtonAction, [this] {
        m_signsButtonAction->setChecked(TextEditor::displaySettings().markDiffChangeSigns());
    });
    connect(m_diffAlgorithmComboBox, &QComboBox::currentIndexChanged,
            this, &DiffEditor::diffAlgorithmHasChanged);
    connect(m_contextSpinBox, &QSpinBox::valueChanged,
            this, &DiffEditor::contextLineCountHasChanged);
    connect(m_toggleSyncAction, &QAction::toggled, this, &DiffEditor::toggleSync);
    connect(m_toggleDescriptionAction, &QAction::toggled, this, &DiffEditor::toggleDescription);
    connect(m_viewSwitcherAction, &QAction::triggered, this, [this] { showDiffView(nextView()); });
}

void DiffEditor::setDocument(std::shared_ptr<DiffEditorDocument> doc)
{
    QTC_ASSERT(!m_document, return);
    QTC_ASSERT(doc, return);

    m_document = doc;

    connect(m_document.get(), &DiffEditorDocument::documentChanged,
            this, &DiffEditor::documentHasChanged);
    connect(m_document.get(), &DiffEditorDocument::descriptionChanged,
            this, &DiffEditor::updateDescription);
    // Delay provider selection until the concrete controller has finished construction so
    // virtual dispatch reaches its implementation.
    connect(m_document.get(), &DiffEditorDocument::controllerChanged,
            this, &DiffEditor::updateDescriptionEditor, Qt::QueuedConnection);
    connect(m_document.get(), &DiffEditorDocument::controllerChanged,
            this, &DiffEditor::updateControllerToolBar, Qt::QueuedConnection);
    connect(m_document.get(), &DiffEditorDocument::aboutToReload,
            this, &DiffEditor::prepareForReload);
    connect(m_document.get(), &DiffEditorDocument::reloadFinished,
            this, &DiffEditor::reloadHasFinished);

    connect(m_reloadAction, &QAction::triggered, this, [this] {
        m_foldAllAction->setChecked(false);
        m_document->reload();
    });
    connect(m_document.get(), &DiffEditorDocument::temporaryStateChanged,
            this, &DiffEditor::documentStateChanged);

    m_contextSpinBox->setValue(m_document->contextLineCount());
    m_whitespaceButtonAction->setChecked(m_document->ignoreWhitespace());

    updateDescriptionEditor();
    updateControllerToolBar();
    documentStateChanged();
    documentHasChanged();
}

DiffEditor::DiffEditor(DiffEditorDocument *doc) : DiffEditor()
{
    GuardLocker guard(m_ignoreChanges);
    setDocument(std::shared_ptr<DiffEditorDocument>(doc));
    setupView(loadSettings());
    resizeDescription();
}

DiffEditor::~DiffEditor()
{
    delete m_toolBar;
    delete m_widget;
    qDeleteAll(m_views);
}

IEditor *DiffEditor::duplicate()
{
    auto editor = new DiffEditor;
    GuardLocker guard(editor->m_ignoreChanges);

    editor->setDocument(m_document);
    editor->m_sync = m_sync;
    editor->m_showDescription = m_showDescription;
    const bool highlight = m_characterChangesAction->isChecked();
    editor->m_characterChangesAction->setChecked(highlight);
    for (IDiffView *v : std::as_const(editor->m_views))
        v->setHighlightChangedCharacters(highlight);
    const bool markTrailing = m_trailingWhitespaceAction->isChecked();
    editor->m_trailingWhitespaceAction->setChecked(markTrailing);
    for (IDiffView *v : std::as_const(editor->m_views))
        v->setMarkTrailingWhitespace(markTrailing);

    Id id = currentView()->id();
    IDiffView *view = Utils::findOr(editor->m_views, editor->m_views.at(0),
                                    Utils::equal(&IDiffView::id, id));
    QTC_ASSERT(view, view = editor->currentView());
    editor->setupView(view);

    emit editorDuplicated(editor);

    return editor;
}

IDocument *DiffEditor::document() const
{
    return m_document.get();
}

QWidget *DiffEditor::toolBar()
{
    QTC_ASSERT(m_toolBar, return nullptr);
    return m_toolBar;
}

void DiffEditor::documentHasChanged()
{
    GuardLocker guard(m_ignoreChanges);
    m_diffAlgorithmComboBox->setCurrentIndex(
        m_diffAlgorithmComboBox->findData(m_document->diffAlgorithm()));
    const QList<FileData> &diffFileList = m_document->diffFiles();

    updateDescription();
    currentView()->setDiff(diffFileList);

    m_entriesComboBox->clear();
    const QString startupFile = m_document->startupFile();
    int startupFileIndex = -1;
    for (int i = 0, total = diffFileList.count(); i < total; ++i) {
        const FileData &diffFile = diffFileList.at(i);
        const DiffFileInfo &leftEntry = diffFile.fileInfo[LeftSide];
        const DiffFileInfo &rightEntry = diffFile.fileInfo[RightSide];
        const QString leftShortFileName = FilePath::fromString(leftEntry.fileName).fileName();
        const QString rightShortFileName = FilePath::fromString(rightEntry.fileName).fileName();
        QString itemText;
        QString itemToolTip;
        if (leftEntry.fileName == rightEntry.fileName) {
            itemText = leftShortFileName;

            if (leftEntry.typeInfo.isEmpty() && rightEntry.typeInfo.isEmpty()) {
                itemToolTip = leftEntry.fileName;
            } else {
                itemToolTip = Tr::tr("[%1] vs. [%2] %3").arg(
                    leftEntry.typeInfo, rightEntry.typeInfo, leftEntry.fileName);
            }
        } else {
            if (leftShortFileName == rightShortFileName)
                itemText = leftShortFileName;
            else
                itemText = Tr::tr("%1 vs. %2").arg(leftShortFileName, rightShortFileName);

            if (leftEntry.typeInfo.isEmpty() && rightEntry.typeInfo.isEmpty()) {
                itemToolTip = Tr::tr("%1 vs. %2").arg(leftEntry.fileName, rightEntry.fileName);
            } else {
                itemToolTip = Tr::tr("[%1] %2 vs. [%3] %4").arg(leftEntry.typeInfo,
                    leftEntry.fileName, rightEntry.typeInfo, rightEntry.fileName);
            }
        }
        m_entriesComboBox->addItem(itemText);
        m_entriesComboBox->setItemData(m_entriesComboBox->count() - 1,
                                       leftEntry.fileName, Qt::UserRole);
        m_entriesComboBox->setItemData(m_entriesComboBox->count() - 1,
                                       rightEntry.fileName, Qt::UserRole + 1);
        m_entriesComboBox->setItemData(m_entriesComboBox->count() - 1,
                                       itemToolTip, Qt::ToolTipRole);
        if (startupFileIndex < 0) {
            const bool isStartup = m_currentFileChunk.first.isEmpty()
                                   && m_currentFileChunk.second.isEmpty()
                                   && startupFile.endsWith(rightEntry.fileName);
            const bool isSame = m_currentFileChunk.first == leftEntry.fileName
                                && m_currentFileChunk.second == rightEntry.fileName;
            if (isStartup || isSame)
                startupFileIndex = i;
        }
    }

    currentView()->endOperation();
    m_currentFileChunk = {};
    if (startupFileIndex >= 0)
        setCurrentDiffFileIndex(startupFileIndex);
}

void DiffEditor::toggleDescription()
{
    if (m_ignoreChanges.isLocked())
        return;

    m_showDescription = !m_showDescription;
    saveSetting(descriptionVisibleKeyC, m_showDescription);
    updateDescription();
    resizeDescription();
}

void DiffEditor::updateDescriptionEditor()
{
    DiffEditorController *controller = m_document->controller();
    ::DiffEditor::DescriptionEditorProvider provider = defaultDescriptionEditorProvider();
    bool usingDefault = true;
    if (controller) {
        if (::DiffEditor::DescriptionEditorProvider controllerProvider
            = controller->descriptionEditorProvider();
            controllerProvider.isValid()) {
            provider = std::move(controllerProvider);
            usingDefault = false;
        }
    }

    if (controller == m_descriptionEditorController
        && usingDefault == m_usingDefaultDescriptionEditor) {
        return;
    }

    // QSplitter::replaceWidget reparents the replacement itself. Creating it without a
    // parent avoids making it a splitter child before the replacement takes place.
    QWidget *newWidget = provider.create(nullptr);
    QTC_ASSERT(newWidget, return);
    const int index = m_splitter->indexOf(m_descriptionWidget);
    QTC_ASSERT(index >= 0, return);
    m_splitter->replaceWidget(index, newWidget);
    if (auto *descriptionEditor = qobject_cast<DescriptionEditorWidget *>(newWidget)) {
        connect(descriptionEditor, &DescriptionEditorWidget::requestResize,
                this, &DiffEditor::resizeDescription);
    }
    m_descriptionWidget->deleteLater();
    m_descriptionWidget = newWidget;
    m_descriptionEditorProvider = std::move(provider);
    m_descriptionEditorController = controller;
    m_usingDefaultDescriptionEditor = usingDefault;
    resizeDescription();
    updateDescription();
}

void DiffEditor::updateControllerToolBar()
{
    delete m_controllerToolBarAction;
    m_controllerToolBarAction = nullptr;
    m_toolBar->setItemVisible(CONTROLLER_ID, false);
    if (DiffEditorController *controller = m_document->controller()) {
        m_controllerToolBarAction = controller->createToolBarAction(m_toolBar);
        if (auto action = qobject_cast<QWidgetAction *>(m_controllerToolBarAction)) {
            if (QWidget *widget = action->defaultWidget()) {
                m_controllerToolBarLayout->addWidget(widget);
                const auto updateVisibility = [this, action] {
                    m_toolBar->setItemVisible(CONTROLLER_ID, action->isVisible());
                };
                connect(action, &QAction::changed, this, updateVisibility);
                updateVisibility();
            }
        }
    }
}

void DiffEditor::resizeDescription()
{
    if (!m_showDescription || m_splitter->count() < 2)
        return;
    QList<int> sizes = m_splitter->sizes();
    const int availableHeight = sizes[0] + sizes[1];
    const int requestedHeight = m_splitter->widget(0)->fontMetrics().lineSpacing()
                                * m_descriptionHeight;
    const int descriptionHeight = qBound(0, requestedHeight, availableHeight);
    if (sizes[0] == descriptionHeight)
        return;
    sizes[0] = descriptionHeight;
    sizes[1] = availableHeight - descriptionHeight;
    m_splitter->setSizes(sizes);
}

void DiffEditor::updateDescription()
{
    QTC_ASSERT(m_toolBar, return);

    const QString description = m_document->description();

    m_descriptionEditorProvider.setText(m_descriptionWidget, description,
                                        m_document->isDescriptionAnsiEnabled());
    m_descriptionWidget->setVisible(m_showDescription && !description.isEmpty());

    const QString actionText = m_showDescription ? Tr::tr("Hide Change Description")
                                                 : Tr::tr("Show Change Description");
    GuardLocker guard(m_ignoreChanges);
    m_toggleDescriptionAction->setChecked(m_showDescription);
    m_toggleDescriptionAction->setToolTip(actionText);
    m_toggleDescriptionAction->setText(actionText);
    setActionVisible(DESCRIPTION_ID, m_toggleDescriptionAction, !description.isEmpty());
    m_toggleDescriptionAction->setEnabled(!description.isEmpty());
}

void DiffEditor::foldAllHasChanged()
{
    const bool fold = m_foldAllAction->isChecked();
    const QString actionText = fold ? Tr::tr("Unfold All") : Tr::tr("Fold All");
    m_foldAllAction->setText(actionText);
    m_foldAllAction->setToolTip(textWithShortcut(actionText, m_foldAllAction->shortcut()));

    auto sideWidget = m_sideBySideView->widget();
    if (sideWidget)
        sideWidget->unfoldAll(!fold);

    auto unifiedWidget = m_unifiedView->widget();
    if (unifiedWidget)
        unifiedWidget->unfoldAll(!fold);
}

void DiffEditor::contextLineCountHasChanged(int lines)
{
    QTC_ASSERT(!m_document->isContextLineCountForced(), return);
    if (m_ignoreChanges.isLocked() || lines == m_document->contextLineCount())
        return;

    m_document->setContextLineCount(lines);
    saveSetting(contextLineCountKeyC, lines);

    m_document->reload();
}

void DiffEditor::ignoreWhitespaceHasChanged()
{
    const bool ignore = m_whitespaceButtonAction->isChecked();

    if (m_ignoreChanges.isLocked() || ignore == m_document->ignoreWhitespace())
        return;
    m_document->setIgnoreWhitespace(ignore);
    saveSetting(ignoreWhitespaceKeyC, ignore);

    m_document->reload();
}

void DiffEditor::highlightChangedCharactersHasChanged()
{
    if (m_ignoreChanges.isLocked())
        return;
    const bool on = m_characterChangesAction->isChecked();
    saveSetting(highlightChangedCharactersKeyC, on);
    for (IDiffView *view : std::as_const(m_views))
        view->setHighlightChangedCharacters(on);
}

void DiffEditor::markTrailingWhitespaceHasChanged()
{
    if (m_ignoreChanges.isLocked())
        return;
    const bool on = m_trailingWhitespaceAction->isChecked();
    saveSetting(markTrailingWhitespaceKeyC, on);
    for (IDiffView *view : std::as_const(m_views))
        view->setMarkTrailingWhitespace(on);
}

void DiffEditor::diffAlgorithmHasChanged()
{
    const auto algorithm = static_cast<Utils::Differ::DiffAlgorithm>(
        m_diffAlgorithmComboBox->currentData().toInt());
    if (m_ignoreChanges.isLocked() || algorithm == m_document->diffAlgorithm())
        return;
    m_document->setDiffAlgorithm(algorithm);
    saveDiffAlgorithm(algorithm);
    m_document->reload();
}

void DiffEditor::prepareForReload()
{
    documentStateChanged(); // To update actions...

    QTC_ASSERT(currentView(), return);

    if (m_entriesComboBox->count() > 0) {
        m_currentFileChunk
              = {m_entriesComboBox->itemData(m_currentDiffFileIndex, Qt::UserRole).toString(),
                 m_entriesComboBox->itemData(m_currentDiffFileIndex, Qt::UserRole + 1).toString()};
    } else {
        m_currentFileChunk = {};
    }

    {
        GuardLocker guard(m_ignoreChanges);
        m_contextSpinBox->setValue(m_document->contextLineCount());
        m_whitespaceButtonAction->setChecked(m_document->ignoreWhitespace());
    }
    currentView()->beginOperation();
    currentView()->setMessage(Tr::tr("Waiting for data..."));
}

void DiffEditor::reloadHasFinished(bool success)
{
    if (!currentView())
        return;

    if (!success)
        currentView()->setMessage(Tr::tr("Retrieving data failed."));
}

void DiffEditor::updateEntryToolTip()
{
    const QString &toolTip = m_entriesComboBox->itemData(
                m_entriesComboBox->currentIndex(), Qt::ToolTipRole).toString();
    m_entriesComboBox->setToolTip(toolTip);
}

void DiffEditor::currentIndexChanged(int index)
{
    if (m_ignoreChanges.isLocked())
        return;

    GuardLocker guard(m_ignoreChanges);
    setCurrentDiffFileIndex(index);
}

void DiffEditor::setCurrentDiffFileIndex(int index)
{
    QTC_ASSERT((index < 0) != (m_entriesComboBox->count() > 0), return);

    m_currentDiffFileIndex = index;
    currentView()->setCurrentDiffFileIndex(index);

    m_entriesComboBox->setCurrentIndex(m_entriesComboBox->count() > 0 ? qMax(0, index) : -1);
    updateEntryToolTip();
}

void DiffEditor::documentStateChanged()
{
    const bool canReload = m_document->isTemporary();
    const bool contextVisible = !m_document->isContextLineCountForced();

    m_whitespaceButtonAction->setVisible(canReload);
    m_toolBar->setItemVisible(DIFF_ALGORITHM_ID, m_document->isDiffAlgorithmEnabled());
    m_toolBar->setItemVisible(CONTEXT_LINES_ID, canReload && contextVisible);
    setActionVisible(RELOAD_ID, m_reloadAction, canReload);
}

void DiffEditor::setActionVisible(const Key &id, QAction *action, bool visible)
{
    action->setVisible(visible);
    m_toolBar->setItemVisible(id, visible);
}

void DiffEditor::updateDiffEditorSwitcher()
{
    if (!m_viewSwitcherAction)
        return;
    IDiffView *next = nextView();
    m_viewSwitcherAction->setIcon(next->icon());
    const QString text = next->toolTip();
    m_viewSwitcherAction->setToolTip(textWithShortcut(text, m_viewSwitcherAction->shortcut()));
    m_viewSwitcherAction->setText(text);
}

void DiffEditor::toggleSync()
{
    if (m_ignoreChanges.isLocked())
        return;

    QTC_ASSERT(currentView(), return);
    m_sync = !m_sync;
    saveSetting(horizontalScrollBarSynchronizationKeyC, m_sync);
    currentView()->setSync(m_sync);
}

IDiffView *DiffEditor::loadSettings()
{
    QTC_ASSERT(currentView(), return nullptr);
    QtcSettings *s = ICore::settings();

    // Read current settings:
    s->beginGroup(settingsGroupC);
    m_showDescription = s->value(descriptionVisibleKeyC, true).toBool();
    m_descriptionHeight = s->value(descriptionHeightKeyC, 8).toInt();
    m_sync = s->value(horizontalScrollBarSynchronizationKeyC, true).toBool();
    m_document->setIgnoreWhitespace(s->value(ignoreWhitespaceKeyC, false).toBool());
    m_document->setContextLineCount(s->value(contextLineCountKeyC, 3).toInt());
    const bool highlightChangedCharacters
        = s->value(highlightChangedCharactersKeyC, true).toBool();
    const bool markTrailingWhitespace = s->value(markTrailingWhitespaceKeyC, true).toBool();
    Id id = Id::fromSetting(s->value(diffViewKeyC));
    s->endGroup();
    const Utils::Differ::DiffAlgorithm algorithm = readDiffAlgorithm();
    m_document->setDiffAlgorithm(algorithm);
    const QSignalBlocker blocker(m_diffAlgorithmComboBox);
    m_diffAlgorithmComboBox->setCurrentIndex(m_diffAlgorithmComboBox->findData(algorithm));
    m_characterChangesAction->setChecked(highlightChangedCharacters);
    for (IDiffView *v : std::as_const(m_views))
        v->setHighlightChangedCharacters(highlightChangedCharacters);
    m_trailingWhitespaceAction->setChecked(markTrailingWhitespace);
    for (IDiffView *v : std::as_const(m_views))
        v->setMarkTrailingWhitespace(markTrailingWhitespace);

    IDiffView *view = Utils::findOr(m_views, m_views.at(0),
                                    Utils::equal(&IDiffView::id, id));
    QTC_CHECK(view);

    return view;
}

void DiffEditor::saveSetting(const Key &key, const QVariant &value) const
{
    QtcSettings *s = ICore::settings();
    s->beginGroup(settingsGroupC);
    s->setValue(key, value);
    s->endGroup();
}

void DiffEditor::addView(IDiffView *view)
{
    QTC_ASSERT(!m_views.contains(view), return);
    m_views.append(view);
    m_stackedWidget->addWidget(view->widget());
    if (m_views.count() == 1)
        setCurrentView(view);

    connect(view, &IDiffView::currentDiffFileIndexChanged, this, &DiffEditor::currentIndexChanged);
}

IDiffView *DiffEditor::currentView() const
{
    if (m_currentViewIndex < 0)
        return nullptr;
    return m_views.at(m_currentViewIndex);
}

void DiffEditor::setCurrentView(IDiffView *view)
{
    const int pos = Utils::indexOf(m_views, [view](IDiffView *v) { return v == view; });
    QTC_ASSERT(pos >= 0 && pos < m_views.count(), return);
    m_currentViewIndex = pos;
}

IDiffView *DiffEditor::nextView()
{
    int pos = m_currentViewIndex + 1;
    if (pos >= m_views.count())
        pos = 0;

    return m_views.at(pos);
}

void DiffEditor::setupView(IDiffView *view)
{
    QTC_ASSERT(view, return);
    setCurrentView(view);

    saveSetting(diffViewKeyC, currentView()->id().toSetting());

    {
        GuardLocker guard(m_ignoreChanges);
        setActionVisible(SYNC_ID, m_toggleSyncAction, currentView()->supportsSync());
        m_toggleSyncAction->setToolTip(currentView()->syncToolTip());
        m_toggleSyncAction->setText(currentView()->syncToolTip());
        m_toggleSyncAction->setChecked(m_sync);
    }

    view->setDocument(m_document.get());
    view->setSync(m_sync);
    view->setCurrentDiffFileIndex(m_currentDiffFileIndex);

    m_stackedWidget->setCurrentWidget(view->widget());

    updateDiffEditorSwitcher();
    if (widget())
        widget()->setFocusProxy(view->widget());
}

void DiffEditor::showDiffView(IDiffView *view)
{
    if (currentView() == view)
        return;

    if (currentView()) // during initialization
        currentView()->setDocument(nullptr);

    QTC_ASSERT(view, return);
    setupView(view);
}

class DiffEditorFactory : public Core::IEditorFactory
{
public:
    DiffEditorFactory()
    {
        setId(Constants::DIFF_EDITOR_ID);
        setDisplayName(Tr::tr("Diff Editor"));
        addMimeType(Constants::DIFF_EDITOR_MIMETYPE);
        setEditorCreator([] { return new DiffEditor(new DiffEditorDocument); });
    }
};

void setupDiffEditorFactory()
{
    static DiffEditorFactory theDiffEditorFactory;
}

} // DiffEditor::Internal

#include "diffeditor.moc"
