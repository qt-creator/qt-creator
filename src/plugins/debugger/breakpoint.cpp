// Copyright (C) 2016 The Qt Company Ltd.
// SPDX-License-Identifier: LicenseRef-Qt-Commercial OR GPL-3.0-only WITH Qt-GPL-exception-1.0

#include "breakpoint.h"

#include "debuggerprotocol.h"
#include "debuggerengine.h"
#include "debuggertr.h"


#include <projectexplorer/abi.h>

#include <utils/environment.h>
#include <utils/fileutils.h>
#include <utils/qtcassert.h>
#include <utils/stringutils.h>

#include <QDebug>
#include <QFileInfo>
#include <QDir>
#include <QRegularExpression>
#include <QSet>

using namespace Utils;

namespace Debugger::Internal {

bool isJvmSource(const FilePath &file)
{
    const QString suffix = file.suffix();
    return suffix == "java" || suffix == "kt" || suffix == "kts";
}

// So that "this.count" is not taken for a field of a class "this".
static bool isJvmReservedWord(QStringView text)
{
    static const QSet<QStringView> reserved = {
        u"abstract", u"assert", u"boolean", u"break", u"byte", u"case", u"catch", u"char",
        u"class", u"const", u"continue", u"default", u"do", u"double", u"else", u"enum",
        u"extends", u"false", u"final", u"finally", u"float", u"for", u"goto", u"if",
        u"implements", u"import", u"instanceof", u"int", u"interface", u"long", u"native",
        u"new", u"null", u"package", u"private", u"protected", u"public", u"return", u"short",
        u"static", u"strictfp", u"super", u"switch", u"synchronized", u"this", u"throw",
        u"throws", u"transient", u"true", u"try", u"void", u"volatile", u"while"};
    return reserved.contains(text);
}

static bool isJvmIdentifier(QStringView text)
{
    if (text.isEmpty() || text.at(0).isDigit() || isJvmReservedWord(text))
        return false;
    for (const QChar c : text) {
        if (!c.isLetterOrNumber() && c != '_' && c != '$')
            return false;
    }
    return true;
}

QString jvmMemberSpec(const QString &name)
{
    QString spec = name.trimmed();
    if (spec.endsWith("()"))
        spec.chop(2);
    return spec;
}

bool isJvmMember(const QString &name)
{
    const QString spec = jvmMemberSpec(name);
    if (spec.contains("::") || !spec.contains('.'))
        return false;
    const QStringList parts = spec.split('.');
    const QString member = parts.last();
    if (!isJvmIdentifier(member) && member != "<init>" && member != "<clinit>")
        return false;
    for (qsizetype i = 0; i < parts.size() - 1; ++i) {
        if (!isJvmIdentifier(parts.at(i)))
            return false;
    }
    return true;
}

/*!
    \class Debugger::Internal::BreakpointParameters

    Data type holding the parameters of a breakpoint.
*/

BreakpointParameters::BreakpointParameters(BreakpointType t)
  : type(t), enabled(true), pathUsage(BreakpointPathUsageEngineDefault),
    ignoreCount(0),  address(0), size(0),
    bitpos(0), bitsize(0), threadSpec(-1),
    tracepoint(false), oneShot(false)
{}

BreakpointParts BreakpointParameters::differencesTo
    (const BreakpointParameters &rhs) const
{
    BreakpointParts parts = BreakpointParts();
    if (type != rhs.type)
        parts |= TypePart;
    if (enabled != rhs.enabled)
        parts |= EnabledPart;
    if (pathUsage != rhs.pathUsage)
        parts |= PathUsagePart;
    if (fileName != rhs.fileName)
        parts |= FileAndLinePart;
    if (!conditionsMatch(rhs.condition))
        parts |= ConditionPart;
    if (ignoreCount != rhs.ignoreCount)
        parts |= IgnoreCountPart;
    if (textPosition != rhs.textPosition)
        parts |= FileAndLinePart;
    if (address != rhs.address)
        parts |= AddressPart;
    if (threadSpec != rhs.threadSpec)
        parts |= ThreadSpecPart;
    if (functionName != rhs.functionName)
        parts |= FunctionPart;
    if (tracepoint != rhs.tracepoint)
        parts |= TracePointPart;
    if (module != rhs.module)
        parts |= ModulePart;
    if (command != rhs.command)
        parts |= CommandPart;
    if (message != rhs.message)
        parts |= MessagePart;
    if (oneShot != rhs.oneShot)
        parts |= OneShotPart;
    if (access != rhs.access)
        parts |= AccessPart;
    if (hardware != rhs.hardware)
        parts |= HardwarePart;
    return parts;
}

bool BreakpointParameters::isValid() const
{
    switch (type) {
    case BreakpointByFileAndLine:
        return !fileName.isEmpty() && textPosition.line > 0;
    case BreakpointByFunction:
        return !functionName.isEmpty();
    case WatchpointAtAddress:
    case BreakpointByAddress:
        return address != 0;
    case BreakpointAtThrow:
    case BreakpointAtCatch:
    case BreakpointAtMain:
    case BreakpointAtFork:
    case BreakpointAtExec:
    case BreakpointAtSysCall:
    case BreakpointOnQmlSignalEmit:
    case BreakpointAtJavaScriptThrow:
        break;
    case WatchpointAtExpression:
        return !expression.isEmpty();
    case UnknownBreakpointType:
    case LastBreakpointType:
        return false;
    }
    return true;
}

bool BreakpointParameters::equals(const BreakpointParameters &rhs) const
{
    return !differencesTo(rhs);
}

bool BreakpointParameters::conditionsMatch(const QString &other) const
{
    // Some versions of gdb "beautify" the passed condition.
    QString s1 = condition;
    s1.replace(' ', "");
    QString s2 = other;
    s2.replace(' ', "");
    return s1 == s2;
}

void BreakpointParameters::updateLocation(const DebuggerRunParameters &rp, const QString &location)
{
    if (!location.isEmpty()) {
        int pos = location.indexOf(':');
        textPosition.line = location.mid(pos + 1).toInt();  // FIXME: Handle column
        QString file = location.left(pos);
        if (file.startsWith('"') && file.endsWith('"'))
            file = file.mid(1, file.size() - 2);
        fileName  = rp.mapToProjectPath(file);
    }
}

// The file the debugger is told about: a breakpoint asking for the short path
// is spelled with the file name alone, which is what matches debug information
// carrying a build directory that does not exist here.
Utils::FilePath BreakpointParameters::fileNameForDebugger() const
{
    if (pathUsage == BreakpointUseShortPath)
        return Utils::FilePath::fromString(fileName.fileName());
    return fileName;
}

bool BreakpointParameters::isQmlFileAndLineBreakpoint() const
{
    if (type != BreakpointByFileAndLine)
        return false;

    QString qmlExtensionString = Utils::qtcEnvironmentVariable("QTC_QMLDEBUGGER_FILEEXTENSIONS");
    if (qmlExtensionString.isEmpty())
        qmlExtensionString = ".qml;.js;.mjs";

    const auto qmlFileExtensions = qmlExtensionString.split(';', Qt::SkipEmptyParts);
    const QString file = fileName.path();
    for (const QString &extension : qmlFileExtensions) {
        if (file.endsWith(extension, Qt::CaseInsensitive))
            return true;
    }
    return false;
}

bool BreakpointParameters::isCppBreakpoint() const
{
    // Qml specific breakpoint types.
    if (type == BreakpointAtJavaScriptThrow || type == BreakpointOnQmlSignalEmit)
        return false;

    // Qml is currently only file. A native debugger cannot stop in the sources
    // of a virtual machine language either.
    if (type == BreakpointByFileAndLine)
        return !isQmlFileAndLineBreakpoint() && !isJvmSource(fileName);

    return true;
}

bool isVirtualMachineBreakpoint(BreakpointType type, const FilePath &fileName,
                                const QString &functionName, bool javaDebugging)
{
    if (type == BreakpointByFileAndLine)
        return isJvmSource(fileName);
    if (type == BreakpointByFunction)
        return javaDebugging && isJvmMember(functionName);
    return false;
}

bool isVirtualMachineBreakpoint(const BreakpointParameters &params, bool javaDebugging)
{
    return isVirtualMachineBreakpoint(params.type, params.fileName, params.functionName,
                                      javaDebugging);
}

QString gdbWatchCommand(WatchpointAccess access)
{
    switch (access) {
    case WatchpointRead:
        return QString("rwatch");
    case WatchpointReadWrite:
        return QString("awatch");
    case WatchpointWrite:
        break;
    }
    return QString("watch");
}

// Explains gdb's "Cannot insert breakpoint" output when resuming fails.
QString breakpointInsertionHint(const QString &gdbOutput)
{
    if (gdbOutput.contains("Cannot insert hardware breakpoint")
        || gdbOutput.contains("too many hardware breakpoints")) {
        return Tr::tr("The target has fewer hardware breakpoint units than requested. "
                      "Disable some of the hardware breakpoints, or turn them into "
                      "software breakpoints.");
    }
    return Tr::tr("Software breakpoints are written into the code. If the code is in "
                  "read-only memory, such as flash, use hardware breakpoints instead.");
}

QString BreakpointParameters::toString() const
{
    QString result;
    QTextStream ts(&result);
    ts << "Type: " << type;
    switch (type) {
    case BreakpointByFileAndLine:
        ts << " FileName: " << fileName << ':' << textPosition.line;
        ts << " PathUsage: " << pathUsage;
        break;
    case BreakpointByFunction:
    case BreakpointOnQmlSignalEmit:
        ts << " FunctionName: " << functionName;
        break;
    case BreakpointByAddress:
    case WatchpointAtAddress:
        ts << " Address: " << address;
        break;
    case WatchpointAtExpression:
        ts << " Expression: " << expression;
        break;
    case BreakpointAtThrow:
    case BreakpointAtCatch:
    case BreakpointAtMain:
    case BreakpointAtFork:
    case BreakpointAtExec:
    case BreakpointAtSysCall:
    case BreakpointAtJavaScriptThrow:
    case UnknownBreakpointType:
    case LastBreakpointType:
        break;
    }
    if (isWatchpoint())
        ts << " Access: " << access;
    ts << (enabled ? " [enabled]" : " [disabled]");
    if (!condition.isEmpty())
        ts << " Condition: " << condition;
    if (ignoreCount)
        ts << " IgnoreCount: " << ignoreCount;
    if (tracepoint)
        ts << " [tracepoint]";
    if (hardware)
        ts << " [hardware]";
    if (!module.isEmpty())
        ts << " Module: " << module;
    if (!command.isEmpty())
        ts << " Command: " << command;
    if (!message.isEmpty())
        ts << " Message: " << message;

    if (pending)
        ts << " [pending]";
    if (!functionName.isEmpty())
        ts << " Function: " << functionName;
    if (hitCount)
        ts << " Hit: " << *hitCount << " times";
    ts << ' ';

    return result;
}

static QString cleanupFullName(const QString &fileName)
{
    QString cleanFilePath = fileName;

    // Gdb running on windows often delivers "fullnames" which
    // (a) have no drive letter and (b) are not normalized.
    if (ProjectExplorer::Abi::hostAbi().os() == ProjectExplorer::Abi::WindowsOS) {
        if (fileName.isEmpty())
            return QString();
        QFileInfo fi(fileName);
        if (fi.isReadable())
            cleanFilePath = QDir::cleanPath(fi.absoluteFilePath());
    }

//    if (!boolSetting(AutoEnrichParameters))
//        return cleanFilePath;

//    const QString sysroot = runParameters().sysRoot;
//    if (QFileInfo(cleanFilePath).isReadable())
//        return cleanFilePath;
//    if (!sysroot.isEmpty() && fileName.startsWith('/')) {
//        cleanFilePath = sysroot + fileName;
//        if (QFileInfo(cleanFilePath).isReadable())
//            return cleanFilePath;
//    }
//    if (m_baseNameToFullName.isEmpty()) {
//        QString debugSource = sysroot + "/usr/src/debug";
//        if (QFileInfo(debugSource).isDir()) {
//            QDirIterator it(debugSource, QDirIterator::Subdirectories);
//            while (it.hasNext()) {
//                it.next();
//                QString name = it.fileName();
//                if (!name.startsWith('.')) {
//                    QString path = it.filePath();
//                    m_baseNameToFullName.insert(name, path);
//                }
//            }
//        }
//    }

//    cleanFilePath.clear();
//    const QString base = FileName::fromString(fileName).fileName();

//    QMap<QString, QString>::const_iterator jt = m_baseNameToFullName.constFind(base);
//    while (jt != m_baseNameToFullName.constEnd() && jt.key() == base) {
//        // FIXME: Use some heuristics to find the "best" match.
//        return jt.value();
//        //++jt;
//    }

    return cleanFilePath;
}

void BreakpointParameters::updateFromGdbOutput(const GdbMi &bkpt, const DebuggerRunParameters &rp)
{
    QTC_ASSERT(bkpt.isValid(), return);

    QString originalLocation;
    QString reportedLocation;
    QString file;
    QString fullName;

    enabled = true;
    pending = false;
    condition.clear();
    for (const GdbMi &child : bkpt) {
        if (child.hasName("number")) {
            // Handled on caller side.
        } else if (child.hasName("func")) {
            functionName = child.data();
        } else if (child.hasName("module")) {
            module = child.data();
        } else if (child.hasName("addr")) {
            // <MULTIPLE> happens in constructors, inline functions, and
            // at other places like 'foreach' lines. In this case there are
            // fields named "addr" in the response and/or the address
            // is called <MULTIPLE>.
            //qDebug() << "ADDR: " << child.data() << (child.data() == "<MULTIPLE>");
            if (child.data().startsWith("0x"))
                address = child.toAddress();
        } else if (child.hasName("file")) {
            file = child.data();
        } else if (child.hasName("fullname")) {
            fullName = child.data();
        } else if (child.hasName("line")) {
            textPosition.line = child.toInt();
        } else if (child.hasName("cond")) {
            // gdb 6.3 likes to "rewrite" conditions. Just accept that fact.
            condition = child.data();
        } else if (child.hasName("enabled")) {
            enabled = (child.data() == "y");
        } else if (child.hasName("disp")) {
            oneShot = child.data() == "del";
        } else if (child.hasName("pending")) {
            // Any content here would be interesting only if we did accept
            // spontaneously appearing breakpoints (user using gdb commands).
            if (file.isEmpty())
                reportedLocation = child.data();
            pending = true;
        } else if (child.hasName("at")) {
            // Happens with gdb 6.4 symbianelf.
            QString ba = child.data();
            if (ba.startsWith('<') && ba.endsWith('>'))
                ba = ba.mid(1, ba.size() - 2);
            functionName = ba;
        } else if (child.hasName("thread")) {
            threadSpec = child.toLongLong();
        } else if (child.hasName("type")) {
            // "breakpoint", "hw breakpoint", "tracepoint", "hw watchpoint"
            // {bkpt={number="2",type="hw watchpoint",disp="keep",enabled="y",
            //  what="*0xbfffed48",times="0",original-location="*0xbfffed48"}}
            hardware = child.data() == "hw breakpoint";
            if (child.data().contains("tracepoint")) {
                tracepoint = true;
            } else if (child.data().endsWith("watchpoint")) {
                // What a watchpoint watches for, reading or writing, is spelled
                // out in its type ("read watchpoint", "acc watchpoint"), and
                // what it watches is the same in all of them.
                QString what = bkpt["what"].data();
                if (what.startsWith("*0x")) {
                    type = WatchpointAtAddress;
                    address = what.mid(1).toULongLong(nullptr, 0);
                } else {
                    type = WatchpointAtExpression;
                    expression = what;
                }
            } else if (child.data() == "breakpoint" || child.data() == "catchpoint") {
                // A catchpoint arrives under either spelling, and what it
                // catches is what names it in both.
                QString catchType = bkpt["catch-type"].data();
                if (catchType == "throw")
                    type = BreakpointAtThrow;
                else if (catchType == "catch")
                    type = BreakpointAtCatch;
                else if (catchType == "fork")
                    type = BreakpointAtFork;
                else if (catchType == "exec")
                    type = BreakpointAtExec;
                else if (catchType == "syscall")
                    type = BreakpointAtSysCall;
            }
        } else if (child.hasName("times")) {
            hitCount = child.toInt();
        } else if (child.hasName("original-location")) {
            originalLocation = child.data();
        }
        // This field is not present.  Contents needs to be parsed from
        // the plain "ignore"
        //else if (child.hasName("ignore"))
        //    ignoreCount = child.data();
    }

    QString name;
    if (!fullName.isEmpty()) {
        name = cleanupFullName(fullName);
        //if (data->markerFileName().isEmpty())
        //    data->setMarkerFileName(name);
    } else {
        name = file;
        // Use fullName() once we have a mapping which is more complete than
        // gdb's own. No point in assigning markerFileName for now.
    }
    if (!name.isEmpty())
        fileName = rp.mapToProjectPath(name);

    if (fileName.isEmpty())
        updateLocation(rp, reportedLocation);

    if (fileName.isEmpty())
        updateLocation(rp, originalLocation);
}

QList<TracepointCapture> parseTracepointCaptures(const QString &message)
{
    static const QRegularExpression capsRegExp(
        "(^|[^\\\\])(\\$(ADDRESS|CALLER|CALLSTACK|FILEPOS|FUNCTION|PID|PNAME|TICK|TID|TNAME)"
        "|{[^}]+})");
    QList<TracepointCapture> caps;
    QRegularExpressionMatch match = capsRegExp.match(message, 0);
    while (match.hasMatch()) {
        const QString t = match.captured(2);
        const int start = int(match.capturedStart(2));
        const int end = int(match.capturedEnd(2));
        if (t[0] == '$') {
            TracepointCaptureType type;
            if (t == "$ADDRESS")
                type = TracepointCaptureType::Address;
            else if (t == "$CALLER")
                type = TracepointCaptureType::Caller;
            else if (t == "$CALLSTACK")
                type = TracepointCaptureType::Callstack;
            else if (t == "$FILEPOS")
                type = TracepointCaptureType::FilePos;
            else if (t == "$FUNCTION")
                type = TracepointCaptureType::Function;
            else if (t == "$PID")
                type = TracepointCaptureType::Pid;
            else if (t == "$PNAME")
                type = TracepointCaptureType::ProcessName;
            else if (t == "$TICK")
                type = TracepointCaptureType::Tick;
            else if (t == "$TID")
                type = TracepointCaptureType::Tid;
            else if (t == "$TNAME")
                type = TracepointCaptureType::ThreadName;
            else
                QTC_ASSERT(false, continue);
            caps.append({type, {}, start, end});
        } else {
            caps.append({TracepointCaptureType::Expression,
                        t.mid(1, t.size() - 2), start, end});
        }
        match = capsRegExp.match(message, match.capturedEnd());
    }
    return caps;
}

QString formatTracepointMessage(const QString &message,
                                const QList<TracepointCapture> &captures,
                                const GdbMi &values,
                                const GdbMi &expressions)
{
    QString formatted = message;
    if (captures.size() != values.childCount())
        return formatted;

    // Back to front: a replacement moves everything behind it.
    for (int i = captures.size() - 1; i >= 0; --i) {
        const TracepointCapture &capture = captures.at(i);
        const GdbMi value = values.childAt(i);
        switch (capture.type) {
        case TracepointCaptureType::Callstack: {
            QStringList frames;
            for (const GdbMi &frame : value)
                frames.append(frame.data());
            formatted.replace(capture.start, capture.end - capture.start, frames.join(" <- "));
            break;
        }
        case TracepointCaptureType::Expression: {
            const QString key = value.data();
            const GdbMi expression = expressions[key.toLatin1().data()];
            if (expression.isValid()) {
                formatted.replace(capture.start, capture.end - capture.start,
                                  decodeData(expression["value"].data(),
                                             expression["valueencoded"].data()));
            }
            break;
        }
        default:
            formatted.replace(capture.start, capture.end - capture.start, value.data());
        }
    }
    return formatted;
}

// What the commands of a pseudo tracepoint printed, without the final newline.
QString tracepointCommandOutput(const GdbMi &result)
{
    QString output = QString::fromUtf8(QByteArray::fromHex(result["output"].data().toLatin1()));
    if (output.endsWith('\n'))
        output.chop(1);
    return output;
}

} // namespace Debugger::Internal
