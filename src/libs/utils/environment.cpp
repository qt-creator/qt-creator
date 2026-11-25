// Copyright (C) 2016 The Qt Company Ltd.
// SPDX-License-Identifier: LicenseRef-Qt-Commercial OR GPL-3.0-only WITH Qt-GPL-exception-1.0

#include "environment.h"

#include "algorithm.h"
#include "filepath.h"
#include "fileutils.h"
#include "macroexpander.h"
#include "qtcassert.h"
#include "qtcprocess.h"
#include "store.h"
#include "stringutils.h"
#include "temporarydirectory.h"
#include "utilstr.h"

#include <QDir>
#include <QProcessEnvironment>
#include <QReadWriteLock>
#include <QSet>

/*!
    \class Utils::Environment
    \inmodule QtCreator

    \brief The Environment class sets \QC's system environment.
*/

namespace Utils {

static QReadWriteLock s_envMutex;
Q_GLOBAL_STATIC_WITH_ARGS(Environment, staticSystemEnvironment,
                          (QProcessEnvironment::systemEnvironment().toStringList()))
Q_GLOBAL_STATIC(QList<EnvironmentProvider>, environmentProviders)
Q_GLOBAL_STATIC(Environment::ListSeparatorProvider, listSepProvider);

Environment::Environment()
    : m_dict(HostOsInfo::hostOs())
{}

Environment::Environment(OsType osType)
    : m_dict(osType)
{}

Environment::Environment(const QStringList &env, OsType osType)
    : m_dict(osType)
{
    m_changeItems.append(NameValueDictionary(env, osType));
}

Environment::Environment(const NameValuePairs &nameValues)
{
    m_changeItems.append(NameValueDictionary(nameValues));
}

/*!
    Returns a complete environment without any variables. Unlike
    \c Environment(OsType), which only records changes to be applied
    to an environment determined later, it inherits nothing from the
    device it is used on.
*/
Environment Environment::emptyComplete(OsType osType)
{
    return Environment(NameValueDictionary(osType));
}

Environment::Environment(const NameValueDictionary &dict)
{
    m_dict.m_osType = dict.osType();
    m_changeItems.append(dict);
}

EnvironmentItems Environment::diff(const Environment &other, bool checkAppendPrepend) const
{
    const NameValueDictionary &dict = resolved();
    const NameValueDictionary &otherDict = other.resolved();
    return dict.diff(otherDict, checkAppendPrepend);
}

Environment::FindResult Environment::find(const QString &name) const
{
    const NameValueDictionary &dict = resolved();
    const auto it = dict.find(name);
    if (it == dict.end())
        return {};
    return Entry{it.key(), it.value(), it.enabled()};
}

void Environment::forEachEntry(const std::function<void(const QString &, const QString &, bool)> &callBack) const
{
    const NameValueDictionary &dict = resolved();
    for (auto it = dict.m_values.constBegin(); it != dict.m_values.constEnd(); ++it)
        callBack(it.key().name, it.value().first, it.value().second);
}

bool Environment::operator==(const Environment &other) const
{
    const NameValueDictionary &dict = resolved();
    const NameValueDictionary &otherDict = other.resolved();
    return dict == otherDict;
}

QString Environment::value(const QString &key) const
{
    const NameValueDictionary &dict = resolved();
    return dict.value(key);
}

QString Environment::value_or(const QString &key, const QString &defaultValue) const
{
    const NameValueDictionary &dict = resolved();
    return dict.hasKey(key) ? dict.value(key) : defaultValue;
}

bool Environment::hasKey(const QString &key) const
{
    const NameValueDictionary &dict = resolved();
    return dict.hasKey(key);
}

bool Environment::hasChanges() const
{
    const NameValueDictionary &dict = resolved();
    return dict.size() != 0;
}

/*!
    Returns whether this environment holds all variables, not just changes.
*/
bool Environment::isComplete() const
{
    return anyOf(m_changeItems, [](const Item &item) {
        return item.index() == SetSystemEnvironment || item.index() == SetFixedDictionary;
    });
}

/*!
    Returns the changes this environment makes to the environment it is
    applied to. The environment must not be complete. Each variable gets at
    most one SetEnabled or Unset item.

    A Prepend or Append to a variable that an earlier change sets is merged
    into that value. If an earlier change unsets the variable, the Prepend or
    Append becomes a plain set. Otherwise it stays a separate item, and the
    receiver applies it to its own value of the variable.
*/
EnvironmentItems Environment::changeItems() const
{
    QTC_ASSERT(!isComplete(), return {});

    const Qt::CaseSensitivity cs = osType() == OsTypeWindows ? Qt::CaseInsensitive
                                                             : Qt::CaseSensitive;
    EnvironmentItems result;
    const auto indexOfSet = [&](const QString &key) {
        return Utils::indexOf(result, [&](const EnvironmentItem &item) {
            return item.operation != EnvironmentItem::Prepend
                && item.operation != EnvironmentItem::Append
                && item.name.compare(key, cs) == 0;
        });
    };
    const auto set = [&](const QString &key, const QString &value, bool enabled) {
        Utils::erase(result, [&](const EnvironmentItem &item) {
            return item.name.compare(key, cs) == 0;
        });
        result.append({key, value, enabled ? EnvironmentItem::SetEnabled
                                           : EnvironmentItem::Unset});
    };
    const auto addToList = [&](const QString &key, const QString &value, bool prepend,
                               PathSeparator sep) {
        const int index = indexOfSet(key);
        if (index < 0) {
            result.append({key, value, prepend ? EnvironmentItem::Prepend
                                               : EnvironmentItem::Append});
            return;
        }
        EnvironmentItem &item = result[index];
        if (item.operation != EnvironmentItem::SetEnabled) {
            item = {key, value};
        } else if (prepend) {
            const QString toPrepend = value + listSeparator(key, sep);
            if (!item.value.startsWith(toPrepend))
                item.value.prepend(toPrepend);
        } else {
            const QString toAppend = listSeparator(key, sep) + value;
            if (!item.value.endsWith(toAppend))
                item.value.append(toAppend);
        }
    };

    const auto knownValues = [&] {
        NameValueDictionary known(osType());
        for (const EnvironmentItem &item : std::as_const(result)) {
            if (item.operation == EnvironmentItem::SetEnabled)
                known.set(item.name, item.value);
        }
        return known;
    };
    const auto expanded = [&](const QString &value) {
        NameValueDictionary known = knownValues();
        const QString name = "value";
        EnvironmentItem{name, value}.apply(&known);
        return known.value(name);
    };

    for (const Item &item : std::as_const(m_changeItems)) {
        switch (item.index()) {
        case SetValue: {
            const auto &[key, value, enabled] = std::get<SetValue>(item);
            set(key, value, enabled);
            break;
        }
        case SetFallbackValue: {
            const auto &[key, value] = std::get<SetFallbackValue>(item);
            set(key, value, true);
            break;
        }
        case UnsetValue:
            set(std::get<UnsetValue>(item), {}, false);
            break;
        case PrependOrSet: {
            const auto &[key, value, sep] = std::get<PrependOrSet>(item);
            addToList(key, value, true, sep);
            break;
        }
        case AppendOrSet: {
            const auto &[key, value, sep] = std::get<AppendOrSet>(item);
            addToList(key, value, false, sep);
            break;
        }
        case Modify:
            for (const EnvironmentItem &change : std::get<Modify>(item)) {
                switch (change.operation) {
                case EnvironmentItem::SetEnabled:
                    set(change.name, expanded(change.value), true);
                    break;
                case EnvironmentItem::SetDisabled:
                case EnvironmentItem::Unset:
                    set(change.name, {}, false);
                    break;
                case EnvironmentItem::Prepend:
                case EnvironmentItem::Append: {
                    const int index = indexOfSet(change.name);
                    if (index < 0) {
                        addToList(change.name, expanded(change.value),
                                  change.operation == EnvironmentItem::Prepend,
                                  PathSeparator::Auto);
                        break;
                    }
                    NameValueDictionary known = knownValues();
                    change.apply(&known);
                    EnvironmentItem &existing = result[index];
                    existing = {existing.name, known.value(existing.name)};
                    break;
                }
                case EnvironmentItem::Comment:
                    break;
                }
            }
            break;
        case SetupEnglishOutput:
            set("LC_MESSAGES", "en_US.UTF-8", true);
            set("LANGUAGE", "en_US:en", true);
            break;
        }
    }
    return result;
}

OsType Environment::osType() const
{
    return m_dict.m_osType;
}

QStringList Environment::toStringList() const
{
    const NameValueDictionary &dict = resolved();
    return dict.toStringList();
}

QProcessEnvironment Environment::toProcessEnvironment() const
{
    QProcessEnvironment result;
    for (const auto &[key, _, enabled] : resolved()) {
        if (enabled)
            result.insert(key, expandedValueForKey(key));
    }
    return result;
}

void Environment::appendOrSetPath(const FilePath &value)
{
    QTC_CHECK(value.osType() == m_dict.m_osType);
    if (value.isEmpty())
        return;
    appendOrSet("PATH", value.nativePath());
}

void Environment::prependOrSetPath(const FilePath &value)
{
    QTC_CHECK(value.osType() == m_dict.m_osType);
    if (value.isEmpty())
        return;
    prependOrSet("PATH", value.nativePath());
}

void Environment::prependOrSetPath(const QString &directories)
{
    prependOrSet("PATH", directories);
}

void Environment::appendOrSet(const QString &key, const QString &value, PathSeparator sep)
{
    addItem(Item{std::in_place_index_t<AppendOrSet>(), key, value, sep});
}

void Environment::prependOrSet(const QString &key, const QString &value, PathSeparator sep)
{
    addItem(Item{std::in_place_index_t<PrependOrSet>(), key, value, sep});
}

void Environment::prependOrSetLibrarySearchPath(const FilePath &value)
{
    QTC_CHECK(value.osType() == osType());
    switch (osType()) {
    case OsTypeWindows: {
        prependOrSet("PATH", value.nativePath());
        break;
    }
    case OsTypeMac: {
        const QString nativeValue = value.nativePath();
        prependOrSet("DYLD_LIBRARY_PATH", nativeValue);
        prependOrSet("DYLD_FRAMEWORK_PATH", nativeValue);
        break;
    }
    case OsTypeLinux:
    case OsTypeFreeBSD:
    case OsTypeOpenBSD:
    case OsTypeNetBSD:
    case OsTypeOtherUnix: {
        prependOrSet("LD_LIBRARY_PATH", value.nativePath());
        break;
    }
    default:
        break;
    }
}

void Environment::prependOrSetLibrarySearchPaths(const FilePaths &values)
{
    reverseForeach(values, [this](const FilePath &value) {
        prependOrSetLibrarySearchPath(value);
    });
}

/*!
    Returns \QC's system environment.

    This can be different from the system environment that \QC started in if the
    user changed it in \uicontrol Preferences > \uicontrol Environment >
    \uicontrol System > \uicontrol Environment.

    \sa originalSystemEnvironment()
*/

Environment Environment::systemEnvironment()
{
    QReadLocker lock(&s_envMutex);
    return *staticSystemEnvironment();
}

/*!
    Returns \QC's original system environment.

    This is the full, unmodified environment that \QC was started with.
    Use this environment to start processes that are built alongside \QC
    and thus have the same library dependencies. This is particularly
    relevant if \QC was started via Squish or another instance of \QC,
    i.e. in testing or development contexts.
    For all other processes, use \l systemEnvironment() or more specialized
    variants such as the build environment, if applicable.
*/
const Environment &Environment::originalSystemEnvironment()
{
    static const Environment env(QProcessEnvironment::systemEnvironment().toStringList());
    return env;
}

void Environment::setupEnglishOutput()
{
    addItem(Item{std::in_place_index_t<SetupEnglishOutput>()});
}

using SearchResultCallback = std::function<IterationPolicy(const FilePath &)>;

QString Environment::expandedValueForKey(const QString &key) const
{
    const NameValueDictionary &dict = resolved();
    return expandVariables(dict.value(key));
}

FilePath Environment::searchInPath(const QString &executable,
                                   const FilePaths &additionalDirs,
                                   const FilePathPredicate &filter,
                                   FilePath::MatchScope scope,
                                   const FilePath &anchor) const
{
    const FilePath exec = FilePath::fromUserInput(expandVariables(executable));
    const FilePaths dirs = (anchor.isEmpty() ? path() : mappedPath(anchor)) + additionalDirs;
    return exec.searchInDirectories(dirs, filter, scope);
}

FilePaths Environment::path() const
{
    return pathListValue("PATH");
}

// The entries are paths on the device of \a anchor already, not host paths
// to be mapped there, so they only get its scheme and host.
FilePaths Environment::mappedPath(const FilePath &anchor) const
{
    return transform(path(), [&anchor](const FilePath &fp) {
        return anchor.withNewPath(fp.path());
    });
}

FilePaths Environment::pathListValue(const QString &varName) const
{
    return pathListFromValue(expandedValueForKey(varName), osType());
}

void Environment::setPathListValue(const QString &varName, const FilePaths &paths)
{
    set(varName, valueFromPathList(paths, osType()));
}

QString Environment::valueFromPathList(const FilePaths &paths, OsType osType)
{
    return paths.toUserOutput(OsSpecificAspects::pathListSeparator(osType));
}

FilePaths Environment::pathListFromValue(const QString &value, OsType osType)
{
    const QStringList pathComponents
        = value.split(OsSpecificAspects::pathListSeparator(osType), Qt::SkipEmptyParts);
    return transform(pathComponents, &FilePath::fromUserInput);
}

void Environment::modifySystemEnvironment(const EnvironmentItems &list)
{
    QWriteLocker lock(&s_envMutex);
    staticSystemEnvironment->modify(list);
}

void Environment::setSystemEnvironment(const Environment &environment)
{
    QWriteLocker lock(&s_envMutex);
    *staticSystemEnvironment = environment;
}

Environment::ListSeparatorProvider Environment::listSeparatorProvider()
{
    QReadLocker lock(&s_envMutex);
    return *listSepProvider;
}

void Environment::setListSeparatorProvider(const ListSeparatorProvider &provider)
{
    QWriteLocker lock(&s_envMutex);
    *listSepProvider = provider;
}

/** Expand environment variables in a string.
 *
 * Environment variables are accepted in the following forms:
 * $SOMEVAR, ${SOMEVAR} on Unix and %SOMEVAR% on Windows.
 * No escapes and quoting are supported.
 * If a variable is not found, it is not substituted.
 */
QString Environment::expandVariables(const QString &input) const
{
    const NameValueDictionary &dict = resolved();

    QString result = input;

    if (osType() == OsTypeWindows) {
        for (int vStart = -1, i = 0; i < result.size(); ) {
            if (result.at(i++) == '%') {
                if (vStart > 0) {
                    const auto it = dict.findKey(result.mid(vStart, i - vStart - 1));
                    if (it != dict.m_values.constEnd()) {
                        result.replace(vStart - 1, i - vStart + 1, it->first);
                        i = vStart - 1 + it->first.size();
                        vStart = -1;
                    } else {
                        vStart = i;
                    }
                } else {
                    vStart = i;
                }
            }
        }
    } else {
        enum { BASE, OPTIONALVARIABLEBRACE, VARIABLE, BRACEDVARIABLE } state = BASE;
        int vStart = -1;

        for (int i = 0; i < result.size();) {
            QChar c = result.at(i++);
            if (state == BASE) {
                if (c == '$')
                    state = OPTIONALVARIABLEBRACE;
            } else if (state == OPTIONALVARIABLEBRACE) {
                if (c == '{') {
                    state = BRACEDVARIABLE;
                    vStart = i;
                } else if (c.isLetterOrNumber() || c == '_') {
                    state = VARIABLE;
                    vStart = i - 1;
                } else {
                    state = BASE;
                }
            } else if (state == BRACEDVARIABLE) {
                if (c == '}') {
                    const QString key = result.mid(vStart, i - 1 - vStart);
                    const Environment::FindResult res = find(key);
                    if (res) {
                        result.replace(vStart - 2, i - vStart + 2, res->value);
                        i = vStart - 2 + res->value.size();
                    }
                    state = BASE;
                }
            } else if (state == VARIABLE) {
                if (!c.isLetterOrNumber() && c != '_') {
                    const QString key = result.mid(vStart, i - vStart - 1);
                    const Environment::FindResult res = find(key);
                    if (res) {
                        result.replace(vStart - 1, i - vStart, res->value);
                        i = vStart - 1 + res->value.size();
                    }
                    state = BASE;
                }
            }
        }
        if (state == VARIABLE) {
            const Environment::FindResult res = find(result.mid(vStart));
            if (res)
                result.replace(vStart - 1, result.size() - vStart + 1, res->value);
        }
    }
    return result;
}

FilePath Environment::expandVariables(const FilePath &variables) const
{
    return FilePath::fromUserInput(expandVariables(variables.toUrlishString()));
}

QStringList Environment::expandVariables(const QStringList &variables) const
{
    return transform(variables, [this](const QString &i) { return expandVariables(i); });
}

NameValueDictionary Environment::toDictionary() const
{
    const NameValueDictionary &dict = resolved();
    return dict;
}

void EnvironmentProvider::addProvider(EnvironmentProvider &&provider)
{
    environmentProviders->append(std::move(provider));
}

const QList<EnvironmentProvider> EnvironmentProvider::providers()
{
    return *environmentProviders;
}

std::optional<EnvironmentProvider> EnvironmentProvider::provider(const QByteArray &id)
{
    const int index = indexOf(*environmentProviders, equal(&EnvironmentProvider::id, id));
    if (index >= 0)
        return std::make_optional(environmentProviders->at(index));
    return std::nullopt;
}

void Environment::addItem(const Item &item)
{
    m_dict.clear();
    m_changeItems.append(item);
}

void Environment::set(const QString &key, const QString &value, bool enabled)
{
    addItem(Item{std::in_place_index_t<SetValue>(),
                 std::tuple<QString, QString, bool>{key, value, enabled}});
}

void Environment::setFallback(const QString &key, const QString &value)
{
    addItem(Item{std::in_place_index_t<SetFallbackValue>(),
                 std::tuple<QString, QString>{key, value}});
}

void Environment::unset(const QString &key)
{
    addItem(Item{std::in_place_index_t<UnsetValue>(), key});
}

void Environment::modify(const EnvironmentItems &items)
{
    addItem(Item{std::in_place_index_t<Modify>(), items});
}

void Environment::prependToPath(const FilePaths &values)
{
    m_dict.clear();
    for (int i = values.size(); --i >= 0; ) {
        const FilePath value = values.at(i);
        m_changeItems.append(Item{std::in_place_index_t<PrependOrSet>(),
                                  QString("PATH"),
                                  value.nativePath(),
                                  PathSeparator::Auto});
    }
}

void Environment::appendToPath(const FilePaths &values)
{
    m_dict.clear();
    for (const FilePath &value : values) {
        m_changeItems.append(Item{std::in_place_index_t<AppendOrSet>(),
                                  QString("PATH"),
                                  value.nativePath(),
                                  PathSeparator::Auto});
    }
}

const NameValueDictionary &Environment::resolved() const
{
    if (m_dict.size() != 0)
        return m_dict;

    m_fullDict = false;
    for (const Item &item : std::as_const(m_changeItems)) {
        switch (item.index()) {
        case SetSystemEnvironment:
            m_dict = Environment::systemEnvironment().toDictionary();
            m_fullDict = true;
            break;
        case SetFixedDictionary: {
            const auto dict = std::get_if<SetFixedDictionary>(&item);
            if (QTC_GUARD(dict)) {
                m_dict = *dict;
                m_fullDict = true;
            }
            break;
        }
        case SetValue: {
            const auto setvalue = std::get_if<SetValue>(&item);
            if (QTC_GUARD(setvalue)) {
                auto [key, value, enabled] = *setvalue;
                m_dict.set(key, value, enabled);
            }
            break;
        }
        case SetFallbackValue: {
            const auto fallbackvalue = std::get_if<SetFallbackValue>(&item);
            if (QTC_GUARD(fallbackvalue)) {
                auto [key, value] = *fallbackvalue;
                if (m_fullDict) {
                    if (m_dict.value(key).isEmpty())
                        m_dict.set(key, value, true);
                } else {
                    QTC_ASSERT(false, qDebug() << "operating on partial dictionary" << key << value);
                    m_dict.set(key, value, true);
                }
            }
            break;
        }
        case UnsetValue: {
            const auto unsetvalue = std::get_if<UnsetValue>(&item);
            if (QTC_GUARD(unsetvalue))
                m_dict.unset(*unsetvalue);
            break;
        }
        case PrependOrSet: {
            const auto prependorset = std::get_if<PrependOrSet>(&item);
            if (QTC_GUARD(prependorset)) {
                auto [key, value, sep] = *prependorset;
                QTC_ASSERT(!key.contains('='), return m_dict);
                const auto it = m_dict.findKey(key);
                if (it == m_dict.m_values.end()) {
                    m_dict.m_values.insert(DictKey(key, m_dict.nameCaseSensitivity()), {value, true});
                } else {
                    // Prepend unless it is already there
                    const QString toPrepend = value + listSeparator(key, sep);
                    if (!it.value().first.startsWith(toPrepend))
                        it.value().first.prepend(toPrepend);
                }
            }
            break;
        }
        case AppendOrSet: {
            const auto appendorset = std::get_if<AppendOrSet>(&item);
            if (QTC_GUARD(appendorset)) {
                auto [key, value, sep] = *appendorset;
                QTC_ASSERT(!key.contains('='), return m_dict);
                const auto it = m_dict.findKey(key);
                if (it == m_dict.m_values.end()) {
                    m_dict.m_values.insert(DictKey(key, m_dict.nameCaseSensitivity()), {value, true});
                } else {
                    // Append unless it is already there
                    const QString toAppend = listSeparator(key, sep) + value;
                    if (!it.value().first.endsWith(toAppend))
                        it.value().first.append(toAppend);
                }
            }
            break;
        }
        case Modify: {
            const auto modify = std::get_if<Modify>(&item);
            if (QTC_GUARD(modify)) {
                EnvironmentItems items = *modify;
                m_dict.modify(items);
            }
            break;
        }
        case SetupEnglishOutput:
            m_dict.set("LC_MESSAGES", "en_US.UTF-8");
            m_dict.set("LANGUAGE", "en_US:en");
            break;
        }
    }

    return m_dict;
}

Environment Environment::appliedToEnvironment(const Environment &base) const
{
    Environment res = base;
    res.m_dict.clear();
    res.m_changeItems.append(m_changeItems);
    return res;
}

QChar Environment::pathListSeparator(PathSeparator sep) const
{
    if (sep == PathSeparator::Semicolon)
        return QLatin1Char(';');
    else if (sep == PathSeparator::Colon)
        return QLatin1Char(':');
    return OsSpecificAspects::pathListSeparator(osType());
}

QString Environment::listSeparator(const QString &varName, PathSeparator sep) const
{
    QReadLocker lock(&s_envMutex);
    if (listSepProvider && *listSepProvider) {
        if (const auto s = (*listSepProvider)(varName))
            return *s;
    }
    return pathListSeparator(sep);
}

QString Environment::listSeparator(const QString &varName, OsType osType)
{
    QReadLocker lock(&s_envMutex);
    if (listSepProvider && *listSepProvider) {
        if (const auto s = (*listSepProvider)(varName))
            return *s;
    }
    return OsSpecificAspects::pathListSeparator(osType);
}

/*!
    Returns the value of \a key in \QC's modified system environment.
    \sa Utils::Environment::systemEnvironment
    \sa qEnvironmentVariable
*/
QString qtcEnvironmentVariable(const QString &key)
{
    return Environment::systemEnvironment().value(key);
}

/*!
    Returns the value of \a key in \QC's modified system environment if it is set,
    or otherwise \a defaultValue.
    \sa Utils::Environment::systemEnvironment
    \sa qEnvironmentVariable
*/
QString qtcEnvironmentVariable(const QString &key, const QString &defaultValue)
{
    if (Environment::systemEnvironment().hasKey(key))
        return Environment::systemEnvironment().value(key);
    return defaultValue;
}

/*!
    Returns if the environment variable \a key is set \QC's modified system environment.
    \sa Utils::Environment::systemEnvironment
    \sa qEnvironmentVariableIsSet
*/
bool qtcEnvironmentVariableIsSet(const QString &key)
{
    return Environment::systemEnvironment().hasKey(key);
}

/*!
    Returns if the environment variable \a key is not set or empty in \QC's modified system
    environment.
    \sa Utils::Environment::systemEnvironment
    \sa qEnvironmentVariableIsEmpty
*/
bool qtcEnvironmentVariableIsEmpty(const QString &key)
{
    return Environment::systemEnvironment().value(key).isEmpty();
}

/*!
    Returns the value of \a key in \QC's modified system environment, converted to an int.
    If \a ok is not null, sets \c{*ok} to true or false depending on the success of the conversion
    \sa Utils::Environment::systemEnvironment
    \sa qEnvironmentVariableIntValue
*/
int qtcEnvironmentVariableIntValue(const QString &key, bool *ok)
{
    return Environment::systemEnvironment().value(key).toInt(ok);
}

void EnvironmentChanges::setFile(const FilePath &file, bool isScript)
{
    if (m_file == file && m_isScript == isScript)
        return;
    m_file = file;
    m_isScript = isScript;
    m_itemsFromFile.reset();
}

EnvironmentChanges::EnvironmentChanges(const EnvironmentItems &items)
    : m_itemsFromUser(items)
{
}

EnvironmentItems EnvironmentChanges::itemsFromFile() const
{
    if (m_file.isEmpty())
        return {};

    if (m_itemsFromFile) {
        if (m_itemsFromFile->first == m_file.lastModified())
            return m_itemsFromFile->second;
    }

    EnvironmentItems theItems;

    if (m_isScript) {
        const Result<Environment> sourcedEnv = m_file.sourcedDeviceEnvironment();
        if (!sourcedEnv) {
            qWarning() << sourcedEnv.error();
            return {};
        }
        theItems
            = Utils::filtered(Environment().diff(*sourcedEnv, true), [](const EnvironmentItem &ei) {
                  return ei.name != "PWD" && ei.name != "SHLVL" && ei.name != "_";
              });

        // Change "set" to "prepend" for known list variables, as that information is not preserved
        // by the script.
        // A conceptually cleaner way of achieving this would be to pass in a base environment
        // with these variables set to dummy values. Then we could form a diff and even
        // differentiate between append and prepend.
        const Qt::CaseSensitivity caseSensitivity = sourcedEnv->osType() == OsTypeWindows
            ? Qt::CaseInsensitive : Qt::CaseSensitive;
        theItems = Utils::transform(theItems, [caseSensitivity](EnvironmentItem ei) {
            // TODO: Re-use logic in EnvironmentModel::currentEntryIsPathList()
            if (ei.operation == EnvironmentItem::SetEnabled
                && (ei.name == "LD_LIBRARY_PATH" || ei.name.compare("PATH", caseSensitivity) == 0)) {
                ei.operation = EnvironmentItem::Prepend;
            }
            return ei;
        });
    } else {
        const auto contents = m_file.fileContents();
        if (!contents) {
            qWarning() << contents.error();
            return {};
        }
        theItems = EnvironmentItem::fromStringList(
            QString::fromUtf8(normalizeNewlines(*contents)).split('\n', Qt::SkipEmptyParts));
    }

    m_itemsFromFile.emplace(m_file.lastModified(), theItems);
    return m_itemsFromFile->second;
}

void EnvironmentChanges::setUserItemOpAt(int pos, EnvironmentItem::Operation op)
{
    m_itemsFromUser[pos].operation = op;
}

void EnvironmentChanges::transformUserItems(const std::function<void (EnvironmentItem &)> &modifier)
{
    for (EnvironmentItem &item : m_itemsFromUser)
        modifier(item);
}

static Key userItemsKey() { return "UserItems"; }
static Key fileKey() { return "File"; }
static Key isScriptKey() { return "IsScript"; }
static Key timeStampKey() { return "TimeStamp"; }
static Key fileItemsKey() { return "FileItems"; }

QVariant EnvironmentChanges::toVariant() const
{
    if (m_itemsFromUser.isEmpty() && m_file.isEmpty())
        return {};
    Store store{
        std::make_pair(userItemsKey(), EnvironmentItem::toStringList(m_itemsFromUser)),
        std::make_pair(fileKey(), m_file.toSettings()),
        std::make_pair(isScriptKey(), m_isScript)};

    // Not strictly necessary, but saves file I/O.
    if (m_itemsFromFile && m_itemsFromFile->first == m_file.lastModified()) {
        store.insert(timeStampKey(), m_itemsFromFile->first);
        store.insert(fileItemsKey(), EnvironmentItem::toStringList(m_itemsFromFile->second));
    }
    return variantFromStore(store);
}

void EnvironmentChanges::fromVariant(const QVariant &v)
{
    if (v.typeId() == QMetaType::QVariantList || v.typeId() == QMetaType::QStringList
        || v.typeId() == QMetaType::QString) { // backward compat
        m_itemsFromUser = EnvironmentItem::fromStringList(v.toStringList());
    } else {
        const Store store = storeFromVariant(v);
        m_itemsFromUser = EnvironmentItem::fromStringList(store.value(userItemsKey()).toStringList());
        const FilePath file = FilePath::fromSettings(store.value(fileKey()));
        const QVariant isScriptVariant = store.value(isScriptKey());

        // Backwards compat
        const bool isScript = isScriptVariant.isValid()
            ? isScriptVariant.toBool() : file.hasSuffix(u"sh") || file.hasSuffix(u"bat");

        setFile(file, isScript);
        if (!m_file.isEmpty()) {
            const QVariant timeStampVariant = store.value(timeStampKey());
            if (timeStampVariant.isValid()) {
                QDateTime timeStamp = timeStampVariant.toDateTime();
                if (timeStamp == m_file.lastModified()) {
                    m_itemsFromFile.emplace(
                        timeStamp,
                        EnvironmentItem::fromStringList(store.value(fileItemsKey()).toStringList()));
                }
            }
        }
    }
}

EnvironmentChanges EnvironmentChanges::createFromVariant(const QVariant &v)
{
    EnvironmentChanges env;
    env.fromVariant(v);
    return env;
}

void EnvironmentChanges::modifyEnvironment(Environment &baseEnv, MacroExpander *expander) const
{
    if (!expander) {
        baseEnv.modify(itemsFromFile());
        baseEnv.modify(m_itemsFromUser);
        return;
    }
    const auto transformer = [&](const EnvironmentItems &list) {
        if (expander) {
            return EnvironmentItem::fromStringList(
                transform(EnvironmentItem::toStringList(list), [&](const QString &v) {
                    return expander->expand(v);
                }));
        }
        return list;
    };
    const EnvironmentItems fileItems = EnvironmentItems::fromList(transformer(itemsFromFile()));
    const EnvironmentItems userItems = EnvironmentItems::fromList(transformer(m_itemsFromUser));
    baseEnv.modify(fileItems);
    baseEnv.modify(userItems);
}

QString EnvironmentChanges::toShortSummary(MacroExpander *expander, bool multiLine) const
{
    if (m_itemsFromUser.isEmpty() && itemsFromFile().isEmpty())
        return Tr::tr("No changes to apply.");
    Environment env = Environment::emptyComplete(HostOsInfo::hostOs());
    modifyEnvironment(env, expander);
    return env.toStringList().join(QLatin1String(multiLine ? "\n" : "; "));
}

void EnvironmentChanges::clear()
{
    m_itemsFromUser.clear();
    setFile({}, false);
}

Result<Environment> getUnixEnvironment(
    const FilePath &envCommand, OsType osType, const FilePath &scriptToSource)
{
    char separator = '\0';
    Process getEnvProc;
    if (!scriptToSource.isEmpty()) {
        getEnvProc.setCommand(
            {envCommand,
             {"-i",
              "sh",
              "-c",
              QString::fromLatin1(". %1 >/dev/null && env -0").arg(scriptToSource.path())}});
    } else {
        getEnvProc.setCommand({envCommand, {"-0"}});
    }
    using namespace std::chrono;
    getEnvProc.runBlocking(5s);

    if (getEnvProc.result() != ProcessResult::FinishedWithSuccess) {
        qDebug() << "Failed to get environment variables from device:"
                 << getEnvProc.verboseExitMessage()
                 << "Trying again without -0 option";
        separator = '\n';
        if (!scriptToSource.isEmpty()) {
            getEnvProc.setCommand(
                {envCommand,
                 {"-i",
                  "sh",
                  "-c",
                  QString::fromLatin1(". %1 >/dev/null && env").arg(scriptToSource.path())}});
        } else {
            getEnvProc.setCommand({envCommand, {}});
        }
        getEnvProc.runBlocking(5s);
    }
    if (getEnvProc.result() != ProcessResult::FinishedWithSuccess) {
        return ResultError(
            //: %1 = error message
            Tr::tr("Failed to get environment variables from device: %1")
                .arg(getEnvProc.verboseExitMessage()));
    }

    return Environment(getEnvProc.cleanedStdOut().split(separator, Qt::SkipEmptyParts), osType);
}

Result<Environment> getEnvironmentFromBatFile(const FilePath &batFile)
{
    const QString marker = "__QTC__";
    TempFileSaver saver(TemporaryDirectory::masterDirectoryPath() + "/XXXXXX.bat");
    const QString call = "call " + ProcessArgs::quoteArg(batFile.nativePath());
    saver.write(call.toLocal8Bit());
    saver.write("\r\n");
    saver.write(QByteArray("@echo " + marker.toLocal8Bit() + "\r\n"));
    saver.write("set\r\n");
    saver.write(QByteArray("@echo " + marker.toLocal8Bit() + "\r\n"));
    if (const Result<> &res = saver.finalize(); !res) {
        return ResultError(
            //: %1 = batch file path, %2 = error message
            Tr::tr("Failed to get environment variables from \"%1\": %2")
                .arg(batFile.toUserOutput(), res.error()));
    }

    Process run;
    const Environment inEnv = Environment::systemEnvironment();
    run.setEnvironment(inEnv);
    const FilePath cmdPath = FilePath{}.findCmdExe(inEnv);
    CommandLine cmd(cmdPath, {"/c", saver.filePath().nativePath()});
    run.setUtf8Codec();
    run.setCommand(cmd);
    using namespace std::chrono;
    run.runBlocking(5s);
    if (run.result() != ProcessResult::FinishedWithSuccess) {
        return ResultError(
            //: %1 = batch file path, %2 = error message
            Tr::tr("Failed to get environment variables from \"%1\": %2")
                .arg(
                    batFile.toUserOutput(),
                    run.exitMessage(Process::FailureMessageFormat::WithStdErr)));
    }

    const QString stdOut = run.cleanedStdOut();
    int start = stdOut.indexOf(marker);
    if (start == -1) {
        //: %1 = batch file path
        return ResultError(
            Tr::tr("Failed to get environment variables from \"%1\": Unexpected output")
                .arg(batFile.toUserOutput()));
    }
    start += marker.size();
    const int end = stdOut.indexOf(marker, start);
    if (end == -1) {
        return ResultError(
            //: %1 = batch file path
            Tr::tr("Failed to get environment variables from \"%1\": Unexpected output")
                .arg(batFile.toUserOutput()));
    }
    const QString output = stdOut.mid(start, end - start);
    const Environment outEnv(output.split('\n', Qt::SkipEmptyParts), OsTypeWindows);

    Environment resultEnv = Environment::emptyComplete(OsTypeWindows);
    resultEnv.modify(inEnv.diff(outEnv, true));
    return resultEnv;
}

} // namespace Utils
