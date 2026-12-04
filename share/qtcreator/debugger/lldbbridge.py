# Copyright (C) 2016 The Qt Company Ltd.
# SPDX-License-Identifier: LicenseRef-Qt-Commercial OR GPL-3.0-only WITH Qt-GPL-exception-1.0

import inspect
import json
import os
import platform
import re
import sys
import threading
import time
import lldb
import utils
from utils import DebuggerStartMode, BreakpointType, TypeCode, LogChannel

from contextlib import contextmanager

sys.path.insert(1, os.path.dirname(os.path.abspath(inspect.getfile(inspect.currentframe()))))

# Simplify development of this module by reloading deps
# Does not work when the module is injected via stdio
# if 'dumper' in sys.modules:
#     from importlib import reload
#     reload(sys.modules['dumper'])

from dumper import DumperBase, SubItem, Children, TopLevelItem

#######################################################################
#
# Helpers
#
#######################################################################

qqWatchpointOffset = 10000
_c_str_trans = str.maketrans({"\n": "\\n", '"':'\\"', "\\":"\\\\"})

def toCString(s):
    return str(s).translate(_c_str_trans)

def fileNameAsString(file):
    return toCString(file) if file.IsValid() else ''


def check(exp):
    if not exp:
        raise RuntimeError('Check failed')


def symbolStateLetter(symbol):
    # The Symbols view shows what nm and gdb write there.
    if symbol.GetType() == lldb.eSymbolTypeCode:
        return 'T' if symbol.IsExternal() else 't'
    if symbol.GetType() == lldb.eSymbolTypeData:
        return 'D' if symbol.IsExternal() else 'd'
    if symbol.GetType() == lldb.eSymbolTypeAbsolute:
        return 'A'
    return ''


