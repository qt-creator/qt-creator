// Copyright (C) 2026 The Qt Company Ltd.
// SPDX-License-Identifier: LicenseRef-Qt-Commercial OR GPL-3.0-only WITH Qt-GPL-exception-1.0

#include "alientreeview.h"

#include "codicons.h"
#include "extensionhost.h"

#include <utils/delegates.h>
#include <utils/fsengine/fileiconprovider.h>
#include <utils/layoutbuilder.h>
#include <utils/networkaccessmanager.h>
#include <utils/stringutils.h>
#include <utils/stylehelper.h>
#include <utils/utilsicons.h>

#include <QAction>
#include <QDesktopServices>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QMenu>
#include <QNetworkReply>
#include <QPixmap>
#include <QPointer>
#include <QLabel>
#include <QStackedWidget>
#include <QToolButton>
#include <QStandardItemModel>
#include <QTreeView>

#include <optional>

using namespace Utils;

namespace Alien::Internal {

enum TreeRoles {
    NodeIdRole = Qt::UserRole + 1,
    FetchedRole,
    LoadedRole,
    CommandRole,
    DescriptionRole,
};

// GitLens shows its commits with the author's avatar, a picture on the web.
// Each address is fetched once, and what came back (or nothing, for a fetch
// that failed) answers every row asking for it.
static void fetchRemoteIcon(const QString &url, QObject *guard,
                            const std::function<void(const QIcon &)> &done)
{
    struct Waiting
    {
        QPointer<QObject> guard;
        std::function<void(const QIcon &)> done;
    };
    static QHash<QString, QByteArray> fetched;
    static QHash<QString, QList<Waiting>> waiting;

    const auto iconOf = [](const QByteArray &bytes) {
        QPixmap pixmap;
        return pixmap.loadFromData(bytes) ? QIcon(pixmap) : QIcon();
    };
    if (const auto it = fetched.constFind(url); it != fetched.constEnd()) {
        done(iconOf(*it));
        return;
    }
    QList<Waiting> &queue = waiting[url];
    queue.append({guard, done});
    if (queue.size() > 1)
        return;
    QNetworkRequest request{QUrl(url)};
    request.setTransferTimeout(10000);
    QNetworkReply *reply = NetworkAccessManager::instance()->get(request);
    QObject::connect(reply, &QNetworkReply::finished, reply, [reply, url, iconOf] {
        reply->deleteLater();
        const QByteArray bytes = reply->error() == QNetworkReply::NoError ? reply->readAll()
                                                                         : QByteArray();
        fetched.insert(url, bytes);
        const QIcon icon = iconOf(bytes);
        for (const Waiting &entry : waiting.take(url)) {
            if (entry.guard)
                entry.done(icon);
        }
    });
}

// A lazily populated tree view for one in-host tree data provider.
class AlienTreeView final : public QTreeView
{
public:
    AlienTreeView(ExtensionHost *host, const QString &viewId)
        : m_host(host)
        , m_viewId(viewId)
    {
        setObjectName("alienTreeView." + viewId);
        setHeaderHidden(true);
        setModel(m_model);
        auto delegate = new AnnotatedItemDelegate(this);
        delegate->setAnnotationRole(DescriptionRole);
        setItemDelegate(delegate);

        connect(this, &QTreeView::expanded, this, [this](const QModelIndex &index) {
            QStandardItem *item = m_model->itemFromIndex(index);
            if (item && !item->data(FetchedRole).toBool())
                fetchChildren(item);
        });
        // An item's command runs when it is picked, with a single click, so
        // the dashboards these views are used for stay one click deep.
        connect(this, &QTreeView::clicked, this, [this](const QModelIndex &index) {
            const QString command = index.data(CommandRole).toString();
            if (command.isEmpty())
                return;
            m_host->window().executeTreeItemCommand(m_viewId, index.data(NodeIdRole).toString(),
                                                    command, true);
        });
        // The interesting commands of a tree-view extension are contributed to
        // the item context menu, and are deliberately not in the command
        // palette, so without this they cannot be reached at all.
        setContextMenuPolicy(Qt::CustomContextMenu);
        connect(this, &QTreeView::customContextMenuRequested, this, [this](const QPoint &pos) {
            const QModelIndex index = indexAt(pos);
            if (!index.isValid())
                return;
            const QString id = index.data(NodeIdRole).toString();
            const QPoint global = viewport()->mapToGlobal(pos);
            m_host->window().requestTreeMenu(m_viewId, id, "view/item/context",
                                    [this, self = QPointer<AlienTreeView>(this), id, global](
                                        const QJsonArray &items) {
                if (!self || items.isEmpty())
                    return;
                // Shown, not exec()ed: the menu has to outlive this call, since
                // an action may be triggered from outside (a scripted run posts
                // the trigger), and a menu on the stack would take its actions
                // down with it first.
                auto menu = new QMenu(this);
                menu->setAttribute(Qt::WA_DeleteOnClose);
                fill(menu, items, id);
                menu->popup(global);
            });
        });
        connect(selectionModel(), &QItemSelectionModel::selectionChanged, this, [this] {
            QStringList ids;
            for (const QModelIndex &index : selectionModel()->selectedRows())
                ids << index.data(NodeIdRole).toString();
            m_host->window().reportTreeSelection(m_viewId, ids);
        });
        connect(m_host, &ExtensionHost::treeViewRefreshed, this, [this](const QString &viewId) {
            if (viewId == m_viewId)
                reload();
        });
        connect(m_host, &ExtensionHost::treeViewRevealRequested, this,
                [this](const QString &viewId, const QStringList &labels,
                       const QJsonObject &options) {
                    if (viewId != m_viewId)
                        return;
                    m_revealPath = labels;
                    m_revealOptions = options;
                    continueReveal();
                });
        reload();
    }

private:
    // The ids the host hands out are per-request, so what was open is
    // remembered by the labels leading to a row.
    static QString pathOf(const QStandardItem *item)
    {
        QStringList labels;
        for (const QStandardItem *i = item; i; i = i->parent())
            labels.prepend(i->text());
        return labels.join(QChar(0x1f));
    }

