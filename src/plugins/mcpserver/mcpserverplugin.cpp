// Copyright (C) 2025 David M. Cotter
// SPDX-License-Identifier: LicenseRef-Qt-Commercial OR GPL-3.0-only WITH Qt-GPL-exception-1.0

#include "mcpcommands.h"
#include "mcpcommands_test.h"
#include "mcplogcapture.h"
#include "mcpserverconstants.h"
#include "mcpserverinspector.h"
#include "mcpservertr.h"

#include <coreplugin/actionmanager/actionmanager.h>
#include <coreplugin/coreconstants.h>
#include <coreplugin/dialogs/ioptionspage.h>
#include <coreplugin/editormanager/editormanager.h>
#include <coreplugin/icore.h>
#include <coreplugin/mcp/mcpmanager.h>
#include <coreplugin/messagemanager.h>
#include <coreplugin/settingstransfer.h>

#include <extensionsystem/iplugin.h>

#include <mcp/server/toolregistry.h>

#include <texteditor/textdocument.h>

#include <utils/algorithm.h>
#include <utils/aspects.h>
#include <utils/async.h>
#include <utils/guiutils.h>
#include <utils/icon.h>
#include <utils/layoutbuilder.h>
#include <utils/mimeutils.h>
#include <utils/stringutils.h>
#include <utils/stylehelper.h>

#include <projectexplorer/devicesupport/devicemanager.h>

#include <QApplication>
#include <QDialog>
#include <QHeaderView>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLabel>
#include <QLineEdit>
#include <QPainter>
#include <QPushButton>
#include <QRandomGenerator>
#include <QRegularExpression>
#include <QSortFilterProxyModel>
#include <QStandardItemModel>
#include <QStyledItemDelegate>
#include <QTcpServer>
#include <QThread>
#include <QToolTip>
#include <QTreeView>

#include <QtTaskTree/QParallelTaskTreeRunner>

#include <cstdio>
#include <iostream>
#include <string>

using namespace Core;
using namespace QtTaskTree;
using namespace Utils;

// Define logging category for the plugin
static Q_LOGGING_CATEGORY(mcpPlugin, "qtc.mcpserver.plugin", QtInfoMsg)

namespace Mcp::Internal {

class McpServerPlugin;

class ListenAddressAspect : public AspectContainer
{
public:
    ListenAddressAspect(AspectContainer *parent)
        : AspectContainer(parent)
    {
        addressType.setSettingsKey("AddressType");
        addressType.addOption("localhost", Tr::tr("Localhost (127.0.0.1)"));
        addressType.addOption("any", Tr::tr("Any (0.0.0.0)"));
        addressType.addOption("custom", Tr::tr("Custom"));
        addressType.setDefaultValue("localhost");
        addressType.setDisplayStyle(SelectionAspect::DisplayStyle::ComboBox);

        customAddress.setSettingsKey("CustomAddress");
        customAddress.setEnabled(false);
        customAddress.setDefaultValue("127.0.0.1");
        customAddress.setDisplayStyle(StringAspect::DisplayStyle::LineEditDisplay);
        customAddress.setValidationFunction([](const QString &s) -> Result<> {
            QHostAddress addr;
            if (addr.setAddress(s))
                return ResultOk;
            else
                return ResultError(Tr::tr("Invalid IP address."));
        });

        connect(&addressType, &SelectionAspect::volatileValueChanged, this, [this]() {
            customAddress.setEnabled(addressType.volatileValue() == 2);
        });

        connect(this, &BaseAspect::enabledChanged, this, [this]() {
            addressType.setEnabled(this->isEnabled());
            if (!this->isEnabled())
                customAddress.setEnabled(false);
            else
                customAddress.setEnabled(addressType.volatileValue() == 2);
        });

        setLayouter([this]() {
            using namespace Layouting;
            return Row{noMargin, addressType, customAddress};
        });
    }

    QHostAddress hostAddress() const
    {
        if (addressType.stringValue() == "localhost")
            return QHostAddress::LocalHost;
        else if (addressType.stringValue() == "any")
            return QHostAddress::Any;
        else
            return QHostAddress(customAddress.value());
    }

    void readSettings() override
    {
        AspectContainer::readSettings();
        customAddress.setEnabled(addressType.value() == 2);
    }

    SelectionAspect addressType{this};
    StringAspect customAddress{this};
};

// Calls doItemsLayout() deferred whenever the viewport is resized, so row
// heights are computed after the columns have their final widths.
class RelayoutOnViewportResize : public QObject
{
public:
    explicit RelayoutOnViewportResize(QTreeView *view)
        : QObject(view)
        , m_view(view)
    {}

protected:
    bool eventFilter(QObject *, QEvent *e) override
    {
        if (e->type() == QEvent::Resize)
            QMetaObject::invokeMethod(m_view, &QTreeView::doItemsLayout, Qt::QueuedConnection);
        return false;
    }

private:
    QTreeView *m_view;
};

class PaddedItemDelegate : public QStyledItemDelegate
{
public:
    using QStyledItemDelegate::QStyledItemDelegate;

    QSize sizeHint(const QStyleOptionViewItem &option, const QModelIndex &index) const override
    {
        QSize s = QStyledItemDelegate::sizeHint(option, index);
        s.rheight() += 12;
        return s;
    }
};

// Matches a tool against its name, title and description. A group row survives
// the filter as long as one of its tools does, so a match is never hidden
// behind a filtered-out parent.
class ToolFilterProxyModel : public QSortFilterProxyModel
{
public:
    using QSortFilterProxyModel::QSortFilterProxyModel;

protected:
    bool filterAcceptsRow(int sourceRow, const QModelIndex &sourceParent) const override
    {
        const QRegularExpression re = filterRegularExpression();
        if (!re.isValid() || re.pattern().isEmpty())
            return true;

        const QAbstractItemModel *m = sourceModel();
        const QString title = m->index(sourceRow, 1, sourceParent).data().toString();

        if (!sourceParent.isValid()) {
            if (title.contains(re))
                return true;
            const QModelIndex group = m->index(sourceRow, 0, sourceParent);
            for (int row = 0, count = m->rowCount(group); row < count; ++row) {
                if (filterAcceptsRow(row, group))
                    return true;
            }
            return false;
        }

        const QString name = m->index(sourceRow, 0, sourceParent).data(Qt::UserRole).toString();
        const QString desc = m->index(sourceRow, 2, sourceParent).data().toString();
        return name.contains(re) || title.contains(re) || desc.contains(re);
    }
};

class ToolNameDelegate : public QStyledItemDelegate
{
public:
    using QStyledItemDelegate::QStyledItemDelegate;

    QSize sizeHint(const QStyleOptionViewItem &option, const QModelIndex &index) const override
    {
        QSize s = QStyledItemDelegate::sizeHint(option, index);
        const QString name = index.data(Qt::UserRole).toString();
        const QString title = index.data(Qt::DisplayRole).toString();
        if (!name.isEmpty() && name != title)
            s.rheight() += option.fontMetrics.height() + 2;
        s.rheight() += 12;
        return s;
    }

