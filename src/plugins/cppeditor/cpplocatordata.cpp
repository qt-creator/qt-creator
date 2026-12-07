// Copyright (C) 2016 The Qt Company Ltd.
// SPDX-License-Identifier: LicenseRef-Qt-Commercial OR GPL-3.0-only WITH Qt-GPL-exception-1.0

#include "cpplocatordata.h"

#include "searchsymbols.h"

#include <cplusplus/CppDocument.h>

#include <utils/stringtable.h>

#include <QHash>
#include <QMutex>

using namespace Utils;

namespace CppEditor {

using namespace Internal;

enum { MaxPendingDocuments = 10 };

class CppLocatorData::Private
{
public:
    // Ensure to protect every call to this method with m_pendingDocumentsMutex
    void flushPendingDocument(bool force);

    SearchSymbols m_search;
    QHash<FilePath, IndexItem::Ptr> m_infosByFile;

    QMutex m_pendingDocumentsMutex;
    QList<CPlusPlus::Document::Ptr> m_pendingDocuments;
};

CppLocatorData::CppLocatorData()
    : d(new Private)
{
    d->m_search.setSymbolsToSearchFor(SymbolType::Enums |
                                      SymbolType::Classes |
                                      SymbolType::Functions |
                                      SymbolType::TypeAliases);
    d->m_pendingDocuments.reserve(MaxPendingDocuments);
}

CppLocatorData::~CppLocatorData()
{
    delete d;
}

void CppLocatorData::filterAllFiles(IndexItem::Visitor func) const
{
    filterFiles([](const FilePath &) { return true; }, func);
}

void CppLocatorData::filterFiles(const std::function<bool(const FilePath &)> &fileFilter,
                                 IndexItem::Visitor func) const
{
    QMutexLocker locker(&d->m_pendingDocumentsMutex);
    d->flushPendingDocument(true);
    const QHash<FilePath, IndexItem::Ptr> infosByFile = d->m_infosByFile;
    locker.unlock();
    for (const auto &[file, entries] : infosByFile.asKeyValueRange()) {
        if (fileFilter(file) && entries->visitAllChildren(func) == IndexItem::Break)
            return;
    }
}

QList<IndexItem::Ptr> CppLocatorData::findSymbols(IndexItem::ItemType type,
                                                  const QString &symbolName) const
{
    QList<IndexItem::Ptr> matches;
    filterAllFiles([&](const IndexItem::Ptr &info) {
        if (info->type() & type) {
            if (info->symbolName() == symbolName || info->scopedSymbolName() == symbolName)
                matches << info;
        }
        if (info->type() & IndexItem::Enum)
            return IndexItem::Continue;
        return IndexItem::Recurse;
    });
    return matches;
}

void CppLocatorData::onDocumentUpdated(const CPlusPlus::DocumentPtr &document)
{
    QMutexLocker locker(&d->m_pendingDocumentsMutex);

    bool isPending = false;
    for (int i = 0, ei = d->m_pendingDocuments.size(); i < ei; ++i) {
        const CPlusPlus::Document::Ptr &doc = d->m_pendingDocuments.at(i);
        if (doc->filePath() == document->filePath()) {
            isPending = true;
            if (document->revision() >= doc->revision())
                d->m_pendingDocuments[i] = document;
            break;
        }
    }

    if (!isPending && !document->filePath().hasSuffix(u"moc"))
        d->m_pendingDocuments.append(document);

    d->flushPendingDocument(false);
}

void CppLocatorData::onAboutToRemoveFiles(const FilePaths &files)
{
    if (files.isEmpty())
        return;

    QMutexLocker locker(&d->m_pendingDocumentsMutex);

    for (const FilePath &file : files) {
        d->m_infosByFile.remove(file);

        for (int i = 0; i < d->m_pendingDocuments.size(); ++i) {
            if (d->m_pendingDocuments.at(i)->filePath() == file) {
                d->m_pendingDocuments.remove(i);
                break;
            }
        }
    }

    StringTable::scheduleGC();
    d->flushPendingDocument(false);
}

void CppLocatorData::Private::flushPendingDocument(bool force)
{
    // TODO: move this off the UI thread and into a future.
    if (!force && m_pendingDocuments.size() < MaxPendingDocuments)
        return;
    if (m_pendingDocuments.isEmpty())
        return;

    for (CPlusPlus::Document::Ptr doc : std::as_const(m_pendingDocuments))
        m_infosByFile.insert(doc->filePath().intern(), m_search(doc));

    m_pendingDocuments.clear();
    m_pendingDocuments.reserve(MaxPendingDocuments);
}

} // namespace CppEditor
