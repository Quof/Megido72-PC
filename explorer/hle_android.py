"""HLE for the Android side of the game: JNI + fake Java classes, NDK (assets, input, looper glue,
configuration, sensors, bitmaps), EGL, GLES2 (counting stubs) and OpenSL ES (object model stubs).
Also builds the ANativeActivity and drives the Android lifecycle on the emulated UI thread."""
import os
import struct
import time
import zipfile

from emu import HLE, Args, VaList, XREG, MASK64
from hle_libc import _fds, s32, s64

fn = HLE.fn
PKG = "com.dena.a12021245"

# ============================================================================ APK asset index
class ApkAssets:
    """Index of `assets/` inside the real APK files (base + install-time asset pack)."""

    def __init__(self, apks):
        self.entries = {}     # name (relative to assets/) -> (apk_path, data_offset, size, stored)
        for apk in apks:
            with zipfile.ZipFile(apk) as z, open(apk, "rb") as fh:
                for zi in z.infolist():
                    if not zi.filename.startswith("assets/") or zi.is_dir():
                        continue
                    fh.seek(zi.header_offset)
                    hdr = fh.read(30)
                    nlen, xlen = struct.unpack("<HH", hdr[26:30])
                    off = zi.header_offset + 30 + nlen + xlen
                    self.entries[zi.filename[7:]] = (apk, off, zi.file_size, zi.compress_type == 0, zi)

    def read(self, name):
        apk, off, size, stored, zi = self.entries[name]
        if stored:
            with open(apk, "rb") as fh:
                fh.seek(off)
                return fh.read(size)
        with zipfile.ZipFile(apk) as z:
            return z.read(zi)


# ============================================================================ JNI object model
class JavaThrow(Exception):
    """Raised by a fake Java method to model a thrown Java exception (seen via ExceptionCheck)."""

    def __init__(self, cls, msg=""):
        super().__init__(cls)
        self.cls, self.msg = cls, msg


class JObj:
    def __init__(self, cls, value=None):
        self.cls, self.value, self.fields = cls, value, {}

    def __repr__(self):
        v = self.value
        if isinstance(v, (bytes, bytearray)) and len(v) > 16:
            v = f"<{len(v)} bytes>"
        return f"{self.cls}({v!r})" if v is not None else self.cls


SUPER = {
    "local/mediav/MyNativeActivity": "android/app/NativeActivity",
    "android/app/NativeActivity": "android/app/Activity",
    "android/app/Activity": "android/content/Context",
    "android/content/Context": "java/lang/Object",
}

T9 = ["Object", "Boolean", "Byte", "Char", "Short", "Int", "Long", "Float", "Double"]
T10 = T9 + ["Void"]
P8 = ["Boolean", "Byte", "Char", "Short", "Int", "Long", "Float", "Double"]
PCODE = dict(zip(P8, "ZBCSIJFD"))
ESIZE = {"Z": 1, "B": 1, "C": 2, "S": 2, "I": 4, "J": 8, "F": 4, "D": 8}
EFMT = {"Z": "B", "B": "b", "C": "H", "S": "h", "I": "i", "J": "q", "F": "f", "D": "d"}


def jni_names():
    n = ["reserved0", "reserved1", "reserved2", "reserved3", "GetVersion", "DefineClass", "FindClass",
         "FromReflectedMethod", "FromReflectedField", "ToReflectedMethod", "GetSuperclass", "IsAssignableFrom",
         "ToReflectedField", "Throw", "ThrowNew", "ExceptionOccurred", "ExceptionDescribe", "ExceptionClear",
         "FatalError", "PushLocalFrame", "PopLocalFrame", "NewGlobalRef", "DeleteGlobalRef", "DeleteLocalRef",
         "IsSameObject", "NewLocalRef", "EnsureLocalCapacity", "AllocObject", "NewObject", "NewObjectV",
         "NewObjectA", "GetObjectClass", "IsInstanceOf", "GetMethodID"]
    for t in T10:
        n += [f"Call{t}Method", f"Call{t}MethodV", f"Call{t}MethodA"]
    for t in T10:
        n += [f"CallNonvirtual{t}Method", f"CallNonvirtual{t}MethodV", f"CallNonvirtual{t}MethodA"]
    n += ["GetFieldID"] + [f"Get{t}Field" for t in T9] + [f"Set{t}Field" for t in T9]
    n += ["GetStaticMethodID"]
    for t in T10:
        n += [f"CallStatic{t}Method", f"CallStatic{t}MethodV", f"CallStatic{t}MethodA"]
    n += ["GetStaticFieldID"] + [f"GetStatic{t}Field" for t in T9] + [f"SetStatic{t}Field" for t in T9]
    n += ["NewString", "GetStringLength", "GetStringChars", "ReleaseStringChars", "NewStringUTF",
          "GetStringUTFLength", "GetStringUTFChars", "ReleaseStringUTFChars", "GetArrayLength", "NewObjectArray",
          "GetObjectArrayElement", "SetObjectArrayElement"]
    n += [f"New{p}Array" for p in P8] + [f"Get{p}ArrayElements" for p in P8]
    n += [f"Release{p}ArrayElements" for p in P8] + [f"Get{p}ArrayRegion" for p in P8]
    n += [f"Set{p}ArrayRegion" for p in P8]
    n += ["RegisterNatives", "UnregisterNatives", "MonitorEnter", "MonitorExit", "GetJavaVM", "GetStringRegion",
          "GetStringUTFRegion", "GetPrimitiveArrayCritical", "ReleasePrimitiveArrayCritical", "GetStringCritical",
          "ReleaseStringCritical", "NewWeakGlobalRef", "DeleteWeakGlobalRef", "ExceptionCheck",
          "NewDirectByteBuffer", "GetDirectBufferAddress", "GetDirectBufferCapacity", "GetObjectRefType"]
    assert len(n) == 233, len(n)
    return n


def parse_sig(sig):
    """'(ILjava/lang/String;[B)Z' -> (['I','Ljava/lang/String;','[B'], 'Z')"""
    i, params = 1, []
    while sig[i] != ")":
        j = i
        while sig[j] == "[":
            j += 1
        if sig[j] == "L":
            j = sig.index(";", j)
        params.append(sig[i:j + 1])
        i = j + 1
    return params, sig[i + 1:]