    void paint(QPainter *painter, const QStyleOptionViewItem &option, const QModelIndex &index) const override
    {
        QStyleOptionViewItem opt = option;
        initStyleOption(&opt, index);

        const QString name = index.data(Qt::UserRole).toString();
        const QString title = opt.text;
        const bool showName = !name.isEmpty() && name != title;

        opt.text.clear();
        const QStyle *style = opt.widget ? opt.widget->style() : QApplication::style();
        style->drawControl(QStyle::CE_ItemViewItem, &opt, painter, opt.widget);

        const QRect textRect = style->subElementRect(QStyle::SE_ItemViewItemText, &opt, opt.widget);
        const QRect r = textRect.adjusted(2, 4, -2, -4);

        const QColor baseColor = (opt.state & QStyle::State_Selected)
                                     ? opt.palette.highlightedText().color()
                                     : opt.palette.text().color();

        painter->save();
        painter->setPen(baseColor);

        if (!showName) {
            painter->drawText(r, Qt::AlignVCenter | Qt::AlignLeft, title);
        } else {
            const int lineH = opt.fontMetrics.height();
            const int blockH = lineH * 2 + 2;
            const int top = r.top() + (r.height() - blockH) / 2;

            painter->drawText(QRect(r.left(), top, r.width(), lineH),
                              Qt::AlignLeft, title);

            QColor muted = baseColor;
            muted.setAlphaF(0.55f);
            painter->setPen(muted);
            painter
                ->drawText(QRect(r.left(), top + lineH + 2, r.width(), lineH), Qt::AlignLeft, name);
        }

        painter->restore();
    }
};

// The check states live in the tool aspects; the model only mirrors them. A
// click in the view arrives in setData(), while mirroring a changed aspect uses
// QStandardItem::setCheckState(), which does not pass through setData() - so a
// mirrored state cannot be mistaken for another click.
class ToolTreeModel : public QStandardItemModel
{
    Q_OBJECT

public:
    using QStandardItemModel::QStandardItemModel;

    bool setData(const QModelIndex &index, const QVariant &value, int role) override
    {
        if (index.column() == 0 && role == Qt::CheckStateRole) {
            emit checkStateClicked(index, value.toInt() == Qt::Checked);
            return true;
        }
        return QStandardItemModel::setData(index, value, role);
    }

signals:
    void checkStateClicked(const QModelIndex &index, bool checked);
};

// A tool name leads with the namespace its author chose - "debugger_start",
// "fs_read_text" - and that namespace is the group. The prefixes rejected below
// are bare verbs, so those names declare no namespace and their tools share a
// catch-all group instead.
static QString toolGroup(const QString &toolName)
{
    const qsizetype separator = toolName.indexOf('_');
    if (separator <= 0)
        return {};
    const QStringView prefix = QStringView{toolName}.left(separator);
    if (prefix == u"get" || prefix == u"set" || prefix == u"list" || prefix == u"register"
        || prefix == u"setup")
        return {};
    return prefix.toString();
}

// The ui_* tools click widgets, press keys and read the screen of the running
// instance. That is for driving Qt Creator under test, not for working on a
// project with it, so the group is opt-in.
static bool toolEnabledByDefault(const QString &toolName)
{
    return toolGroup(toolName) != "ui";
}

static QString toolGroupTitle(const QString &group)
{
    if (group.isEmpty())
        return Tr::tr("Other");

    // Only the prefixes that do not read as a title on their own are listed.
    const QHash<QString, QString> titles{
        {"app", Tr::tr("Application")},
        {"cmake", Tr::tr("CMake")},
        {"cpp", Tr::tr("C++")},
        {"device", Tr::tr("Devices")},
        {"fakevim", Tr::tr("FakeVim")},
        {"fs", Tr::tr("File System")},
        {"kit", Tr::tr("Kits")},
        {"lsp", Tr::tr("Language Servers")},
        {"project", Tr::tr("Projects")},
        {"qt", Tr::tr("Qt Versions")},
        {"session", Tr::tr("Sessions")},
        {"test", Tr::tr("Tests")},
        {"ui", Tr::tr("User Interface")},
    };
    const QString title = titles.value(group);
    return title.isEmpty() ? group.at(0).toUpper() + group.mid(1) : title;
}

class ToolEnablerAspect : public AspectContainer
{
public:
    ToolEnablerAspect(AspectContainer *parent)
        : AspectContainer(parent)
    {
        connect(
            &ToolRegistry::instance(),
            &ToolRegistry::toolRegistered,
            this,
            &ToolEnablerAspect::onToolRegistered);
        setLayouter([this]() { return buildLayout(); });
    }

    void apply() override
    {
        AspectContainer::apply();
        for (auto it = m_toolAspects.cbegin(); it != m_toolAspects.cend(); ++it)
            ToolRegistry::enableTool(it.key(), isToolEnabled(it.key(), it.value()->value()));
    }

    // Enables the tools of the given groups for this run only, without
    // changing what is stored.
    void enableGroupsForThisRun(const QStringList &groups)
    {
        m_groupsForThisRun = groups;
        for (auto it = m_toolAspects.cbegin(); it != m_toolAspects.cend(); ++it)
            ToolRegistry::enableTool(it.key(), isToolEnabled(it.key(), it.value()->value()));
    }

private:
    void onToolRegistered()
    {
        for (const Schema::Tool &tool : ToolRegistry::registeredTools()) {
            const QString name = tool.name();
            if (m_toolAspects.contains(name))
                continue;
            auto *aspect = new BoolAspect;
            registerAspect(aspect, true);
            aspect->setSettingsKey(keyFromString(name));
            aspect->setLabelPlacement(BoolAspect::LabelPlacement::Compact);
            aspect->setDefaultValue(toolEnabledByDefault(name));
            const SettingsGroupNester nester({"McpServer", "EnabledTools"});
            aspect->readSettings();
            ToolRegistry::enableTool(name, isToolEnabled(name, aspect->value()));
            m_toolAspects[name] = aspect;
            m_toolMetadata[name] = tool;
        }
    }

    bool isToolEnabled(const QString &toolName, bool stored) const
    {
        return stored || m_groupsForThisRun.contains("all")
               || m_groupsForThisRun.contains(toolGroup(toolName));
    }

