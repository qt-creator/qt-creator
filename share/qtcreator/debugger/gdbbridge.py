# Copyright (C) 2016 The Qt Company Ltd.
# SPDX-License-Identifier: LicenseRef-Qt-Commercial OR GPL-3.0-only WITH Qt-GPL-exception-1.0

try:
    import __builtin__
except ImportError:
    import builtins

import gdb
import os
import os.path
import re
import struct
import tempfile

from dumper import DumperBase, Children, SubItem, TopLevelItem
from utils import TypeCode
from gdbtracepoint import *


#######################################################################
#
# Infrastructure
#
#######################################################################


def safePrint(output):
    try:
        print(output)
    except Exception:
        out = ''
        for c in output:
            cc = ord(c)
            if cc > 127:
                out += '\\\\%d' % cc
            elif cc < 0:
                out += '\\\\%d' % (cc + 256)
            else:
                out += c
        print(out)


def registerCommand(name, func):

    class Command(gdb.Command):
        def __init__(self):
            super(Command, self).__init__(name, gdb.COMMAND_OBSCURE)

        def invoke(self, args, from_tty):
            safePrint(func(args))

    Command()


#######################################################################
#
# Convenience
#
#######################################################################

# For CLI dumper use, see README.txt
class PPCommand(gdb.Command):
    def __init__(self):
        super(PPCommand, self).__init__('pp', gdb.COMMAND_OBSCURE)

    def invoke(self, args, from_tty):
        print(theCliDumper.fetchVariable(args))


PPCommand()

# Just convenience for 'python print gdb.parse_and_eval(...)'


class PPPCommand(gdb.Command):
    def __init__(self):
        super(PPPCommand, self).__init__('ppp', gdb.COMMAND_OBSCURE)

    def invoke(self, args, from_tty):
        print(gdb.parse_and_eval(args))


PPPCommand()


def scanStack(p, n):
    p = int(p)
    r = []
    for i in range(n):
        f = gdb.parse_and_eval('{void*}%s' % p)
        m = gdb.execute('info symbol %s' % f, to_string=True)
        if not m.startswith('No symbol matches'):
            r.append(m)
        p += f.type.sizeof
    return r


class ScanStackCommand(gdb.Command):
    def __init__(self):
        super(ScanStackCommand, self).__init__('scanStack', gdb.COMMAND_OBSCURE)

    def invoke(self, args, from_tty):
        if not args:
            args = 20
        safePrint(scanStack(gdb.parse_and_eval('$sp'), int(args)))


ScanStackCommand()


#######################################################################
#
# Import plain gdb pretty printers
#
#######################################################################

class PlainDumper():
    def __init__(self, printer):
        self.printer = printer

    def __call__(self, d, value):
        if value.nativeValue is None:
            # warn('PlainDumper(gdb): value.nativeValue is missing (%s)'%value)
            nativeType        = theDumper.lookupNativeType(value.type.name)
            nativeTypePointer = nativeType.pointer()
            nativePointer     = gdb.Value(value.laddress)
            value.nativeValue = nativePointer.cast(nativeTypePointer).dereference()
        try:
            printer = self.printer.gen_printer(value.nativeValue)
        except Exception:
            printer = self.printer.invoke(value.nativeValue)
        d.putType(value.nativeValue.type.name)
        val = printer.to_string()
        if isinstance(val, str):
            # encode and avoid extra quotes ('"') at beginning and end
            d.putValue(d.hexencode(val), 'utf8:1:0')
        # It might as well be just another gdb.Value, see
        # https://sourceware.org/gdb/current/onlinedocs/gdb.html/Pretty-Printing-API.html#:~:text=Function%3A%20pretty_printer.to_string%20(self)
        elif isinstance(val, gdb.Value):
            d.putItem(d.fromNativeValue(val))
        elif val is not None:  # Assuming LazyString
            d.putCharArrayValue(val.address, val.length,
                                val.type.target().sizeof)

        lister = getattr(printer, 'children', None)
        if lister is None:
            d.putNumChild(0)
        else:
            if d.isExpanded():
                children = lister()
                with Children(d):
                    i = 0
                    for (name, child) in children:
                        d.putSubItem(name, d.fromNativeValue(child))
                        i += 1
                        if i > 1000:
                            break
            d.putNumChild(1)


def importPlainDumpers(args):
    if args == 'off':
        theDumper.usePlainDumpers = False
        try:
            gdb.execute('disable pretty-printer .* .*')
        except Exception:
            # Might occur in non-ASCII directories
            theDumper.warn('COULD NOT DISABLE PRETTY PRINTERS')
    else:
        theDumper.usePlainDumpers = True
        theDumper.importPlainDumpers()


registerCommand('importPlainDumpers', importPlainDumpers)


#######################################################################
#
# The Dumper Class
#
#######################################################################


class Dumper(DumperBase):

    def __init__(self):
        DumperBase.__init__(self)

        # whether to load plain dumpers for objfiles
        self.usePlainDumpers = False

        # These values will be kept between calls to 'fetchVariables'.
        self.isGdb = True
        self.interpreterBreakpointResolvers = []
        self.interpreterMessageBreakpoint = None
        self.objectAvailableBreakpoint = None
        self.machinerySkipsDone = False
        self.nativeCallHookBreakpoint = None
        self.nativeCallHookChecked = False
        self.nativeCallHookSymbol = None
        self.qmlToCppStepInBreakpoint = None
        # The pc of every breakpoint hit gdb reported, by thread, for as long
        # as the thread stays there.
        self.reportedBreakpointHits = {}

    def warn(self, message):
        print('bridgemessage={msg="%s"},' % message.replace('"', '$').encode('latin1'))

    def disableInterpreterStopHandler(self):
        # For a caller that drives the process itself: while this handler is
        # connected, a breakpoint carrying an interpreter handler resumes the
        # inferior behind that caller's back.
        gdb.events.stop.disconnect(interpreterStopHandler)

    def prepare(self, args):
        self.output = []
        self.setVariableFetchingOptions(args)

    def fromFrameValue(self, nativeValue):
        #self.warn('FROM FRAME VALUE: %s' % nativeValue.address)
        val = nativeValue
        if self.useDynamicType:
            try:
                val = nativeValue.cast(nativeValue.dynamic_type)
            except Exception:
                pass
        return self.fromNativeValue(val)

    def fromNativeValue(self, nativeValue):
        #self.warn('FROM NATIVE VALUE: %s' % nativeValue)
        self.check(isinstance(nativeValue, gdb.Value))
        nativeType = nativeValue.type
        code = nativeType.code

        val = self.Value(self)
        val.nativeValue = nativeValue
        if nativeValue.is_optimized_out:
            val.typeid = self.from_native_type(nativeType)
            val.lIsInScope = False
            return val

        if code == gdb.TYPE_CODE_REF:
            target_typeid = self.from_native_type(nativeType.target().unqualified())
            val.ldata = int(nativeValue.address)
            if self.useDynamicType:  # needed for Gdb13393
                target_typeid, val.ldata = self.dynamic_type_and_address(
                    target_typeid, val.ldata)
            val.typeid = self.create_reference_typeid(target_typeid)
            #self.warn('CREATED REF: %s' % val)
            return val

        if code == gdb.TYPE_CODE_PTR:
            target_typeid = self.from_native_type(nativeType.target().unqualified())
            val.ldata = int(nativeValue)
            val.typeid = self.create_pointer_typeid(target_typeid)
            #self.warn('CREATED PTR 1: %s' % val)
            if nativeValue.address is not None:
                val.laddress = int(nativeValue.address)
            #self.warn('CREATED PTR 2: %s' % val)
            return val

        if nativeValue.address is not None:
            val.laddress = int(nativeValue.address)
        elif code == gdb.TYPE_CODE_STRUCT:
            try:
                val.ldata = nativeValue.bytes # GDB 15 only
            except AttributeError:
                val.ldata = self.nativeDataFromValueFallback(nativeValue, nativeValue.type.sizeof)

        val.typeid = self.from_native_type(nativeType)
        code = nativeType.code
        if code == gdb.TYPE_CODE_ENUM:
            val.ldisplay = str(nativeValue)
            intval = int(nativeValue)
            if val.ldisplay != intval:
                val.ldisplay += ' (%s)' % intval
        elif code == gdb.TYPE_CODE_COMPLEX:
            val.ldisplay = str(nativeValue)
        elif code == gdb.TYPE_CODE_BOOL:
            # FIXME: why?
            # Using ldata breaks StdVariant test, not setting lvalue breaks the Bitfield[s2] test.
            val.lvalue = int(nativeValue)
            val.ldata = None
        elif code == gdb.TYPE_CODE_INT:
            try:
                # extract int presentation from native value and remember it
                val.ldata = int(nativeValue)
            except Exception:
                # GDB only support converting integers of max. 64 bits to Python int as of now
                pass
        elif code == gdb.TYPE_CODE_TYPEDEF:
            targetType = nativeType.strip_typedefs().unqualified()
            if targetType.code in [gdb.TYPE_CODE_BOOL, gdb.TYPE_CODE_INT]:
                typeid = val.typeid
                val = self.fromNativeValue(nativeValue.cast(targetType))
                val.typeid = typeid
        #elif code == gdb.TYPE_CODE_ARRAY:
        #    val.type.ltarget = nativeValue[0].type.unqualified()
        val.size = nativeType.sizeof * 8
        return val

    def nativeDataFromValueFallback(self, nativeValue, size):
        chars = self.lookupNativeType('unsigned char')
        try:
            y = nativeValue.cast(chars.array(0, int(size - 1)))
            buf = bytearray(struct.pack('x' * size))
            for i in range(size):
                try:
                    buf[i] = int(y[i])
                except Exception:
                    pass
            return bytes(buf)
        except Exception:
            self.warn('VALUE EXTRACTION FAILED: VALUE: %s SIZE: %s' % (nativeValue, size))
        return None

    def ptrSize(self):
        result = gdb.lookup_type('void').pointer().sizeof
        self.ptrSize = lambda: result
        return result

    def from_native_type(self, nativeType):
        self.check(isinstance(nativeType, gdb.Type))

        #self.warn('FROM NATIVE TYPE: %s' % nativeType)
        nativeType = nativeType.unqualified()

        typeid_str = self.native_type_key(nativeType)
        known_typeid = self.typeid_from_typekey.get(typeid_str, None)
        if known_typeid is not None:
            return known_typeid

        code = nativeType.code

        if code == gdb.TYPE_CODE_PTR:
            #self.warn('PTR')
            target_typeid = self.from_native_type(nativeType.target().unqualified())
            typeid = self.create_pointer_typeid(target_typeid)

        elif code == gdb.TYPE_CODE_REF:
            #self.warn('REF')
            target_typeid = self.from_native_type(nativeType.target().unqualified())
            typeid = self.create_reference_typeid(target_typeid)

        elif hasattr(gdb, "TYPE_CODE_RVALUE_REF") and code == gdb.TYPE_CODE_RVALUE_REF:
            #self.warn('RVALUEREF')
            target_typeid = self.from_native_type(nativeType.target())
            typeid = self.create_rvalue_reference_typeid(target_typeid)

        elif code == gdb.TYPE_CODE_ARRAY:
            #self.warn('ARRAY')
            nativeTargetType = nativeType.target().unqualified()
            target_typeid = self.from_native_type(nativeTargetType)
            if nativeType.sizeof == 0:
                # QTCREATORBUG-23998, note that nativeType.name == None here,
                # whereas str(nativeType) returns sth like 'QObject [5]'
                count = self.arrayItemCountFromTypeName(str(nativeType), 1)
            else:
                count = nativeType.sizeof // nativeTargetType.sizeof
            typeid = self.create_array_typeid(target_typeid, count)

        elif code == gdb.TYPE_CODE_TYPEDEF:
            #self.warn('TYPEDEF')
            nativeTargetType = nativeType.unqualified()
            while nativeTargetType.code == gdb.TYPE_CODE_TYPEDEF:
                nativeTargetType = nativeTargetType.strip_typedefs().unqualified()
            target_typeid = self.from_native_type(nativeTargetType)
            typeid = self.create_typedefed_typeid(target_typeid, str(nativeType), typeid_str)

        elif code == gdb.TYPE_CODE_ERROR:
            self.warn('Type error: %s' % nativeType)
            typeid = 0 # the invalid id

        else:
            typeid = self.typeid_for_string(typeid_str)
            type_code = {
                #gdb.TYPE_CODE_TYPEDEF : TypeCode.Typedef, # Handled above.
                gdb.TYPE_CODE_METHOD: TypeCode.Function,
                gdb.TYPE_CODE_VOID: TypeCode.Void,
                gdb.TYPE_CODE_FUNC: TypeCode.Function,
                gdb.TYPE_CODE_METHODPTR: TypeCode.Function,
                gdb.TYPE_CODE_MEMBERPTR: TypeCode.Function,
                #gdb.TYPE_CODE_PTR : TypeCode.Pointer,  # Handled above.
                #gdb.TYPE_CODE_REF : TypeCode.Reference,  # Handled above.
                gdb.TYPE_CODE_BOOL: TypeCode.Integral,
                gdb.TYPE_CODE_CHAR: TypeCode.Integral,
                gdb.TYPE_CODE_INT: TypeCode.Integral,
                gdb.TYPE_CODE_FLT: TypeCode.Float,
                gdb.TYPE_CODE_ENUM: TypeCode.Enum,
                #gdb.TYPE_CODE_ARRAY : TypeCode.Array,
                gdb.TYPE_CODE_STRUCT: TypeCode.Struct,
                gdb.TYPE_CODE_UNION: TypeCode.Struct,
                gdb.TYPE_CODE_COMPLEX: TypeCode.Complex,
                gdb.TYPE_CODE_STRING: TypeCode.FortranString,
            }[code]
            self.type_name_cache[typeid] = str(nativeType)
            self.type_size_cache[typeid] = nativeType.sizeof
            self.type_code_cache[typeid] = type_code

            if type_code == TypeCode.Enum:
                self.type_enum_display_cache[typeid] = lambda intval, addr, form: \
                    self.nativeTypeEnumDisplay(nativeType, intval, form)

        if not self.nativeTypeIsUsable(nativeType):
            return typeid

        self.type_nativetype_cache[typeid] = nativeType