class JNI:
    H_OBJ, H_MID, H_FID = 0x7A000000, 0x7B000000, 0x7C000000

    def __init__(self, emu):
        self.emu = emu
        emu.state["jni"] = self
        self.objs, self.by_id = {}, {}
        self.methods, self.fields = {}, {}
        self.classes = {}
        self.elems = {}           # guest ptr -> (array JObj, code)
        self.unknown = {}
        names = jni_names()
        table = emu.alloc_data(8 * len(names))
        for i, n in enumerate(names):
            emu.w64(table + 8 * i, emu.thunk("JNI::" + n))
        self.env = emu.alloc_data(16)
        emu.w64(self.env, table)
        inv = ["reserved0", "reserved1", "reserved2", "DestroyJavaVM", "AttachCurrentThread",
               "DetachCurrentThread", "GetEnv", "AttachCurrentThreadAsDaemon"]
        itab = emu.alloc_data(8 * len(inv))
        for i, n in enumerate(inv):
            emu.w64(itab + 8 * i, emu.thunk("JVM::" + n))
        self.vm = emu.alloc_data(16)
        emu.w64(self.vm, itab)

    # --- handles
    def new(self, obj):
        if obj is None:
            return 0
        if isinstance(obj, str):
            obj = JObj("java/lang/String", obj)
        k = id(obj)
        if k in self.by_id:
            return self.by_id[k]
        h = self.H_OBJ + 0x10 * (len(self.objs) + 1)
        self.objs[h] = obj
        self.by_id[k] = h
        return h

    def get(self, h):
        return self.objs.get(h)

    def cls(self, name):
        if name not in self.classes:
            self.classes[name] = JObj("java/lang/Class", name)
        return self.new(self.classes[name])

    def class_name_of(self, h):
        o = self.get(h)
        if o is None:
            return None
        return o.value if o.cls == "java/lang/Class" else o.cls

    def method_id(self, cls_h, name, sig, static):
        key = (self.class_name_of(cls_h), name, sig, static)
        for mid, k in self.methods.items():
            if k == key:
                return mid
        mid = self.H_MID + 0x10 * (len(self.methods) + 1)
        self.methods[mid] = key
        return mid

    def to_py(self, code, v):
        if code[0] in "L[":
            return self.get(v)
        if code == "Z":
            return bool(v & 0xFF)
        if code in "IBSC":
            return s32(v)
        if code == "J":
            return s64(v)
        return v

    def from_py(self, code, v):
        if code == "V":
            return None
        if code[0] in "L[":
            return self.new(v) if v is not None else 0
        if code in "FD":
            return float(v or 0)
        return int(v or 0) & MASK64

    def invoke(self, cls_hint, this, mid, reader):
        clsname, name, sig, static = self.methods.get(mid, (None, "?", "()V", False))
        params, rc = parse_sig(sig)
        args = []
        for p in params:
            if p == "F" and isinstance(reader, _ArrayReader):
                raw = reader.f()                    # jvalue holds a real float
            elif p in ("F", "D"):
                raw = reader.d()                    # varargs promote float -> double
            else:
                raw = reader.i()
            args.append(self.to_py(p, raw))
        target_cls = clsname
        if not static and this is not None:
            o = self.get(this)
            target_cls = o.cls if o is not None and o.cls != "java/lang/Class" else clsname
        impl, owner = None, target_cls
        c = target_cls
        while c and impl is None:
            impl = JAVA.get((c, name, sig)) or JAVA.get((c, name))
            owner = c
            c = SUPER.get(c)
        if impl is None and clsname != target_cls:
            impl = JAVA.get((clsname, name, sig)) or JAVA.get((clsname, name))
        if impl is None:
            k = f"{target_cls}.{name}{sig}"
            self.unknown[k] = self.unknown.get(k, 0) + 1
            if self.unknown[k] <= 2:
                self.emu.log.write(f"  JAVA? {k} args={args!r} -> default\n")
            r = None
        else:
            try:
                r = impl(self.emu, self.get(this) if not static else None, *args)
            except JavaThrow as t:
                self.pending = JObj(t.cls, t.msg)
                self.emu.log.write(f"  JAVA {owner}.{name}{sig} args={args!r} -> throws {t.cls}\n")
                return 0.0 if rc in ("F", "D") else (None if rc == "V" else 0)
            self.emu.log.write(f"  JAVA {owner}.{name}{sig} args={args!r} -> {r!r}\n")
        return self.from_py(rc, r)

    pending = None


class _ArrayReader:
    def __init__(self, emu, ptr):
        self.emu, self.ptr = emu, ptr

    def i(self):
        v = self.emu.r64(self.ptr)
        self.ptr += 8
        return v

    def d(self):
        v = self.emu.mem(self.ptr, 8)
        self.ptr += 8
        return struct.unpack("<d", v)[0]

    def f(self):
        v = self.emu.mem(self.ptr, 4)
        self.ptr += 8
        return struct.unpack("<f", v)[0]


def J(emu):
    return emu.state["jni"]