class Dumper(DumperBase):
    lldbInterruptTimeout = 20
    lldbInterruptResendInterval = 0.5
    goneStates = (lldb.eStateInvalid, lldb.eStateUnloaded, lldb.eStateDetached,
                  lldb.eStateExited)

    def __init__(self, debugger=None):
        DumperBase.__init__(self)
        lldb.theDumper = self

        self.isLldb = True
        self.typeCache = {}

        self.outputLock = threading.Lock()

        self.lastError = lldb.SBError() # Profiler says these are expensive to initialize

        if debugger:
            # Re-use existing debugger
            self.debugger = debugger
        else:
            self.debugger = lldb.SBDebugger.Create()
            #self.debugger.SetLoggingCallback(loggingCallback)
            #def loggingCallback(args):
            #    s = args.strip()
            #    s = s.replace('"', "'")
            #    sys.stdout.write('log="%s"@\n' % s)
            #Same as: self.debugger.HandleCommand('log enable lldb dyld step')
            #self.debugger.EnableLog('lldb', ['dyld', 'step', 'process', 'state',
            #    'thread', 'events',
            #    'communication', 'unwind', 'commands'])
            #self.debugger.EnableLog('lldb', ['all'])
            self.debugger.Initialize()
            self.debugger.SetAsync(True)
            self.debugger.HandleCommand('settings set auto-confirm on')
            if sys.platform == 'darwin':
                self.debugger.HandleCommand(
                    'settings set platform.plugin.darwin.ignored-exceptions EXC_BAD_ACCESS')

            # FIXME: warn('DISABLING DEFAULT FORMATTERS')
            # It doesn't work at all with 179.5 and we have some bad
            # interaction in 300
            # if not hasattr(lldb.SBType, 'GetCanonicalType'): # 'Test' for 179.5
            #self.debugger.HandleCommand('type category delete gnu-libstdc++')
            #self.debugger.HandleCommand('type category delete libcxx')
            #self.debugger.HandleCommand('type category delete default')
            self.debugger.DeleteCategory('gnu-libstdc++')
            self.debugger.DeleteCategory('libcxx')
            self.debugger.DeleteCategory('default')
            self.debugger.DeleteCategory('cplusplus')

            # Reading the symbols is the slow part of a start, and lldb says
            # what it is busy with only through its progress events.
            if hasattr(lldb.SBDebugger, 'eBroadcastBitProgress'):
                self.progressListener = lldb.SBListener('qtcprogress')
                self.debugger.GetBroadcaster().AddListener(
                    self.progressListener, lldb.SBDebugger.eBroadcastBitProgress)
                threading.Thread(target=self.reportProgress, daemon=True).start()
            #for i in range(self.debugger.GetNumCategories()):
            #    self.debugger.GetCategoryAtIndex(i).SetEnabled(False)

        self.process = None
        self.target = None
        self.fakeAddress_ = None
        self.fakeLAddress_ = None
        self.eventState = lldb.eStateInvalid
        self.reportedThreads = {}
        self.reportedThreadGroup = None

        self.executable_ = None
        self.symbolFile_ = None
        self.startMode_ = None
        self.processArgs_ = None
        self.attachPid_ = None
        self.deviceUuid_ = None
        self.dyldImageSuffix = None
        self.dyldLibraryPath = None
        self.dyldFrameworkPath = None

        self.isShuttingDown_ = False
        self.killedProcess_ = None
        self.isInterrupting_ = False
        self.resendInterrupt_ = False
        self.interruptSent_ = 0
        self.interruptDeadline_ = 0
        self.stopReported_ = False
        self.interruptLock_ = threading.Lock()
        self.releasedApplication_ = False
        self.releasedHost_ = False
        self.arkReleasePort_ = None
        self.arkRelease_ = None
        self.arkDetached_ = False
        self.arkLock_ = threading.Lock()
        self.placedModules_ = set()
        self.reportedModules_ = {}
        self.placingModules_ = threading.Lock()
        self.breakpointLock_ = threading.Lock()
        self.localCopyPaths_ = None
        self.localCopies_ = {}
        self.loaderListsModules_ = False
        self.loaderWatched_ = False
        self.interpreterBreakpointResolvers = []
        self.interpreterResolverHookBreakpoint = None
        self.objectAvailableBreakpoint = None
        self.interpreterMessageWatchpoint = None
        self.interpreterStepping = False
        self.qmlStepEscapeBreakpoint = None
        self.qmlToCppStepInBreakpoint = None
        # Internal (not user-visible) breakpoint ids - see handleBreakpointEvent().
        self.internalBreakpointIds = set()
        # The breakpoints the engine asked for, to notice the ones lldb takes
        # back by itself - see reportGoneBreakpoints().
        self.engineBreakpointIds = set()
        self.emulatedCatchKinds = {}
        # The signal the inferior last stopped for, to tell the exit it makes
        # when it is resumed into it from an exit of the inferior's own.
        self.lastSignalNumber = None
        self.lastSignalName = ''
        # What each watchpoint watches and what it last saw, by lldb's id.
        self.watchedValues = {}
        self.specialBreakpoints = []

        self.report('lldbversion=\"%s\"' % lldb.SBDebugger.GetVersionString())

    def warn(self, msg):
        #self.put('{name="%s",value="",type="",numchild="0"},' % toCString(msg))
        if msg[-1:] == '\n':
            msg += '\n'
        print('@\nbridgemessage={msg="%s",channel="%s"}\n@'
                % (msg.replace('"', '$'), LogChannel.LogWarning))

    def fromNativeValue(self, nativeValue):
        self.check(isinstance(nativeValue, lldb.SBValue))
        nativeType = nativeValue.GetType()
        code = nativeType.GetTypeClass()

        # Display the result of GetSummary() for Core Foundation string
        # and string-like types.
        summary = None
        if self.useFancy:
            type_name = nativeType.GetName()
            if (type_name.startswith('CF')
                    or type_name.startswith('__CF')
                    or type_name.startswith('NS')
                    or type_name.startswith('__NSCF')):
                if code == lldb.eTypeClassPointer:
                    summary = nativeValue.Dereference().GetSummary()
                elif code == lldb.eTypeClassReference:
                    summary = nativeValue.Dereference().GetSummary()
                else:
                    summary = nativeValue.GetSummary()
                # GetSummary() uses LLDB's built-in ObjC formatters (Apple only).
                # Fall back to GetObjectDescription() for GNUstep and other runtimes.
                if not summary:
                    summary = nativeValue.GetObjectDescription()

        nativeValue.SetPreferSyntheticValue(False)

        if code == lldb.eTypeClassReference:
            nativeTargetType = nativeType.GetDereferencedType()
            if not nativeTargetType.IsPointerType():
                nativeTargetType = nativeTargetType.GetUnqualifiedType()
            target_typeid = self.from_native_type(nativeTargetType)
            target_address = nativeValue.GetValueAsUnsigned()
            val = self.Value(self)
            if self.useDynamicType:
                target_typeid, target_address = self.dynamic_type_and_address(
                    target_typeid, target_address)
            val.ldata = target_address.to_bytes(self.ptrSize(), self.byteorder)
            val.typeid = self.create_reference_typeid(target_typeid)
            val.laddress = nativeValue.AddressOf().GetValueAsUnsigned()
            #self.warn('CREATED REF: %s' % val)

        elif code == lldb.eTypeClassPointer:
            nativeTargetType = nativeType.GetPointeeType()
            if not nativeTargetType.IsPointerType():
                nativeTargetType = nativeTargetType.GetUnqualifiedType()
            target_typeid = self.from_native_type(nativeTargetType)
            val = self.Value(self)
            val.ldata = nativeValue.GetValueAsUnsigned()
            val.typeid = self.create_pointer_typeid(target_typeid)
            val.laddress = nativeValue.AddressOf().GetValueAsUnsigned()

        else:
            val = self.Value(self)
            address = nativeValue.GetLoadAddress()
            if address is not None:
                val.laddress = address
            if True:
                size = nativeType.GetByteSize()
                if size > 1:
                    data = nativeValue.GetData()
                    # 0 happens regularly e.g. for cross-shared-object types.
                    # 1 happens on Linux e.g. for QObject uses outside of QtCore.
                    try:
                        val.ldata = data.ReadRawData(self.lastError, 0, size)
                    except Exception:
                        pass

            val.typeid = self.from_native_type(nativeType)

            if code == lldb.eTypeClassEnumeration:
                intval = nativeValue.GetValueAsSigned()
                display = str(nativeValue).split(' = ')
                if len(display) == 2:
                    verbose = display[1]
                    if '|' in verbose and not verbose.startswith('('):
                        verbose = '(' + verbose + ')'
                else:
                    verbose = intval
                val.ldisplay = '%s (%d)' % (verbose, intval)
            elif code in (lldb.eTypeClassComplexInteger, lldb.eTypeClassComplexFloat):
                val.ldisplay = str(nativeValue.GetValue())
            #elif code == lldb.eTypeClassArray:
            #    if hasattr(nativeType, 'GetArrayElementType'): # New in 3.8(?) / 350.x
            #        val.type.ltarget = self.from_native_type(nativeType.GetArrayElementType())
            #    else:
            #        fields = nativeType.get_fields_array()
            #        if len(fields):
            #            val.type.ltarget = self.from_native_type(fields[0])
            #elif code == lldb.eTypeClassVector:
            #    val.type.ltarget = self.from_native_type(nativeType.GetVectorElementType())

        val.summary = summary
        val.lIsInScope = nativeValue.IsInScope()
        val.name = nativeValue.GetName()
        val.size = nativeType.GetByteSize() * 8
        return val

    def isSignedNativeType(self, nativeType):
        nativeType = nativeType.GetCanonicalType()
        if nativeType.GetTypeClass() == lldb.eTypeClassEnumeration:
            # LLDB does not set eTypeIsSigned for enumerations.
            nativeType = nativeType.GetEnumerationIntegerType()
        return bool(nativeType.GetTypeFlags() & lldb.eTypeIsSigned)

    def nativeListMembers(self, value, nativeType, include_base):
        #self.warn("ADDR: 0x%x" % self.fakeAddress_)
        nativeValue = value.nativeValue
        if nativeValue is None:
            if value.laddress:
                fakeAddress = lldb.SBAddress(value.laddress, self.target)
                fakeLAddress = value.laddress
            else:
                fakeAddress = self.fakeAddress_
                fakeLAddress = self.fakeLAddress_
            nativeValue = self.target.CreateValueFromAddress('x', fakeAddress, nativeType)

        nativeValue.SetPreferSyntheticValue(False)

        baseNames = {}
        for i in range(nativeType.GetNumberOfDirectBaseClasses()):
            base = nativeType.GetDirectBaseClassAtIndex(i)
            baseNames[base.GetName()] = i

        fieldBits = {}
        for f in nativeType.get_fields_array():
            bitsize = f.GetBitfieldSizeInBits()
            if bitsize == 0:
                bitsize = f.GetType().GetByteSize() * 8
            bitpos = f.GetOffsetInBits()
            fieldBits[f.name] = (bitsize, bitpos, f.IsBitfield())

        # Normal members and non-empty base classes.
        anonNumber = 0

        fields = []
        for i in range(nativeValue.GetNumChildren()):
            nativeField = nativeValue.GetChildAtIndex(i)
            nativeField.SetPreferSyntheticValue(False)

            fieldName = nativeField.GetName()
            nativeFieldType = nativeField.GetType()

            if fieldName in fieldBits:
                (bitsize, bitpos, isBitfield) = fieldBits[fieldName]
            else:
                bitsize = nativeFieldType.GetByteSize() * 8
                bitpos = None
                isBitfield = False

            if isBitfield:  # Bit fields
                field_typeid = self.create_bitfield_typeid(
                    self.create_typeid(nativeFieldType.GetName()), bitsize)
                val = self.Value(self)
                val.name = fieldName
                val.isBaseClass = False
                val.typeid = field_typeid
                signed = self.isSignedNativeType(nativeFieldType)
                val.ldata = self.value_extract_bits(value, bitpos, bitsize, signed)
                val.laddress = None
                fields.append(val)

            elif not fieldName:  # Anon members (None in old LLDB, "" in LLDB 2100+)
                anonNumber += 1
                fieldName = '#%s' % anonNumber
                fakeMember = nativeValue.GetChildAtIndex(i)
                fakeMemberAddress = fakeMember.GetLoadAddress()
                val = self.Value(self)
                val.name = fieldName
                val.isBaseClass = False
                val.typeid = self.from_native_type(nativeFieldType)
                field_offset = fakeMemberAddress - fakeLAddress
                if value.laddress is not None:
                    val.laddress = value.laddress + field_offset
                if value.ldata is not None:
                    field_size = (bitsize + 7) // 8
                    val.ldata = value.ldata[field_offset:field_offset + field_size]
                fields.append(val)

            elif fieldName in baseNames:  # Simple bases
                member = self.fromNativeValue(nativeValue.GetChildAtIndex(i))
                member.isBaseClass = True
                fields.append(member)

            else:  # Normal named members
                member = self.fromNativeValue(nativeValue.GetChildAtIndex(i))
                member.name = nativeField.GetName()
                fields.append(member)


        if include_base:
            # Empty bases are not covered above.
            for i in range(nativeType.GetNumberOfDirectBaseClasses()):
                fieldObj = nativeType.GetDirectBaseClassAtIndex(i)
                fieldType = fieldObj.GetType()
                if fieldType.GetNumberOfFields() == 0:
                    if fieldType.GetNumberOfDirectBaseClasses() == 0:
                        member = self.Value(self)
                        fieldName = fieldObj.GetName()
                        member.typeid = self.from_native_type(fieldType)
                        member.name = fieldName
                        member.fields = []
                        if False:
                            # This would be correct if we came here only for
                            # truly empty base classes. Alas, we don't, see below.
                            member.ldata = bytes()
                        else:
                            # This is a hack. LLDB 3.8 reports declared but not defined
                            # types as having no fields and(!) size == 1. At least
                            # for the common case of a single base class we can
                            # fake the contents by using the whole derived object's
                            # data as base class data.
                            data = nativeValue.GetData()
                            size = nativeType.GetByteSize()
                            member.laddress = value.laddress
                            member.ldata = data.ReadRawData(self.lastError, 0, size)
                        member.isBaseClass = True
                        fields.append(member)
        return fields

    def ptrSize(self):
        result = self.target.GetAddressByteSize()
        self.ptrSize = lambda: result
        return result

    def is_qobject_based(self, nativeType):
        if nativeType.GetName() == self.qtNamespace() + 'QObject':
            return True
        if nativeType.GetNumberOfDirectBaseClasses() > 0:
            return self.is_qobject_based(nativeType.GetDirectBaseClassAtIndex(0).GetType())
        if nativeType.GetNumberOfFields() > 0:
            return False
        return None  # No info, can't drill deeper

    def from_native_type(self, nativeType):
        self.check(isinstance(nativeType, lldb.SBType))

        # eTypeClassInvalid           = (0u),
        # eTypeClassArray             = (1u << 0),
        # eTypeClassBlockPointer      = (1u << 1),
        # eTypeClassBuiltin           = (1u << 2),
        # eTypeClassClass             = (1u << 3),
        # eTypeClassComplexFloat      = (1u << 4),
        # eTypeClassComplexInteger    = (1u << 5),
        # eTypeClassEnumeration       = (1u << 6),
        # eTypeClassFunction          = (1u << 7),
        # eTypeClassMemberPointer     = (1u << 8),
        # eTypeClassObjCObject        = (1u << 9),
        # eTypeClassObjCInterface     = (1u << 10),
        # eTypeClassObjCObjectPointer = (1u << 11),
        # eTypeClassPointer           = (1u << 12),
        # eTypeClassReference         = (1u << 13),
        # eTypeClassStruct            = (1u << 14),
        # eTypeClassTypedef           = (1u << 15),
        # eTypeClassUnion             = (1u << 16),
        # eTypeClassVector            = (1u << 17),
        # // Define the last type class as the MSBit of a 32 bit value
        # eTypeClassOther             = (1u << 31),
        # // Define a mask that can be used for any type when finding types
        # eTypeClassAny               = (0xffffffffu)

        #self.warn('CURRENT: %s' % self.typeData.keys())
        #self.warn('FROM NATIVE TYPE: %s' % nativeType.GetName())

        typeid_str = self.native_type_key(nativeType)
        known_typeid = self.typeid_from_typekey.get(typeid_str, None)
        if known_typeid is not None:
            if self.type_size_cache.get(known_typeid) != 0:
                return known_typeid
            # Rebuilding searches all modules, so it is done once per step.
            retried = self.perStepCache.setdefault('renative_types', set())
            if known_typeid in retried:
                return known_typeid
            retried.add(known_typeid)
            self.drop_native_type(known_typeid)

        code = nativeType.GetTypeClass()

        if code == lldb.eTypeClassInvalid:
            typeid = 0

        elif code == lldb.eTypeClassPointer:
            #self.warn('PTR: %s' % nativeTargetType.name)
            target_typeid  = self.from_native_type(nativeType.GetPointeeType())
            typeid = self.create_pointer_typeid(target_typeid)

        elif code == lldb.eTypeClassReference:
            #DumperBase.warn('REF')
            target_typeid = self.from_native_type(nativeType.GetDereferencedType())
            typeid = self.create_reference_typeid(target_typeid)

        elif code == lldb.eTypeClassTypedef:
            #DumperBase.warn('TYPEDEF')
            nativeTargetType = nativeType.GetUnqualifiedType()
            if hasattr(nativeTargetType, 'GetCanonicalType'):
                nativeTargetType = nativeTargetType.GetCanonicalType()
            target_typeid = self.from_native_type(nativeTargetType)
            typeid = self.create_typedefed_typeid(target_typeid, nativeType.GetName(),
                                                typeid_str)

        elif code in (lldb.eTypeClassArray, lldb.eTypeClassVector):
            nativeType = nativeType.GetUnqualifiedType()
            type_name = nativeType.GetName()
            #DumperBase.warn('ARRAY: %s' % nativeType.GetName())
            if hasattr(nativeType, 'GetArrayElementType'):  # New in 3.8(?) / 350.x
                nativeTargetType = nativeType.GetArrayElementType()
                if not nativeTargetType.IsValid():
                    if hasattr(nativeType, 'GetVectorElementType'):  # New in 3.8(?) / 350.x
                        #DumperBase.warn('BAD: %s ' % nativeTargetType.get_fields_array())
                        nativeTargetType = nativeType.GetVectorElementType()
                count = nativeType.GetByteSize() // nativeTargetType.GetByteSize()
                target_typename = nativeTargetType.GetName()
                if target_typename.startswith('(anon'):
                    type_name = nativeType.GetName()
                    pos1 = type_name.rfind('[')
                    target_typename = type_name[0:pos1].strip()
                #DumperBase.warn("TARGET TYPENAME: %s" % target_typename)
                target_typeid = self.from_native_type(nativeTargetType)
                #target_typeid.setTdata(target_typeid.tdata.copy())
                #target_typeid.tdata.name = target_typename
                typeid = self.create_array_typeid(target_typeid, count)
            elif hasattr(nativeType, 'GetVectorElementType'):  # New in 3.8(?) / 350.x
                nativeTargetType = nativeType.GetVectorElementType()
                count = nativeType.GetByteSize() // nativeTargetType.GetByteSize()
                target_typeid = self.from_native_type(nativeTargetType)
                typeid = self.create_array_typeid(target_typeid, count)
            else:
                typeid = self.create_type(nativeType.GetName())

        else:
            nativeType = nativeType.GetUnqualifiedType()
            if code in (lldb.eTypeClassClass, lldb.eTypeClassStruct, lldb.eTypeClassUnion):
                nativeType = self.completeNativeType(nativeType)
            type_name = nativeType.GetName()

            typeid = self.typeid_for_string(typeid_str)
            #if not typeid in self.typeid_cache:
            #  # This strips typedefs for pointers. We don't want that.
            #  typeobj.nativeType = nativeType.GetUnqualifiedType()
            self.type_name_cache[typeid] = type_name
            self.type_size_cache[typeid] = nativeType.GetByteSize()
            type_code = None
            if code == lldb.eTypeClassBuiltin:
                if utils.isFloatingPointTypeName(type_name):
                    type_code = TypeCode.Float
                elif utils.isIntegralTypeName(type_name):
                    type_code = TypeCode.Integral
                elif type_name in ('__int128', 'unsigned __int128'):
                    type_code = TypeCode.Integral
                elif type_name == 'void':
                    type_code = TypeCode.Void
                elif type_name == 'wchar_t':
                    type_code = TypeCode.Integral
                elif type_name in ("char16_t", "char32_t", "char8_t"):
                    type_code = TypeCode.Integral
                else:
                    self.warn('UNKNOWN TYPE KEY: %s: %s' % (type_name, code))
            elif code == lldb.eTypeClassEnumeration:
                type_code = TypeCode.Enum
                self.type_enum_display_cache[typeid] = lambda intval, addr, form: \
                    self.nativeTypeEnumDisplay(nativeType, intval, form)
            elif code in (lldb.eTypeClassComplexInteger, lldb.eTypeClassComplexFloat):
                type_code = TypeCode.Complex
            elif code in (lldb.eTypeClassClass, lldb.eTypeClassStruct,
                          lldb.eTypeClassUnion):
                type_code = TypeCode.Struct
            elif code == lldb.eTypeClassFunction:
                type_code = TypeCode.Function
            elif code == lldb.eTypeClassMemberPointer:
                type_code = TypeCode.MemberPointer

            if code is not None:
                self.type_code_cache[typeid] = type_code

        self.type_nativetype_cache[typeid] = nativeType
        self.typeid_from_typekey[typeid_str] = typeid

        # self.warn('REUSE TYPE: %s' % typeid)
        return typeid

    def completeNativeType(self, nativeType):
        # LLDB takes a class from the module of the frame, and that one may
        # only declare it, like a plugin using another library's private
        # class. Unlike GDB, LLDB does not look for the definition elsewhere.
        if nativeType.IsTypeComplete():
            return nativeType
        # FindTypes also returns classes in other scopes ending in the same name.
        name = nativeType.GetName()
        for candidate in self.target.FindTypes(name):
            if candidate.GetName() == name and candidate.IsTypeComplete():
                return candidate
        return nativeType

    def type_size(self, typeid):
        size = super().type_size(typeid)
        if size == 0 and self.complete_cached_type(typeid):
            size = super().type_size(typeid)
        return size

    # A library load can bring the definition of a type that was incomplete
    # when it was cached: LLDB completes the cached one in place, or another
    # module has it. What was derived from the incomplete one is stale then.
    # The lookup is costly, so it is done once per step.
    def complete_cached_type(self, typeid):
        nativeType = self.type_nativetype_cache.get(typeid, None)
        if nativeType is not None and nativeType.GetTypeClass() == lldb.eTypeClassTypedef:
            # A typedef copied the size of its target when it was created.
            target_typeid = self.type_target_cache.get(typeid, None)
            if target_typeid is None or self.type_size(target_typeid) == 0:
                return False
            self.drop_native_type(typeid)
            self.typeid_from_typekey.pop(self.native_type_key(nativeType), None)
            return self.from_native_type(nativeType) == typeid
        if nativeType is None or nativeType.GetTypeClass() not in \
                (lldb.eTypeClassClass, lldb.eTypeClassStruct, lldb.eTypeClassUnion):
            return False
        checked = self.perStepCache.setdefault('completed_types', set())
        if typeid in checked:
            return False
        checked.add(typeid)
        nativeType = self.completeNativeType(nativeType)
        if not nativeType.IsTypeComplete():
            return False
        self.drop_native_type(typeid)
        self.typeid_from_typekey.pop(self.native_type_key(nativeType), None)
        return self.from_native_type(nativeType) == typeid

    def nativeTemplateParameter(self, typeid, index, nativeType):
        #n = nativeType.GetNumberOfTemplateArguments()
        #if n != len(stringArgs):
        #    # Something wrong in the debug info.
        #    # Should work in theory, doesn't work in practice.
        #    # Items like std::allocator<std::pair<unsigned int const, float> report 0
        #    # for nativeType.GetNumberOfTemplateArguments() with LLDB 3.8
        #    return stringArgs

        kind = nativeType.GetTemplateArgumentKind(index)
        # eTemplateArgumentKindNull = 0,
        # eTemplateArgumentKindType,
        # eTemplateArgumentKindDeclaration,
        # eTemplateArgumentKindIntegral,
        # eTemplateArgumentKindTemplate,
        # eTemplateArgumentKindTemplateExpansion,
        # eTemplateArgumentKindExpression,
        # eTemplateArgumentKindPack
        if kind == lldb.eTemplateArgumentKindType:
            innerType = nativeType.GetTemplateArgumentType(index) \
                .GetUnqualifiedType().GetCanonicalType()
            return self.Type(self, self.from_native_type(innerType))
        #elif kind == lldb.eTemplateArgumentKindIntegral:
        #   innerType = nativeType.GetTemplateArgumentType(i).GetUnqualifiedType().GetCanonicalType()
        #   #DumperBase.warn('INNER TYP: %s' % innerType)
        #   basicType = innerType.GetBasicType()
        #   #DumperBase.warn('IBASIC TYP: %s' % basicType)
        #   inner = self.extractTemplateArgument(nativeType.GetName(), i)
        #   exp = '(%s)%s' % (innerType.GetName(), inner)
        #   #DumperBase.warn('EXP : %s' % exp)
        #   val = self.nativeParseAndEvaluate('(%s)%s' % (innerType.GetName(), inner))
        #   # Clang writes 'int' and '0xfffffff' into the debug info
        #   # LLDB manages to read a value of 0xfffffff...
        #   #if basicType == lldb.eBasicTypeInt:
        #   value = val.GetValueAsUnsigned()
        #   if value >= 0x8000000:
        #       value -= 0x100000000
        #   #DumperBase.warn('KIND: %s' % kind)
        #   targs.append(value)
        #else:
        #    #DumperBase.warn('UNHANDLED TEMPLATE TYPE : %s' % kind)
        #    targs.append(stringArgs[i])  # Best we can do.
        #DumperBase.warn('TARGS: %s %s' % (nativeType.GetName(), [str(x) for x in  targs]))
        #return targs
        return None

    unnamed_type_name = re.compile(r'\((anonymous|unnamed) (struct|union|class)\)$')

    def native_type_key(self, nativeType):
        code = nativeType.GetTypeClass()
        if nativeType and code == lldb.eTypeClassTypedef:
            nativeTargetType = nativeType.GetUnqualifiedType()
            if hasattr(nativeTargetType, 'GetCanonicalType'):
                nativeTargetType = nativeTargetType.GetCanonicalType()
            return '%s{%s}' % (nativeType.name, nativeTargetType.name)
        # Don't use GetDisplayTypeName since LLDB removed the inline namespace __1
        # https://reviews.llvm.org/D74478
        name = nativeType.GetName()
        if not name:
            c = '0'
        elif self.unnamed_type_name.search(name):
            # LLDB gives all such types the same name, so tell them apart by their fields.
            c = 'u' if code == lldb.eTypeClassUnion else 's'
        else:
            return name
        fields = nativeType.get_fields_array()
        id_str = c + ''.join(['{%s:%s}' %
            (f.name, self.typeid_for_string(self.native_type_key(f.GetType())))
                for f in fields])
        return id_str

    def nativeTypeEnumDisplay(self, nativeType, intval, form):
        if hasattr(nativeType, 'get_enum_members_array'):
            enumerators = []
            flags = []
            found = False
            for enumMember in nativeType.get_enum_members_array():
                # Even when asking for signed we get unsigned with LLDB 3.8.
                value = enumMember.GetValueAsSigned()
                name = nativeType.GetName().split('::')
                name[-1] = enumMember.GetName()
                if value == intval:
                    return '::'.join(name) + ' (' + (form % intval) + ')'
                enumerators.append(('::'.join(name), value))

            given = intval
            for (name, value) in enumerators:
                if value & given != 0:
                    flags.append(name)
                    given = given & ~value
                    found = True

            if not found or given != 0:
                flags.append('unknown: %d' % given)

            return '(' + ' | '.join(flags) + ') (' + (form % intval) + ')'
        return form % intval

    def nativeDynamicType(self, address, base_typeid):
        return self.nativeDynamicType_2(address, base_typeid)

    def dynamic_type_and_address(self, base_typeid, address, use_cache=True):
        dynamic_typeid = self.dynamic_typeid_at_address(base_typeid, address, use_cache)
        if dynamic_typeid == base_typeid:
            return base_typeid, address
        # The resolved object is the complete object, which for a base that is
        # not at offset 0 (multiple inheritance) sits before the base subobject
        # the address points to. Shift by the vtable's offset-to-top (Itanium
        # C++ ABI); leave the address alone if it looks implausible.
        if self.isMsvcTarget():
            return dynamic_typeid, address
        try:
            process = self.target.GetProcess()
            error = lldb.SBError()
            ps = self.ptrSize()
            vptr = process.ReadPointerFromMemory(address, error)
            if not error.Success():
                return dynamic_typeid, address
            offsetToTop = process.ReadUnsignedFromMemory(vptr - 2 * ps, ps, error)
            if not error.Success():
                return dynamic_typeid, address
            if offsetToTop >= (1 << (8 * ps - 1)):
                offsetToTop -= (1 << (8 * ps))
            # The base subobject must stay inside the complete object.
            dynamicSize = self.type_size(dynamic_typeid)
            baseSize = self.type_size(base_typeid)
            if -(1 << 20) < offsetToTop <= 0 and dynamicSize + offsetToTop >= baseSize:
                return dynamic_typeid, address + offsetToTop
        except Exception:
            pass
        return dynamic_typeid, address

    def nativeDynamicType_1(self, address, base_typeid):
        # Solutions 1: Breaks StdUniquePtr and QVariant1 test
        return base_typeid

    def nativeDynamicType_2(self, address, base_typeid):
        # Solution 2: ~10% slower in total than Solution 1
        typename = self.type_name(base_typeid)
        #self.warn("LOOKING FOR DYN TYPE: 0x%x %s" % (address, typename))
        #self.warn(" PRETTY: 0x%x %s" % (address, self.prettySymbolByAddress(address)))

        expr = '(void*)%s' % address
        value = self.target.EvaluateExpression(expr)

        #self.warn("VALUE: %s" % value)
        if value.GetType().GetName() == "void *":
            #self.warn("NO DYN TYPE: %s" % value)
            return base_typeid

        # Dereference() yields no type where lldb sizes the class as 0, which it
        # does for some DWARF, while the pointee type is still there.
        sbtype = value.GetType().GetPointeeType()
        #self.warn("TYPE: %s" % sbtype)

        #self.warn("OUTPUT: %s" % output)
        #self.warn("DYNTYPE: %s" % dyn_typename)
        return self.from_native_type(sbtype)

    def nativeDynamicType_3(self, address, base_typeid):
        # Solution 3: Doesn't improve over 1
        typename = self.type_name(base_typeid)
        self.warn("LOOKING FOR DYN TYPE: 0x%x %s" % (address, typename))
        #self.warn(" PRETTY: 0x%x %s" % (address, self.prettySymbolByAddress(address)))
        nativeType = self.type_nativetype_cache.get(base_typeid, None)
        #self.warn(" NATIVE BASE %s" % nativeType)
        if nativeType is None:
            return base_typeid
        #versionValue = self.target.EvaluateExpression('qtHookData[2]').GetNonSyntheticValue()
        addr = lldb.SBAddress(address, self.target)
        value = self.target.CreateValueFromAddress('x', addr, nativeType)
        self.warn(" VALUE %s" % value)
        return base_typeid

    def nativeDynamicType_4(self, address, base_typeid):
        #self.warn("RESULT: %s" % result)
        #self.warn("ADDRESS: 0x%x" % address)

        #thread = self.currentThread()
        #frame = thread.GetFrameAtIndex(0)
        #expr = '(void*)%s' % address
        #value = self.target.EvaluateExpression(expr)
        #sbtype = self.lookupNativeType(typename)
        #addr = self.target.ResolveLoadAddress(address)
        #addr = lldb.SBAddress(address, self.target)
        #value = self.target.CreateValueFromAddress('x', addr, sbtype)
        #x = lldb::DynamicValueType()
        #lldb.eNoDynamicValues
        #lldb.eDynamicCanRunTarget
        #lldb.eDynamicDontRunTarget
        #dyn_value = value.GetDynamicValue(lldb.eDynamicDontRunTarget)
        #typ = dyn_value.GetType()
        self.warn("GOT DYN VALUE: %s" % dyn_value)
        #self.warn("GOT TYPE: %s FOR OBJECT AT 0x%x" % (typ, address))
        return self.from_native_type(typ)

        #result = lldb.SBCommandReturnObject()
        #cmd = 'p (void*)%s' % address
        #self.debugger.GetCommandInterpreter().HandleCommand(cmd, result)
        #if not result.Succeeded():
        #    return self.Type(self, typeid)
        #output = result.GetOutput().strip()
        #dyn_typename = output[1:output.find('$') - 4]
        #sbtype = self.lookupNativeType(dyn_typename)


    def stateName(self, s):
        try:
            # See db.StateType
            return (
                'invalid',
                'unloaded',   # Process is object is valid, but not currently loaded
                'connected',  # Process is connected to remote debug services,
                              #  but not launched or attached to anything yet
                'attaching',  # Process is currently trying to attach
                'launching',  # Process is in the process of launching
                'stopped',    # Process or thread is stopped and can be examined.
                'running',    # Process or thread is running and can't be examined.
                'stepping',   # Process or thread is in the process of stepping
                              #  and can not be examined.
                'crashed',    # Process or thread has crashed and can be examined.
                'detached',   # Process has been detached and can't be examined.
                'exited',     # Process has exited and can't be examined.
                'suspended'   # Process or thread is in a suspended state as far
            )[s]
        except Exception:
            return 'unknown(%s)' % s

    def stopReason(self, s):
        try:
            return (
                'invalid',
                'none',
                'trace',
                'breakpoint',
                'watchpoint',
                'signal',
                'exception',
                'exec',
                'plancomplete',
                'threadexiting',
                'instrumentation',
            )[s]
        except Exception:
            return 'unknown(%s)' % s

    def enumExpression(self, enumType, enumValue):
        ns = self.qtNamespace()
        return ns + 'Qt::' + enumType + '(' \
            + ns + 'Qt::' + enumType + '::' + enumValue + ')'

    def callHelper(self, rettype, value, func, args):
        # args is a tuple.
        arg = ','.join(args)
        #DumperBase.warn('PRECALL: %s -> %s(%s)' % (value.address(), func, arg))
        typename = value.type.name
        exp = '((%s*)0x%x)->%s(%s)' % (typename, value.address(), func, arg)
        #DumperBase.warn('CALL: %s' % exp)
        if not self.allowInferiorCalls:
            return None
        result = self.currentContextValue.CreateValueFromExpression('', exp)
        #DumperBase.warn('  -> %s' % result)
        return self.fromNativeValue(result)

    def pokeValue(self, type_name, *args):
        thread = self.currentThread()
        frame = thread.GetFrameAtIndex(0)
        inner = ','.join(args)
        value = frame.EvaluateExpression(type_name + '{' + inner + '}')
        #DumperBase.warn('  TYPE: %s' % value.type)
        #DumperBase.warn('  ADDR: 0x%x' % value.address)
        #DumperBase.warn('  VALUE: %s' % value)
        return value

    def nativeParseAndEvaluate(self, exp):
        if not self.allowInferiorCalls:
            return None
        thread = self.currentThread()
        frame = thread.GetFrameAtIndex(0)
        val = frame.EvaluateExpression(exp)
        #options = lldb.SBExpressionOptions()
        #val = self.target.EvaluateExpression(exp, options)
        err = val.GetError()
        if err.Fail():
            #DumperBase.warn('FAILING TO EVAL: %s' % exp)
            return None
        #DumperBase.warn('NO ERROR.')
        #DumperBase.warn('EVAL: %s -> %s' % (exp, val.IsValid()))
        return val

    def parseAndEvaluate(self, exp):
        val = self.nativeParseAndEvaluate(exp)
        return None if val is None else self.fromNativeValue(val)

    def callServiceFunction(self, function, args=None):
        strings = args or []
        literals = ', '.join('"%s"' % arg for arg in strings)
        signature = ', '.join(['const char*'] * len(strings))
        value = self.parseAndEvaluateAllowingCalls(
            '((bool(*)(%s))%s)(%s)' % (signature, function, literals))
        return None if function == 'qt_qmlDebugClearBuffer' else value

    def isWindowsTarget(self):
        return 'windows' in self.target.triple

    def isQnxTarget(self):
        return False

    def isArmArchitecture(self):
        return 'arm' in self.target.triple

    def isMsvcTarget(self):
        return 'msvc' in self.target.triple

    def prettySymbolByAddress(self, address):
        try:
            result = lldb.SBCommandReturnObject()
            # Cast the address to a function pointer to get the name and location of the function.
            expression = 'po (void (*)()){}'
            self.debugger.GetCommandInterpreter().HandleCommand(expression.format(address), result)
            output = ''
            if result.Succeeded():
                output = result.GetOutput().strip()
            if output:
                return output
        except Exception:
            pass
        return '0x%x' % address

    def fetchInternalFunctions(self):
        funcs = self.target.FindFunctions('QObject::customEvent')
        if len(funcs):
            symbol = funcs[0].GetSymbol()
            self.qtCustomEventFunc = symbol.GetStartAddress().GetLoadAddress(self.target)

        funcs = self.target.FindFunctions('QObject::property')
        if len(funcs):
            symbol = funcs[0].GetSymbol()
            self.qtPropertyFunc = symbol.GetStartAddress().GetLoadAddress(self.target)

        self.fetchInternalFunctions = lambda: None

    def extractQtVersion(self):
        for func in self.target.FindFunctions('qVersion'):
            name = func.GetSymbol().GetName()
            if name is None:
                continue
            if name.endswith('()'):
                name = name[:-2]
            if name.count(':') > 2:
                continue

            #qtNamespace = name[:name.find('qVersion')]
            #self.qtNamespace = lambda: qtNamespace

            options = lldb.SBExpressionOptions()
            res = self.target.EvaluateExpression(name + '()', options)

            if not res.IsValid() or not res.GetType().IsPointerType():
                exp = '((const char*())%s)()' % name
                res = self.target.EvaluateExpression(exp, options)

            if not res.IsValid() or not res.GetType().IsPointerType():
                exp = '((const char*())_Z8qVersionv)()'
                res = self.target.EvaluateExpression(exp, options)

            if not res.IsValid() or not res.GetType().IsPointerType():
                continue

            version = str(res)
            if version.count('.') != 2:
                continue

            version.replace("'", '"')  # Both seem possible
            version = version[version.find('"') + 1:version.rfind('"')]

            (major, minor, patch) = version.split('.')
            qtVersion = 0x10000 * int(major) + 0x100 * int(minor) + int(patch)
            return qtVersion

        try:
            versionValue = self.target.EvaluateExpression('qtHookData[2]').GetNonSyntheticValue()
            if versionValue.IsValid():
                return versionValue.unsigned
        except Exception:
            pass

        return None


    def handleCommand(self, command):
        result = lldb.SBCommandReturnObject()
        self.debugger.GetCommandInterpreter().HandleCommand(command, result)
        success = result.Succeeded()
        if success:
            self.report('output="%s"' % toCString(result.GetOutput()))
        else:
            self.report('error="%s"' % toCString(result.GetError()))

    def canonicalTypeName(self, name):
        return re.sub('\\bconst\\b', '', name).replace(' ', '')

    def removeTypePrefix(self, name):
        return re.sub('^(struct|class|union|enum|typedef) ', '', name)

    def lookupNativeType(self, name):
        #DumperBase.warn('LOOKUP TYPE NAME: %s' % name)

        typeobj = self.typeCache.get(name)
        if typeobj is not None:
            #DumperBase.warn('CACHED: %s' % name)
            return typeobj
        typeobj = self.target.FindFirstType(name)
        if typeobj.IsValid():
            #DumperBase.warn('VALID FIRST : %s' % typeobj)
            self.typeCache[name] = typeobj
            return typeobj

        # FindFirstType has a bug (in lldb) that if there are two types with the same base name
        # but different scope name (e.g. inside different classes) and the searched for type name
        # would be returned as the second result in a call to FindTypes, FindFirstType would return
        # an empty result.
        # Therefore an additional call to FindTypes is done as a fallback.
        # Note that specifying a prefix like enum or typedef or class will make the call fail to
        # find the type, thus the prefix is stripped.
        nonPrefixedName = self.canonicalTypeName(self.removeTypePrefix(name))
        if re.match(r'^.+\(.*\)', nonPrefixedName) is not None:
            return lldb.SBType()

        typeobjlist = self.target.FindTypes(nonPrefixedName)
        if typeobjlist.IsValid():
            for typeobj in typeobjlist:
                n = self.canonicalTypeName(self.removeTypePrefix(typeobj.GetName()))
                if n == nonPrefixedName:
                    #DumperBase.warn('FOUND TYPE USING FindTypes : %s' % typeobj)
                    self.typeCache[name] = typeobj
                    return typeobj
        if name.endswith('*'):
            #DumperBase.warn('RECURSE PTR')
            typeobj = self.lookupNativeType(name[:-1].strip())
            if typeobj is not None:
                #DumperBase.warn('RECURSE RESULT: %s' % typeobj.GetPointerType())
                return typeobj.GetPointerType()

            #typeobj = self.target.FindFirstType(name[:-1].strip())
            #if typeobj.IsValid():
            #    self.typeCache[name] = typeobj.GetPointerType()
            #    return typeobj.GetPointerType()

        if name.endswith(' const'):
            #DumperBase.warn('LOOKUP END CONST')
            typeobj = self.lookupNativeType(name[:-6])
            if typeobj is not None:
                return typeobj

        if name.startswith('const '):
            #DumperBase.warn('LOOKUP START CONST')
            typeobj = self.lookupNativeType(name[6:])
            if typeobj is not None:
                return typeobj

        # For QMetaType based typenames we have to re-format the type name.
        # Converts "T<A,B<C,D>>"" to "T<A, B<C, D> >" since FindFirstType
        # expects it that way.
        name = name.replace(',', ', ').replace('>>', '> >')
        typeobj = self.target.FindFirstType(name)
        if typeobj.IsValid():
            self.typeCache[name] = typeobj
            return typeobj

        return lldb.SBType()


    def nativeStructAlignment(self, nativeType):
        #DumperBase.warn("NATIVE ALIGN FOR %s" % nativeType.name)
        def handleItem(nativeFieldType, align):
            a = self.type_alignment(self.from_native_type(nativeFieldType))
            return a if a > align else align
        align = 1
        for f in nativeType.get_fields_array():
            align = handleItem(f.type, align)
        return align


    def setupInferior(self, args):
        """ Set up SBTarget instance """

        error = lldb.SBError()

        self.executable_ = args['executable']
        self.startMode_ = args.get('startmode', 1)
        self.breakOnMain_ = args.get('breakonmain', 0)
        self.mainFunction_ = args.get('mainfunction') or 'main'
        self.useTerminal_ = args.get('useterminal', 0)
        self.firstStop_ = True
        pargs = self.hexdecode(args.get('processargs', ''))
        self.processArgs_ = pargs.split('\0') if len(pargs) else []
        self.environment_ = args.get('environment', [])
        self.environment_ = list(map(lambda x: self.hexdecode(x), self.environment_))
        self.attachPid_ = args.get('attachpid', 0)
        self.deviceUuid_ = args.get('deviceUuid', '')
        self.sysRoot_ = args.get('sysroot', '')
        self.remoteChannel_ = args.get('remotechannel', '')
        self.platform_ = args.get('platform', '')
        self.nativeMixed = int(args.get('nativemixed', 0))
        self.symbolFile_ = args['symbolfile'];
        self.workingDirectory_ = args.get('workingdirectory', '')
        if self.workingDirectory_ == '':
            try:
                self.workingDirectory_ = os.getcwd()
            except Exception:  # Could have been deleted in the mean time.
                pass

        if self.platform_:
            self.debugger.SetCurrentPlatform(self.platform_)
        # sysroot has to be set *after* the platform
        if self.sysRoot_:
            self.debugger.SetCurrentPlatformSDKRoot(self.sysRoot_)

        # Work around llvm/llvm-project#166480: loading the modules of an
        # attached process in parallel deadlocks LLDB 21, and crashes it while
        # several modules are fetched through adb at once. LLDB versions
        # without the setting refuse it, which is harmless.
        if self.platform_ == 'remote-android':
            self.commandOutput('settings set target.parallel-module-load false')

        # There seems to be some kind of unexpected behavior, or bug in LLDB
        # such that target.Attach(attachInfo, error) below does not create
        # a valid process if this symbolFile here is valid.
        if self.startMode_ == DebuggerStartMode.AttachExternal:
            self.symbolFile_ = ''

        if self.startMode_ == DebuggerStartMode.AttachToIosDevice:
            # The script code depends on a target from now on,
            # so we already need to attach with the special Apple lldb debugger commands
            self.runDebuggerCommand('device select ' + self.deviceUuid_)
            self.runDebuggerCommand('device process attach -p ' + str(self.attachPid_))
            self.target = self.debugger.GetSelectedTarget()
        else:
            self.target = self.debugger.CreateTarget(
                self.symbolFile_, None, self.platform_, True, error)

        if not error.Success():
            self.report(self.describeError(error))
            self.reportState('enginerunfailed')
            return

        if not self.target:
            self.report('Debugger failed to create target.')
            self.reportState('enginerunfailed')
            return

        broadcaster = self.target.GetBroadcaster()
        listener = self.debugger.GetListener()
        broadcaster.AddListener(listener, lldb.SBProcess.eBroadcastBitStateChanged)
        listener.StartListeningForEvents(broadcaster, lldb.SBProcess.eBroadcastBitStateChanged)
        broadcaster.AddListener(listener, lldb.SBTarget.eBroadcastBitBreakpointChanged)
        listener.StartListeningForEvents(
            broadcaster, lldb.SBTarget.eBroadcastBitBreakpointChanged)
        moduleBits = lldb.SBTarget.eBroadcastBitModulesLoaded | lldb.SBTarget.eBroadcastBitModulesUnloaded
        broadcaster.AddListener(listener, moduleBits)
        listener.StartListeningForEvents(broadcaster, moduleBits)

        if self.nativeMixed:
            self.interpreterEventBreakpoint = self.createInternalBreakpoint(
                self.target.BreakpointCreateByName, 'qt_qmlDebugMessageAvailable')
            self.createInterpreterResolverHookBreakpoint()
            # The service the interpreter needs is enabled from this hook, and
            # that has to happen before the inferior compiles its QML, which is
            # well before a QML breakpoint could ask for the hook.
            self.ensureInterpreterAvailabilityHook()

        self.createSpecialBreakpoints(args)

        state = 1 if self.target.IsValid() else 0
        self.reportResult('success="%s",msg="%s",exe="%s"'
                          % (state, toCString(error), toCString(self.executable_)), args)

    # Breakpoints on abort(), qWarning() and qFatal() the user asked for through
    # the settings rather than the breakpoint view, so they stay ours: the names
    # depend on the Qt namespace, and nobody is to see them as breakpoints of
    # their own.
    def createSpecialBreakpoints(self, args):
        specs = []
        if args.get('breakonabort', 0):
            specs.append('abort')
        if args.get('breakonwarning', 0) or args.get('breakonfatal', 0):
            try:
                ns = self.qtNamespace()
            except Exception:
                ns = ''
            if args.get('breakonwarning', 0):
                specs.append(ns + 'qWarning')
                specs.append(ns + 'QMessageLogger::warning')
            if args.get('breakonfatal', 0):
                specs.append(ns + 'qFatal')
                specs.append(ns + 'QMessageLogger::fatal')
        if not specs:
            return
        # Prologue skipping lands behind the raise() inside abort(), so the
        # breakpoint would only be reached once the signal is already out.
        skipPrologue = self.settingValue('target.skip-prologue')
        self.commandOutput('settings set target.skip-prologue false')
        for spec in specs:
            bp = self.createInternalBreakpoint(self.target.BreakpointCreateByName, spec)
            if bp.IsValid():
                self.specialBreakpoints.append(bp)
        if skipPrologue:
            self.commandOutput('settings set target.skip-prologue %s' % skipPrologue)

    def commandOutput(self, command):
        result = lldb.SBCommandReturnObject()
        self.debugger.GetCommandInterpreter().HandleCommand(command, result)
        return result.GetOutput() or ''

    def settingValue(self, name):
        # Printed as 'name (boolean) = true', so the value is behind the '= '.
        output = self.commandOutput('settings show %s' % name)
        return output.split('= ')[-1].strip() if '= ' in output else ''

    def runEngine(self, args):
        """ Set up SBProcess instance """

        error = lldb.SBError()

        if self.startMode_ == DebuggerStartMode.AttachExternal:
            attach_info = lldb.SBAttachInfo(self.attachPid_)
            if self.breakOnMain_:
                self.createBreakpointAtMain()
            self.process = self.target.Attach(attach_info, error)
            if not error.Success():
                self.reportState('enginerunfailed')
            else:
                self.report('pid="%s"' % self.process.GetProcessID())
                self.reportState('enginerunandinferiorstopok')

        elif (self.startMode_ == DebuggerStartMode.AttachToRemoteServer
                    and self.platform_ == 'remote-android'):

            connect_options = lldb.SBPlatformConnectOptions(self.remoteChannel_)
            target_platform = self.target.GetPlatform()

            res = target_platform.ConnectRemote(connect_options)

            is_connected = target_platform.IsConnected()

            DumperBase.warn("CONNECT: %s %s target platform: %s connected: %s"
                % (res, self.remoteChannel_, target_platform.GetName(), is_connected))

            if not res.Success():
                self.report(self.describeError(res))
                self.reportState('enginerunfailed')
                return

            if not is_connected:
                self.report('Could not connect to debug server')
                self.reportState('enginerunfailed')
                return

            attach_info = lldb.SBAttachInfo(self.attachPid_)
            self.process = self.target.Attach(attach_info, error)
            if not error.Success():
                self.report(self.describeError(error))
                self.reportState('enginerunfailed')
            else:
                self.report('pid="%s"' % self.process.GetProcessID())
                self.reportState('enginerunandinferiorstopok')

        elif (self.startMode_ == DebuggerStartMode.AttachToRemoteServer
              or self.startMode_ == DebuggerStartMode.AttachToRemoteProcess) \
                and not self.platform_:
            # Plain "target remote"-equivalent: no platform/lldb-server
            # abstraction, just the raw gdb remote protocol gdbserver speaks.
            url = "connect://" + self.remoteChannel_
            self.process = self.target.ConnectRemote(
                self.debugger.GetListener(), url, "gdb-remote", error)
            if not error.Success():
                self.report(self.describeError(error))
                self.reportState('enginerunfailed')
                return
            self.report('pid="%s"' % self.process.GetProcessID())
            self.reportState('enginerunandinferiorstopok')

        elif (self.startMode_ == DebuggerStartMode.AttachToRemoteServer
              or self.startMode_ == DebuggerStartMode.AttachToRemoteProcess):
            if self.platform_ == 'remote-ios':
                self.process = self.target.ConnectRemote(
                    self.debugger.GetListener(),
                    self.remoteChannel_, None, error)
            else:
                if self.platform_ == "remote-macosx":
                    self.report("Connecting to remote target: connect://%s" % self.remoteChannel_)
                    self.process = self.target.ConnectRemote(
                        self.debugger.GetListener(),
                        "connect://" + self.remoteChannel_, None, error)

                    if not error.Success():
                        self.report("Failed to connect to remote target: %s" % error.GetCString())
                        self.reportState('enginerunfailed')
                        return

                    if self.breakOnMain_:
                        self.createBreakpointAtMain()

                    DumperBase.warn("PROCESS: %s (%s)" % (self.process, error.Success() and "Success" or error.GetCString()))
                elif self.platform_ == "remote-ohos":
                    # The platform on the other side knows the process and what it has
                    # mapped, so attaching through it is what makes symbols work.
                    self.readArkReleasePort()
                    # A server the system starts comes with its full URL, and it may not
                    # listen yet when the system says it started.
                    patience = 2.0 if '://' in self.remoteChannel_ else 0
                    url = self.remoteChannel_ if patience else "connect://" + self.remoteChannel_
                    self.report("Connecting to remote platform: %s" % url)
                    platform = self.target.GetPlatform()
                    options = lldb.SBPlatformConnectOptions(url)
                    error = firstError = platform.ConnectRemote(options)
                    deadline = time.monotonic() + patience
                    while not error.Success() and time.monotonic() < deadline:
                        time.sleep(0.25)
                        error = platform.ConnectRemote(options)
                    if not error.Success():
                        self.releaseDetached()
                        self.report("Failed to connect to remote platform (%s): %s"
                                    % (url, firstError.GetCString()))
                        self.reportState('enginerunfailed')
                        return

                    self.process = self.target.Attach(
                        lldb.SBAttachInfo(self.attachPid_), error)
                    if not error.Success():
                        self.releaseDetached()
                        self.report("Failed to attach to %s: %s"
                                    % (self.attachPid_, error.GetCString()))
                        self.reportState('enginerunfailed')
                        return
                    if self.breakOnMain_:
                        self.createBreakpointAtMain()
                    for command in args.get('commandsafterconnect', []):
                        command = self.hexdecode(command)
                        if command.strip():
                            self.runDebuggerCommand(command)
                    if self.arkReleasePort_ is None:
                        self.placeMappedModules()
                        self.watchLoaderForMappedModules()
                        self.watchMappedHost()
                    # Attaching stops the process, and saying so is what keeps the
                    # engine's idea of the state and LLDB's the same.
                    self.report('pid="%s"' % self.process.GetProcessID())
                    self.reportState('enginerunandinferiorstopok')

                elif self.platform_ == "remote-linux":
                    self.report("Connecting to remote target: connect://%s" % self.remoteChannel_)

                    platform = self.target.GetPlatform()
                    url = "connect://" + self.remoteChannel_
                    conOptions = lldb.SBPlatformConnectOptions(url)
                    error = platform.ConnectRemote(conOptions)

                    if not error.Success():
                        self.report("Failed to connect to remote target (%s): %s" % (url, error.GetCString()))
                        self.reportState('enginerunfailed')
                        return

                    f = lldb.SBFileSpec()
                    f.SetFilename(self.executable_)
                    launchInfo = lldb.SBLaunchInfo(self.processArgs_)
                    launchInfo.SetWorkingDirectory(self.workingDirectory_)
                    launchInfo.SetWorkingDirectory('/tmp')
                    launchInfo.SetEnvironmentEntries(self.environment_, False)
                    launchInfo.SetExecutableFile(f, True)
                    self.process = self.target.Launch(launchInfo, error)

                    if not error.Success():
                        self.report("Failed to launch remote target: %s" % (error.GetCString()))
                        self.reportState('enginerunfailed')
                        return
                    else:
                        self.report("Process has launched.")

                    if self.breakOnMain_:
                        self.createBreakpointAtMain()

                else:
                    self.report("Unsupported platform: %s" % self.platform_)
                    self.reportState('enginerunfailed')
                    return

            if not error.Success():
                self.report(self.describeError(error))
                self.reportState('enginerunfailed')
                return

            # Even if it stops it seems that LLDB assumes it is running
            # and later detects that it did stop after all, so it is be
            # better to mirror that and wait for the spontaneous stop. The platform that
            # attaches said where it stands itself, and saying it again races the continue
            # the engine answers that with.
            if self.platform_ != "remote-ohos":
                self.reportState('enginerunandinferiorrunok')

        elif self.startMode_ == DebuggerStartMode.AttachCore:
            coreFile = args.get('coreFile', '')
            self.process = self.target.LoadCore(coreFile)
            if self.process.IsValid():
                self.reportState('enginerunokandinferiorunrunnable')
            else:
                self.reportState('enginerunfailed')
        elif self.startMode_ == DebuggerStartMode.AttachToIosDevice:
            # Already attached in setupInferior (to get a SBTarget),
            # just get the process from it
            self.process = self.target.GetProcess()
            self.reportState('enginerunandinferiorrunok')
        else:
            launchInfo = lldb.SBLaunchInfo(self.processArgs_)
            launchInfo.SetWorkingDirectory(self.workingDirectory_)
            launchInfo.SetEnvironmentEntries(self.environment_, False)
            if self.breakOnMain_:
                self.createBreakpointAtMain()
            self.process = self.target.Launch(launchInfo, error)
            if not error.Success():
                self.report(self.describeError(error))
                self.reportState('enginerunfailed')
                return
            self.report('pid="%s"' % self.process.GetProcessID())
            self.reportState('enginerunandinferiorrunok')

        s = threading.Thread(target=self.loop, args=[])
        s.start()

    # Writing one byte asks less of the session than evaluating an expression: no
    # types and no evaluator, only the module's own symbol table and its mapping.
    def pokeByte(self, moduleName, symbolName, value):
        address = self.symbolLoadAddress(moduleName, symbolName)
        if address is None:
            return False
        error = lldb.SBError()
        if self.process.WriteMemory(address, bytes([value]), error) == 1 and error.Success():
            self.report('Wrote %s to %s!%s at 0x%x.' % (value, moduleName, symbolName, address))
            return True
        self.report('Could not write %s!%s at 0x%x: %s'
                    % (moduleName, symbolName, address, error.GetCString()))
        return False

    def symbolLoadAddress(self, moduleName, symbolName):
        for module in self.target.modules:
            if module.GetFileSpec().GetFilename() != moduleName:
                continue
            symbol = module.FindSymbol(symbolName)
            if not symbol.IsValid():
                continue
            address = symbol.GetStartAddress().GetLoadAddress(self.target)
            if address != lldb.LLDB_INVALID_ADDRESS:
                return address
        return None

    def execSearchPaths(self):
        result = lldb.SBCommandReturnObject()
        self.debugger.GetCommandInterpreter().HandleCommand(
            'settings show target.exec-search-paths', result)
        # The entries are printed as '[0]: /some/where  [1]: /elsewhere', all on one
        # line, so the indices are what separates them rather than a newline.
        entries = re.split(r'\[\d+\]:\s*', result.GetOutput() or '')[1:]
        return [entry.strip() for entry in entries if entry.strip()]

    # The program that mapped the binary holds main() back until this is written, because
    # the platform lets nobody write text it has made executable, a breakpoint included.
    # The loader reads its own list on the first resume and keeps only what it mapped
    # itself, which drops the placed modules and any breakpoint bound in them while the
    # process runs, where nothing can be written. So the program calls qtcHostWaiting
    # while it holds, and the stop there is where the modules are put back and the
    # program is let go.
    def watchMappedHost(self):
        breakpoint = self.target.BreakpointCreateByName('qtcHostWaiting')
        breakpoint.SetScriptCallbackBody(
            'return lldb.theDumper.restoreMappedModulesAtStop(releaseHost=True)')

    def releaseMappedHost(self):
        if self.releasedHost_:
            return
        symbols = self.target.FindSymbols('qtcHostRelease')
        if not symbols.GetSize():
            return
        address = symbols.GetContextAtIndex(0).GetSymbol().GetStartAddress()
        error = lldb.SBError()
        self.process.WriteMemory(address.GetLoadAddress(self.target), bytes([1, 0, 0, 0]), error)
        if error.Success():
            self.releasedHost_ = True
        else:
            self.report('Cannot release the hosted binary: %s' % error.GetCString())

    # A program that maps a library into memory of its own, where the memory map names no
    # file, reports where, and the run passes that on as a call to this.
    def placeModule(self, path, slide):
        module = self.target.AddModule(path, None, None)
        if not module or not self.target.SetModuleLoadAddress(module, slide).Success():
            self.report('Cannot place %s at 0x%x.' % (path, slide))
            return
        self.reportedModules_[module.GetFileSpec().GetFilename()] = (path, slide)

    def isPlacedAt(self, path, slide):
        header = self.target.FindModule(lldb.SBFileSpec(path)).GetObjectFileHeaderAddress()
        address = header.GetLoadAddress(self.target)
        return address != lldb.LLDB_INVALID_ADDRESS and address - header.GetFileAddress() == slide

    def restoreMappedModules(self):
        for path, slide in list(self.reportedModules_.values()):
            if not self.isPlacedAt(path, slide):
                self.placeModule(path, slide)
        if not self.loaderListsModules():
            self.placeMappedModulesNow()

    def placeExclusively(self, place):
        if not self.placingModules_.acquire(False):
            return
        try:
            place()
            self.releaseApplication()
        finally:
            self.placingModules_.release()

    # An exception in a breakpoint callback makes lldb keep the stop.
    def restoreMappedModulesAtStop(self, releaseHost=False):
        try:
            self.placeExclusively(self.restoreMappedModules)
            if releaseHost:
                self.releaseMappedHost()
        except Exception as error:
            self.report('Cannot restore the mapped modules: %s' % error)
        return False

    def loaderListsModules(self):
        if self.loaderListsModules_:
            return True
        executable = self.target.GetExecutable().GetFilename()
        for module in self.target.modules:
            name = module.GetFileSpec().GetFilename()
            if (not name or name in self.placedModules_ or name in self.reportedModules_
                    or name == executable or name == '[vdso]' or self.isLoader(name)):
                continue
            if module.GetObjectFileHeaderAddress().GetLoadAddress(self.target) \
                    != lldb.LLDB_INVALID_ADDRESS:
                self.loaderListsModules_ = True
                break
        return self.loaderListsModules_

    # A platform that did not launch the process reports no module list for it, so
    # nothing is loaded: no frame can be named and no breakpoint can be placed. The
    # memory regions do say which file is mapped where, so the libraries that are
    # available on this side are placed at the address the process has them at.
    def placeMappedModules(self):
        self.placeExclusively(self.placeMappedModulesNow)

    def localCopies(self, paths):
        if paths != self.localCopyPaths_:
            self.localCopyPaths_ = paths
            self.localCopies_ = {}
            for path in paths:
                try:
                    names = os.listdir(path)
                except OSError:
                    continue
                for name in names:
                    self.localCopies_.setdefault(name, os.path.join(path, name))
        return self.localCopies_

    def placeMappedModulesNow(self):
        paths = self.execSearchPaths()
        if not paths:
            return
        # A library is mapped in several parts; the lowest one is where it was loaded.
        mapped = {}
        regions = self.process.GetMemoryRegions()
        info = lldb.SBMemoryRegionInfo()
        for index in range(regions.GetSize()):
            if not regions.GetMemoryRegionAtIndex(index, info):
                continue
            name = info.GetName()
            # A versioned soname does not end in ".so", and the loader is one of those.
            if not name or not (name.endswith('.so') or '.so.' in name):
                continue
            base = info.GetRegionBase()
            key = os.path.basename(name)
            if base < mapped.get(key, (base + 1, ''))[0]:
                mapped[key] = (base, name)

        placed = 0
        copies = self.localCopies(paths)
        for key, (base, remote) in mapped.items():
            if key in self.reportedModules_:
                continue
            local = copies.get(key)
            if not local and self.isLoader(key):
                local = self.fetchedFromDevice(remote)
            if not local:
                continue
            module = self.target.AddModule(local, None, None)
            if module and self.target.SetModuleLoadAddress(module, base).Success():
                self.placedModules_.add(key)
                placed += 1
        if placed:
            self.report('Placed %s module(s) from the memory map of the process.' % placed)

    # The application holds itself in a constructor of an injected library until this byte
    # is cleared. That library is mapped together with the application's own one, which the
    # framework opens long after the process starts, so the byte is written whenever a
    # placement has made the module reachable, until one of the attempts lands.
    def releaseApplication(self):
        if self.releasedApplication_:
            return
        if self.pokeByte('libqtcwait.so', 'qtc_waitForDebugger', 0):
            self.releasedApplication_ = True

    @staticmethod
    def isLoader(basename):
        return basename.startswith('ld-musl') or basename.startswith('ld-linux')

    # The loader exists only on the device, and without it _dl_debug_state cannot be
    # found, so that one file is worth fetching. The platform can read it even though
    # it refuses the /proc entries of the process.
    def fetchedFromDevice(self, remotePath):
        # Not at the top: older Python zips bundled with LLDB on Windows lack tempfile.
        import tempfile
        directory = os.path.join(tempfile.gettempdir(), 'qtc-device-modules')
        local = os.path.join(directory, os.path.basename(remotePath))
        if os.path.exists(local):
            return local
        try:
            os.makedirs(directory, exist_ok=True)
        except OSError:
            return None
        error = self.target.GetPlatform().Get(lldb.SBFileSpec(remotePath),
                                              lldb.SBFileSpec(local))
        if error.Success() and os.path.exists(local):
            return local
        return None

    # Placing them once only covers what was mapped at the time. The loader calls
    # _dl_debug_state after it has mapped an object and before it runs that object's
    # initializers, so stopping there is what lets a library loaded later be placed
    # while a breakpoint in it can still be resolved.
    def watchLoaderForMappedModules(self):
        breakpoint = self.target.BreakpointCreateByName('_dl_debug_state')
        if not breakpoint.GetNumLocations():
            return
        error = breakpoint.SetScriptCallbackBody(
            'return lldb.theDumper.restoreMappedModulesAtStop()')
        if error.Success():
            self.loaderWatched_ = True
            self.report('Watching the loader for libraries mapped later.')

    # Started by the system for debugging, the application waits for its ArkTS debugger
    # before any of its code runs, and the system's own loader brings in what it loads,
    # so LLDB lists every library itself. Qt Creator forwards that debugger to this port.
    def readArkReleasePort(self):
        port = os.environ.get('QTC_HARMONYOS_ARK_PORT')
        self.arkReleasePort_ = int(port) if port else None

    # The application answers its ArkTS debugger only while it runs, and runs its own
    # code only once let go, which is to happen once LLDB holds it with its breakpoints.
    def startArkRelease(self):
        if self.arkReleasePort_ is None or self.arkRelease_ is not None:
            return
        with self.arkLock_:
            if self.arkRelease_ is None:
                self.arkRelease_ = threading.Thread(target=self.releaseFromArk, daemon=True)
                self.arkRelease_.start()

    # Detached from, or never attached to, the application runs on its own once let go,
    # so the wait for that is bounded and never ends it.
    def releaseDetached(self, detach=None):
        with self.arkLock_:
            self.arkDetached_ = self.arkReleasePort_ is not None
        result = detach() if detach else None
        if self.arkDetached_:
            self.startArkRelease()
            self.arkRelease_.join(5)
        return result

    def arkReleaseState(self):
        if self.arkDetached_:
            return 'running'
        state = self.process.GetState()
        if self.isShuttingDown_ or state in self.goneStates:
            return 'gone'
        return 'running' if state in (lldb.eStateRunning, lldb.eStateStepping) else 'stopped'

    # Runs in a thread of its own. An application its ArkTS debugger refuses to let go
    # would not even show a window, so it is ended, unless it was detached from. Any other
    # failure closes the connection, and that lets it go as well.
    def releaseFromArk(self):
        import arkrelease
        try:
            if arkrelease.release(self.arkReleasePort_, self.arkReleaseState):
                self.report('Released the application from its ArkTS debugger.')
            return
        except Exception as error:
            if self.arkReleaseState() == 'gone':
                return
            message = 'Cannot release the application from its ArkTS debugger: %s' % error
            self.report('bridgemessage={msg="%s",channel="%s"}'
                        % (toCString(message), LogChannel.AppError))
            if not isinstance(error, arkrelease.RefusedError):
                return
        with self.arkLock_:
            if not self.arkDetached_:
                self.killInferior()

    def loop(self):
        event = lldb.SBEvent()
        listener = self.debugger.GetListener()
        while True:
            if listener.WaitForEvent(1, event):
                self.handleEvent(event)
            if self.resendInterrupt_:
                self.followUpInterrupt()

    def describeError(self, error):
        desc = lldb.SBStream()
        error.GetDescription(desc)
        result = 'success="%d",' % int(error.Success())
        result += 'error={type="%s"' % error.GetType()
        if error.GetType():
            result += ',status="%s"' % error.GetCString()
        result += ',code="%s"' % error.GetError()
        result += ',desc="%s"}' % toCString(desc.GetData())
        return result

    def describeStatus(self, status):
        return 'status="%s",' % toCString(status)

    def describeLocation(self, frame):
        if int(frame.pc) == 0xffffffffffffffff:
            return ''
        fileName = fileNameAsString(frame.line_entry.file)
        function = frame.GetFunctionName()
        line = frame.line_entry.line
        return 'location={file="%s",line="%s",address="%s",function="%s"}' \
            % (fileName, line, frame.pc, function)

    def currentThread(self):
        return None if self.process is None else self.process.GetSelectedThread()

    def currentFrame(self):
        thread = self.currentThread()
        return None if thread is None else thread.GetSelectedFrame()

    def watchedValue(self, expression):
        frame = self.currentFrame()
        if frame is None:
            return None
        value = frame.EvaluateExpression(expression)
        return value.GetValue() if value.IsValid() else None

    @staticmethod
    def isReportableStopReason(reason):
        return reason in (lldb.eStopReasonBreakpoint, lldb.eStopReasonException,
                          lldb.eStopReasonPlanComplete, lldb.eStopReasonSignal,
                          lldb.eStopReasonWatchpoint)

    def firstStoppedThread(self):
        for i in range(0, self.process.GetNumThreads()):
            thread = self.process.GetThreadAtIndex(i)
            if self.isReportableStopReason(thread.GetStopReason()):
                return thread
        return None

    # Several threads can stop at once, and a thread that did not run since
    # the previous stop still answers with the reason it stopped for then:
    # stepping a line resumes the stepping thread alone. The selected thread
    # is the one that was stepped or continued, so a reason of its own belongs
    # to this stop, and a finished step is the next best guess.
    def threadToReport(self):
        selected = self.process.GetSelectedThread()
        if selected.IsValid() and self.isReportableStopReason(selected.GetStopReason()):
            return selected
        for i in range(0, self.process.GetNumThreads()):
            thread = self.process.GetThreadAtIndex(i)
            if thread.GetStopReason() == lldb.eStopReasonPlanComplete:
                return thread
        return self.firstStoppedThread()

    def reportStopReason(self, thread):
        # A stop nothing else reports is a bare "Stopped" to the engine: the
        # plan lldb completed is all there is to name it by.
        reason = thread.GetStopReason()
        if reason in (lldb.eStopReasonInvalid, lldb.eStopReasonNone,
                      lldb.eStopReasonBreakpoint, lldb.eStopReasonWatchpoint,
                      lldb.eStopReasonSignal, lldb.eStopReasonException):
            return
        self.report('stopreason="%s"' % self.stopReason(reason))

    def signalName(self, signo):
        try:
            return self.process.GetUnixSignals().GetSignalAsCString(signo) or ''
        except Exception:
            return ''

    def reportSignalStop(self, thread):
        # A spontaneous stop caused by a signal or exception (e.g. SIGSEGV on a
        # bad pointer access) is otherwise only visible as a bare "Stopped".
        # Surface the signal to the engine like GdbEngine does so the user gets
        # a status message and, optionally, a dialog. QTCREATORBUG-11049.
        reason = thread.GetStopReason()
        if reason != lldb.eStopReasonSignal and reason != lldb.eStopReasonException:
            return
        name = ''
        signo = None
        if reason == lldb.eStopReasonSignal and thread.GetStopReasonDataCount() > 0:
            signo = thread.GetStopReasonDataAtIndex(0)
            name = self.signalName(signo)
        # Debugger-control signals used to interrupt/step the inferior are
        # expected and must not be reported as a crash.
        if name in ('SIGINT', 'SIGSTOP', 'SIGCONT', 'SIGTRAP'):
            return
        self.lastSignalNumber = signo
        self.lastSignalName = name
        meaning = thread.GetStopDescription(1024) or ''
        # LLDB prefixes the description with "signal <NAME>: "; drop it so the
        # signal name is not repeated in the assembled status message.
        prefix = 'signal %s: ' % name
        if name and meaning.startswith(prefix):
            meaning = meaning[len(prefix):]
        self.report('signal-received={name="%s",meaning="%s"}'
                    % (toCString(name), toCString(meaning)))

    def fetchThreads(self, args):
        result = 'threads=['
        for i in range(0, self.process.GetNumThreads()):
            thread = self.process.GetThreadAtIndex(i)
            if thread.is_suspended:
                state = 'suspended'
            elif thread.is_stopped or self.process.GetState() == lldb.eStateStopped:
                # A thread of a stopped process is stopped, whatever it answers
                # for itself: lldb keeps the state on the process.
                state = 'stopped'
            else:
                state = 'running'
            reason = thread.GetStopReason()
            # The index id is a 1-based ordinal with the main thread at 1,
            # unlike the raw OS thread id, which stays in the target id.
            result += '{id="%d"' % thread.GetIndexID()
            result += ',target-id="Thread 0x%x"' % thread.GetThreadID()
            result += ',index="%s"' % i
            result += ',details="%s"' % toCString(thread.GetQueueName() or '')
            result += ',stop-reason="%s"' % self.stopReason(reason)
            # Named the way breakpointhit and watchpointhit name it.
            if reason == lldb.eStopReasonBreakpoint and thread.GetStopReasonDataCount() > 0:
                result += ',stop-breakpoint="%d"' % thread.GetStopReasonDataAtIndex(0)
            elif reason == lldb.eStopReasonWatchpoint and thread.GetStopReasonDataCount() > 0:
                result += ',stop-breakpoint="%d"' % (qqWatchpointOffset
                                                     + thread.GetStopReasonDataAtIndex(0))
            elif reason == lldb.eStopReasonSignal and thread.GetStopReasonDataCount() > 0:
                name = self.signalName(thread.GetStopReasonDataAtIndex(0))
                if name:
                    result += ',stop-signal="%s"' % name
            result += ',state="%s"' % state
            result += ',name="%s"' % toCString(thread.GetName())
            result += ',frame={'
            frame = thread.GetFrameAtIndex(0)
            result += 'pc="0x%x"' % frame.pc
            result += ',addr="0x%x"' % frame.pc
            result += ',fp="0x%x"' % frame.fp
            result += ',func="%s"' % frame.GetFunctionName()
            result += ',line="%s"' % frame.line_entry.line
            result += ',fullname="%s"' % fileNameAsString(frame.line_entry.file)
            result += ',file="%s"' % fileNameAsString(frame.line_entry.file)
            result += '}},'

        result += '],current-thread-id="%d"' % self.currentThread().GetIndexID()
        self.reportResult(result, args)

    def firstUsableFrame(self, thread):
        for i in range(10):
            frame = thread.GetFrameAtIndex(i)
            lineEntry = frame.GetLineEntry()
            line = lineEntry.GetLine()
            if line != 0:
                return i
        return None

    def fetchStack(self, args):
        if not self.process:
            self.reportResult('msg="No process"', args)
            return
        thread = self.currentThread()
        if not thread:
            self.reportResult('msg="No thread"', args)
            return

        isNativeMixed = int(args.get('nativemixed', 0))
        extraQml = int(args.get('extraqml', '0'))

        limit = args.get('stacklimit', -1)
        (n, isLimited) = (limit, True) if limit > 0 else (thread.GetNumFrames(), False)
        self.currentCallContext = None
        result = 'stack={current-thread="%d"' % thread.GetIndexID()
        result += ',frames=['

        ii = 0
        if extraQml:
            ns = self.qtNamespace()
            needle = self.qtNamespace() + 'QV4::ExecutionEngine'
            pats = [
                    '{0}qt_v4StackTraceForEngine((void*)0x{1:x})',
                    '{0}qt_v4StackTrace((({0}QV4::ExecutionEngine *)0x{1:x})->currentContext())',
                    '{0}qt_v4StackTrace((({0}QV4::ExecutionEngine *)0x{1:x})->currentContext)',
                   ]
            done = False
            while ii < n and not done:
                res = None
                frame = thread.GetFrameAtIndex(ii)
                if not frame.IsValid():
                    break
                for variable in frame.GetVariables(True, True, False, True):
                    if not variable.GetType().IsPointerType():
                        continue
                    derefvar = variable.Dereference()
                    if derefvar.GetType().GetName() != needle:
                        continue
                    addr = derefvar.GetLoadAddress()
                    for pat in pats:
                        exp = pat.format(ns, addr)
                        val = frame.EvaluateExpression(exp)
                        err = val.GetError()
                        res = str(val)
                        if err.Fail():
                            continue
                        pos = res.find('"stack=[')
                        if pos == -1:
                            continue
                        res = res[pos + 8:-2]
                        res = res.replace('\\\"', '\"')
                        res = res.replace('func=', 'function=')
                        result += res
                        done = True
                        break
                ii += 1
            # if we have not found a qml stack do not omit original stack
            if not done:
                DumperBase.warn("Failed to fetch qml stack - you need Qt debug information")
                ii = 0

        # Pre-pass: find where the QML frames will be spliced and the
        # contiguous metacall machinery run leading down to it, so those
        # frames (e.g. qt_static_metacall, QMetaObject::metacall between a
        # C++ method and its QML caller) can be de-emphasized too.
        preSpliceMachineryPcs = set()
        if isNativeMixed:
            pending = []
            for k in range(n):
                scan = thread.GetFrameAtIndex(k)
                if not scan.IsValid():
                    break
                scanName = scan.GetFunctionName() or ''
                if ('qt_qmlDebugMessageAvailable' in scanName
                        or 'QV4::Moth::VME::' in scanName):
                    preSpliceMachineryPcs.update(pending)
                    break
                if self.isQmlCallMachineryFrame(scan):
                    pending.append(scan.GetPC())
                else:
                    pending = []  # only the run immediately above the splice

        # A stop on the interpreter message watch lands inside the service's
        # own notification plumbing rather than on the hook the splice keys on,
        # so the run at the top of the stack is machinery as well. Recognized
        # by name, since the pre-pass below goes by source path and a moc file
        # in the middle of the run breaks it.
        top = thread.GetFrameAtIndex(0)
        inMachineryBlock = isNativeMixed and top.IsValid() \
            and self.isInterpreterMachineryFrame(top.GetFunctionName())
        splicedQml = False
        for i in range(n - ii):
            frame = thread.GetFrameAtIndex(i)
            if not frame.IsValid():
                isLimited = False
                break

            lineEntry = frame.GetLineEntry()
            lineNumber = lineEntry.GetLine()

            pc = frame.GetPC()
            level = frame.idx
            addr = frame.GetPCAddress().GetLoadAddress(self.target)

            functionName = frame.GetFunctionName()
            module = frame.GetModule()

            # Splice the QML frames into the C++ stack. At a QML breakpoint
            # this happens at the qt_qmlDebugMessageAvailable notification;
            # when stopped in a C++ method called from QML there is no such
            # frame, so splice at the QML interpreter frame instead, which
            # shows the QML caller chain. Do it once.
            if (isNativeMixed and not splicedQml
                    and ('qt_qmlDebugMessageAvailable' in (functionName or '')
                         or 'QV4::Moth::VME::' in (functionName or ''))):
                splicedQml = True
                inMachineryBlock = True
                interpreterStack = self.extractInterpreterStack()
                for interpreterFrame in interpreterStack.get('frames', []):
                    result += ('frame={function="%s",file="%s",'
                               'line="%s",language="%s",context="%s"}'
                               % (interpreterFrame.get('function', ''),
                                  toCString(interpreterFrame.get('file', '')),
                                  interpreterFrame.get('line', 0),
                                  interpreterFrame.get('language', ''),
                                  interpreterFrame.get('context', 0)))

            # Mark debugger machinery frames. The frontend de-emphasizes
            # or collapses them. Two runs are marked: the metacall chain
            # between a C++ method and its QML caller (preSpliceMachineryPcs),
            # and the contiguous block at and below the QML splice point.
            extra = ''
            if pc in preSpliceMachineryPcs:
                extra = ',usable="0",machinery="1"'
            elif inMachineryBlock:
                if self.isInterpreterMachineryFrame(functionName):
                    extra = ',usable="0",machinery="1"'
                else:
                    inMachineryBlock = False

            fileName = fileNameAsString(lineEntry.file)
            result += '{pc="0x%x"' % pc
            result += ',level="%d"' % level
            result += ',address="0x%x"' % addr
            result += ',function="%s"' % functionName
            result += ',line="%d"' % lineNumber
            result += ',module="%s"' % toCString(module)
            result += extra
            result += ',file="%s"},' % fileName
        result += ']'
        result += ',hasmore="%d"' % isLimited
        result += ',limit="%d"' % limit
        result += '}'
        self.reportResult(result, args)

    def reportResult(self, result, args):
        self.report('result={token="%s",%s}' % (args.get("token", 0), result))

    def reportInterpreterResult(self, resdict, args):
        # Overrides DumperBase's plain print() to use report()'s "@" framing.
        self.report('interpreterresult=%s,token="%s"'
                    % (self.resultToMi(resdict), args.get('token', -1)))

    def reportInterpreterAsync(self, resdict, asyncclass):
        self.report('interpreterasync=%s,asyncclass="%s"'
                    % (self.resultToMi(resdict), asyncclass))

    def reportToken(self, args):
        if "token" in args:
            # Unusual syntax intended, to support the double-click in left
            # logview pane feature.
            self.report('token(\"%s\")' % args["token"])

    def reportBreakpointUpdate(self, bp):
        self.report('breakpointmodified={%s}' % self.describeBreakpoint(bp))

    def reportBreakpointHit(self, args):
        thread = self.currentThread()
        if thread is not None and thread.GetStopReason() == lldb.eStopReasonBreakpoint:
            bp = self.target.FindBreakpointByID(thread.GetStopReasonDataAtIndex(0))
            if bp.IsValid():
                # Which breakpoint the stop belongs to. The hit count alone does
                # not say it: several of them can be at the same line.
                self.report('breakpointhit={lldbid="%s",thread="%d"}'
                            % (bp.GetID(), thread.GetIndexID()))
                self.reportBreakpointUpdate(bp)
        elif thread is not None and thread.GetStopReason() == lldb.eStopReasonWatchpoint:
            wp = self.target.FindWatchpointByID(thread.GetStopReasonDataAtIndex(0))
            if wp.IsValid():
                # A watchpoint sits at no line, so the stop is placed by the
                # watchpoint alone, and what it watches is only known here.
                watched = self.watchedValues.get(wp.GetID())
                if watched:
                    expression = watched[0]
                else:
                    # A watchpoint the user set on the console is named by what
                    # it was asked for, which lldb keeps for it.
                    expression = wp.GetWatchSpec() or '*0x%x' % wp.GetWatchAddress()
                hit = 'lldbid="%s",expression="%s"' % (qqWatchpointOffset + wp.GetID(),
                                                       expression)
                # lldb writes what the watchpoint saw straight to its own
                # console and the API carries neither value, so the one a write
                # replaces is the one the previous stop found.
                if watched is not None:
                    old = watched[1]
                    new = self.watchedValue(expression)
                    watched[1] = new
                    if old is not None:
                        hit += ',old="%s"' % old
                    if new is not None:
                        hit += ',new="%s"' % new
                self.report('watchpointhit={%s}' % hit)
                self.reportBreakpointUpdate(wp)
        self.reportResult('', args)

    def readRawMemory(self, address, size):
        if size == 0:
            return bytes()
        #DumperBase.warn("READ: %s %s" % (address, size))
        res = self.process.ReadMemory(address, size, self.lastError)
        if res is None or len(res) != size:
            # Using code in e.g. readToFirstZero relies on exceptions.
            raise RuntimeError("Unreadable %s bytes at 0x%x" % (size, address))
        return res

    def findStaticMetaObject(self, type):
        symbolName = self.mangleName(type.name + '::staticMetaObject')
        symbol = self.target.FindFirstGlobalVariable(symbolName)
        return symbol.AddressOf().GetValueAsUnsigned() if symbol.IsValid() else 0

    def findSymbol(self, symbolName):
        return self.target.FindFirstGlobalVariable(symbolName)

    def fetchVariables(self, args):
        start_time = time.perf_counter()
        (ok, res) = self.tryFetchInterpreterVariables(args)
        if ok:
            self.reportResult(res, args)
            return

        self.setVariableFetchingOptions(args)

        # lldb works out the dynamic type of a value itself, and hands out the
        # result before a dumper sees the value, so the setting has to reach
        # lldb to have any effect at all.
        self.debugger.SetInternalVariable('target.prefer-dynamic-value',
                                          'no-run-target' if self.useDynamicType
                                              else 'no-dynamic-values',
                                          self.debugger.GetInstanceName())

        self.qtLoaded = True # FIXME: Do that elsewhere


        # Reset certain caches whenever a step over / into / continue
        # happens.
        # FIXME: Caches are currently also cleared if currently
        # selected frame is changed, that shouldn't happen.
        if not self.partialVariable:
            self.resetPerStepCaches()

        frame = self.currentFrame()
        if frame is None:
            self.reportResult('error="No frame"', args)
            return

        # A frame in a module lldb could not identify - a library loaded from a device
        # whose loader it cannot read, say - has none of this.
        triple = frame.module.triple if frame.module else None
        self.isArmMac = triple is not None and triple.startswith('arm64-apple')
        self.isBigEndian = frame.module and frame.module.byte_order == lldb.eByteOrderBig
        self.packCode = '>' if self.isBigEndian else '<'
        self.byteorder = 'big' if self.isBigEndian else 'little'

        self.output = []
        isPartial = bool(self.partialVariable)
        partialName = self.partialVariable.split('.')[1].split('@')[0] if isPartial else None

        self.currentIName = 'local'
        self.put('data=[')

        if not isPartial or partialName == '[statics]':
            with SubItem(self, '[statics]'):
                self.put('iname="%s",' % self.currentIName)
                self.putEmptyValue()
                self.putExpandable()
                if self.isExpanded():
                    with Children(self):
                        statics = frame.GetVariables(False, False, True, False)
                        if len(statics):
                            for i, staticVar in enumerate(statics):
                                staticVar.SetPreferSyntheticValue(False)
                                typename = staticVar.GetType().GetName()
                                name = staticVar.GetName()
                                with SubItem(self, i):
                                    self.put('name="%s",' % name)
                                    self.put('iname="%s",' % self.currentIName)
                                    self.putItem(self.fromNativeValue(staticVar))
                        else:
                            with SubItem(self, "None"):
                                self.putEmptyValue()

        if isPartial:
            values = [frame.FindVariable(partialName)]
        else:
            values = list(frame.GetVariables(True, True, False, True))
            values.reverse()  # To get shadowed vars numbered backwards.

        variables = []
        for val in values:
            val.SetPreferSyntheticValue(False)
            if not val.IsValid():
                continue
            self.currentContextValue = val
            name = val.GetName()
            if name is None:
                # This can happen for unnamed function parameters with
                # default values:  void foo(int = 0)
                continue
            value = self.fromNativeValue(val)
            # A name the request reports as not initialized at this line is out
            # of scope however readable the debugger finds it.
            if name in self.uninitialized:
                value.lIsInScope = False
            variables.append(value)

        # The value the function just stepped out of returned.
        if not isPartial or self.partialVariable.startswith('return.'):
            returned = self.currentThread().GetStopReturnValue()
            if returned.IsValid():
                returned.SetPreferSyntheticValue(False)
                value = self.fromNativeValue(returned)
                value.name = '$ret'
                value.iname = 'return.$ret'
                variables.append(value)

        self.handleLocals(variables)
        self.handleWatches(args)

        run_time = time.perf_counter() - start_time

        self.put('],partial="%d",runtime="%s"' % (isPartial, run_time))
        self.reportResult(self.takeOutput(), args)


    @staticmethod
    def registerGroupName(setName):
        # The view groups registers by name, so the sets lldb sorts them into
        # are spelled the way the other backends spell their groups.
        name = setName.lower()
        for known in ['general', 'float', 'vector', 'system']:
            if known in name:
                return known
        return name

    def fetchRegisters(self, args=None):
        if not self.process:
            self.reportResult('process="none",registers=[]', args)
            return

        frame = self.currentFrame()
        if not frame or not frame.IsValid():
            self.reportResult('frame="none",registers=[]', args)
            return

        result = 'registers=['
        for group in frame.GetRegisters():
            groups = 'all,' + self.registerGroupName(group.GetName())
            for reg in group:
                data = reg.GetData()
                if data.GetByteOrder() == lldb.eByteOrderLittle:
                    value = ''.join(["%02x" % x for x in reversed(data.uint8s)])
                else:
                    value = ''.join(["%02x" % x for x in data.uint8s])
                result += '{name="%s"' % reg.GetName()
                result += ',value="0x%s"' % value
                result += ',size="%s"' % reg.GetByteSize()
                result += ',groups="%s"' % groups
                result += ',type="%s"},' % reg.GetType()
        result += ']'
        self.reportResult(result, args)


    def setRegister(self, args):
        name = args["name"]
        value = args["value"]
        result = lldb.SBCommandReturnObject()
        interp = self.debugger.GetCommandInterpreter()
        interp.HandleCommand("register write %s %s" % (name, value), result)
        success = result.Succeeded()
        if success:
            self.reportResult('output="%s"' % toCString(result.GetOutput()), args)
            return
        # Try again with  register write xmm0 "{0x00 ... 0x02}" syntax:
        vec = ' '.join(["0x" + value[i:i + 2] for i in range(2, len(value), 2)])
        success = interp.HandleCommand('register write %s "{%s}"' % (name, vec), result)
        if success:
            self.reportResult('output="%s"' % toCString(result.GetOutput()), args)
        else:
            self.reportResult('error="%s"' % toCString(result.GetError()), args)

    @staticmethod
    def progressFromEvent(event):
        if not hasattr(lldb.SBDebugger, 'GetProgressDataFromEvent'):  # Older lldb, such as 15
            message, _, completed, _, _ = lldb.SBDebugger.GetProgressFromEvent(event)
            return message, completed
        data = lldb.SBDebugger.GetProgressDataFromEvent(event)
        return (data.GetValueForKey('message').GetStringValue(200),
                data.GetValueForKey('completed').GetIntegerValue(0))

    # Each step is announced twice, once as it starts and once as it ends, and
    # only the start is worth a line of its own.
    def reportProgress(self):
        event = lldb.SBEvent()
        last = None
        while True:
            if not self.progressListener.WaitForEvent(1, event):
                continue
            message, completed = self.progressFromEvent(event)
            if completed != 0:
                continue
            if message and message != last:
                last = message
                self.report('progress={message="%s"}' % toCString(message))

    def report(self, stuff):
        with self.outputLock:
            sys.stdout.write("@\n" + stuff + "@\n")
            sys.stdout.flush()

    def reportState(self, state):
        if state in ('stopped', 'inferiorstopok', 'enginerunandinferiorstopok'):
            self.stopReported_ = True
        elif state == 'running':
            self.stopReported_ = False
        self.report('state="%s"' % state)

    def interruptInferior(self, args):
        if self.process is None:
            self.reportResult('status="No process to interrupt",success="0"', args)
        elif self.platform_ == 'remote-ohos':
            self.sendInterrupt(args)
        else:
            self.isInterrupting_ = True
            error = self.process.Stop()
            self.reportResult(self.describeError(error), args)

    def sendInterrupt(self, args):
        error = lldb.SBError()
        extra = ''
        with self.interruptLock_:
            state = self.process.GetState()
            if self.stopReported_:
                self.endInterrupt()
                extra = ',alreadystopped="1"'
            elif state in self.goneStates:
                error.SetErrorString('The process is %s.' % self.stateName(state))
            else:
                self.isInterrupting_ = self.resendInterrupt_ = True
                self.interruptSent_ = time.monotonic()
                self.interruptDeadline_ = self.interruptSent_ + self.lldbInterruptTimeout
                self.process.SendAsyncInterrupt()
        self.reportResult(self.describeError(error) + extra, args)

    # lldb drops an interrupt that meets a stop it is making itself.
    def followUpInterrupt(self):
        with self.interruptLock_:
            if not self.resendInterrupt_:
                return
            now = time.monotonic()
            state = self.process.GetState()
            if state in self.goneStates:
                self.endInterrupt()
            elif now > self.interruptDeadline_:
                self.endInterrupt()
                self.reportState('inferiorstopfailed')
            elif (state in (lldb.eStateRunning, lldb.eStateStepping)
                    and now - self.interruptSent_ >= self.lldbInterruptResendInterval):
                self.interruptSent_ = now
                self.process.SendAsyncInterrupt()

    def endInterrupt(self):
        self.isInterrupting_ = self.resendInterrupt_ = False

    def stopResendingInterrupt(self):
        with self.interruptLock_:
            self.resendInterrupt_ = False

    def markPendingInterrupt(self, args):
        self.isInterrupting_ = True
        self.reportResult('', args)

    def detachInferior(self, args):
        if self.process is None:
            self.reportResult('status="No process to detach from."', args)
        else:
            # A stopped process cannot answer its ArkTS debugger, so it is let go once
            # it runs on its own.
            error = self.releaseDetached(self.process.Detach)
            self.reportResult(self.describeError(error), args)

    def stepInterpreter(self, command, args):
        # A step the interpreter is asked for outlives the stop it produces:
        # it only stops stepping when told to continue.
        self.sendInterpreterRequest(command, args)
        self.interpreterStepping = True
        self.armQmlStepEscape()

    def armQmlStepEscape(self):
        # Left stepping, the interpreter compares every statement against the
        # frame the step was asked in. A step past the last statement of the
        # outermost JS frame has nowhere to land, and once that frame is
        # returned from nothing matches it again: no statement is offered to
        # any breakpoint from there on. The interpreter reports none of this,
        # so stop where that frame returns to and take the step back there.
        self.disarmQmlStepEscape()
        thread = self.currentThread()
        if thread is None:
            return
        outermost = -1
        for i in range(thread.GetNumFrames()):
            name = thread.GetFrameAtIndex(i).GetFunctionName() or ''
            if 'QV4::Moth::VME::exec' in name:
                outermost = i
        if outermost < 0:
            return
        caller = thread.GetFrameAtIndex(outermost + 1)
        if not caller.IsValid():
            return
        bp = self.createInternalBreakpoint(self.target.BreakpointCreateByAddress, caller.GetPC())
        if not bp.IsValid():
            return
        bp.SetThreadIndex(thread.GetIndexID())
        self.qmlStepEscapeBreakpoint = bp

    def armQmlToCppStepIn(self):
        # A C++ method called from QML is reached through QV4::CallMethod,
        # where the interpreter hands over to the metacall trampolines. The
        # interpreter itself only ever offers the next JS statement, which is
        # the one after the call, so stepping in has to be caught there.
        self.disarmQmlToCppStepIn()
        bp = self.createInternalBreakpoint(self.target.BreakpointCreateByName, 'QV4::CallMethod')
        if not bp.IsValid() or bp.GetNumLocations() == 0:
            self.target.BreakpointDelete(bp.GetID())
            return
        thread = self.currentThread()
        if thread is not None:
            bp.SetThreadIndex(thread.GetIndexID())
        self.qmlToCppStepInBreakpoint = bp

    def disarmQmlToCppStepIn(self):
        bp = self.qmlToCppStepInBreakpoint
        if bp is None:
            return
        self.qmlToCppStepInBreakpoint = None
        self.internalBreakpointIds.discard(bp.GetID())
        self.target.BreakpointDelete(bp.GetID())

    def atQmlToCppStepIn(self, thread):
        if self.qmlToCppStepInBreakpoint is None or thread is None:
            return False
        if thread.GetStopReason() != lldb.eStopReasonBreakpoint:
            return False
        if thread.GetStopReasonDataCount() == 0:
            return False
        return thread.GetStopReasonDataAtIndex(0) == \
            self.qmlToCppStepInBreakpoint.GetID()

    def stepIntoCppMethodFromQml(self, thread):
        # The hand-over carries the receiver's meta object, whose generated
        # static_metacall is the way into the method. Qt's own QML types are
        # called through here as well, and a step was not asked for those.
        frame = thread.GetFrameAtIndex(0)
        value = frame.EvaluateExpression('(void*)object._m->d.static_metacall')
        address = value.GetValueAsUnsigned(0)
        if address == 0:
            return False
        module = self.target.ResolveLoadAddress(address).GetModule()
        name = (module.GetFileSpec().GetFilename() or '') if module.IsValid() else ''
        if name.startswith('Qt') or name.startswith('libQt'):
            return False
        bp = self.createInternalBreakpoint(self.target.BreakpointCreateByAddress, address)
        if not bp.IsValid():
            return False
        bp.SetThreadIndex(thread.GetIndexID())
        self.process.Continue()
        landed = self.waitForNativeStop()
        self.internalBreakpointIds.discard(bp.GetID())
        self.target.BreakpointDelete(bp.GetID())
        if landed != lldb.eStateStopped:
            return False
        # Step out of the generated trampoline into the method itself.
        thread = self.firstStoppedThread() or self.process.GetSelectedThread()
        for _ in range(32):
            fn = thread.GetFrameAtIndex(0).GetFunctionName() or ''
            if 'qt_static_metacall' not in fn:
                break
            thread.StepInto()
            if self.waitForNativeStop() != lldb.eStateStopped:
                break
            thread = self.firstStoppedThread() or self.process.GetSelectedThread()
        return True

    def disarmQmlStepEscape(self):
        bp = self.qmlStepEscapeBreakpoint
        if bp is None:
            return
        self.qmlStepEscapeBreakpoint = None
        self.internalBreakpointIds.discard(bp.GetID())
        self.target.BreakpointDelete(bp.GetID())

    def atQmlStepEscape(self, thread):
        if self.qmlStepEscapeBreakpoint is None or thread is None:
            return False
        if thread.GetStopReason() != lldb.eStopReasonBreakpoint:
            return False
        if thread.GetStopReasonDataCount() == 0:
            return False
        return thread.GetStopReasonDataAtIndex(0) == \
            self.qmlStepEscapeBreakpoint.GetID()

    def takeBackInterpreterStep(self):
        self.disarmQmlStepEscape()
        self.disarmQmlToCppStepIn()
        if not self.interpreterStepping:
            return
        self.interpreterStepping = False
        self.sendInterpreterRequest('continue', {})
        self.disarmNativeCallStepIn()

    def continueInferior(self, args):
        if self.process is None:
            self.reportResult('status="No process to continue."', args)
        else:
            self.takeBackInterpreterStep()
            stopReported = self.stopReported_
            self.stopReported_ = False
            # Can fail when attaching to GDBserver.
            error = self.process.Continue()
            if not error.Success():
                self.stopReported_ = stopReported
            self.reportResult(self.describeError(error), args)

    def resetInferior(self, args):
        if self.process is not None:
            self.killedProcess_ = self.process.GetUniqueID()
            self.process.Kill()
        launchInfo = lldb.SBLaunchInfo(self.processArgs_)
        launchInfo.SetWorkingDirectory(self.workingDirectory_)
        launchInfo.SetEnvironmentEntries(self.environment_, False)
        error = lldb.SBError()
        self.process = self.target.Launch(launchInfo, error)
        if not error.Success():
            self.report(self.describeError(error))
            self.reportState('inferiorrunfailed')
            return
        self.report('pid="%s"' % self.process.GetProcessID())
        self.reportState('running')

    def quitDebugger(self, args):
        self.reportState("inferiorshutdownrequested")
        self.process.Kill()
        self.reportResult('', args)

    def createInternalBreakpoint(self, create, *args):
        with self.breakpointLock_:
            bp = create(*args)
            self.internalBreakpointIds.add(bp.GetID())
        return bp

    def handleBreakpointEvent(self, event):
        eventType = lldb.SBBreakpoint.GetBreakpointEventTypeFromEvent(event)
        # handle only the resolved locations for now..
        if eventType & lldb.eBreakpointEventTypeLocationsResolved:
            bp = lldb.SBBreakpoint.GetBreakpointFromEvent(event)
            if bp is None:
                return
            with self.breakpointLock_:
                internal = bp.GetID() in self.internalBreakpointIds
            if not internal:
                self.reportBreakpointUpdate(bp)

    def wantAutoContinue(self, frame):
        if self.platform_ != 'remote-android':
            return False
        funcname = frame.GetFunctionName()
        if funcname:
            if funcname.startswith('java.'):
                return True
            if funcname.startswith('android.'):
                return True
            if funcname.startswith('com.android.'):
                return True
            if funcname.startswith('jdk.'):
                return True
            if funcname.startswith('sun.'):
                return True
        module = frame.GetModule()
        filespec = module.GetPlatformFileSpec() # Not GetFileSpec
        filename = filespec.GetFilename()
        if filename and filename.endswith('libart.so'):
            return True
        if funcname is None and not frame.line_entry.file.IsValid() and filename is None:
            return True
        return False

    def handleTargetEvent(self, event):
        eventType = event.GetType()
        if eventType & lldb.SBTarget.eBroadcastBitModulesLoaded:
            action = 'library-loaded'
        elif eventType & lldb.SBTarget.eBroadcastBitModulesUnloaded:
            action = 'library-unloaded'
        else:
            return
        for i in range(lldb.SBTarget.GetNumModulesFromEvent(event)):
            module = lldb.SBTarget.GetModuleAtIndexFromEvent(i, event)
            name = toCString(str(module.GetFileSpec()))
            self.report('%s={target-name="%s",host-name="%s"}' % (action, name, name))

    def reportThreadChanges(self, state):
        # lldb broadcasts no per-thread create or exit event, so the process'
        # thread list is diffed against the one the engine was told about. A
        # process that is gone has no threads left, whatever lldb still lists
        # for it.
        current = {}
        if state not in (lldb.eStateExited, lldb.eStateDetached, lldb.eStateUnloaded):
            for i in range(0, self.process.GetNumThreads()):
                thread = self.process.GetThreadAtIndex(i)
                current[thread.GetIndexID()] = thread.GetThreadID()
        # lldb has no thread group of its own, and the process the threads run
        # in is what the threads view groups them by. The group has to be there
        # before the threads that name it, and it is what takes them away again.
        if current and self.reportedThreadGroup is None:
            self.reportedThreadGroup = '%d' % self.process.GetProcessID()
            self.report('thread-group-created={id="%s",pid="%s"}'
                        % (self.reportedThreadGroup, self.reportedThreadGroup))
        for threadId in sorted(current):
            if threadId not in self.reportedThreads:
                self.report('thread-created={id="%d",target-id="Thread 0x%x",group-id="%s"}'
                            % (threadId, current[threadId], self.reportedThreadGroup))
        for threadId in sorted(self.reportedThreads):
            if threadId not in current:
                self.report('thread-exited={id="%d",target-id="Thread 0x%x"}'
                            % (threadId, self.reportedThreads[threadId]))
        self.reportedThreads = current
        if not current and self.reportedThreadGroup is not None:
            self.report('thread-group-exited={id="%s"}' % self.reportedThreadGroup)
            self.reportedThreadGroup = None

    def handleEvent(self, event):
        if lldb.SBBreakpoint.EventIsBreakpointEvent(event):
            self.handleBreakpointEvent(event)
            return
        if lldb.SBTarget.EventIsTargetEvent(event):
            self.handleTargetEvent(event)
            return
        if not lldb.SBProcess.EventIsProcessEvent(event):
            self.warn("UNEXPECTED event (%s)" % event.GetType())
            return
        # Once a process is gone, lldb's events of it name no valid process.
        if self.killedProcess_ is not None:
            process = lldb.SBProcess.GetProcessFromEvent(event)
            if not process.IsValid() or process.GetUniqueID() == self.killedProcess_:
                return

        out = lldb.SBStream()
        event.GetDescription(out)
        #DumperBase.warn("EVENT: %s" % event)
        eventType = event.GetType()
        msg = lldb.SBEvent.GetCStringFromEvent(event)
        flavor = event.GetDataFlavor()
        state = lldb.SBProcess.GetStateFromEvent(event)
        if state == lldb.eStateRunning:
            self.startArkRelease()
        bp = lldb.SBBreakpoint.GetBreakpointFromEvent(event)
        skipEventReporting = eventType in (
            lldb.SBProcess.eBroadcastBitSTDOUT, lldb.SBProcess.eBroadcastBitSTDERR)
        self.report('event={type="%s",data="%s",msg="%s",flavor="%s",state="%s",bp="%s"}'
                    % (eventType, toCString(out.GetData()),
                       toCString(msg), flavor, self.stateName(state), bp))

        if eventType == lldb.SBProcess.eBroadcastBitStateChanged:
            self.reportThreadChanges(state)

        if state == lldb.eStateExited:
            self.eventState = state
            if not self.isShuttingDown_:
                self.reportState("inferiorexited")
            # lldb reports the number the inferior died of as its exit status,
            # and neither the status nor the description says that a signal is
            # what it is: the signal the inferior was resumed into is.
            status = self.process.GetExitStatus()
            signalled = self.lastSignalNumber is not None and status == self.lastSignalNumber
            self.report('exited={status="%d",desc="%s",signalled="%d",signame="%s"}'
                        % (status, toCString(self.process.GetExitDescription()),
                           int(signalled),
                           toCString(self.lastSignalName if signalled else '')))
        elif state != self.eventState and not skipEventReporting:
            # A breakpoint whose condition evaluated to false (and other cases
            # where the target is auto-continued) still broadcasts a 'stopped'
            # event, but with the "restarted" flag set. Not honoring it made
            # every false-condition hit look like a real stop, e.g. stealing the
            # keyboard focus on each hit on macOS (QTCREATORBUG-34583). Skip such
            # events and leave eventState unchanged so the eventual real stop is
            # still reported.
            if state == lldb.eStateStopped and lldb.SBProcess.GetRestartedFromEvent(event):
                return
            self.eventState = state
            if state == lldb.eStateStopped:
                # An interrupted stop runs no breakpoint callback, the loader's included.
                if self.loaderWatched_ and lldb.SBProcess.GetInterruptedFromEvent(event):
                    self.restoreMappedModulesAtStop()
                stoppedThread = self.threadToReport()
                if stoppedThread:
                    frame = stoppedThread.GetFrameAtIndex(0)
                    if self.wantAutoContinue(frame):
                        #self.warn("AUTO CONTINUE")
                        error = self.process.Continue()
                        return

                    #self.report("FRAME: %s" % frame)
                    functionName = frame.GetFunctionName()
                    if self.handleNativeMethodStepInto(stoppedThread, functionName):
                        return
                    if self.atQmlToCppStepIn(stoppedThread):
                        if not self.stepIntoCppMethodFromQml(stoppedThread):
                            # Not a call into anything the step was aimed at:
                            # carry on watching for the one that is.
                            self.process.Continue()
                            return
                        self.report("STEPPED FROM QML INTO C++")
                        # The interpreter is still holding the step it was
                        # asked for, and the statement it would stop at is
                        # the one after the call just stepped into.
                        self.takeBackInterpreterStep()
                        stoppedThread = self.threadToReport()
                    elif self.atQmlStepEscape(stoppedThread):
                        self.report("QML STEP LEFT THE INTERPRETER")
                        self.takeBackInterpreterStep()
                        # The engine asked for a step, not for this stop, and
                        # the step it asked for has nowhere left to land.
                        self.process.Continue()
                        return
                    # Substring, not "==": demangled formatting can vary.
                    if "qt_qmlDebugConnectorOpen" in (functionName or ''):
                        self.report("RESOLVER HIT")
                        self.interpreterResolverHookBreakpoint = None
                        for resolver in self.interpreterBreakpointResolvers:
                            resolver()
                        self.armInterpreterMessageWatch()
                        self.report("AUTO-CONTINUE AFTER RESOLVING")
                        # The engine hears nothing of this stop: it asked for
                        # none, and the resume that follows immediately would
                        # leave it going from stopped to running without ever
                        # having requested a run.
                        self.process.Continue()
                        return
                    if "qt_qmlDebugObjectAvailable" in (functionName or ''):
                        self.report("OBJECT AVAILABLE")
                        self.resolvePendingInterpreterBreakpoints()
                        if not self.pendingInterpreterBreakpoints:
                            self.dropInterpreterAvailabilityHook()
                        self.process.Continue()
                        return
                    atMessageWatch = self.atInterpreterMessageWatch(stoppedThread)
                    if atMessageWatch and not self.hasInterpreterMessageFraming():
                        # An object announcement, whose write the watch cannot
                        # tell from a service message's: it trips before the
                        # announcement reaches qt_qmlDebugObjectAvailable.
                        # Reading it here would misparse the announcement and
                        # clear a response the service still owes, so leave it
                        # to that hook.
                        self.report("NOT A SERVICE MESSAGE")
                        self.process.Continue()
                        return
                    if (atMessageWatch
                            or "qt_qmlDebugMessageAvailable" in (functionName or '')):
                        self.report("ASYNC MESSAGE FROM SERVICE")
                        # The interpreter step won the race (possibly a
                        # C++-to-QML crossing); the armed interpreter step
                        # and the native call hook are now consumed.
                        self.interpreterStepArmed = False
                        self.disarmNativeCallStepIn()
                        res = self.handleInterpreterMessage()
                        self.disarmQmlToCppStepIn()
                        if not res:
                            # Likewise: an event the interpreter does not stop
                            # for is resumed from here, so the engine is not
                            # told the inferior ever stopped.
                            self.report("EVENT NEEDS NO STOP")
                            self.process.Continue()
                            return
                # A native step (possibly a C++-to-QML crossing attempt)
                # stopped in C++ rather than re-entering QML: take back the
                # armed interpreter step so it does not fire on a later run.
                if self.interpreterStepArmed:
                    self.disarmInterpreterStep()
                self.reportGoneBreakpoints()
                with self.interruptLock_:
                    if self.isInterrupting_:
                        self.endInterrupt()
                        self.reportState("inferiorstopok")
                    else:
                        if stoppedThread is not None:
                            self.reportSignalStop(stoppedThread)
                            self.reportStopReason(stoppedThread)
                        self.reportState("stopped")
                        if self.firstStop_:
                            self.firstStop_ = False
                            if self.useTerminal_ or self.platform_ == "remote-macosx":
                                # When using a terminal or remote debugging macosx apps,
                                # the process will be interrupted on startup.
                                # We therefore need to continue it here.
                                self.process.Continue()
            else:
                self.reportState(self.stateName(state))

        if eventType == lldb.SBProcess.eBroadcastBitStateChanged:  # 1
            state = self.process.GetState()
            if state == lldb.eStateStopped:
                stoppedThread = self.threadToReport()
                if stoppedThread:
                    self.process.SetSelectedThread(stoppedThread)
        elif eventType == lldb.SBProcess.eBroadcastBitInterrupt:  # 2
            pass
        elif eventType == lldb.SBProcess.eBroadcastBitSTDOUT:
            self.handleInferiorOutput(self.process.GetSTDOUT, "stdout")
        elif eventType == lldb.SBProcess.eBroadcastBitSTDERR:
            self.handleInferiorOutput(self.process.GetSTDERR, "stderr")
        elif eventType == lldb.SBProcess.eBroadcastBitProfileData:
            pass

    def handleInferiorOutput(self, proc, channel):
        while True:
            try:
                msg = proc(1024)
                if not msg:
                    break
                self.report('output={channel="%s",data="%s"}' % (channel, self.hexencode(msg)))
            except SystemError as e:
                self.warn('Error during reading of process output: %s' % e)

    # What an exception breakpoint catches, in gdb's spelling. lldb has no API
    # telling one apart from any other breakpoint, so its own description of it
    # is all there is.
    def breakpointCatchType(self, bp):
        stream = lldb.SBStream()
        bp.GetDescription(stream, False)
        description = stream.GetData() or ''
        kind = self.emulatedCatchKinds.get(bp.GetID())
        if kind is not None:
            return kind
        if 'Exception breakpoint' not in description:
            return None
        if 'throw: on' in description:
            return 'throw'
        if 'catch: on' in description:
            return 'catch'
        return None

    # What a watchpoint watches. One the engine asked for is known from the
    # request, one a typed command created is only known to lldb.
    def watchedExpression(self, wp):
        watched = self.watchedValues.get(wp.GetID())
        if watched is not None:
            return watched[0]
        getSpec = getattr(wp, 'GetWatchSpec', None)
        return (getSpec() if getSpec is not None else None) or ''

    def describeBreakpoint(self, bp):
        isWatch = isinstance(bp, lldb.SBWatchpoint)
        if isWatch:
            result = 'lldbid="%s"' % (qqWatchpointOffset + bp.GetID())
            result += ',expression="%s"' % toCString(self.watchedExpression(bp))
        else:
            result = 'lldbid="%s"' % bp.GetID()
            catchType = self.breakpointCatchType(bp)
            if catchType is not None:
                result += ',catchtype="%s"' % catchType
        result += ',valid="%d"' % (1 if bp.IsValid() else 0)
        result += ',hitcount="%d"' % bp.GetHitCount()
        if bp.IsValid():
            if isinstance(bp, lldb.SBBreakpoint):
                result += ',oneshot="%d"' % (1 if bp.IsOneShot() else 0)
                if bp.GetThreadIndex() != lldb.LLDB_INVALID_INDEX32:
                    result += ',thread="%d"' % bp.GetThreadIndex()
        cond = bp.GetCondition()
        result += ',condition="%s"' % self.hexencode("" if cond is None else cond)
        result += ',enabled="%d"' % (1 if bp.IsEnabled() else 0)
        result += ',valid="%d"' % (1 if bp.IsValid() else 0)
        result += ',ignorecount="%d"' % bp.GetIgnoreCount()
        if bp.IsValid() and isinstance(bp, lldb.SBBreakpoint):
            result += ',locations=['
            lineEntry = None
            for i in range(bp.GetNumLocations()):
                loc = bp.GetLocationAtIndex(i)
                addr = loc.GetAddress()
                lineEntry = addr.GetLineEntry()
                result += '{locid="%d"' % loc.GetID()
                result += ',function="%s"' % (addr.GetFunction().GetName()
                                              or addr.GetSymbol().GetName() or '')
                result += ',enabled="%d"' % (1 if loc.IsEnabled() else 0)
                result += ',resolved="%d"' % (1 if loc.IsResolved() else 0)
                result += ',valid="%d"' % (1 if loc.IsValid() else 0)
                result += ',ignorecount="%d"' % loc.GetIgnoreCount()
                result += ',file="%s"' % toCString(lineEntry.GetFileSpec())
                result += ',line="%d"' % lineEntry.GetLine()
                result += ',addr="%s"' % addr.GetLoadAddress(self.target)
                result += ',faddr="%s"},' % addr.GetFileAddress()
            result += ']'
            if lineEntry is not None:
                result += ',file="%s"' % toCString(lineEntry.GetFileSpec())
                result += ',line="%d"' % lineEntry.GetLine()
        return result

    def createBreakpointAtMain(self):
        # On Android main() lives in a shared object rather than the executable,
        # so do not restrict the breakpoint to the executable's module.
        return self.createInternalBreakpoint(self.target.BreakpointCreateByName,
                                             self.mainFunction_)

    def breakpointCallback(self, frame, bp_loc, extra_args, internal_dict):
        command_str = extra_args.GetValueForKey('command').GetStringValue(65536)
        tracepoint = extra_args.GetValueForKey('tracepoint').GetBooleanValue()
        message = extra_args.GetValueForKey('message').GetStringValue(65536)

        from io import StringIO
        origout = sys.stdout
        sys.stdout = StringIO()
        result = True

        if command_str:
            local_ns = {'frame': frame, 'bp_loc': bp_loc, 'internal_dict': internal_dict}
            userCode = 'def foo(frame=frame, bp_loc=bp_loc, dict=internal_dict):\n  ' + command_str.replace('\n', '\n  ')
            exec(userCode, local_ns)
            result = local_ns['foo']()

        d = lldb.theDumper
        output = d.hexencode(sys.stdout.getvalue())
        sys.stdout = origout
        d.report(f'output={{channel="stderr",data="{output}"}}')
        sys.stdout.flush()
        if result is False:
            d.reportState("continueafternextstop")
        if tracepoint:
            d.reportBreakpointUpdate(bp_loc.GetBreakpoint())
            captures = d.tracepointCaptures(message, frame)
            d.report(f'tracepointhit={{message="{d.hexencode(message)}",'
                     f'expressions=[{captures}]}}')
            d.reportState("continueafternextstop")

        return True

    def tracepointCaptures(self, message, frame):
        # Report each "{expr}" as a raw value/encoding pair. The engine
        # side substitutes it into the message and decodes it via
        # decodeData() (DebuggerEncoding), the same path GdbEngine uses -
        # so there is a single source of truth for all the encodings.
        self.setVariableFetchingOptions({'fancy': 1, 'autoderef': 1})
        captures = []
        for expr in re.findall(r'\{([^}]+)\}', message):
            value, encoding = '', 'notaccessible'
            native = frame.EvaluateExpression(expr)
            if native.GetError().Success():
                try:
                    # Read currentValue inside the "with" block, before
                    # __exit__ resets it - takeOutput() would return the
                    # raw tuple text instead of just the value.
                    with TopLevelItem(self, expr):
                        self.putItem(self.fromNativeValue(native))
                        result = self.currentValue
                    self.takeOutput()  # discard the tuple text this generated
                    if result.value is not None:
                        value = str(result.value)
                        encoding = result.encoding if result.encoding else ''
                except Exception:
                    value, encoding = '', 'notaccessible'
            captures.append('{expr="%s",value="%s",valueencoded="%s"}'
                            % (self.hexencode(expr), value, encoding))
        return ','.join(captures)

    def hasSourceMap(self):
        try:
            s = self.debugger.GetSetting("target.source-map")
            if s and s.IsValid() and s.GetSize() > 0:
                return True
        except Exception:
            pass
        res = lldb.SBCommandReturnObject()
        self.debugger.GetCommandInterpreter().HandleCommand(
            "settings show target.source-map", res)
        return "->" in (res.GetOutput() or "")

    # On a case-insensitive file system the debug information can spell a
    # directory differently than the disk does, and lldb compares full paths
    # case-sensitively. Matching by file name finds the location. Use the
    # path the debug information spells, but only if it is the requested file.
    # This does not help for modules loaded later: such a breakpoint stays
    # pending.
    def breakpointIgnoringCase(self, bp, path, line):
        def normalized(p):
            return p.replace('\\', '/').casefold()

        def isRequestedFile(f):
            if not f or normalized(f) != wanted:
                return False
            try:
                return os.path.samefile(f, path)
            except OSError:
                return False

        wanted = normalized(path)
        name = lldb.SBFileSpec(path).GetFilename()
        byName = self.target.BreakpointCreateByLocation(name, line)
        locations = [byName.GetLocationAtIndex(i) for i in range(byName.GetNumLocations())]
        found = set(l.GetAddress().GetLineEntry().GetFileSpec().fullpath for l in locations)
        if found and all(isRequestedFile(f) for f in found):
            self.target.BreakpointDelete(bp.GetID())
            self.target.BreakpointDelete(byName.GetID())
            if len(found) > 1:
                # Stay within the modules that matched, a module loaded later
                # could have an unrelated file of the same name.
                modules = lldb.SBFileSpecList()
                for l in locations:
                    modules.Append(l.GetAddress().GetModule().GetFileSpec())
                return self.target.BreakpointCreateByLocation(
                    lldb.SBFileSpec(name, False), line, 0, 0, modules)
            return self.target.BreakpointCreateByLocation(lldb.SBFileSpec(found.pop()), line)
        self.target.BreakpointDelete(byName.GetID())
        return bp

    def insertBreakpoint(self, args):
        bpType = args['type']
        catchKind = None
        if bpType == BreakpointType.BreakpointByFileAndLine:
            fileName = args['file']
            if fileName.endswith('.js') or fileName.endswith('.qml'):
                self.insertInterpreterBreakpoint(args)
                return

        # Write, read, or both, as BreakpointParameters::access has it.
        access = int(args.get('access', 0))
        read = access != 0
        write = access != 1

        extra = ''
        more = True
        if bpType == BreakpointType.BreakpointByFileAndLine:
            bp = self.target.BreakpointCreateByLocation(
                str(args['file']), int(args['line']))
            # A target.source-map entry whose target covers the source dir makes
            # lldb reverse-map the full-path breakpoint to the mapped (source)
            # path, which no longer matches the debug info, so it resolves to
            # nothing. Only then fall back to matching by file name (as the GDB
            # engine does, see GdbEngine::breakLocation), keeping full-path
            # precision whenever it resolves. QTCREATORBUG-33433
            if bp.GetNumLocations() == 0 and self.hasSourceMap():
                self.target.BreakpointDelete(bp.GetID())
                fileName = lldb.SBFileSpec(str(args['file'])).GetFilename()
                bp = self.target.BreakpointCreateByLocation(fileName, int(args['line']))
            elif bp.GetNumLocations() == 0 and sys.platform in ('darwin', 'win32'):
                bp = self.breakpointIgnoringCase(bp, str(args['file']), int(args['line']))
        elif bpType == BreakpointType.BreakpointByFunction:
            module = args.get('module', '')
            if module:
                bp = self.target.BreakpointCreateByName(args['function'], module)
            else:
                bp = self.target.BreakpointCreateByName(args['function'])
        elif bpType == BreakpointType.BreakpointByAddress:
            bp = self.target.BreakpointCreateByAddress(args['address'])
        elif bpType == BreakpointType.BreakpointAtMain:
            # Not createBreakpointAtMain(): the one the user asked for is the
            # model's, and an internal one is reported to nobody.
            bp = self.target.BreakpointCreateByName(self.mainFunction_)
        elif bpType == BreakpointType.BreakpointAtThrow:
            bp = self.target.BreakpointCreateForException(
                lldb.eLanguageTypeC_plus_plus, False, True)
        elif bpType == BreakpointType.BreakpointAtCatch:
            bp = self.target.BreakpointCreateForException(
                lldb.eLanguageTypeC_plus_plus, True, False)
        elif bpType == BreakpointType.WatchpointAtAddress:
            error = lldb.SBError()
            # This might yield bp.IsValid() == False and
            # error.desc == 'process is not alive'.
            bp = self.target.WatchAddress(args['address'], 4, read, write, error)
            extra = self.describeError(error)
        elif bpType == BreakpointType.BreakpointAtFork:
            # No native "catch fork" in lldb - break on the libc entry points.
            # vfork is a call of its own, and a fork catchpoint takes both.
            bp = self.target.BreakpointCreateByNames(['fork', 'vfork'],
                                                     lldb.eFunctionNameTypeAuto,
                                                     lldb.SBFileSpecList(),
                                                     lldb.SBFileSpecList())
            catchKind = 'fork'
        elif bpType == BreakpointType.BreakpointAtExec:
            # Same for exec: the whole family goes through this one.
            bp = self.target.BreakpointCreateByName('execve')
            catchKind = 'exec'
        elif bpType == BreakpointType.WatchpointAtExpression:
            # FindVariable() misses globals/statics - use EvaluateExpression().
            try:
                frame = self.currentFrame()
                value = frame.EvaluateExpression(args['expression'])
                error = lldb.SBError()
                bp = self.target.WatchAddress(value.GetLoadAddress(),
                                              value.GetByteSize(), read, write, error)
                if bp.IsValid():
                    self.watchedValues[bp.GetID()] = [args['expression'], value.GetValue()]
            except Exception:
                bp = self.target.BreakpointCreateByName(None)
        else:
            # This leaves the unhandled breakpoint in a (harmless)
            # 'pending' state.
            bp = self.target.BreakpointCreateByName(None)
            more = False

        if more and bp.IsValid():
            bp.SetIgnoreCount(int(args['ignorecount']))
            bp.SetCondition(self.hexdecode(args['condition']))
            bp.SetEnabled(bool(args['enabled']))
            if isinstance(bp, lldb.SBBreakpoint):
                # SBWatchpoint has neither of these.
                extra_args_dict = {
                    'tracepoint': bool(args['tracepoint']),
                    'message': self.hexdecode(args['message']),
                    'command': self.hexdecode(args['command'])
                }
                extra_args = lldb.SBStructuredData()
                extra_args.SetFromJSON(json.dumps(extra_args_dict))
                bp.SetScriptCallbackFunction('lldb.theDumper.breakpointCallback', extra_args)
                bp.SetOneShot(bool(args['oneshot']))
                threadSpec = int(args.get('threadspec', -1))
                if threadSpec >= 0:
                    # The index id is the 1-based ordinal fetchThreads() reports,
                    # not the raw OS thread id.
                    bp.SetThreadIndex(threadSpec)
        if isinstance(bp, lldb.SBBreakpoint) and bp.IsValid():
            self.engineBreakpointIds.add(bp.GetID())
            if catchKind is not None:
                # An emulated catchpoint looks like a plain function breakpoint
                # to lldb, so what it catches is only known here.
                self.emulatedCatchKinds[bp.GetID()] = catchKind
        # extra needs its own separating comma before it.
        self.reportResult(self.describeBreakpoint(bp) + (',' + extra if extra else ''), args)

    def changeBreakpoint(self, args):
        lldbId = int(args['lldbid'])
        if lldbId > qqWatchpointOffset:
            bp = self.target.FindWatchpointByID(lldbId)
        else:
            bp = self.target.FindBreakpointByID(lldbId)
        if bp.IsValid():
            bp.SetIgnoreCount(int(args['ignorecount']))
            bp.SetCondition(self.hexdecode(args['condition']))
            bp.SetEnabled(bool(args['enabled']))
            if isinstance(bp, lldb.SBBreakpoint):
                bp.SetOneShot(bool(args['oneshot']))
        self.reportResult(self.describeBreakpoint(bp), args)

    def enableSubbreakpoint(self, args):
        lldbId = int(args['lldbid'])
        locId = int(args['locid'])
        bp = self.target.FindBreakpointByID(lldbId)
        res = False
        enabled = False
        if bp.IsValid():
            loc = bp.FindLocationByID(locId)
            if loc.IsValid():
                loc.SetEnabled(bool(args['enabled']))
                enabled = loc.IsEnabled()
                res = True
        self.reportResult('success="%d",enabled="%d",locid="%d"'
                          % (int(res), int(enabled), locId), args)

    def removeBreakpoint(self, args):
        lldbId = int(args['lldbid'])
        if lldbId > qqWatchpointOffset:
            res = self.target.DeleteWatchpoint(lldbId - qqWatchpointOffset)
        else:
            res = self.target.BreakpointDelete(lldbId)
            self.engineBreakpointIds.discard(lldbId)
            self.emulatedCatchKinds.pop(lldbId, None)
        self.reportResult('success="%d"' % int(res), args)

    def fetchModules(self, args):
        result = 'modules=['
        for i in range(self.target.GetNumModules()):
            module = self.target.GetModuleAtIndex(i)
            result += '{file="%s"' % toCString(module.file.fullpath)
            result += ',name="%s"' % toCString(module.file.basename)
            result += ',addrsize="%d"' % module.addr_size
            result += ',triple="%s"' % module.triple
            loadStart = lldb.LLDB_INVALID_ADDRESS
            loadEnd = 0
            for section in module.sections:
                addr = section.GetLoadAddress(self.target)
                if addr == lldb.LLDB_INVALID_ADDRESS:
                    continue
                loadStart = min(loadStart, addr)
                loadEnd = max(loadEnd, addr + section.size)
            if loadEnd == 0:
                loadStart = 0
            result += ',loadstart="%d"' % loadStart
            result += ',loadend="%d"' % loadEnd
            #result += ',sections={'
            #for section in module.sections:
            #    result += '[name="%s"' % section.name
            #    result += ',addr="%s"' % section.addr
            #    result += ',size="%d"],' % section.size
            #result += '}'
            result += '},'
        result += ']'
        self.reportResult(result, args)

    def fetchSymbols(self, args):
        moduleName = args['module']
        #file = lldb.SBFileSpec(moduleName)
        #module = self.target.FindModule(file)
        for i in range(self.target.GetNumModules()):
            module = self.target.GetModuleAtIndex(i)
            if module.file.fullpath == moduleName:
                break
        result = 'symbols={valid="%s"' % module.IsValid()
        result += ',sections="%s"' % module.GetNumSections()
        result += ',symbols=['
        for symbol in module.symbols:
            startAddress = symbol.GetStartAddress().GetLoadAddress(self.target)
            endAddress = symbol.GetEndAddress().GetLoadAddress(self.target)
            mangled = symbol.GetMangledName()
            section = symbol.GetStartAddress().GetSection()
            result += '{type="%s"' % symbol.GetType()
            result += ',name="%s"' % (mangled if mangled else symbol.GetName())
            result += ',address="0x%x"' % startAddress
            result += ',demangled="%s"' % (symbol.GetName() if mangled else '')
            result += ',state="%s"' % symbolStateLetter(symbol)
            result += ',section="%s"' % (section.GetName() if section.IsValid() else '')
            result += ',size="%d"' % (endAddress - startAddress)
            result += '},'
        result += ']}'
        self.reportResult(result, args)

    def fetchSourceFiles(self, args):
        seen = set()
        result = 'files=['
        for i in range(self.target.GetNumModules()):
            module = self.target.GetModuleAtIndex(i)
            for j in range(module.GetNumCompileUnits()):
                fileSpec = module.GetCompileUnitAtIndex(j).GetFileSpec()
                fullname = fileSpec.fullpath
                if not fullname or fullname in seen:
                    continue
                seen.add(fullname)
                result += '{file="%s"' % toCString(fileSpec.basename)
                result += ',fullname="%s"},' % toCString(fullname)
        result += ']'
        self.reportResult(result, args)

    def fetchSections(self, args):
        moduleName = args['module']
        module = None
        for i in range(self.target.GetNumModules()):
            candidate = self.target.GetModuleAtIndex(i)
            if candidate.file.fullpath == moduleName:
                module = candidate
                break
        if module is None:
            self.reportResult('sections=[]', args)
            return

        entries = []

        def collect(section):
            if section.GetNumSubSections() > 0:
                for j in range(section.GetNumSubSections()):
                    collect(section.GetSubSectionAtIndex(j))
                return
            addr = section.GetLoadAddress(self.target)
            size = section.GetByteSize()
            perms = section.GetPermissions()
            flags = ''.join(['r' if perms & lldb.ePermissionsReadable else '-',
                             'w' if perms & lldb.ePermissionsWritable else '-',
                             'x' if perms & lldb.ePermissionsExecutable else '-'])
            entries.append('{from="0x%x",to="0x%x",address="0x%x",name="%s",flags="%s"}'
                           % (addr, addr + size, addr, toCString(section.name), flags))

        for i in range(module.GetNumSections()):
            collect(module.GetSectionAtIndex(i))
        self.reportResult('sections=[' + ','.join(entries) + ']', args)

    def executeNext(self, args):
        if self.atQmlStop():
            self.stepInterpreter('stepover', args)
            self.process.Continue()
        elif self.nativeMixed and self.inQmlCallMachinery():
            self.stepBackIntoQml(args)
        else:
            self.currentThread().StepOver()
        self.reportResult('', args)

    def executeNextI(self, args):
        self.currentThread().StepInstruction(True)
        self.reportResult('', args)

    def atQmlStop(self):
        # True if the inferior is stopped at the interpreter's pause, i.e.
        # the current frame is a QML frame. The stop lands wherever the
        # service reports the event from, which is the hook only as long as
        # a call to it survives, so take the whole machinery run leading
        # down into the interpreter.
        if not self.nativeMixed or self.process is None:
            return False
        thread = self.currentThread()
        for i in range(thread.GetNumFrames()):
            name = thread.GetFrameAtIndex(i).GetFunctionName() or ''
            if 'QV4::Moth::VME::' in name or 'NativeDebugger::pauseAndWait' in name:
                return True
            if not self.isInterpreterMachineryFrame(name):
                return False
        return False

    def executeStep(self, args):
        if self.atQmlStop():
            # Stepping from QML: pause at the next JS statement, and arm
            # the native call hook so a C++ method call is stepped into.
            self.stepInterpreter('stepin', args)
            self.armNativeCallStepIn()
            self.armQmlToCppStepIn()
            self.process.Continue()
        elif self.nativeMixed and self.inQmlCallMachinery():
            self.stepBackIntoQml(args)
        else:
            # Stepping from C++: if the step reaches the QML interpreter,
            # pause at the next JS statement. The native step and the
            # armed interpreter step race; disarmInterpreterStep() resolves
            # it when the native part stops first.
            if self.nativeMixed:
                self.setupMachinerySkips()
                self.sendInterpreterRequest('stepin', args)
                self.interpreterStepArmed = True
            self.currentThread().StepInto()
        self.reportResult('', args)

    def nativeCallHookAvailable(self):
        if not getattr(self, 'nativeCallHookChecked', False):
            self.nativeCallHookChecked = True
            sym = self.target.FindFirstGlobalVariable('qt_v4NativeCallHookEnabled')
            self.nativeCallHookOk = sym.IsValid()
        return self.nativeCallHookOk

    def armNativeCallStepIn(self):
        if not self.nativeCallHookAvailable():
            return
        if getattr(self, 'nativeCallHookBreakpoint', None) is None:
            self.nativeCallHookBreakpoint = self.createInternalBreakpoint(
                self.target.BreakpointCreateByName, 'qt_v4AboutToCallNativeMethodHook')
        self.parseAndEvaluateAllowingCalls('qt_v4NativeCallHookEnabled = 1')

    def disarmNativeCallStepIn(self):
        if self.nativeCallHookAvailable():
            self.parseAndEvaluateAllowingCalls('qt_v4NativeCallHookEnabled = 0')

    def setupMachinerySkips(self):
        # Stepping from C++ should pass through the V4 dispatch and the
        # generic signal plumbing rather than stop at their entries; while
        # passing through, an armed interpreter step pauses at the next JS
        # statement. LLDB takes a single step-avoid regexp, so combine the
        # machinery patterns (and keep the std default).
        self.armInterpreterMessageWatch()
        if getattr(self, 'machinerySkipsDone', False):
            return
        self.machinerySkipsDone = True
        pattern = ('(^QV4::)|(^QQml)|(^QtPrivate::)|(^doActivate)|'
                   '(^QMetaObject::)|(qt_qmlDebug)|(^debug_slowPath)|(^std::)')
        result = lldb.SBCommandReturnObject()
        self.debugger.GetCommandInterpreter().HandleCommand(
            'settings set target.process.thread.step-avoid-regexp ' + pattern,
            result)

    def isQmlCallMachineryFrame(self, frame):
        # A frame on the metacall path between a C++ method and the QML
        # interpreter: the generated qt_(static_)metacall trampolines, or
        # anything inside the Qt libraries (recognized by source path, or
        # by having no source at all in a release build).
        name = frame.GetFunctionName() or ''
        if 'qt_static_metacall' in name or 'qt_metacall' in name:
            return True
        fileName = ''
        lineEntry = frame.GetLineEntry()
        if lineEntry.IsValid():
            fileSpec = lineEntry.GetFileSpec()
            if fileSpec.IsValid():
                fileName = fileSpec.GetDirectory() or ''
        if not fileName:
            return True
        return '/qtbase/' in fileName or '/qtdeclarative/' in fileName

    def inQmlCallMachinery(self):
        # Standing in the trampolines a C++ method was called from QML
        # through, the method itself having returned. There is no C++ left to
        # step over here, and the next line of the program is back in QML.
        thread = self.currentThread()
        if thread is None:
            return False
        frame = thread.GetFrameAtIndex(0)
        return frame.IsValid() and self.isQmlCallMachineryFrame(frame) \
            and self.atNativeToQmlBoundary()

    def stepBackIntoQml(self, args):
        self.setupMachinerySkips()
        self.stepInterpreter('stepin', args)
        self.interpreterStepArmed = True
        self.process.Continue()

    def atNativeToQmlBoundary(self):
        # True if the current C++ frame was called straight from the QML
        # interpreter through the metacall machinery, with no intervening
        # user C++ frame. Stepping out then returns to the QML caller.
        thread = self.currentThread()
        if thread is None:
            return False
        limit = min(thread.GetNumFrames(), 25)
        for i in range(1, limit):
            frame = thread.GetFrameAtIndex(i)
            name = frame.GetFunctionName() or ''
            if 'QV4::Moth::VME::' in name or 'callInternal' in name:
                return True
            if not self.isQmlCallMachineryFrame(frame):
                return False
        return False

    def waitForNativeStop(self):
        # Synchronously pump the process's state-change events until it next
        # settles - stops, exits or dies - so the engine never sees the
        # intermediate run/stop cycles of a multi-step descent. This reuses
        # the debugger's listener on purpose: it runs on the event-pump thread
        # (inside handleEvent), so there is no contention, and the intermediate
        # events must be drained here rather than re-surfaced by handleEvent.
        # Time-bounded so a wedged or crashed inferior cannot block for long;
        # the normal case returns on the first settled event in milliseconds.
        settled = (lldb.eStateStopped, lldb.eStateExited,
                   lldb.eStateCrashed, lldb.eStateDetached)
        event = lldb.SBEvent()
        listener = self.debugger.GetListener()
        deadline = time.time() + 10
        while time.time() < deadline:
            if not listener.WaitForEvent(1, event):
                continue
            if not lldb.SBProcess.EventIsProcessEvent(event):
                continue
            state = lldb.SBProcess.GetStateFromEvent(event)
            self.eventState = state
            if state in settled:
                return state
        return lldb.eStateInvalid

    def handleNativeMethodStepInto(self, thread, functionName):
        # When stopped at the JS-to-C++ dispatch hook, drive the descent
        # into the C++ method synchronously (mirroring the GDB bridge's
        # handleNativeCallHook), so the engine only ever sees the final
        # landing in the user method. Returns False so handleEvent reports
        # that final stop normally.
        if 'qt_v4AboutToCallNativeMethodHook' not in (functionName or ''):
            return False
        # Leaving QML for C++: take back the racing interpreter step and
        # resolve the receiver's generated qt_static_metacall trampoline
        # via meta->d.static_metacall.
        self.disarmNativeCallStepIn()
        self.sendInterpreterRequest('continue', {})
        self.interpreterStepArmed = False
        frame = thread.GetFrameAtIndex(0)
        meta = frame.FindVariable('receiverMeta')
        smc = meta.GetChildMemberWithName('d').GetChildMemberWithName(
            'static_metacall')
        addr = smc.GetValueAsUnsigned()
        if addr == 0:
            return False
        bp = self.createInternalBreakpoint(self.target.BreakpointCreateByAddress, addr)
        bp.SetThreadIndex(thread.GetIndexID())
        self.process.Continue()
        landed = self.waitForNativeStop()
        self.target.BreakpointDelete(bp.GetID())
        if landed != lldb.eStateStopped:
            return False
        # Step out of the generated qt_static_metacall trampoline into the
        # actual method.
        thread = self.firstStoppedThread() or self.process.GetSelectedThread()
        for _ in range(32):
            fn = thread.GetFrameAtIndex(0).GetFunctionName() or ''
            if 'qt_static_metacall' not in fn:
                break
            thread.StepInto()
            if self.waitForNativeStop() != lldb.eStateStopped:
                break
            thread = self.firstStoppedThread() or self.process.GetSelectedThread()
        return False

    def killInferior(self):
        # Everything but a process that is gone already gets killed; the states one
        # still exists in are not worth enumerating. Kill() waits for it to be
        # reaped, though, which for a process behind a gdb remote stub never happens
        # - Stop() does not come back there either - so it runs in a daemon thread.
        # That bounds this call, not the kill: two seconds are plenty for one that
        # works, one that does not stays stuck in lldb.
        if self.process is None or self.process.GetState() in self.goneStates:
            return 'success="1"'
        result = []
        killer = threading.Thread(target=lambda: result.append(self.process.Kill()))
        killer.daemon = True
        killer.start()
        killer.join(2)
        if not result:
            return 'success="0",status="Kill() did not come back."'
        return self.describeError(result[0])

    def shutdownInferior(self, args):
        self.isShuttingDown_ = True
        self.stopResendingInterrupt()
        status = self.killInferior()
        self.reportState('inferiorshutdownfinished')
        self.reportResult(status, args)

    def quit(self, args):
        self.stopResendingInterrupt()
        self.reportState('engineshutdownfinished')
        self.killInferior()
        self.reportResult('', args)

    def executeStepI(self, args):
        self.currentThread().StepInstruction(False)
        self.reportResult('', args)

    def executeStepOut(self, args={}):
        if self.atQmlStop():
            self.stepInterpreter('stepout', args)
            self.process.Continue()
        elif self.nativeMixed and self.atNativeToQmlBoundary():
            # The C++ frame was called straight from the QML interpreter;
            # return to the QML caller by letting the frame finish and
            # pausing at the next JS statement.
            self.setupMachinerySkips()
            self.sendInterpreterRequest('stepin', args)
            self.interpreterStepArmed = True
            self.process.Continue()
        else:
            self.currentThread().StepOut()
        self.reportResult('', args)

    def executeReturn(self, args):
        self.reportToken(args)
        error = self.currentThread().ReturnFromFrame(self.currentFrame(), lldb.SBValue())
        self.reportResult(self.describeError(error), args)

    def executeRunToLocation(self, args):
        self.reportToken(args)
        frame = self.currentFrame()
        addr = args.get('address', 0)
        if addr:
            # Does not seem to hit anything on Linux:
            # self.currentThread().RunToAddress(addr)
            bp = self.createInternalBreakpoint(self.target.BreakpointCreateByAddress, addr)
            if bp.GetNumLocations() == 0:
                self.target.BreakpointDelete(bp.GetID())
                self.reportResult(self.describeStatus('No target location found.')
                                  + self.describeLocation(frame), args)
                self.reportState('inferiorrunfailed')
                return
            bp.SetOneShot(True)
            self.reportResult('', args)
            self.process.Continue()
        else:
            file = args['file']
            line = int(args['line'])
            error = self.currentThread().StepOverUntil(frame, lldb.SBFileSpec(file), line)
            if error.Success():
                self.reportResult('', args)
                self.reportState('running')
                self.reportState('stopped')
            else:
                # Target line is outside the current function - fall back
                # to a one-shot breakpoint, like the address branch above.
                bp = self.createInternalBreakpoint(self.target.BreakpointCreateByLocation,
                                                   str(file), line)
                if bp.GetNumLocations() == 0:
                    self.target.BreakpointDelete(bp.GetID())
                    self.reportResult(self.describeStatus('No target location found.')
                                      + self.describeLocation(frame), args)
                    self.reportState('inferiorrunfailed')
                    return
                bp.SetOneShot(True)
                self.reportResult('', args)
                self.process.Continue()

    def stripTemplateArguments(self, name):
        result = ''
        depth = 0
        for c in name:
            if c == '<':
                depth += 1
            elif c == '>':
                depth = max(depth - 1, 0)
            elif depth == 0:
                result += c
        return result

    def executeRunToFunction(self, args):
        self.reportToken(args)
        frame = self.currentFrame()
        name = str(args['function'])
        bp = self.createInternalBreakpoint(self.target.BreakpointCreateByName, name)
        numLocations = bp.GetNumLocations()
        if args.get('exact') and '::' not in name:
            # A bare name would also match members and functions in namespaces.
            for loc in bp:
                func = loc.GetAddress().GetFunction()
                qualified = self.stripTemplateArguments(
                    (func.GetDisplayName() or '').split('(')[0])
                if func and '::' in qualified.strip().split(' ')[-1]:
                    loc.SetEnabled(False)
                    numLocations -= 1
        if numLocations == 0:
            self.target.BreakpointDelete(bp.GetID())
            self.reportResult(self.describeStatus('No target location found.')
                              + self.describeLocation(frame), args)
            self.reportState('inferiorrunfailed')
            return
        bp.SetOneShot(True)
        self.reportResult('', args)
        self.process.Continue()

    def executeJumpToLocation(self, args):
        self.reportToken(args)
        frame = self.currentFrame()
        if not frame:
            self.reportResult(self.describeStatus('No frame available.'), args)
            return
        addr = args.get('address', 0)
        if addr:
            bp = self.createInternalBreakpoint(self.target.BreakpointCreateByAddress, addr)
        else:
            bp = self.createInternalBreakpoint(self.target.BreakpointCreateByLocation,
                                               str(args['file']), int(args['line']))
        locations = bp.GetNumLocations()
        if locations == 0:
            self.target.BreakpointDelete(bp.GetID())
            status = 'No target location found.'
        elif locations > 1:
            self.target.BreakpointDelete(bp.GetID())
            status = 'Ambiguous target location.'
        else:
            address = bp.GetLocationAtIndex(0).GetLoadAddress()
            self.target.BreakpointDelete(bp.GetID())
            res = frame.SetPC(address)
            status = 'Jumped.' if res else 'Cannot jump.'
        self.report(self.describeLocation(frame))
        self.reportResult(self.describeStatus(status), args)

    def breakList(self):
        result = lldb.SBCommandReturnObject()
        self.debugger.GetCommandInterpreter().HandleCommand('break list', result)
        self.report('success="%d",output="%s",error="%s"'
                    % (result.Succeeded(), toCString(result.GetOutput()),
                       toCString(result.GetError())))

    def activateFrame(self, args):
        self.reportToken(args)
        frame = max(0, int(args['index'])) # Can be -1 in all-asm stacks
        self.currentThread().SetSelectedFrame(frame)
        self.reportResult('', args)

    def selectThread(self, args):
        self.reportToken(args)
        self.process.SetSelectedThreadByIndexID(int(args['id']))
        self.reportResult('', args)

    def fetchFullBacktrace(self, args):
        command = 'thread backtrace all'
        result = lldb.SBCommandReturnObject()
        self.debugger.GetCommandInterpreter().HandleCommand(command, result)
        self.reportResult('fulltrace="%s"' % self.hexencode(result.GetOutput()), args)

    def runDebuggerCommand(self, command):
        self.report('Running debugger command "{}"'.format(command))
        result = lldb.SBCommandReturnObject()
        self.debugger.GetCommandInterpreter().HandleCommand(command, result)
        success = result.Succeeded()
        output = toCString(result.GetOutput())
        error = toCString(str(result.GetError()))
        self.report('success="%d",output="%s",error="%s"' % (success, output, error))

    def breakpointIds(self):
        if self.target is None or not self.target.IsValid():
            return set()
        ids = {self.target.GetBreakpointAtIndex(i).GetID()
               for i in range(self.target.GetNumBreakpoints())}
        # lldb numbers watchpoints in a series of their own, and the model has
        # one series for both, so the offset is what keeps them apart.
        return ids | {qqWatchpointOffset + self.target.GetWatchpointAtIndex(i).GetID()
                      for i in range(self.target.GetNumWatchpoints())}

    def reportBreakpointsOfCommand(self, before):
        # A breakpoint a typed command created or deleted is nothing lldb tells
        # anybody about, so the difference over the command is what tells us.
        # A target deleted by the command is invalid, but its breakpoints are
        # still to be reported as removed.
        if self.target is None:
            return
        for i in range(self.target.GetNumBreakpoints()):
            bp = self.target.GetBreakpointAtIndex(i)
            if bp.GetID() in before or bp.GetID() in self.internalBreakpointIds:
                continue
            self.report('breakpointadded={%s}' % self.describeBreakpoint(bp))
        internal = self.interpreterMessageWatchpoint
        for i in range(self.target.GetNumWatchpoints()):
            wp = self.target.GetWatchpointAtIndex(i)
            if qqWatchpointOffset + wp.GetID() in before:
                continue
            if internal is not None and internal.GetID() == wp.GetID():
                continue
            self.report('breakpointadded={%s}' % self.describeBreakpoint(wp))
        for bpId in sorted(before - self.breakpointIds()):
            if bpId not in self.internalBreakpointIds:
                self.engineBreakpointIds.discard(bpId)
                self.report('breakpointremoved={lldbid="%s"}' % bpId)

    def reportGoneBreakpoints(self):
        # A one-shot breakpoint is deleted as it is hit, and lldb tells nobody.
        # Unreported, the model keeps a breakpoint the debugger does not have.
        live = self.breakpointIds()
        for bpId in sorted(self.engineBreakpointIds - live):
            self.engineBreakpointIds.discard(bpId)
            self.report('breakpointremoved={lldbid="%s"}' % bpId)

    def selection(self):
        # What lldb calls its selection: the thread, and the frame in it.
        try:
            if self.process is None or not self.process.IsValid():
                return (0, -1)
            if self.process.GetState() != lldb.eStateStopped:
                return (0, -1)
            thread = self.process.GetSelectedThread()
            if not thread.IsValid():
                return (0, -1)
            return (thread.GetIndexID(), thread.GetSelectedFrame().GetFrameID())
        except Exception:
            return (0, -1)

    def executeDebuggerCommand(self, args):
        self.reportToken(args)
        command = args['command']
        result = lldb.SBCommandReturnObject()
        before = self.breakpointIds()
        selection = self.selection()
        self.debugger.GetCommandInterpreter().HandleCommand(command, result)
        self.reportBreakpointsOfCommand(before)
        # A command of the user's can move the selection without resuming
        # anything - up, down, frame, thread - and the views follow the
        # selection wherever it goes. A resume moves it by itself, and the stop
        # that ends it says where to.
        moved = self.selection()
        if moved != selection and moved[0]:
            frame = ',frame={level="%d"}' % moved[1] if moved[1] >= 0 else ''
            self.report('thread-selected={id="%d"%s}' % (moved[0], frame))
        # A command that let the process go on leaves the views to the stop
        # it comes to.
        continuing = (lldb.eReturnStatusSuccessContinuingNoResult,
                      lldb.eReturnStatusSuccessContinuingResult)
        resumedText = 'resumed="%d"' % int(result.GetStatus() in continuing)
        if result.Succeeded():
            self.reportResult('output="%s",%s' % (toCString(result.GetOutput()), resumedText),
                              args)
        else:
            self.reportResult('error="%s",%s' % (toCString(result.GetError()), resumedText),
                              args)

    def loadModuleAt(self, args):
        # A device whose loader LLDB cannot read tells it nothing about what is mapped
        # where, so the addresses are handed in and the modules placed by hand.
        self.reportToken(args)
        path = args['path']
        slide = int(args['slide'])
        triple = args.get('triple', '') or None
        module = self.target.FindModule(lldb.SBFileSpec(path))
        if not module.IsValid():
            module = self.target.AddModule(path, triple, None)
        if not module.IsValid():
            self.reportResult('error="no module for %s"' % toCString(path), args)
            return
        error = self.target.SetModuleLoadAddress(module, slide)
        if error is not None and error.Fail():
            self.reportResult('error="%s"' % toCString(error.GetCString() or 'unknown'), args)
            return
        self.reportResult('ok="1"', args)

    def executeRoundtrip(self, args):
        self.reportResult('', args)

    def fetchDisassembler(self, args):
        functionName = args.get('function', '')
        flavor = args.get('flavor', '')
        if flavor:
            # The flavor is a target setting, the instructions are rendered with
            # whatever it says at the time they are asked for.
            result = lldb.SBCommandReturnObject()
            self.debugger.GetCommandInterpreter().HandleCommand(
                'settings set target.x86-disassembly-flavor %s' % flavor, result)
        function = None
        if len(functionName):
            functions = self.target.FindFunctions(functionName).functions
            if len(functions):
                function = functions[0]
        if function:
            base = function.GetStartAddress().GetLoadAddress(self.target)
            instructions = function.GetInstructions(self.target)
        else:
            base = args.get('address', 0)
            if int(base) == 0xffffffffffffffff:
                self.warn('INVALID DISASSEMBLER BASE')
                return
            addr = lldb.SBAddress(base, self.target)
            instructions = self.target.ReadInstructions(addr, 100)

        currentFile = None
        currentLine = None
        hunks = dict()
        sources = dict()
        result = 'lines=['
        for insn in instructions:
            comment = insn.GetComment(self.target)
            addr = insn.GetAddress()
            loadAddr = addr.GetLoadAddress(self.target)
            lineEntry = addr.GetLineEntry()
            if lineEntry:
                lineNumber = lineEntry.GetLine()
                fileName = str(lineEntry.GetFileSpec())
                if lineNumber != currentLine or fileName != currentFile:
                    currentLine = lineNumber
                    currentFile = fileName
                    key = '%s:%s' % (fileName, lineNumber)
                    hunk = hunks.get(key, 0) + 1
                    hunks[key] = hunk
                    source = sources.get(fileName, None)
                    if source is None:
                        try:
                            with open(fileName, 'r') as f:
                                source = f.read().splitlines()
                                sources[fileName] = source
                        except IOError as error:
                            # With lldb-3.8 files like /data/dev/creator-3.6/tests/
                            # auto/debugger/qt_tst_dumpers_StdVector_bfNWZa/main.cpp
                            # with non-existent directories appear.
                            self.warn('FILE: %s  ERROR: %s' % (fileName, error))
                            source = ''
                    result += '{line="%d"' % lineNumber
                    result += ',file="%s"' % toCString(fileName)
                    if 0 < lineNumber and lineNumber <= len(source):
                        result += ',hexdata="%s"' % self.hexencode(source[lineNumber - 1])
                    result += ',hunk="%s"}' % hunk
            result += '{address="%s"' % loadAddr
            result += ',data="%s %s"' % (insn.GetMnemonic(self.target),
                                         insn.GetOperands(self.target))
            result += ',function="%s"' % functionName
            rawData = insn.GetData(self.target).uint8s
            result += ',rawdata="%s"' % ' '.join(["%02x" % x for x in rawData])
            if comment:
                result += ',comment="%s"' % self.hexencode(comment)
            result += ',offset="%s"}' % (loadAddr - base)
        self.reportResult(result + ']', args)

    def fetchMemory(self, args):
        address = args['address']
        length = args['length']
        error = lldb.SBError()
        contents = self.process.ReadMemory(address, length, error)
        result = 'address="%s",' % address
        result += self.describeError(error)
        result += ',contents="%s"' % self.hexencode(contents)
        self.reportResult(result, args)

    def writeMemory(self, args):
        address = args['address']
        data = bytes.fromhex(args['data'])
        error = lldb.SBError()
        self.process.WriteMemory(address, data, error)
        result = 'address="%s",' % address
        result += self.describeError(error)
        self.reportResult(result, args)

    def findValueByExpression(self, exp):
        # FIXME: Top level-only for now.
        frame = self.currentFrame()
        value = frame.FindVariable(exp)
        return value

    def setValue(self, address, typename, value):
        sbtype = self.lookupNativeType(typename)
        error = lldb.SBError()
        sbaddr = lldb.SBAddress(address, self.target)
        sbvalue = self.target.CreateValueFromAddress('x', sbaddr, sbtype)
        sbvalue.SetValueFromCString(str(value), error)

    def setValues(self, address, typename, values):
        sbtype = self.lookupNativeType(typename)
        sizeof = sbtype.GetByteSize()
        error = lldb.SBError()
        for i, value in enumerate(values):
            sbaddr = lldb.SBAddress(address + i * sizeof, self.target)
            sbvalue = self.target.CreateValueFromAddress('x', sbaddr, sbtype)
            sbvalue.SetValueFromCString(str(value), error)

    def assignValue(self, args):
        self.reportToken(args)
        error = lldb.SBError()
        expr = self.hexdecode(args['expr'])
        value = self.hexdecode(args['value'])
        simpleType = int(args['simpleType'])
        lhs = self.findValueByExpression(expr)
        type_name = lhs.GetType().GetName()
        type_name = type_name.replace('::', '__')
        pos = type_name.find('<')
        if pos != -1:
            type_name = type_name[0:pos]
        if type_name in self.qqEditable and not simpleType:
            expr = self.parseAndEvaluateAllowingCalls(expr)
            self.qqEditable[type_name](self, expr, value)
        else:
            self.parseAndEvaluateAllowingCalls(expr + '=' + value)
        self.reportResult(self.describeError(error), args)

    def createSnapshot(self, args):
        self.reportToken(args)
        if sys.platform == 'darwin' and hasattr(lldb, 'eSaveCoreDirtyOnly'):
            error = self.process.SaveCore(args['path'], '', lldb.eSaveCoreDirtyOnly)
        else:
            error = self.process.SaveCore(args['path'])
        self.reportResult('ok="%d"' % (0 if error.Fail() else 1), args)

    def watchPoint(self, args):
        self.reportToken(args)
        ns = self.qtNamespace()
        # The overload taking two ints is inline, so the one taking a QPoint
        # is called. A non-widgets target has none at all.
        funcs = self.target.FindGlobalFunctions('.*QApplication::widgetAt', 0, 1)
        p = 0
        for func in funcs:
            if 'QPoint' not in func.GetSymbol().GetName():
                continue
            addr = func.GetSymbol().GetStartAddress().GetLoadAddress(self.target)
            expr = 'int point[2] = {%d, %d}; ((void *(*)(const int *)) 0x%x)(point)' \
                % (int(args['x']), int(args['y']), addr)
            res = self.parseAndEvaluateAllowingCalls(expr)
            p = 0 if res is None else res.pointer()
            break
        n = ns + 'QWidget'
        self.reportResult('selected="0x%x",expr="(%s*)0x%x"' % (p, n, p), args)

    # Armed from setupInferior(), before the inferior runs: the debuggee opens its
    # debug connector very early in startup, so a hook created later - once a
    # setbreakpoint attempt has already failed, which needs a live inferior - is
    # racing it, and loses on macOS.
    def createInterpreterResolverHookBreakpoint(self):
        if self.interpreterResolverHookBreakpoint is not None:
            return
        bp = self.createInternalBreakpoint(self.target.BreakpointCreateByName,
                                           'qt_qmlDebugConnectorOpen')
        bp.SetOneShot(True)
        self.interpreterResolverHookBreakpoint = bp

    def ensureInterpreterAvailabilityHook(self):
        if self.objectAvailableBreakpoint is None:
            bp = self.createInternalBreakpoint(self.target.BreakpointCreateByName,
                                               'qt_qmlDebugObjectAvailable')
            self.objectAvailableBreakpoint = bp
        return self.objectAvailableBreakpoint is not None

    def dropInterpreterAvailabilityHook(self):
        bp = self.objectAvailableBreakpoint
        if bp is None:
            return
        self.internalBreakpointIds.discard(bp.GetID())
        self.target.BreakpointDelete(bp.GetID())
        self.objectAvailableBreakpoint = None

    def insertInterpreterBreakpoint(self, args):
        DumperBase.insertInterpreterBreakpoint(self, args)
        self.armInterpreterMessageWatch()

    # Everything the debugger itself says to the service writes the variable the
    # watch is on - the request through the service, and the buffer read that
    # ends in qt_qmlDebugClearBuffer(). Left armed, each message the debugger
    # handles trips the watch again and the inferior stops for its own traffic.
    def withInterpreterMessageWatchMuted(self, call):
        watch = self.interpreterMessageWatchpoint
        if watch is not None:
            watch.SetEnabled(False)
        try:
            return call()
        finally:
            if watch is not None:
                watch.SetEnabled(True)

    def sendInterpreterRequest(self, command, args={}):
        return self.withInterpreterMessageWatchMuted(
            lambda: DumperBase.sendInterpreterRequest(self, command, args))

    def fetchInterpreterResult(self):
        return self.withInterpreterMessageWatchMuted(
            lambda: DumperBase.fetchInterpreterResult(self))

    def armInterpreterMessageWatch(self):
        # qt_qmlDebugMessageAvailable() has an empty body, and outside ELF's
        # interposition rules the optimizer drops every call to it, so the
        # breakpoint on the name sits on a copy that never runs. Watch the
        # service's own message length instead. Only where that is the case:
        # on ELF the calls do survive, and the watchpoint then stops on writes
        # the hook does not see, which breaks the native mixed stepping.
        if self.interpreterMessageWatchpoint is not None:
            return
        if self.process is None or not self.process.IsValid():
            return
        if 'apple' not in (self.target.GetTriple() or ''):
            return
        symbols = self.target.FindSymbols('qt_qmlDebugMessageLength')
        if not symbols.GetSize():
            return
        address = symbols.GetContextAtIndex(0).symbol.GetStartAddress() \
            .GetLoadAddress(self.target)
        if address == lldb.LLDB_INVALID_ADDRESS:
            return
        error = lldb.SBError()
        # The service appends to its buffer and reports the accumulated size,
        # so the same length is written again whenever a message follows a
        # buffer read. A watch that only reports a changed value says nothing
        # then, and that message is never heard of.
        options = lldb.SBWatchpointOptions()
        options.SetWatchpointTypeWrite(lldb.eWatchpointWriteTypeAlways)
        watch = self.target.WatchpointCreateByAddress(address, 4, options, error)
        if not error.Success():
            self.warn('Cannot watch the interpreter message length: %s' % error)
            return
        self.interpreterMessageWatchpoint = watch

    def atInterpreterMessageWatch(self, thread):
        if self.interpreterMessageWatchpoint is None or thread is None:
            return False
        if thread.GetStopReason() != lldb.eStopReasonWatchpoint:
            return False
        if thread.GetStopReasonDataCount() == 0:
            return False
        return thread.GetStopReasonDataAtIndex(0) == \
            self.interpreterMessageWatchpoint.GetID()

    def createResolvePendingBreakpointsHookBreakpoint(self, args):
        self.createInterpreterResolverHookBreakpoint()
        self.interpreterBreakpointResolvers.append(
            lambda: self.resolvePendingInterpreterBreakpoint(args))


