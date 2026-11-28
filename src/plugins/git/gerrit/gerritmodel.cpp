// Copyright (C) 2016 The Qt Company Ltd.
// SPDX-License-Identifier: LicenseRef-Qt-Commercial OR GPL-3.0-only WITH Qt-GPL-exception-1.0

#include "gerritmodel.h"
#include "gerritparameters.h"
#include "../gitclient.h"
#include "../gittr.h"

#include <coreplugin/icore.h>
#include <coreplugin/progressmanager/processprogress.h>
#include <vcsbase/vcsoutputwindow.h>

#include <utils/algorithm.h>
#include <utils/dialogtask.h>
#include <utils/qtcprocess.h>

#include <QApplication>
#include <QDebug>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonValue>
#include <QMessageBox>
#include <QStringList>
#include <QTextStream>
#include <QUrl>
#include <QVariant>

#include <chrono>

#ifdef WITH_TESTS
#include <extensionsystem/iplugin.h>
#include <QTest>
#endif

using namespace Utils;
using namespace QtTaskTree;
using namespace VcsBase;

namespace Gerrit::Internal {

[[maybe_unused]] static QDebug operator<<(QDebug d, const GerritApproval &a)
{
    d.nospace() << a.reviewer.fullName << ": " << a.approval << " ("
                << a.type << ", " << a.description << ')';
    return d;
}

// Sort approvals by type and reviewer
static bool gerritApprovalLessThan(const GerritApproval &a1, const GerritApproval &a2)
{
    const int compare = a1.type.compare(a2.type);
    return compare == 0 ? a1.reviewer.fullName.compare(a2.reviewer.fullName) < 0 : compare < 0;
}

static QDebug operator<<(QDebug d, const GerritPatchSet &p)
{
    d.nospace() << " Patch set: " << p.ref << ' ' << p.patchSetNumber
                << ' ' << p.approvals;
    return d;
}

[[maybe_unused]] static QDebug operator<<(QDebug d, const GerritChange &c)
{
    d.nospace() << c.title << " by " << c.owner.email
                << ' ' << c.lastUpdated << ' ' <<  c.currentPatchSet;
    return d;
}

// Format default Url for a change
static QString defaultUrl(const GerritServer &server, int gerritNumber)
{
    QString result = QLatin1String(gerritSettings().https ? "https://" : "http://");
    result += server.host;
    result += '/';
    result += QString::number(gerritNumber);
    return result;
}

// Format (sorted) approvals as separate HTML table
// lines by type listing the revievers:
// "<tr><td>Code Review</td><td>John Doe: -1, ...</tr><tr>...Sanity Review: ...".
QString GerritPatchSet::approvalsToHtml() const
{
    if (approvals.isEmpty())
        return {};

    QString result;
    QTextStream str(&result);
    QString lastType;
    for (const GerritApproval &a : approvals) {
        if (a.type != lastType) {
            if (!lastType.isEmpty())
                str << "</tr>\n";
            str << "<tr><td>"
                << (a.description.isEmpty() ? a.type : a.description)
                << "</td><td>";
            lastType = a.type;
        } else {
            str << ", ";
        }
        str << a.reviewer.fullName;
        if (!a.reviewer.email.isEmpty())
            str << " <a href=\"mailto:" << a.reviewer.email << "\">" << a.reviewer.email << "</a>";
        str << ": ";
        if (a.approval >= 0)
            str << '+';
        str << a.approval;
    }
    str << "</tr>\n";
    return result;
}

// Determine total approval level. Negative values take preference
// and stay.
static inline void applyApproval(int approval, int *total)
{
    if ((approval < 0 && approval < *total) || (*total >= 0 && approval > *total))
        *total = approval;
}

// Format the approvals similar to the columns in the Web view
// by a type character followed by the approval level: "C: -2, S: 1"
QString GerritPatchSet::approvalsColumn() const
{
    using TypeReviewMap = QMap<QChar, int>;
    using TypeReviewMapIterator = TypeReviewMap::iterator;
    using TypeReviewMapConstIterator = TypeReviewMap::const_iterator;

    QString result;
    if (approvals.isEmpty())
        return result;

    TypeReviewMap reviews; // Sort approvals into a map by type character
    for (const GerritApproval &a : approvals) {
        if (a.type != "STGN") { // Qt-Project specific: Ignore "STGN" (Staged)
            const QChar typeChar = a.type.at(0);
            TypeReviewMapIterator it = reviews.find(typeChar);
            if (it == reviews.end())
                it = reviews.insert(typeChar, 0);
            applyApproval(a.approval, &it.value());
        }
    }

    QTextStream str(&result);
    const TypeReviewMapConstIterator cend = reviews.constEnd();
    for (TypeReviewMapConstIterator it = reviews.constBegin(); it != cend; ++it) {
        if (!result.isEmpty())
            str << ' ';
        str << it.key() << ": ";
        if (it.value() >= 0)
            str << '+';
        str << it.value();
    }
    return result;
}

bool GerritPatchSet::hasApproval(const GerritUser &user) const
{
    return Utils::contains(approvals, [&user](const GerritApproval &a) {
        return a.reviewer.isSameAs(user);
    });
}

int GerritPatchSet::approvalLevel() const
{
    int value = 0;
    for (const GerritApproval &a : approvals)
        applyApproval(a.approval, &value);
    return value;
}

QString GerritChange::filterString() const
{
    const QChar blank = ' ';
    QString result = QString::number(number) + blank + title + blank
            + owner.fullName + blank + project + blank
            + branch + blank + status;
    for (const GerritApproval &a : currentPatchSet.approvals) {
        result += blank;
        result += a.reviewer.fullName;
    }
    return result;
}

QStringList GerritChange::gitFetchArguments(const GerritServer &server) const
{
    const QString url = currentPatchSet.url.isEmpty()
            ? server.url(GerritServer::UrlWithHttpUser) + '/' + project
            : currentPatchSet.url;
    return {"fetch", url, currentPatchSet.ref};
}


// Runs ssh gerrit queries from a list of query argument string lists,
// see https://gerrit-review.googlesource.com/Documentation/cmd-query.html
// In theory, querying uses a continuation/limit protocol, but we assume
// we will never reach a limit with those queries.

enum { timeOutMS = 30000 };

struct QueryData
{
    QByteArray output;
    QString error;
};

GerritModel::GerritModel(QObject *parent)
    : QStandardItemModel(0, ColumnCount, parent)
{
    QStringList headers; // Keep in sync with GerritChange::toHtml()
    headers << "#" << Git::Tr::tr("Subject") << Git::Tr::tr("Owner")
            << Git::Tr::tr("Updated") << Git::Tr::tr("Project")
            << Git::Tr::tr("Approvals") << Git::Tr::tr("Status");
    setHorizontalHeaderLabels(headers);
}

GerritModel::~GerritModel() = default;

QVariant GerritModel::data(const QModelIndex &index, int role) const
{
    QVariant value = QStandardItemModel::data(index, role);
    if (role == SortRole && value.isNull())
        return QStandardItemModel::data(index, Qt::DisplayRole);
    return value;
}

static inline GerritChangePtr changeFromItem(const QStandardItem *item)
{
    return qvariant_cast<GerritChangePtr>(item->data(GerritModel::GerritChangeRole));
}

GerritChangePtr GerritModel::change(const QModelIndex &index) const
{
    if (index.isValid())
        return changeFromItem(itemFromIndex(index));
    return GerritChangePtr(new GerritChange);
}

QString GerritModel::dependencyHtml(const QString &header, const int changeNumber,
                                    const QString &projectPrefix) const
{
    QString res;
    if (!changeNumber)
        return res;
    QTextStream str(&res);
    str << "<tr><td>" << header << "</td><td><a href="
        << projectPrefix << changeNumber << '>' << changeNumber << "</a>";
    if (const QStandardItem *item = itemForNumber(changeNumber))
        str << " (" << changeFromItem(item)->title << ')';
    str << "</td></tr>";
    return res;
}

QString GerritModel::toHtml(const QModelIndex& index, int patchSetNumber) const
{
    static const QString subjectHeader = Git::Tr::tr("Subject");
    static const QString numberHeader = Git::Tr::tr("Number");
    static const QString ownerHeader = Git::Tr::tr("Owner");
    static const QString projectHeader = Git::Tr::tr("Project");
    static const QString statusHeader = Git::Tr::tr("Status");
    static const QString patchSetHeader = Git::Tr::tr("Patch set");
    static const QString urlHeader = Git::Tr::tr("URL");
    static const QString dependsOnHeader = Git::Tr::tr("Depends on");
    static const QString neededByHeader = Git::Tr::tr("Needed by");

    if (!index.isValid())
        return {};
    const GerritChangePtr c = change(index);
    const GerritPatchSet patchSet = Utils::findOr(c->patchSets, c->currentPatchSet,
        [patchSetNumber](const GerritPatchSet &p) { return p.patchSetNumber == patchSetNumber; });
    QUrl patchSetUrl(c->url);
    QString patchSetPath = patchSetUrl.path();
    if (!patchSetPath.endsWith('/'))
        patchSetPath += '/';
    patchSetUrl.setPath(patchSetPath + QString::number(patchSet.patchSetNumber));
    const QString patchSetLink = patchSetUrl.toString().toHtmlEscaped();
    const QString projectPrefix = c->url.left(c->url.lastIndexOf('/') + 1);
    QString result;
    QTextStream str(&result);
    str << "<html><head/><body><table>"
        << "<tr><td>" << subjectHeader << "</td><td>" << c->title << "</td></tr>"
        << "<tr><td>" << numberHeader << "</td><td><a href=\"" << c->url << "\">" << c->number << "</a></td></tr>"
        << "<tr><td>" << ownerHeader << "</td><td>" << c->owner.fullName << ' '
        << "<a href=\"mailto:" << c->owner.email << "\">" << c->owner.email << "</a></td></tr>"
        << "<tr><td>" << projectHeader << "</td><td>" << c->project << " (" << c->branch << ")</td></tr>"
        << dependencyHtml(dependsOnHeader, c->dependsOnNumber, projectPrefix)
        << dependencyHtml(neededByHeader, c->neededByNumber, projectPrefix)
        << "<tr><td>" << statusHeader << "</td><td>" << c->status
        << ", " << QLocale::system().toString(c->lastUpdated, QLocale::ShortFormat) << "</td></tr>"
        << "<tr><td>" << patchSetHeader << "</td><td>" << patchSet.patchSetNumber << "</td></tr>"
        << patchSet.approvalsToHtml()
        << "<tr><td>" << urlHeader << "</td><td><a href=\"" << patchSetLink << "\">" << patchSetLink << "</a></td></tr>"
        << "</table></body></html>";
    return result;
}

static QStandardItem *numberSearchRecursion(QStandardItem *item, int number)
{
    if (changeFromItem(item)->number == number)
        return item;
    const int rowCount = item->rowCount();
    for (int r = 0; r < rowCount; ++r) {
        if (QStandardItem *i = numberSearchRecursion(item->child(r, 0), number))
            return i;
    }
    return nullptr;
}

QStandardItem *GerritModel::itemForNumber(int number) const
{
    if (!number)
        return nullptr;
    const int numRows = rowCount();
    for (int r = 0; r < numRows; ++r) {
        if (QStandardItem *i = numberSearchRecursion(item(r, 0), number))
            return i;
    }
    return nullptr;
}

static QString gerritQuery(const GerritServer &server, const QString &query)
{
    QString realQuery = query.trimmed();
    if (realQuery.isEmpty()) {
        // Qt's Gerrit excludes staged and integrating changes from status:open.
        realQuery = "NOT (status:merged OR status:abandoned)";
        const QString user = server.user.userName;
        if (!user.isEmpty())
            realQuery += QString(" (owner:%1 OR reviewer:%1)").arg(user);
    }
    return realQuery;
}

void GerritModel::refresh(const std::shared_ptr<GerritServer> &server, const QString &query)
{
    clearData();
    m_server = server;

    const QString realQuery = gerritQuery(*server, query);

    FilePath binary;
    QStringList arguments;
    if (m_server->type == GerritServer::Ssh) {
        binary = gerritSettings().ssh;
        if (m_server->port)
            arguments << gerritSettings().portFlag << QString::number(m_server->port);
        arguments << m_server->hostArgument() << "gerrit"
                  << "query" << "--dependencies"
                  << "--current-patch-set" << "--patch-sets"
                  << "--format=JSON" << realQuery;
    } else {
        binary = gerritSettings().curl;
        const QString url = m_server->url(GerritServer::RestUrl) + "/changes/?q="
                + QString::fromUtf8(QUrl::toPercentEncoding(realQuery))
                + "&o=ALL_REVISIONS&o=DETAILED_LABELS&o=DETAILED_ACCOUNTS";
        arguments = m_server->curlArguments() << url;
    }

    const CommandLine commandLine{binary, arguments};
    const auto data = std::make_shared<QueryData>();

    const auto onSetup = [binary, commandLine, data](Process &process) {
        process.setUseCtrlCStub(true);
        process.setCommand(commandLine);
        process.setEnvironmentExpansion(ProcessArgs::EnvExpansion::Literal);
        process.setEnvironment(Git::Internal::gitClient().processEnvironment(binary));
        QObject::connect(&process, &Process::readyReadStandardError, &process, [data, &process] {
            const QString text = QString::fromLocal8Bit(process.readAllRawStandardError());
            VcsOutputWindow::appendError(process.workingDirectory(), text);
            data->error.append(text);
        });
        QObject::connect(&process, &Process::readyReadStandardOutput, &process, [data, &process] {
            data->output.append(process.readAllRawStandardOutput());
        });
        auto progress = new Core::ProcessProgress(&process);
        progress->setDisplayName(Git::Tr::tr("Querying Gerrit"));
        VcsOutputWindow::appendCommand(process);
    };

    const auto onDone = [this, data](const Process &process, DoneWith result) {
        if (!data->error.isEmpty())
            emit errorText(data->error);
        if (result == DoneWith::Success) {
            resultRetrieved(data->output);
        } else if (process.result() != ProcessResult::Canceled) {
            const QString error = process.exitMessage();
            VcsOutputWindow::appendError(process.workingDirectory(), error);
            if (data->error.isEmpty())
                emit errorText(error);
        }
        queryFinished();
    };

    // Asks the user whether to keep waiting for a query that hasn't responded in
    // time (typically stuck on SSH authentication).
    const auto onTimeoutSetup = [](DialogWrapper<QMessageBox> &task) {
        task.setParent(Core::ICore::dialogParent());
        QMessageBox *box = task.dialog();
        box->setIcon(QMessageBox::Question);
        box->setWindowTitle(Git::Tr::tr("Timeout"));
        box->setText(Git::Tr::tr("The gerrit process has not responded within %1 s.\n"
                       "Most likely this is caused by problems with SSH authentication.\n"
                       "Would you like to terminate it?").arg(timeOutMS / 1000));
        box->addButton(Git::Tr::tr("Terminate"), QMessageBox::RejectRole);
        box->addButton(Git::Tr::tr("Keep Running"), QMessageBox::AcceptRole);
    };

    // Run the query in parallel with a timeout watcher. Whoever finishes first
    // stops the other: a finished query cancels the watcher, while choosing to
    // terminate in the watcher's dialog cancels the query. The watcher re-arms
    // itself as long as the user keeps the query running.
    const Group recipe {
        parallel,
        stopOnSuccessOrError,
        ProcessTask(onSetup, onDone),
        Forever {
            timeoutTask(std::chrono::milliseconds(timeOutMS)),
            DialogTask<QMessageBox>(onTimeoutSetup)
        }
    };

    emit refreshStateChanged(true);
    m_queryRunner.start(recipe);
    setState(Running);
}

void GerritModel::clearData()
{
    if (const int rows = rowCount())
        removeRows(0, rows);
}

void GerritModel::setState(GerritModel::QueryState s)
{
    if (s == m_state)
        return;
    m_state = s;
    emit stateChanged();
}

// {"name":"Hans Mustermann","email":"hm@acme.com","username":"hansm"}
static GerritUser parseGerritUser(const QJsonObject &object)
{
    GerritUser user;
    user.userName = object.value("username").toString();
    user.fullName = object.value("name").toString();
    user.email = object.value("email").toString();
    return user;
}

static int numberValue(const QJsonObject &object)
{
    return object.value("number").toVariant().toInt();
}

/* Parse gerrit query Json output.
 * See https://gerrit-review.googlesource.com/Documentation/cmd-query.html
 * Note: The url will be present only if  "canonicalWebUrl" is configured
 * in gerrit.config.
\code
{"project":"qt/qtbase","branch":"master","id":"I6601ca68c427b909680423ae81802f1ed5cd178a",
"number":"24143","subject":"bla","owner":{"name":"Hans Mustermann","email":"hm@acme.com"},
"url":"https://...","lastUpdated":1335127888,"sortKey":"001c8fc300005e4f",
"open":true,"status":"NEW","currentPatchSet":
  {"number":"1","revision":"0a1e40c78ef16f7652472f4b4bb4c0addeafbf82",
   "ref":"refs/changes/43/24143/1",
   "uploader":{"name":"Hans Mustermann","email":"hm@acme.com"},
   "approvals":[{"type":"SRVW","description":"Sanity Review","value":"1",
                 "grantedOn":1335127888,"by":{
                 "name":"Qt Sanity Bot","email":"qt_sanity_bot@ovi.com"}}]}}
\endcode
*/

static GerritPatchSet parseSshPatchSet(const QJsonObject &object)
{
    GerritPatchSet result;
    result.patchSetNumber = qMax(1, numberValue(object));
    result.ref = object.value("ref").toString();
    const QJsonArray approvalsJ = object.value("approvals").toArray();
    const int ac = approvalsJ.size();
    for (int a = 0; a < ac; ++a) {
        const QJsonObject ao = approvalsJ.at(a).toObject();
        GerritApproval approval;
        approval.reviewer = parseGerritUser(ao.value("by").toObject());
        approval.approval = ao.value("value").toString().toInt();
        approval.type = ao.value("type").toString();
        approval.description = ao.value("description").toString();
        result.approvals.push_back(approval);
    }
    std::stable_sort(result.approvals.begin(), result.approvals.end(), gerritApprovalLessThan);
    return result;
}

static void completePatchSets(GerritChange &change)
{
    if (change.currentPatchSet.ref.isEmpty()) {
        const auto history = std::find_if(change.patchSets.cbegin(), change.patchSets.cend(),
            [&change](const GerritPatchSet &patchSet) {
                return patchSet.patchSetNumber == change.currentPatchSet.patchSetNumber
                       && !patchSet.ref.isEmpty();
            });
        if (history != change.patchSets.cend()) {
            change.currentPatchSet.ref = history->ref;
            change.currentPatchSet.url = history->url;
            if (change.currentPatchSet.approvals.isEmpty())
                change.currentPatchSet.approvals = history->approvals;
        }
    }
    change.patchSets.removeIf([&change](const GerritPatchSet &patchSet) {
        return patchSet.ref.isEmpty()
               || patchSet.patchSetNumber == change.currentPatchSet.patchSetNumber;
    });
    if (!change.currentPatchSet.ref.isEmpty())
        change.patchSets.append(change.currentPatchSet);
    std::sort(change.patchSets.begin(), change.patchSets.end(),
              [](const GerritPatchSet &a, const GerritPatchSet &b) {
        return a.patchSetNumber > b.patchSetNumber;
    });
}

static GerritChangePtr parseSshOutput(const QJsonObject &object)
{
    GerritChangePtr change(new GerritChange);
    change->currentPatchSet = parseSshPatchSet(object.value("currentPatchSet").toObject());
    for (const QJsonValue &value : object.value("patchSets").toArray())
        change->patchSets.append(parseSshPatchSet(value.toObject()));
    completePatchSets(*change);
    // Remaining
    change->number = numberValue(object);
    change->url = object.value("url").toString();
    change->title = object.value("subject").toString();
    change->owner = parseGerritUser(object.value("owner").toObject());
    change->project = object.value("project").toString();
    change->branch = object.value("branch").toString();
    change->status =  object.value("status").toString();
    if (const int timeT = object.value("lastUpdated").toInt())
        change->lastUpdated = QDateTime::fromSecsSinceEpoch(timeT);
    // Read out dependencies
    const QJsonValue dependsOnValue = object.value("dependsOn");
    if (dependsOnValue.isArray()) {
        const QJsonArray dependsOnArray = dependsOnValue.toArray();
        if (!dependsOnArray.isEmpty()) {
            const QJsonValue first = dependsOnArray.at(0);
            if (first.isObject())
                change->dependsOnNumber = numberValue(first.toObject());
        }
    }
    // Read out needed by
    const QJsonValue neededByValue = object.value("neededBy");
    if (neededByValue.isArray()) {
        const QJsonArray neededByArray = neededByValue.toArray();
        if (!neededByArray.isEmpty()) {
            const QJsonValue first = neededByArray.at(0);
            if (first.isObject())
                change->neededByNumber = numberValue(first.toObject());
        }
    }
    return change;
}

/*
  {
    "kind": "gerritcodereview#change",
    "id": "qt-creator%2Fqt-creator~master~Icc164b9d84abe4efc34deaa5d19dca167fdb14e1",
    "project": "qt-creator/qt-creator",
    "branch": "master",
    "change_id": "Icc164b9d84abe4efc34deaa5d19dca167fdb14e1",
    "subject": "WIP: Gerrit: Support REST query for HTTP servers",
    "status": "NEW",
    "created": "2017-02-22 21:23:39.403000000",
    "updated": "2017-02-23 21:03:51.055000000",
    "reviewed": true,
    "mergeable": false,
    "_sortkey": "004368cf0002d84f",
    "_number": 186447,
    "owner": {
      "_account_id": 1000534,
      "name": "Orgad Shaneh",
      "email": "orgads@gmail.com"
    },
    "labels": {
      "Code-Review": {
        "all": [
          {
            "value": 0,
            "_account_id": 1000009,
            "name": "Tobias Hunger",
            "email": "tobias.hunger@qt.io"
          },
          {
            "value": 0,
            "_account_id": 1000528,
            "name": "Andre Hartmann",
            "email": "aha_1980@gmx.de"
          },
          {
            "value": 0,
            "_account_id": 1000049,
            "name": "Qt Sanity Bot",
            "email": "qt_sanitybot@qt-project.org"
          }
        ],
        "values": {
          "-2": "This shall not be merged",
          "-1": "I would prefer this is not merged as is",
          " 0": "No score",
          "+1": "Looks good to me, but someone else must approve",
          "+2": "Looks good to me, approved"
        }
      },
      "Sanity-Review": {
        "all": [
          {
            "value": 0,
            "_account_id": 1000009,
            "name": "Tobias Hunger",
            "email": "tobias.hunger@qt.io"
          },
          {
            "value": 0,
            "_account_id": 1000528,
            "name": "Andre Hartmann",
            "email": "aha_1980@gmx.de"
          },
          {
            "value": 1,
            "_account_id": 1000049,
            "name": "Qt Sanity Bot",
            "email": "qt_sanitybot@qt-project.org"
          }
        ],
        "values": {
          "-2": "Major sanity problems found",
          "-1": "Sanity problems found",
          " 0": "No sanity review",
          "+1": "Sanity review passed"
        }
      }
    },
    "permitted_labels": {
      "Code-Review": [
        "-2",
        "-1",
        " 0",
        "+1",
        "+2"
      ],
      "Sanity-Review": [
        "-2",
        "-1",
        " 0",
        "+1"
      ]
    },
    "current_revision": "87916545e2974913d56f56c9f06fc3822a876aca",
    "revisions": {
      "87916545e2974913d56f56c9f06fc3822a876aca": {
        "draft": true,
        "_number": 2,
        "fetch": {
          "http": {
            "url": "https://codereview.qt-project.org/qt-creator/qt-creator",
            "ref": "refs/changes/47/186447/2"
          },
          "ssh": {
            "url": "ssh:// *:29418/qt-creator/qt-creator",
            "ref": "refs/changes/47/186447/2"
          }
        }
      }
    }
  }
*/

static int restNumberValue(const QJsonObject &object)
{
    return object.value("_number").toInt();
}

static GerritChangePtr parseRestOutput(const QJsonObject &object, const GerritServer &server)
{
    GerritChangePtr change(new GerritChange);
    change->number = restNumberValue(object);
    change->url = QString("%1/%2").arg(server.url()).arg(change->number);
    change->title = object.value("subject").toString();
    change->owner = parseGerritUser(object.value("owner").toObject());
    change->project = object.value("project").toString();
    change->branch = object.value("branch").toString();
    change->status =  object.value("status").toString();
    change->lastUpdated = QDateTime::fromString(object.value("updated").toString() + "Z",
                                                Qt::DateFormat::ISODate).toLocalTime();
    const QJsonObject revisions = object.value("revisions").toObject();
    const QString currentRevision = object.value("current_revision").toString();
    for (auto it = revisions.constBegin(); it != revisions.constEnd(); ++it) {
        const QJsonObject revision = it.value().toObject();
        GerritPatchSet patchSet;
        patchSet.patchSetNumber = qMax(1, restNumberValue(revision));
        const QJsonObject fetchInfo = revision.value("fetch").toObject().value("http").toObject();
        patchSet.ref = fetchInfo.value("ref").toString();
        if (patchSet.ref.isEmpty())
            patchSet.ref = revision.value("ref").toString();
        // Replace * in ssh://*:29418/qt-creator/qt-creator with the hostname.
        patchSet.url = fetchInfo.value("url").toString().replace('*', server.host);
        change->patchSets.append(patchSet);
        if (it.key() == currentRevision)
            change->currentPatchSet = patchSet;
    }
    const QJsonObject labels = object.value("labels").toObject();
    for (auto it = labels.constBegin(), end = labels.constEnd(); it != end; ++it) {
        const QJsonArray all = it.value().toObject().value("all").toArray();
        for (const QJsonValue &av : all) {
            const QJsonObject ao = av.toObject();
            const int value = ao.value("value").toInt();
            if (!value)
                continue;
            GerritApproval approval;
            approval.reviewer = parseGerritUser(ao);
            approval.approval = value;
            approval.type = it.key();
            change->currentPatchSet.approvals.push_back(approval);
        }
    }
    std::stable_sort(change->currentPatchSet.approvals.begin(),
                     change->currentPatchSet.approvals.end(),
                     gerritApprovalLessThan);
    completePatchSets(*change);
    return change;
}

static bool parseOutput(const GerritServer &server,
                        const QByteArray &output,
                        QList<GerritChangePtr> &result)
{
    QByteArray adaptedOutput;
    if (server.type == GerritServer::Ssh) {
        // The output consists of separate lines containing a document each
        // Add a comma after each line (except the last), and enclose it as an array
        adaptedOutput = '[' + output + ']';
        adaptedOutput.replace('\n', ',');
        const int lastComma = adaptedOutput.lastIndexOf(',');
        if (lastComma >= 0)
            adaptedOutput[lastComma] = '\n';
    } else {
        adaptedOutput = output;
        // Strip first line, which is )]}'
        if (adaptedOutput.startsWith(')'))
            adaptedOutput.remove(0, adaptedOutput.indexOf("\n"));
    }
    bool res = true;

    QJsonParseError error;
    const QJsonDocument doc = QJsonDocument::fromJson(adaptedOutput, &error);
    if (doc.isNull()) {
        const QString errorMessage = Git::Tr::tr("Parse error: \"%1\" -> %2")
                                         .arg(QString::fromUtf8(output), error.errorString());
        qWarning() << errorMessage;
        VcsOutputWindow::appendError({}, errorMessage);
        res = false;
    }
    const QJsonArray rootArray = doc.array();
    result.clear();
    result.reserve(rootArray.count());
    for (const QJsonValue &value : rootArray) {
        const QJsonObject object = value.toObject();
        // Skip stats line: {"type":"stats","rowCount":9,"runTimeMilliseconds":13}
        if (object.contains("type"))
            continue;
        GerritChangePtr change =
                (server.type == GerritServer::Ssh ? parseSshOutput(object)
                                                  : parseRestOutput(object, server));
        if (change->isValid()) {
            if (change->url.isEmpty()) //  No "canonicalWebUrl" is in gerrit.config.
                change->url = defaultUrl(server, change->number);
            result.push_back(change);
        } else {
            const QByteArray jsonObject = QJsonDocument(object).toJson();
            qWarning("%s: Parse error: '%s'.", Q_FUNC_INFO, jsonObject.constData());
            VcsOutputWindow::appendError({}, Git::Tr::tr("Parse error: \"%1\"")
                                  .arg(QString::fromUtf8(jsonObject)));
            res = false;
        }
    }
    return res;
}

QList<QStandardItem *> GerritModel::changeToRow(const GerritChangePtr &c) const
{
    QList<QStandardItem *> row;
    const QVariant filterV = QVariant(c->filterString());
    const QVariant changeV = QVariant::fromValue(c);
    for (int i = 0; i < GerritModel::ColumnCount; ++i) {
        auto item = new QStandardItem;
        item->setData(changeV, GerritModel::GerritChangeRole);
        item->setData(filterV, GerritModel::FilterRole);
        item->setFlags(Qt::ItemIsSelectable | Qt::ItemIsEnabled);
        row.append(item);
    }
    row[NumberColumn]->setData(c->number, Qt::DisplayRole);
    row[TitleColumn]->setText(c->title);
    row[OwnerColumn]->setText(c->owner.fullName);
    // Shorten columns: Display time if it is today, else date
    const QString dateString = c->lastUpdated.date() == QDate::currentDate() ?
                QLocale::system().toString(c->lastUpdated.time(), QLocale::ShortFormat) :
                QLocale::system().toString(c->lastUpdated.date(), QLocale::ShortFormat);
    row[DateColumn]->setData(dateString, Qt::DisplayRole);
    row[DateColumn]->setData(c->lastUpdated, SortRole);

    QString project = c->project;
    if (c->branch != "master")
        project += " (" + c->branch  + ')';
    row[ProjectColumn]->setText(project);
    row[StatusColumn]->setText(c->status);
    row[ApprovalsColumn]->setText(c->currentPatchSet.approvalsColumn());
    // Mark changes awaiting action using a bold font.
    bool bold = false;
    if (c->owner.isSameAs(m_server->user)) { // Owned changes: Review != 0,1. Submit or amend.
        const int level = c->currentPatchSet.approvalLevel();
        bold = level != 0 && level != 1;
    } else { // Changes pending for review: No review yet.
        bold = !c->currentPatchSet.hasApproval(m_server->user);
    }
    if (bold) {
        QFont font = row.first()->font();
        font.setBold(true);
        for (int i = 0; i < GerritModel::ColumnCount; ++i)
            row[i]->setFont(font);
    }

    return row;
}

static bool gerritChangeLessThan(const GerritChangePtr &c1, const GerritChangePtr &c2)
{
    if (c1->depth != c2->depth)
        return c1->depth < c2->depth;
    return c1->lastUpdated > c2->lastUpdated;
}

void GerritModel::resultRetrieved(const QByteArray &output)
{
    QList<GerritChangePtr> changes;
    setState(parseOutput(*m_server, output, changes) ? Ok : Error);

    // Populate a hash with indices for faster access.
    QHash<int, int> numberIndexHash;
    const int count = changes.size();
    for (int i = 0; i < count; ++i)
        numberIndexHash.insert(changes.at(i)->number, i);
    // Mark root nodes: Changes that do not have a dependency, depend on a change
    // not in the list or on a change that is not "NEW".
    for (int i = 0; i < count; ++i) {
        if (!changes.at(i)->dependsOnNumber) {
            changes.at(i)->depth = 0;
        } else {
            const int dependsOnIndex = numberIndexHash.value(changes.at(i)->dependsOnNumber, -1);
            if (dependsOnIndex < 0 || changes.at(dependsOnIndex)->status != "NEW")
                changes.at(i)->depth = 0;
        }
    }
    // Indicate depth of dependent changes by using that of the parent + 1 until no more
    // changes occur.
    for (bool changed = true; changed; ) {
        changed = false;
        for (int i = 0; i < count; ++i) {
            if (changes.at(i)->depth < 0) {
                const int dependsIndex = numberIndexHash.value(changes.at(i)->dependsOnNumber);
                const int dependsOnDepth = changes.at(dependsIndex)->depth;
                if (dependsOnDepth >= 0) {
                    changes.at(i)->depth = dependsOnDepth + 1;
                    changed = true;
                }
            }
        }
    }
    // Sort by depth (root nodes first) and by date.
    std::stable_sort(changes.begin(), changes.end(), gerritChangeLessThan);
    numberIndexHash.clear();

    for (const GerritChangePtr &c : std::as_const(changes)) {
        // Avoid duplicate entries for example in the (unlikely)
        // case people do self-reviews.
        if (!itemForNumber(c->number)) {
            const QList<QStandardItem *> newRow = changeToRow(c);
            if (c->depth) {
                QStandardItem *parent = itemForNumber(c->dependsOnNumber);
                // Append changes with depth > 1 to the parent with depth=1 to avoid
                // too-deeply nested items.
                for (; changeFromItem(parent)->depth >= 1; parent = parent->parent()) {}
                parent->appendRow(newRow);
                const QString parentFilterString = parent->data(FilterRole).toString() + ' '
                                                   + newRow.first()->data(FilterRole).toString();
                parent->setData(QVariant(parentFilterString), FilterRole);
            } else {
                appendRow(newRow);
            }
        }
    }
}

void GerritModel::queryFinished()
{
    setState(Idle);
    emit refreshStateChanged(false);
}

#ifdef WITH_TESTS

class GerritModelTest final : public QObject
{
    Q_OBJECT

private slots:
    void testQuery_data();
    void testQuery();
    void testPatchSets_data();
    void testPatchSets();
    void testApprovalsColumn_data();
    void testApprovalsColumn();
};

void GerritModelTest::testQuery_data()
{
    QTest::addColumn<QString>("userName");
    QTest::addColumn<QString>("query");
    QTest::addColumn<QString>("expectedQuery");

    QTest::newRow("default-anonymous")
        << QString() << QString() << QString("NOT (status:merged OR status:abandoned)");
    QTest::newRow("default-user")
        << QString("alice") << QString()
        << QString("NOT (status:merged OR status:abandoned) (owner:alice OR reviewer:alice)");
    QTest::newRow("blank-query")
        << QString("alice") << QString("  \t ")
        << QString("NOT (status:merged OR status:abandoned) (owner:alice OR reviewer:alice)");
    QTest::newRow("explicit-change")
        << QString("alice") << QString("  715222  ") << QString("715222");
    QTest::newRow("explicit-status")
        << QString("alice") << QString(" status:merged ") << QString("status:merged");
}

void GerritModelTest::testQuery()
{
    QFETCH(QString, userName);
    QFETCH(QString, query);
    QFETCH(QString, expectedQuery);

    GerritServer server;
    server.user.userName = userName;
    QCOMPARE(gerritQuery(server, query), expectedQuery);
}

void GerritModelTest::testPatchSets_data()
{
    QTest::addColumn<bool>("ssh");
    QTest::addColumn<QByteArray>("json");
    QTest::addColumn<QList<int>>("numbers");
    QTest::newRow("ssh-history") << true << QByteArray(R"({
        "number":42,"project":"project","url":"https://review/42",
        "currentPatchSet":{"number":3,"ref":"refs/changes/42/42/3",
            "approvals":[{"type":"Code-Review","value":"2"}]},
        "patchSets":[{"number":1,"ref":"refs/changes/42/42/1"},
                     {"number":3,"ref":"refs/changes/42/42/3"}]
    })") << QList<int>{3, 1};
    QTest::newRow("ssh-current-ref-from-history") << true << QByteArray(R"({
        "number":42,"project":"project","url":"https://review/42",
        "currentPatchSet":{"number":3},
        "patchSets":[{"number":3,"ref":"refs/changes/42/42/3"}]
    })") << QList<int>{3};
    QTest::newRow("ssh-current-only") << true << QByteArray(R"({
        "number":"42","project":"project","url":"https://review/42",
        "currentPatchSet":{"number":"3","ref":"refs/changes/42/42/3"}
    })") << QList<int>{3};
    QTest::newRow("rest-history-current-last") << false << QByteArray(R"({
        "_number":42,"project":"project","current_revision":"zzz",
        "labels":{"Code-Review":{"all":[{"value":2}]}},
        "revisions":{
            "aaa":{"_number":1,"fetch":{"http":{
                "ref":"refs/changes/42/42/1","url":"https://review/project"}}},
            "zzz":{"_number":3,"fetch":{"http":{
                "ref":"refs/changes/42/42/3","url":"https://review/project"}}}
        }
    })") << QList<int>{3, 1};
    QTest::newRow("rest-history-current-first") << false << QByteArray(R"({
        "_number":42,"project":"project","current_revision":"aaa",
        "revisions":{
            "zzz":{"_number":1,"ref":"refs/changes/42/42/1"},
            "aaa":{"_number":3,"ref":"refs/changes/42/42/3"}
        }
    })") << QList<int>{3, 1};
    QTest::newRow("rest-current-only") << false << QByteArray(R"({
        "_number":42,"project":"project","current_revision":"aaa",
        "revisions":{"aaa":{"_number":3,"fetch":{"http":{
            "ref":"refs/changes/42/42/3","url":"ssh://*:29418/project"}}}}
    })") << QList<int>{3};
}