def _reg_jni():
    def reg(name, sig, ret="i"):
        def deco(f):
            HLE.table["JNI::" + name] = (f, sig, ret)
            return f
        return deco

    @reg("GetVersion", "p")
    def _(emu, env):
        return 0x00010006

    @reg("FindClass", "pp")
    def _(emu, env, name):
        return J(emu).cls(emu.cstr(name).replace(".", "/"))

    @reg("GetSuperclass", "pp")
    def _(emu, env, c):
        sup = SUPER.get(J(emu).class_name_of(c))
        return J(emu).cls(sup) if sup else 0

    @reg("IsAssignableFrom", "ppp")
    def _(emu, env, a, b):
        return 1

    for n in ["PushLocalFrame", "EnsureLocalCapacity", "Throw", "ThrowNew", "MonitorEnter", "MonitorExit",
              "UnregisterNatives"]:
        HLE.table["JNI::" + n] = ((lambda emu, *a: 0), "", "i")
    for n in ["ExceptionDescribe", "DeleteGlobalRef", "DeleteLocalRef", "DeleteWeakGlobalRef",
              "ReleaseStringCritical", "ReleaseStringChars"]:
        HLE.table["JNI::" + n] = ((lambda emu, *a: None), "", "v")
    HLE.table["JNI::ExceptionCheck"] = ((lambda emu, env: int(J(emu).pending is not None)), "p", "i")
    HLE.table["JNI::ExceptionOccurred"] = (
        (lambda emu, env: J(emu).new(J(emu).pending) if J(emu).pending is not None else 0), "p", "i")

    def _exc_clear(emu, env):
        J(emu).pending = None
    HLE.table["JNI::ExceptionClear"] = (_exc_clear, "p", "v")

    @reg("FatalError", "pp", "v")
    def _(emu, env, msg):
        raise RuntimeError("JNI FatalError: " + str(emu.cstr(msg)))

    for n in ["NewGlobalRef", "NewLocalRef", "NewWeakGlobalRef", "PopLocalFrame"]:
        HLE.table["JNI::" + n] = ((lambda emu, env, o: o), "pp", "i")

    @reg("IsSameObject", "ppp")
    def _(emu, env, a, b):
        return int(a == b)

    @reg("GetObjectRefType", "pp")
    def _(emu, env, o):
        return 2

    @reg("GetObjectClass", "pp")
    def _(emu, env, o):
        ob = J(emu).get(o)
        return J(emu).cls(ob.cls if ob else "java/lang/Object")

    @reg("IsInstanceOf", "ppp")
    def _(emu, env, o, c):
        ob, want = J(emu).get(o), J(emu).class_name_of(c)
        k = ob.cls if ob else None
        while k:
            if k == want:
                return 1
            k = SUPER.get(k)
        return 0

    @reg("GetMethodID", "pppp")
    def _(emu, env, c, name, sig):
        return J(emu).method_id(c, emu.cstr(name), emu.cstr(sig), False)

    @reg("GetStaticMethodID", "pppp")
    def _(emu, env, c, name, sig):
        return J(emu).method_id(c, emu.cstr(name), emu.cstr(sig), True)

    def field_id(emu, c, name, sig, static):
        j = J(emu)
        key = (j.class_name_of(c), emu.cstr(name), emu.cstr(sig), static)
        for fid, k in j.fields.items():
            if k == key:
                return fid
        fid = j.H_FID + 0x10 * (len(j.fields) + 1)
        j.fields[fid] = key
        emu.log.write(f"  JNI field {key}\n")
        return fid

    HLE.table["JNI::GetFieldID"] = ((lambda emu, env, c, n, s: field_id(emu, c, n, s, False)), "pppp", "i")
    HLE.table["JNI::GetStaticFieldID"] = ((lambda emu, env, c, n, s: field_id(emu, c, n, s, True)), "pppp", "i")

    retk = {"Float": "f", "Double": "d", "Void": "v"}
    for t in T10:
        rk = retk.get(t, "i")
        # instance calls: (env, obj, mid, ...)
        HLE.table[f"JNI::Call{t}Method"] = (
            (lambda emu, env, o, m, a: J(emu).invoke(None, o, m, a)), "pppv", rk)
        HLE.table[f"JNI::Call{t}MethodV"] = (
            (lambda emu, env, o, m, va: J(emu).invoke(None, o, m, VaList(emu, va))), "pppp", rk)
        HLE.table[f"JNI::Call{t}MethodA"] = (
            (lambda emu, env, o, m, ar: J(emu).invoke(None, o, m, _ArrayReader(emu, ar))), "pppp", rk)
        HLE.table[f"JNI::CallNonvirtual{t}Method"] = (
            (lambda emu, env, o, c, m, a: J(emu).invoke(c, o, m, a)), "ppppv", rk)
        HLE.table[f"JNI::CallNonvirtual{t}MethodV"] = (
            (lambda emu, env, o, c, m, va: J(emu).invoke(c, o, m, VaList(emu, va))), "ppppp", rk)
        HLE.table[f"JNI::CallNonvirtual{t}MethodA"] = (
            (lambda emu, env, o, c, m, ar: J(emu).invoke(c, o, m, _ArrayReader(emu, ar))), "ppppp", rk)
        HLE.table[f"JNI::CallStatic{t}Method"] = (
            (lambda emu, env, c, m, a: J(emu).invoke(c, None, m, a)), "pppv", rk)
        HLE.table[f"JNI::CallStatic{t}MethodV"] = (
            (lambda emu, env, c, m, va: J(emu).invoke(c, None, m, VaList(emu, va))), "pppp", rk)
        HLE.table[f"JNI::CallStatic{t}MethodA"] = (
            (lambda emu, env, c, m, ar: J(emu).invoke(c, None, m, _ArrayReader(emu, ar))), "pppp", rk)

    def new_object(emu, c, m, reader):
        j = J(emu)
        clsname = j.class_name_of(c)
        o = JObj(clsname)
        h = j.new(o)
        j.invoke(c, h, m, reader)   # run constructor model (<init>) if any
        return h

    HLE.table["JNI::NewObject"] = ((lambda emu, env, c, m, a: new_object(emu, c, m, a)), "pppv", "i")
    HLE.table["JNI::NewObjectV"] = ((lambda emu, env, c, m, va: new_object(emu, c, m, VaList(emu, va))), "pppp", "i")
    HLE.table["JNI::NewObjectA"] = ((lambda emu, env, c, m, ar: new_object(emu, c, m, _ArrayReader(emu, ar))),
                                    "pppp", "i")
    HLE.table["JNI::AllocObject"] = ((lambda emu, env, c: J(emu).new(JObj(J(emu).class_name_of(c)))), "pp", "i")

    # fields
    for t in T9:
        code = {"Object": "L"}.get(t, PCODE.get(t))
        rk = retk.get(t, "i")

        def getf(emu, env, o, fid, code=code):
            j = J(emu)
            key = j.fields.get(fid)
            ob = j.get(o)
            v = ob.fields.get(key[1]) if ob else None
            emu.log.write(f"  JNI get field {key} on {ob!r} -> {v!r}\n")
            return j.from_py(code, v) if v is not None else (0.0 if code in "FD" else 0)

        def setf(emu, env, o, fid, a, code=code):
            j = J(emu)
            v = a.f() if code == "F" else a.d() if code == "D" else a.i()
            ob = j.get(o)
            if ob:
                ob.fields[j.fields[fid][1]] = j.to_py(code, v)
            return None

        def gets(emu, env, c, fid, code=code):
            j = J(emu)
            key = j.fields.get(fid)
            v = STATIC_FIELDS.get((key[0], key[1]))
            emu.log.write(f"  JNI get static field {key} -> {v!r}\n")
            return j.from_py(code, v) if v is not None else (0.0 if code in "FD" else 0)

        HLE.table[f"JNI::Get{t}Field"] = (getf, "ppp", rk)
        HLE.table[f"JNI::Set{t}Field"] = (setf, "pppv", "v")
        HLE.table[f"JNI::GetStatic{t}Field"] = (gets, "ppp", rk)
        HLE.table[f"JNI::SetStatic{t}Field"] = ((lambda emu, *a: None), "", "v")

    # strings
    @reg("NewStringUTF", "pp")
    def _(emu, env, s):
        return J(emu).new(JObj("java/lang/String", emu.cstr(s, enc=None).decode("utf-8", "surrogatepass")
                               if s else None)) if s else 0

    @reg("NewString", "ppi")
    def _(emu, env, p, n):
        return J(emu).new(JObj("java/lang/String", emu.mem(p, 2 * n).decode("utf-16-le", "surrogatepass")))

    def _str(emu, h):
        o = J(emu).get(h)
        return o.value if o is not None and isinstance(o.value, str) else ""

    @reg("GetStringUTFChars", "ppp")
    def _(emu, env, h, iscopy):
        if iscopy:
            emu.w(iscopy, b"\1")
        return emu.new_cstr(_str(emu, h).encode("utf-8", "surrogatepass"))

    @reg("ReleaseStringUTFChars", "ppp", "v")
    def _(emu, env, h, p):
        emu.heap.free(p)

    @reg("GetStringUTFLength", "pp")
    def _(emu, env, h):
        return len(_str(emu, h).encode("utf-8", "surrogatepass"))

    @reg("GetStringLength", "pp")
    def _(emu, env, h):
        return len(_str(emu, h).encode("utf-16-le", "surrogatepass")) // 2

    @reg("GetStringChars", "ppp")
    def _(emu, env, h, iscopy):
        b = _str(emu, h).encode("utf-16-le", "surrogatepass") + b"\0\0"
        p = emu.heap.malloc(len(b))
        emu.w(p, b)
        return p

    @reg("GetStringUTFRegion", "ppiip", "v")
    def _(emu, env, h, start, n, buf):
        emu.w(buf, _str(emu, h)[start:start + n].encode("utf-8", "surrogatepass") + b"\0")

    # arrays
    @reg("GetArrayLength", "pp")
    def _(emu, env, a):
        o = J(emu).get(a)
        if o is None:
            return 0
        code = o.cls[1]
        return len(o.value) // ESIZE[code] if code in ESIZE else len(o.value)

    for p in P8:
        code = PCODE[p]

        def newarr(emu, env, n, code=code):
            return J(emu).new(JObj("[" + code, bytearray(ESIZE[code] * s32(n))))

        def getelems(emu, env, a, iscopy, code=code):
            o = J(emu).get(a)
            buf = emu.heap.malloc(max(len(o.value), 1))
            emu.w(buf, o.value)
            J(emu).elems[buf] = o
            return buf

        def relelems(emu, env, a, buf, mode, code=code):
            o = J(emu).elems.get(buf)
            if o is not None and mode != 2:
                o.value[:] = emu.mem(buf, len(o.value))
            if mode != 1:
                J(emu).elems.pop(buf, None)
                emu.heap.free(buf)

        def getregion(emu, env, a, start, n, buf, code=code):
            o, sz = J(emu).get(a), ESIZE[code]
            emu.w(buf, bytes(o.value[sz * start: sz * (start + n)]))

        def setregion(emu, env, a, start, n, buf, code=code):
            o, sz = J(emu).get(a), ESIZE[code]
            o.value[sz * start: sz * (start + n)] = emu.mem(buf, sz * n)

        HLE.table[f"JNI::New{p}Array"] = (newarr, "pi", "i")
        HLE.table[f"JNI::Get{p}ArrayElements"] = (getelems, "ppp", "i")
        HLE.table[f"JNI::Release{p}ArrayElements"] = (relelems, "pppi", "v")
        HLE.table[f"JNI::Get{p}ArrayRegion"] = (getregion, "ppiip", "v")
        HLE.table[f"JNI::Set{p}ArrayRegion"] = (setregion, "ppiip", "v")
    HLE.table["JNI::GetPrimitiveArrayCritical"] = (HLE.table["JNI::GetByteArrayElements"][0], "ppp", "i")
    HLE.table["JNI::ReleasePrimitiveArrayCritical"] = (HLE.table["JNI::ReleaseByteArrayElements"][0], "pppi", "v")

    @reg("NewObjectArray", "pipp")
    def _(emu, env, n, c, init):
        return J(emu).new(JObj("[L" + str(J(emu).class_name_of(c)), [init] * s32(n)))

    @reg("GetObjectArrayElement", "ppi")
    def _(emu, env, a, i):
        return J(emu).get(a).value[s32(i)]

    @reg("SetObjectArrayElement", "ppip", "v")
    def _(emu, env, a, i, v):
        J(emu).get(a).value[s32(i)] = v

    @reg("RegisterNatives", "pppi")
    def _(emu, env, c, methods, n):
        for k in range(s32(n)):
            nm, sg, f = emu.r64(methods + 24 * k), emu.r64(methods + 24 * k + 8), emu.r64(methods + 24 * k + 16)
            emu.log.write(f"  RegisterNatives {J(emu).class_name_of(c)}.{emu.cstr(nm)}{emu.cstr(sg)} -> {emu.sym(f)}\n")
        return 0

    @reg("GetJavaVM", "pp")
    def _(emu, env, out):
        emu.w64(out, J(emu).vm)
        return 0

    @reg("NewDirectByteBuffer", "ppi")
    def _(emu, env, p, n):
        return J(emu).new(JObj("java/nio/ByteBuffer", (p, n)))

    @reg("GetDirectBufferAddress", "pp")
    def _(emu, env, b):
        return J(emu).get(b).value[0]

    @reg("GetDirectBufferCapacity", "pp")
    def _(emu, env, b):
        return J(emu).get(b).value[1]

    # JavaVM
    def getenv(emu, vm, penv, *a):
        emu.w64(penv, J(emu).env)
        return 0

    HLE.table["JVM::GetEnv"] = (getenv, "ppi", "i")
    HLE.table["JVM::AttachCurrentThread"] = (getenv, "ppp", "i")
    HLE.table["JVM::AttachCurrentThreadAsDaemon"] = (getenv, "ppp", "i")
    HLE.table["JVM::DetachCurrentThread"] = ((lambda emu, vm: 0), "p", "i")
    HLE.table["JVM::DestroyJavaVM"] = ((lambda emu, vm: 0), "p", "i")