# Used in dumper auto test.
class Tester(Dumper):
    def __init__(self, binary, frameLevel, args):
        Dumper.__init__(self)
        lldb.theDumper = self
        self.loadDumpers({'token': 1})
        error = lldb.SBError()
        self.target = self.debugger.CreateTarget(binary, None, None, True, error)

        if error.GetType():
            self.warn('ERROR: %s' % error)
            return

        s = threading.Thread(target=self.testLoop, args=[args, frameLevel])
        s.start()
        s.join(30)

    def testLoop(self, args, frameLevel):
        # Disable intermediate reporting.
        savedReport = self.report
        self.report = lambda stuff: 0

        error = lldb.SBError()
        launchInfo = lldb.SBLaunchInfo([])
        launchInfo.SetWorkingDirectory(os.getcwd())
        environmentList = [key + '=' + value for key, value in os.environ.items()]
        launchInfo.SetEnvironmentEntries(environmentList, False)

        self.process = self.target.Launch(launchInfo, error)
        if error.GetType():
            self.warn('ERROR: %s' % error)

        event = lldb.SBEvent()
        listener = self.debugger.GetListener()
        while True:
            state = self.process.GetState()
            if listener.WaitForEvent(100, event):
                #DumperBase.warn('EVENT: %s' % event)
                state = lldb.SBProcess.GetStateFromEvent(event)
                if state == lldb.eStateExited:  # 10
                    break
                if state == lldb.eStateStopped:  # 5
                    stoppedThread = None
                    for i in range(0, self.process.GetNumThreads()):
                        thread = self.process.GetThreadAtIndex(i)
                        reason = thread.GetStopReason()
                        #DumperBase.warn('THREAD: %s REASON: %s' % (thread, reason))
                        if (reason == lldb.eStopReasonBreakpoint or
                                reason == lldb.eStopReasonException or
                                reason == lldb.eStopReasonSignal):
                            stoppedThread = thread

                    if stoppedThread:
                        # This seems highly fragile and depending on the 'No-ops' in the
                        # event handling above.
                        frame = stoppedThread.GetFrameAtIndex(frameLevel)
                        line = frame.line_entry.line
                        if line != 0:
                            self.report = savedReport
                            stoppedThread.SetSelectedFrame(frameLevel)
                            self.process.SetSelectedThread(stoppedThread)
                            self.fakeAddress_ = frame.GetPC()
                            self.fakeLAddress_ = frame.GetPCAddress()
                            if 'memwrite' in args:
                                mw = args['memwrite']
                                address = frame.FindVariable(mw['exp']).GetLoadAddress()
                                self.writeMemory({'address': address, 'data': mw['data']})
                            self.fetchVariables(args)
                            #self.describeLocation(frame)
                            self.report('@NS@%s@' % self.qtNamespace())
                            #self.report('ENV=%s' % os.environ.items())
                            #self.report('DUMPER=%s' % self.qqDumpers)
                            break
                        else:
                            # Stopped at an intermediate location (e.g. runtime
                            # initialisation) with no source line. Resume.
                            self.process.Continue()

            else:
                self.warn('TIMEOUT')
                self.warn('Cannot determined stopped thread')

        lldb.SBDebugger.Destroy(self.debugger)

