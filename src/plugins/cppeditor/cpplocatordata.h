// Copyright (C) 2016 The Qt Company Ltd.
// SPDX-License-Identifier: LicenseRef-Qt-Commercial OR GPL-3.0-only WITH Qt-GPL-exception-1.0

#pragma once

#include "cppeditor_global.h"
#include "indexitem.h"

#include <cplusplus/cppfwd.h>

#include <utils/filepath.h>

#include <QObject>

#include <functional>

namespace CppEditor {

namespace Internal { class CppModelManagerPrivate; }

class CPPEDITOR_EXPORT CppLocatorData : public QObject
{
    Q_OBJECT

    // Only one instance, created by the CppModelManager.
    CppLocatorData();
    friend class Internal::CppModelManagerPrivate;

public:
    ~CppLocatorData() override;

    void filterAllFiles(IndexItem::Visitor func) const;

    // Visits the entries of only those files that fileFilter accepts.
    void filterFiles(const std::function<bool(const Utils::FilePath &)> &fileFilter,
                     IndexItem::Visitor func) const;

    QList<IndexItem::Ptr> findSymbols(IndexItem::ItemType type, const QString &symbolName) const;

public slots:
    void onDocumentUpdated(const CPlusPlus::DocumentPtr &document);
    void onAboutToRemoveFiles(const Utils::FilePaths &files);

private:
    class Private;
    Private * const d;
};

} // namespace CppEditor