_reg_jni()

# ============================================================================ fake Java methods
JAVA = {}
STATIC_FIELDS = {}


def java(cls, name, sig=None):
    def deco(f):
        JAVA[(cls, name, sig) if sig else (cls, name)] = f
        return f
    return deco


ACT = "local/mediav/MyNativeActivity"


def _cfg(emu):
    return emu.state["cfg"]


@java(ACT, "GetAPKPath")
def _j_apkpath(emu, this):
    return _cfg(emu)["apk_guest_path"]


@java(ACT, "GetAssetManager")
def _j_assetmgr(emu, this):
    return emu.state.setdefault("jassetmgr", JObj("android/content/res/AssetManager"))


@java(ACT, "GetAssetOffset")
def _j_assetoffset(emu, this, name):
    ent = emu.state["assets"].entries.get(name.value if isinstance(name, JObj) else name)
    if not ent or ent[0] != _cfg(emu)["base_apk"] or not ent[3]:
        return 0
    return ent[1]


@java(ACT, "getDeviceModel")
def _j_model(emu, this):
    return "m72port-PC"


@java(ACT, "GetBatteryLevel")
def _j_batt(emu, this):
    return 100


@java(ACT, "GetBootTime")
def _j_boot(emu, this):
    return int(time.monotonic() * 1000)


@java(ACT, "GetNetworkType")
def _j_net(emu, this):
    return 1


@java(ACT, "getMyVersion")
def _j_myversion(emu, this):
    return "2.0.1"


@java(ACT, "getMyVersionCode")
def _j_myversioncode(emu, this):
    return "2011"


def inject_tap(emu, x, y, frames_held=3):
    """Queue a touch DOWN now and the UP a few frames later (AMotionEvent actions 0 / 1)."""
    iq = emu.state["input_queue"]
    iq.events.append({"type": 2, "action": 0, "x": x, "y": y})
    emu.state.setdefault("pending_up", []).append((_gl(emu)["frame"] + frames_held, x, y))
    emu.sched.wake_all("looper", None)
    emu.log.write(f"=== INPUT tap down at ({x}, {y}) frame {_gl(emu)['frame']}\n")


def pump_input(emu):
    g = _gl(emu)
    for item in list(emu.state.get("pending_up", [])):
        if g["frame"] >= item[0]:
            emu.state["pending_up"].remove(item)
            emu.state["input_queue"].events.append({"type": 2, "action": 1, "x": item[1], "y": item[2]})
            emu.sched.wake_all("looper", None)
            emu.log.write(f"=== INPUT tap up at ({item[1]}, {item[2]}) frame {g['frame']}\n")


@java(ACT, "IsOtherAudioPlaying")
def _j_audio(emu, this):
    return False


for _n in ["GetEditBoxText", "GetPickerText", "GetTextBoxText", "WebViewPopupGetURL", "getAppOpenUrlQuery"]:
    JAVA[(ACT, _n)] = (lambda emu, this, *a: "")


@java("android/content/Context", "getPackageName")
def _j_pkg(emu, this):
    return PKG


# --- PackageManager / signatures / device identity: answer like an unmodified install of the genuine APK
@java("android/content/Context", "getPackageManager")
def _j_pm(emu, this):
    return emu.state.setdefault("jpm", JObj("android/content/pm/PackageManager"))


def _signing_cert_der(emu):
    if "cert_der" not in emu.state:
        import logging
        logging.disable(logging.CRITICAL)
        from androguard.core.apk import APK
        emu.state["cert_der"] = APK(emu.state["cfg"]["base_apk"]).get_certificates()[0].dump()
    return emu.state["cert_der"]


NAME_NOT_FOUND = "android/content/pm/PackageManager$NameNotFoundException"


@java("android/content/pm/PackageManager", "getApplicationInfo")
def _j_pm_appinfo(emu, this, name, flags):
    if name is None or name.value != PKG:
        raise JavaThrow(NAME_NOT_FOUND, name.value if name else "")   # e.g. root/su manager apps: not installed
    return _app_info(emu)


@java("android/content/pm/PackageManager", "getPackageInfo")
def _j_pkginfo(emu, this, name, flags):
    if name is None or name.value != PKG:
        raise JavaThrow(NAME_NOT_FOUND, name.value if name else "")
    pi = JObj("android/content/pm/PackageInfo")
    pi.fields.update({
        "packageName": PKG, "versionName": "2.0.1", "versionCode": 2011,
        "firstInstallTime": 1741532400000, "lastUpdateTime": 1742353200000,
        "signatures": JObj("[Landroid/content/pm/Signature;",
                           [J(emu).new(JObj("android/content/pm/Signature", _signing_cert_der(emu)))]),
        "applicationInfo": _app_info(emu),
    })
    return pi


def _app_info(emu):
    ai = emu.state.get("jappinfo")
    if ai is None:
        ai = emu.state["jappinfo"] = JObj("android/content/pm/ApplicationInfo")
        apk = emu.state["cfg"]["apk_guest_path"]
        ai.fields.update({"sourceDir": apk, "publicSourceDir": apk, "packageName": PKG,
                          "nativeLibraryDir": f"/data/app/{PKG}/lib/arm64", "flags": 0,
                          "dataDir": f"/data/user/0/{PKG}"})
    return ai


@java("android/content/Context", "getApplicationInfo")
def _j_appinfo(emu, this):
    return _app_info(emu)


@java("android/content/pm/PackageManager", "getInstallerPackageName")
def _j_installer(emu, this, name):
    return "com.android.vending"


@java("android/content/pm/Signature", "toByteArray")
def _j_sig_bytes(emu, this):
    return JObj("[B", bytearray(this.value))


@java("android/content/pm/Signature", "hashCode")
def _j_sig_hash(emu, this):
    h = 0
    for b in this.value:                       # java.util.Arrays.hashCode(byte[])
        h = (31 * h + (b - 256 if b > 127 else b)) & 0xFFFFFFFF
    return h - (1 << 32) if h >> 31 else h


