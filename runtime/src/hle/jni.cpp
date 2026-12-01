#include "hle/jni.h"

#include <cstdlib>
#include <cstring>

#include "core/cpu.h"
#include "core/hle.h"
#include "core/log.h"
#include "core/runtime.h"

namespace m72::jni {

// ================================================================================ object model
static std::mutex g_tables_mu;
static std::unordered_map<std::string, JavaFn>& java_table() {
    static std::unordered_map<std::string, JavaFn> t;
    return t;
}
static std::unordered_map<std::string, Value>& static_fields() {
    static std::unordered_map<std::string, Value> t;
    return t;
}
static std::unordered_map<std::string, Ref>& classes() {
    static std::unordered_map<std::string, Ref> t;
    return t;
}
// Minimal class hierarchy used for method lookup.
static const std::unordered_map<std::string, std::string> kSuper = {
    {"local/mediav/MyNativeActivity", "android/app/NativeActivity"},
    {"android/app/NativeActivity", "android/app/Activity"},
    {"android/app/Activity", "android/content/Context"},
    {"android/content/Context", "java/lang/Object"},
};

Ref make_string(std::string s) {
    auto o = std::make_shared<Object>();
    o->cls = "java/lang/String";
    o->str = std::move(s);
    return o;
}
Ref make_object(std::string cls) {
    auto o = std::make_shared<Object>();
    o->cls = std::move(cls);
    return o;
}
Ref class_object(const std::string& name) {
    std::lock_guard lk(g_tables_mu);
    auto& r = classes()[name];
    if (!r) {
        r = make_object("java/lang/Class");
        r->str = name;
    }
    return r;
}
void register_java(const std::string& key, JavaFn fn) { java_table()[key] = std::move(fn); }
void register_static_field(const std::string& cls, const std::string& name, Value v) {
    static_fields()[cls + "." + name] = std::move(v);
}

void parse_signature(const std::string& sig, std::vector<std::string>& params, std::string& ret) {
    params.clear();
    std::size_t i = 1;
    while (i < sig.size() && sig[i] != ')') {
        std::size_t j = i;
        while (sig[j] == '[') ++j;
        if (sig[j] == 'L') j = sig.find(';', j);
        params.push_back(sig.substr(i, j - i + 1));
        i = j + 1;
    }
    ret = i + 1 < sig.size() ? sig.substr(i + 1) : "V";
}

// ================================================================================ Jni
Jni& Jni::get() {
    static Jni j;
    return j;
}

static const char* const kInvokeNames[] = {"reserved0", "reserved1", "reserved2", "DestroyJavaVM",
                                           "AttachCurrentThread", "DetachCurrentThread", "GetEnv",
                                           "AttachCurrentThreadAsDaemon"};

static std::vector<std::string> env_function_names() {
    static const char* T9[] = {"Object", "Boolean", "Byte", "Char", "Short", "Int", "Long", "Float", "Double"};
    static const char* P8[] = {"Boolean", "Byte", "Char", "Short", "Int", "Long", "Float", "Double"};
    std::vector<std::string> n = {"reserved0", "reserved1", "reserved2", "reserved3", "GetVersion", "DefineClass",
        "FindClass", "FromReflectedMethod", "FromReflectedField", "ToReflectedMethod", "GetSuperclass",
        "IsAssignableFrom", "ToReflectedField", "Throw", "ThrowNew", "ExceptionOccurred", "ExceptionDescribe",
        "ExceptionClear", "FatalError", "PushLocalFrame", "PopLocalFrame", "NewGlobalRef", "DeleteGlobalRef",
        "DeleteLocalRef", "IsSameObject", "NewLocalRef", "EnsureLocalCapacity", "AllocObject", "NewObject",
        "NewObjectV", "NewObjectA", "GetObjectClass", "IsInstanceOf", "GetMethodID"};
    auto calls = [&](const char* prefix) {
        for (const char* t : T9) for (const char* v : {"", "V", "A"}) n.push_back(std::string(prefix) + t + "Method" + v);
        for (const char* v : {"", "V", "A"}) n.push_back(std::string(prefix) + "VoidMethod" + v);
    };
    calls("Call");
    calls("CallNonvirtual");
    n.push_back("GetFieldID");
    for (const char* t : T9) n.push_back(std::string("Get") + t + "Field");
    for (const char* t : T9) n.push_back(std::string("Set") + t + "Field");
    n.push_back("GetStaticMethodID");
    calls("CallStatic");
    n.push_back("GetStaticFieldID");
    for (const char* t : T9) n.push_back(std::string("GetStatic") + t + "Field");
    for (const char* t : T9) n.push_back(std::string("SetStatic") + t + "Field");
    for (const char* s : {"NewString", "GetStringLength", "GetStringChars", "ReleaseStringChars", "NewStringUTF",
                          "GetStringUTFLength", "GetStringUTFChars", "ReleaseStringUTFChars", "GetArrayLength",
                          "NewObjectArray", "GetObjectArrayElement", "SetObjectArrayElement"})
        n.push_back(s);
    for (const char* f : {"New%sArray", "Get%sArrayElements", "Release%sArrayElements", "Get%sArrayRegion", "Set%sArrayRegion"})
        for (const char* p : P8) {
            char buf[64];
            std::snprintf(buf, sizeof buf, f, p);
            n.push_back(buf);
        }
    for (const char* s : {"RegisterNatives", "UnregisterNatives", "MonitorEnter", "MonitorExit", "GetJavaVM",
                          "GetStringRegion", "GetStringUTFRegion", "GetPrimitiveArrayCritical",
                          "ReleasePrimitiveArrayCritical", "GetStringCritical", "ReleaseStringCritical",
                          "NewWeakGlobalRef", "DeleteWeakGlobalRef", "ExceptionCheck", "NewDirectByteBuffer",
                          "GetDirectBufferAddress", "GetDirectBufferCapacity", "GetObjectRefType"})
        n.push_back(s);
    return n;
}

void Jni::init(GuestMemory& mem) {
    auto names = env_function_names();
    if (names.size() != 233) LOG_E("JNI table has %zu entries (expected 233)", names.size());
    const gaddr table = mem.alloc_data(8 * names.size());
    for (std::size_t i = 0; i < names.size(); ++i) mem.w64(table + 8 * i, rt().thunk("JNI::" + names[i]));
    env_ = mem.alloc_data(16);
    mem.w64(env_, table);
    const gaddr itab = mem.alloc_data(8 * std::size(kInvokeNames));
    for (std::size_t i = 0; i < std::size(kInvokeNames); ++i)
        mem.w64(itab + 8 * i, rt().thunk(std::string("JVM::") + kInvokeNames[i]));
    vm_ = mem.alloc_data(16);
    mem.w64(vm_, itab);
    activity = make_object("local/mediav/MyNativeActivity");
}

std::uint64_t Jni::handle_of(const Ref& r) {
    if (!r) return 0;
    std::lock_guard lk(mu);
    auto it = handle_by_obj_.find(r.get());
    if (it != handle_by_obj_.end()) {
        ++handles_[it->second].refs;
        return it->second;
    }
    const std::uint64_t h = 0x7A000000ull + 0x10ull * ++handles_made_;
    // Classes are canonical and live for the whole run, and the activity's handle is written into
    // ANativeActivity.clazz: keep those handles fixed.
    handles_[h] = Handle{r, 1, r->cls == "java/lang/Class" || r == activity};
    handle_by_obj_[r.get()] = h;
    return h;
}

Ref Jni::deref(std::uint64_t h) {
    std::lock_guard lk(mu);
    auto it = handles_.find(h);
    if (it != handles_.end()) return it->second.obj;
    if (h >= 0x7A000000ull && h <= 0x7A000000ull + 0x10ull * handles_made_) {   // one of ours, released since
        static int warned = 0;
        if (warned++ < 5) LOG_W("JNI: the game used reference %#llx after releasing it", (unsigned long long)h);
    }
    return nullptr;
}

void Jni::add_ref(std::uint64_t h) {
    std::lock_guard lk(mu);
    auto it = handles_.find(h);
    if (it != handles_.end()) ++it->second.refs;
}

void Jni::release(std::uint64_t h) {
    Ref gone;   // destroyed after the lock is dropped
    {
        std::lock_guard lk(mu);
        auto it = handles_.find(h);
        if (it == handles_.end() || it->second.pinned) return;
        if (it->second.refs > 1) {
            --it->second.refs;
            return;
        }
        gone = std::move(it->second.obj);
        handle_by_obj_.erase(gone.get());
        handles_.erase(it);
    }
}

void Jni::pin(std::uint64_t h) {
    std::lock_guard lk(mu);
    auto it = handles_.find(h);
    if (it != handles_.end()) it->second.pinned = true;
}

std::size_t Jni::live_handles() {
    std::lock_guard lk(mu);
    return handles_.size();
}

// Local references of the calling thread that it has not deleted yet (pinned handles are not listed:
// they never go away). Dropped by DetachCurrentThread, or when the thread ends.
namespace {
struct Locals {
    std::vector<std::uint64_t> v;
    ~Locals() {
        for (const std::uint64_t h : v) Jni::get().release(h);
    }
};
thread_local Locals t_locals;
}  // namespace

std::uint64_t Jni::local(const Ref& r) {
    const std::uint64_t h = handle_of(r);
    if (!h) return 0;
    {
        std::lock_guard lk(mu);
        auto it = handles_.find(h);
        if (it == handles_.end() || it->second.pinned) return h;
    }
    t_locals.v.push_back(h);
    return h;
}

void Jni::new_local(std::uint64_t h) {
    bool counted = false;
    {
        std::lock_guard lk(mu);
        auto it = handles_.find(h);
        if (it != handles_.end() && !it->second.pinned) {
            ++it->second.refs;
            counted = true;
        }
    }
    if (counted) t_locals.v.push_back(h);
}

void Jni::delete_local(std::uint64_t h) {
    auto& v = t_locals.v;
    for (std::size_t i = v.size(); i-- > 0;) {
        if (v[i] == h) {
            v.erase(v.begin() + static_cast<std::ptrdiff_t>(i));
            break;
        }
    }
    release(h);   // (also a reference made on another thread: as before)
}

void Jni::drop_locals() {
    std::vector<std::uint64_t> v;
    v.swap(t_locals.v);
    for (const std::uint64_t h : v) release(h);
}

std::uint64_t Jni::method_id(const std::string& cls, const std::string& name, const std::string& sig, bool st) {
    std::lock_guard lk(mu);
    const std::string key = cls + "." + name + sig + (st ? "#s" : "");
    auto it = method_index_.find(key);
    if (it != method_index_.end()) return it->second;
    methods_.push_back({cls, name, sig, st});
    const std::uint64_t id = 0x7B000000ull + 0x10ull * methods_.size();
    method_index_[key] = id;
    return id;
}

std::uint64_t Jni::field_id(const std::string& cls, const std::string& name, const std::string& sig, bool st) {
    std::lock_guard lk(mu);
    const std::string key = cls + "." + name + ":" + sig + (st ? "#s" : "");
    auto it = field_index_.find(key);
    if (it != field_index_.end()) return it->second;
    fields_.push_back({cls, name, sig, st});
    const std::uint64_t id = 0x7C000000ull + 0x10ull * fields_.size();
    field_index_[key] = id;
    return id;
}

const Jni::Member* Jni::method(std::uint64_t id) {
    std::lock_guard lk(mu);
    const std::size_t i = static_cast<std::size_t>((id - 0x7B000000ull) / 0x10);
    return (i >= 1 && i <= methods_.size()) ? &methods_[i - 1] : nullptr;
}

const Jni::Member* Jni::field(std::uint64_t id) {
    std::lock_guard lk(mu);
    const std::size_t i = static_cast<std::size_t>((id - 0x7C000000ull) / 0x10);
    return (i >= 1 && i <= fields_.size()) ? &fields_[i - 1] : nullptr;
}

Value Jni::invoke(std::uint64_t self_h, std::uint64_t mid, std::vector<Value>& args) {
    const Member* m = method(mid);
    if (!m) return {};
    Ref self = m->is_static ? nullptr : deref(self_h);
    std::string cls = (self && self->cls != "java/lang/Class") ? self->cls : m->cls;
    const JavaFn* fn = nullptr;
    for (std::string c = cls; !c.empty() && !fn;) {
        auto& t = java_table();
        auto it = t.find(c + "." + m->name + m->sig);
        if (it == t.end()) it = t.find(c + "." + m->name);
        if (it != t.end()) fn = &it->second;
        auto s = kSuper.find(c);
        c = s == kSuper.end() ? "" : s->second;
    }
    if (!fn) {
        const std::string key = cls + "." + m->name + m->sig;
        if (unknown_calls[key]++ < 2) LOG_W("JAVA unimplemented: %s", key.c_str());
        return {};
    }
    try {
        return (*fn)(self.get(), args);
    } catch (const Throw& t) {
        pending = make_object(t.cls);
        pending->str = t.msg;
        return {};
    }
}

}  // namespace m72::jni

