// Copyright (C) 2016 The Qt Company Ltd.
// SPDX-License-Identifier: LicenseRef-Qt-Commercial OR GPL-3.0-only WITH Qt-GPL-exception-1.0

#pragma once

#include "debugger_global.h"
#include "stackframe.h"

#include <utils/basetreeview.h>
#include <utils/treemodel.h>

#include <QSet>

#include <optional>

namespace Debugger::Internal {

class DebuggerEngine;
class StackHandler;

enum StackColumns
{
    StackLevelColumn,
    StackFunctionNameColumn,
    StackFileNameColumn,
    StackLineNumberColumn,
    StackAddressColumn,
    StackColumnCount
};

class StackFrameItem : public Utils::TreeItem
{
public:
    StackFrameItem(StackHandler *handler, const StackFrame &frame, int row = -1)
        : handler(handler), frame(frame), row(row)
    {}

    QVariant data(int column, int role) const override;
    Qt::ItemFlags flags(int column) const override;

public:
    StackHandler *handler = nullptr;
    StackFrame frame;
    int row = -1;
};


class SpecialStackItem : public StackFrameItem
{
public:
    SpecialStackItem(StackHandler *handler)
        : StackFrameItem(handler, StackFrame{})
    {}

    QVariant data(int column, int role) const override;
    Qt::ItemFlags flags(int column) const override;
};

// FIXME: Move ThreadItem over here.
class ThreadDummyItem : public Utils::TypedTreeItem<StackFrameItem>
{
public:
};

using StackHandlerModel = Utils::TreeModel<
    Utils::TypedTreeItem<ThreadDummyItem>,
    Utils::TypedTreeItem<StackFrameItem>,
    StackFrameItem
>;

class DEBUGGER_EXPORT StackHandler : public StackHandlerModel
{
    Q_OBJECT

public:
    explicit StackHandler(DebuggerEngine *engine);
    ~StackHandler() override;

    void setFrames(const StackFrames &frames, bool canExpand = false);
    void setFramesAndCurrentIndex(const GdbMi &frames, bool isFull);
    int updateTargetFrame(bool isFull);
    void prependFrames(const StackFrames &frames);
    // The frames of a companion engine that called into this one, shown below
    // the frame of the JNI entry point \a entrySymbol and kept across every
    // reload until the engine runs on. The entry point is a function of this
    // engine's own, the frames below it are what the companion's call went
    // through to get there.
    void setCompanionFrames(const StackFrames &frames, const QString &entrySymbol = {});
    // The entry point of native code a frame stands in, as far as the name the
    // debugger shows says: that name carries the arguments the function takes and
    // often the namespace around it, so the symbol has to be picked out of it.
    static QString jniSymbolOf(const QString &function);
    bool isSpecialFrame(int index) const;
    void setCurrentIndex(int index);
    int currentIndex() const { return m_currentIndex; }
    int firstUsableIndex() const;
    StackFrame currentFrame() const;
    StackFrame frameAt(int index) const;
    int stackSize() const;
    bool canExpand() const { return m_canExpand; }
    bool isStackTruncated() const { return m_stackTruncated; }
    quint64 topAddress() const;

    // Called from StackHandler after a new stack list has been received
    void removeAll();
    QAbstractItemModel *model() { return this; }
    bool isContentsValid() const { return m_contentsValid; }
    bool operatesByInstruction() const;
    void scheduleResetLocation();
    void cancelResetLocation();
    void commitResetLocation();
    void resetLocation();

    QIcon iconForRow(int row) const;

signals:
    void stackChanged();
    // A stack the backend delivered, unlike a rebuild of the frames already shown.
    void framesReported();
    void currentIndexChanged();

private:
    int stackRowCount() const; // Including the <more...> "frame"
    void replaceFrames(const StackFrames &frames, bool canExpand);

    StackFrames withCompanionFrames(const StackFrames &frames, bool *canExpand) const;

    // Native mixed: collapsed runs of debugger machinery frames can be
    // expanded in place for users who want to see them.
    bool isMachineryPlaceholder(int index) const;
    void setMachineryRunExpanded(quint64 runId, bool expanded);
    void rebuildStackFrames(); // Re-applies machinery collapsing to m_fullFrames.

    bool setData(const QModelIndex &idx, const QVariant &data, int role) override;
    ThreadDummyItem *dummyThreadItem() const;

    bool contextMenuEvent(const Utils::ItemViewEvent &event);
    void reloadFullStack();
    void saveTaskFile();

    DebuggerEngine *m_engine;
    int m_currentIndex = -1;
    bool m_canExpand = false;
    // Whether the engine had more frames than it was asked for, which is what
    // the row that stands for the rest of the stack is there for. Whether that
    // row is shown is worked out from this and from the frames of a companion
    // engine, which it could not sensibly stand at the end of.
    bool m_stackTruncated = false;
    bool m_contentsValid = false;
    // Set while a reset is pending, so that a run that fails can undo it.
    std::optional<bool> m_contentsValidBeforeReset;

    // The full, uncollapsed frame list and the set of machinery runs the
    // user expanded (keyed by the address of each run's first frame).
    StackFrames m_fullFrames;
    StackFrames m_companionFrames;
    QString m_companionEntrySymbol;
    QSet<quint64> m_expandedMachineryRuns;
};

} // Debugger::Internal