@java("android/os/Debug", "isDebuggerConnected")
def _j_debugger(emu, this):
    return False


# android.os.Build: identifies this port honestly; contains none of the usual emulator/root markers
STATIC_FIELDS.update({
    ("android/os/Build", "FINGERPRINT"): "m72port/pc/pc:9/PQ3A.190801.002/2011:user/release-keys",
    ("android/os/Build", "MODEL"): "m72port-PC", ("android/os/Build", "MANUFACTURER"): "m72port",
    ("android/os/Build", "BRAND"): "m72port", ("android/os/Build", "DEVICE"): "pc",
    ("android/os/Build", "PRODUCT"): "pc", ("android/os/Build", "HARDWARE"): "pc",
    ("android/os/Build", "BOARD"): "pc", ("android/os/Build", "TAGS"): "release-keys",
    ("android/os/Build", "TYPE"): "user", ("android/os/Build", "HOST"): "m72port",
    ("android/os/Build$VERSION", "SDK_INT"): 28, ("android/os/Build$VERSION", "RELEASE"): "9",
})


@java("android/content/Context", "getClassLoader")
def _j_classloader(emu, this):
    return emu.state.setdefault("jclassloader", JObj("java/lang/ClassLoader"))


@java("java/lang/ClassLoader", "loadClass")
def _j_loadclass(emu, this, name):
    j = J(emu)
    j.cls(name.value.replace(".", "/"))            # ensure the Class object exists
    return j.classes[name.value.replace(".", "/")]


# local.mediav.Storage (static helpers; values mirror Storage.Initialize())
STORAGE = "local/mediav/Storage"
OBB_SUFFIX = f"2011.{PKG}.obb"
JAVA[(STORAGE, "GetInternalFilesDirPath")] = lambda emu, this, ctx: f"/data/user/0/{PKG}/files"
JAVA[(STORAGE, "GetExternalFilesDirPath")] = lambda emu, this, ctx: f"/storage/emulated/0/Android/data/{PKG}/files"
JAVA[(STORAGE, "GetObbFilesDirPath")] = lambda emu, this, ctx: f"/storage/emulated/0/Android/obb/{PKG}"
JAVA[(STORAGE, "GetObbMainFileName")] = lambda emu, this, ctx: "main." + OBB_SUFFIX
JAVA[(STORAGE, "GetObbPatchFileName")] = lambda emu, this, ctx: "patch." + OBB_SUFFIX
JAVA[(STORAGE, "GetPackageName")] = lambda emu, this, ctx: PKG
JAVA[(STORAGE, "Initialize")] = lambda emu, this, ctx: True
JAVA[(STORAGE, "GetAssetManager")] = lambda emu, this, *a: _j_assetmgr(emu, this)


@java("android/content/Context", "getFilesDir")
def _j_filesdir(emu, this):
    return JObj("java/io/File", f"/data/user/0/{PKG}/files")


@java("android/content/Context", "getExternalFilesDir")
def _j_extfilesdir(emu, this, typ):
    return JObj("java/io/File", f"/storage/emulated/0/Android/data/{PKG}/files")


@java("android/content/Context", "getCacheDir")
def _j_cachedir(emu, this):
    return JObj("java/io/File", f"/data/user/0/{PKG}/cache")


@java("java/io/File", "getAbsolutePath")
def _j_abspath(emu, this):
    return this.value


@java("java/io/File", "getPath")
def _j_path(emu, this):
    return this.value


@java("java/lang/Object", "toString")
def _j_tostring(emu, this):
    return str(this.value if this is not None else "null")


# Text2Bitmap: produce a blank RGBA bitmap of a plausible size (real glyph rendering comes in the C++ runtime)
def _text_bitmap(emu, text, size, w=None, h=None):
    s = text.value if isinstance(text, JObj) else (text or "")
    size = max(int(size or 16), 1)
    lines = s.split("\n") if s else [""]
    w = w or max(1, max(len(x) for x in lines) * size)
    h = h or max(1, len(lines) * int(size * 1.25))
    return JObj("android/graphics/Bitmap", {"w": w, "h": h, "text": s, "pixels": bytearray(4 * w * h)})


for _cls in ["local/mediav/Text2Bitmap", "local/mediav/Text2Bitmap2"]:
    JAVA[(_cls, "<init>")] = (lambda emu, this, *a: None)


# --- Text2Bitmap2: faithful port of the Java (Paint sized so ascent+descent == requested px height,
#     white anti-aliased text into an ALPHA_8 bitmap, baseline at h - descent). Uses the game's own fonts.
def _t2b2_font(emu, font_asset, px):
    from PIL import ImageFont
    import io
    cache = emu.state.setdefault("t2b2_fonts", {})
    key = (font_asset, px)
    if key in cache:
        return cache[key]
    data = emu.state.setdefault("t2b2_fontdata", {})
    if font_asset not in data:
        try:
            data[font_asset] = emu.state["assets"].read(font_asset)
        except KeyError:
            emu.log.write(f"  Text2Bitmap2: font asset {font_asset!r} missing, using FOT-SkipStd-B.otf\n")
            data[font_asset] = emu.state["assets"].read("FOT-SkipStd-B.otf")
    size = float(px)
    for _ in range(8):                       # same fixed-point iteration as the Java loop
        f = ImageFont.truetype(io.BytesIO(data[font_asset]), max(1, int(round(size))))
        asc, desc = f.getmetrics()
        h = int(abs(asc) + abs(desc) + 0.5)
        if h == px:
            break
        size *= px / max(h, 1)
    cache[key] = (f, asc, desc, h)
    return cache[key]


def _t2b2_char2bitmap(emu, this, text, px, font, act):
    from PIL import Image, ImageDraw
    s = text.value if isinstance(text, JObj) else ""
    f, asc, desc, h = _t2b2_font(emu, font.value if isinstance(font, JObj) else "", int(px))
    w = int(f.getlength(s) + 0.5)
    if w == 0 or h == 0:
        return None
    img = Image.new("L", (w, h), 0)
    ImageDraw.Draw(img).text((0, h - desc), s, font=f, fill=255, anchor="ls")
    emu.state.setdefault("rendered_text", []).append(s)
    return JObj("android/graphics/Bitmap", {"w": w, "h": h, "fmt": 8, "bpp": 1, "text": s,
                                             "pixels": bytearray(img.tobytes())})


def _t2b2_char2bitmapw(emu, this, text, px, font, act):
    s = text.value if isinstance(text, JObj) else ""
    f, asc, desc, h = _t2b2_font(emu, font.value if isinstance(font, JObj) else "", int(px))
    return int(f.getlength(s) + 0.5)


JAVA[("local/mediav/Text2Bitmap2", "Char2Bitmap")] = _t2b2_char2bitmap
JAVA[("local/mediav/Text2Bitmap2", "Char2BitmapW")] = _t2b2_char2bitmapw


def _t2b_dispatch(emu, this, *args):
    text = next((a for a in args if isinstance(a, JObj) and a.cls == "java/lang/String"), None)
    ints = [a for a in args if isinstance(a, int) and not isinstance(a, bool)]
    return _text_bitmap(emu, text, ints[0] if ints else 16)


for _cls in ["local/mediav/Text2Bitmap", "local/mediav/Text2Bitmap2"]:
    for _m in ["createBitmap", "text2bitmap", "getBitmap", "drawText", "makeBitmap"]:
        JAVA[(_cls, _m)] = _t2b_dispatch


# ============================================================================ NDK: assets
def _assets(emu):
    return emu.state["assets"]


@fn("AAssetManager_fromJava", sig="pp")
def _amgr_fromjava(emu, env, obj):
    return emu.state.setdefault("amgr_ptr", emu.alloc_data(16))