// ================================================================================ JNIEnv functions
using namespace m72;
using namespace m72::jni;

namespace {
Jni& J() { return Jni::get(); }

std::string class_name_of(std::uint64_t h) {
    Ref o = J().deref(h);
    if (!o) return "";
    return o->cls == "java/lang/Class" ? o->str : o->cls;
}

// Read arguments for a Java call from a source (varargs/va_list: floats promoted to double).
struct ArrayArgs final : ArgSource {
    GuestMemory& mem;
    gaddr p;
    ArrayArgs(GuestMemory& m, gaddr a) : mem(m), p(a) {}
    std::uint64_t next_int() override { auto v = mem.r64(p); p += 8; return v; }
    double next_double() override { double d = mem.read<double>(p); p += 8; return d; }
    float next_float() { float f = mem.read<float>(p); p += 8; return f; }
};

std::vector<Value> read_args(std::uint64_t mid, ArgSource& src, bool jvalue_array) {
    std::vector<Value> out;
    const auto* m = J().method(mid);
    if (!m) return out;
    std::vector<std::string> params;
    std::string ret;
    parse_signature(m->sig, params, ret);
    for (auto& p : params) {
        if (p == "F" && jvalue_array) out.push_back(Value::D(static_cast<ArrayArgs&>(src).next_float()));
        else if (p == "F" || p == "D") out.push_back(Value::D(src.next_double()));
        else if (p[0] == 'L' || p[0] == '[') out.push_back(Value::O(J().deref(src.next_int())));
        else if (p == "J") out.push_back(Value::I(static_cast<std::int64_t>(src.next_int())));
        else if (p == "Z") out.push_back(Value::I(static_cast<std::int64_t>(src.next_int() & 0xFF)));
        else out.push_back(Value::I(static_cast<std::int32_t>(src.next_int())));
    }
    return out;
}

void return_value(CallCtx& c, char kind, const Value& v) {
    switch (kind) {
    case 'V': return;
    case 'F': return c.ret_f(static_cast<float>(v.d));
    case 'D': return c.ret_d(v.d);
    case 'O': return c.ret(J().local(v.obj));
    default: return c.ret(static_cast<std::uint64_t>(v.i));
    }
}

// Variant: 0 = varargs, 1 = va_list, 2 = jvalue*.  Mode: 0 = virtual (env,obj,mid), 1 = nonvirtual
// (env,obj,cls,mid), 2 = static (env,cls,mid).
template <char Kind, int Mode, int Variant>
void call_method(CallCtx& c) {
    const int mid_index = Mode == 1 ? 3 : 2;
    const std::uint64_t self = Mode == 2 ? 0 : c.x(1);
    const std::uint64_t mid = c.x(mid_index);
    std::vector<Value> args;
    if constexpr (Variant == 0) {
        VarArgs va(c, mid_index + 1, 0);
        args = read_args(mid, va, false);
    } else if constexpr (Variant == 1) {
        VaList va(c.mem, c.x(mid_index + 1));
        args = read_args(mid, va, false);
    } else {
        ArrayArgs aa(c.mem, c.x(mid_index + 1));
        args = read_args(mid, aa, true);
    }
    return_value(c, Kind, J().invoke(self, mid, args));
}

template <char Kind, int Mode>
void register_call_family(const char* prefix, const char* type) {
    hle_register((std::string("JNI::") + prefix + type + "Method").c_str(), &call_method<Kind, Mode, 0>);
    hle_register((std::string("JNI::") + prefix + type + "MethodV").c_str(), &call_method<Kind, Mode, 1>);
    hle_register((std::string("JNI::") + prefix + type + "MethodA").c_str(), &call_method<Kind, Mode, 2>);
}

template <int Mode>
void register_all_calls(const char* prefix) {
    register_call_family<'O', Mode>(prefix, "Object");
    register_call_family<'I', Mode>(prefix, "Boolean");
    register_call_family<'I', Mode>(prefix, "Byte");
    register_call_family<'I', Mode>(prefix, "Char");
    register_call_family<'I', Mode>(prefix, "Short");
    register_call_family<'I', Mode>(prefix, "Int");
    register_call_family<'I', Mode>(prefix, "Long");
    register_call_family<'F', Mode>(prefix, "Float");
    register_call_family<'D', Mode>(prefix, "Double");
    register_call_family<'V', Mode>(prefix, "Void");
}

struct RegisterCalls {
    RegisterCalls() {
        register_all_calls<0>("Call");
        register_all_calls<1>("CallNonvirtual");
        register_all_calls<2>("CallStatic");
    }
} g_register_calls;
}  // namespace