# FIXME: Field offset caching (or later extraction?) broken
#       if code == gdb.TYPE_CODE_STRUCT:
#           field_type_name = self.type_name_cache.get(typeid, '')
#           #self.warn("CACHING FIELDS OF %s '%s'" % (typeid, field_type_name))
#           try:
#               fields = nativeType.fields()
#               #self.warn("FOUND FIELDS %s" % fields)
#           except:
#               #self.warn("NO FIELDS IN %s '%s'" % (typeid, field_type_name))
#               fields = []
#           for nativeField in fields:
#               field_name = nativeField.name
#               if field_name.startswith('std::allocator'):
#                   continue
#               field_bitpos = nativeField.bitpos
#               field_typeid = self.typeid_for_string(str(nativeType))
#               field_size = nativeField.type.sizeof
#               #self.warn("CACHING '%s' OF %s AT BITPOS %s SIZE %s" %
#               #    (field_name, typeid, field_bitpos, field_size))
#               self.type_fields_cache[(typeid, field_name)] = self.Field(
#                   name=field_name,
#                   typeid=field_typeid,
#                   bitpos=field_bitpos,
#                   bitsize=field_size * 8
#               )
#               pass


        #self.warn("FROM NATIVE TYPE: %s %s %s" % (typeid, id(nativeType), nativeType))
        self.typeid_from_typekey[str(nativeType)] = typeid

        return typeid

    def is_qobject_based(self, nativeType):
        if str(nativeType) == self.qtNamespace() + 'QObject':
            return True
        fields = nativeType.fields()
        if not fields:
            return None  # No info, can't drill deeper
        if not fields[0].is_base_class:
            return False
        return self.is_qobject_based(fields[0].type)

    def nativeTemplateParameter(self, typeid, index, nativeType):
        try:
            targ = nativeType.template_argument(index)
        except Exception:
            return None
        if isinstance(targ, gdb.Type):
            return self.Type(self, self.from_native_type(targ.unqualified()))
        if isinstance(targ, gdb.Value):
            return self.fromNativeValue(targ).value()
        raise RuntimeError('UNKNOWN TEMPLATE PARAMETER')

    def nativeTypeEnumDisplay(self, nativeType, intval, form):
        try:
            enumerators = []
            for field in nativeType.fields():
                # If we found an exact match, return it immediately
                if field.enumval == intval:
                    return field.name + ' (' + (form % intval) + ')'
                enumerators.append((field.name, field.enumval))

            # No match was found, try to return as flags
            enumerators.sort(key=lambda x: x[1])
            flags = []
            v = intval
            found = False
            for (name, value) in enumerators:
                if v & value != 0:
                    flags.append(name)
                    v = v & ~value
                    found = True
            if not found or v != 0:
                # Leftover value
                flags.append('unknown: %d' % v)
            return '(' + " | ".join(flags) + ') (' + (form % intval) + ')'
        except Exception:
            pass
        return form % intval

    def native_type_key(self, nativeType):
        if nativeType and (nativeType.code == gdb.TYPE_CODE_TYPEDEF):
            return '%s{%s}' % (nativeType, nativeType.strip_typedefs())
        name = str(nativeType)
        if not name:
            c = '0'
        elif name == 'union {...}':
            c = 'u'
        elif name.endswith('{...}'):
            c = 's'
        else:
            return name
        id_str = c + ''.join(['{%s:%s}' %
            (f.name, self.typeid_for_string(self.native_type_key(f.type)))
                for f in nativeType.fields()])
        #self.warn("NATIVE TYPE KEY: %s" % id_str)
        return id_str

    def nativeMember(self, nativeValue, nativeField):
        try:
            return nativeValue[nativeField]
        except Exception:
            # The cached type can be another compilation unit's copy of the
            # value's type. GDB finds an unnamed member only by bit position and
            # an equal type, and two copies of an anonymous union never compare
            # equal, so the member is taken from the value's own type.
            if nativeField.name or not hasattr(nativeField, 'bitpos'):
                raise
            ownType = nativeValue.type.strip_typedefs()
            if ownType.code == gdb.TYPE_CODE_REF:
                ownType = ownType.target().strip_typedefs()
            for ownField in ownType.fields():
                if (not ownField.name and not ownField.is_base_class
                        and getattr(ownField, 'bitpos', None) == nativeField.bitpos):
                    return nativeValue[ownField]
            raise

    def nativeListMembers(self, value, nativeType, include_base):
        nativeValue = value.nativeValue
        value_size = self.type_size(value.typeid)
        ldata = bytes(self.value_data(value, value_size))
        laddress = value.laddress

        anonNumber = 0

        fields = []
        #self.warn('LISTING FIELDS FOR %s' % nativeType)
        for nativeField in nativeType.fields():
            if not include_base and nativeField.is_base_class:
                continue

            field_name = nativeField.name
            # Something without a name.
            # Anonymous union? We need a dummy name to distinguish
            # multiple anonymous unions in the struct.
            # Since GDB commit b5b08fb4 anonymous structs get also reported
            # with a 'None' name.
            if not field_name:
                anonNumber += 1
                field_name = '#%s' % anonNumber
            #self.warn('FIELD: %s' % field_name)

            nativeFieldType = nativeField.type.unqualified()
            field_typeid = self.from_native_type(nativeFieldType)
            #self.warn('  TYPE: %s' % nativeFieldType)
            #self.warn('  TYPE KEY: %s' % self.native_type_key(nativeFieldType))

            if nativeValue is not None:
                try:
                    native_member = self.nativeMember(nativeValue, nativeField)
                except Exception:
                    self.warn('  COULD NOT ACCESS FIELD: %s' % nativeFieldType)
                    continue

                val = self.fromNativeValue(native_member)
                if nativeField.bitsize:
                    val.lvalue = None
                    val.ldata = int(native_member)
                    val.laddress = None
                    val.typeid = self.create_bitfield_typeid(field_typeid, nativeField.bitsize)
                val.isBaseClass = nativeField.is_base_class
                val.name = field_name
                fields.append(val)
                continue

            # hasattr(nativeField, 'bitpos') == False indicates a static field,
            # but if we have access to a nativeValue, so fromNativeField will
            # also succeed. We essentially skip only static members from
            # artificial values, like array members constructed from address.
            if not hasattr(nativeField, 'bitpos'):
                continue

            bitpos = nativeField.bitpos

            if hasattr(nativeField, 'bitsize') and nativeField.bitsize != 0:
                bitsize = nativeField.bitsize
            else:
                bitsize = 8 * nativeFieldType.sizeof

            field_typeid = self.from_native_type(nativeFieldType)
            is_bitfield = bitsize != nativeFieldType.sizeof * 8

            val = self.Value(self)
            val.name = field_name
            val.isBaseClass = nativeField.is_base_class

            if is_bitfield:
                val.typeid = self.create_bitfield_typeid(field_typeid, bitsize)
                val.ldata = self.value_extract_bits(value, bitpos, bitsize)
            else:
                val.typeid = field_typeid
                field_offset = bitpos // 8
                if laddress is not None:
                    val.laddress = laddress + field_offset
                field_size = (bitsize + 7) // 8
                val.ldata = ldata[field_offset:field_offset + field_size]

            #self.warn('GOT VAL %s FOR FIELD %s' % (val, nativeField))
            fields.append(val)

        return fields


    def nativeStructAlignment(self, nativeType):
        #DumperBase.warn("NATIVE ALIGN FOR %s" % nativeType.name)
        # Member pointers have no fields() to recurse into, and gdb's alignof
        # gives the size of a method pointer, not its ABI alignment.
        if nativeType.code in (gdb.TYPE_CODE_METHODPTR, gdb.TYPE_CODE_MEMBERPTR):
            return self.ptrSize()
        if nativeType.code not in (gdb.TYPE_CODE_STRUCT, gdb.TYPE_CODE_UNION):
            try:
                return nativeType.alignof or self.ptrSize()
            except Exception:
                return self.ptrSize()
        def handleItem(nativeFieldType, align):
            a = self.type_alignment(self.from_native_type(nativeFieldType))
            return a if a > align else align
        align = 1
        for f in nativeType.fields():
            align = handleItem(f.type, align)
        return align


    def enclosingClassName(self):
        # The qualified class name of the current frame's method, or None if
        # the frame is not inside a class method.
        try:
            frame = gdb.selected_frame()
        except Exception:
            return None
        func = frame.function()
        if func is None:
            return None
        base = func.name.split('(')[0]
        if '::' not in base:
            return None
        return base.rsplit('::', 1)[0]

    def handleStatics(self):
        # Present the enclosing class's static data members under a '[statics]'
        # node, mirroring the LLDB bridge. Only this one class is inspected per
        # stop, and member values are read only when the node is expanded, so
        # this stays cheap (unlike enumerating all static symbols).
        cls = self.enclosingClassName()
        if cls is None:
            return
        try:
            classType = gdb.lookup_type(cls)
            fields = classType.fields()
        except Exception:
            return
        # Static data members carry no 'bitpos'.
        fieldNames = [f.name for f in fields
                      if not hasattr(f, 'bitpos')
                      and not getattr(f, 'is_base_class', False) and f.name]
        if not fieldNames:
            return

        with TopLevelItem(self, 'local.[statics]'):
            self.putField('iname', 'local.[statics]')
            self.putField('name', '[statics]')
            self.putEmptyValue()
            self.putExpandable()
            if self.isExpanded():
                with Children(self):
                    for i, fieldName in enumerate(fieldNames):
                        try:
                            nativeValue = gdb.parse_and_eval(cls + '::' + fieldName)
                        except Exception:
                            continue
                        with SubItem(self, i):
                            self.putField('name', cls + '::' + fieldName)
                            self.putField('iname', self.currentIName)
                            self.putItem(self.fromNativeValue(nativeValue))

    def listLocals(self, partialVar):
        frame = gdb.selected_frame()

        try:
            block = frame.block()
            #self.warn('BLOCK: %s ' % block)
        except RuntimeError as error:
            #self.warn('BLOCK IN FRAME NOT ACCESSIBLE: %s' % error)
            return []
        except Exception:
            self.warn('BLOCK NOT ACCESSIBLE FOR UNKNOWN REASONS')
            return []

        items = []
        seenNames = set()
        while True:
            if block is None:
                self.warn("UNEXPECTED 'None' BLOCK")
                break
            for symbol in block:

                # Filter out labels etc.
                if symbol.is_variable or symbol.is_argument:
                    name = symbol.print_name

                    if name in ('__in_chrg', '__PRETTY_FUNCTION__'):
                        continue

                    if partialVar is not None and partialVar != name:
                        continue

                    # A local of this name was already taken from an inner
                    # block. gcc lists a constructor's locals in several blocks
                    # of the chain, the outer copies being optimized out; skip
                    # those. Genuinely shadowed variables in outer scopes stay
                    # readable and are still shown.
                    if name in seenNames:
                        try:
                            probe = frame.read_var(name, block)
                        except Exception:
                            probe = None
                        if probe is None or probe.is_optimized_out:
                            continue
                    seenNames.add(name)

                    #self.warn('SYMBOL %s  (%s, %s)): ' % (symbol, name, symbol.name))
                    if self.passExceptions and not self.isTesting:
                        nativeValue = frame.read_var(name, block)
                        value = self.fromFrameValue(nativeValue)
                        value.name = name
                        #self.warn('READ 0: %s' % value.stringify())
                        items.append(value)
                        continue

                    try:
                        # Same as above, but for production.
                        nativeValue = frame.read_var(name, block)
                        value = self.fromFrameValue(nativeValue)
                        value.name = name
                        #self.warn('READ 1: %s' % value.stringify())
                        items.append(value)
                        continue
                    except Exception:
                        pass

                    try:
                        #self.warn('READ 2: %s' % item.value)
                        value = self.fromFrameValue(frame.read_var(name))
                        value.name = name
                        items.append(value)
                        continue
                    except Exception:
                        # RuntimeError: happens for
                        #     void foo() { std::string s; std::wstring w; }
                        # ValueError: happens for (as of 2010/11/4)
                        #     a local struct as found e.g. in
                        #     gcc sources in gcc.c, int execute()
                        pass

                    try:
                        #self.warn('READ 3: %s %s' % (name, item.value))
                        #self.warn('ITEM 3: %s' % item.value)
                        value = self.fromFrameValue(gdb.parse_and_eval(name))
                        value.name = name
                        items.append(value)
                    except Exception:
                        # Can happen in inlined code (see last line of
                        # RowPainter::paintChars(): 'RuntimeError:
                        # No symbol '__val' in current context.\n'
                        pass

            # The outermost block in a function has the function member
            # FIXME: check whether this is guaranteed.
            if block.function is not None:
                break

            block = block.superblock

        if self.allScopes:
            self.listLocalsInAllScopes(frame, partialVar, items)

        return items

    # qmltocpp names C++ variables after bytecode registers. With debug line
    # directives, the generated source has comment lines before the code of
    # each such function, one per label in it:
    #     // qml-names @<label> <jsname>=<cppname> ...
    # They name the variable that holds the value from that label on, an
    # empty one if the JavaScript variable is still undefined there.
    qmlRegisterPattern = re.compile(r'^r\d+(_\w*)?$')
    # A string or character literal, or an identifier that is not a member.
    qmlIdentifierPattern = re.compile(
        r'("(?:\\.|[^"\\])*"|\'(?:\\.|[^\'\\])*\')'
        r'|(?<![\w$])(?<!->)(?:(?<=\.\.)|(?<!\.))([A-Za-z_$][\w$]*)')
    qmlNamesPrefix = '// qml-names @'

    def qmlNamesTable(self, function):
        symtab = function.symtab
        if symtab is None or not function.line:
            return None
        path = symtab.fullname()
        try:
            mtime = os.path.getmtime(path)
            if mtime > os.path.getmtime(symtab.objfile.filename):
                return None
        except Exception:
            return None
        cache = self.__dict__.setdefault('qmlNamesCache', {})
        key = (path, function.line)
        cached = cache.get(key)
        if cached is not None and cached[0] == mtime:
            return cached[1]
        table = None
        for line in self.qmlGeneratedSource(path, mtime)[function.line:]:
            line = line.strip()
            if line.startswith(self.qmlNamesPrefix):
                fields = line[len(self.qmlNamesPrefix):].split()
                if fields:
                    if table is None:
                        table = {}
                    table[fields[0]] = dict(field.split('=', 1)
                                            for field in fields[1:] if '=' in field)
            elif line.startswith('#') or line.startswith('/') or line == '}':
                break
        cache[key] = (mtime, table)
        return table

    def qmlGeneratedSource(self, path, mtime):
        cache = self.__dict__.setdefault('qmlGeneratedSourceCache', {})
        cached = cache.get(path)
        if cached is not None and cached[0] == mtime:
            return cached[1]
        try:
            with open(path, encoding='utf-8', errors='replace') as source:
                lines = source.read().split('\n')
        except Exception:
            lines = []
        cache[path] = (mtime, lines)
        return lines

    def qmlNamesLabels(self, block, table, symtab):
        cache = self.__dict__.setdefault('qmlNamesLabelCache', {})
        key = (block.function.symtab.fullname(), block.start)
        labels = cache.get(key)
        if labels is not None:
            return labels
        # Python cannot list the nested blocks of a block, so find them by pc,
        # in the generated file and in the QML file its line directives name.
        found = {}
        seen = set()
        symtabs = [block.function.symtab]
        if symtab is not None and symtab.fullname() != symtabs[0].fullname():
            symtabs.append(symtab)
        for entry in (entry for symtab in symtabs for entry in symtab.linetable()):
            if not block.start <= entry.pc < block.end:
                continue
            inner = gdb.block_for_pc(entry.pc)
            while inner is not None and (inner.start, inner.end) not in seen:
                seen.add((inner.start, inner.end))
                for symbol in inner:
                    if symbol.addr_class == gdb.SYMBOL_LOC_LABEL and symbol.name in table:
                        found[symbol.name] = int(symbol.value())
                if inner.function is not None:
                    break
                inner = inner.superblock
        order = {name: index for index, name in enumerate(table)}
        labels = sorted(((address, name) for name, address in found.items()),
                        key=lambda label: (label[0], order[label[1]]))
        cache[key] = labels
        return labels

    def qmlFunctionBlock(self, frame):
        try:
            block = frame.block()
        except Exception:
            return None
        while block is not None and block.function is None:
            block = block.superblock
        return block

    def qmlLabelAtFrame(self, frame, block, table):
        pc = frame.pc()
        newer = frame.newer()
        if newer is not None and newer.type() == gdb.NORMAL_FRAME:
            pc -= 1  # The return address can be the start of the next statement.
        current = None
        for address, name in self.qmlNamesLabels(block, table, frame.find_sal().symtab):
            if address > pc:
                break
            current = name
        return current

    def qmlNamesAtFrame(self, frame):
        block = self.qmlFunctionBlock(frame)
        if block is None:
            return None
        table = self.qmlNamesTable(block.function)
        if table is None:
            return None
        if not self.qmlNamesLabels(block, table, frame.find_sal().symtab):
            return None  # The labels are optimized out, keep the C++ names.
        current = self.qmlLabelAtFrame(frame, block, table)
        if current is None and table:
            current = next(iter(table))  # The prologue, nothing is defined yet.
        return dict(table.get(current, {}))

    def qmlGeneratedLocation(self, frame, sal):
        # The generated code of the QML statement a qmltocpp function is at,
        # found by the label that starts it.
        if sal is None or sal.symtab is None:
            return None
        block = self.qmlFunctionBlock(frame)
        if block is None or block.function.symtab is None:
            return None
        function = block.function
        path = function.symtab.fullname()
        if path is None or path == sal.symtab.fullname():
            return None
        table = self.qmlNamesTable(function)
        if table is None:
            return None
        line = function.line
        label = self.qmlLabelAtFrame(frame, block, table)
        if label is not None:
            anchor = label + ': QUL_DECL_UNUSED;'
            lines = self.qmlGeneratedSource(path, os.path.getmtime(path))
            for index in range(function.line, len(lines)):
                if lines[index].strip() == anchor:
                    line = index + 1
                    break
        return path.replace('\\', '/'), line

    def applyQmlNames(self, variables, qmlNames, partialName):
        if not qmlNames:
            return variables
        jsNameOf = {cppName: jsName for jsName, cppName in qmlNames.items() if cppName}
        result = []
        for value in variables:
            if value.name in jsNameOf:
                value.name = jsNameOf[value.name]
                result.append(value)
            elif not self.qmlRegisterPattern.match(value.name):
                result.append(value)
        return result

    # The 'this' of the generated function is a functor. The QML object whose
    # properties the JavaScript sees is 'self', a parameter of the function or
    # the only member of the functor, so show that one instead. Works on the
    # C++ names. When the JavaScript declares 'self', 'this' stays and a
    # 'self' parameter gets another name so that the two do not collide.
    def liftQmlSelf(self, variables, qmlNames, partialName=''):
        if 'self' in qmlNames:
            if not partialName or partialName == 'rootObject':
                for value in variables:
                    if value.name == 'self':
                        value.name = 'rootObject'
            return variables
        if any(value.name == 'self' for value in variables):
            return [value for value in variables if value.name != 'this']
        result = []
        for value in variables:
            if value.name == 'this':
                try:
                    value = value['self']
                except Exception:
                    return variables
                value.name = 'self'
            result.append(value)
        return result

    def handleUndefinedQmlNames(self, qmlNames, partialName):
        for jsName, cppName in qmlNames.items():
            if cppName or (partialName and partialName != jsName):
                continue
            iname = 'local.' + jsName
            with TopLevelItem(self, iname):
                self.putField('iname', iname)
                self.putField('name', jsName)
                self.putType('var')
                self.putSpecialValue('undefined')
                self.putNumChild(0)

    def putUndefinedQmlWatch(self, exp, iname, isName):
        with TopLevelItem(self, iname):
            self.putField('iname', iname)
            self.putField('wname', self.hexencode(exp.strip()))
            self.putType(' ')
            self.putSpecialValue('undefined' if isName else 'notaccessible')
            self.putNumChild(0)

    # The bounds of a range a..b or a.(s).b are expressions of their own.
    def qmlExpressionParts(self, exp):
        split = self.splitRange(exp)
        if split is None:
            return [exp]
        template, s, a, b = split
        head = len(os.path.commonprefix([exp, template]))
        return [exp[:head], a, '.', s or '', '.', b, template[head + 2:]]

    def translatedQmlExpression(self, exp, qmlNames):
        return ''.join(self.qmlIdentifierPattern.sub(
            lambda m: m.group(1) or qmlNames.get(m.group(2)) or m.group(2), part)
            for part in self.qmlExpressionParts(exp))

    def handleWatches(self, args):
        qmlNames = getattr(self, 'currentQmlNames', None)
        for watcher in args.get('watchers', []):
            iname = watcher['iname']
            exp = self.hexdecode(watcher['exp'])
            if qmlNames:
                names = [name for part in self.qmlExpressionParts(exp)
                         for _, name in self.qmlIdentifierPattern.findall(part) if name]
                if any(qmlNames.get(name) == '' for name in names):
                    self.putUndefinedQmlWatch(exp, iname, exp.strip() in qmlNames)
                    continue
                self.handleWatch(exp, self.translatedQmlExpression(exp, qmlNames), iname)
            else:
                self.handleWatch(exp, exp, iname)

    # gdb only reports variables of the lexical blocks enclosing the current
    # program counter. When the user opts in, also collect variables from the
    # other blocks of the current function (e.g. an 'if' or 'for' body not yet
    # entered), so they show up in the Locals view. Their value is undefined
    # until execution reaches the declaration.
    def listLocalsInAllScopes(self, frame, partialVar, items):
        try:
            functionBlock = frame.block()
        except Exception:
            return
        while functionBlock is not None and functionBlock.function is None:
            functionBlock = functionBlock.superblock
        if functionBlock is None or functionBlock.function is None:
            return
        try:
            linetable = functionBlock.function.symtab.linetable()
        except Exception:
            return

        seenNames = set(value.name for value in items)
        handledBlocks = set()
        for entry in linetable:
            pc = entry.pc
            if pc < functionBlock.start or pc >= functionBlock.end:
                continue
            block = gdb.block_for_pc(pc)
            while block is not None:
                key = (block.start, block.end)
                if key not in handledBlocks:
                    handledBlocks.add(key)
                    for symbol in block:
                        if not (symbol.is_variable or symbol.is_argument):
                            continue
                        name = symbol.print_name
                        if name in ('__in_chrg', '__PRETTY_FUNCTION__'):
                            continue
                        if partialVar is not None and partialVar != name:
                            continue
                        if name in seenNames:
                            continue
                        try:
                            # symbol.value() works for variables of blocks that
                            # are not in the current scope, unlike read_var().
                            value = self.fromFrameValue(symbol.value(frame))
                            value.name = name
                            items.append(value)
                            seenNames.add(name)
                        except Exception:
                            pass
                if block.function is not None:
                    break
                block = block.superblock

    def reportToken(self, args):
        pass

    # Hack to avoid QDate* dumper timeouts with GDB 7.4 on 32 bit
    # due to misaligned %ebx in SSE calls (qstring.cpp:findChar)
    # This seems to be fixed in 7.9 (or earlier)
    def canCallLocale(self):
        return self.ptrSize() == 8

    def fetchVariables(self, args):
        start_time = time.perf_counter()
        self.resetStats()
        self.prepare(args)

        self.isBigEndian = gdb.execute('show endian', to_string=True).find('big endian') > 0
        self.packCode = '>' if self.isBigEndian else '<'
        self.byteorder = 'big' if self.isBigEndian else 'little'

        (ok, res) = self.tryFetchInterpreterVariables(args)
        if ok:
            self.reportResult(res, args)
            return

        self.put('data=[')

        partialVar = args.get('partialvar', '')
        isPartial = bool(partialVar)
        partialName = partialVar.split('.')[1].split('@')[0] if isPartial else None

        # Static data members of the enclosing class, so they are visible even
        # in a static method where there is no 'this'. QTCREATORBUG-14133.
        if not isPartial or partialName == '[statics]':
            try:
                self.handleStatics()
            except Exception:
                pass

        qmlNames = self.qmlNamesAtFrame(gdb.selected_frame())
        self.currentQmlNames = qmlNames
        if qmlNames and partialName in qmlNames:
            cppName = qmlNames[partialName]
            variables = self.listLocals(cppName) if cppName else []
        elif qmlNames and 'self' in qmlNames and partialName == 'rootObject':
            variables = self.listLocals('self')
        elif qmlNames is not None and partialName == 'self':
            variables = self.listLocals('self') + self.listLocals('this')
        else:
            variables = self.listLocals(partialName)
        if qmlNames is not None:
            variables = self.liftQmlSelf(variables, qmlNames, partialName)
            variables = self.applyQmlNames(variables, qmlNames, partialName)
        #self.warn('VARIABLES: %s' % variables)

        # A name the request reports as not initialized at this line is out of
        # scope however readable the debugger finds it.
        for value in variables:
            if value.name in self.uninitialized:
                value.lIsInScope = False

        # Take care of the return value of the last function call.
        if self.resultVarName:
            try:
                value = self.parseAndEvaluate(self.resultVarName)
                value.name = self.resultVarName
                value.iname = 'return.' + self.resultVarName
                variables.append(value)
            except Exception:
                # Don't bother. It's only supplementary information anyway.
                pass

        self.handleLocals(variables)
        if qmlNames is not None:
            self.handleUndefinedQmlNames(qmlNames, partialName)
        self.handleWatches(args)
        self.currentQmlNames = None

        self.put('],typeinfo=[')
        for name in self.typesToReport.keys():
            typeobj = self.typesToReport[name]
            # Happens e.g. for '(anonymous namespace)::InsertDefOperation'
            #if not typeobj is None:
            #    self.put('{name="%s",size="%s"}' % (self.hexencode(name), typeobj.sizeof))
        self.put(']')
        self.typesToReport = {}

        if self.forceQtNamespace:
            self.qtNamespaceToReport = self.qtNamespace()

        if self.qtNamespaceToReport:
            self.put(',qtnamespace="%s"' % self.qtNamespaceToReport)
            self.qtNamespaceToReport = None

        run_time = time.perf_counter() - start_time
        #self.warn("PTIME: %s" % run_time)
        self.put(',partial="%d"' % isPartial)
        self.put(',runtime="%s"' % run_time)
        self.put(',counts=%s' % self.counts)
        #self.put(',timings=%s' % self.timings)
        self.reportResult(''.join(self.output), args)

    def parseAndEvaluate(self, exp):
        val = self.nativeParseAndEvaluate(exp)
        return None if val is None else self.fromNativeValue(val)

    def nativeParseAndEvaluate(self, exp):
        # FIXME: This breaks symbol discovery
        if not self.allowInferiorCalls:
            return None
        #self.warn('EVALUATE "%s"' % exp)
        try:
            val = gdb.parse_and_eval(exp)
            return val
        except RuntimeError as error:
            if self.passExceptions:
                self.warn("Cannot evaluate '%s': %s" % (exp, error))
            return None

    def callHelper(self, rettype, value, function, args):
        # args is a tuple.
        arg = ''
        for i, a in enumerate(args):
            if i:
                arg += ','
            if (':' in a) and not ("'" in a):
                arg = "'%s'" % a
            else:
                arg += a

        #self.warn('CALL: %s -> %s(%s)' % (value, function, arg))
        type_name = value.type.name
        if type_name.find(':') >= 0:
            type_name = "'" + type_name + "'"
        # 'class' is needed, see http://sourceware.org/bugzilla/show_bug.cgi?id=11912
        #exp = '((class %s*)%s)->%s(%s)' % (type_name, value.laddress, function, arg)
        addr = value.address()
        if addr is None:
            addr = self.pokeValue(value)
        #self.warn('PTR: %s -> %s(%s)' % (value, function, addr))
        exp = '((%s*)0x%x)->%s(%s)' % (type_name, addr, function, arg)
        #self.warn('CALL: %s' % exp)
        if not self.allowInferiorCalls:
            return None

        result = gdb.parse_and_eval(exp)
        #self.warn('  -> %s' % result)
        res = self.fromNativeValue(result)
        if value.address() is None:
            self.releaseValue(addr)
        return res

    def makeExpression(self, value):
        typename = '::' + value.type.name
        #self.warn('  TYPE: %s' % typename)
        exp = '(*(%s*)(0x%x))' % (typename, value.address())
        #self.warn('  EXP: %s' % exp)
        return exp

    def makeStdString(init):
        # Works only for small allocators, but they are usually empty.
        gdb.execute('set $d=(std::string*)calloc(2, sizeof(std::string))')
        gdb.execute('call($d->basic_string("' + init +
                    '",*(std::allocator<char>*)(1+$d)))')
        value = gdb.parse_and_eval('$d').dereference()
        return value

    def pokeValue(self, value):
        # Allocates inferior memory and copies the contents of value.
        # Returns a pointer to the copy.
        # Avoid malloc symbol clash with QVector
        size = value.type.size()
        data = value.data()
        h = self.hexencode(data)
        #self.warn('DATA: %s' % h)
        string = ''.join('\\x' + h[2 * i:2 * i + 2] for i in range(size))
        exp = '(%s*)memcpy(calloc(1, %d), "%s", %d)' \
            % (value.type.name, size, string, size)
        #self.warn('EXP: %s' % exp)
        res = gdb.parse_and_eval(exp)
        #self.warn('RES: %s' % res)
        return int(res)

    def releaseValue(self, address):
        gdb.parse_and_eval('free(0x%x)' % address)

    def setValue(self, address, typename, value):
        cmd = 'set {%s}%s=%s' % (typename, address, value)
        gdb.execute(cmd)

    def setValues(self, address, typename, values):
        cmd = 'set {%s[%s]}%s={%s}' \
            % (typename, len(values), address, ','.join(map(str, values)))
        gdb.execute(cmd)

    def selectedInferior(self):
        try:
            # gdb.Inferior is new in gdb 7.2
            self.cachedInferior = gdb.selected_inferior()
        except Exception:
            # Pre gdb 7.4. Right now we don't have more than one inferior anyway.
            self.cachedInferior = gdb.inferiors()[0]

        # Memoize result.
        self.selectedInferior = lambda: self.cachedInferior
        return self.cachedInferior

    def readRawMemory(self, address, size):
        #self.warn('READ: %s FROM 0x%x' % (size, address))
        if address == 0 or size == 0:
            return bytes()
        res = self.selectedInferior().read_memory(address, size)
        return res

    def findStaticMetaObject(self, type):
        symbolName = type.name + '::staticMetaObject'
        symbol = gdb.lookup_global_symbol(symbolName, gdb.SYMBOL_VAR_DOMAIN)
        if not symbol:
            return 0
        try:
            # Older GDB ~7.4 don't have gdb.Symbol.value()
            return int(symbol.value().address)
        except Exception:
            pass

        address = gdb.parse_and_eval("&'%s'" % symbolName)
        return toInteger(address)

    def isArmArchitecture(self):
        return 'arm' in gdb.TARGET_CONFIG.lower()

    def isQnxTarget(self):
        return 'qnx' in gdb.TARGET_CONFIG.lower()

    def isWindowsTarget(self):
        # We get i686-w64-mingw32
        return 'mingw' in gdb.TARGET_CONFIG.lower()

    def isMsvcTarget(self):
        return False

    def prettySymbolByAddress(self, address):
        try:
            return str(gdb.parse_and_eval('(void(*))0x%x' % address))
        except Exception:
            return '0x%x' % address

    def qtVersionString(self):
        try:
            return str(gdb.lookup_symbol('qVersion')[0].value()())
        except Exception:
            pass
        try:
            ns = self.qtNamespace()
            return str(gdb.parse_and_eval("((const char*(*)())'%sqVersion')()" % ns))
        except Exception:
            pass
        return None

    def extractQtVersion(self):
        try:
            # Only available with Qt 5.3+
            return int(str(gdb.parse_and_eval('((void**)&qtHookData)[2]')), 16)
        except Exception:
            pass

        try:
            version = self.qtVersionString()
            (major, minor, patch) = version[version.find('"') + 1:version.rfind('"')].split('.')
            qtversion = 0x10000 * int(major) + 0x100 * int(minor) + int(patch)
            self.qtVersion = lambda: qtversion
            return qtversion
        except Exception:
            # Use fallback until we have a better answer.
            return None


    def breakOnMain(self, args):
        # A name the caller gives is used as it is. Otherwise: a Qt application
        # built with MinGW enters through qMain(), Qt's entry point renames
        # main() to that. Without an executable there is nothing to inspect,
        # so the caller's guess stands.
        name = args.get('name', '')
        known = name != '' or gdb.current_progspace().filename is not None
        if name == '':
            name = args.get('fallback', 'main')
            if known:
                try:
                    gdb.parse_and_eval('&qMain')
                    name = 'qMain'
                except gdb.error:
                    name = 'main'
        if args.get('tbreak', 0):
            gdb.execute('tbreak ' + name)
        self.reportResult('name="%s"' % (name if known else ''), args)

    def createSpecialBreakpoints(self, args):
        self.specialBreakpoints = []

        def newSpecial(spec):
            # GDB < 8.1 does not have the 'qualified' parameter here,
            # GDB >= 8.1 applies some generous pattern matching, hitting
            # e.g. also Foo::abort() when asking for '::abort'
            class Pre81SpecialBreakpoint(gdb.Breakpoint):
                def __init__(self, spec):
                    super(Pre81SpecialBreakpoint, self).__init__(spec,
                                                                 gdb.BP_BREAKPOINT, internal=True)
                    self.spec = spec

                def stop(self):
                    print("Breakpoint on '%s' hit." % self.spec)
                    return True

            class SpecialBreakpoint(gdb.Breakpoint):
                def __init__(self, spec):
                    super(SpecialBreakpoint, self).__init__(spec,
                                                            gdb.BP_BREAKPOINT,
                                                            internal=True,
                                                            qualified=True)
                    self.spec = spec

                def stop(self):
                    print("Breakpoint on '%s' hit." % self.spec)
                    return True

            try:
                return SpecialBreakpoint(spec)
            except Exception:
                return Pre81SpecialBreakpoint(spec)

        # FIXME: ns is accessed too early. gdb.Breakpoint() has no
        # 'rbreak' replacement, and breakpoints created with
        # 'gdb.execute('rbreak...') cannot be made invisible.
        # So let's ignore the existing of namespaced builds for this
        # fringe feature here for now.
        ns = self.qtNamespace()
        if args.get('breakonabort', 0):
            self.specialBreakpoints.append(newSpecial('abort'))

        if args.get('breakonwarning', 0):
            self.specialBreakpoints.append(newSpecial(ns + 'qWarning'))
            self.specialBreakpoints.append(newSpecial(ns + 'QMessageLogger::warning'))

        if args.get('breakonfatal', 0):
            self.specialBreakpoints.append(newSpecial(ns + 'qFatal'))
            self.specialBreakpoints.append(newSpecial(ns + 'QMessageLogger::fatal'))

        # ASan calls its hook when it detects an error, UBSan after printing a report.
        if args.get('breakonsanitizer', 0):
            self.specialBreakpoints.append(newSpecial('__asan_on_error'))
            self.specialBreakpoints.append(newSpecial('__ubsan_on_report'))

    def rememberReportedBreakpointHit(self, event):
        if not isinstance(event, gdb.BreakpointEvent):
            return
        thread = gdb.selected_thread()
        if thread is not None:
            self.reportedBreakpointHits[thread.global_num] = int(gdb.newest_frame().pc())

    @staticmethod
    def isBreakpointTrap(siginfo):
        # SIGTRAP from an int3 (SI_KERNEL), or a software or hardware
        # breakpoint (TRAP_BRKPT, TRAP_HWBKPT).
        return int(siginfo['si_signo']) == 5 and int(siginfo['si_code']) in (0x80, 1, 4)

    # gdb reports the breakpoint hits of several threads one stop at a time,
    # and holds the others back for the stops that follow. A thread with a hit
    # held back sits at the breakpoint with a breakpoint trap as the signal it
    # stopped for. So does a thread whose hit was reported and that did not run
    # since, which is why the reported ones are remembered. A thread that runs
    # into the same breakpoint again unseen is taken for a reported one.
    def fetchThreadStops(self, args):
        addresses = {}
        for bp in gdb.breakpoints():
            if not bp.enabled or bp.type != gdb.BP_BREAKPOINT:
                continue
            # gdb decides about these only when it gets to the hit, and
            # resumes the thread silently if it does not count.
            if bp.condition or bp.ignore_count > 0 or bp.thread is not None:
                continue
            for location in getattr(bp, 'locations', []):
                if location.enabled and location.address is not None:
                    addresses[int(location.address)] = bp.number
        result = 'threads=['
        selectedThread = gdb.selected_thread()
        try:
            selectedFrame = gdb.selected_frame()
        except gdb.error:
            selectedFrame = None
        try:
            for thread in self.selectedInferior().threads():
                if not thread.is_stopped():
                    continue
                thread.switch()
                pc = int(gdb.newest_frame().pc())
                number = thread.global_num
                reportedAt = self.reportedBreakpointHits.get(number)
                if reportedAt is not None and reportedAt != pc:
                    del self.reportedBreakpointHits[number]
                    reportedAt = None
                if pc not in addresses:
                    continue
                try:
                    trapped = self.isBreakpointTrap(gdb.parse_and_eval('$_siginfo'))
                except gdb.error:
                    trapped = False
                if not trapped:
                    self.reportedBreakpointHits.pop(number, None)
                    continue
                if reportedAt is not None:
                    continue
                result += '{id="%d",stop-reason="breakpoint",stop-breakpoint="%d",' \
                          'stop-pending="1"},' % (number, addresses[pc])
        finally:
            if selectedThread is not None and selectedThread.is_valid():
                selectedThread.switch()
                if selectedFrame is not None and selectedFrame.is_valid():
                    selectedFrame.select()
        self.reportResult(result + ']', args)

    def threadnames(self, maximalStackDepth):
        # Linux, Mac and QNX mirror the objectName() to the underlying threads,
        # so we get the names already as part of the -thread-info output.
        # On Windows Qt uses SetThreadDescription(), which gdb does not read.
        if not self.isWindowsTarget():
            return '[]'
        starts = (self.qtNamespace() + 'QThreadPrivate::start',
                  '_ZN14QThreadPrivate5startEPv@4')
        out = []
        oldthread = gdb.selected_thread()
        oldframe = gdb.selected_frame()
        for thread in self.selectedInferior().threads():
            try:
                thread.switch()
                frame = gdb.newest_frame()
                for _ in range(maximalStackDepth if maximalStackDepth > 0 else 10000):
                    if frame is None:
                        break
                    if frame.name() in starts:
                        name = self.qobjectName(int(frame.read_var('arg')))
                        if name:
                            out.append('{id="%d",value="%s",valueencoded="utf16"}'
                                       % (thread.global_num, name))
                        break
                    frame = frame.older()
            except Exception:
                pass
        oldthread.switch()
        oldframe.select()
        return '[' + ','.join(out) + ']'

    def importPlainDumper(self, printer):
        name = printer.name.replace('::', '__')
        self.qqDumpers[name] = PlainDumper(printer)
        self.qqFormats[name] = ''

    def importPlainDumpersForObj(self, obj):
        for printers in obj.pretty_printers + gdb.pretty_printers:
            if hasattr(printers, "subprinters"):
                for printer in printers.subprinters:
                    self.importPlainDumper(printer)
            else:
                self.warn("Failed to load printer '{}': loading printers without "
                          "the subprinters attribute not supported.".format(printers.name))

    def importPlainDumpers(self):
        for obj in gdb.objfiles():
            self.importPlainDumpersForObj(obj)

    def findSymbol(self, symbolName):
        try:
            return int(gdb.parse_and_eval("(size_t)&'%s'" % symbolName))
        except Exception:
            return 0

    def symbolAddress(self, symbolName):
        res = self.findSymbol(symbolName)
        return res

    def handleNewObjectFile(self, objfile):
        name = objfile.filename
        if self.isWindowsTarget():
            qtCoreMatch = re.match(r'.*Qt[56]?Core[^/.]*d?\.dll', name)
        else:
            qtCoreMatch = re.match(r'.*/libQt[56]?Core[^/.]*\.so', name)

        if qtCoreMatch is not None:
            self.addDebugLibs(objfile)
            self.handleQtCoreLoaded(objfile)

        if self.usePlainDumpers:
            self.importPlainDumpersForObj(objfile)

    def addDebugLibs(self, objfile):
        # The directory where separate debug symbols are searched for
        # is "/usr/lib/debug".
        try:
            cooked = gdb.execute('show debug-file-directory', to_string=True)
            clean = cooked.split('"')[1]
            newdir = '/'.join(objfile.filename.split('/')[:-1])
            gdb.execute('set debug-file-directory %s:%s' % (clean, newdir))
        except Exception:
            pass

    def handleQtCoreLoaded(self, objfile):
        self.qtLoaded = True
        # FIXME: Namespace auto-detection. Is it worth the price?
        #       fd, tmppath = tempfile.mkstemp()
        #       os.close(fd)
        #       cmd = 'maint print msymbols -objfile "%s" -- %s' % (objfile.filename, tmppath)
        #       symbols = gdb.execute(cmd, to_string=True)
        #       ns = ''
        #       with open(tmppath) as f:
        #           ns1re = re.compile(r'_ZN?(\d*)(\w*)L17msgHandlerGrabbedE? ')
        #           ns2re = re.compile(r'_ZN?(\d*)(\w*)L17currentThreadDataE? ')
        #           for line in f:
        #               if 'msgHandlerGrabbed ' in line:
        #                   # [11] b 0x7ffff683c000 _ZN4MynsL17msgHandlerGrabbedE
        #                   # section .tbss Myns::msgHandlerGrabbed  qlogging.cpp
        #                   ns = ns1re.split(line)[2]
        #                   if len(ns):
        #                       ns += '::'
        #                   break
        #               if 'currentThreadData ' in line:
        #                   # [ 0] b 0x7ffff67d3000 _ZN2UUL17currentThreadDataE
        #                   # section .tbss  UU::currentThreadData qthread_unix.cpp\\n
        #                   ns = ns2re.split(line)[2]
        #                   if len(ns):
        #                       ns += '::'
        #                   break
        #       os.remove(tmppath)

    def fetchInternalFunctions(self):
        ns = self.qtNamespace()
        lenns = len(ns)
        strns = ('%d%s' % (lenns - 2, ns[:lenns - 2])) if lenns else ''
        if lenns:
            sym = '_ZN%s7QObject11customEventEPNS_6QEventE' % strns
        else:
            sym = '_ZN7QObject11customEventEP6QEvent'
        self.qtCustomEventFunc = self.findSymbol(sym)

        sym += '@plt'
        self.qtCustomEventPltFunc = self.findSymbol(sym)

        sym = '_ZNK%s7QObject8propertyEPKc' % strns
        if not self.isWindowsTarget(): # prevent calling the property function on windows
            self.qtPropertyFunc = self.findSymbol(sym)

        self.fetchInternalFunctions = lambda: None

    def assignValue(self, args):
        type_name = self.hexdecode(args['type'])
        expr = self.hexdecode(args['expr'])
        qmlNames = self.qmlNamesAtFrame(gdb.selected_frame())
        if qmlNames:
            expr = self.translatedQmlExpression(expr, qmlNames)
        value = self.hexdecode(args['value'])
        simpleType = int(args['simpleType'])
        ns = self.qtNamespace()
        if type_name.startswith(ns):
            type_name = type_name[len(ns):]
        type_name = type_name.replace('::', '__')
        pos = type_name.find('<')
        if pos != -1:
            type_name = type_name[0:pos]
        if type_name in self.qqEditable and not simpleType:
            #self.qqEditable[type_name](self, expr, value)
            expr = self.parseAndEvaluate(expr)
            self.qqEditable[type_name](self, expr, value)
        else:
            cmd = 'set variable (%s)=%s' % (expr, value)
            gdb.execute(cmd)

    def appendSolibSearchPath(self, args):
        new = list(map(self.hexdecode, args['path']))
        old = [gdb.parameter('solib-search-path')]
        joined = os.pathsep.join([item for item in old + new if item != ''])
        gdb.execute('set solib-search-path %s' % joined)

    def watchPoint(self, args):
        self.reportToken(args)
        ns = self.qtNamespace()
        lenns = len(ns)
        strns = ('%d%s' % (lenns - 2, ns[:lenns - 2])) if lenns else ''
        # The overload taking two ints is inline, so the one taking a QPoint
        # is called, with the point in memory of the inferior's own.
        point = 'NS_6QPointE' if lenns else '6QPoint'
        sym = '_ZN%s12QApplication8widgetAtERK%s' % (strns, point)
        p = 0
        buf = self.parseAndEvaluateAllowingCalls('((void *(*)(unsigned long)) malloc)(8)')
        b = 0 if buf is None else buf.pointer()
        if b:
            try:
                gdb.parse_and_eval('*(int *) 0x%x = %d' % (b, int(args['x'])))
                gdb.parse_and_eval('*(int *) 0x%x = %d' % (b + 4, int(args['y'])))
                res = self.parseAndEvaluateAllowingCalls(
                    '((void *(*)(void *)) %s)((void *) 0x%x)' % (sym, b))
                p = 0 if res is None else res.pointer()
            except RuntimeError as error:
                self.warn('Cannot pass the point: %s' % error)
            self.parseAndEvaluateAllowingCalls('((void (*)(void *)) free)((void *) 0x%x)' % b)
        n = ("'%sQWidget'" % ns) if lenns else 'QWidget'
        self.reportResult('selected="0x%x",expr="(%s*)0x%x"' % (p, n, p), args)

    def nativeValueDereferencePointer(self, value):
        # This is actually pretty expensive, up to 100ms.
        deref = value.nativeValue.dereference()
        if self.useDynamicType:
            deref = deref.cast(deref.dynamic_type)
        return self.fromNativeValue(deref)

    def nativeValueDereferenceReference(self, value):
        nativeValue = value.nativeValue
        return self.fromNativeValue(nativeValue.cast(nativeValue.type.target()))

    def nativeTypeIsUsable(self, nativeType):
        if nativeType.code not in (gdb.TYPE_CODE_STRUCT, gdb.TYPE_CODE_UNION):
            return True
        return nativeType.sizeof != 0

    def nativeDynamicType(self, address, base_typeid):
        # Needed for Gdb13393 test.
        nativeType = self.type_nativetype_cache.get(base_typeid, None)
        if nativeType is None:
            return base_typeid
        nativeTypePointer = nativeType.pointer()
        nativeValue = gdb.Value(address).cast(nativeTypePointer).dereference()
        return self.from_native_type(nativeValue.dynamic_type)

    def dynamic_type_and_address(self, base_typeid, address, use_cache=True):
        dynamic_typeid = self.dynamic_typeid_at_address(base_typeid, address, use_cache)
        if dynamic_typeid == base_typeid:
            return base_typeid, address
        # The complete object sits at the vtable's offset-to-top (Itanium C++ ABI)
        # from a base subobject that is not at offset 0 (multiple inheritance).
        # Leave the address alone if that looks implausible.
        try:
            ps = self.ptrSize()
            inferior = gdb.selected_inferior()
            vptr = int.from_bytes(inferior.read_memory(address, ps).tobytes(), self.byteorder)
            raw = inferior.read_memory(vptr - 2 * ps, ps).tobytes()
            offsetToTop = int.from_bytes(raw, self.byteorder, signed=True)
            dynamicSize = self.type_size(dynamic_typeid)
            baseSize = self.type_size(base_typeid)
            if -(1 << 20) < offsetToTop <= 0 and dynamicSize + offsetToTop >= baseSize:
                return dynamic_typeid, address + offsetToTop
        except Exception:
            pass
        return dynamic_typeid, address

    def enumExpression(self, enumType, enumValue):
        return self.qtNamespace() + 'Qt::' + enumValue

    def lookupNativeType(self, type_name):
        typeobj = None

        if type_name == 'void':
            typeobj = gdb.lookup_type(type_name)
            self.typesToReport[type_name] = typeobj
            return typeobj

        #try:
        #    typeobj = gdb.parse_and_eval('{%s}&main' % type_name).typeobj
        #    if not typeobj is None:
        #        self.typesToReport[type_name] = typeobj
        #        return typeobj
        #except:
        #    pass

        # See http://sourceware.org/bugzilla/show_bug.cgi?id=13269
        # gcc produces '{anonymous}', gdb '(anonymous namespace)'
        # '<unnamed>' has been seen too. The only thing gdb
        # understands when reading things back is '(anonymous namespace)'
        if type_name.find('{anonymous}') != -1:
            ts = type_name
            ts = ts.replace('{anonymous}', '(anonymous namespace)')
            typeobj = self.lookupNativeType(ts)
            if typeobj is not None:
                self.typesToReport[type_name] = typeobj
                return typeobj

        #self.warn(" RESULT FOR 7.2: '%s': %s" % (type_name, typeobj))

        # This part should only trigger for
        # gdb 7.1 for types with namespace separators.
        # And anonymous namespaces.

        ts = type_name
        while True:
            if ts.startswith('class '):
                ts = ts[6:]
            elif ts.startswith('struct '):
                ts = ts[7:]
            elif ts.startswith('const '):
                ts = ts[6:]
            elif ts.startswith('volatile '):
                ts = ts[9:]
            elif ts.startswith('enum '):
                ts = ts[5:]
            elif ts.endswith(' const'):
                ts = ts[:-6]
            elif ts.endswith(' volatile'):
                ts = ts[:-9]
            elif ts.endswith('*const'):
                ts = ts[:-5]
            elif ts.endswith('*volatile'):
                ts = ts[:-8]
            else:
                break

        if ts.endswith('*'):
            typeobj = self.lookupNativeType(ts[0:-1])
            if typeobj is not None:
                typeobj = typeobj.pointer()
                self.typesToReport[type_name] = typeobj
                return typeobj

        try:
            #self.warn("LOOKING UP 1 '%s'" % ts)
            typeobj = gdb.lookup_type(ts)
        except RuntimeError as error:
            #self.warn("LOOKING UP '%s' FAILED" % ts)
            pass
            #self.warn("LOOKING UP 2 '%s' ERROR %s" % (ts, error))
            # See http://sourceware.org/bugzilla/show_bug.cgi?id=11912
            exp = "(class '%s'*)0" % ts
            try:
                typeobj = self.parse_and_eval(exp).type.target()
                #self.warn("LOOKING UP 3 '%s'" % typeobj)
            except Exception:
                # Can throw 'RuntimeError: No type named class Foo.'
                pass

        if typeobj is not None:
            #self.warn('CACHING: %s' % typeobj)
            self.typesToReport[type_name] = typeobj

        # This could still be None as gdb.lookup_type('char[3]') generates
        # 'RuntimeError: No type named char[3]'
        #self.typesToReport[type_name] = typeobj
        return typeobj

    def doContinue(self):
        gdb.execute('continue')

    def fetchStack(self, args):

        def fromNativePath(string):
            return string.replace('\\', '/')

        extraQml = int(args.get('extraqml', '0'))
        limit = int(args['limit'])
        if limit <= 0:
            limit = 10000

        self.prepare(args)
        self.output = []

        self.output = []
        self.put('stack={frames=[')
        i = 0
        if extraQml:
            frame = gdb.newest_frame()
            ns = self.qtNamespace()
            needle = self.qtNamespace() + 'QV4::ExecutionEngine'
            pats = [
                    '{0}qt_v4StackTraceForEngine((void*)0x{1:x})',
                    '{0}qt_v4StackTrace((({0}QV4::ExecutionEngine *)0x{1:x})->currentContext())',
                    '{0}qt_v4StackTrace((({0}QV4::ExecutionEngine *)0x{1:x})->currentContext)',
                   ]
            done = False
            while i < limit and frame and not done:
                block = None
                try:
                    block = frame.block()
                except Exception:
                    pass
                if block is not None:
                    for symbol in block:
                        if symbol.is_variable or symbol.is_argument:
                            value = symbol.value(frame)
                            typeobj = value.type
                            if typeobj.code == gdb.TYPE_CODE_PTR:
                                dereftype = typeobj.target().unqualified()
                                if dereftype.name == needle:
                                    addr = int(value)
                                    res = None
                                    oldElements = gdb.parameter('print elements')
                                    gdb.execute('set print elements unlimited')
                                    try:
                                        for pat in pats:
                                            try:
                                                expr = pat.format(ns, addr)
                                                res = str(gdb.parse_and_eval(expr))
                                                break
                                            except Exception:
                                                continue
                                    finally:
                                        gdb.execute('set print elements %s' % (
                                            'unlimited' if oldElements is None else oldElements))

                                    if res is None:
                                        done = True
                                        break

                                    pos = res.find('"stack=[')
                                    if pos != -1:
                                        res = res[pos + 8:-2]
                                        res = res.replace('\\\"', '\"')
                                        res = res.replace('func=', 'function=')
                                        self.put(res)
                                        done = True
                                        break
                frame = frame.older()
                i += 1

        # Pre-pass: find where the QML frames will be spliced and the
        # contiguous metacall machinery run leading down to it, so those
        # frames (e.g. qt_static_metacall, QMetaObject::metacall between a
        # C++ method and its QML caller) can be de-emphasized too.
        preSpliceMachineryPcs = set()
        if self.nativeMixed:
            scan = gdb.newest_frame()
            pending = []
            steps = 0
            while scan is not None and steps < limit:
                steps += 1
                scanName = scan.name() or ''
                if (scanName == 'qt_qmlDebugMessageAvailable'
                        or scanName.startswith('QV4::Moth::VME::')):
                    preSpliceMachineryPcs.update(pending)
                    break
                if self.isQmlCallMachineryFrame(scan):
                    pending.append(scan.pc())
                else:
                    pending = []  # only the run immediately above the splice
                scan = scan.older()

        frame = gdb.newest_frame()
        self.currentCallContext = None
        inMachineryBlock = False
        splicedQml = False
        while i < limit and frame:
            name = frame.name()
            functionName = '??' if name is None else name
            fileName = ''
            objfile = ''
            symtab = ''
            pc = frame.pc()
            sal = frame.find_sal()
            line = -1
            if sal:
                line = sal.line
                symtab = sal.symtab
                if symtab is not None:
                    objfile = fromNativePath(symtab.objfile.filename)
                    fullname = symtab.fullname()
                    if fullname is None:
                        fileName = ''
                    else:
                        fileName = fromNativePath(fullname)

            # Splice the QML frames into the C++ stack. At a QML breakpoint
            # this happens at the qt_qmlDebugMessageAvailable notification;
            # when stopped in a C++ method called from QML there is no such
            # frame, so splice at the QML interpreter frame instead, which
            # shows the QML caller chain. Do it once.
            if (self.nativeMixed and not splicedQml
                    and (functionName == 'qt_qmlDebugMessageAvailable'
                         or functionName.startswith('QV4::Moth::VME::'))):
                splicedQml = True
                inMachineryBlock = True
                interpreterStack = self.extractInterpreterStack()
                #print('EXTRACTED INTEPRETER STACK: %s' % interpreterStack)
                for interpreterFrame in interpreterStack.get('frames', []):
                    self.put(('frame={function="%s",file="%s",'
                              'line="%s",language="%s",context="%s"}')
                             % (interpreterFrame.get('function', ''),
                                interpreterFrame.get('file', ''),
                                interpreterFrame.get('line', 0),
                                interpreterFrame.get('language', ''),
                                interpreterFrame.get('context', 0)))

            # Mark debugger machinery frames. The frontend de-emphasizes
            # or collapses them. Two runs are marked: the metacall chain
            # between a C++ method and its QML caller (preSpliceMachineryPcs),
            # and the contiguous block at and below the QML splice point.
            extra = ''
            if pc in preSpliceMachineryPcs:
                extra = 'usable="0",machinery="1",'
            elif inMachineryBlock:
                if self.isInterpreterMachineryFrame(functionName):
                    extra = 'usable="0",machinery="1",'
                else:
                    inMachineryBlock = False

            try:
                generated = self.qmlGeneratedLocation(frame, sal)
            except Exception:
                generated = None
            if generated is not None:
                extra += 'generated={file="%s",line="%s"},' % generated

            self.put(('frame={level="%s",address="0x%x",function="%s",'
                      'file="%s",line="%s",module="%s",%slanguage="c"}') %
                     (i, pc, functionName, fileName, line, objfile, extra))

            try:
                # This may fail with something like
                # gdb.error: DW_FORM_addr_index used without .debug_addr section
                #[in module /data/dev/qt-6/qtbase/lib/libQt6Widgets.so.6]
                frame = frame.older()
            except Exception:
                break
            i += 1
        self.put(']}')
        self.reportResult(self.takeOutput(), args)

    def createResolvePendingBreakpointsHookBreakpoint(self, args):
        # The connector being open is not enough: the service object the request
        # goes to is created later, and announced by qt_qmlDebugObjectAvailable.
        if self.ensureInterpreterAvailabilityHook():
            self.pendingInterpreterBreakpoints.append(args)

    def setupNativeMixed(self, args):
        # See enableInterpreterService(): the hook the service is enabled from
        # has to be in place before the inferior compiles its QML, well before
        # a QML breakpoint could be the one asking for it.
        self.nativeMixed = 1
        self.ensureInterpreterAvailabilityHook()
        self.reportResult('', args)

    def ensureInterpreterMessageBreakpoint(self):
        # The interpreter signals events worth stopping for by calling
        # qt_qmlDebugMessageAvailable(). Make sure we break there.
        if self.interpreterMessageBreakpoint is None:
            try:
                self.interpreterMessageBreakpoint = InterpreterMessageBreakpoint()
            except Exception as error:
                self.warn('Cannot set interpreter message breakpoint: %s' % error)

    def resolveInterpreterBreakpointsAtStop(self):
        # What the engine-driven command below does, for a driver that owns the
        # resumption and thus does the resolving from its own stop handling.
        self.resolvePendingInterpreterBreakpoints()
        if not self.pendingInterpreterBreakpoints and self.objectAvailableBreakpoint is not None:
            hook = self.objectAvailableBreakpoint
            self.objectAvailableBreakpoint = None
            hook.delete()

    def resolveInterpreterBreakpoints(self, args):
        self.reportToken(args)
        self.resolveInterpreterBreakpointsAtStop()
        self.reportResult('pending="%d"' % len(self.pendingInterpreterBreakpoints), args)

    def stoppedAtInterpreterAvailabilityHook(self, event):
        hook = self.objectAvailableBreakpoint
        if hook is None:
            return False
        return any(bp is hook for bp in getattr(event, 'breakpoints', ()))

    def handleStopForInterpreter(self, event):
        # Performs the work for the interpreter breakpoint resolvers and
        # InterpreterMessageBreakpoint. This runs with the inferior fully
        # stopped, where inferior calls are safe, unlike in
        # gdb.Breakpoint.stop(). Answers 'stop' for a stop of the interpreter's
        # that is worth reporting, 'continue' for one that was machinery alone,
        # and None for a stop that is none of ours.
        if isinstance(event, gdb.BreakpointEvent):
            # Several of our breakpoints can sit on the same location, e.g.
            # one resolver per pending interpreter breakpoint. Run all
            # handlers.
            handled = False
            stayStopped = False
            for bp in event.breakpoints:
                handler = getattr(bp, 'interpreterEventHandler', None)
                if handler is None:
                    continue
                handled = True
                try:
                    if handler():
                        stayStopped = True
                except Exception as error:
                    # A failing handler must not leave the inferior stopped in
                    # machinery code; log and let the caller resume.
                    self.warn('Interpreter event handler failed: %s' % error)
            if handled:
                if stayStopped:
                    self.disarmInterpreterStep()
                    return 'stop'
                return 'continue'
        # A stop somewhere else, e.g. a finished native step or an ordinary
        # breakpoint. If interpreter stepping was armed, it lost the race.
        self.disarmInterpreterStep()
        return None

    def ensureInterpreterAvailabilityHook(self):
        if self.objectAvailableBreakpoint is None:
            try:
                self.objectAvailableBreakpoint = ObjectAvailableBreakpoint()
            except Exception as error:
                self.warn('Cannot set object availability breakpoint: %s' % error)
        return self.objectAvailableBreakpoint is not None

    def setupMachinerySkips(self):
        # Cross stepping pauses in qt_qmlDebugMessageAvailable() even
        # when no interpreter breakpoint was ever inserted.
        self.ensureInterpreterMessageBreakpoint()
        # Stepping from C++ should pass through the V4 dispatch and the
        # generic signal plumbing rather than stop at their entries;
        # while passing through, an armed interpreter step pauses at
        # the next JS statement. Session-wide, only set up in native
        # mixed sessions.
        if self.machinerySkipsDone:
            return
        self.machinerySkipsDone = True
        for pattern in ('^QV4::', '^QQml', '^QtPrivate::', '^doActivate',
                        '^QMetaObject::', '^qt_qmlDebug', '^debug_slowPath'):
            try:
                # to_string captures, and thus suppresses, gdb's
                # "Function ... will be skipped ..." console output; the
                # returned text is not needed.
                gdb.execute("skip -rfu %s" % pattern, to_string=True)
            except Exception as error:
                self.warn('Cannot set up machinery skip %s: %s' % (pattern, error))

    def nativeCallHookAvailable(self):
        # The hook only exists in a Qt that carries the qtdeclarative
        # change; without it QML-to-C++ step-in degrades to a step over.
        if self.nativeCallHookChecked:
            return self.nativeCallHookSymbol is not None
        self.nativeCallHookChecked = True
        try:
            self.nativeCallHookSymbol = \
                gdb.lookup_global_symbol('qt_v4AboutToCallNativeMethodHook')
        except Exception:
            self.nativeCallHookSymbol = None
        return self.nativeCallHookSymbol is not None

    def armNativeCallStepIn(self):
        # Make the interpreter call qt_v4AboutToCallNativeMethodHook()
        # right before a JS-to-C++ method dispatch, and break there.
        if not self.nativeCallHookAvailable():
            self.armQmlToCppStepIn()
            return
        if self.nativeCallHookBreakpoint is None:
            try:
                self.nativeCallHookBreakpoint = NativeMethodCallBreakpoint()
            except Exception as error:
                self.warn('Cannot set native call hook breakpoint: %s' % error)
                return
        self.setupMachinerySkips()
        try:
            gdb.execute('set variable qt_v4NativeCallHookEnabled = 1')
        except gdb.error as error:
            self.warn('Cannot arm native call hook: %s' % error)

    def disarmNativeCallStepIn(self):
        self.disarmQmlToCppStepIn()
        if not self.nativeCallHookAvailable():
            return
        try:
            gdb.execute('set variable qt_v4NativeCallHookEnabled = 0')
        except gdb.error:
            pass

    def handleNativeCallHook(self):
        # Stopped at qt_v4AboutToCallNativeMethodHook, right before a
        # JS-to-C++ method dispatch. We are leaving QML for C++, so take
        # back the racing interpreter step, then break in the method via
        # the receiver's generated qt_static_metacall and step into it.
        # Return True to stay stopped in the method.
        self.disarmNativeCallStepIn()
        self.disarmInterpreterStep()
        try:
            meta = gdb.newest_frame().read_var('receiverMeta')
            address = int(meta['d']['static_metacall'].cast(
                gdb.lookup_type('unsigned long')))
        except Exception as error:
            self.warn('Cannot resolve native method target: %s' % error)
            return True
        if address == 0:
            return True
        self.stepIntoStaticMetacall(address)
        return True

    def armQmlToCppStepIn(self):
        # A C++ method called from QML is reached through QV4::CallMethod,
        # where the interpreter hands over to the metacall trampolines. The
        # interpreter itself only ever offers the next JS statement, which is
        # the one after the call, so stepping in has to be caught there.
        self.disarmQmlToCppStepIn()
        try:
            bp = QmlToCppStepInBreakpoint()
        except Exception as error:
            self.warn('Cannot set QML to C++ step-in breakpoint: %s' % error)
            return
        if not bp.locations:
            bp.delete()
            return
        thread = gdb.selected_thread()
        if thread is not None:
            bp.thread = thread.global_num
        self.qmlToCppStepInBreakpoint = bp
        self.setupMachinerySkips()

    def disarmQmlToCppStepIn(self):
        bp = self.qmlToCppStepInBreakpoint
        if bp is None:
            return
        self.qmlToCppStepInBreakpoint = None
        try:
            bp.delete()
        except RuntimeError:
            pass

    def handleQmlToCppStepIn(self):
        # The hand-over carries the receiver's meta object, whose generated
        # static_metacall is the way into the method. Qt's own QML types are
        # called through here as well, and a step was not asked for those.
        # Return True to stay stopped in the method.
        try:
            address = int(gdb.parse_and_eval(
                '(unsigned long)object._m->d.static_metacall'))
        except Exception as error:
            self.warn('Cannot resolve native method target: %s' % error)
            return False
        if address == 0:
            return False
        module = os.path.basename(gdb.solib_name(address) or '')
        if module.startswith('Qt') or module.startswith('libQt'):
            return False
        self.disarmInterpreterStep()
        self.stepIntoStaticMetacall(address)
        return True

    def stepIntoStaticMetacall(self, address):
        # The descent below runs the inferior several times. Bracket it
        # so the engine ignores the intermediate run/stop cycles and only
        # surfaces the final landing reported after this returns.
        self.enterInternalStepping()
        try:
            gdb.Breakpoint('*0x%x' % address, internal=True, temporary=True)
            gdb.execute('continue')
            # Step out of the generated qt_static_metacall trampoline into
            # the actual method.
            for _ in range(32):
                gdb.execute('step')
                if 'qt_static_metacall' not in (gdb.newest_frame().name() or ''):
                    break
        finally:
            self.leaveInternalStepping()

    def enterInternalStepping(self):
        print('nativemixedstep={state="entered"}')

    def leaveInternalStepping(self):
        print('nativemixedstep={state="left"}')

    def doFinish(self):
        gdb.execute('finish')

    def doNext(self):
        gdb.execute('next')

    def atQmlCallMachineryFrame(self):
        frame = gdb.newest_frame()
        return frame is not None and self.isQmlCallMachineryFrame(frame)

    def isQmlCallMachineryFrame(self, frame):
        # A frame on the metacall path between a C++ method and the QML
        # interpreter: the generated qt_(static_)metacall trampolines, or
        # anything inside the Qt libraries (recognized by source path, or
        # by having no source at all in a release build).
        name = frame.name() or ''
        if 'qt_static_metacall' in name or 'qt_metacall' in name:
            return True
        sal = frame.find_sal()
        fileName = sal.symtab.fullname() if sal and sal.symtab else ''
        if not fileName:
            return True
        return '/qtbase/' in fileName or '/qtdeclarative/' in fileName

    def atNativeToQmlBoundary(self):
        # True if the current C++ frame was called straight from the QML
        # interpreter through the metacall machinery, with no intervening
        # user C++ frame. Stepping out then returns to the QML caller.
        frame = gdb.newest_frame()
        frame = frame.older() if frame else None
        limit = 24
        while frame is not None and limit > 0:
            limit -= 1
            name = frame.name() or ''
            if 'QV4::Moth::VME::' in name or 'callInternal' in name:
                return True
            if not self.isQmlCallMachineryFrame(frame):
                return False
            frame = frame.older()
        return False

    def insertInterpreterBreakpoint(self, args):
        self.ensureInterpreterMessageBreakpoint()
        DumperBase.insertInterpreterBreakpoint(self, args)

    def exitGdb(self, _):
        gdb.execute('quit')

    def reportResult(self, result, args):
        print('result={token="%s",%s}' % (args.get("token", 0), result))

    def runDapServer(self):
        # Entry point for the experimental BridgeEngine: hand control to the
        # DAP-shaped server, which owns stdio from here on. See bridge.py.
        from bridge import DapServer
        DapServer(self).run()

    def profile2(self, args):
        import timeit
        print(timeit.repeat('theDumper.fetchVariables(%s)' % args,
                            'from __main__ import theDumper', number=10))

    def tracepointModified(self, tp):
        self.tpExpressions = {}
        self.tpExpressionWarnings = []
        s = self.resultToMi(tp.dicts())
        def handler():
            print("tracepointmodified=%s" % s)
        gdb.post_event(handler)

    def tracepointHit(self, tp, result):
        expressions = '{' + ','.join(["%s=%s" % (k,v) for k,v in self.tpExpressions.items()]) + '}'
        warnings = []
        if 'warning' in result.keys():
            warnings.append(result.pop('warning'))
        warnings += self.tpExpressionWarnings
        r = self.resultToMi(result)
        w = self.resultToMi(warnings)
        def handler():
            print("tracepointhit={result=%s,expressions=%s,warnings=%s}" % (r, expressions, w))
        gdb.post_event(handler)

    def tracepointExpression(self, tp, expression, value, args):
        key = "x" + str(len(self.tpExpressions))
        if (isinstance(value, gdb.Value)):
            try:
                val = self.fromNativeValue(value)
                self.prepare(args)
                with TopLevelItem(self, expression):
                    self.putItem(val)
                self.tpExpressions[key] = self.takeOutput()
            except Exception as e:
                self.tpExpressions[key] = '"<N/A>"'
                self.tpExpressionWarnings.append(str(e))
        elif (isinstance(value, Exception)):
            self.tpExpressions[key] = '"<N/A>"'
            self.tpExpressionWarnings.append(str(value))
        else:
            self.tpExpressions[key] = '"<N/A>"'
            self.tpExpressionWarnings.append('Unknown expression value type')
        return key

    def createTracepoint(self, args):
        """
        Creates a tracepoint
        """
        tp = GDBTracepoint.create(args,
            onModified=self.tracepointModified,
            onHit=self.tracepointHit,
            onExpression=lambda tp, expr, val: self.tracepointExpression(tp, expr, val, args))
        self.reportResult("tracepoint=%s" % self.resultToMi(tp.dicts()), args)

