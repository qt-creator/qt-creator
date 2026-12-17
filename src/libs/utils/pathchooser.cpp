// Copyright (C) 2016 The Qt Company Ltd.
// SPDX-License-Identifier: LicenseRef-Qt-Commercial OR GPL-3.0-only WITH Qt-GPL-exception-1.0

#include "pathchooser.h"

#include "async.h"
#include "commandline.h"
#include "datafromprocess.h"
#include "environment.h"
#include "fileutils.h"
#include "guard.h"
#include "hostosinfo.h"
#include "macroexpander.h"
#include "qtcprocess.h"
#include "qtcassert.h"
#include "tooltip/tooltip.h"
#include "utilstr.h"
#include "widgets.h"

#include <QFileDialog>
#include <QGuiApplication>
#include <QHBoxLayout>
#include <QHelpEvent>
#include <QMenu>
#include <QPointer>
#include <QPushButton>
#include <QRegularExpression>
#include <QStandardPaths>

QString findMacOSAppByBundleId(const QString &appName);

/*!
    \class Utils::PathChooser
    \inmodule QtCreator

    \brief The PathChooser class is a control that lets the user choose a path.
    The control consist of a QLineEdit and a "Browse" button, and is optionally
    able to perform variable substitution.

    This class has some validation logic for embedding into QWizardPage.
*/

/*!
    \enum Utils::PathChooserKind
    \inmodule QtCreator

    The Kind enum describes the kind of path a PathChooser considers valid.

    \value ExistingDirectory An existing directory
    \value Directory A directory that does not need to exist
    \value File An existing file
    \value SaveFile A file that does not need to exist
    \value ExistingCommand An executable file that must exist at the time of selection
    \value Command An executable file that may or may not exist at the time of selection (e.g. result of a build)
    \value Any No restriction on the selected path

    \sa setExpectedKind(), expectedKind()
*/

namespace Utils {

static FilePath appBundleExpandedPath(const FilePath &path)
{
    if (path.osType() == OsTypeMac && path.endsWith(".app")) {
        // possibly expand to Foo.app/Contents/MacOS/Foo
        if (path.isDir()) {
            const FilePath exePath = path / "Contents/MacOS" / path.completeBaseName();
            if (exePath.exists())
                return exePath;
        }
    }
    return path;
}

// ------------------ BinaryVersionToolTipEventFilter
// Event filter to be installed on a lineedit used for entering
// executables, taking the arguments to print the version ('--version').
// On a tooltip event, the version is obtained by running the binary and
// setting its stdout as tooltip.

class BinaryVersionToolTipEventFilter : public QObject
{
public:
    explicit BinaryVersionToolTipEventFilter(QLineEdit *le);

    bool eventFilter(QObject *, QEvent *) override;

    QStringList arguments() const { return m_arguments; }
    void setArguments(const QStringList &arguments) { m_arguments = arguments; }

private:
    // Extension point for concatenating existing tooltips.
    virtual QString defaultToolTip() const  { return QString(); }

    QStringList m_arguments;
};

BinaryVersionToolTipEventFilter::BinaryVersionToolTipEventFilter(QLineEdit *le) :
    QObject(le)
{
    le->installEventFilter(this);
}

bool BinaryVersionToolTipEventFilter::eventFilter(QObject *o, QEvent *e)
{
    if (e->type() != QEvent::ToolTip)
        return false;
    auto le = qobject_cast<QLineEdit *>(o);
    QTC_ASSERT(le, return false);

    const QString binary = le->text();
    DataFromProcess<QString>::Parameters params(
        CommandLine(FilePath::fromUserInput(binary), m_arguments),
        [](const QString &output, const QString &) { return output; });
    params.callback = [binary, self = QPointer(this),
                       le = QPointer(le)](const std::optional<QString> &version) {
        if (!self || !le)
            return;
        if (!version || version->isEmpty())
            return;
        if (binary != le->text())
            return;

        // Concatenate tooltips.
        QString tooltip = "<html><head/><body>";
        const QString defaultValue = self->defaultToolTip();
        if (!defaultValue.isEmpty()) {
            tooltip += "<p>";
            tooltip += defaultValue;
            tooltip += "</p>";
        }
        tooltip += "<pre>";
        tooltip += *version;
        tooltip += "</pre><body></html>";
        le->setToolTip(tooltip);
        if (QRect(le->mapToGlobal(QPoint(0, 0)), le->size()).contains(QCursor::pos())) {
            QCoreApplication::postEvent(le,
                                        new QHelpEvent(QEvent::ToolTip,
                                                       le->mapFromGlobal(QCursor::pos()),
                                                       QCursor::pos()));
        }
    };
    DataFromProcess<QString>::provideData(params);

    return false;
}

// Extends BinaryVersionToolTipEventFilter to prepend the existing pathchooser
// tooltip to display the full path.
class PathChooserBinaryVersionToolTipEventFilter : public BinaryVersionToolTipEventFilter
{
public:
    explicit PathChooserBinaryVersionToolTipEventFilter(PathChooser *pe) :
        BinaryVersionToolTipEventFilter(pe->lineEdit()), m_pathChooser(pe) {}

private:
    QString defaultToolTip() const override { return m_pathChooser->errorMessage(); }