@fn("AAssetManager_open", sig="ppi")
def _amgr_open(emu, mgr, name, mode):
    n = emu.cstr(name)
    ent = _assets(emu).entries.get(n)
    emu.log.write(f"  AAssetManager_open({n!r}) -> {'found' if ent else 'MISSING'}\n")
    if not ent:
        return 0
    a = emu.heap.malloc(32)
    emu.state.setdefault("aassets", {})[a] = {"name": n, "buf": 0}
    return a


@fn("AAsset_getLength", sig="p")
def _aasset_len(emu, a):
    return _assets(emu).entries[emu.state["aassets"][a]["name"]][2]


@fn("AAsset_getBuffer", sig="p")
def _aasset_buf(emu, a):
    """Assets are read-only; like Android's mmap-backed assets, share one buffer per asset name."""
    st = emu.state["aassets"][a]
    cache = emu.state.setdefault("asset_bufs", {})
    if st["name"] not in cache:
        data = _assets(emu).read(st["name"])
        cache[st["name"]] = emu.mmap_alloc(len(data) + 1)
        emu.w(cache[st["name"]], data)
    return cache[st["name"]]


@fn("AAsset_close", sig="p", ret="v")
def _aasset_close(emu, a):
    emu.state["aassets"].pop(a, None)


@fn("AAsset_openFileDescriptor", sig="ppp")
def _aasset_fd(emu, a, outstart, outlen):
    apk, off, size, stored, _ = _assets(emu).entries[emu.state["aassets"][a]["name"]]
    if not stored:
        return MASK64
    fds = _fds(emu)
    fd = max([2] + list(fds)) + 1
    fds[fd] = open(apk, "rb")
    emu.w64(outstart, off)
    emu.w64(outlen, size)
    return fd


# ============================================================================ NDK: configuration, sensors, window, bitmaps
@fn("AConfiguration_new", ret="i")
def _acfg_new(emu):
    return emu.heap.malloc(64)


@fn("AConfiguration_delete", "AConfiguration_fromAssetManager", sig="pp", ret="v")
def _acfg_nop(emu, a, b):
    return None


@fn("AConfiguration_getLanguage", sig="pp", ret="v")
def _acfg_lang(emu, c, out):
    emu.w(out, b"ja")


@fn("AConfiguration_getCountry", sig="pp", ret="v")
def _acfg_country(emu, c, out):
    emu.w(out, b"JP")


@fn("ASensorManager_getInstance", ret="i")
def _asm_inst(emu):
    return emu.state.setdefault("sensor_mgr", emu.alloc_data(16))


@fn("ASensorManager_getSensorList", sig="pp")
def _asm_list(emu, mgr, out):
    emu.w64(out, emu.state.setdefault("sensor_list", emu.alloc_data(16)))
    return 0


@fn("ASensorManager_createEventQueue", sig="ppipp")
def _asm_queue(emu, mgr, looper, ident, cb, data):
    return emu.alloc_data(16)


@fn("ASensorManager_getDefaultSensor", "ASensorEventQueue_getEvents", "ASensorEventQueue_enableSensor",
    "ASensorEventQueue_disableSensor", "ASensorEventQueue_setEventRate", "ASensor_getType", sig="ppi")
def _asm_zero(emu, *a):
    return 0


@fn("ASensor_getName", sig="p")
def _asensor_name(emu, s):
    return emu.state.setdefault("sensor_name", emu.new_cstr("none"))


@fn("ANativeWindow_setBuffersGeometry", sig="piii")
def _anw_geom(emu, w, width, height, fmt):
    emu.log.write(f"  ANativeWindow_setBuffersGeometry({width}, {height}, fmt={fmt})\n")
    return 0


@fn("AndroidBitmap_getInfo", sig="ppp")
def _abmp_info(emu, env, bmp, info):
    o = J(emu).get(bmp)
    v = o.value if o else {"w": 1, "h": 1}
    bpp = v.get("bpp", 4)
    emu.w(info, struct.pack("<IIIiI", v["w"], v["h"], bpp * v["w"], v.get("fmt", 1), 0))
    return 0


@fn("AndroidBitmap_lockPixels", sig="ppp")
def _abmp_lock(emu, env, bmp, out):
    o = J(emu).get(bmp)
    v = o.value
    if "ptr" not in v:
        v["ptr"] = emu.heap.malloc(len(v["pixels"]) or 4)
        emu.w(v["ptr"], v["pixels"])
    emu.w64(out, v["ptr"])
    return 0


@fn("AndroidBitmap_unlockPixels", sig="pp")
def _abmp_unlock(emu, env, bmp):
    return 0


# ============================================================================ NDK: input queue
class InputQueue:
    def __init__(self, ptr):
        self.ptr, self.events = ptr, []


@fn("AInputQueue_attachLooper", sig="pppip")
def _aiq_attach(emu, q, looper, ident, cb, data):
    lp = emu.state["looper_by_ptr"][looper]
    lp.queues[q] = (s32(ident), cb, data)
    return None


@fn("AInputQueue_detachLooper", sig="p", ret="v")
def _aiq_detach(emu, q):
    for lp in emu.state.get("looper_by_ptr", {}).values():
        lp.queues.pop(q, None)


@fn("AInputQueue_getEvent", sig="pp")
def _aiq_get(emu, q, out):
    iq = emu.state.get("input_queue")
    if not iq or not iq.events:
        return MASK64
    ev = iq.events.pop(0)
    p = emu.heap.malloc(16)
    emu.state.setdefault("input_events", {})[p] = ev
    emu.w64(out, p)
    return 0


@fn("AInputQueue_preDispatchEvent", sig="pp")
def _aiq_pre(emu, q, ev):
    return 0


@fn("AInputQueue_finishEvent", sig="ppi", ret="v")
def _aiq_finish(emu, q, ev, handled):
    emu.state.get("input_events", {}).pop(ev, None)


def _ev(emu, p):
    return emu.state.get("input_events", {}).get(p, {})


HLE.table["AInputEvent_getType"] = ((lambda emu, e: _ev(emu, e).get("type", 2)), "p", "i")
HLE.table["AKeyEvent_getKeyCode"] = ((lambda emu, e: _ev(emu, e).get("key", 0)), "p", "i")
HLE.table["AKeyEvent_getFlags"] = ((lambda emu, e: 0), "p", "i")
HLE.table["AKeyEvent_getRepeatCount"] = ((lambda emu, e: 0), "p", "i")
HLE.table["AMotionEvent_getAction"] = ((lambda emu, e: _ev(emu, e).get("action", 0)), "p", "i")
HLE.table["AMotionEvent_getPointerCount"] = ((lambda emu, e: 1), "p", "i")
HLE.table["AMotionEvent_getPointerId"] = ((lambda emu, e, i: 0), "pi", "i")
HLE.table["AMotionEvent_getX"] = ((lambda emu, e, i: float(_ev(emu, e).get("x", 0))), "pi", "f")
HLE.table["AMotionEvent_getY"] = ((lambda emu, e, i: float(_ev(emu, e).get("y", 0))), "pi", "f")


# ============================================================================ EGL
EGL_WIDTH, EGL_HEIGHT = 0x3057, 0x3056


def _gl(emu):
    return emu.state.setdefault("gl", {"frame": 0, "ids": 100, "calls": {}, "frame_calls": {}, "shaders": {},
                                       "cur": (0, 0, 0), "tex_bytes": 0})


@fn("eglGetDisplay", sig="p")
def _egl_getdisplay(emu, d):
    return 1


@fn("eglInitialize", sig="ppp")
def _egl_init(emu, d, major, minor):
    if major:
        emu.w32(major, 1)
    if minor:
        emu.w32(minor, 4)
    return 1


@fn("eglGetConfigs", sig="ppip")
def _egl_getconfigs(emu, d, configs, size, num):
    if configs and s32(size) > 0:
        emu.w64(configs, 1)
    if num:
        emu.w32(num, 1)
    return 1