    Layouting::Column buildLayout()
    {
        using namespace Layouting;

        QMap<QString, QStringList> toolsByGroup;
        for (const QString &name : Utils::sorted(m_toolAspects.keys()))
            toolsByGroup[toolGroup(name)].append(name);

        // The catch-all group's empty key sorts first in the map, but it belongs
        // after the named groups.
        QStringList groups = toolsByGroup.keys();
        if (groups.removeOne(QString{}))
            groups.append(QString{});

        auto *view = new QTreeView;
        auto *model = new ToolTreeModel(view);
        model->setColumnCount(3);
        model->setHorizontalHeaderLabels({{}, Tr::tr("Name"), Tr::tr("Description")});

        QHash<QString, QStandardItem *> groupCheckItems;
        QHash<QString, QStandardItem *> toolCheckItems;

        for (const QString &group : groups) {
            const QStringList tools = toolsByGroup.value(group);

            auto *groupCheckItem = new QStandardItem;
            groupCheckItem->setCheckable(true);
            groupCheckItem->setEditable(false);
            groupCheckItem->setData(group, Qt::UserRole);
            groupCheckItem->setTextAlignment(Qt::AlignTop | Qt::AlignHCenter);
            groupCheckItem->setToolTip(Tr::tr("Enable or disable every tool in this group."));

            auto *groupNameItem = new QStandardItem(toolGroupTitle(group));
            groupNameItem->setEditable(false);

            auto *groupCountItem = new QStandardItem;
            groupCountItem->setEditable(false);

            model->appendRow({groupCheckItem, groupNameItem, groupCountItem});
            groupCheckItems.insert(group, groupCheckItem);

            for (const QString &name : tools) {
                const Schema::Tool &tool = m_toolMetadata[name];

                auto *checkItem = new QStandardItem;
                checkItem->setCheckable(true);
                checkItem->setEditable(false);
                checkItem->setData(name, Qt::UserRole);
                checkItem->setTextAlignment(Qt::AlignTop | Qt::AlignHCenter);
                checkItem->setToolTip(Tr::tr("Enable or disable this tool for MCP clients."));

                auto *nameItem = new QStandardItem(tool.title().value_or(name));
                nameItem->setEditable(false);
                nameItem->setData(name, Qt::UserRole);

                auto *descItem = new QStandardItem(tool.description().value_or(QString{}));
                descItem->setEditable(false);

                groupCheckItem->appendRow({checkItem, nameItem, descItem});
                toolCheckItems.insert(name, checkItem);
            }
        }

        auto updateGroup = [this, model, toolsByGroup, groupCheckItems](const QString &group) {
            const QStringList tools = toolsByGroup.value(group);
            qsizetype enabled = 0;
            for (const QString &name : tools) {
                if (m_toolAspects.value(name)->volatileValue())
                    ++enabled;
            }
            Qt::CheckState state = Qt::PartiallyChecked;
            if (enabled == 0)
                state = Qt::Unchecked;
            else if (enabled == tools.size())
                state = Qt::Checked;
            QStandardItem *checkItem = groupCheckItems.value(group);
            checkItem->setCheckState(state);
            model->item(checkItem->row(), 2)
                ->setText(Tr::tr("%1 of %2 enabled").arg(enabled).arg(tools.size()));
        };

        for (auto it = toolCheckItems.cbegin(); it != toolCheckItems.cend(); ++it) {
            const QString name = it.key();
            QStandardItem *checkItem = it.value();
            BoolAspect *aspect = m_toolAspects.value(name);
            checkItem->setCheckState(aspect->volatileValue() ? Qt::Checked : Qt::Unchecked);
            QObject::connect(
                aspect,
                &BaseAspect::volatileValueChanged,
                view,
                [aspect, checkItem, name, updateGroup] {
                    checkItem->setCheckState(aspect->volatileValue() ? Qt::Checked : Qt::Unchecked);
                    updateGroup(toolGroup(name));
                });
        }

        for (const QString &group : groups)
            updateGroup(group);

        // The check item of a group row carries its group, that of a tool row
        // its tool, so one handler covers both.
        QObject::connect(
            model,
            &ToolTreeModel::checkStateClicked,
            view,
            [this, toolsByGroup](const QModelIndex &index, bool checked) {
                const QString key = index.data(Qt::UserRole).toString();
                const QStringList tools = index.parent().isValid() ? QStringList{key}
                                                                   : toolsByGroup.value(key);
                for (const QString &name : tools) {
                    if (BoolAspect *aspect = m_toolAspects.value(name))
                        aspect->setVolatileValue(checked);
                }
            });

        auto *proxy = new ToolFilterProxyModel(view);
        proxy->setSourceModel(model);
        proxy->setFilterCaseSensitivity(Qt::CaseInsensitive);

        auto *filterEdit = new QLineEdit;
        filterEdit->setPlaceholderText(Tr::tr("Filter by name or description"));
        filterEdit->setMinimumWidth(250);
        filterEdit->setClearButtonEnabled(true);

        view->setModel(proxy);
        view->setWordWrap(true);
        view->setSelectionBehavior(QAbstractItemView::SelectRows);
        view->setSelectionMode(QAbstractItemView::SingleSelection);
        view->header()->setStretchLastSection(true);
        view->setItemDelegate(new PaddedItemDelegate(view));
        view->setItemDelegateForColumn(1, new ToolNameDelegate(view));
        view->viewport()->installEventFilter(new RelayoutOnViewportResize(view));
        view->setAlternatingRowColors(true);

        // Measure the columns against the tool rows, not just the group titles
        // they would be showing while collapsed.
        view->expandAll();
        view->resizeColumnToContents(0);
        view->resizeColumnToContents(1);
        view->collapseAll();

        // A filter is how a single tool gets found, so its matches are shown
        // expanded. Without one the groups are the point, and stay closed.
        QObject::connect(
            filterEdit,
            &QLineEdit::textChanged,
            proxy,
            [proxy, view](const QString &text) {
                proxy->setFilterFixedString(text);
                if (text.isEmpty())
                    view->collapseAll();
                else
                    view->expandAll();
                QMetaObject::invokeMethod(view, &QTreeView::doItemsLayout, Qt::QueuedConnection);
            });

        const Core::SettingsTransfer transfer{
            this,
            Constants::TOOL_SELECTION_ID,
            Tr::tr("MCP Tool Selection"),
            "mcp-tool-selection"};

        return Column{noMargin, Row{Core::settingsTransferButtons(transfer), st, filterEdit}, view};
    }

    QMap<QString, BoolAspect *> m_toolAspects;
    QMap<QString, Schema::Tool> m_toolMetadata;
    QStringList m_groupsForThisRun;
};

// 128 bits from the system generator, hex encoded so it survives a command line
// and a copy-paste into a client configuration unchanged.
static QString generateAuthToken()
{
    QByteArray raw(16, Qt::Uninitialized);
    QRandomGenerator::system()->fillRange(reinterpret_cast<quint32 *>(raw.data()), 4);
    return QString::fromLatin1(raw.toHex());
}

class McpServerPluginSettings : public AspectContainer
{
public:
    McpServerPluginSettings(McpServerPlugin *plugin);

    // A token passed on the command line wins over the generated one, and
    // applies to the run that passed it and no other.
    void setAuthTokenOverride(const QString &token) { m_authTokenOverride = token.toUtf8(); }

    QByteArray requiredAuthToken() const
    {
        if (!m_authTokenOverride.isEmpty())
            return m_authTokenOverride;
        return requireAuthToken() ? authToken().toUtf8() : QByteArray();
    }