class CliDumper(Dumper):
    def __init__(self):
        Dumper.__init__(self)
        self.childrenPrefix = '['
        self.chidrenSuffix = '] '
        self.indent = 0
        self.isCli = True
        self.setupDumpers({})

    def put(self, line):
        if self.output:
            if self.output[-1].endswith('\n'):
                self.output[-1] = self.output[-1][0:-1]
        self.output.append(line)

    def putNumChild(self, numchild):
        pass

    def putOriginalAddress(self, address):
        pass

    def fetchVariable(self, line):
        # HACK: Currently, the response to the QtCore loading is completely
        # eaten by theDumper, so copy the results here. Better would be
        # some shared component.
        self.qtCustomEventFunc = theDumper.qtCustomEventFunc
        self.qtCustomEventPltFunc = theDumper.qtCustomEventPltFunc
        self.qtPropertyFunc = theDumper.qtPropertyFunc

        names = line.split(' ')
        name = names[0]

        toExpand = set()
        for n in names:
            while n:
                toExpand.add(n)
                try:
                    n = n[0:n.rindex('.')]
                except ValueError:
                    break

        args = {}
        args['fancy'] = 1
        # It enables skipping the execution of gdb.parse_and_eval which prevents the application from being rerun,
        # which could lead to hitting breakpoints repeatedly in different threads, causing an infinite loop.
        # Currently, gdb.parse_and_eval is bypassed in several places, resolving the bug QTCREATORBUG-23219.
        # In the future, a full wrapper for gdb.parse_and_eval might be necessary to avoid this issue entirely.
        # For now, we leave it as-is to retain as much pretty-printing functionality as possible.
        args['allowinferiorcalls'] = 1
        args['passexceptions'] = 1
        args['autoderef'] = 1
        args['qobjectnames'] = 1
        args['varlist'] = name
        args['expanded'] = toExpand
        self.expandableINames = set()
        self.prepare(args)

        self.output = []
        self.put(name + ' = ')
        value = self.parseAndEvaluate(name)
        with TopLevelItem(self, name):
            self.putItem(value)

        if not self.expandableINames:
            self.put('\n\nNo drill down available.\n')
            return self.takeOutput()

        pattern = ' pp ' + name + ' ' + '%s'
        return (self.takeOutput()
                + '\n\nDrill down:\n   '
                + '\n   '.join(pattern % x for x in self.expandableINames)
                + '\n')


