/*
 * SPDX-License-Identifier: LGPL-3.0-only
 *
 * Copyright (C) 2026 Corey Pennycuff
 *
 * This file is part of Ghoti.io Bridge-tang-wasm.
 *
 * Ghoti.io Bridge-tang-wasm is free software: you can redistribute it and/or
 * modify it under the terms of the GNU Lesser General Public License version
 * 3 as published by the Free Software Foundation.
 *
 * Ghoti.io Bridge-tang-wasm is distributed in the hope that it will be
 * useful, but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU Lesser
 * General Public License for more details.
 *
 * You should have received a copy of the GNU Lesser General Public License
 * along with this program.  If not, see <https://www.gnu.org/licenses/>.
 */

/**
 * @file bridge.h
 * @stability free
 * @brief Tang value types and natives defined by a WebAssembly module.
 *
 * A WebAssembly module declares, in a manifest the host gives (::GBTW_ModuleSpec),
 * the Tang types it implements and the natives it offers, each operation and
 * native being one of its exports. ::gbtw_module_create checks every named
 * export against the signature the bridge will call it with and builds, once,
 * an immutable ::GLTANG_TypeRegistry whose descriptors' operations are
 * trampolines, and a ::GLTANG_Library of the natives. The registry and the
 * library are shared: attach them to as many executions as you like, on as
 * many contexts.
 *
 * **One instance per context.** A descriptor's `user` names only the module
 * and the type, never an instance. The instance is a ::GBTW_Binding, made for
 * one runtime-core context with ::gbtw_binding_create, and a trampoline finds
 * it on each call through the context of the call (a key slot of the
 * context). Two contexts have two instances, which share no state. An
 * operation on a value of a module that has no binding on the running context
 * fails with `Host function failed`.
 *
 * **Values cross as tokens.** A Tang value reaches Wasm code as an `externref`
 * that is an opaque, checked token, never a pointer: a token names a handle of
 * the current call, and the `tang.v1` imports refuse (trap) a token of another
 * call, a token of another binding, a forged token and a released one. The
 * null reference is the token 0. A token dies with its call; to keep a value
 * longer, promote it (`tang.v1` `promote`) to a persistent token, which keeps
 * the value alive (a handle-table entry the module's context holds, or for a
 * shared binding a persistent handle of the execution) until the module
 * releases it, the binding is destroyed, or the execution ends, whichever is
 * first.
 *
 * **Re-entry.** An operation or a native marked resumable may call Tang guest
 * code with the `tang.v1` `call` import. The Wasm invocation is suspended (its
 * frames are moved off the runtime-core stack), the call is made by the Tang
 * engine with the resumable protocol, and the invocation is resumed with the
 * result in a new callback. So a pause inside the callee pauses the whole run
 * with the Wasm frames kept, and the run may be resumed later, on another
 * thread. A limit that unwinds the run never resumes the invocation and runs
 * no Wasm code: the suspension is abandoned, so no Wasm handler ever sees the
 * unwind. While Wasm code itself runs, inside an operation or a native, its
 * polls are runtime polls, as the polls of every Tang host callback are: a
 * budget or a terminate request unwinds the run, and a pause is never taken
 * there (runtime-core's runtime poll either defers it to the program's next
 * poll or, where it does not defer one, stops the run with a limit).
 *
 * **Imports are granted.** The `tang.v1` imports come in families
 * (::GBTW_Grant). A binding links only the families it is granted; a module
 * that imports a function of another family does not instantiate. A module
 * must be decoded with `allow_tang_v1_imports` set in its policy to import
 * `tang.v1` at all.
 *
 * **Trust.** By default a binding runs the module on a runtime-core context
 * of its own: its store's context, made in the Tang context's group, with the
 * budgets of the store's policy (the untrusted preset unless the host gives
 * one). An operation runs the module there, nested in the Tang callback on the
 * same thread, so the module's work is charged to its own fuel, memory and
 * depth and never to Tang's, and running out fails the operation (Tang sees
 * `Host function failed`) without stopping the Tang run. The Tang run still
 * governs it: the module's context follows the Tang context (runtime-core
 * `grcore_context_follow`), so a terminate or a time request posted to the
 * Tang context stops the module at its next poll. A value the module
 * keeps is pinned in the group's cross-heap handle table (runtime-core
 * `b/handles.h`) for the module's context, which is the holder: Tang's heap
 * keeps it alive and up to date as it moves, and the module's context
 * releases it. The binding takes the module's context for each operation and
 * gives it back after, so the Tang run may pause and resume on another
 * thread. The thread's stack must hold both runs: the module's native-stack
 * budget is measured from where its run starts, inside Tang's callback.
 * A pin does not refuse a Tang snapshot, as a shared binding's persistent
 * handle does: the module's instance is never part of a Tang image, and in
 * this arrangement neither is what it keeps.
 *
 * ::GBTW_BIND_SHARED_CONTEXT is the trusted arrangement instead: the module
 * runs on the Tang context itself, charged to its budgets, and keeps values as
 * Tang persistent handles. It costs one nested run less per operation.
 *
 * ## The export conventions
 *
 * Every operation export returns `(i32 status, externref answer)`, except
 * `truthy`, which returns `(i32 status, i32 truthy)`. The status is
 * ::GBTW_Status, with an error kind (a ::GLTANG_ErrorKind) in bits 16 and up
 * of ::GBTW_STATUS_ERROR. An `externref` answer of null leaves the answer
 * unset (for an assignment, the assigned value is then the expression's value).
 * Parameters, with `ref` for `externref`:
 *
 * | operations | parameters |
 * |---|---|
 * | `add` `subtract` `multiply` `divide` `modulo` | `ref self, ref other, i32 self_is_lhs, i32 is_assignment` |
 * | `negate` `iterator_begin` `iterator_next` `truthy` `print` `to_string` `copy` | `ref self` |
 * | `less` `less_equal` `greater` `greater_equal` `equal` `not_equal` | `ref self, ref other, i32 self_is_lhs` |
 * | `attribute_get` `index_get` | `ref self, ref key` |
 * | `attribute_set` `index_set` | `ref self, ref key, ref value` |
 * | `slice` | `ref self, ref start, ref stop, ref step` |
 * | `call` | `ref self, ref arguments` (an array) |
 * | `cast` | `ref self, i32 target` (a ::GLTANG_CastTarget) |
 *
 * A native export takes `(ref arguments, ref bound)` (an array, and the value
 * the native is bound to or null) and returns `(i32 status, externref answer)`.
 *
 * ## The `tang.v1` imports
 *
 * Kinds are ::GLTANG_ValueKind numbers, encodings ::GLTANG_String_Type numbers,
 * type indexes positions in ::GBTW_ModuleSpec::types. A byte range is an
 * offset and a length in the memory the module exports as `memory`,
 * bounds-checked and copied (a module that exports none traps on every byte
 * range that is not empty); the bridge never hands Wasm code a pointer into
 * the Tang heap. Every import traps
 * on a refused token, an index or range out of bounds, or a failure of the
 * Tang engine (out of handles, memory or budget).
 *
 * | family | import | type |
 * |---|---|---|
 * | READ | `kind` | `(ref) -> i32` |
 * | READ | `bool` | `(ref) -> i32` |
 * | READ | `int` | `(ref) -> i64` |
 * | READ | `float` | `(ref) -> f64` |
 * | READ | `string_length` | `(ref) -> i32`: bytes |
 * | READ | `string_read` | `(ref, i32 offset, i32 to, i32 length) -> i32`: bytes copied from `offset` |
 * | READ | `string_segments` | `(ref) -> i32` |
 * | READ | `string_segment` | `(ref, i32 index, i32 to) -> ()`: writes offset, length and encoding as three little-endian i32 |
 * | READ | `array_length` | `(ref) -> i32` |
 * | READ | `array_get` | `(ref, i32 index) -> ref` |
 * | READ | `map_count` | `(ref) -> i32` |
 * | READ | `map_get` | `(ref, i32 key, i32 key_length) -> ref`: null when absent |
 * | READ | `map_key_at` `map_value_at` | `(ref, i32 index) -> ref` |
 * | READ | `type_of` | `(ref) -> i32`: the type index of an instance of this module's types, or -1 |
 * | READ | `slot_get` | `(ref instance, i32 slot) -> ref` (an instance of this module's types) |
 * | READ | `bytes_read` | `(ref instance, i32 offset, i32 to, i32 length) -> ()` |
 * | CREATE | `null` | `() -> ref` |
 * | CREATE | `bool_new` | `(i32) -> ref` |
 * | CREATE | `int_new` | `(i64) -> ref` |
 * | CREATE | `float_new` | `(f64) -> ref` |
 * | CREATE | `string_new` | `(i32 from, i32 length, i32 encoding) -> ref` |
 * | CREATE | `concat` | `(ref, ref) -> ref` |
 * | CREATE | `array_new` | `(i32 capacity) -> ref` |
 * | CREATE | `array_push` | `(ref array, ref value) -> ()` |
 * | CREATE | `map_new` | `(i32 capacity) -> ref` |
 * | CREATE | `map_set` | `(ref map, i32 key, i32 key_length, ref value) -> ()` |
 * | DEFINE | `new` | `(i32 type) -> ref`: an instance of this module's type |
 * | DEFINE | `slot_set` | `(ref instance, i32 slot, ref value) -> ()` |
 * | DEFINE | `bytes_write` | `(ref instance, i32 offset, i32 from, i32 length) -> ()` |
 * | DEFINE | `set_error` | `(ref instance, i32 is_error) -> ()` |
 * | CALL | `call` | `(ref callee, ref arguments) -> ref`: arguments an array or null; traps outside a resumable operation or native |
 * | PERSIST | `promote` | `(ref) -> ref`: a persistent token |
 * | PERSIST | `release` | `(ref persistent) -> ()` |
 *
 * A module may read and write the slots and bytes of its own types' instances
 * only: an instance of another type (a native host's) is opaque to it.
 */