    const PathChooser *m_pathChooser = nullptr;
};

class ExpandedValueEventFilter : public QObject
{
public:
    ExpandedValueEventFilter(PathChooser *p) : QObject(p)
    {
        p->lineEdit()->installEventFilter(this);
    }

private:
    bool eventFilter(QObject *o, QEvent *e) override
    {
        const auto p = qobject_cast<PathChooser *>(parent());
        if (e->type() == QEvent::ToolTip && p->lineEdit()->toolTip().isEmpty()) {
            const FilePath fp = p->filePath();
            if (fp != p->unexpandedFilePath())
                ToolTip::show(static_cast<QHelpEvent *>(e)->globalPos(), fp.toUserOutput());
            return true;
        }
        return QObject::eventFilter(o, e);
    }
};

// ------------------ PathChooserPrivate

class PathChooserPrivate
{
public:
    PathChooserPrivate();

    FilePath expandedPath(const FilePath &path) const;

    QString defaultSuffix() const;

    QHBoxLayout *m_hLayout = nullptr;
    FancyLineEdit m_lineEdit;

    PathChooserKind m_acceptingKind = PathChooserKind::ExistingDirectory;
    QString m_dialogTitleOverride;
    QString m_dialogFilter;
    FilePath m_initialBrowsePathOverride;
    FilePath m_defaultValue;
    Lazy<FilePath> m_baseDirectory;
    Environment m_environment;
    BinaryVersionToolTipEventFilter *m_binaryVersionToolTipEventFilter = nullptr;
    QList<QAbstractButton *> m_buttons;
    const MacroExpander *m_macroExpander = globalMacroExpander();
    std::function<void()> m_openTerminal;
    bool m_allowPathFromDevice = false;