# Global instances.
theDumper = Dumper()
theCliDumper = CliDumper()


######################################################################
#
# ThreadNames Command
#
#######################################################################

def threadnames(arg):
    return theDumper.threadnames(int(arg))


registerCommand('threadnames', threadnames)

#######################################################################
#
# Native Mixed
#
#######################################################################


class InterpreterMessageBreakpoint(gdb.Breakpoint):
    def __init__(self):
        spec = 'qt_qmlDebugMessageAvailable'
        super(InterpreterMessageBreakpoint, self).\
            __init__(spec, gdb.BP_BREAKPOINT, internal=True)

    def stop(self):
        # See the interpreter breakpoint resolver: no inferior calls
        # from within stop(). The work happens in
        # interpreterStopHandler().
        return True

    def interpreterEventHandler(self):
        print('Interpreter event received.')
        # The message this stop is about has to be read first: a request sent
        # before that would consume the answer it is waiting for.
        stayStopped = theDumper.handleInterpreterMessage()
        # A message also means the service is up and talking, which is a second
        # chance for a breakpoint it refused earlier. Safe here: this runs from
        # the stop handler, where inferior calls are allowed.
        theDumper.resolvePendingInterpreterBreakpoints()
        return stayStopped


class ObjectAvailableBreakpoint(gdb.Breakpoint):
    def __init__(self):
        spec = 'qt_qmlDebugObjectAvailable'
        super(ObjectAvailableBreakpoint, self).\
            __init__(spec, gdb.BP_BREAKPOINT, internal=True)

    def stop(self):
        # An internal breakpoint has no number the engine could recognize the
        # stop by, so name it before the stop record arrives.
        print('interpreteravailable={state="reached"}')
        return True

    def interpreterEventHandler(self):
        return True