    void reload()
    {
        m_expanded.clear();
        m_collapsed.clear();
        for (int row = 0; row < m_model->rowCount(); ++row)
            collectExpanded(m_model->item(row));
        ++m_generation;
        m_model->clear();
        fetchChildren(m_model->invisibleRootItem());
    }

    void collectExpanded(const QStandardItem *item)
    {
        if (!item)
            return;
        if (!isExpanded(item->index())) {
            // One the user closed, as opposed to one never opened.
            if (item->data(FetchedRole).toBool())
                m_collapsed.insert(pathOf(item));
            return;
        }
        m_expanded.insert(pathOf(item));
        for (int row = 0; row < item->rowCount(); ++row)
            collectExpanded(item->child(row));
    }

    // An entry is a command or, one level down, a menu of its own.
    void fill(QMenu *menu, const QJsonArray &items, const QString &id)
    {
        std::optional<QString> group;
        for (const QJsonValue &value : items) {
            const QJsonObject item = value.toObject();
            if (group && *group != item.value("group").toString())
                menu->addSeparator();
            group = item.value("group").toString();
            const QString submenu = item.value("submenu").toString();
            if (!submenu.isEmpty()) {
                fill(menu->addMenu(Utils::quoteAmpersands(stripCodicons(submenu))),
                     item.value("items").toArray(), id);
                continue;
            }
            const QString command = item.value("command").toString();
            const QString title = Utils::quoteAmpersands(item.value("title").toString());
            menu->addAction(title, this, [this, id, command] {
                m_host->window().executeTreeItemCommand(m_viewId, id, command);
            });
        }
    }

