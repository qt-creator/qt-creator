// Copyright (C) 2016 The Qt Company Ltd.
// SPDX-License-Identifier: LicenseRef-Qt-Commercial OR GPL-3.0-only WITH Qt-GPL-exception-1.0

#include "qmljssemanticinfoupdater.h"
#include "qmljseditorplugin.h"

#include <qmljs/qmljsmodelmanagerinterface.h>
#include <qmljs/qmljsdocument.h>
#include <qmljs/qmljscheck.h>
#include <qmljs/jsoncheck.h>
#include <qmljs/qmljscontext.h>
#include <qmljs/qmljsinterpreter.h>
#include <qmljs/qmljslink.h>

#include <coreplugin/icore.h>

#include <utils/async.h>

using namespace QtTaskTree;

namespace QmlJSEditor::Internal {

static void makeNewSemanticInfo(QPromise<QmlJSTools::SemanticInfo> &promise,
                                const QmlJS::Document::Ptr &doc,
                                const QmlJS::Snapshot &snapshot)
{
    using namespace QmlJS;

    QmlJSTools::SemanticInfo semanticInfo;
    semanticInfo.document = doc;
    semanticInfo.snapshot = snapshot;

    ModelManagerInterface *modelManager = ModelManagerInterface::instance();

    Link link(semanticInfo.snapshot, modelManager->defaultVContext(doc->language(), doc), modelManager->builtins(doc));
    semanticInfo.context = link(doc, &semanticInfo.semanticMessages);
    if (promise.isCanceled())
        return;

    auto scopeChain = new ScopeChain(doc, semanticInfo.context);
    semanticInfo.setRootScopeChain(QSharedPointer<const ScopeChain>(scopeChain));

    if (doc->language() == Dialect::Json) {
        JsonSchema *schema = jsonManager()->schemaForFile(doc->fileName());
        if (schema) {
            JsonCheck jsonChecker(doc);
            semanticInfo.staticAnalysisMessages = jsonChecker(schema);
        }
    } else {
        Check checker(doc, semanticInfo.context, Core::ICore::settings());
        semanticInfo.staticAnalysisMessages = checker();
    }

    promise.addResult(semanticInfo);
}

void SemanticInfoUpdater::update(const QmlJS::Document::Ptr &doc, const QmlJS::Snapshot &snapshot)
{
    m_taskTreeRunner.reset();

    // Precompute provider data needing GUI-thread-only APIs before the worker links.
    for (QmlJS::CustomImportsProvider *provider : QmlJS::CustomImportsProvider::allProviders())
        provider->prepare(doc.data());

    const auto onSetup = [doc, snapshot](Utils::Async<QmlJSTools::SemanticInfo> &task) {
        task.setConcurrentCallData(&makeNewSemanticInfo, doc, snapshot);
        task.setThreadPool(sharedThreadPool());
    };
    const auto onDone = [this](const Utils::Async<QmlJSTools::SemanticInfo> &task) {
        m_lastSemanticInfo = task.result();
        emit updated(m_lastSemanticInfo);
    };
    m_taskTreeRunner.start(
        {Utils::AsyncTask<QmlJSTools::SemanticInfo>(onSetup, onDone, CallDoneFlag::OnSuccess)});
}

void SemanticInfoUpdater::reupdate(const QmlJS::Snapshot &snapshot)
{
    const QmlJS::Document::Ptr doc = m_lastSemanticInfo.document;
    if (doc)
        update(doc, snapshot);
}

} // namespace QmlJSEditor::Internal