if 'QT_CREATOR_LLDB_PROCESS' in os.environ:
    # Initialize Qt Creator dumper
    #try:
        theDumper = Dumper()
    #except Exception as error:
    #    print('@\nstate="enginesetupfailed",error="{}"@\n'.format(error))

# ------------------------------ For use in LLDB ------------------------------

debug = print if 'QT_LLDB_SUMMARY_PROVIDER_DEBUG' in os.environ \
    else lambda *a, **k: None

debug(f"Loading lldbbridge.py from {__file__}")

class LogMixin():
    @staticmethod
    def log(message='', log_caller=False, frame=1, args=''):
        if log_caller:
            message = ": " + message if len(message) else ''
            # FIXME: Compute based on first frame not in this class?
            frame = sys._getframe(frame)
            fn = frame.f_code.co_name
            localz = frame.f_locals
            instance = str(localz["self"]) + "." if 'self' in localz else ''
            message = "%s%s(%s)%s" % (instance, fn, args, message)
        debug(message)

    @staticmethod
    def log_fn(arg_str=''):
        LogMixin.log(log_caller=True, frame=2, args=arg_str)


class DummyDebugger(object):
    def __getattr__(self, attr):
        raise AttributeError("Debugger should not be needed to create summaries")


class SummaryDumper(Dumper, LogMixin):
    _instance = None
    _lock = threading.RLock()
    _type_caches = {}

    @staticmethod
    def initialize():
        SummaryDumper._instance = SummaryDumper()
        return SummaryDumper._instance

    @staticmethod
    @contextmanager
    def shared(valobj):
        SummaryDumper._lock.acquire()
        dumper = SummaryDumper._instance
        dumper.target = valobj.target
        dumper.process = valobj.process
        debugger_id = dumper.target.debugger.GetID()
        dumper.typeCache = SummaryDumper._type_caches.get(debugger_id, {})
        yield dumper
        SummaryDumper._type_caches[debugger_id] = dumper.typeCache
        SummaryDumper._lock.release()

    @staticmethod
    def warn(message):
        print("Qt summary warning: %s" % message)

    @staticmethod
    def showException(message, exType, exValue, exTraceback):
        # FIXME: Store for later and report back in summary
        SummaryDumper.log("Exception during dumping: %s" % exValue)

    def __init__(self):
        DumperBase.warn = staticmethod(SummaryDumper.warn)
        DumperBase.showException = staticmethod(SummaryDumper.showException)

        Dumper.__init__(self, DummyDebugger())

        self.setVariableFetchingOptions({
            'fancy': True,
            'qobjectnames': True,
            'passexceptions': True
        })

        self.dumpermodules = ['qttypes']
        self.loadDumpers({})
        self.output = []

    def report(self, stuff):
        return  # Don't mess up lldb output

    def dump_summary(self, valobj, expanded=False):
        from pygdbmi import gdbmiparser

        value = self.fromNativeValue(valobj)

        # Expand variable if we need synthetic children
        oldExpanded = self.expandedINames
        self.expandedINames = {value.name: 100} if expanded else {}

        savedOutput = self.output
        self.output = []
        with TopLevelItem(self, value.name):
            self.putItem(value)

        # FIXME: Hook into putField, etc to build up object instead of parsing MI
        response = gdbmiparser.parse_response("^ok,summary=%s" % self.takeOutput())

        self.output = savedOutput
        self.expandedINames = oldExpanded

        summary = response["payload"]["summary"]

        #print value, " --> ",
        #pprint(summary)

        return summary