    BoolAspect enabled{this};
    ListenAddressAspect listenAddress{this};
    IntegerAspect port{this};
    BoolAspect enableCors{this};
    BoolAspect requireAuthToken{this};
    StringAspect authToken{this};
    ToolEnablerAspect enabledTools{this};

private:
    QByteArray m_authTokenOverride;
};

class McpServerSettingsPage : public Core::IOptionsPage
{
public:
    McpServerSettingsPage(McpServerPluginSettings *settings)
    {
        setId(Constants::SETTINGS_PAGE_ID);
        setDisplayName("Qt Creator MCP Server");
        setCategory(Core::Constants::SETTINGS_CATEGORY_AI);
        setSettingsProvider([settings] { return settings; });
    }
};

static Layouting::Column instructionsColumn(const QString &ownInstructions)
{
    using namespace Layouting;
    static const auto label = [](const QString &content, Qt::TextFormat format = Qt::PlainText) {
        return Label{
            text(content),
            textFormat(format),
            wordWrap(true),
            textInteractionFlags(Qt::TextSelectableByMouse),
        };
    };

    static const auto givenTo = [](const ToolRegistry::Instructions &instructions) {
        if (!instructions.audience.isEmpty())
            return instructions.audience;
        if (!instructions.onlyWithHeader.isEmpty()) {
            return Tr::tr("Clients that send the \"%1\" header")
                .arg(QString::fromLatin1(instructions.onlyWithHeader));
        }
        return Tr::tr("Every client");
    };

    static const auto leftOut = [](const ToolRegistry::Instructions &instructions) {
        if (instructions.forTools.isEmpty())
            return QString();
        const QString tools = instructions.forTools.join(", ");
        return Utils::allOf(instructions.forTools, &ToolRegistry::isToolEnabled)
                   ? Tr::tr("While one of these tools is disabled: %1").arg(tools)
                   : Tr::tr("Now, because one of these tools is disabled: %1").arg(tools);
    };

    static const auto instruction = [](const ToolRegistry::Instructions &instructions) {
        return LayoutModifier([instructions](Layout *grid) {
            const QString paragraph = "<i>" + instructions.paragraph.toHtmlEscaped() + "</i>";
            const QString omission = leftOut(instructions);
            // clang-format off
            grid->addItems({
                Span(2, hr), br,
                Span(2, label(paragraph, Qt::RichText)), br,
                Tr::tr("Given to:"), label(givenTo(instructions)), br,
                If { !omission.isEmpty() } >> Then { Tr::tr("Left out:"), label(omission), br },
            });
            // clang-format on
        });
    };

    // clang-format off
    return Column {
        Grid {
            columnStretch(1, 1),
            Span(2, label(Tr::tr(
                "The MCP server gives these instructions to the clients that connect to it. "
                "Clients usually pass them on to the AI model."))), br,
            instruction({ownInstructions}),
            Utils::transform(ToolRegistry::allInstructions(), instruction),
        },
        st,
    };
    // clang-format on
}

static void showInstructions(QWidget *parent, const QString &ownInstructions)
{
    auto dialog = new QDialog(parent);
    dialog->setAttribute(Qt::WA_DeleteOnClose);
    dialog->setWindowTitle(Tr::tr("MCP Server Instructions"));
    using namespace Layouting;
    // clang-format off
    Column {
        ScrollArea {
            instructionsColumn(ownInstructions),
        },
        DialogButtonBox {
            dialogButton(QDialogButtonBox::RejectRole, PushButton {
                stdButtonText(QDialogButtonBox::Close),
                onClicked(dialog, [dialog] { dialog->reject(); }),
            }),
        },
    }.attachTo(dialog);
    // clang-format on
    const QFontMetrics metrics = dialog->fontMetrics();
    dialog->resize(metrics.averageCharWidth() * 100, metrics.lineSpacing() * 30);
    dialog->open();
}

void setupResources(QObject *guard, Mcp::Server &server, QParallelTaskTreeRunner *runner);

// Reads newline-delimited JSON-RPC messages from stdin on a dedicated thread
// (stdin has no portable readyRead notifier), handing each line and the final
// EOF to the caller-supplied callbacks. The callbacks are invoked on this
// thread; the caller marshals them to the main thread.
class StdinReader : public QThread
{
public:
    std::function<void(const QByteArray &)> onLine;
    std::function<void()> onEof;

protected:
    void run() final
    {
        std::string line;
        while (std::getline(std::cin, line)) {
            QByteArray message = QByteArray::fromStdString(line);
            if (message.endsWith('\r'))
                message.chop(1);
            if (!message.isEmpty() && onLine)
                onLine(message);
        }
        if (onEof)
            onEof();
    }
};

class McpServerPlugin final : public ExtensionSystem::IPlugin
{
    Q_OBJECT
    Q_PLUGIN_METADATA(IID "org.qt-project.Qt.QtCreatorPlugin" FILE "McpServer.json")

public:
    ~McpServerPlugin() final {}

    Result<> initialize(const QStringList &arguments) final
    {
        ActionBuilder inspectAction(this, "McpServer.Inspector");
        inspectAction.setText(Tr::tr("Inspect MCP Server..."));
        inspectAction.addToContainer(Core::Constants::M_TOOLS_DEBUG);
        inspectAction.addOnTriggered([this] { inspector.show(); });

        LogCapture::instance().install();
        MessageManager::addObserver(this, [](const QString &message) {
            LogCapture::instance().recordMessage("general", "info", message);
        });

        m_server.setInspector(&inspector);
        m_server.setOwnInstructions(
            "File and directory tools accept both local paths and remote device paths in "
            "Qt Creator's urlish form (e.g. ssh://user@host/path, docker://id/path); remote "
            "access is handled transparently, so there is no need for device-specific file "
            "tools. Use file_plain_text/set_file_plain_text for text and "
            "read_file_bytes/write_file_bytes for binary content. The ui_* tools, which "
            "drive Qt Creator's own widgets, are off by default and not listed until "
            "enabled: start Qt Creator with \"-mcp-enable-tools ui\" or turn them on in "
            "the MCP tool selection.");
        settings.readSettings();

        // Allow overriding the listen port from the command line, e.g. for
        // headless or scripted instances: "-mcp-port 46327". This also enables
        // the server so a single switch is enough to bring it up.
        for (int i = 0; i + 1 < arguments.size(); ++i) {
            if (arguments.at(i) != "-mcp-port")
                continue;
            bool ok = false;
            const int p = arguments.at(i + 1).toInt(&ok);
            if (!ok || p < 0 || p > 65535) {
                return ResultError(Tr::tr("Invalid -mcp-port value \"%1\".")
                                       .arg(arguments.at(i + 1)));
            }
            settings.enabled.setValue(true);
            settings.port.setValue(p);
            // A -mcp-port launch is a scripted/headless session with no user to
            // answer modal dialogs; let such dialogs resolve to their defaults
            // instead of blocking (e.g. the settings-restore prompt on open).
            Utils::setDialogsInteractive(false);
        }

        // A caller that starts this instance itself, "-mcp-token <token>", picks
        // the token instead of reading the stored one. Other users of this
        // machine can read a command line, so a token given this way is only as
        // private as the process list.
        for (int i = 0; i + 1 < arguments.size(); ++i) {
            if (arguments.at(i) != "-mcp-token")
                continue;
            const QString token = arguments.at(i + 1);
            if (token.isEmpty())
                return ResultError(Tr::tr("-mcp-token requires a non-empty token."));
            settings.setAuthTokenOverride(token);
        }

        // "-mcp-enable-tools ui,debugger" turns on tool groups that are off by
        // default or by stored settings, "all" every tool, for a scripted
        // instance that should not depend on what is stored.
        for (int i = 0; i + 1 < arguments.size(); ++i) {
            if (arguments.at(i) != "-mcp-enable-tools")
                continue;
            const QStringList groups = arguments.at(i + 1).split(',', Qt::SkipEmptyParts);
            if (groups.isEmpty())
                return ResultError(Tr::tr("-mcp-enable-tools requires a tool group."));
            settings.enabledTools.enableGroupsForThisRun(groups);
        }

        // "-mcp-info-file <path>" tells a caller that started this instance where
        // the server listens, which matters with "-mcp-port 0". The file only
        // appears once the tools are registered, so its existence is the signal
        // that the server can be used. "-" prints the same line to stdout instead.
        const int infoIndex = arguments.indexOf("-mcp-info-file");
        if (infoIndex >= 0) {
            if (infoIndex + 1 >= arguments.size())
                return ResultError(Tr::tr("-mcp-info-file requires a file argument."));
            const QString info = arguments.at(infoIndex + 1);
            if (info == "-") {
                if (arguments.contains("-mcp-stdio"))
                    return ResultError(Tr::tr("\"-mcp-info-file -\" cannot be used with -mcp-stdio."));
                m_infoToStdout = true;
            } else {
                m_infoFile = FilePath::fromUserInput(info);
                m_infoFile.removeFile();
            }
            connect(ICore::instance(), &ICore::coreOpened, this, [this] {
                m_coreOpened = true;
                writeInfoFile();
            });
        }

        // Dump the registered tools to a qdoc fragment and quit, for the doc
        // build to keep the tool list current. Hooked to coreOpened so every
        // plugin has registered its tools first; the server is not needed.
        const int dumpIndex = arguments.indexOf("-mcp-dump-tools");
        if (dumpIndex >= 0) {
            if (dumpIndex + 1 >= arguments.size())
                return ResultError(Tr::tr("-mcp-dump-tools requires a file argument."));
            const QString dumpPath = arguments.at(dumpIndex + 1);
            connect(ICore::instance(), &ICore::coreOpened, this, [dumpPath] {
                const bool written = dumpToolsToQdoc(dumpPath);
                // Exit non-zero when the dump failed: the regenerate target has to
                // fail with it, or a stale committed file passes as up to date.
                QMetaObject::invokeMethod(
                    qApp, [written] { qApp->exit(written ? 0 : 1); }, Qt::QueuedConnection);
            });
            return ResultOk;
        }

        restartServer();

        // Serve over stdin/stdout for MCP clients that spawn the server as a
        // subprocess (the transport most clients default to).
        if (arguments.contains("-mcp-stdio"))
            startStdio();

#ifdef WITH_TESTS
        addTestCreator(createMcpCommandsTest);
#endif

        return ResultOk;
    }