    // A row further down is only there once the rows above it are, so the
    // walk goes on as each level arrives.
    void continueReveal()
    {
        if (m_revealPath.isEmpty())
            return;
        QStandardItem *item = m_model->invisibleRootItem();
        for (const QString &label : std::as_const(m_revealPath)) {
            if (!item->data(LoadedRole).toBool()) {
                if (!item->data(FetchedRole).toBool())
                    fetchChildren(item);
                return;
            }
            if (item != m_model->invisibleRootItem())
                setExpanded(item->index(), true);
            QStandardItem *child = nullptr;
            for (int row = 0; row < item->rowCount() && !child; ++row) {
                if (item->child(row)->text() == label)
                    child = item->child(row);
            }
            if (!child) {
                m_revealPath.clear();
                return;
            }
            item = child;
        }
        m_revealPath.clear();
        const QModelIndex index = item->index();
        if (m_revealOptions.value("expand").toInt() > 0)
            setExpanded(index, true);
        if (m_revealOptions.value("select").toBool(true))
            setCurrentIndex(index);
        scrollTo(index);
        if (m_revealOptions.value("focus").toBool())
            setFocus();
    }

    void fetchChildren(QStandardItem *parent)
    {
        parent->setData(true, FetchedRole);
        parent->setData(false, LoadedRole);
        parent->removeRows(0, parent->rowCount()); // drop the lazy placeholder
        const QString id = parent->data(NodeIdRole).toString();
        const int generation = m_generation;

        m_host->window().requestTreeChildren(m_viewId, id,
                                    [this, self = QPointer<AlienTreeView>(this), parent,
                                     generation](const QJsonArray &nodes) {
            if (!self || generation != m_generation)
                return; // reloaded meanwhile
            for (const QJsonValue &value : nodes) {
                const QJsonObject node = value.toObject();
                auto item = new QStandardItem(stripCodicons(node.value("label").toString()));
                item->setEditable(false);
                const QString icon = node.value("icon").toString();
                if (icon.startsWith("http://") || icon.startsWith("https://")) {
                    // Set once the row is there, and only on that row: a
                    // reload meanwhile made new ones.
                    fetchRemoteIcon(icon, this, [this, item, generation](const QIcon &fetched) {
                        if (generation == m_generation)
                            item->setIcon(fetched);
                    });
                } else if (const QJsonObject resource = node.value("resourceIcon").toObject();
                           !resource.isEmpty()) {
                    item->setIcon(resource.value("folder").toBool()
                        ? FileIconProvider::icon(QFileIconProvider::Folder)
                        : FileIconProvider::icon(
                              FilePath::fromUserInput(resource.value("path").toString())));
                } else {
                    item->setIcon(icon.isEmpty() ? firstCodicon(node.value("label").toString())
                                                 : iconFromSpec(icon));
                }
                item->setToolTip(stripCodicons(node.value("tooltip").toString()));
                item->setData(stripCodicons(node.value("description").toString()),
                              DescriptionRole);
                item->setData(node.value("id").toString(), NodeIdRole);
                item->setData(node.value("command").toString(), CommandRole);

                // vscode.TreeItemCollapsibleState
                enum { CollapsibleNone = 0, CollapsibleExpanded = 2 };
                const int state = node.value("collapsibleState").toInt();
                if (state != CollapsibleNone) {
                    item->setData(false, FetchedRole);
                    item->appendRow(new QStandardItem); // placeholder to show the expander
                }
                parent->appendRow(item);
                const QString path = pathOf(item);
                if (m_expanded.contains(path)
                    || (state == CollapsibleExpanded && !m_collapsed.contains(path))) {
                    fetchChildren(item);
                    setExpanded(item->index(), true);
                }
            }
            parent->setData(true, LoadedRole);
            continueReveal();
        });
    }