EGL_ATTRS = {0x3020: 32, 0x3021: 8, 0x3022: 8, 0x3023: 8, 0x3024: 8, 0x3025: 24, 0x3026: 8, 0x3028: 1,
             0x3040: 0x4, 0x3033: 0x4, 0x3031: 0, 0x3032: 0, 0x302E: 1, 0x3027: 0x3038}


@fn("eglGetConfigAttrib", sig="ppip")
def _egl_cfgattr(emu, d, cfg, attr, val):
    emu.w32(val, EGL_ATTRS.get(attr & 0xFFFFFFFF, 0))
    return 1


@fn("eglCreateWindowSurface", sig="pppp")
def _egl_surface(emu, d, cfg, win, attrs):
    return 2


@fn("eglCreateContext", sig="pppp")
def _egl_ctx(emu, d, cfg, share, attrs):
    return 3


@fn("eglMakeCurrent", sig="pppp")
def _egl_makecurrent(emu, d, draw, read, ctx):
    _gl(emu)["cur"] = (d, draw, ctx)
    return 1


@fn("eglGetCurrentContext", ret="i")
def _egl_curctx(emu):
    return _gl(emu)["cur"][2]


@fn("eglGetCurrentDisplay", ret="i")
def _egl_curdisp(emu):
    return _gl(emu)["cur"][0]


@fn("eglGetCurrentSurface", sig="i")
def _egl_cursurf(emu, which):
    return _gl(emu)["cur"][1]


@fn("eglQuerySurface", sig="ppip")
def _egl_query(emu, d, s, attr, val):
    w, h = emu.state["cfg"]["screen"]
    emu.w32(val, {EGL_WIDTH: w, EGL_HEIGHT: h}.get(attr & 0xFFFFFFFF, 0))
    return 1


@fn("eglSwapBuffers", sig="pp")
def _egl_swap(emu, d, s):
    g = _gl(emu)
    g["frame"] += 1
    fc = g["frame_calls"]
    emu.log.write(f"=== FRAME {g['frame']} swapped: draws={fc.get('glDrawElements', 0) + fc.get('glDrawArrays', 0)} "
                  f"tex_uploads={fc.get('glTexImage2D', 0) + fc.get('glCompressedTexImage2D', 0)} "
                  f"shaders={len(g['shaders'])}\n")
    g["frame_calls"] = {}
    return 1


@fn("eglDestroySurface", "eglDestroyContext", "eglTerminate", sig="pp")
def _egl_destroy(emu, *a):
    return 1


# ============================================================================ GLES2 (counting stubs)
GL_STRINGS = {0x1F00: "m72port", 0x1F01: "m72port explorer (no-op renderer)", 0x1F02: "OpenGL ES 2.0 m72port",
              0x1F03: "GL_OES_compressed_ETC1_RGB8_texture GL_OES_depth24 GL_OES_packed_depth_stencil "
                      "GL_OES_rgb8_rgba8 GL_OES_element_index_uint GL_EXT_texture_format_BGRA8888",
              0x8B8C: "OpenGL ES GLSL ES 1.00"}


def _gl_count(emu, name):
    g = _gl(emu)
    g["calls"][name] = g["calls"].get(name, 0) + 1
    g["frame_calls"][name] = g["frame_calls"].get(name, 0) + 1


def _install_gl_stubs(import_names):
    special = {}

    def sp(name, sig="", ret="i"):
        def deco(f):
            special[name] = (f, sig, ret)
            return f
        return deco

    @sp("glGetString", "i")
    def _(emu, name):
        cache = emu.state.setdefault("glstr", {})
        if name not in cache:
            cache[name] = emu.new_cstr(GL_STRINGS.get(name & 0xFFFFFFFF, ""))
        return cache[name]

    def gen(emu, n, out):
        g = _gl(emu)
        for i in range(s32(n)):
            g["ids"] += 1
            emu.w32(out + 4 * i, g["ids"])
        return None

    for nm in ["glGenTextures", "glGenBuffers", "glGenFramebuffers", "glGenRenderbuffers"]:
        special[nm] = (gen, "ip", "v")

    def create(emu, *a):
        g = _gl(emu)
        g["ids"] += 1
        return g["ids"]

    special["glCreateShader"] = (create, "i", "i")
    special["glCreateProgram"] = (create, "", "i")

    @sp("glShaderSource", "iipp", "v")
    def _(emu, sh, count, strs, lens):
        src = ""
        for i in range(s32(count)):
            p = emu.r64(strs + 8 * i)
            ln = s32(emu.r32(lens + 4 * i)) if lens else -1
            src += emu.mem(p, ln).decode("latin-1") if ln >= 0 else emu.cstr(p, enc="latin-1")
        _gl(emu)["shaders"][sh] = src

    def getiv(emu, obj, pname, out):
        emu.w32(out, {0x8B81: 1, 0x8B82: 1, 0x8B80: 0, 0x8B84: 0, 0x8B86: 0, 0x8B89: 0}.get(pname, 0))
        return None

    special["glGetShaderiv"] = (getiv, "iip", "v")
    special["glGetProgramiv"] = (getiv, "iip", "v")

    import re
    decl_re = {
        "uniform": re.compile(r"\buniform\s+(?:(?:lowp|mediump|highp)\s+)?\w+\s+(\w+)\s*(\[\s*\d+\s*\])?"),
        "attribute": re.compile(r"\battribute\s+(?:(?:lowp|mediump|highp)\s+)?\w+\s+(\w+)"),
    }

    @sp("glAttachShader", "ii", "v")
    def _(emu, prog, sh):
        emu.state.setdefault("gl_prog_shaders", {}).setdefault(prog, []).append(sh)

    def locator(kind):
        def loc(emu, prog, name):
            """Like real GL: small per-program indices, -1 for names the program's shaders don't declare."""
            g = _gl(emu)
            tables = emu.state.setdefault("gl_loc_tables", {})
            key = (kind, prog)
            if key not in tables:
                names = []
                for sh in emu.state.get("gl_prog_shaders", {}).get(prog, []):
                    src = re.sub(r"//[^\n]*|/\*.*?\*/", "", g["shaders"].get(sh, ""), flags=re.S)
                    for m in decl_re[kind].finditer(src):
                        if m.group(1) not in names:
                            names.append(m.group(1))
                tables[key] = {n: i for i, n in enumerate(names)}
            n = emu.cstr(name)
            base = n.split("[")[0]
            idx = tables[key].get(base)
            return MASK64 if idx is None else idx       # -1 when not declared
        return loc

    special["glGetUniformLocation"] = (locator("uniform"), "ip", "i")
    special["glGetAttribLocation"] = (locator("attribute"), "ip", "i")
    special["glGetError"] = ((lambda emu: 0), "", "i")

    @sp("glTexImage2D", "iiiiiiiip", "v")
    def _(emu, *a):
        return None

    @sp("glReadPixels", "iiiiiip", "v")
    def _(emu, x, y, w, h, fmt, typ, out):
        emu.w(out, b"\0" * (4 * s32(w) * s32(h)))

    for nm in import_names:
        if not nm.startswith("gl"):
            continue
        f, sig, ret = special.get(nm, ((lambda emu, *a: 0), "", "i"))

        def wrapped(emu, *a, _f=f, _nm=nm):
            _gl_count(emu, _nm)
            return _f(emu, *a)
        HLE.table[nm] = (wrapped, sig, ret)


