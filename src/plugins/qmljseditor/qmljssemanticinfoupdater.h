// Copyright (C) 2016 The Qt Company Ltd.
// SPDX-License-Identifier: LicenseRef-Qt-Commercial OR GPL-3.0-only WITH Qt-GPL-exception-1.0

#pragma once

#include <qmljs/qmljsdocument.h>
#include <qmljstools/qmljssemanticinfo.h>

#include <QtTaskTree/QSingleTaskTreeRunner>

#include <QObject>

namespace QmlJSEditor::Internal {

class SemanticInfoUpdater : public QObject
{
    Q_OBJECT

public:
    void update(const QmlJS::Document::Ptr &doc, const QmlJS::Snapshot &snapshot);
    void reupdate(const QmlJS::Snapshot &snapshot);

signals:
    void updated(const QmlJSTools::SemanticInfo &semanticInfo);

private:
    QmlJSTools::SemanticInfo m_lastSemanticInfo;
    QtTaskTree::QSingleTaskTreeRunner m_taskTreeRunner;
};

} // namespace QmlJSEditor::Internal