    void extensionsInitialized() final
    {
        // Initialize the server
        McpCommands::registerCommands();
        registerLogTools();
        setupResources(this, m_server, &m_taskRunner);
    }

    ShutdownFlag aboutToShutdown() final
    {
        qDeleteAll(m_server.boundTcpServers());
        if (!m_infoFile.isEmpty())
            m_infoFile.removeFile();
        if (m_stdinReader && m_stdinReader->isRunning()) {
            m_stdinReader->terminate(); // The thread is blocked in getline() on stdin.
            m_stdinReader->wait(200);
        }
        return SynchronousShutdown;
    }

    void restartServer()
    {
        qCDebug(mcpPlugin) << "(Re)-starting MCP server...";
        qDeleteAll(m_server.boundTcpServers());

        const QByteArray token = settings.requiredAuthToken();

        m_server.setCorsEnabled(settings.enableCors());
        m_server.setAuthToken(token);

        McpManager::removeMcpServer(McpManager::BuiltinServerId);

        if (!settings.enabled()) {
            qCInfo(mcpPlugin) << "MCP server is disabled in settings, not starting.";
            m_info = {{"error", "The MCP server is disabled."}};
            writeInfoFile();
            return;
        }

        QTC_ASSERT(!settings.requireAuthToken() || !token.isEmpty(), return);

        QTcpServer *tcpServer = new QTcpServer(this);
        if (!tcpServer->listen(settings.listenAddress.hostAddress(), settings.port())
            || !m_server.bind(tcpServer)) {
            delete tcpServer;
            const QString error = Tr::tr("Failed to start MCP server on \"%1:%2\".")
                                      .arg(settings.listenAddress.hostAddress().toString())
                                      .arg(settings.port());
            MessageManager::writeFlashing(error);
            m_info = {{"error", error}};
            writeInfoFile();
        } else {
            qCInfo(mcpPlugin).noquote()
                << "MCP server started successfully on"
                << QString("%1:%2")
                       .arg(tcpServer->serverAddress().toString())
                       .arg(tcpServer->serverPort());
            // Show startup message in General Messages panel
            MessageManager::writeSilently(
                Tr::tr("The MCP server is listening on \"%1:%2\".")
                    .arg(tcpServer->serverAddress().toString())
                    .arg(tcpServer->serverPort()));

            const auto url = QUrl(QString("http://%1:%2")
                                      .arg(tcpServer->serverAddress().toString())
                                      .arg(tcpServer->serverPort()));

            const QStringList headers = token.isEmpty()
                                            ? QStringList()
                                            : QStringList{"Authorization: Bearer "
                                                          + QString::fromUtf8(token)};

            const auto serverInfo = McpManager::ServerInfo{
                McpManager::BuiltinServerId,
                "Qt Creator builtin",
                McpManager::ConnectionType::Streamable_Http,
                url,
                headers,
                {}};

            QTC_CHECK(McpManager::registerMcpServer(serverInfo));

            m_info = {{"url", url.toString()},
                      {"port", tcpServer->serverPort()},
                      {"pid", QCoreApplication::applicationPid()}};
            if (!token.isEmpty())
                m_info.insert("token", QString::fromUtf8(token));
            writeInfoFile();
        }
    }

    // Written under a temporary name and renamed, so that a caller polling for
    // the file never reads half of it. Owner-only: it carries the token.
    void writeInfoFile()
    {
        if (!m_coreOpened)
            return;
        const QByteArray contents = QJsonDocument(m_info).toJson(QJsonDocument::Compact) + '\n';
        if (m_infoToStdout) {
            std::fwrite(contents.constData(), 1, size_t(contents.size()), stdout);
            std::fflush(stdout);
            return;
        }
        if (m_infoFile.isEmpty())
            return;
        const FilePath temp = m_infoFile.stringAppended(".tmp");
        temp.removeFile();
        if (!temp.writeFileContents({})
            || !temp.setPermissions(QFile::ReadOwner | QFile::WriteOwner)
            || !temp.writeFileContents(contents)) {
            qCWarning(mcpPlugin) << "Cannot write" << temp.toUserOutput();
            return;
        }
        m_infoFile.removeFile();
        if (const Result<> res = temp.renameFile(m_infoFile); !res)
            qCWarning(mcpPlugin) << res.error();
    }