    ExtensionHost *m_host;
    QString m_viewId;
    QStandardItemModel *m_model = new QStandardItemModel(this);
    QSet<QString> m_expanded; // label paths that were open before a reload
    QSet<QString> m_collapsed; // and those the user closed, which stay closed
    int m_generation = 0;
    QStringList m_revealPath; // to the row a reveal waits for
    QJsonObject m_revealOptions;
};

QString welcomeAsRichText(const QString &contents)
{
    static const QRegularExpression link(R"(\[([^\]]*)\]\(((?:command:|https?://)[^)\s]+)\))");
    static const QRegularExpression code("`([^`]+)`");
    const auto text = [](const QString &plain) {
        return plain.toHtmlEscaped().replace(code, "<code>\\1</code>");
    };
    QString html;
    const QStringList lines = contents.split('\n');
    for (int i = 0; i < lines.size(); ++i) {
        QString line = lines.at(i).trimmed();
        QString rendered;
        qsizetype at = 0;
        QRegularExpressionMatchIterator it = link.globalMatch(line);
        while (it.hasNext()) {
            const QRegularExpressionMatch match = it.next();
            rendered += text(line.mid(at, match.capturedStart() - at));
            rendered += QString("<a href=\"%1\">%2</a>")
                            .arg(match.captured(2).toHtmlEscaped(),
                                 match.captured(1).toHtmlEscaped());
            at = match.capturedEnd();
        }
        rendered += text(line.mid(at));
        html += rendered;
        if (i + 1 < lines.size())
            html += "<br/>";
    }
    return html;
}

void openWelcomeLink(ExtensionHost *host, const QString &link)
{
    if (!link.startsWith("command:")) {
        QDesktopServices::openUrl(QUrl(link));
        return;
    }
    // "command:id?args" with the arguments as URI-encoded JSON, an array being
    // the argument list and anything else the only argument.
    const QString target = link.mid(8);
    const qsizetype query = target.indexOf('?');
    if (query < 0) {
        host->executeCommand(target);
        return;
    }
    const QByteArray json = QByteArray::fromPercentEncoding(target.mid(query + 1).toUtf8());
    QJsonArray arguments = QJsonDocument::fromJson('[' + json + ']').array();
    if (arguments.size() == 1 && arguments.first().isArray())
        arguments = arguments.first().toArray();
    host->executeCommand(target.left(query), arguments);
}

// The title only where it says more than the name the sidebar shows already,
// as a count does.
QString viewHeaderText(const QString &name, const QJsonObject &header)
{
    QStringList first;
    const QString title = stripCodicons(header.value("title").toString());
    if (!title.isEmpty() && title != name)
        first << title;
    const QString description = stripCodicons(header.value("description").toString());
    if (!description.isEmpty())
        first << description;
    QStringList lines;
    if (!first.isEmpty())
        lines << first.join("  ");
    const QString message = stripCodicons(header.value("message").toString());
    if (!message.isEmpty())
        lines << message;
    return lines.join('\n');
}

// The tree, with what the extension says for an empty one in its place. A view
// that has nothing to show and nothing to say about it leaves the user with a
// blank panel and no idea what to do.
class AlienViewWidget final : public QStackedWidget
{
public:
    AlienViewWidget(ExtensionHost *host, const QString &viewId)
        : m_host(host)
        , m_viewId(viewId)
        , m_tree(new AlienTreeView(host, viewId))
    {
        m_welcome->setWordWrap(true);
        m_welcome->setTextFormat(Qt::RichText);
        m_welcome->setAlignment(Qt::AlignTop);
        m_welcome->setMargin(StyleHelper::SpacingTokens::PaddingHM);
        connect(m_welcome, &QLabel::linkActivated, this, [this](const QString &link) {
            openWelcomeLink(m_host, link);
        });

        addWidget(m_tree);
        addWidget(m_welcome);

        const auto update = [this] { showRightPage(); };
        connect(m_tree->model(), &QAbstractItemModel::rowsInserted, this, update);
        connect(m_tree->model(), &QAbstractItemModel::rowsRemoved, this, update);
        connect(m_tree->model(), &QAbstractItemModel::modelReset, this, update);
        connect(host, &ExtensionHost::viewWelcomeChanged, this,
                [this, viewId](const QString &changed) {
                    if (changed == viewId)
                        showRightPage();
                });
        showRightPage();
    }

private:
    void showRightPage()
    {
        const QString contents = m_host->window().viewWelcome(m_viewId);
        const bool empty = m_tree->model()->rowCount() == 0;
        if (empty && !contents.isEmpty()) {
            m_welcome->setText(welcomeAsRichText(contents));
            setCurrentWidget(m_welcome);
        } else {
            setCurrentWidget(m_tree);
        }
    }