#ifndef GHOTI_IO_GBTW_BRIDGE_H
#define GHOTI_IO_GBTW_BRIDGE_H

#include <ghoti.io/bridge-tang-wasm/core.h>
#include <ghoti.io/bridge-tang-wasm/macros.h>
#include <ghoti.io/lang-tang/execution.h>
#include <ghoti.io/lang-tang/library.h>
#include <ghoti.io/lang-tang/type.h>
#include <ghoti.io/lang-wasm/host.h>
#include <ghoti.io/lang-wasm/policy.h>
#include <ghoti.io/runtime-core/b/context.h>

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/** @brief What an operation or native export answers, in the low 16 bits of its status. */
typedef enum GBTW_Status {
  GBTW_STATUS_OK = 0,       ///< Answered (or no answer, for a null `externref`).
  GBTW_STATUS_DECLINE = 1,  ///< No answer for these operands.
  GBTW_STATUS_ERROR = 2,    ///< Failed, with a ::GLTANG_ErrorKind in bits 16 and up.
  GBTW_STATUS_DONE = 3      ///< No more items (an iterator's `iterator_next` only).
} GBTW_Status;

/** @brief The families of `tang.v1` imports a binding may link (bits). */
typedef enum GBTW_Grant {
  GBTW_GRANT_READ = 1u << 0,     ///< Reading values.
  GBTW_GRANT_CREATE = 1u << 1,   ///< Making scalars, strings, arrays and maps.
  GBTW_GRANT_DEFINE = 1u << 2,   ///< Making and writing instances of the module's types.
  GBTW_GRANT_CALL = 1u << 3,     ///< Calling Tang guest code.
  GBTW_GRANT_PERSIST = 1u << 4,  ///< Persistent tokens.
  GBTW_GRANT_ALL = 0x1fu
} GBTW_Grant;