    // Write a qdoc \table of every registered tool (name + description),
    // sorted by name, for inclusion in the documentation.
    static bool dumpToolsToQdoc(const QString &path)
    {
        QList<Schema::Tool> tools = ToolRegistry::registeredTools();
        Utils::sort(tools, [](const Schema::Tool &a, const Schema::Tool &b) {
            return a.name() < b.name();
        });
        // The header and note stay outside the "tools" snippet so they do not
        // render; the page pulls the snippet with "\include ... tools".
        QString out = "// Copyright (C) 2026 The Qt Company Ltd.\n"
                      "// SPDX-License-Identifier: LicenseRef-Qt-Commercial OR "
                      "GFDL-1.3-no-invariants-only\n\n"
                      "// This file is generated by \"qtcreator -mcp-dump-tools\".\n"
                      "// Do not edit. To refresh the snapshot in doc/qtcreator/src/mcp, build\n"
                      "// the regenerate_mcp_tools_doc target and copy its output over it.\n\n"
                      "//! [tools]\n"
                      "\\table\n"
                      "\\header\n"
                      "    \\li Tool\n"
                      "    \\li Description\n";
        const auto qdocText = [](QString s) {
            s.replace('\\', QLatin1String("\\\\")); // qdoc: literal backslash
            s = s.simplified();
            if (s.isEmpty())
                return s;
            // Qt style: spell out Latin abbreviations.
            s.replace(QLatin1String("e.g."), QLatin1String("for example"));
            s.replace(QLatin1String("E.g."), QLatin1String("For example"));
            s.replace(QLatin1String("i.e."), QLatin1String("that is"));
            s.replace(QLatin1String("I.e."), QLatin1String("That is"));
            // Qt style: end a description with a full stop.
            const QChar last = s.at(s.size() - 1);
            if (last != '.' && last != '!' && last != '?')
                s += '.';
            return s;
        };
        // Only names with an underscore are auto-linked: a bare word like
        // "build" is also plain English and would link half the prose.
        QStringList linkNames;
        for (const Schema::Tool &tool : tools) {
            if (tool.name().contains('_'))
                linkNames << tool.name();
        }
        Utils::sort(linkNames, [](const QString &a, const QString &b) {
            return a.size() > b.size(); // longest alternative wins
        });
        const QRegularExpression toolRe("\\b(?:" + linkNames.join('|') + ")\\b");
        // Code to set in \c, matched in one pass so nothing is wrapped twice:
        // a single-quoted space-free token (the source marks code with single
        // quotes; requiring a leading identifier char and no spaces keeps
        // apostrophes in prose like Creator's from matching), a URL like
        // docker://id/path, a C++ qualified name like QMenu::popup, a
        // snake_case name like start_line, or a CamelCase identifier or file
        // name like DeviceManager or CMakeLists.txt.
        const QRegularExpression codeRe(
            "'([A-Za-z0-9_][A-Za-z0-9_.:*=+/-]*)'"
            "|\\b[a-z]+://[\\w@.:/-]*[\\w/]"
            "|\\b\\w+(?:::\\w+)+"
            "|\\b[a-z][a-z0-9]*(?:_[a-z0-9]+)+\\b"
            "|\\b(?=[A-Za-z0-9]*[a-z][A-Z])[A-Za-z][A-Za-z0-9]*(?:\\.[a-z]+\\b)?");
        // Quotes that, after wrapping, merely hug a \c span (or a dotted run of
        // them): the code formatting replaces them.
        const QRegularExpression quotedCodeRe("(['\"])((?:\\\\c \\{[^}]+\\}|\\.)+)\\1");
        const auto wrap = [](const QString &s, const QRegularExpression &re,
                             const std::function<QString(const QRegularExpressionMatch &)> &repl)
                              -> QString {
            QString out;
            qsizetype pos = 0;
            QRegularExpressionMatchIterator it = re.globalMatch(s);
            while (it.hasNext()) {
                const QRegularExpressionMatch m = it.next();
                out += s.mid(pos, m.capturedStart() - pos) + repl(m);
                pos = m.capturedEnd();
            }
            return out + s.mid(pos);
        };
        // Mark up an already-escaped description: \c for single-quoted code, \l
        // to cross-reference other tools by their \target.
        const auto markup = [&](QString s) {
            if (s.isEmpty())
                return s;
            s = wrap(s, codeRe, [&linkNames](const QRegularExpressionMatch &m) -> QString {
                // Group 1 is the quoted token (quotes excluded); when it is
                // empty the whole match is an unquoted qualified name.
                const QString code = m.captured(1).isEmpty() ? m.captured(0) : m.captured(1);
                // A tool name gets its \l below, which cannot sit inside \c.
                if (linkNames.contains(code))
                    return code;
                return "\\c {" + code + "}";
            });
            s.replace(quotedCodeRe, "\\2");
            s = wrap(s, toolRe, [](const QRegularExpressionMatch &m) -> QString {
                const QString name = m.captured();
                return "\\l {mcp-" + name + "}{" + name + "}";
            });
            return s;
        };
        for (const Schema::Tool &tool : std::as_const(tools)) {
            out += "\\row\n";
            out += QString("    \\li \\c {%1}\n").arg(tool.name());
            out += QString("        \\target mcp-%1\n").arg(tool.name());
            out += QString("    \\li %1\n")
                       .arg(markup(qdocText(tool.description().value_or(QString()))));
            const Schema::Tool::InputSchema &schema = tool.inputSchema();
            if (schema.properties() && !schema.properties()->isEmpty()) {
                const QStringList required = schema.required().value_or(QStringList());
                const QMap<QString, QJsonObject> &props = *schema.properties();
                out += "        \\list\n";
                for (auto it = props.constBegin(); it != props.constEnd(); ++it) {
                    QStringList notes;
                    const QString type = it.value().value("type").toString();
                    if (!type.isEmpty())
                        notes << type;
                    if (required.contains(it.key()))
                        notes << "required";
                    QString line = QString("            \\li \\c {%1}").arg(it.key());
                    if (!notes.isEmpty())
                        line += QString(" (%1)").arg(notes.join(", "));
                    const QString desc = markup(qdocText(it.value().value("description").toString()));
                    if (!desc.isEmpty())
                        line += " - " + desc;
                    out += line + '\n';
                }
                out += "        \\endlist\n";
            }
        }
        out += "\\endtable\n";
        out += "//! [tools]\n";
        const Result<qint64> result
            = Utils::FilePath::fromUserInput(path).writeFileContents(out.toUtf8());
        if (!result) {
            qWarning() << "mcp-dump-tools: cannot write" << path << ":" << result.error();
            return false;
        }
        return true;
    }

    void startStdio()
    {
        const Result<std::function<void(QByteArray)>> input
            = m_server.bindIO([](const QByteArray &message) {
                  // MCP stdio framing: one JSON-RPC message per line on stdout.
                  std::fwrite(message.constData(), 1, size_t(message.size()), stdout);
                  std::fputc('\n', stdout);
                  std::fflush(stdout);
              });
        if (!input) {
            qCWarning(mcpPlugin) << "MCP stdio: bindIO failed:" << input.error();
            return;
        }
        m_stdioInput = *input;

        m_stdinReader = std::make_unique<StdinReader>();
        m_stdinReader->onLine = [this](const QByteArray &message) {
            QMetaObject::invokeMethod(
                this,
                [this, message] {
                    if (m_stdioInput)
                        m_stdioInput(message);
                },
                Qt::QueuedConnection);
        };
        m_stdinReader->onEof = [this] {
            QMetaObject::invokeMethod(
                this, [] { QCoreApplication::quit(); }, Qt::QueuedConnection);
        };
        m_stdinReader->start();
        qCInfo(mcpPlugin) << "MCP server serving over stdio.";
    }

    bool isServerRunning() const { return !m_server.boundTcpServers().isEmpty(); }
    QString ownInstructions() const { return m_server.ownInstructions(); }
    QString listenAddresses() const
    {
        return (Utils::transform<QStringList>(
                    m_server.boundTcpServers(),
                    [](QTcpServer *s) {
                        if (s->serverAddress() == QHostAddress::Any)
                            return QString("[*:%1](%1)").arg(s->serverPort());
                        else if (s->serverAddress() == QHostAddress::LocalHost)
                            return QString("[127.0.0.1:%1](127.0.0.1:%1)").arg(s->serverPort());
                        return QString("[%1:%2](%1:%2)")
                            .arg(s->serverAddress().toString())
                            .arg(s->serverPort());
                    }).join(", "));
    }

private:
    QParallelTaskTreeRunner m_taskRunner;