class NativeMethodCallBreakpoint(gdb.Breakpoint):
    def __init__(self):
        spec = 'qt_v4AboutToCallNativeMethodHook'
        super(NativeMethodCallBreakpoint, self).\
            __init__(spec, gdb.BP_BREAKPOINT, internal=True)

    def stop(self):
        # See the interpreter breakpoint resolver: no inferior calls
        # from within stop(). The work happens in
        # interpreterStopHandler().
        return True

    def interpreterEventHandler(self):
        return theDumper.handleNativeCallHook()


class QmlToCppStepInBreakpoint(gdb.Breakpoint):
    def __init__(self):
        super(QmlToCppStepInBreakpoint, self).\
            __init__('QV4::CallMethod', gdb.BP_BREAKPOINT, internal=True)

    def stop(self):
        # See the interpreter breakpoint resolver: no inferior calls
        # from within stop(). The work happens in
        # interpreterStopHandler().
        return True

    def interpreterEventHandler(self):
        return theDumper.handleQmlToCppStepIn()


#######################################################################
#
# Shared objects
#
#######################################################################

def new_objfile_handler(event):
    return theDumper.handleNewObjectFile(event.new_objfile)


gdb.events.new_objfile.connect(new_objfile_handler)


#######################################################################
#
# Breakpoints in one module
#
#######################################################################