HLE_NAMED(jni_GetVersion, "JNI::GetVersion") { c.ret(0x00010006); }
HLE_NAMED(jni_FindClass, "JNI::FindClass") {
    std::string n(c.str(1));
    for (auto& ch : n) if (ch == '.') ch = '/';
    c.ret(J().local(class_object(n)));
}
HLE_NAMED(jni_GetSuperclass, "JNI::GetSuperclass") {
    static const std::unordered_map<std::string, std::string> sup = {
        {"local/mediav/MyNativeActivity", "android/app/NativeActivity"}};
    auto it = sup.find(class_name_of(c.x(1)));
    c.ret(it == sup.end() ? 0 : J().local(class_object(it->second)));
}
HLE_NAMED(jni_IsAssignableFrom, "JNI::IsAssignableFrom") { c.ret(1); }
// A handle stands for all references to its object (see Jni::handle_of), so New*Ref returns the same
// handle with one more reference and Delete*Ref drops one. The game deletes the local reference of
// every text bitmap and string it gets; before references were counted, those all stayed alive.
HLE_NAMED(jni_NewGlobalRef, "JNI::NewGlobalRef") { J().add_ref(c.x(1)); c.ret(c.x(1)); }
HLE_NAMED(jni_NewLocalRef, "JNI::NewLocalRef") { J().new_local(c.x(1)); c.ret(c.x(1)); }
HLE_NAMED(jni_NewWeakGlobalRef, "JNI::NewWeakGlobalRef") { J().add_ref(c.x(1)); c.ret(c.x(1)); }
HLE_NAMED(jni_PopLocalFrame, "JNI::PopLocalFrame") { c.ret(c.x(1)); }
HLE_NAMED(jni_DeleteGlobalRef, "JNI::DeleteGlobalRef") { J().release(c.x(1)); }
HLE_NAMED(jni_DeleteLocalRef, "JNI::DeleteLocalRef") { J().delete_local(c.x(1)); }
HLE_NAMED(jni_DeleteWeakGlobalRef, "JNI::DeleteWeakGlobalRef") { J().release(c.x(1)); }
HLE_NAMED(jni_PushLocalFrame, "JNI::PushLocalFrame") { c.ret(0); }
HLE_NAMED(jni_EnsureLocalCapacity, "JNI::EnsureLocalCapacity") { c.ret(0); }
HLE_NAMED(jni_IsSameObject, "JNI::IsSameObject") { c.ret(c.x(1) == c.x(2) ? 1 : 0); }
HLE_NAMED(jni_GetObjectRefType, "JNI::GetObjectRefType") { c.ret(2); }
HLE_NAMED(jni_ExceptionCheck, "JNI::ExceptionCheck") { c.ret(J().pending ? 1 : 0); }
HLE_NAMED(jni_ExceptionOccurred, "JNI::ExceptionOccurred") { c.ret(J().local(J().pending)); }
HLE_NAMED(jni_ExceptionClear, "JNI::ExceptionClear") { J().pending.reset(); }
HLE_NAMED(jni_ExceptionDescribe, "JNI::ExceptionDescribe") {}
HLE_NAMED(jni_MonitorEnter, "JNI::MonitorEnter") { c.ret(0); }
HLE_NAMED(jni_MonitorExit, "JNI::MonitorExit") { c.ret(0); }
HLE_NAMED(jni_FatalError, "JNI::FatalError") {
    LOG_E("JNI FatalError: %s", std::string(c.str(1)).c_str());
    c.cpu.raise_fault("JNI FatalError", 0);
}
HLE_NAMED(jni_GetObjectClass, "JNI::GetObjectClass") {
    Ref o = J().deref(c.x(1));
    c.ret(J().local(class_object(o ? o->cls : "java/lang/Object")));
}
HLE_NAMED(jni_IsInstanceOf, "JNI::IsInstanceOf") {
    Ref o = J().deref(c.x(1));
    c.ret(o && o->cls == class_name_of(c.x(2)) ? 1 : 0);
}
HLE_NAMED(jni_GetMethodID, "JNI::GetMethodID") {
    c.ret(J().method_id(class_name_of(c.x(1)), std::string(c.str(2)), std::string(c.str(3)), false));
}
HLE_NAMED(jni_GetStaticMethodID, "JNI::GetStaticMethodID") {
    c.ret(J().method_id(class_name_of(c.x(1)), std::string(c.str(2)), std::string(c.str(3)), true));
}
HLE_NAMED(jni_GetFieldID, "JNI::GetFieldID") {
    c.ret(J().field_id(class_name_of(c.x(1)), std::string(c.str(2)), std::string(c.str(3)), false));
}
HLE_NAMED(jni_GetStaticFieldID, "JNI::GetStaticFieldID") {
    c.ret(J().field_id(class_name_of(c.x(1)), std::string(c.str(2)), std::string(c.str(3)), true));
}
HLE_NAMED(jni_GetStaticObjectField, "JNI::GetStaticObjectField") {
    const auto* f = J().field(c.x(2));
    if (!f) return c.ret(0);
    auto it = static_fields().find(f->cls + "." + f->name);
    if (it == static_fields().end()) LOG_W("JAVA static field unknown: %s.%s", f->cls.c_str(), f->name.c_str());
    c.ret(it == static_fields().end() ? 0 : J().local(it->second.obj));
}
HLE_NAMED(jni_GetStaticIntField, "JNI::GetStaticIntField") {
    const auto* f = J().field(c.x(2));
    auto it = f ? static_fields().find(f->cls + "." + f->name) : static_fields().end();
    c.ret(it == static_fields().end() ? 0 : static_cast<std::uint64_t>(it->second.i));
}
HLE_NAMED(jni_GetObjectField, "JNI::GetObjectField") {
    Ref o = J().deref(c.x(1));
    const auto* f = J().field(c.x(2));
    if (!o || !f) return c.ret(0);
    auto it = o->fields.find(f->name);
    c.ret(it == o->fields.end() ? 0 : J().local(it->second.obj));
}
HLE_NAMED(jni_GetIntField, "JNI::GetIntField") {
    Ref o = J().deref(c.x(1));
    const auto* f = J().field(c.x(2));
    if (!o || !f) return c.ret(0);
    auto it = o->fields.find(f->name);
    c.ret(it == o->fields.end() ? 0 : static_cast<std::uint64_t>(it->second.i));
}
HLE_NAMED(jni_NewStringUTF, "JNI::NewStringUTF") {
    c.ret(c.x(1) ? J().local(make_string(std::string(c.str(1)))) : 0);
}
HLE_NAMED(jni_GetStringUTFChars, "JNI::GetStringUTFChars") {
    Ref o = J().deref(c.x(1));
    if (c.x(2)) c.mem.write<std::uint8_t>(c.x(2), 1);
    c.ret(c.mem.new_cstr(o ? o->str : ""));
}
HLE_NAMED(jni_ReleaseStringUTFChars, "JNI::ReleaseStringUTFChars") { c.mem.heap().free(c.x(2)); }
HLE_NAMED(jni_GetStringUTFLength, "JNI::GetStringUTFLength") {
    Ref o = J().deref(c.x(1));
    c.ret(o ? o->str.size() : 0);
}
HLE_NAMED(jni_GetArrayLength, "JNI::GetArrayLength") {
    Ref o = J().deref(c.x(1));
    if (!o) return c.ret(0);
    if (o->cls.size() > 1 && (o->cls[1] == 'L' || o->cls[1] == '[')) return c.ret(o->elems.size());
    static const std::unordered_map<char, int> esz = {{'Z', 1}, {'B', 1}, {'C', 2}, {'S', 2}, {'I', 4},
                                                     {'J', 8}, {'F', 4}, {'D', 8}};
    auto it = esz.find(o->cls.size() > 1 ? o->cls[1] : 'B');
    c.ret(o->bytes.size() / (it == esz.end() ? 1 : static_cast<std::size_t>(it->second)));
}
HLE_NAMED(jni_RegisterNatives, "JNI::RegisterNatives") {
    const std::string cls = class_name_of(c.x(1));
    for (int i = 0; i < c.i32(3); ++i) {
        const gaddr m = c.x(2) + 24ull * static_cast<unsigned>(i);
        LOG_I("RegisterNatives %s.%s%s -> %s", cls.c_str(), std::string(c.mem.cstr(c.mem.r64(m))).c_str(),
              std::string(c.mem.cstr(c.mem.r64(m + 8))).c_str(), c.rt.sym(c.mem.r64(m + 16)).c_str());
    }
    c.ret(0);
}
HLE_NAMED(jni_GetJavaVM, "JNI::GetJavaVM") { c.mem.w64(c.x(1), J().vm()); c.ret(0); }

