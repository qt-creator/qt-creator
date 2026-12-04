// Copyright (C) 2016 The Qt Company Ltd.
// SPDX-License-Identifier: LicenseRef-Qt-Commercial OR GPL-3.0-only WITH Qt-GPL-exception-1.0

#pragma once

#include <cplusplus/cppfwd.h>

#include "baseeditordocumentparser.h"
#include "cppeditor_global.h"

namespace CppEditor {

class CPPEDITOR_EXPORT BuiltinEditorDocumentParser : public BaseEditorDocumentParser
{
    Q_OBJECT

public:
    using Ptr = QSharedPointer<BuiltinEditorDocumentParser>;
    static Ptr get(const Utils::FilePath &filePath);

    BuiltinEditorDocumentParser(const Utils::FilePath &filePath, int fileSizeLimitInMb = -1);
    ~BuiltinEditorDocumentParser();

    bool releaseSourceAndAST() const;
    void setReleaseSourceAndAST(bool release);

    CPlusPlus::DocumentPtr document() const;
    CPlusPlus::Snapshot snapshot() const;
    ProjectExplorer::HeaderPaths headerPaths() const;

    void releaseResources();

signals:
    void finished(const CPlusPlus::DocumentPtr &document, const CPlusPlus::Snapshot &snapshot);

private:
    void updateImpl(const QPromise<void> &promise, const UpdateParams &updateParams) override;

    class Private;
    Private * const d;
};

} // namespace CppEditor
