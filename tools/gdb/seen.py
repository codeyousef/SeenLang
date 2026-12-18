# gdb pretty-printers for programs built by `seen compile ... -g`.
#
# Load with `source tools/gdb/seen.py` (or run scripts/seen-gdb). The Seen
# compiler describes String as a {len, data} structure named "String" (a short
# text sits in those 16 bytes themselves, see seen_runtime.h), an
# Array<T> as a pointer to a {len, cap, element_size, data} header named
# "Array<T>", and a class value as a pointer to an opaque structure named
# after the class.
import gdb
import gdb.printing

MAX_STRING_BYTES = 4096
MAX_ARRAY_ELEMENTS = 200


def _tag(value_type):
    value_type = value_type.strip_typedefs()
    return value_type.tag or value_type.name or ""


class StringPrinter:
    def __init__(self, value):
        self.value = value

    def to_string(self):
        length = int(self.value["len"])
        data = self.value["data"]
        if int(data) >> 63 & 1:
            words = [length & 0xFFFFFFFFFFFFFFFF, int(data) & 0xFFFFFFFFFFFFFFFF]
            raw = b"".join(word.to_bytes(8, "little") for word in words)
            return self.quote(raw[:raw[15] & 0x7F])
        if length < 0:
            return "<invalid String: len %d>" % length
        if length == 0:
            return '""'
        if int(data) == 0:
            return "<invalid String: null data, len %d>" % length
        shown = min(length, MAX_STRING_BYTES)
        try:
            raw = gdb.selected_inferior().read_memory(int(data), shown).tobytes()
        except gdb.MemoryError:
            return "<unreadable String at 0x%x, len %d>" % (int(data), length)
        suffix = "" if shown == length else "... (%d bytes)" % length
        return self.quote(raw) + suffix

    @staticmethod
    def quote(raw):
        text = raw.decode("utf-8", errors="replace")
        return '"' + text.replace("\\", "\\\\").replace('"', '\\"') + '"'

    def display_hint(self):
        return None


class ArrayPrinter:
    def __init__(self, value):
        self.value = value

    def _header(self):
        if int(self.value) == 0:
            return None
        return self.value.dereference()

    def to_string(self):
        header = self._header()
        if header is None:
            return "%s (null)" % _tag(self.value.type.target())
        return "%s of length %d" % (_tag(header.type), int(header["len"]))

    def children(self):
        header = self._header()
        if header is None:
            return
        length = int(header["len"])
        data = header["data"]
        if int(data) == 0 or length <= 0:
            return
        element = data.type.target()
        if element.code == gdb.TYPE_CODE_VOID:
            return
        for index in range(min(length, MAX_ARRAY_ELEMENTS)):
            yield "[%d]" % index, (data + index).dereference()

    def display_hint(self):
        return "array"


class ClassPrinter:
    def __init__(self, value):
        self.value = value

    def to_string(self):
        name = _tag(self.value.type.target())
        address = int(self.value)
        if address == 0:
            return "%s (null)" % name
        return "%s@0x%x" % (name, address)


def seen_lookup(value):
    value_type = value.type.strip_typedefs()
    if value_type.code == gdb.TYPE_CODE_STRUCT and _tag(value_type) == "String":
        return StringPrinter(value)
    if value_type.code == gdb.TYPE_CODE_PTR:
        target = value_type.target().strip_typedefs()
        tag = _tag(target)
        if target.code == gdb.TYPE_CODE_STRUCT and tag.startswith("Array<"):
            return ArrayPrinter(value)
        if target.code == gdb.TYPE_CODE_STRUCT and tag and tag[0].isupper() and \
                tag not in ("String",) and not tag.startswith("Array<"):
            return ClassPrinter(value)
    return None


def register(objfile=None):
    gdb.printing.register_pretty_printer(objfile, seen_lookup, replace=True)


register()