    Mcp::AutoRegisteringServer m_server{
        Mcp::Schema::Implementation()
            .name("qt-creator-mcp-server")
            .title("Qt Creator MCP Server")
            .description(
                "MCP server for Qt Creator to allow external tools to interact with the IDE.")
            .version(QCoreApplication::applicationVersion())};

    std::unique_ptr<StdinReader> m_stdinReader;
    std::function<void(QByteArray)> m_stdioInput;

    FilePath m_infoFile;
    bool m_infoToStdout = false;
    QJsonObject m_info;
    bool m_coreOpened = false;

    McpServerPluginSettings settings{this};
    McpServerSettingsPage settingsPage{&settings};

    McpInspector inspector;
};

McpServerPluginSettings::McpServerPluginSettings(McpServerPlugin *plugin)
{
    setAutoApply(false);

    setSettingsGroup("McpServer");

    enabled.setSettingsKey("Enabled");
    enabled.setLabel(Tr::tr("Enable MCP Server"));
    enabled.setDefaultValue(true);

    listenAddress.setSettingsGroup("Listen");
    listenAddress.setEnabler(&enabled);
    listenAddress.setToolTip(
        Tr::tr("The address the MCP Server should listen on for incoming connections."));

    port.setSettingsKey("Port");
    port.setLabel(Tr::tr("Port:"));
    port.setDefaultValue(0);
    port.setSpecialValueText(Tr::tr("Automatic"));
    port.setRange(0, 65535);
    port.setToolTip(
        Tr::tr("The port for the MCP Server to listen on. Leave on 0 to auto-select a free port."));
    port.setEnabler(&enabled);

    enableCors.setSettingsKey("EnableCors");
    enableCors.setEnabler(&enabled);
    enableCors.setLabel(Tr::tr("Enable Cross Origin access:"));
    enableCors.setToolTip(
        Tr::tr(
            "Enable Cross-Origin Resource Sharing (CORS) for the MCP Server. "
            "This is necessary if you want to connect to the server from a web application."));
    enableCors.setDefaultValue(false);

    requireAuthToken.setSettingsKey("RequireAuthToken");
    requireAuthToken.setEnabler(&enabled);
    requireAuthToken.setLabel(Tr::tr("Require an authentication token:"));
    requireAuthToken.setToolTip(
        Tr::tr(
            "Serve only requests that carry the token below in an Authorization header. "
            "Clients that Qt Creator configures itself are given the token; other clients "
            "need it copied into their own configuration."));
    requireAuthToken.setDefaultValue(true);

    authToken.setEnabler(&requireAuthToken);
    authToken.setDisplayStyle(StringAspect::DisplayStyle::LabelDisplay);
    authToken.setValue(generateAuthToken(), BaseAspect::BeQuiet);
    authToken.setToolTip(
        Tr::tr(
            "The token clients have to send as \"Authorization: Bearer <token>\". "
            "It is generated for this run and not stored, so a client configured by "
            "hand needs it again after a restart. Regenerate it to lock out clients "
            "that hold the previous one."));

    enabledTools.setSettingsGroup("EnabledTools");
    enabledTools.setToolTip(Tr::tr("The tools that are available to MCP clients."));

    connect(&enabled, &BaseAspect::changed, plugin, &McpServerPlugin::restartServer);
    connect(&listenAddress, &BaseAspect::changed, plugin, &McpServerPlugin::restartServer);
    connect(&port, &BaseAspect::changed, plugin, &McpServerPlugin::restartServer);
    connect(&enableCors, &BaseAspect::changed, plugin, &McpServerPlugin::restartServer);
    connect(&requireAuthToken, &BaseAspect::changed, plugin, &McpServerPlugin::restartServer);
    connect(&authToken, &BaseAspect::changed, plugin, &McpServerPlugin::restartServer);

    setLayouter([this, plugin]() {
        using namespace Layouting;
        auto regenerateToken = new QPushButton(Tr::tr("Regenerate"));
        connect(regenerateToken, &QPushButton::clicked, this, [this] {
            authToken.setVolatileValue(generateAuthToken());
        });
        const auto updateRegenerateToken = [this, regenerateToken] {
            regenerateToken->setEnabled(requireAuthToken.volatileValue());
        };
        connect(
            &requireAuthToken,
            &BaseAspect::volatileValueChanged,
            regenerateToken,
            updateRegenerateToken);
        updateRegenerateToken();

        auto statusLabel = new QLabel();
        auto statusIcon = new QLabel();

        statusIcon->setFixedSize(24, 24);
        statusIcon->setAlignment(Qt::AlignCenter);

        statusLabel->setTextInteractionFlags(Qt::TextBrowserInteraction);
        statusLabel->setTextFormat(Qt::MarkdownText);
        statusLabel->setOpenExternalLinks(false);
        connect(statusLabel, &QLabel::linkActivated, [](const QString &link) {
            Utils::setClipboardAndSelection(link);
            QToolTip::showText(QCursor::pos(), Tr::tr("Address copied to clipboard."), nullptr);
        });

        const auto updateStatus = [plugin, statusIcon, statusLabel]() {
            const bool isRunning = plugin->isServerRunning();
            auto p = statusLabel->palette();

            p.setColor(
                QPalette::WindowText,
                creatorColor(isRunning ? Theme::TextColorNormal : Theme::TextColorError));
            statusLabel->setPalette(p);
            statusIcon->setPalette(p);
            statusIcon->setText(isRunning ? "✓" : "✗");

            if (isRunning) {
                statusLabel->setText(
                    Tr::tr("The MCP Server is running, listening on: %1.")
                        .arg(plugin->listenAddresses()));
            } else {
                statusLabel->setText(Tr::tr("The MCP Server is not running."));
            }
        };

        updateStatus();
        connect(this, &AspectContainer::applied, statusLabel, [updateStatus]() { updateStatus(); });

        auto showInstructionsButton = new QPushButton(Tr::tr("Show Instructions..."));
        showInstructionsButton->setToolTip(
            Tr::tr("Shows the instructions that the MCP server gives its clients."));
        connect(
            showInstructionsButton,
            &QPushButton::clicked,
            this,
            [plugin, showInstructionsButton] {
                showInstructions(showInstructionsButton, plugin->ownInstructions());
            });

        // clang-format off
        return Form {
            enabled, br,
            Tr::tr("Listen on:"), listenAddress, br,
            port, br,
            enableCors, br,
            requireAuthToken, br,
            Tr::tr("Token:"), Row{noMargin, authToken, regenerateToken}, br,
            statusIcon, statusLabel, br,
            Tr::tr("Instructions:"), Row{noMargin, showInstructionsButton, st}, br,
            enabledTools, br,
        };
        // clang-format on
    });
};

static Result<Mcp::Schema::ReadResourceResult> getOpenEditorContent(
    const Mcp::Schema::ReadResourceRequestParams &params)
{
    FilePath path = FilePath::fromUserInput(params.uri());
    const FilePath docPath = path.scheme() == u"file" ? FilePath::fromUserInput(path.path()) : path;

    // Find editor by URI
    const auto editors = EditorManager::instance()->visibleEditors();
    auto it = std::find_if(editors.begin(), editors.end(), [&docPath](Core::IEditor *e) {
        return e->document()->filePath() == docPath;
    });

    if (it == editors.end())
        return ResultError("Editor not found for URI: " + path.toUserOutput());

    auto textDoc = qobject_cast<TextEditor::TextDocument *>((*it)->document());

    if (!textDoc)
        return ResultError("Document is not a text document");

    return Mcp::Schema::ReadResourceResult().addContent(
        Mcp::Schema::TextResourceContents()
            .text(textDoc->plainText())
            .uri(params.uri())
            .mimeType(textDoc->mimeType()));
}

void setupResources(QObject *guard, Mcp::Server &server, QParallelTaskTreeRunner *runner)
{
    EditorManager *editorManager = EditorManager::instance();
    QObject::connect(
        editorManager, &EditorManager::editorOpened, guard, [&server](Core::IEditor *editor) {
            const FilePath path = editor->document()->filePath();
            const QString mimeType = editor->document()->mimeType();
            const QString strPath = path.toUrl().toString();
            server.addResource(
                Mcp::Schema::Resource().uri(strPath).mimeType(mimeType).name(path.fileName()),
                getOpenEditorContent);
        });
    QObject::connect(
        editorManager, &EditorManager::editorAboutToClose, guard, [&server](Core::IEditor *editor) {
            const FilePath path = editor->document()->filePath();
            const QString strPath = path.toUrl().toString();
            server.removeResource(strPath);
        });

    server.setResourceFallbackCallback(
        [](Mcp::Schema::ReadResourceRequestParams params) -> Result<Mcp::Schema::ReadResourceResult> {
            const FilePath filePath = FilePath::fromUrl(QUrl(params.uri()));
            if (!filePath.exists())
                return ResultError("File does not exist: " + filePath.toUserOutput());

            if (filePath.isDir()) {
                FilePaths entries = filePath.dirEntries(DirFilterFlag::AllEntries | DirFilterFlag::NoDotAndDotDot);
                Mcp::Schema::ReadResourceResult result;
                QStringList data = transform(entries, [](const FilePath &entry) {
                    return entry.fileName();
                });
                result.addContent(
                    Mcp::Schema::TextResourceContents()
                        .text(data.join('\n'))
                        .uri(filePath.toUserOutput())
                        .mimeType("inode/directory"));

                return result;
            }

            if (auto doc = TextEditor::TextDocument::textDocumentForFilePath(filePath)) {
                return Mcp::Schema::ReadResourceResult().addContent(
                    Mcp::Schema::TextResourceContents()
                        .text(doc->plainText())
                        .uri(params.uri())
                        .mimeType(doc->mimeType()));
            }
            Result<QByteArray> contents = filePath.fileContents();
            if (!contents)
                return ResultError(contents.error());

            return Mcp::Schema::ReadResourceResult().addContent(
                Mcp::Schema::TextResourceContents()
                    .text(Core::EditorManager::defaultTextEncoding().decode(*contents))
                    .uri(params.uri())
                    .mimeType(mimeTypeForFile(filePath).name()));
        });

    server.addResourceTemplate(
        Mcp::Schema::ResourceTemplate()
            .uriTemplate("file:///{path}")
            .name("Local files")
            .description("Access local files by URI, e.g. file:///path/to/file.txt"));

    const auto addTemplate = [&server](const FilePath &root, const QString &name) {
        server.addResourceTemplate(
            Mcp::Schema::ResourceTemplate()
                .uriTemplate(root.toUrl().toString() + "{path}")
                .name(name)
                .description(QString("Access files on device %1 by URI, e.g. %2/path/to/file.txt")
                                 .arg(name)
                                 .arg(root.toUrl().toString())));
    };

    for (int i = 0; i < ProjectExplorer::DeviceManager::deviceCount(); ++i) {
        const auto device = ProjectExplorer::DeviceManager::deviceAt(i);
        const FilePath root = device->rootPath();
        if (root.isLocal())
            continue; // Local files are already handled by the "file://" resource template

        addTemplate(root, device->displayName());
    }

    QObject::connect(
        ProjectExplorer::DeviceManager::instance(),
        &ProjectExplorer::DeviceManager::deviceAdded,
        guard,
        [addTemplate](Id id) {
            const auto device = ProjectExplorer::DeviceManager::find(id);
            if (!device)
                return;
            const FilePath root = device->rootPath();
            if (root.isLocal())
                return; // Local files are already handled by the "file://" resource template

            addTemplate(root, device->displayName());
        });
    QObject::connect(
        ProjectExplorer::DeviceManager::instance(),
        &ProjectExplorer::DeviceManager::deviceRemoved,
        guard,
        [&server](Id id) {
            const auto device = ProjectExplorer::DeviceManager::find(id);
            if (!device)
                return;
            const FilePath root = device->rootPath();
            if (root.isLocal())
                return; // Local files are already handled by the "file://" resource template

            server.removeResourceTemplate(root.toUserOutput());
        });

    server.setCompletionCallback([runner](
                                     const Mcp::Schema::CompleteRequestParams &params,
                                     const Mcp::Server::CompletionResultCallback &cb) {
        if (std::holds_alternative<Mcp::Schema::ResourceTemplateReference>(params.ref())) {
            auto resourceTemplateRef = std::get<Mcp::Schema::ResourceTemplateReference>(
                params.ref());

            qCDebug(mcpPlugin) << "Received completion request for resource template:"
                               << resourceTemplateRef.uri();

            QString actual = resourceTemplateRef.uri();
            actual.replace("{" + params.argument().name() + "}", params.argument().value());
            QString root = resourceTemplateRef.uri();
            root.replace("{" + params.argument().name() + "}", "");
            FilePath anchorDir = FilePath::fromUserInput(root);

            qCDebug(mcpPlugin) << "Will search in:" << actual;

            const auto onSetup = [actual](Async<FilePaths> &task) {
                task.setConcurrentCallData(
                    [](const FilePath &base) -> FilePaths {
                        FilePath searchDir = base;
                        QString start = "";
                        if (!searchDir.exists()) {
                            start = searchDir.fileName();
                            searchDir = searchDir.parentDir();
                        }
                        qCDebug(mcpPlugin) << "Searching in:" << searchDir;
                        if (!searchDir.exists()) {
                            qCWarning(mcpPlugin) << "Search directory does not exist:" << searchDir;
                            return {};
                        }
                        auto patterns = start.isEmpty() ? QStringList{} : QStringList{start + "*"};
                        return searchDir.dirEntries(
                            {patterns, DirFilterFlag::AllEntries | DirFilterFlag::NoDotAndDotDot});
                    },
                    FilePath::fromUserInput(actual));
            };

            const auto onDone = [cb, anchorDir](const Async<FilePaths> &task) {
                const FilePaths paths = task.result().mid(0, 100); // Limit to first 100 results
                qCDebug(mcpPlugin) << "Completion search found" << paths.size() << "results";
                Mcp::Schema::CompleteResult::Completion completions;
                for (const FilePath &path : paths) {
                    completions.addValue(path.relativePathFromDir(anchorDir));
                }
                cb(Mcp::Schema::CompleteResult().completion(completions));
            };

            runner->start(Group{AsyncTask<FilePaths>(onSetup, onDone)});
            return;
        }

        cb(Mcp::Schema::CompleteResult());
    });
}

} // namespace Mcp::Internal

#include "mcpserverplugin.moc"