class SummaryProvider(LogMixin):

    DEFAULT_SUMMARY = ''
    VOID_PTR_TYPE = None

    @staticmethod
    def provide_summary(valobj, internal_dict, options=None):
        if __name__ not in internal_dict:
            # When disabling the import of the Qt summary providers, the
            # summary functions are still registered with LLDB, and we will
            # get callbacks to provide summaries, but at this point the child
            # providers are not active, so instead of providing half-baked and
            # confusing summaries we opt to unload all the summaries.
            SummaryDumper.log("Module '%s' was unloaded, removing Qt category" % __name__)
            lldb.debugger.HandleCommand('type category delete Qt')
            return SummaryProvider.DEFAULT_SUMMARY

        # FIXME: It would be nice to cache the providers, so that if a
        # synthetic child provider has already been created for a valobj,
        # we can re-use that when providing summary for the synthetic child
        # parent, but we lack a consistent cache key for that to work.

        provider = SummaryProvider(valobj)
        provider.update()

        return provider.get_summary(options)

    def __init__(self, valobj, expand=False):
        # Prevent recursive evaluation during logging, etc
        valobj.SetPreferSyntheticValue(False)

        self.log_fn(valobj.path)

        self.valobj = valobj
        self.expand = expand

        if not SummaryProvider.VOID_PTR_TYPE:
            with SummaryDumper.shared(self.valobj) as dumper:
                SummaryProvider.VOID_PTR_TYPE = dumper.lookupNativeType('void*')

    def __repr__(self):
        return "%s(%s)" % (self.__class__.__name__, repr(self.key()))

    def key(self):
        if not hasattr(self, 'valobj'):
            return None
        return self.valobj.path

    def update(self):
        self.log_fn()
        with SummaryDumper.shared(self.valobj) as dumper:
            self.summary = dumper.dump_summary(self.valobj, self.expand)

    def get_summary(self, options):
        self.log_fn()

        summary = self.summary
        if not summary:
            return '<error: could not get summary from Qt provider>'

        encoding = summary.get("valueencoded")
        summaryValue = summary["value"]

        # FIXME: Share between Creator and LLDB in the python code

        if encoding:
            special_encodings = {
                "empty":            "<empty>",
                "minimumitemcount": "<at least %s items>" % summaryValue,
                "undefined":        "<undefined>",
                "null":             "<null>",
                "itemcount":        "<%s items>" % summaryValue,
                "notaccessible":    "<not accessible>",
                "incomplete":       "<incomplete type>",
                "optimizedout":     "<optimized out>",
                "nullreference":    "<null reference>",
                "emptystructure":   "<empty structure>",
                "uninitialized":    "<uninitialized>",
                "invalid":          "<invalid>",
                "notcallable":      "<not callable>",
                "outofscope":       "<out of scope>"
            }
            if encoding in special_encodings:
                return special_encodings[encoding]

            text_encodings = [
                'latin1',
                # 'local8bit',
                'utf8',
                'utf16',
                #  'ucs4'
            ]

            if encoding in text_encodings:
                try:
                    decodedValue = Dumper.hexdecode(summaryValue, encoding)
                    return '"' + decodedValue + '"'
                except Exception:
                    return "<failed to decode '%s' as '%s': %s>" % (summaryValue, encoding, sys.exc_info()[1])

            # FIXME: Support these
            other_encodings = [
                'int',
                'uint',
                'float',
                'juliandate',
                'juliandateandmillisecondssincemidnight',
                'millisecondssincemidnight',
                'ipv6addressandhexscopeid',
                'datetimeinternal']

            summaryValue += " <encoding='%s'>" % encoding

        if self.valobj.value:
            # If we've resolved a pointer that matches what LLDB natively chose,
            # then use that instead of printing the values twice. FIXME, ideally
            # we'd have the same pointer format as LLDB uses natively.
            if re.sub('^0x0*', '', self.valobj.value) == re.sub('^0x0*', '', summaryValue):
                return SummaryProvider.DEFAULT_SUMMARY

        return summaryValue.strip()