HLE_NAMED(jvm_GetEnv, "JVM::GetEnv") { c.mem.w64(c.x(1), J().env()); c.ret(0); }
HLE_NAMED(jvm_AttachCurrentThread, "JVM::AttachCurrentThread") { c.mem.w64(c.x(1), J().env()); c.ret(0); }
HLE_NAMED(jvm_AttachCurrentThreadAsDaemon, "JVM::AttachCurrentThreadAsDaemon") { c.mem.w64(c.x(1), J().env()); c.ret(0); }
// Like ART: detaching frees every local reference the thread still holds. The game relies on it -
// its helpers delete some of their locals (a text bitmap) and leave the rest (the strings) to this.
HLE_NAMED(jvm_DetachCurrentThread, "JVM::DetachCurrentThread") { J().drop_locals(); c.ret(0); }

// ================================================================================ strings, arrays, objects, fields
namespace {
int elem_size(char t) {
    switch (t) {
    case 'Z': case 'B': return 1;
    case 'C': case 'S': return 2;
    case 'I': case 'F': return 4;
    default: return 8;   // J, D
    }
}

std::u16string to_utf16(const std::string& s) {
    std::u16string out;
    for (std::size_t i = 0; i < s.size();) {
        const auto b = static_cast<std::uint8_t>(s[i]);
        std::uint32_t cp;
        int n;
        if (b < 0x80) { cp = b; n = 1; }
        else if ((b & 0xE0) == 0xC0) { cp = b & 0x1F; n = 2; }
        else if ((b & 0xF0) == 0xE0) { cp = b & 0x0F; n = 3; }
        else { cp = b & 0x07; n = 4; }
        for (int k = 1; k < n && i + static_cast<std::size_t>(k) < s.size(); ++k)
            cp = (cp << 6) | (static_cast<std::uint8_t>(s[i + static_cast<std::size_t>(k)]) & 0x3F);
        i += static_cast<std::size_t>(n);
        if (cp >= 0x10000) {
            cp -= 0x10000;
            out.push_back(static_cast<char16_t>(0xD800 + (cp >> 10)));
            out.push_back(static_cast<char16_t>(0xDC00 + (cp & 0x3FF)));
        } else out.push_back(static_cast<char16_t>(cp));
    }
    return out;
}

std::string from_utf16(const char16_t* p, std::size_t n) {
    std::string out;
    for (std::size_t i = 0; i < n; ++i) {
        std::uint32_t cp = p[i];
        if (cp >= 0xD800 && cp < 0xDC00 && i + 1 < n) cp = 0x10000 + ((cp - 0xD800) << 10) + (p[++i] - 0xDC00u);
        if (cp < 0x80) out += static_cast<char>(cp);
        else if (cp < 0x800) {
            out += static_cast<char>(0xC0 | (cp >> 6));
            out += static_cast<char>(0x80 | (cp & 0x3F));
        } else if (cp < 0x10000) {
            out += static_cast<char>(0xE0 | (cp >> 12));
            out += static_cast<char>(0x80 | ((cp >> 6) & 0x3F));
            out += static_cast<char>(0x80 | (cp & 0x3F));
        } else {
            out += static_cast<char>(0xF0 | (cp >> 18));
            out += static_cast<char>(0x80 | ((cp >> 12) & 0x3F));
            out += static_cast<char>(0x80 | ((cp >> 6) & 0x3F));
            out += static_cast<char>(0x80 | (cp & 0x3F));
        }
    }
    return out;
}

std::mutex g_elems_mu;
std::unordered_map<gaddr, Ref> g_elems;   // guest copy -> array object

template <char T>
void new_array(CallCtx& c) {
    auto o = make_object(std::string("[") + T);
    o->bytes.assign(static_cast<std::size_t>(c.i32(1)) * static_cast<std::size_t>(elem_size(T)), 0);
    c.ret(J().local(o));
}
template <char T>
void get_elements(CallCtx& c) {
    Ref o = J().deref(c.x(1));
    if (!o) return c.ret(0);
    const gaddr p = c.mem.heap().alloc(o->bytes.empty() ? 8 : o->bytes.size());
    c.mem.copy_in(p, o->bytes.data(), o->bytes.size());
    if (c.x(2)) c.mem.write<std::uint8_t>(c.x(2), 1);
    std::lock_guard lk(g_elems_mu);
    g_elems[p] = o;
    c.ret(p);
}
template <char T>
void release_elements(CallCtx& c) {
    const gaddr p = c.x(2);
    const int mode = c.i32(3);
    Ref o;
    {
        std::lock_guard lk(g_elems_mu);
        auto it = g_elems.find(p);
        if (it == g_elems.end()) return;
        o = it->second;
        if (mode != 1) g_elems.erase(it);   // JNI_COMMIT keeps the buffer
    }
    if (mode != 2) c.mem.copy_out(o->bytes.data(), p, o->bytes.size());   // JNI_ABORT discards
    if (mode != 1) c.mem.heap().free(p);
}
template <char T>
void get_region(CallCtx& c) {
    Ref o = J().deref(c.x(1));
    if (!o) return;
    const std::size_t es = static_cast<std::size_t>(elem_size(T));
    const std::size_t start = static_cast<std::size_t>(c.i32(2)) * es, n = static_cast<std::size_t>(c.i32(3)) * es;
    if (start + n <= o->bytes.size()) c.mem.copy_in(c.x(4), o->bytes.data() + start, n);
}
template <char T>
void set_region(CallCtx& c) {
    Ref o = J().deref(c.x(1));
    if (!o) return;
    const std::size_t es = static_cast<std::size_t>(elem_size(T));
    const std::size_t start = static_cast<std::size_t>(c.i32(2)) * es, n = static_cast<std::size_t>(c.i32(3)) * es;
    if (start + n <= o->bytes.size()) c.mem.copy_out(o->bytes.data() + start, c.x(4), n);
}

template <char T>
void register_prim(const char* name) {
    const std::string p = name;
    hle_register(("JNI::New" + p + "Array").c_str(), &new_array<T>);
    hle_register(("JNI::Get" + p + "ArrayElements").c_str(), &get_elements<T>);
    hle_register(("JNI::Release" + p + "ArrayElements").c_str(), &release_elements<T>);
    hle_register(("JNI::Get" + p + "ArrayRegion").c_str(), &get_region<T>);
    hle_register(("JNI::Set" + p + "ArrayRegion").c_str(), &set_region<T>);
}

Value field_value(CallCtx& c, bool is_static) {
    const auto* f = J().field(c.x(2));
    if (!f) return {};
    if (is_static) {
        auto it = static_fields().find(f->cls + "." + f->name);
        if (it == static_fields().end()) {
            LOG_W("JAVA static field unknown: %s.%s", f->cls.c_str(), f->name.c_str());
            return {};
        }
        return it->second;
    }
    Ref o = J().deref(c.x(1));
    if (!o) return {};
    auto it = o->fields.find(f->name);
    return it == o->fields.end() ? Value{} : it->second;
}
template <char K, bool Static>
void get_field(CallCtx& c) {
    const Value v = field_value(c, Static);
    if constexpr (K == 'F') c.ret_f(static_cast<float>(v.d));
    else if constexpr (K == 'D') c.ret_d(v.d);
    else if constexpr (K == 'O') c.ret(J().local(v.obj));
    else c.ret(static_cast<std::uint64_t>(v.i));
}
template <char K, bool Static>
void set_field(CallCtx& c) {
    const auto* f = J().field(c.x(2));
    if (!f) return;
    Value v;
    if constexpr (K == 'F') v = Value::D(c.f(0));
    else if constexpr (K == 'D') v = Value::D(c.d(0));
    else if constexpr (K == 'O') v = Value::O(J().deref(c.x(3)));
    else v = Value::I(static_cast<std::int64_t>(c.x(3)));
    if (Static) static_fields()[f->cls + "." + f->name] = v;
    else if (Ref o = J().deref(c.x(1))) o->fields[f->name] = v;
}
template <char K>
void register_fields(const char* type) {
    const std::string t = type;
    hle_register(("JNI::Get" + t + "Field").c_str(), &get_field<K, false>);
    hle_register(("JNI::GetStatic" + t + "Field").c_str(), &get_field<K, true>);
    hle_register(("JNI::Set" + t + "Field").c_str(), &set_field<K, false>);
    hle_register(("JNI::SetStatic" + t + "Field").c_str(), &set_field<K, true>);
}

void new_object_common(CallCtx& c, std::vector<Value> args) {
    auto o = make_object(class_name_of(c.x(1)));
    const std::uint64_t h = J().local(o);
    J().invoke(h, c.x(2), args);   // constructor model, if any
    c.ret(h);
}

struct RegisterArrays {
    RegisterArrays() {
        register_prim<'Z'>("Boolean");
        register_prim<'B'>("Byte");
        register_prim<'C'>("Char");
        register_prim<'S'>("Short");
        register_prim<'I'>("Int");
        register_prim<'J'>("Long");
        register_prim<'F'>("Float");
        register_prim<'D'>("Double");
        hle_register("JNI::GetPrimitiveArrayCritical", &get_elements<'B'>);
        hle_register("JNI::ReleasePrimitiveArrayCritical", &release_elements<'B'>);
        register_fields<'O'>("Object");
        register_fields<'I'>("Boolean");
        register_fields<'I'>("Byte");
        register_fields<'I'>("Char");
        register_fields<'I'>("Short");
        register_fields<'I'>("Int");
        register_fields<'I'>("Long");
        register_fields<'F'>("Float");
        register_fields<'D'>("Double");
    }
} g_register_arrays;
}  // namespace