/** @brief How a binding runs its module (bits). */
typedef enum GBTW_BindFlags {
  /**
   * Run the module on the Tang context itself, with its budgets: for a module
   * trusted with them. Without it the module runs on a context of its own.
   */
  GBTW_BIND_SHARED_CONTEXT = 1u << 0
} GBTW_BindFlags;

/** @brief The most types and natives one module declares. */
#define GBTW_TYPES_MAX 256u
#define GBTW_NATIVES_MAX 256u

/** @brief The most tokens one call of an operation or a native makes (a token per handle). */
#define GBTW_TOKENS_MAX 65536u

/**
 * @brief One type the module implements. Size-prefixed: set `size` to
 *   `sizeof(GBTW_TypeSpec)` and zero what you do not use.
 */
typedef struct GBTW_TypeSpec {
  size_t size;                  ///< `sizeof(GBTW_TypeSpec)` as the host compiled it.
  const char * name;            ///< The Tang type name (`GRCORE_HostType::name`). Copied.
  uint32_t version;             ///< Its version.
  uint32_t slot_count;          ///< Value slots per instance.
  uint32_t byte_count;          ///< Raw bytes per instance: plain data, copied verbatim into a snapshot.
  /**
   * `GRCORE_HOST_TYPE_VALUE` for a value type (copied wherever an array or a
   * map is copied), or 0 for a reference type. The bridge adds
   * `GRCORE_HOST_TYPE_THREAD_SAFE` itself; any other bit is refused.
   */
  uint32_t flags;
  const uint32_t * weak_slots;  ///< Weak slot indices, or NULL. Copied.
  size_t weak_slot_count;       ///< Entries of `weak_slots`.
  /** The export that implements each operation (indexed by ::GLTANG_TypeOp), or NULL. Copied. */
  const char * exports[GLTANG_TYPE_OP_COUNT];
} GBTW_TypeSpec;