class SyntheticChildrenProvider(SummaryProvider):
    def __init__(self, valobj, dict):
        SummaryProvider.__init__(self, valobj, expand=True)
        self.summary = None
        self.synthetic_children = []

    def num_native_children(self):
        return self.valobj.GetNumChildren()

    def num_children(self):
        self.log("native: %d synthetic: %d" %
                 (self.num_native_children(), len(self.synthetic_children)), True)
        return self._num_children()

    def _num_children(self):
        return self.num_native_children() + len(self.synthetic_children)

    def has_children(self):
        return self._num_children() > 0

    def get_child_index(self, name):
        # FIXME: Do we ever need this to return something?
        self.log_fn(name)
        return None

    def get_child_at_index(self, index):
        self.log_fn(index)

        if index < 0 or index > self._num_children():
            return None
        if not self.valobj.IsValid() or not self.summary:
            return None

        if index < self.num_native_children():
            # Built-in children
            value = self.valobj.GetChildAtIndex(index)
        else:
            # Synthetic children
            index -= self.num_native_children()
            child = self.synthetic_children[index]
            name = child.get('name', "[%s]" % index)
            value = self.create_value(child, name)

        return value

    def create_value(self, child, name=''):
        child_type = child.get('type', self.summary.get('childtype'))

        value = None
        if child_type:
            if 'address' in child:
                value_type = None
                with SummaryDumper.shared(self.valobj) as dumper:
                    value_type = dumper.lookupNativeType(child_type)
                if not value_type or not value_type.IsValid():
                    return None
                address = int(child['address'], 16)

                # Create as void* so that the value is fully initialized before
                # we trigger our own summary/child providers recursively.
                value = self.valobj.synthetic_child_from_address(
                    name, address, SummaryProvider.VOID_PTR_TYPE).Cast(value_type)
            else:
                self.log("Don't know how to create value for child %s" % child)
                # FIXME: Figure out if we ever will hit this case, and deal with it
                #value = self.valobj.synthetic_child_from_expression(name,
                #    "(%s)(%s)" % (child_type, child['value']))
        else:
            # FIXME: Find a good way to deal with synthetic values
            self.log("Don't know how to create value for child %s" % child)

        # FIXME: Handle value type or value errors consistently
        return value

    def update(self):
        SummaryProvider.update(self)

        self.synthetic_children = []
        if 'children' not in self.summary:
            return

        dereference_child = None
        for child in self.summary['children']:
            if not child or not isinstance(child, dict):
                continue

            # Skip base classes, they are built-in children
            # FIXME: Is there a better check than 'iname'?
            if 'iname' in child:
                continue

            name = child.get('name')
            if name:
                if name == '*':
                    # No use for this unless the built in children failed to resolve
                    dereference_child = child
                    continue

                if name.startswith('['):
                    # Skip pure synthetic children until we can deal with them
                    continue

                if name.startswith('#'):
                    # Skip anonymous unions, lookupNativeType doesn't handle them (yet),
                    # so it triggers the slow lookup path, and the union is provided as
                    # a native child anyways.
                    continue

                # Skip native children
                if self.valobj.GetChildMemberWithName(name):
                    continue

            self.synthetic_children.append(child)

        # Xcode will sometimes fail to show the children of pointers in
        # the debugger UI, even if dereferencing the pointer works fine.
        # We fall back to the special child reported by the Qt dumper.
        if not self.valobj.GetNumChildren() and dereference_child:
            self.valobj = self.create_value(dereference_child)
            self.update()