# gdb has no linespec for "this function in that shared object", so the
# locations elsewhere are disabled, also the ones a library loaded later adds.
breakpointModules = {}


def objfileNameOfAddress(address):
    progspace = gdb.current_progspace()
    try:
        objfile = progspace.objfile_for_address(address)
        if objfile is not None:
            return objfile.filename
    except AttributeError:
        pass
    return gdb.solib_name(address) or progspace.filename or ''


def isAddressInModule(address, module):
    name = os.path.basename(objfileNameOfAddress(address)).lower()
    module = module.lower()
    return module in (name, name.split('.')[0]) or name.startswith('lib' + module + '.')


def keepBreakpointInModule(bp):
    module = breakpointModules.get(bp.number)
    if not module:
        return
    for location in getattr(bp, 'locations', []):
        if location.enabled and location.address is not None \
                and not isAddressInModule(location.address, module):
            location.enabled = False


def restrictBreakpointToModule(number, module):
    breakpointModules[number] = module
    for bp in gdb.breakpoints():
        if bp.number == number:
            keepBreakpointInModule(bp)


def lastBreakpointNumber():
    number = gdb.convenience_variable('bpnum')
    return None if number is None else int(number)


# A failed insertion leaves $bpnum at the breakpoint before it.
def restrictNewBreakpointToModule(numberBefore, module):
    number = lastBreakpointNumber()
    if number is not None and number != numberBefore:
        restrictBreakpointToModule(number, module)


gdb.events.breakpoint_modified.connect(keepBreakpointInModule)
gdb.events.breakpoint_deleted.connect(lambda bp: breakpointModules.pop(bp.number, None))


def interpreterStopHandler(event):
    if theDumper.handleStopForInterpreter(event) == 'continue':
        gdb.execute('continue')


gdb.events.stop.connect(interpreterStopHandler)
gdb.events.stop.connect(theDumper.rememberReportedBreakpointHit)
