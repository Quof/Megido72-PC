#pragma once
// Fake Java world for the game's JNI calls: a JavaVM/JNIEnv whose function tables are HLE thunks,
// a small object model, and a table of host implementations for the Java methods the game calls.
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <unordered_map>
#include <variant>
#include <vector>

#include "core/guest_memory.h"

namespace m72::jni {

struct Object;
using Ref = std::shared_ptr<Object>;

// A Java value as seen by host implementations.
struct Value {
    std::int64_t i = 0;
    double d = 0;
    Ref obj;
    static Value I(std::int64_t v) { Value x; x.i = v; return x; }
    static Value D(double v) { Value x; x.d = v; return x; }
    static Value O(Ref r) { Value x; x.obj = std::move(r); return x; }
};

struct Object {
    std::string cls;                                   // "java/lang/String", "local/mediav/MyNativeActivity", ...
    std::string str;                                   // java/lang/String value, or class name for java/lang/Class
    std::vector<std::uint8_t> bytes;                   // primitive arrays (raw element bytes)
    std::vector<Ref> elems;                            // object arrays
    std::unordered_map<std::string, Value> fields;
    std::shared_ptr<void> host;                        // host-side payload (e.g. bitmap)
};

Ref make_string(std::string s);
Ref make_object(std::string cls);
Ref class_object(const std::string& name);             // canonical java/lang/Class object

// Host implementation of a Java method. `self` is null for static methods.
using JavaFn = std::function<Value(Object* self, std::vector<Value>& args)>;
// Register "class/name.method" (any signature) or "class/name.method(sig)ret" (exact).
void register_java(const std::string& key, JavaFn fn);
void register_static_field(const std::string& cls, const std::string& name, Value v);
// Model a thrown exception from inside a JavaFn.
struct Throw { std::string cls; std::string msg; };

class Jni {
public:
    static Jni& get();
    void init(GuestMemory& mem);
    gaddr env() const { return env_; }
    gaddr vm() const { return vm_; }
    Ref activity;                                      // the MyNativeActivity instance

    // handles. One handle per object, counted: every handle_of / New*Ref adds a reference and every
    // Delete*Ref drops one; at zero the handle is forgotten, so the object (a text bitmap, a string)
    // can be freed. Pinned handles (the activity, classes) are never forgotten.
    std::uint64_t handle_of(const Ref& r);
    Ref deref(std::uint64_t h);
    void add_ref(std::uint64_t h);
    void release(std::uint64_t h);
    void pin(std::uint64_t h);
    std::size_t live_handles();
    // Local references, as JNI functions hand them to the game: counted like handle_of, and also
    // listed for the calling thread, whose DetachCurrentThread (or end) drops the ones it has not
    // deleted itself - as ART does, and as the game expects for the strings it creates.
    std::uint64_t local(const Ref& r);
    void new_local(std::uint64_t h);        // NewLocalRef
    void delete_local(std::uint64_t h);     // DeleteLocalRef
    void drop_locals();                     // DetachCurrentThread
    std::uint64_t method_id(const std::string& cls, const std::string& name, const std::string& sig, bool is_static);
    std::uint64_t field_id(const std::string& cls, const std::string& name, const std::string& sig, bool is_static);
    struct Member { std::string cls, name, sig; bool is_static; };
    const Member* method(std::uint64_t id);
    const Member* field(std::uint64_t id);
    Value invoke(std::uint64_t self, std::uint64_t mid, std::vector<Value>& args);

    Ref pending;                                       // pending Java exception
    std::unordered_map<std::string, std::uint64_t> unknown_calls;
    std::mutex mu;

private:
    gaddr env_ = 0, vm_ = 0;
    struct Handle {
        Ref obj;
        std::uint64_t refs = 0;
        bool pinned = false;
    };
    std::unordered_map<std::uint64_t, Handle> handles_;
    std::unordered_map<const Object*, std::uint64_t> handle_by_obj_;
    std::uint64_t handles_made_ = 0;                   // handle numbers are never reused
    std::vector<Member> methods_, fields_;
    std::unordered_map<std::string, std::uint64_t> method_index_, field_index_;
};

// "(ILjava/lang/String;[B)Z" -> {"I","Ljava/lang/String;","[B"}, "Z"
void parse_signature(const std::string& sig, std::vector<std::string>& params, std::string& ret);

}  // namespace m72::jni