def ensure_gdbmiparser():
    try:
        from pygdbmi import gdbmiparser
        return True
    except ImportError:
        try:
            if not 'QT_LLDB_SUMMARY_PROVIDER_NO_AUTO_INSTALL' in os.environ:
                print("Required module 'pygdbmi' not installed. Installing automatically...")
                import subprocess
                python3 = os.path.join(sys.exec_prefix, 'bin', 'python3')
                process = subprocess.run([python3, '-m', 'pip',
                    '--disable-pip-version-check',
                    'install', '--user', 'pygdbmi' ],
                    stdout=subprocess.PIPE,
                    stderr=subprocess.STDOUT)
                print(process.stdout.decode('utf-8').strip())
                process.check_returncode()
                from importlib import invalidate_caches
                invalidate_caches()
                from pygdbmi import gdbmiparser
                return True
        except Exception as e:
            print(e)

    print("Qt summary provider requires the pygdbmi module. Please install\n" \
          "manually using '/usr/bin/pip3 install pygdbmi', and restart Xcode.")
    return False


def __lldb_init_module(debugger, internal_dict):
    # Module is being imported in an LLDB session
    if 'QT_CREATOR_LLDB_PROCESS' in os.environ:
        debug("Returning early, letting Qt Creator take care of its own dumper", debugger)
        return

    debug("Initializing module with", debugger)

    if not ensure_gdbmiparser():
        return

    if not __name__ == 'qt':
        # Make available under global 'qt' name for consistency,
        # and so we can refer to SyntheticChildrenProvider below.
        internal_dict['qt'] = internal_dict[__name__]

    dumper = SummaryDumper.initialize()

    type_category = 'Qt'

    # Concrete types
    summary_function = "%s.%s.%s" % (__name__, 'SummaryProvider', 'provide_summary')
    types = map(lambda x: x.replace('__', '::'), dumper.qqDumpers)
    debugger.HandleCommand("type summary add -F %s -w %s %s"
                           % (summary_function, type_category, ' '.join(types)))

    regex_types = list(map(lambda x: "'" + x + "'", dumper.qqDumpersEx.keys()))
    if regex_types:
        debugger.HandleCommand("type summary add -x -F %s -w %s %s"
                               % (summary_function, type_category, ' '.join(regex_types)))

    # Global catch-all for Qt classes
    debugger.HandleCommand("type summary add -x '^Q.*$' -F %s -w %s"
                           % (summary_function, type_category))

    # Named summary ('frame variable foo --summary Qt')
    debugger.HandleCommand("type summary add --name Qt -F %s -w %s"
                           % (summary_function, type_category))

    # Synthetic children
    debugger.HandleCommand("type synthetic add -x '^Q.*$' -l %s -w %s"
                           % ("qt.SyntheticChildrenProvider", type_category))

    debugger.HandleCommand('type category enable %s' % type_category)
    debugger.HandleCommand("settings set target.process.prefer-dynamic-value no-dynamic-values")