    ExtensionHost *m_host;
    QString m_viewId;
    AlienTreeView *m_tree;
    QLabel *m_welcome = new QLabel;
};

AlienTreeViewFactory::AlienTreeViewFactory(ExtensionHost *host, const QString &viewId,
                                           const QString &displayName)
    : m_host(host)
    , m_viewId(viewId)
{
    setId(Utils::Id::fromString(QString("Alien.%1").arg(viewId)));
    setDisplayName(displayName);
    setPriority(500);
}

// What a submenu of the view's title holds right now. The picked sort order
// is greyed out once the extension has switched to it, so the entries are
// read when the menu opens rather than when the view was made.
static void fillTitleSubmenu(QMenu *menu, ExtensionHost *host, const QString &viewId,
                             const QString &submenu)
{
    menu->clear();
    for (const QJsonValue &value : host->window().treeTitleMenu(viewId)) {
        const QJsonObject entry = value.toObject();
        if (entry.value("submenu").toString() != submenu)
            continue;
        std::optional<QString> group;
        for (const QJsonValue &itemValue : entry.value("items").toArray()) {
            const QJsonObject item = itemValue.toObject();
            if (group && *group != item.value("group").toString())
                menu->addSeparator();
            group = item.value("group").toString();
            const QString command = item.value("command").toString();
            const QString title = stripCodicons(item.value("title").toString());
            QAction *action = menu->addAction(Utils::quoteAmpersands(title), host, [host, command] {
                host->executeCommand(command);
            });
            action->setEnabled(item.value("enabled").toBool(true));
        }
        return;
    }
}

// "view/title" contributions are the buttons of the view itself: the
// "navigation" group sits in the dock toolbar, every other group behind a
// single menu button. Every entry the view has gets one, shown while the
// clause it carries holds, so a button appears when the extension sets the
// key it waits for rather than when the view happened to register.
Core::NavigationView AlienTreeViewFactory::createWidget()
{
    Core::NavigationView view;
    auto widget = new AlienViewWidget(m_host, m_viewId);
    auto header = new QLabel;
    header->setObjectName("alienViewHeader." + m_viewId);
    header->setWordWrap(true);
    header->setMargin(StyleHelper::SpacingTokens::PaddingHM);
    const auto updateHeader = [header, host = m_host, viewId = m_viewId, name = displayName()] {
        header->setText(viewHeaderText(name, host->window().viewHeader(viewId)));
        header->setVisible(!header->text().isEmpty());
    };
    QObject::connect(m_host, &ExtensionHost::viewHeaderChanged, header,
                     [updateHeader, viewId = m_viewId](const QString &changed) {
                         if (changed == viewId)
                             updateHeader();
                     });
    using namespace Layouting;
    view.widget = Column{header, widget, noMargin, spacing(0)}.emerge();
    updateHeader(); // In its place, or showing it would make it a window.

    QMenu *overflow = nullptr;
    QToolButton *overflowButton = nullptr;
    bool anyOverflow = false;
    QHash<QString, QToolButton *> buttons;
    QHash<QString, QAction *> overflowActions;
    for (const QJsonValue &value : m_host->window().treeTitleMenu(m_viewId)) {
        const QJsonObject item = value.toObject();
        const QString command = item.value("command").toString();
        const QString submenu = item.value("submenu").toString();
        const QString title = stripCodicons(item.value("title").toString());
        const bool visible = item.value("visible").toBool(true);
        const bool enabled = item.value("enabled").toBool(true);
        ExtensionHost *host = m_host;
        const QIcon icon = firstCodicon(item.value("icon").toString());
        // An entry we have no icon for would need a wide text button, which is
        // not what a view's toolbar looks like, so it joins the overflow menu.
        if (icon.isNull() || !item.value("group").toString().startsWith("navigation")) {
            if (!overflow) {
                overflowButton = new QToolButton;
                overflowButton->setObjectName("alienViewButton." + m_viewId + ".overflow");
                overflowButton->setIcon(Utils::Icons::TOOLBAR_EXTENSION.icon());
                overflowButton->setPopupMode(QToolButton::InstantPopup);
                overflow = new QMenu(overflowButton);
                overflowButton->setMenu(overflow);
                view.dockToolBarWidgets.append(overflowButton);
            }
            QAction *action = nullptr;
            if (!submenu.isEmpty()) {
                QMenu *menu = overflow->addMenu(Utils::quoteAmpersands(stripCodicons(submenu)));
                const QString viewId = m_viewId;
                QObject::connect(menu, &QMenu::aboutToShow, menu,
                                 [menu, host, viewId, submenu] {
                                     fillTitleSubmenu(menu, host, viewId, submenu);
                                 });
                action = menu->menuAction();
            } else {
                action = overflow->addAction(Utils::quoteAmpersands(title), host, [host, command] {
                    host->executeCommand(command);
                });
                action->setEnabled(enabled);
            }
            action->setVisible(visible);
            anyOverflow = anyOverflow || visible;
            overflowActions.insert(submenu.isEmpty() ? command : "submenu:" + submenu, action);
            continue;
        }
        auto button = new QToolButton;
        button->setObjectName("alienViewButton." + command);
        button->setIcon(icon);
        button->setToolTip(title);
        button->setEnabled(enabled);
        QObject::connect(button, &QToolButton::clicked, host, [host, command] {
            host->executeCommand(command);
        });
        // Only hiding here: a button shows itself with the toolbar it is about
        // to be put into, and one made visible before it has a parent would be
        // a window of its own.
        if (!visible)
            button->hide();
        buttons.insert(command, button);
        view.dockToolBarWidgets.append(button);
    }
    if (overflowButton && !anyOverflow)
        overflowButton->hide();

    const QString viewId = m_viewId;
    ExtensionHost *host = m_host;
    const auto follow = [host, viewId, buttons, overflowActions, overflowButton] {
        bool anyVisible = false;
        for (const QJsonValue &value : host->window().treeTitleMenu(viewId)) {
            const QJsonObject item = value.toObject();
            const QString submenu = item.value("submenu").toString();
            const QString command = submenu.isEmpty() ? item.value("command").toString()
                                                      : "submenu:" + submenu;
            const bool visible = item.value("visible").toBool(true);
            const bool enabled = item.value("enabled").toBool(true);
            if (QToolButton *button = buttons.value(command)) {
                button->setVisible(visible);
                button->setEnabled(enabled);
            } else if (QAction *action = overflowActions.value(command)) {
                action->setVisible(visible);
                if (submenu.isEmpty())
                    action->setEnabled(enabled);
                anyVisible = anyVisible || visible;
            }
        }
        if (overflowButton)
            overflowButton->setVisible(anyVisible);
    };
    QObject::connect(host, &ExtensionHost::treeTitleMenuChanged, widget,
                     [follow, viewId](const QString &changed) {
                         if (changed == viewId)
                             follow();
                     });
    return view;
}

} // namespace Alien::Internal