    OptionPushButton m_browseButton;
    QMenu m_contextMenu{&m_browseButton}; // Declared after its parent: dies first.
    QPushButton *m_alternativesButton = nullptr;
    Guard m_callGuard;
};

PathChooserPrivate::PathChooserPrivate()
    : m_hLayout(new QHBoxLayout)
{
}

FilePath PathChooserPrivate::expandedPath(const FilePath &input) const
{
    return PathChooser::expandPath(
        input, m_macroExpander, m_baseDirectory.value(), m_environment, m_acceptingKind);
}

static bool lacksSuffix(const FilePath &filePath)
{
    return !filePath.fileName().isEmpty() && filePath.suffix().isEmpty();
}

// The "*.ext" patterns of one file dialog filter like "Foo (*.a *.b)", as
// ".a", ".b", or of a bare "*.a *.b". Empty for "All Files (*)", "All Files (*.*)" or a literal name
// like "Doxyfile".
static QStringList suffixesFromFilter(const QString &filter)
{
    static const QRegularExpression regExp("^.*\\((.*)\\)$");
    const QString trimmed = filter.trimmed();
    const QRegularExpressionMatch match = regExp.match(trimmed);
    QStringList suffixes;
    const QStringList patterns = (match.hasMatch() ? match.captured(1) : trimmed)
                                     .split(' ', Qt::SkipEmptyParts);
    for (const QString &pattern : patterns) {
        if (pattern.startsWith("*.") && pattern.size() > 2
            && !pattern.mid(2).contains(QRegularExpression("[*?\\[]"))) {
            suffixes.append(pattern.mid(1));
        }
    }
    return suffixes;
}

QString PathChooserPrivate::defaultSuffix() const
{
    if (m_acceptingKind != PathChooserKind::SaveFile || m_dialogFilter.contains(";;"))
        return {};
    const QStringList suffixes = suffixesFromFilter(m_dialogFilter);
    return suffixes.size() == 1 ? suffixes.first() : QString();
}

PathChooser::PathChooser(QWidget *parent) :
    QWidget(parent),
    d(new PathChooserPrivate)
{
    new ExpandedValueEventFilter(this);

    d->m_hLayout->setContentsMargins(0, 0, 0, 0);

    d->m_lineEdit.setContextMenuPolicy(Qt::CustomContextMenu);

    connect(&d->m_lineEdit,
            &FancyLineEdit::customContextMenuRequested,
            this,
            &PathChooser::contextMenuRequested);
    connect(&d->m_lineEdit, &FancyLineEdit::validReturnPressed, this, &PathChooser::returnPressed);
    connect(&d->m_lineEdit, &QLineEdit::textChanged, this, &PathChooser::rawPathChanged);
    connect(&d->m_lineEdit, &FancyLineEdit::validChanged, this, &PathChooser::validChanged);
    connect(&d->m_lineEdit, &QLineEdit::editingFinished, this, [this] {
        const QString suffix = d->defaultSuffix();
        const QString text = d->m_lineEdit.text().trimmed();
        const bool endsInName = !text.isEmpty() && !text.endsWith('/') && !text.endsWith('\\')
                                && !text.endsWith('.');
        if (!suffix.isEmpty() && endsInName
            && lacksSuffix(d->expandedPath(FilePath::fromUserInput(text)))) {
            setFilePath(FilePath::fromUserInput(text + suffix));
        }
        emit editingFinished();
    });
    connect(&d->m_lineEdit, &QLineEdit::textChanged, this, &PathChooser::textChanged);

    d->m_lineEdit.setMinimumWidth(120);
    d->m_hLayout->addWidget(&d->m_lineEdit);
    d->m_hLayout->setSizeConstraint(QLayout::SetMinimumSize);

    d->m_browseButton.setText(browseButtonLabel());
    connect(&d->m_browseButton, &OptionPushButton::clicked, this, [this] { slotBrowse(false); });

    d->m_contextMenu.addAction(Tr::tr("Local"), this, [this] { slotBrowse(false); });
    d->m_contextMenu.addAction(Tr::tr("Remote"), this, [this] { slotBrowse(true); });

    insertButton(d->m_buttons.count(), &d->m_browseButton);

    setLayout(d->m_hLayout);
    setFocusProxy(&d->m_lineEdit);
    setFocusPolicy(d->m_lineEdit.focusPolicy());

    d->m_lineEdit.setValidationFunction(defaultValidationFunction());
}

PathChooser::~PathChooser()
{
    // The line edit outlives nothing - it dies with d below - but clearing the
    // focus is done while it is still alive, on purpose, and that makes it emit.
    // Every signal of this class is relayed from it, so drop its receivers first.
    d->m_lineEdit.disconnect(this);

    // Clear focus now while d is still valid. Without this, ~QWidget() would emit
    // focusChanged, which propagates via ProjectTree and BuildConfiguration into
    // EnvironmentAspect::environmentChanged and reaches setEnvironment() after d is freed.
    clearFocus();

    delete d;
}

void PathChooser::addButton(const QString &text, QObject *context, const std::function<void ()> &callback)
{
    insertButton(d->m_buttons.count(), text, context, callback);
}

void PathChooser::insertButton(int index, QAbstractButton *button)
{
    d->m_hLayout->insertWidget(index + 1 /*line edit*/, button);
    d->m_buttons.insert(index, button);
}

void PathChooser::insertButton(int index, const QString &text, QObject *context, const std::function<void ()> &callback)
{
    auto button = new QPushButton;
    button->setText(text);
    connect(button, &QAbstractButton::clicked, context, callback);
    insertButton(index, button);
}

QString PathChooser::browseButtonLabel()
{
    return HostOsInfo::isMacHost() ? Tr::tr("Choose...") : Tr::tr("Browse...");
}

QAbstractButton *PathChooser::buttonAtIndex(int index) const
{
    return d->m_buttons.at(index);
}

void PathChooser::setBaseDirectory(const Lazy<FilePath> &base)
{
    const bool sameValue = d->m_baseDirectory.value() == base.value();
    d->m_baseDirectory = base;
    if (!sameValue)
        triggerChanged();
}

FilePath PathChooser::baseDirectory() const
{
    return d->m_baseDirectory.value();
}

void PathChooser::setEnvironment(const Environment &env)
{
    QString oldExpand = filePath().toUrlishString();
    d->m_environment = env;
    if (filePath().toUrlishString() != oldExpand) {
        triggerChanged();
        emit rawPathChanged();
    }
}

FilePath PathChooser::unexpandedFilePath() const
{
    const QString text = d->m_lineEdit.text().trimmed();
    if (text.isEmpty() && !d->m_defaultValue.isEmpty())
        return d->m_defaultValue;
    return FilePath::fromUserInput(text);
}

FilePath PathChooser::expandPath(
    const FilePath &input,
    const MacroExpander *macroExpander,
    const FilePath &baseDirectory,
    const Environment &environment,
    PathChooserKind expectedKind)
{
    if (input.isEmpty())
        return {};

    FilePath path = input;

    // A path that is still being typed may name no device yet.
    const Environment env = environment.appliedToEnvironment(
        path.deviceEnvironmentWithError().value_or(Environment()));
    path = env.expandVariables(path);

    if (macroExpander)
        path = macroExpander->expand(path);

    if (path.isEmpty())
        return path;

    if (path.isAbsolutePath())
        return path;

    switch (expectedKind) {
    case PathChooserKind::Command:
    case PathChooserKind::ExistingCommand: {
        const FilePath expanded = path.searchInDirectories(env.mappedPath(path) << baseDirectory);

        if constexpr (HostOsInfo::isMacHost()) {
            if (expanded.isEmpty() && path.isLocal()) {
                const QString appPath = findMacOSAppByBundleId(path.path());
                if (!appPath.isEmpty())
                    return appBundleExpandedPath(FilePath::fromString(appPath));
            }
        }
        return expanded.isEmpty() ? path : expanded;
    }
    case PathChooserKind::Any:
        break;
    case PathChooserKind::Directory:
    case PathChooserKind::ExistingDirectory:
    case PathChooserKind::File:
    case PathChooserKind::SaveFile:
        if (!baseDirectory.isEmpty()) {
            FilePath fp = baseDirectory.resolvePath(path.path()).absoluteFilePath();
            // FIXME bad hotfix for manually editing PathChooser (invalid paths, jumping cursor)
            // examples: have an absolute path and try to change the device letter by typing the new
            // letter and removing the original afterwards ends up in
            // D:\\dev\\project\\cD:\\dev\\build-project (before trying to remove the original)
            // as 'cD:\\dev\\build-project' is considered is handled as being relative
            // input = "cD:\\dev\build-project"; // prepended 'c' to change the device letter
            // m_baseDirectory = "D:\\dev\\project"
            if (fp.isLocal() && HostOsInfo::isWindowsHost() && fp.toUrlishString().count(':') > 1)
                return path;
            return fp;
        }
        break;
    }
    return path;
}

FilePath PathChooser::filePath() const
{
    return d->expandedPath(unexpandedFilePath());
}

FilePath PathChooser::absoluteFilePath() const
{
    return d->m_baseDirectory.value().resolvePath(filePath());
}

void PathChooser::setPath(const QString &path)
{
    QTC_ASSERT(!d->m_callGuard.isLocked(), return);
    GuardLocker locker(d->m_callGuard);
    d->m_lineEdit.setTextKeepingActiveCursor(QDir::toNativeSeparators(path));
}

void PathChooser::setFilePath(const FilePath &fn)
{
    QTC_ASSERT(!d->m_callGuard.isLocked(), return);
    GuardLocker locker(d->m_callGuard);
    d->m_lineEdit.setTextKeepingActiveCursor(fn.toUserOutput());
}

QString PathChooser::path() const
{
    return filePath().toUrlishString();
}

bool PathChooser::isReadOnly() const
{
    return d->m_lineEdit.isReadOnly();
}

void PathChooser::setReadOnly(bool b)
{
    d->m_lineEdit.setReadOnly(b);
    d->m_lineEdit.setFrame(!b);
    const auto buttons = d->m_buttons;
    for (QAbstractButton *button : buttons)
        button->setVisible(!b);
}

void PathChooser::slotBrowse(bool remote)
{
    emit beforeBrowsing();

    FilePath predefined = filePath();

    if (!predefined.isEmpty() && !predefined.isDir()) {
        const FilePath parent = predefined.parentDir();
        // parentDir() appends "/.." to a path it cannot resolve, such as one
        // with an unexpanded macro.
        predefined = parent.endsWith("/..") ? FilePath() : parent;
    }

    if ((predefined.isEmpty() || !predefined.isDir()) && !d->m_initialBrowsePathOverride.isEmpty()) {
        predefined = d->m_initialBrowsePathOverride;
        if (!predefined.isDir())
            predefined.clear();
    }

    if (predefined.isEmpty())
        predefined = d->m_baseDirectory.value();

    remote = remote || !filePath().isLocal();

    QPointer<QWidget> guard = this;
    // Prompt for a file/dir
    FilePath newPath;
    switch (d->m_acceptingKind) {
    case PathChooserKind::Directory:
    case PathChooserKind::ExistingDirectory:
        newPath = FileUtils::getExistingDirectory(makeDialogTitle(Tr::tr("Choose Directory")),
                                                  predefined,
                                                  {},
                                                  d->m_allowPathFromDevice,
                                                  remote);
        break;
    case PathChooserKind::ExistingCommand:
    case PathChooserKind::Command:
        newPath = FileUtils::getOpenFilePath(makeDialogTitle(Tr::tr("Choose Executable")),
                                             predefined,
                                             d->m_dialogFilter,
                                             nullptr,
                                             {},
                                             d->m_allowPathFromDevice,
                                             remote);
        newPath = appBundleExpandedPath(newPath);
        break;
    case PathChooserKind::File: // fall through
        newPath = FileUtils::getOpenFilePath(makeDialogTitle(Tr::tr("Choose File")),
                                             predefined,
                                             d->m_dialogFilter,
                                             nullptr,
                                             {},
                                             d->m_allowPathFromDevice,
                                             remote);
        newPath = appBundleExpandedPath(newPath);
        break;
    case PathChooserKind::SaveFile: {
        QString selectedFilter;
        newPath = FileUtils::getSaveFilePath(makeDialogTitle(Tr::tr("Choose File")),
                                             predefined,
                                             d->m_dialogFilter,
                                             &selectedFilter,
                                             {},
                                             remote);
        const QStringList suffixes = suffixesFromFilter(selectedFilter);
        if (!suffixes.isEmpty() && lacksSuffix(newPath))
            newPath = newPath.stringAppended(suffixes.first());
        break;
    }
    case PathChooserKind::Any: {
        newPath = FileUtils::getOpenFilePath(makeDialogTitle(Tr::tr("Choose File")),
                                             predefined,
                                             d->m_dialogFilter,
                                             nullptr,
                                             {},
                                             d->m_allowPathFromDevice,
                                             remote);
        break;
    }
    default:
        break;
    }

    // TODO The get* methods above run event loops which might lead to side effects,
    // and these side effects might lead to deletion of the chooser or something in the hierachy
    // (we got reports on Sentry indicating a crash with window()->raise() here).
    // It would be even better to not use the blocking dialog functions above and use a guarded
    // continuation instead, but for now do a sanity check.
    QTC_ASSERT(guard && window(), return);

    // work around QTBUG-61004 / QTCREATORBUG-22906
    window()->raise();
    window()->activateWindow();

    // Delete trailing slashes unless it is "/" only.
    if (!newPath.isEmpty()) {
        if (newPath.endsWith("/") && newPath.path().size() > 1)
            newPath = newPath.withNewPath(newPath.path().chopped(1));
        setFilePath(newPath);
        emit d->m_lineEdit.textEdited(newPath.path());
    }

    emit browsingFinished();
    triggerChanged();
}

static PathChooser::AboutToShowContextMenuHandler s_aboutToShowContextMenuHandler;

void PathChooser::contextMenuRequested(const QPoint &pos)
{
    if (QMenu *menu = d->m_lineEdit.createStandardContextMenu()) {
        menu->setAttribute(Qt::WA_DeleteOnClose);

        if (s_aboutToShowContextMenuHandler)
            s_aboutToShowContextMenuHandler(this, menu);

        menu->popup(d->m_lineEdit.mapToGlobal(pos));
    }
}

bool PathChooser::isValid() const
{
    return d->m_lineEdit.isValid();
}

QString PathChooser::errorMessage() const
{
    return d->m_lineEdit.errorMessage();
}

void PathChooser::triggerChanged()
{
    d->m_lineEdit.validate();
}

void PathChooser::setAboutToShowContextMenuHandler(PathChooser::AboutToShowContextMenuHandler handler)
{
    s_aboutToShowContextMenuHandler = handler;
}

void PathChooser::setOpenTerminalHandler(const std::function<void ()> &openTerminal)
{
    d->m_openTerminal = openTerminal;
}

std::function<void()> PathChooser::openTerminalHandler() const
{
    return d->m_openTerminal;
}

void PathChooser::setDefaultValue(const FilePath &defaultValue)
{
    d->m_defaultValue = defaultValue;
    d->m_lineEdit.setPlaceholderText(defaultValue.toUserOutput());
    d->m_lineEdit.validate();
}

void PathChooser::setPlaceholderText(const QString &placeholderText)
{
    d->m_lineEdit.setPlaceholderText(placeholderText);
}

void PathChooser::setToolTip(const QString &toolTip)
{
    d->m_lineEdit.setToolTip(toolTip);
}

static FancyLineEdit::AsyncValidationResult validatePath(FilePath filePath, PathChooserKind kind)
{
    if (filePath.isEmpty())
        return ResultError(Tr::tr("The path must not be empty."));

    // Check if existing
    switch (kind) {
    case PathChooserKind::ExistingDirectory:
        if (!filePath.exists()) {
            return ResultError(
                Tr::tr("The path \"%1\" does not exist.").arg(filePath.toUserOutput()));
        }
        if (!filePath.isDir()) {
            return ResultError(
                Tr::tr("The path \"%1\" is not a directory.").arg(filePath.toUserOutput()));
        }
        break;
    case PathChooserKind::File:
        if (!filePath.exists()) {
            return ResultError(
                Tr::tr("The path \"%1\" does not exist.").arg(filePath.toUserOutput()));
        }
        if (!filePath.isFile()) {
            return ResultError(
                Tr::tr("The path \"%1\" is not a file.").arg(filePath.toUserOutput()));
        }
        break;
    case PathChooserKind::SaveFile:
        if (!filePath.parentDir().exists()) {
            return ResultError(
                Tr::tr("The directory \"%1\" does not exist.").arg(filePath.toUserOutput()));
        }
        if (filePath.exists() && filePath.isDir()) {
            return ResultError(
                Tr::tr("The path \"%1\" is not a file.").arg(filePath.toUserOutput()));
        }
        break;
    case PathChooserKind::ExistingCommand:
        if (!filePath.exists()) {
            return ResultError(
                Tr::tr("The path \"%1\" does not exist.").arg(filePath.toUserOutput()));
        }
        if (!filePath.isExecutableFile()) {
            return ResultError(
                Tr::tr("The path \"%1\" is not an executable file.").arg(filePath.toUserOutput()));
        }
        break;
    case PathChooserKind::Directory:
        if (filePath.exists() && !filePath.isDir()) {
            return ResultError(
                Tr::tr("The path \"%1\" is not a directory.").arg(filePath.toUserOutput()));
        }
        if (filePath.osType() == OsTypeWindows && !filePath.startsWithDriveLetter()
            && filePath.scheme() != u"unc"
            && !filePath.path().startsWith("\\\\") && !filePath.path().startsWith("//")) {
            return ResultError(Tr::tr("Invalid path \"%1\".").arg(filePath.toUserOutput()));
        }
        break;
    case PathChooserKind::Command:
        if (filePath.exists() && !filePath.isExecutableFile()) {
            return ResultError(Tr::tr("Cannot execute \"%1\".").arg(filePath.toUserOutput()));
        }
        break;

    default:
        ;
    }

    return filePath.toUserOutput();
}

FancyLineEdit::AsyncValidationFunction PathChooser::defaultValidationFunction() const
{
    return [this](const QString &text) {
        const FilePath expanded = d->expandedPath(FilePath::fromUserInput(text));
        const QString suffix = d->defaultSuffix();
        if (!suffix.isEmpty() && lacksSuffix(expanded)) {
            return QtFuture::makeReadyValueFuture(Result<QString>(ResultError(
                Tr::tr("The file name \"%1\" lacks the extension \"%2\".")
                    .arg(expanded.fileName(), suffix))));
        }
        return validateExpandedPath(text, expanded, d->m_acceptingKind);
    };
}

/*!
    Validates \a text, which a path chooser expanded to \a expandedPath, the
    way the default validation function of a path chooser expecting
    \a expectedKind does.
*/
FancyLineEdit::AsyncValidationFuture PathChooser::validateExpandedPath(
    const QString &text, const FilePath &expandedPath, PathChooserKind expectedKind)
{
    if (text.isEmpty()) {
        return QtFuture::makeReadyValueFuture(
            (Utils::Result<QString>(ResultError(Tr::tr("The path must not be empty.")))));
    }

    if (expandedPath.isEmpty()) {
        return QtFuture::makeReadyValueFuture((Utils::Result<QString>(
            ResultError(Tr::tr("The path \"%1\" expanded to an empty string.")
                            .arg(expandedPath.toUserOutput())))));
    }

    return Utils::asyncRun(
        [expandedPath, expectedKind]() -> FancyLineEdit::AsyncValidationResult {
            return validatePath(expandedPath, expectedKind);
        });
}

void PathChooser::setValidationFunction(const FancyLineEdit::ValidationFunction &fn)
{
    d->m_lineEdit.setValidationFunction(fn);
}

QString PathChooser::label()
{
    return Tr::tr("Path:");
}

FilePath PathChooser::homePath()
{
    // Return 'users/<name>/Documents' on Windows, since Windows explorer
    // does not let people actually display the contents of their home
    // directory. Alternatively, create a QtCreator-specific directory?
    if (HostOsInfo::isWindowsHost())
        return FilePath::fromString(QStandardPaths::writableLocation(QStandardPaths::DocumentsLocation));
    return FilePath::fromString(QDir::homePath());
}

/*!
    Sets the kind of path the PathChooser will consider valid to select
    to \a expected.

    \sa Utils::PathChooserKind, expectedKind()
*/

void PathChooser::setExpectedKind(PathChooserKind expected)
{
    if (d->m_acceptingKind == expected)
        return;
    d->m_acceptingKind = expected;
    d->m_lineEdit.validate();
}

/*!
    Returns the kind of path the PathChooser considers valid to select.

    \sa Utils::PathChooserKind, setExpectedKind()
*/

PathChooserKind PathChooser::expectedKind() const
{
    return d->m_acceptingKind;
}

void PathChooser::setPromptDialogTitle(const QString &title)
{
    d->m_dialogTitleOverride = title;
}

QString PathChooser::promptDialogTitle() const
{
    return d->m_dialogTitleOverride;
}

/*!
    Sets the name \a filter of the file dialog that the \uicontrol Browse
    button opens, in the format QFileDialog uses.

    For a chooser of the kind PathChooserKind::SaveFile, a filter that names a
    single extension, such as \c{"UI Files (*.ui)"}, also sets the default
    extension: a file name without any extension does not validate, and the
    extension is appended when editing finishes.
*/
void PathChooser::setPromptDialogFilter(const QString &filter)
{
    d->m_dialogFilter = filter;
    d->m_lineEdit.validate();
}

QString PathChooser::promptDialogFilter() const
{
    return d->m_dialogFilter;
}

void PathChooser::setInitialBrowsePathBackup(const FilePath &path)
{
    d->m_initialBrowsePathOverride = path;
}

QString PathChooser::makeDialogTitle(const QString &title)
{
    if (d->m_dialogTitleOverride.isNull())
        return title;
    else
        return d->m_dialogTitleOverride;
}

FancyLineEdit *PathChooser::lineEdit() const
{
    // HACK: Make it work with HistoryCompleter.
    if (d->m_lineEdit.objectName().isEmpty())
        d->m_lineEdit.setObjectName(objectName() + "LineEdit");
    return &d->m_lineEdit;
}

void PathChooser::installLineEditVersionToolTip(QLineEdit *le, const QStringList &arguments)
{
    auto ef = new BinaryVersionToolTipEventFilter(le);
    ef->setArguments(arguments);
}

void PathChooser::setHistoryCompleter(const Key &historyKey, bool restoreLastItemFromHistory)
{
    d->m_lineEdit.setHistoryCompleter(historyKey, restoreLastItemFromHistory);
}

/*!
    Offers \a candidates in an \uicontrol Alternatives menu.

    A candidate on the device of a remote base directory reads as it does on
    that device, without scheme and host, as the base directory resolves it.
*/
void PathChooser::setValueAlternatives(const FilePaths &candidates)
{
    if (candidates.size() <= 1) {
        delete d->m_alternativesButton;
        d->m_alternativesButton = nullptr;
        return;
    }

    if (!d->m_alternativesButton)
        d->m_alternativesButton = new QPushButton(Tr::tr("Alternatives"), this);

    const FilePath base = baseDirectory();
    auto menu = new QMenu(d->m_alternativesButton);
    for (const FilePath &candidate : candidates) {
        const QString text = !candidate.isLocal() && candidate.isSameDevice(base)
                                 ? candidate.nativePath()
                                 : candidate.toUserOutput();
        QAction *action = menu->addAction(text);
        connect(action, &QAction::triggered, this, [this, text] {
            QTC_ASSERT(!d->m_callGuard.isLocked(), return);
            GuardLocker locker(d->m_callGuard);
            d->m_lineEdit.setTextKeepingActiveCursor(text);
        });
    }
    delete d->m_alternativesButton->menu();
    d->m_alternativesButton->setMenu(menu);

    d->m_hLayout->insertWidget(1, d->m_alternativesButton);
}

void PathChooser::setMacroExpander(const MacroExpander *macroExpander)
{
    d->m_macroExpander = macroExpander;
}

QStringList PathChooser::commandVersionArguments() const
{
    return d->m_binaryVersionToolTipEventFilter ?
           d->m_binaryVersionToolTipEventFilter->arguments() :
           QStringList();
}

void PathChooser::setCommandVersionArguments(const QStringList &arguments)
{
    if (arguments.isEmpty()) {
        if (d->m_binaryVersionToolTipEventFilter) {
            delete d->m_binaryVersionToolTipEventFilter;
            d->m_binaryVersionToolTipEventFilter = nullptr;
        }
    } else {
        if (!d->m_binaryVersionToolTipEventFilter)
            d->m_binaryVersionToolTipEventFilter = new PathChooserBinaryVersionToolTipEventFilter(this);
        d->m_binaryVersionToolTipEventFilter->setArguments(arguments);
    }
}

void PathChooser::setAllowPathFromDevice(bool allow)
{
    d->m_allowPathFromDevice = allow;

    if (allow && FileUtils::hasNativeFileDialog())
        d->m_browseButton.setOptionalMenu(&d->m_contextMenu);
    else
        d->m_browseButton.setOptionalMenu(nullptr);
}

bool PathChooser::allowPathFromDevice() const
{
    return d->m_allowPathFromDevice;
}

} // namespace Utils