void GerritModelTest::testPatchSets()
{
    QFETCH(bool, ssh);
    QFETCH(QByteArray, json);
    QFETCH(QList<int>, numbers);
    GerritServer server("review", 29418, {}, ssh ? GerritServer::Ssh : GerritServer::Https);
    const QJsonObject object = QJsonDocument::fromJson(json).object();
    const GerritChangePtr change = ssh ? parseSshOutput(object) : parseRestOutput(object, server);
    QVERIFY(change->isValid());
    QCOMPARE(change->currentPatchSet.patchSetNumber, 3);
    QList<int> actual;
    for (const GerritPatchSet &patchSet : change->patchSets) {
        actual.append(patchSet.patchSetNumber);
        GerritChange selected = *change;
        selected.currentPatchSet = patchSet;
        const QStringList arguments = selected.gitFetchArguments(server);
        QCOMPARE(arguments.last(), QString("refs/changes/42/42/%1").arg(patchSet.patchSetNumber));
        const QString url = patchSet.url.isEmpty() ? server.url(GerritServer::UrlWithHttpUser)
                                                    + "/project" : patchSet.url;
        QCOMPARE(arguments.at(1), url);
        QVERIFY(!arguments.at(1).contains('*'));
    }
    QCOMPARE(actual, numbers);
    QCOMPARE(change->patchSets.first().approvals.size(), change->currentPatchSet.approvals.size());
    if (numbers.size() > 1)
        QVERIFY(change->patchSets.last().approvals.isEmpty());
}

void GerritModelTest::testApprovalsColumn_data()
{
    QTest::addColumn<QList<int>>("votes");
    QTest::addColumn<QString>("summary");

    QTest::newRow("highest-first") << QList<int>{2, 1, 1} << QString("C: +2");
    QTest::newRow("highest-middle") << QList<int>{1, 2, 1} << QString("C: +2");
    QTest::newRow("highest-last") << QList<int>{1, 1, 2} << QString("C: +2");
    QTest::newRow("negative-first") << QList<int>{-1, 2, -2} << QString("C: -2");
    QTest::newRow("negative-last") << QList<int>{2, -2, -1} << QString("C: -2");
}

void GerritModelTest::testApprovalsColumn()
{
    QFETCH(QList<int>, votes);
    QFETCH(QString, summary);

    GerritPatchSet patchSet;
    for (int vote : votes) {
        GerritApproval approval;
        approval.type = "Code-Review";
        approval.approval = vote;
        patchSet.approvals.append(approval);
    }
    QCOMPARE(patchSet.approvalsColumn(), summary);
}

void registerGerritModelTests(ExtensionSystem::IPlugin *plugin)
{
    plugin->addTest<GerritModelTest>();
}

#endif

} // Gerrit::Internal

#include "gerritmodel.moc"