HLE_NAMED(jni_NewString, "JNI::NewString") {
    c.ret(J().local(make_string(from_utf16(c.mem.ptr<char16_t>(c.x(1)), static_cast<std::size_t>(c.i32(2))))));
}
HLE_NAMED(jni_GetStringLength, "JNI::GetStringLength") {
    Ref o = J().deref(c.x(1));
    c.ret(o ? to_utf16(o->str).size() : 0);
}
static void get_string_chars(CallCtx& c) {
    Ref o = J().deref(c.x(1));
    const std::u16string s = to_utf16(o ? o->str : "");
    const gaddr p = c.mem.heap().alloc(2 * (s.size() + 1));
    c.mem.copy_in(p, s.c_str(), 2 * (s.size() + 1));
    if (c.x(2)) c.mem.write<std::uint8_t>(c.x(2), 1);
    c.ret(p);
}
HLE_NAMED(jni_GetStringChars, "JNI::GetStringChars") { get_string_chars(c); }
HLE_NAMED(jni_GetStringCritical, "JNI::GetStringCritical") { get_string_chars(c); }
HLE_NAMED(jni_ReleaseStringChars, "JNI::ReleaseStringChars") { c.mem.heap().free(c.x(2)); }
HLE_NAMED(jni_ReleaseStringCritical, "JNI::ReleaseStringCritical") { c.mem.heap().free(c.x(2)); }
HLE_NAMED(jni_GetStringRegion, "JNI::GetStringRegion") {
    Ref o = J().deref(c.x(1));
    const std::u16string s = to_utf16(o ? o->str : "");
    const std::size_t start = static_cast<std::size_t>(c.i32(2)), n = static_cast<std::size_t>(c.i32(3));
    if (start + n <= s.size()) c.mem.copy_in(c.x(4), s.data() + start, 2 * n);
}
HLE_NAMED(jni_GetStringUTFRegion, "JNI::GetStringUTFRegion") {
    Ref o = J().deref(c.x(1));
    const std::u16string s = to_utf16(o ? o->str : "");
    const std::size_t start = static_cast<std::size_t>(c.i32(2)), n = static_cast<std::size_t>(c.i32(3));
    const std::string part = start + n <= s.size() ? from_utf16(s.data() + start, n) : "";
    c.mem.copy_in(c.x(4), part.c_str(), part.size() + 1);
}
HLE_NAMED(jni_NewObjectArray, "JNI::NewObjectArray") {
    auto o = make_object("[L" + class_name_of(c.x(2)) + ";");
    o->elems.assign(static_cast<std::size_t>(c.i32(1)), J().deref(c.x(3)));
    c.ret(J().local(o));
}
HLE_NAMED(jni_GetObjectArrayElement, "JNI::GetObjectArrayElement") {
    Ref o = J().deref(c.x(1));
    const auto i = static_cast<std::size_t>(c.i32(2));
    c.ret(o && i < o->elems.size() ? J().local(o->elems[i]) : 0);
}
HLE_NAMED(jni_SetObjectArrayElement, "JNI::SetObjectArrayElement") {
    Ref o = J().deref(c.x(1));
    const auto i = static_cast<std::size_t>(c.i32(2));
    if (o && i < o->elems.size()) o->elems[i] = J().deref(c.x(3));
}
HLE_NAMED(jni_AllocObject, "JNI::AllocObject") { c.ret(J().local(make_object(class_name_of(c.x(1))))); }
HLE_NAMED(jni_NewObject, "JNI::NewObject") {
    VarArgs va(c, 3, 0);
    new_object_common(c, read_args(c.x(2), va, false));
}
HLE_NAMED(jni_NewObjectV, "JNI::NewObjectV") {
    VaList va(c.mem, c.x(3));
    new_object_common(c, read_args(c.x(2), va, false));
}
HLE_NAMED(jni_NewObjectA, "JNI::NewObjectA") {
    ArrayArgs aa(c.mem, c.x(3));
    new_object_common(c, read_args(c.x(2), aa, true));
}
HLE_NAMED(jni_NewDirectByteBuffer, "JNI::NewDirectByteBuffer") {
    auto o = make_object("java/nio/ByteBuffer");
    o->fields["address"] = Value::I(static_cast<std::int64_t>(c.x(1)));
    o->fields["capacity"] = Value::I(static_cast<std::int64_t>(c.x(2)));
    c.ret(J().local(o));
}
HLE_NAMED(jni_GetDirectBufferAddress, "JNI::GetDirectBufferAddress") {
    Ref o = J().deref(c.x(1));
    c.ret(o ? static_cast<std::uint64_t>(o->fields["address"].i) : 0);
}
HLE_NAMED(jni_GetDirectBufferCapacity, "JNI::GetDirectBufferCapacity") {
    Ref o = J().deref(c.x(1));
    c.ret(o ? static_cast<std::uint64_t>(o->fields["capacity"].i) : 0);
}
HLE_NAMED(jni_Throw, "JNI::Throw") { J().pending = J().deref(c.x(1)); c.ret(0); }
HLE_NAMED(jni_ThrowNew, "JNI::ThrowNew") {
    J().pending = make_object(class_name_of(c.x(1)));
    J().pending->str = std::string(c.str(2));
    c.ret(0);
}
HLE_NAMED(jni_UnregisterNatives, "JNI::UnregisterNatives") { c.ret(0); }