# ============================================================================ OpenSL ES (object-model stubs)
SL_ITF_FUNCS = {
    "OBJECT": ["Realize", "Resume", "GetState", "GetInterface", "RegisterCallback", "AbortAsyncOperation",
               "Destroy", "SetPriority", "GetPriority", "SetLossOfControlInterfaces"],
    "SL_IID_ENGINE": ["CreateLEDDevice", "CreateVibraDevice", "CreateAudioPlayer", "CreateAudioRecorder",
                      "CreateMidiPlayer", "CreateListener", "Create3DGroup", "CreateOutputMix",
                      "CreateMetadataExtractor", "CreateExtensionObject", "QueryNumSupportedInterfaces",
                      "QuerySupportedInterfaces", "QueryNumSupportedExtensions", "QuerySupportedExtension",
                      "IsExtensionSupported"],
    "SL_IID_PLAY": ["SetPlayState", "GetPlayState", "GetDuration", "GetPosition", "RegisterCallback",
                    "SetCallbackEventsMask", "GetCallbackEventsMask", "SetMarkerPosition", "ClearMarkerPosition",
                    "GetMarkerPosition", "SetPositionUpdatePeriod", "GetPositionUpdatePeriod"],
    "SL_IID_ANDROIDSIMPLEBUFFERQUEUE": ["Enqueue", "Clear", "GetState", "RegisterCallback"],
    "SL_IID_BUFFERQUEUE": ["Enqueue", "Clear", "GetState", "RegisterCallback"],
    "SL_IID_VOLUME": ["SetVolumeLevel", "GetVolumeLevel", "GetMaxVolumeLevel", "SetMute", "GetMute",
                      "EnableStereoPosition", "IsEnabledStereoPosition", "SetStereoPosition", "GetStereoPosition"],
    "SL_IID_PLAYBACKRATE": ["SetRate", "GetRate", "SetPropertyConstraints", "GetProperties",
                            "GetCapabilitiesOfRate", "GetRateRange"],
    "SL_IID_ANDROIDCONFIGURATION": ["SetConfiguration", "GetConfiguration"],
}


def _sl(emu):
    return emu.state.setdefault("sl", {"vtables": {}, "objs": {}, "players": 0, "enqueued": 0})


def sl_new_itf(emu, kind, owner=None):
    st = _sl(emu)
    vt = st["vtables"].get(kind)
    if vt is None:
        funcs = SL_ITF_FUNCS[kind]
        vt = emu.alloc_data(8 * len(funcs))
        for i, f in enumerate(funcs):
            emu.w64(vt + 8 * i, emu.thunk(f"SL::{kind}::{f}"))
        st["vtables"][kind] = vt
    cell = emu.heap.malloc(16)
    emu.w64(cell, vt)
    st["objs"][cell] = {"kind": kind, "owner": owner or cell}
    return cell


def _sl_install():
    for kind, funcs in SL_ITF_FUNCS.items():
        for f in funcs:
            HLE.table[f"SL::{kind}::{f}"] = ((lambda emu, *a: 0), "", "i")
    HLE.table["SL::OBJECT::Destroy"] = ((lambda emu, *a: None), "", "v")
    HLE.table["SL::OBJECT::AbortAsyncOperation"] = ((lambda emu, *a: None), "", "v")

    def get_state(emu, self_, p):
        emu.w32(p, 2)   # SL_OBJECT_STATE_REALIZED
        return 0
    HLE.table["SL::OBJECT::GetState"] = (get_state, "pp", "i")

    def get_itf(emu, self_, iid, out):
        name = emu.state.get("sl_iids", {}).get(iid, "?")
        if name not in SL_ITF_FUNCS:
            emu.log.write(f"  SL GetInterface({name}) unsupported\n")
            return 12   # SL_RESULT_FEATURE_UNSUPPORTED
        emu.w64(out, sl_new_itf(emu, name, self_))
        return 0
    HLE.table["SL::OBJECT::GetInterface"] = (get_itf, "ppp", "i")

    def create_obj(emu, self_, out, *a):
        emu.w64(out, sl_new_itf(emu, "OBJECT"))
        return 0
    HLE.table["SL::SL_IID_ENGINE::CreateOutputMix"] = (create_obj, "pp", "i")

    def create_player(emu, self_, out, *a):
        _sl(emu)["players"] += 1
        emu.w64(out, sl_new_itf(emu, "OBJECT"))
        return 0
    HLE.table["SL::SL_IID_ENGINE::CreateAudioPlayer"] = (create_player, "pp", "i")

    def enqueue(emu, self_, buf, size):
        _sl(emu)["enqueued"] += 1
        return 0
    for k in ("SL_IID_ANDROIDSIMPLEBUFFERQUEUE", "SL_IID_BUFFERQUEUE"):
        HLE.table[f"SL::{k}::Enqueue"] = (enqueue, "ppi", "i")
        HLE.table[f"SL::{k}::GetState"] = ((lambda emu, s, p: (emu.w(p, b"\0" * 8), 0)[1]), "pp", "i")

    def get_play_state(emu, self_, p):
        emu.w32(p, 1)
        return 0
    HLE.table["SL::SL_IID_PLAY::GetPlayState"] = (get_play_state, "pp", "i")

    def max_vol(emu, self_, p):
        emu.w(p, b"\0\0")
        return 0
    HLE.table["SL::SL_IID_VOLUME::GetMaxVolumeLevel"] = (max_vol, "pp", "i")


_sl_install()


@fn("slCreateEngine", sig="pipipp")
def _sl_create_engine(emu, out, nopts, opts, nitf, ids, req):
    emu.w64(out, sl_new_itf(emu, "OBJECT"))
    return 0


# ============================================================================ Sakasho SDK
# Unimplemented Sakasho API calls fall through to the generic "UNIMPL -> return 0" path and are logged.


# ============================================================================ activity bootstrap
def build_activity(emu, cfg):
    j = emu.state.get("jni") or JNI(emu)
    emu.state["cfg"] = cfg
    emu.state["assets"] = ApkAssets(cfg["apks"])
    emu.log.write(f"asset index: {len(emu.state['assets'].entries)} entries\n")
    act_obj = JObj(ACT)
    callbacks = emu.alloc_data(16 * 8)
    act = emu.alloc_data(80)
    emu.w64(act + 0, callbacks)
    emu.w64(act + 8, j.vm)
    emu.w64(act + 16, j.env)
    emu.w64(act + 24, j.new(act_obj))
    emu.w64(act + 32, emu.new_cstr(f"/data/user/0/{PKG}/files"))
    emu.w64(act + 40, emu.new_cstr(f"/storage/emulated/0/Android/data/{PKG}/files"))
    emu.w32(act + 48, 28)
    emu.w64(act + 56, 0)
    emu.w64(act + 64, emu.alloc_data(16))     # AAssetManager*
    emu.w64(act + 72, emu.new_cstr(f"/storage/emulated/0/Android/obb/{PKG}"))
    emu.state["activity"] = act
    emu.state["window"] = emu.alloc_data(64)
    iq = InputQueue(emu.alloc_data(64))
    emu.state["input_queue"] = iq
    return act


CB = {"onStart": 0, "onResume": 1, "onSaveInstanceState": 2, "onPause": 3, "onStop": 4, "onDestroy": 5,
      "onWindowFocusChanged": 6, "onNativeWindowCreated": 7, "onNativeWindowResized": 8,
      "onNativeWindowRedrawNeeded": 9, "onNativeWindowDestroyed": 10, "onInputQueueCreated": 11,
      "onInputQueueDestroyed": 12, "onContentRectChanged": 13, "onConfigurationChanged": 14, "onLowMemory": 15}


def queue_lifecycle(emu, libgk, main):
    s = emu.sched
    act = emu.state["activity"]

    def cb(name, *extra):
        def make():
            f = emu.r64(emu.r64(act) + 8 * CB[name])
            return f, [act, *extra]
        return make

    s.queue_call(main, lambda: (libgk.exports["ANativeActivity_onCreate"], [act, 0, 0]))
    s.queue_call(main, cb("onStart"))
    s.queue_call(main, cb("onResume"))
    s.queue_call(main, cb("onInputQueueCreated", emu.state["input_queue"].ptr))
    s.queue_call(main, cb("onNativeWindowCreated", emu.state["window"]))
    s.queue_call(main, cb("onWindowFocusChanged", 1))