/** @brief One native the module offers. Size-prefixed as ::GBTW_TypeSpec. */
typedef struct GBTW_NativeSpec {
  size_t size;               ///< `sizeof(GBTW_NativeSpec)`.
  const char * name;         ///< Its name in the module's library. Copied.
  const char * export_name;  ///< The export that implements it. Copied.
  /**
   * Whether it may call Tang guest code (`tang.v1` `call`). A resumable
   * native is always run by Tang's interpreter: a call of one from compiled
   * code leaves compiled code first.
   */
  bool resumable;
} GBTW_NativeSpec;

/** @brief A module's manifest. Size-prefixed as ::GBTW_TypeSpec. */
typedef struct GBTW_ModuleSpec {
  size_t size;                       ///< `sizeof(GBTW_ModuleSpec)`.
  const char * library_name;         ///< The name of the library of natives (`use <name>;`). Copied.
  const GBTW_TypeSpec * types;       ///< The types, at most ::GBTW_TYPES_MAX.
  size_t type_count;
  const GBTW_NativeSpec * natives;   ///< The natives, at most ::GBTW_NATIVES_MAX.
  size_t native_count;
} GBTW_ModuleSpec;

/** @brief A module with its manifest: immutable, shared, reference counted. Opaque. */
typedef struct GBTW_Module GBTW_Module;

/** @brief One instance of a module on one context. Opaque. */
typedef struct GBTW_Binding GBTW_Binding;

/** @brief Why ::gbtw_module_create refused a manifest. */
typedef struct GBTW_ManifestError {
  int64_t type;            ///< The index of the type at fault, or -1.
  int64_t native;          ///< The index of the native at fault, or -1.
  int64_t operation;       ///< The ::GLTANG_TypeOp at fault, or -1.
  GLWASM_Result wasm;      ///< What lang-wasm answered about the export, or ::GLWASM_OK.
  GLTANG_Result tang;      ///< What lang-tang answered, or ::GLTANG_OK.
} GBTW_ManifestError;

/**
 * @brief Makes a module from a decoded WebAssembly module and its manifest.
 *
 * Checks the manifest (sizes, names, counts, an export for each operation a
 * type names, `truthy`'s and `copy`'s rules), checks every named export's
 * type against the conventions in this header, and builds the type registry
 * and the library of natives. Every type is thread safe: its trampolines keep
 * no state but what the running context's binding holds.
 *
 * @param wasm The decoded module. Taken on success: the module destroys it.
 *   Left to the caller on failure.
 * @param spec The manifest. Read during the call only.
 * @param error Receives why a manifest was refused; may be NULL.
 * @param out_module Receives the module, with one reference.
 * @return ::GBTW_OK; ::GBTW_ERR_INVALID for a NULL argument or a bad size;
 *   ::GBTW_ERR_FORMAT for a manifest the module does not satisfy (an absent
 *   export, an export of the wrong type, a refused descriptor);
 *   ::GBTW_ERR_LIMIT past a maximum; ::GBTW_ERR_OOM.
 */
GBTW_API GBTW_Result gbtw_module_create(GLWASM_Module * wasm,
    const GBTW_ModuleSpec * spec, GBTW_ManifestError * error,
    GBTW_Module ** out_module);

/** @brief Adds a reference. NULL is a no-op. Safe from any thread. */
GBTW_API GBTW_Module * gbtw_module_retain(GBTW_Module * module);

/**
 * @brief Drops a reference; the last destroys the module. Every binding of
 *   the module holds a reference. The descriptors and natives of the module
 *   point into it, so keep a reference for as long as an execution its types
 *   or library are attached to exists.
 */
GBTW_API void gbtw_module_release(GBTW_Module * module);

/** @brief The module's types, to give ::gltang_execution_attach_types. Owned by the module. */
GBTW_API GLTANG_TypeRegistry * gbtw_module_types(const GBTW_Module * module);

/** @brief The type at an index of the manifest, or NULL. */
GBTW_API const GLTANG_Type * gbtw_module_type(const GBTW_Module * module,
    size_t index);

/**
 * @brief The module's library of natives, to add to an execution's libraries
 *   (::gltang_library_add_library); NULL when it has no natives. Owned by the
 *   module: retain it to keep it longer.
 */
GBTW_API GLTANG_Library * gbtw_module_library(const GBTW_Module * module);

/**
 * @brief Instantiates the module for one context.
 *
 * Makes a store (with `store_policy`, or the untrusted preset for NULL),
 * links the granted `tang.v1` families and instantiates the module. Without
 * ::GBTW_BIND_SHARED_CONTEXT the store's context is made in `context`'s
 * group and the instance is bound to it, the module's own context (see
 * Trust above); with it the instance is bound to `context`
 * (::glwasm_runtime_bind_boundary_context). The binding is registered in a key
 * slot of `context`, which is where a trampoline finds it. A context holds at
 * most one binding of a module.
 *
 * Call it with the context parked (not running), on its owner thread, after
 * the Tang execution has been created on it.
 *
 * @param module The module; the binding takes a reference.
 * @param context The context the executions run on.
 * @param execution The execution on that context: Tang's engine id is read
 *   from it, and the persistent handles the module makes are its, released
 *   with it when the binding is destroyed. It must be the context's own
 *   execution; nothing here can check that.
 * @param store_policy The store's policy, or NULL.
 * @param grants The ::GBTW_Grant families to link.
 * @param flags ::GBTW_BindFlags; 0 for a context of the module's own.
 * @param error Receives why instantiation failed; may be NULL.
 * @param out_binding Receives the binding.
 * @return ::GBTW_OK; ::GBTW_ERR_INVALID for a NULL argument, unknown grant
 *   or flag bits, a running context or a second binding of the module on it;
 *   ::GBTW_ERR_LINK when the module imports something the grants do not
 *   link, or does not instantiate (`error` says which); ::GBTW_ERR_OOM.
 */
GBTW_API GBTW_Result gbtw_binding_create(GBTW_Module * module,
    GRCORE_Context * context, GLTANG_Execution * execution,
    const GLWASM_Policy * store_policy, uint32_t grants, uint32_t flags,
    GLWASM_InstantiateError * error, GBTW_Binding ** out_binding);

/**
 * @brief Abandons every suspended invocation of the binding: frames dropped,
 *   no Wasm code run.
 *
 * A suspension waits for its continuation; a limit that unwinds the run never
 * calls it. The binding abandons the ones that can no longer be continued as
 * it meets them; call this when a run has ended (the context is parked and no
 * run of it is paused) to give back the rest.
 *
 * @return How many were abandoned.
 */
GBTW_API size_t gbtw_binding_collect(GBTW_Binding * binding);

/** @brief How many suspended invocations the binding holds. */
GBTW_API size_t gbtw_binding_pending(const GBTW_Binding * binding);

/** @brief The binding's instance, for the host to read its exports, memory and globals. */
GBTW_API GLWASM_Runtime * gbtw_binding_instance(const GBTW_Binding * binding);

/**
 * @brief Why the last operation or native of this binding that failed in Wasm
 *   failed: what lang-wasm answered (::GLWASM_ERR_GUEST for a trap, with the
 *   store's ::glwasm_store_last_trap), or ::GLWASM_OK when none has.
 */
GBTW_API GLWASM_Result gbtw_binding_last_failure(const GBTW_Binding * binding);

/**
 * @brief Destroys the binding: abandons its suspensions, unbinds and destroys
 *   the instance and its store, and takes it out of the context's slot.
 *
 * Releases what the module's persistent tokens still keep (the handle-table
 * entries its context holds, or a shared binding's persistent handles, with
 * ::gltang_execution_persistent_release), so the values may be collected; one
 * the module released itself is not released twice. A binding on its own
 * context destroys that context with the store. Call it
 * with the context parked (not running; a paused run is parked), on its owner
 * thread, before the context is destroyed. It may come before or after
 * ::gltang_execution_destroy, whose persistents are already gone. NULL is a
 * no-op.
 */
GBTW_API void gbtw_binding_destroy(GBTW_Binding * binding);

#ifdef __cplusplus
}
#endif

#endif /* GHOTI_IO_GBTW_BRIDGE_H */
