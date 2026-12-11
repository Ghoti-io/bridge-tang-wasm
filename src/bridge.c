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
 * @file
 *
 * Tang types and natives implemented by a WebAssembly module (bridge.h).
 *
 * The parts, in the order a call meets them:
 *
 * - A trampoline (one per operation signature, and one for natives) is what
 *   the descriptor names. It finds the running context's binding of its
 *   module in the context's key slot, opens an *activation* (the token table
 *   of this call), turns its handles into tokens and calls the export with
 *   ::glwasm_runtime_invoke_suspendable.
 * - Where the export runs. By default the module has a context of its own
 *   in the Tang context's group: the trampoline runs it there, nested on the
 *   Tang thread inside the Tang callback, so the module spends its own
 *   budgets and running out fails only the operation. That context follows
 *   the Tang context (runtime-core grcore_context_follow), so stopping the
 *   Tang run stops the module at its next poll, and a value the module keeps
 *   is a pin in the group's handle table, held by the module's context. With
 *   ::GBTW_BIND_SHARED_CONTEXT the export runs on the Tang context itself,
 *   its polls are that context's, and a kept value is a Tang persistent.
 * - The `tang.v1` imports read and make values through the activation's call
 *   object, refusing any token the activation did not issue.
 * - `tang.call` records the request and suspends the invocation. The
 *   trampoline packs the activation's handles, its generation and the
 *   suspension's id into the `state` of ::gltang_call_guest, and returns
 *   pending. The continuation unpacks them into a new activation with the
 *   same generation (so the tokens the Wasm frames hold are good again),
 *   adds the callee's result, and resumes the suspension.
 */

#include <ghoti.io/bridge-tang-wasm/macros.h>

#include <ghoti.io/bridge-tang-wasm/allocator.h>
#include <ghoti.io/bridge-tang-wasm/bridge.h>
#include <ghoti.io/cutil/allocator.h>
#include <ghoti.io/cutil/atomic.h>
#include <ghoti.io/lang-tang/handle.h>
#include <ghoti.io/runtime-core/a/engine.h>
#include <ghoti.io/runtime-core/b/handles.h>
#include <ghoti.io/runtime-core/b/key.h>
#include <ghoti.io/runtime-core/b/request.h>
#include <ghoti.io/runtime-core/b/run.h>

#include <stdint.h>
#include <string.h>

/* ------------------------------------------------------------------------- */
/* The module                                                                */
/* ------------------------------------------------------------------------- */

/* What a descriptor's or a native's `user` points at. Immutable once the
 * module is made. */
typedef struct Meta {
  GBTW_Module * module;
  uint32_t index;
  bool is_native;
} Meta;

typedef struct TypeMeta {
  Meta base;
  const GLTANG_Type * type;
  char * exports[GLTANG_TYPE_OP_COUNT];
} TypeMeta;

typedef struct NativeMeta {
  Meta base;
  char * export_name;
  bool resumable;
} NativeMeta;

struct GBTW_Module {
  const GBTW_Allocator * alloc;
  GCU_Atomic_Size refs;
  GLWASM_Module * wasm;
  GLTANG_TypeRegistry * registry;
  GLTANG_Library * library;
  TypeMeta * types;
  size_t type_count;
  NativeMeta * natives;
  size_t native_count;
};

/* The entry a state record names for a native; type operations use their
 * ::GLTANG_TypeOp. */
#define ENTRY_NATIVE 0xffffu

static GLTANG_OpStatus resume_entry(GLTANG_NativeCall * call, void * user,
    GLTANG_Handle state, GLTANG_Handle result);

static const GLTANG_Continuation continuations[1] = {
  {"wasm_resume", resume_entry},
};

/* ------------------------------------------------------------------------- */
/* The binding                                                               */
/* ------------------------------------------------------------------------- */

/* The tokens of one call of an export. */
typedef struct Activation {
  GLTANG_NativeCall * call;
  uint32_t generation;
  bool resumable;
  GLTANG_Handle * handles;
  uint32_t count;
  uint32_t capacity;
  /* A `tang.call` request, recorded by the import before it suspends. */
  bool requested;
  GLTANG_Handle callee;
  GLTANG_Handle args[GLTANG_GUEST_CALL_ARGS_MAX];
  uint32_t argc;
  struct Activation * outer;
} Activation;

typedef struct Pending {
  uint64_t id;
  GLWASM_Suspension * suspension;
} Pending;

typedef struct Persist {
  GLTANG_Persistent persistent;  /* on Tang's context (a shared binding) */
  GRCORE_HandleToken pin;        /* held by the module's context (its own) */
  uint32_t generation;  /* 0 for a released entry */
} Persist;

typedef struct Directory Directory;

struct GBTW_Binding {
  GBTW_Module * module;
  const GBTW_Allocator * alloc;
  GRCORE_Context * context;
  Directory * directory;      /* NULL until registered, and once the context's teardown freed it */
  bool bound;                 /* the instance is bound to the context */
  bool context_gone;          /* the context's teardown has run */
  GRCORE_EngineId tang_engine;
  GLTANG_Execution * execution; /* the context's one execution: every persistent the module made is its */
  /* A binding on a context of its own: the module runs on `wasm_context`, a
   * context of Tang's group made for its store, which holds its kept values
   * through the group's handle table. */
  bool own;
  GRCORE_Context * wasm_context;
  GRCORE_EngineId bridge_engine;  /* the caller of the module's boundary on it */
  GRCORE_HandleTable * table;
  GRCORE_HandleHolder holder;
  uint32_t own_depth;             /* runs of wasm_context open on this thread */
  GLWASM_Store * store;
  GLWASM_Runtime * instance;
  GLWASM_Extern memory;
  bool has_memory;
  uint32_t grants;
  uint32_t next_generation;   /* 31 bits; 0 is never issued */
  Activation * current;
  Pending * pending;
  size_t pending_count;
  size_t pending_capacity;
  uint64_t next_suspension_id;
  uint64_t resume_token;
  Persist * persist;
  size_t persist_count;
  size_t persist_capacity;
  GLWASM_Result last_failure;
};

/* Every binding on one context, in a key slot of it. */
struct Directory {
  const GBTW_Allocator * alloc;
  GBTW_Binding ** items;
  size_t count;
  size_t capacity;
};

static void directory_destroy(GRCORE_Context * context, void * value) {
  (void)context;
  Directory * d = (Directory *)value;
  for (size_t i = 0; i < d->count; ++i) {
    d->items[i]->directory = NULL;
    d->items[i]->context_gone = true;
  }
  gcu_allocator_free(d->alloc, d->items);
  gcu_allocator_free(d->alloc, d);
}

static const GRCORE_Key directory_key = GRCORE_KEY_INIT(
    "bridge-tang-wasm bindings", GRCORE_CARDINALITY_ONE, GRCORE_PHASE_NONE,
    directory_destroy, NULL, NULL, NULL, NULL, NULL);

/* The module's own context. The bridge is the engine that calls into the
 * module there: it runs no guest code of its own, so it has no frames to
 * describe. */
static const GRCORE_EngineDescriptor bridge_engine = GRCORE_ENGINE_DESCRIPTOR_INIT(
    "bridge-tang-wasm", NULL, NULL, NULL, {NULL, NULL, NULL}, {0, 0, 0}, NULL,
    NULL, NULL, NULL);

static GBTW_Binding * binding_of(GLTANG_NativeCall * call,
    const GBTW_Module * module) {
  GRCORE_Context * context = gltang_call_context(call);
  Directory * d = context ? (Directory *)grcore_context_slot(context, &directory_key) : NULL;
  if (!d) {
    return NULL;
  }
  for (size_t i = 0; i < d->count; ++i) {
    if (d->items[i]->module == module) {
      return d->items[i];
    }
  }
  return NULL;
}

/* ------------------------------------------------------------------------- */
/* Tokens                                                                    */
/* ------------------------------------------------------------------------- */

#define TOKEN_PERSISTENT (UINT64_C(1) << 63)
#define GENERATION_MAX 0x7fffffffu

static uint64_t token_make(uint32_t generation, uint32_t index) {
  return ((uint64_t)generation << 32) | (uint64_t)(index + 1u);
}

/* A token for a handle of the current activation; 0 when the table is full
 * or memory is out. */
static uint64_t token_issue(GBTW_Binding * b, GLTANG_Handle h) {
  Activation * a = b->current;
  if (!a || a->count >= GBTW_TOKENS_MAX) {
    return 0;
  }
  if (a->count == a->capacity) {
    uint32_t capacity = a->capacity ? a->capacity * 2u : 16u;
    if (capacity > GBTW_TOKENS_MAX) {
      capacity = GBTW_TOKENS_MAX;
    }
    GLTANG_Handle * grown = (GLTANG_Handle *)gcu_allocator_realloc(b->alloc,
        a->handles, (size_t)capacity * sizeof(*grown));
    if (!grown) {
      return 0;
    }
    a->handles = grown;
    a->capacity = capacity;
  }
  a->handles[a->count] = h;
  return token_make(a->generation, a->count++);
}

static Persist * persist_of(GBTW_Binding * b, uint64_t token) {
  uint32_t low = (uint32_t)token;
  uint32_t generation = (uint32_t)(token >> 32) & GENERATION_MAX;
  if (!(token & TOKEN_PERSISTENT) || low == 0 || low > b->persist_count) {
    return NULL;
  }
  Persist * p = &b->persist[low - 1u];
  return p->generation && p->generation == generation ? p : NULL;
}

/* The handle a token names in the current activation; false for any token it
 * did not issue (or a persistent token the binding did not, or released). */
static bool token_resolve(GBTW_Binding * b, uint64_t token, GLTANG_Handle * out) {
  Activation * a = b->current;
  if (!a || token == 0) {
    return false;
  }
  if (token & TOKEN_PERSISTENT) {
    Persist * p = persist_of(b, token);
    if (!p) {
      return false;
    }
    return b->own ? gltang_call_resolve(a->call, p->pin, out) == GLTANG_OK
                  : gltang_persistent_get(a->call, p->persistent, out) == GLTANG_OK;
  }
  uint32_t low = (uint32_t)token;
  uint32_t generation = (uint32_t)(token >> 32);
  if (generation != a->generation || low == 0 || low > a->count) {
    return false;
  }
  *out = a->handles[low - 1u];
  return true;
}

/* ------------------------------------------------------------------------- */
/* Activations and suspensions                                               */
/* ------------------------------------------------------------------------- */

static bool activation_begin(GBTW_Binding * b, Activation * a,
    GLTANG_NativeCall * call, uint32_t generation, bool resumable) {
  memset(a, 0, sizeof(*a));
  if (generation == 0) {
    if (b->next_generation > GENERATION_MAX) {
      return false;
    }
    generation = b->next_generation++;
  }
  a->call = call;
  a->generation = generation;
  a->resumable = resumable;
  a->outer = b->current;
  b->current = a;
  return true;
}

static void activation_end(GBTW_Binding * b, Activation * a) {
  b->current = a->outer;
  gcu_allocator_free(b->alloc, a->handles);
  a->handles = NULL;
}

static void pending_abandon_from(GBTW_Binding * b, size_t from) {
  for (size_t i = from; i < b->pending_count; ++i) {
    glwasm_suspension_abandon(b->pending[i].suspension);
  }
  if (from < b->pending_count) {
    b->pending_count = from;
  }
}

static bool pending_add(GBTW_Binding * b, uint64_t id, GLWASM_Suspension * s) {
  if (b->pending_count == b->pending_capacity) {
    size_t capacity = b->pending_capacity ? b->pending_capacity * 2u : 4u;
    Pending * grown = (Pending *)gcu_allocator_realloc(b->alloc, b->pending,
        capacity * sizeof(*grown));
    if (!grown) {
      return false;
    }
    b->pending = grown;
    b->pending_capacity = capacity;
  }
  b->pending[b->pending_count].id = id;
  b->pending[b->pending_count].suspension = s;
  ++b->pending_count;
  return true;
}

/* Takes the suspension of an id. Suspensions are made in order, and one made
 * after `id` was made inside the guest call `id` waited on: that call has
 * answered, so they can never be continued, and are abandoned. */
static GLWASM_Suspension * pending_take(GBTW_Binding * b, uint64_t id) {
  for (size_t i = 0; i < b->pending_count; ++i) {
    if (b->pending[i].id == id) {
      GLWASM_Suspension * s = b->pending[i].suspension;
      b->pending[i].suspension = NULL;
      for (size_t j = i + 1; j < b->pending_count; ++j) {
        glwasm_suspension_abandon(b->pending[j].suspension);
      }
      b->pending_count = i;
      return s;
    }
  }
  return NULL;
}

/* ------------------------------------------------------------------------- */
/* Calling an export                                                         */
/* ------------------------------------------------------------------------- */

static GLTANG_OpStatus fail(GLTANG_NativeCall * call, GLTANG_ErrorKind kind) {
  gltang_call_return_error(call, kind);
  return GLTANG_OP_ERROR;
}

/* The export's results are in; the activation is still open. */
static GLTANG_OpStatus answer(GBTW_Binding * b, GLTANG_NativeCall * call,
    uint32_t entry, const uint64_t * results, bool * out_truthy) {
  uint32_t status = (uint32_t)results[0];
  uint32_t code = status & 0xffffu;
  switch (code) {
    case GBTW_STATUS_OK:
      if (entry == GLTANG_TYPE_OP_TRUTHY) {
        *out_truthy = (uint32_t)results[1] != 0;
        return GLTANG_OP_OK;
      }
      if (results[1] != 0) {
        GLTANG_Handle h;
        if (!token_resolve(b, results[1], &h)) {
          return fail(call, GLTANG_ERROR_HOST_FAILED);
        }
        gltang_call_return_handle(call, h);
      }
      return GLTANG_OP_OK;
    case GBTW_STATUS_DECLINE:
      return GLTANG_OP_DECLINE;
    case GBTW_STATUS_ERROR: {
      uint32_t kind = status >> 16;
      return fail(call, kind < GLTANG_ERROR_KIND_COUNT ? (GLTANG_ErrorKind)kind : GLTANG_ERROR_HOST_FAILED);
    }
    case GBTW_STATUS_DONE:
      return GLTANG_OP_DONE;
    default:
      return fail(call, GLTANG_ERROR_HOST_FAILED);
  }
}

/* Packs what a continuation needs and asks Tang for the guest call. */
static GLTANG_OpStatus request_guest(GBTW_Binding * b, GLTANG_NativeCall * call,
    Activation * a, uint32_t entry, GLWASM_Suspension * suspension) {
  uint64_t id = b->next_suspension_id++;
  GLTANG_Handle state, word;
  bool ok = a->requested &&
      gltang_handle_make_array(call, (size_t)a->count + 3u, &state) == GLTANG_OK;
  int64_t header[3] = {(int64_t)id, (int64_t)a->generation, (int64_t)entry};
  for (size_t i = 0; ok && i < 3; ++i) {
    ok = gltang_handle_make_integer(call, header[i], &word) == GLTANG_OK &&
        gltang_handle_array_push(call, state, word) == GLTANG_OK;
  }
  for (uint32_t i = 0; ok && i < a->count; ++i) {
    ok = gltang_handle_array_push(call, state, a->handles[i]) == GLTANG_OK;
  }
  ok = ok && pending_add(b, id, suspension);
  if (!ok) {
    glwasm_suspension_abandon(suspension);
    return fail(call, GLTANG_ERROR_HOST_FAILED);
  }
  if (gltang_call_guest(call, a->callee, a->args, a->argc, 0, state) != GLTANG_OK) {
    (void)pending_take(b, id);
    glwasm_suspension_abandon(suspension);
    return fail(call, GLTANG_ERROR_HOST_FAILED);
  }
  return GLTANG_OP_PENDING;
}

/* What an invocation or a resume answered, with the activation still open. */
static GLTANG_OpStatus settle(GBTW_Binding * b, GLTANG_NativeCall * call,
    Activation * a, uint32_t entry, GLWASM_Result r, const uint64_t * results,
    GLWASM_Suspension * suspension, bool * out_truthy) {
  if (r == GLWASM_ERR_SUSPENDED && suspension) {
    return request_guest(b, call, a, entry, suspension);
  }
  if (suspension) {
    glwasm_suspension_abandon(suspension);
  }
  if (r == GLWASM_OK) {
    return answer(b, call, entry, results, out_truthy);
  }
  b->last_failure = r;
  if (r == GLWASM_ERR_LIMIT) {
    /* A budget the Wasm code ran out of is the run's: let Tang see it, so
     * the run stops when this callback returns. */
    (void)gltang_call_poll(call, 1);
  }
  return fail(call, GLTANG_ERROR_HOST_FAILED);
}

/* An invocation or a resume of the binding's instance. lang-wasm makes every
 * poll of it a runtime poll, as the polls of Tang's own callbacks are, so no
 * pause is taken while the Wasm code runs. */
typedef struct Invocation {
  GBTW_Binding * b;
  const char * export_name;          /* NULL to resume */
  const uint64_t * arguments;
  uint32_t argument_count;
  GLWASM_Suspension * resume;
  uint64_t results[2];
  GLWASM_Suspension * suspension;
  GLWASM_Result result;              /* of a run on the module's own context */
} Invocation;

static GLWASM_Result invoke_on(GRCORE_Context * context, GRCORE_EngineId caller,
    Invocation * v) {
  uint32_t count = 2;
  if (v->export_name) {
    return glwasm_runtime_invoke_suspendable(v->b->instance, context, caller,
        (uintptr_t)v->b, v->export_name, v->arguments, v->argument_count,
        v->results, &count, &v->suspension);
  }
  return glwasm_suspension_resume(v->resume, context, caller, (uintptr_t)v->b,
      v->results, &count, &v->suspension);
}

/* The bridge's entry on the module's own context: one boundary call into the
 * module. A suspension leaves the context's stack as it found it, so the run
 * finishes and the context is free for the next operation. An unwind (its own
 * budget, or a stop request it received from Tang's context) ends the run as
 * one. */
static GRCORE_Step own_entry(GRCORE_Context * context, void * state) {
  Invocation * v = (Invocation *)state;
  v->result = invoke_on(context, v->b->bridge_engine, v);
  return v->result == GLWASM_ERR_LIMIT ? GRCORE_STEP_UNWOUND : GRCORE_STEP_FINISHED;
}

/* Calls into the module: on Tang's context for a shared binding; on the
 * module's own for the other kind, in a run of it nested in this callback,
 * taken and given back around the run so that Tang's run may move to
 * another thread between operations. A call made while that run is open (an
 * import that reaches an operation of this module again) is a boundary call
 * inside it. */
static GLWASM_Result invoke(GLTANG_NativeCall * call, Invocation * v) {
  GBTW_Binding * b = v->b;
  if (!b->own) {
    return invoke_on(gltang_call_context(call), b->tang_engine, v);
  }
  if (b->own_depth) {
    return invoke_on(b->wasm_context, b->bridge_engine, v);
  }
  if (grcore_context_acquire(b->wasm_context) != GRCORE_OK) {
    return GLWASM_ERR_INVALID;
  }
  ++b->own_depth;
  GRCORE_Outcome outcome = GRCORE_OUTCOME_FINISHED;
  GRCORE_Result ran = grcore_run(b->wasm_context, own_entry, v, &outcome);
  --b->own_depth;
  (void)grcore_context_release(b->wasm_context);
  if (ran == GRCORE_OK && outcome == GRCORE_OUTCOME_FINISHED) {
    return v->result;
  }
  if (ran == GRCORE_ERR_LIMIT || ran == GRCORE_ERR_GUEST) {
    return GLWASM_ERR_LIMIT;
  }
  return GLWASM_ERR_INVALID;
}

/* One call of an operation or a native: `refs` become tokens, `ints` follow
 * them. */
static GLTANG_OpStatus enter(GLTANG_NativeCall * call, const Meta * meta,
    uint32_t entry, const char * export_name, bool resumable,
    const GLTANG_Handle * refs, size_t nrefs, const uint32_t * ints,
    size_t nints, bool * out_truthy) {
  GBTW_Binding * b = binding_of(call, meta->module);
  if (!b) {
    return fail(call, GLTANG_ERROR_HOST_FAILED);
  }
  Activation a;
  if (!activation_begin(b, &a, call, 0, resumable)) {
    return fail(call, GLTANG_ERROR_HOST_FAILED);
  }
  uint64_t arguments[6];
  size_t n = 0;
  for (size_t i = 0; i < nrefs; ++i) {
    uint64_t token = 0;
    if ((refs[i].scope || refs[i].index) && !(token = token_issue(b, refs[i]))) {
      activation_end(b, &a);
      return fail(call, GLTANG_ERROR_HOST_FAILED);
    }
    arguments[n++] = token;
  }
  for (size_t i = 0; i < nints; ++i) {
    arguments[n++] = ints[i];
  }
  Invocation v = {b, export_name, arguments, (uint32_t)n, NULL, {0, 0}, NULL, GLWASM_OK};
  GLWASM_Result r = invoke(call, &v);
  GLTANG_OpStatus status = settle(b, call, &a, entry, r, v.results, v.suspension, out_truthy);
  activation_end(b, &a);
  return status;
}

static GLTANG_OpStatus resume_entry(GLTANG_NativeCall * call, void * user,
    GLTANG_Handle state, GLTANG_Handle result) {
  const Meta * meta = (const Meta *)user;
  GBTW_Binding * b = binding_of(call, meta->module);
  if (!b) {
    return fail(call, GLTANG_ERROR_HOST_FAILED);
  }
  GLTANG_Handle word;
  int64_t header[3];
  size_t length = gltang_handle_array_length(call, state);
  if (length < 3) {
    return fail(call, GLTANG_ERROR_HOST_FAILED);
  }
  for (size_t i = 0; i < 3; ++i) {
    if (gltang_handle_array_get(call, state, i, &word) != GLTANG_OK ||
        gltang_handle_kind(call, word) != GLTANG_KIND_INTEGER) {
      return fail(call, GLTANG_ERROR_HOST_FAILED);
    }
    header[i] = gltang_handle_integer(call, word);
  }
  GLWASM_Suspension * suspension = pending_take(b, (uint64_t)header[0]);
  if (!suspension || header[1] <= 0 || header[1] > (int64_t)GENERATION_MAX) {
    /* Not this binding's, or abandoned (a restored snapshot, a collect). */
    return fail(call, GLTANG_ERROR_HOST_FAILED);
  }
  uint32_t entry = (uint32_t)header[2];
  Activation a;
  (void)activation_begin(b, &a, call, (uint32_t)header[1], true);
  bool ok = true;
  for (size_t i = 3; ok && i < length; ++i) {
    ok = gltang_handle_array_get(call, state, i, &word) == GLTANG_OK &&
        token_issue(b, word) != 0;
  }
  uint64_t token = ok ? token_issue(b, result) : 0;
  if (!token) {
    glwasm_suspension_abandon(suspension);
    activation_end(b, &a);
    return fail(call, GLTANG_ERROR_HOST_FAILED);
  }
  b->resume_token = token;
  Invocation v = {b, NULL, NULL, 0, suspension, {0, 0}, NULL, GLWASM_OK};
  GLWASM_Result r = invoke(call, &v);
  bool truthy = true;
  GLTANG_OpStatus status = settle(b, call, &a, entry, r, v.results, v.suspension, &truthy);
  activation_end(b, &a);
  return status;
}

/* ------------------------------------------------------------------------- */
/* Trampolines                                                               */
/* ------------------------------------------------------------------------- */

#define TM(user) ((const TypeMeta *)(user))

static GLTANG_OpStatus op(GLTANG_NativeCall * call, void * user, GLTANG_TypeOp o,
    const GLTANG_Handle * refs, size_t nrefs, const uint32_t * ints, size_t nints) {
  bool truthy = true;
  return enter(call, &TM(user)->base, (uint32_t)o, TM(user)->exports[o], true,
      refs, nrefs, ints, nints, &truthy);
}

#define BINARY(NAME, OP)                                                        \
  static GLTANG_OpStatus NAME(GLTANG_NativeCall * call, void * user,            \
      GLTANG_Handle self, GLTANG_Handle other, bool self_is_lhs,               \
      bool is_assignment) {                                                    \
    GLTANG_Handle refs[2] = {self, other};                                     \
    uint32_t ints[2] = {self_is_lhs ? 1u : 0u, is_assignment ? 1u : 0u};       \
    return op(call, user, OP, refs, 2, ints, 2);                               \
  }
BINARY(t_add, GLTANG_TYPE_OP_ADD)
BINARY(t_subtract, GLTANG_TYPE_OP_SUBTRACT)
BINARY(t_multiply, GLTANG_TYPE_OP_MULTIPLY)
BINARY(t_divide, GLTANG_TYPE_OP_DIVIDE)
BINARY(t_modulo, GLTANG_TYPE_OP_MODULO)

#define COMPARE(NAME, OP)                                                       \
  static GLTANG_OpStatus NAME(GLTANG_NativeCall * call, void * user,            \
      GLTANG_Handle self, GLTANG_Handle other, bool self_is_lhs) {             \
    GLTANG_Handle refs[2] = {self, other};                                     \
    uint32_t ints[1] = {self_is_lhs ? 1u : 0u};                                \
    return op(call, user, OP, refs, 2, ints, 1);                               \
  }
COMPARE(t_less, GLTANG_TYPE_OP_LESS)
COMPARE(t_less_equal, GLTANG_TYPE_OP_LESS_EQUAL)
COMPARE(t_greater, GLTANG_TYPE_OP_GREATER)
COMPARE(t_greater_equal, GLTANG_TYPE_OP_GREATER_EQUAL)
COMPARE(t_equal, GLTANG_TYPE_OP_EQUAL)
COMPARE(t_not_equal, GLTANG_TYPE_OP_NOT_EQUAL)

#define UNARY(NAME, OP)                                                         \
  static GLTANG_OpStatus NAME(GLTANG_NativeCall * call, void * user,            \
      GLTANG_Handle self) {                                                    \
    return op(call, user, OP, &self, 1, NULL, 0);                              \
  }
UNARY(t_negate, GLTANG_TYPE_OP_NEGATE)
UNARY(t_iterator_begin, GLTANG_TYPE_OP_ITERATOR_BEGIN)
UNARY(t_iterator_next, GLTANG_TYPE_OP_ITERATOR_NEXT)
UNARY(t_print, GLTANG_TYPE_OP_PRINT)
UNARY(t_to_string, GLTANG_TYPE_OP_TO_STRING)

static GLTANG_OpStatus t_copy(GLTANG_NativeCall * call, void * user, GLTANG_Handle self) {
  bool truthy = true;
  return enter(call, &TM(user)->base, GLTANG_TYPE_OP_COPY,
      TM(user)->exports[GLTANG_TYPE_OP_COPY], false, &self, 1, NULL, 0, &truthy);
}

static GLTANG_OpStatus t_truthy(GLTANG_NativeCall * call, void * user,
    GLTANG_Handle self, bool * out_truthy) {
  return enter(call, &TM(user)->base, GLTANG_TYPE_OP_TRUTHY,
      TM(user)->exports[GLTANG_TYPE_OP_TRUTHY], false, &self, 1, NULL, 0, out_truthy);
}

static GLTANG_OpStatus t_attribute_get(GLTANG_NativeCall * call, void * user,
    GLTANG_Handle self, GLTANG_Handle name) {
  GLTANG_Handle refs[2] = {self, name};
  return op(call, user, GLTANG_TYPE_OP_ATTRIBUTE_GET, refs, 2, NULL, 0);
}

static GLTANG_OpStatus t_attribute_set(GLTANG_NativeCall * call, void * user,
    GLTANG_Handle self, GLTANG_Handle name, GLTANG_Handle value) {
  GLTANG_Handle refs[3] = {self, name, value};
  return op(call, user, GLTANG_TYPE_OP_ATTRIBUTE_SET, refs, 3, NULL, 0);
}

static GLTANG_OpStatus t_index_get(GLTANG_NativeCall * call, void * user,
    GLTANG_Handle self, GLTANG_Handle index) {
  GLTANG_Handle refs[2] = {self, index};
  return op(call, user, GLTANG_TYPE_OP_INDEX_GET, refs, 2, NULL, 0);
}

static GLTANG_OpStatus t_index_set(GLTANG_NativeCall * call, void * user,
    GLTANG_Handle self, GLTANG_Handle index, GLTANG_Handle value) {
  GLTANG_Handle refs[3] = {self, index, value};
  return op(call, user, GLTANG_TYPE_OP_INDEX_SET, refs, 3, NULL, 0);
}

static GLTANG_OpStatus t_slice(GLTANG_NativeCall * call, void * user,
    GLTANG_Handle self, GLTANG_Handle start, GLTANG_Handle stop, GLTANG_Handle step) {
  GLTANG_Handle refs[4] = {self, start, stop, step};
  return op(call, user, GLTANG_TYPE_OP_SLICE, refs, 4, NULL, 0);
}

static bool array_of(GLTANG_NativeCall * call, const GLTANG_Handle * items,
    size_t count, GLTANG_Handle * out) {
  if (gltang_handle_make_array(call, count, out) != GLTANG_OK) {
    return false;
  }
  for (size_t i = 0; i < count; ++i) {
    if (gltang_handle_array_push(call, *out, items[i]) != GLTANG_OK) {
      return false;
    }
  }
  return true;
}

static GLTANG_OpStatus t_call(GLTANG_NativeCall * call, void * user,
    GLTANG_Handle self, const GLTANG_Handle * args, size_t argc) {
  GLTANG_Handle refs[2] = {self, {0, 0}};
  if (!array_of(call, args, argc, &refs[1])) {
    return fail(call, GLTANG_ERROR_HOST_FAILED);
  }
  return op(call, user, GLTANG_TYPE_OP_CALL, refs, 2, NULL, 0);
}

static GLTANG_OpStatus t_cast(GLTANG_NativeCall * call, void * user,
    GLTANG_Handle self, GLTANG_CastTarget target) {
  uint32_t ints[1] = {(uint32_t)target};
  return op(call, user, GLTANG_TYPE_OP_CAST, &self, 1, ints, 1);
}

// A module's raw bytes are plain data, so their snapshot form is the bytes
// themselves: written verbatim, and read back only at exactly that length.
static GRCORE_Result encode_bytes(const GRCORE_HostType * type, const void * bytes,
    uint8_t * out, size_t capacity, size_t * out_length) {
  *out_length = type->byte_count;
  if (capacity < type->byte_count) {
    return GRCORE_ERR_LIMIT;
  }
  memcpy(out, bytes, type->byte_count);
  return GRCORE_OK;
}

static GRCORE_Result decode_bytes(const GRCORE_HostType * type, const uint8_t * in,
    size_t length, void * bytes) {
  if (length != type->byte_count) {
    return GRCORE_ERR_CORRUPT;
  }
  memcpy(bytes, in, length);
  return GRCORE_OK;
}

static bool native_entry(GLTANG_NativeCall * call, void * user) {
  const NativeMeta * nm = (const NativeMeta *)user;
  size_t count = gltang_call_count(call);
  GLTANG_Handle refs[2] = {{0, 0}, {0, 0}};
  bool ok = gltang_handle_make_array(call, count, &refs[0]) == GLTANG_OK;
  for (size_t i = 0; ok && i < count; ++i) {
    GLTANG_Handle h;
    ok = gltang_call_arg(call, i, &h) == GLTANG_OK &&
        gltang_handle_array_push(call, refs[0], h) == GLTANG_OK;
  }
  ok = ok && gltang_call_bound(call, &refs[1]) == GLTANG_OK;
  if (!ok) {
    return false;
  }
  bool truthy = true;
  GLTANG_OpStatus status = enter(call, &nm->base, ENTRY_NATIVE, nm->export_name,
      nm->resumable, refs, 2, NULL, 0, &truthy);
  return status == GLTANG_OP_OK || status == GLTANG_OP_ERROR ||
      status == GLTANG_OP_PENDING;
}

/* ------------------------------------------------------------------------- */
/* The `tang.v1` imports                                                     */
/* ------------------------------------------------------------------------- */

#define R GLWASM_HOST_EXTERNREF
#define I GLWASM_HOST_I32
#define L GLWASM_HOST_I64
#define D GLWASM_HOST_F64

#define B(hc) ((GBTW_Binding *)(hc)->user)
#define ARG32(hc, i) ((uint32_t)(hc)->arguments[i])

static GLWASM_Result from_tang(GLTANG_Result r) {
  switch (r) {
    case GLTANG_OK:
      return GLWASM_OK;
    case GLTANG_ERR_LIMIT:
      return GLWASM_ERR_LIMIT;
    case GLTANG_ERR_OOM:
      return GLWASM_ERR_OOM;
    default:
      return GLWASM_ERR_INVALID;
  }
}

/* The current call and the handle of argument `i`, or a trap. */
#define CALL_OR_TRAP(hc, b, call)                                              \
  GBTW_Binding * b = B(hc);                                                    \
  if (!b->current) {                                                           \
    return GLWASM_ERR_INVALID;                                                 \
  }                                                                            \
  GLTANG_NativeCall * call = b->current->call
#define HANDLE_OR_TRAP(b, i, h)                                                \
  GLTANG_Handle h;                                                             \
  if (!token_resolve(b, hc->arguments[i], &h)) {                               \
    return GLWASM_ERR_INVALID;                                                 \
  }

static GLWASM_Result give(GBTW_Binding * b, GLTANG_Result r, GLTANG_Handle h,
    uint64_t * out) {
  if (r != GLTANG_OK) {
    return from_tang(r);
  }
  *out = token_issue(b, h);
  return *out ? GLWASM_OK : GLWASM_ERR_LIMIT;
}

/* Copies `length` bytes of the module's memory at `offset` into a buffer of
 * the binding's allocator (NULL for a zero length). */
static GLWASM_Result memory_in(GBTW_Binding * b, uint32_t offset,
    uint32_t length, char ** out) {
  *out = NULL;
  if (length == 0) {
    return GLWASM_OK;
  }
  if (!b->has_memory) {
    return GLWASM_ERR_INVALID;
  }
  char * buffer = (char *)gcu_allocator_malloc(b->alloc, length);
  if (!buffer) {
    return GLWASM_ERR_OOM;
  }
  if (glwasm_store_memory_read(b->store, b->memory, offset, buffer, length) != GLWASM_OK) {
    gcu_allocator_free(b->alloc, buffer);
    return GLWASM_ERR_INVALID;
  }
  *out = buffer;
  return GLWASM_OK;
}

static GLWASM_Result memory_out(GBTW_Binding * b, uint32_t offset,
    const void * bytes, size_t length) {
  if (length == 0) {
    return GLWASM_OK;
  }
  if (!b->has_memory) {
    return GLWASM_ERR_INVALID;
  }
  return glwasm_store_memory_write(b->store, b->memory, offset, bytes, length) == GLWASM_OK ?
      GLWASM_OK : GLWASM_ERR_INVALID;
}

/* The instance's type meta when it is an instance of one of this module's
 * types; NULL otherwise. */
static const TypeMeta * own_type(GBTW_Binding * b, GLTANG_NativeCall * call,
    GLTANG_Handle h) {
  const GLTANG_Type * t = gltang_handle_custom_type(call, h);
  if (!t) {
    return NULL;
  }
  for (size_t i = 0; i < b->module->type_count; ++i) {
    if (b->module->types[i].type == t) {
      return &b->module->types[i];
    }
  }
  return NULL;
}

/* READ */

static GLWASM_Result i_kind(const GLWASM_HostCall * hc, uint64_t * out) {
  CALL_OR_TRAP(hc, b, call);
  HANDLE_OR_TRAP(b, 0, h);
  out[0] = (uint32_t)gltang_handle_kind(call, h);
  return GLWASM_OK;
}

static GLWASM_Result i_bool(const GLWASM_HostCall * hc, uint64_t * out) {
  CALL_OR_TRAP(hc, b, call);
  HANDLE_OR_TRAP(b, 0, h);
  if (gltang_handle_kind(call, h) != GLTANG_KIND_BOOL) {
    return GLWASM_ERR_INVALID;
  }
  out[0] = gltang_handle_bool(call, h) ? 1u : 0u;
  return GLWASM_OK;
}

static GLWASM_Result i_int(const GLWASM_HostCall * hc, uint64_t * out) {
  CALL_OR_TRAP(hc, b, call);
  HANDLE_OR_TRAP(b, 0, h);
  if (gltang_handle_kind(call, h) != GLTANG_KIND_INTEGER) {
    return GLWASM_ERR_INVALID;
  }
  out[0] = (uint64_t)gltang_handle_integer(call, h);
  return GLWASM_OK;
}

static GLWASM_Result i_float(const GLWASM_HostCall * hc, uint64_t * out) {
  CALL_OR_TRAP(hc, b, call);
  HANDLE_OR_TRAP(b, 0, h);
  if (gltang_handle_kind(call, h) != GLTANG_KIND_FLOAT) {
    return GLWASM_ERR_INVALID;
  }
  double value = gltang_handle_float(call, h);
  memcpy(&out[0], &value, sizeof(value));
  return GLWASM_OK;
}

static const char * text_of(GLTANG_NativeCall * call, GLTANG_Handle h, size_t * length) {
  if (gltang_handle_kind(call, h) != GLTANG_KIND_STRING) {
    return NULL;
  }
  return gltang_handle_text(call, h, length);
}

static GLWASM_Result i_string_length(const GLWASM_HostCall * hc, uint64_t * out) {
  CALL_OR_TRAP(hc, b, call);
  HANDLE_OR_TRAP(b, 0, h);
  size_t length = 0;
  if (!text_of(call, h, &length) || length > UINT32_MAX) {
    return GLWASM_ERR_INVALID;
  }
  out[0] = (uint32_t)length;
  return GLWASM_OK;
}

static GLWASM_Result i_string_read(const GLWASM_HostCall * hc, uint64_t * out) {
  CALL_OR_TRAP(hc, b, call);
  HANDLE_OR_TRAP(b, 0, h);
  size_t length = 0;
  const char * text = text_of(call, h, &length);
  uint32_t offset = ARG32(hc, 1), to = ARG32(hc, 2), want = ARG32(hc, 3);
  if (!text || offset > length) {
    return GLWASM_ERR_INVALID;
  }
  size_t n = length - offset < want ? length - offset : want;
  GLWASM_Result r = memory_out(b, to, text + offset, n);
  out[0] = (uint32_t)n;
  return r;
}

static GLWASM_Result i_string_segments(const GLWASM_HostCall * hc, uint64_t * out) {
  CALL_OR_TRAP(hc, b, call);
  HANDLE_OR_TRAP(b, 0, h);
  if (gltang_handle_kind(call, h) != GLTANG_KIND_STRING) {
    return GLWASM_ERR_INVALID;
  }
  size_t n = gltang_handle_string_segments(call, h);
  if (n > UINT32_MAX) {
    return GLWASM_ERR_INVALID;
  }
  out[0] = (uint32_t)n;
  return GLWASM_OK;
}

static void put32(uint8_t * at, uint32_t v) {
  at[0] = (uint8_t)v;
  at[1] = (uint8_t)(v >> 8);
  at[2] = (uint8_t)(v >> 16);
  at[3] = (uint8_t)(v >> 24);
}

static GLWASM_Result i_string_segment(const GLWASM_HostCall * hc, uint64_t * out) {
  (void)out;
  CALL_OR_TRAP(hc, b, call);
  HANDLE_OR_TRAP(b, 0, h);
  GLTANG_StringSegment segment;
  memset(&segment, 0, sizeof(segment));
  segment.size = sizeof(segment);
  if (gltang_handle_kind(call, h) != GLTANG_KIND_STRING ||
      !gltang_handle_string_segment(call, h, ARG32(hc, 1), &segment) ||
      segment.offset > UINT32_MAX || segment.length > UINT32_MAX) {
    return GLWASM_ERR_INVALID;
  }
  uint8_t record[12];
  put32(record, (uint32_t)segment.offset);
  put32(record + 4, (uint32_t)segment.length);
  put32(record + 8, (uint32_t)segment.encoding);
  return memory_out(b, ARG32(hc, 2), record, sizeof(record));
}

static GLWASM_Result i_array_length(const GLWASM_HostCall * hc, uint64_t * out) {
  CALL_OR_TRAP(hc, b, call);
  HANDLE_OR_TRAP(b, 0, h);
  if (gltang_handle_kind(call, h) != GLTANG_KIND_ARRAY) {
    return GLWASM_ERR_INVALID;
  }
  size_t n = gltang_handle_array_length(call, h);
  if (n > UINT32_MAX) {
    return GLWASM_ERR_INVALID;
  }
  out[0] = (uint32_t)n;
  return GLWASM_OK;
}

static GLWASM_Result i_array_get(const GLWASM_HostCall * hc, uint64_t * out) {
  CALL_OR_TRAP(hc, b, call);
  HANDLE_OR_TRAP(b, 0, h);
  GLTANG_Handle item;
  return give(b, gltang_handle_array_get(call, h, ARG32(hc, 1), &item), item, out);
}

static GLWASM_Result i_map_count(const GLWASM_HostCall * hc, uint64_t * out) {
  CALL_OR_TRAP(hc, b, call);
  HANDLE_OR_TRAP(b, 0, h);
  if (gltang_handle_kind(call, h) != GLTANG_KIND_MAP) {
    return GLWASM_ERR_INVALID;
  }
  size_t n = gltang_handle_map_count(call, h);
  if (n > UINT32_MAX) {
    return GLWASM_ERR_INVALID;
  }
  out[0] = (uint32_t)n;
  return GLWASM_OK;
}

static GLWASM_Result i_map_get(const GLWASM_HostCall * hc, uint64_t * out) {
  CALL_OR_TRAP(hc, b, call);
  HANDLE_OR_TRAP(b, 0, h);
  char * key = NULL;
  uint32_t length = ARG32(hc, 2);
  GLWASM_Result r = memory_in(b, ARG32(hc, 1), length, &key);
  if (r != GLWASM_OK) {
    return r;
  }
  bool found = false;
  GLTANG_Handle value = {0, 0};
  GLTANG_Result t = gltang_handle_map_get(call, h, key ? key : "", length, &found, &value);
  gcu_allocator_free(b->alloc, key);
  if (t == GLTANG_OK && !found) {
    out[0] = 0;
    return GLWASM_OK;
  }
  return give(b, t, value, out);
}

static GLWASM_Result i_map_key_at(const GLWASM_HostCall * hc, uint64_t * out) {
  CALL_OR_TRAP(hc, b, call);
  HANDLE_OR_TRAP(b, 0, h);
  GLTANG_Handle item;
  return give(b, gltang_handle_map_key_at(call, h, ARG32(hc, 1), &item), item, out);
}

static GLWASM_Result i_map_value_at(const GLWASM_HostCall * hc, uint64_t * out) {
  CALL_OR_TRAP(hc, b, call);
  HANDLE_OR_TRAP(b, 0, h);
  GLTANG_Handle item;
  return give(b, gltang_handle_map_value_at(call, h, ARG32(hc, 1), &item), item, out);
}

static GLWASM_Result i_type_of(const GLWASM_HostCall * hc, uint64_t * out) {
  CALL_OR_TRAP(hc, b, call);
  HANDLE_OR_TRAP(b, 0, h);
  const TypeMeta * tm = own_type(b, call, h);
  out[0] = tm ? tm->base.index : UINT32_MAX;
  return GLWASM_OK;
}

static GLWASM_Result i_slot_get(const GLWASM_HostCall * hc, uint64_t * out) {
  CALL_OR_TRAP(hc, b, call);
  HANDLE_OR_TRAP(b, 0, h);
  if (!own_type(b, call, h)) {
    return GLWASM_ERR_INVALID;
  }
  GLTANG_Handle item;
  return give(b, gltang_handle_custom_slot_get(call, h, ARG32(hc, 1), &item), item, out);
}

static GLWASM_Result i_bytes_read(const GLWASM_HostCall * hc, uint64_t * out) {
  (void)out;
  CALL_OR_TRAP(hc, b, call);
  HANDLE_OR_TRAP(b, 0, h);
  const TypeMeta * tm = own_type(b, call, h);
  uint32_t offset = ARG32(hc, 1), to = ARG32(hc, 2), length = ARG32(hc, 3);
  if (!tm || offset > gltang_type_byte_count(tm->type) ||
      length > gltang_type_byte_count(tm->type) - offset) {
    return GLWASM_ERR_INVALID;
  }
  if (length == 0) {
    return GLWASM_OK;
  }
  char * buffer = (char *)gcu_allocator_malloc(b->alloc, length);
  if (!buffer) {
    return GLWASM_ERR_OOM;
  }
  GLWASM_Result r = from_tang(gltang_handle_custom_read_bytes(call, h, offset, buffer, length));
  if (r == GLWASM_OK) {
    r = memory_out(b, to, buffer, length);
  }
  gcu_allocator_free(b->alloc, buffer);
  return r;
}

/* CREATE */

static GLWASM_Result i_null(const GLWASM_HostCall * hc, uint64_t * out) {
  CALL_OR_TRAP(hc, b, call);
  GLTANG_Handle h;
  return give(b, gltang_handle_make_null(call, &h), h, out);
}

static GLWASM_Result i_bool_new(const GLWASM_HostCall * hc, uint64_t * out) {
  CALL_OR_TRAP(hc, b, call);
  GLTANG_Handle h;
  return give(b, gltang_handle_make_bool(call, ARG32(hc, 0) != 0, &h), h, out);
}

static GLWASM_Result i_int_new(const GLWASM_HostCall * hc, uint64_t * out) {
  CALL_OR_TRAP(hc, b, call);
  GLTANG_Handle h;
  return give(b, gltang_handle_make_integer(call, (int64_t)hc->arguments[0], &h), h, out);
}

static GLWASM_Result i_float_new(const GLWASM_HostCall * hc, uint64_t * out) {
  CALL_OR_TRAP(hc, b, call);
  double value;
  memcpy(&value, &hc->arguments[0], sizeof(value));
  GLTANG_Handle h;
  return give(b, gltang_handle_make_float(call, value, &h), h, out);
}

static GLWASM_Result i_string_new(const GLWASM_HostCall * hc, uint64_t * out) {
  CALL_OR_TRAP(hc, b, call);
  uint32_t encoding = ARG32(hc, 2);
  if (encoding > (uint32_t)GLTANG_UNICODE_STRING_TYPE_JAVASCRIPT) {
    return GLWASM_ERR_INVALID;
  }
  char * text = NULL;
  uint32_t length = ARG32(hc, 1);
  GLWASM_Result r = memory_in(b, ARG32(hc, 0), length, &text);
  if (r != GLWASM_OK) {
    return r;
  }
  GLTANG_Handle h;
  GLTANG_Result t = gltang_handle_make_string(call, text ? text : "", length,
      (GLTANG_String_Type)encoding, &h);
  gcu_allocator_free(b->alloc, text);
  return give(b, t, h, out);
}

static GLWASM_Result i_concat(const GLWASM_HostCall * hc, uint64_t * out) {
  CALL_OR_TRAP(hc, b, call);
  HANDLE_OR_TRAP(b, 0, first);
  HANDLE_OR_TRAP(b, 1, second);
  GLTANG_Handle h;
  return give(b, gltang_handle_make_concat(call, first, second, &h), h, out);
}

static GLWASM_Result i_array_new(const GLWASM_HostCall * hc, uint64_t * out) {
  CALL_OR_TRAP(hc, b, call);
  GLTANG_Handle h;
  return give(b, gltang_handle_make_array(call, ARG32(hc, 0), &h), h, out);
}

static GLWASM_Result i_array_push(const GLWASM_HostCall * hc, uint64_t * out) {
  (void)out;
  CALL_OR_TRAP(hc, b, call);
  HANDLE_OR_TRAP(b, 0, array);
  HANDLE_OR_TRAP(b, 1, value);
  return from_tang(gltang_handle_array_push(call, array, value));
}

static GLWASM_Result i_map_new(const GLWASM_HostCall * hc, uint64_t * out) {
  CALL_OR_TRAP(hc, b, call);
  GLTANG_Handle h;
  return give(b, gltang_handle_make_map(call, ARG32(hc, 0), &h), h, out);
}

static GLWASM_Result i_map_set(const GLWASM_HostCall * hc, uint64_t * out) {
  (void)out;
  CALL_OR_TRAP(hc, b, call);
  HANDLE_OR_TRAP(b, 0, map);
  HANDLE_OR_TRAP(b, 3, value);
  char * key = NULL;
  uint32_t length = ARG32(hc, 2);
  GLWASM_Result r = memory_in(b, ARG32(hc, 1), length, &key);
  if (r != GLWASM_OK) {
    return r;
  }
  r = from_tang(gltang_handle_map_set(call, map, key ? key : "", length,
      GLTANG_UNICODE_STRING_TYPE_TRUSTED, value));
  gcu_allocator_free(b->alloc, key);
  return r;
}

/* DEFINE */

static GLWASM_Result i_new(const GLWASM_HostCall * hc, uint64_t * out) {
  CALL_OR_TRAP(hc, b, call);
  uint32_t index = ARG32(hc, 0);
  if (index >= b->module->type_count) {
    return GLWASM_ERR_INVALID;
  }
  GLTANG_Handle h;
  return give(b, gltang_handle_make_custom(call, b->module->types[index].type, &h), h, out);
}

static GLWASM_Result i_slot_set(const GLWASM_HostCall * hc, uint64_t * out) {
  (void)out;
  CALL_OR_TRAP(hc, b, call);
  HANDLE_OR_TRAP(b, 0, h);
  HANDLE_OR_TRAP(b, 2, value);
  if (!own_type(b, call, h)) {
    return GLWASM_ERR_INVALID;
  }
  return from_tang(gltang_handle_custom_slot_set(call, h, ARG32(hc, 1), value));
}

static GLWASM_Result i_bytes_write(const GLWASM_HostCall * hc, uint64_t * out) {
  (void)out;
  CALL_OR_TRAP(hc, b, call);
  HANDLE_OR_TRAP(b, 0, h);
  const TypeMeta * tm = own_type(b, call, h);
  uint32_t offset = ARG32(hc, 1), length = ARG32(hc, 3);
  if (!tm || offset > gltang_type_byte_count(tm->type) ||
      length > gltang_type_byte_count(tm->type) - offset) {
    return GLWASM_ERR_INVALID;
  }
  char * bytes = NULL;
  GLWASM_Result r = memory_in(b, ARG32(hc, 2), length, &bytes);
  if (r == GLWASM_OK && length) {
    r = from_tang(gltang_handle_custom_write_bytes(call, h, offset, bytes, length));
  }
  gcu_allocator_free(b->alloc, bytes);
  return r;
}

static GLWASM_Result i_set_error(const GLWASM_HostCall * hc, uint64_t * out) {
  (void)out;
  CALL_OR_TRAP(hc, b, call);
  HANDLE_OR_TRAP(b, 0, h);
  if (!own_type(b, call, h)) {
    return GLWASM_ERR_INVALID;
  }
  return from_tang(gltang_handle_custom_set_error(call, h, ARG32(hc, 1) != 0));
}

/* CALL */

static GLWASM_Result i_call(const GLWASM_HostCall * hc, uint64_t * out) {
  (void)out;
  CALL_OR_TRAP(hc, b, call);
  Activation * a = b->current;
  if (!a->resumable) {
    return GLWASM_ERR_INVALID;
  }
  HANDLE_OR_TRAP(b, 0, callee);
  a->argc = 0;
  if (hc->arguments[1] != 0) {
    HANDLE_OR_TRAP(b, 1, args);
    if (gltang_handle_kind(call, args) != GLTANG_KIND_ARRAY) {
      return GLWASM_ERR_INVALID;
    }
    size_t n = gltang_handle_array_length(call, args);
    if (n > GLTANG_GUEST_CALL_ARGS_MAX) {
      return GLWASM_ERR_INVALID;
    }
    for (size_t i = 0; i < n; ++i) {
      GLTANG_Result r = gltang_handle_array_get(call, args, i, &a->args[i]);
      if (r != GLTANG_OK) {
        return from_tang(r);
      }
    }
    a->argc = (uint32_t)n;
  }
  a->callee = callee;
  a->requested = true;
  return GLWASM_ERR_SUSPENDED;
}

/* The suspended `call` is continued: its result is the callee's value. */
static GLWASM_Result i_call_resume(const GLWASM_HostCall * hc, uint64_t * out) {
  GBTW_Binding * b = B(hc);
  out[0] = b->resume_token;
  b->resume_token = 0;
  return out[0] ? GLWASM_OK : GLWASM_ERR_INVALID;
}

/* PERSIST */

static GLWASM_Result i_promote(const GLWASM_HostCall * hc, uint64_t * out) {
  CALL_OR_TRAP(hc, b, call);
  HANDLE_OR_TRAP(b, 0, h);
  if (b->next_generation > GENERATION_MAX) {
    return GLWASM_ERR_LIMIT;
  }
  size_t slot = b->persist_count;
  for (size_t i = 0; i < b->persist_count; ++i) {
    if (b->persist[i].generation == 0) {
      slot = i;
      break;
    }
  }
  if (slot == b->persist_count) {
    if (slot >= UINT32_MAX - 1u) {
      return GLWASM_ERR_LIMIT;
    }
    if (b->persist_count == b->persist_capacity) {
      size_t capacity = b->persist_capacity ? b->persist_capacity * 2u : 8u;
      Persist * grown = (Persist *)gcu_allocator_realloc(b->alloc, b->persist,
          capacity * sizeof(*grown));
      if (!grown) {
        return GLWASM_ERR_OOM;
      }
      b->persist = grown;
      b->persist_capacity = capacity;
    }
    b->persist[slot].generation = 0;
  }
  GLTANG_Persistent p = {0};
  GRCORE_HandleToken pin = GRCORE_HANDLE_TOKEN_INIT;
  GLTANG_Result r = b->own ? gltang_call_pin(call, h, b->holder, &pin)
                           : gltang_handle_promote(call, h, &p);
  if (r != GLTANG_OK) {
    return from_tang(r);
  }
  if (slot == b->persist_count) {
    ++b->persist_count;
  }
  uint32_t generation = b->next_generation++;
  b->persist[slot].persistent = p;
  b->persist[slot].pin = pin;
  b->persist[slot].generation = generation;
  out[0] = TOKEN_PERSISTENT | token_make(generation, (uint32_t)slot);
  return GLWASM_OK;
}

static GLWASM_Result i_release(const GLWASM_HostCall * hc, uint64_t * out) {
  (void)out;
  CALL_OR_TRAP(hc, b, call);
  Persist * p = persist_of(b, hc->arguments[0]);
  if (!p) {
    return GLWASM_ERR_INVALID;
  }
  p->generation = 0;
  if (b->own) {
    GRCORE_HandleStatus st = grcore_handles_release(b->table, p->pin, b->wasm_context);
    return st == GRCORE_HANDLE_LIVE || st == GRCORE_HANDLE_TOMBSTONE ? GLWASM_OK : GLWASM_ERR_INVALID;
  }
  return from_tang(gltang_persistent_release(call, p->persistent));
}

typedef struct ImportDef {
  const char * field;
  uint32_t grant;
  GLWASM_HostFunctionResults function;
  GLWASM_HostResumeFunctionResults resume;
  GLWASM_HostValueType params[4];
  uint32_t nparams;
  GLWASM_HostValueType results[1];
  uint32_t nresults;
} ImportDef;

static const ImportDef imports[] = {
  {"kind", GBTW_GRANT_READ, i_kind, NULL, {R}, 1, {I}, 1},
  {"bool", GBTW_GRANT_READ, i_bool, NULL, {R}, 1, {I}, 1},
  {"int", GBTW_GRANT_READ, i_int, NULL, {R}, 1, {L}, 1},
  {"float", GBTW_GRANT_READ, i_float, NULL, {R}, 1, {D}, 1},
  {"string_length", GBTW_GRANT_READ, i_string_length, NULL, {R}, 1, {I}, 1},
  {"string_read", GBTW_GRANT_READ, i_string_read, NULL, {R, I, I, I}, 4, {I}, 1},
  {"string_segments", GBTW_GRANT_READ, i_string_segments, NULL, {R}, 1, {I}, 1},
  {"string_segment", GBTW_GRANT_READ, i_string_segment, NULL, {R, I, I}, 3, {I}, 0},
  {"array_length", GBTW_GRANT_READ, i_array_length, NULL, {R}, 1, {I}, 1},
  {"array_get", GBTW_GRANT_READ, i_array_get, NULL, {R, I}, 2, {R}, 1},
  {"map_count", GBTW_GRANT_READ, i_map_count, NULL, {R}, 1, {I}, 1},
  {"map_get", GBTW_GRANT_READ, i_map_get, NULL, {R, I, I}, 3, {R}, 1},
  {"map_key_at", GBTW_GRANT_READ, i_map_key_at, NULL, {R, I}, 2, {R}, 1},
  {"map_value_at", GBTW_GRANT_READ, i_map_value_at, NULL, {R, I}, 2, {R}, 1},
  {"type_of", GBTW_GRANT_READ, i_type_of, NULL, {R}, 1, {I}, 1},
  {"slot_get", GBTW_GRANT_READ, i_slot_get, NULL, {R, I}, 2, {R}, 1},
  {"bytes_read", GBTW_GRANT_READ, i_bytes_read, NULL, {R, I, I, I}, 4, {I}, 0},
  {"null", GBTW_GRANT_CREATE, i_null, NULL, {R}, 0, {R}, 1},
  {"bool_new", GBTW_GRANT_CREATE, i_bool_new, NULL, {I}, 1, {R}, 1},
  {"int_new", GBTW_GRANT_CREATE, i_int_new, NULL, {L}, 1, {R}, 1},
  {"float_new", GBTW_GRANT_CREATE, i_float_new, NULL, {D}, 1, {R}, 1},
  {"string_new", GBTW_GRANT_CREATE, i_string_new, NULL, {I, I, I}, 3, {R}, 1},
  {"concat", GBTW_GRANT_CREATE, i_concat, NULL, {R, R}, 2, {R}, 1},
  {"array_new", GBTW_GRANT_CREATE, i_array_new, NULL, {I}, 1, {R}, 1},
  {"array_push", GBTW_GRANT_CREATE, i_array_push, NULL, {R, R}, 2, {I}, 0},
  {"map_new", GBTW_GRANT_CREATE, i_map_new, NULL, {I}, 1, {R}, 1},
  {"map_set", GBTW_GRANT_CREATE, i_map_set, NULL, {R, I, I, R}, 4, {I}, 0},
  {"new", GBTW_GRANT_DEFINE, i_new, NULL, {I}, 1, {R}, 1},
  {"slot_set", GBTW_GRANT_DEFINE, i_slot_set, NULL, {R, I, R}, 3, {I}, 0},
  {"bytes_write", GBTW_GRANT_DEFINE, i_bytes_write, NULL, {R, I, I, I}, 4, {I}, 0},
  {"set_error", GBTW_GRANT_DEFINE, i_set_error, NULL, {R, I}, 2, {I}, 0},
  {"call", GBTW_GRANT_CALL, i_call, i_call_resume, {R, R}, 2, {R}, 1},
  {"promote", GBTW_GRANT_PERSIST, i_promote, NULL, {R}, 1, {R}, 1},
  {"release", GBTW_GRANT_PERSIST, i_release, NULL, {R}, 1, {I}, 0},
};

#define IMPORT_COUNT (sizeof(imports) / sizeof(imports[0]))

/* ------------------------------------------------------------------------- */
/* Making a module                                                           */
/* ------------------------------------------------------------------------- */

/* The parameters an operation's export takes (bridge.h). */
static uint32_t op_params(GLTANG_TypeOp o, GLWASM_HostValueType * p) {
  switch (o) {
    case GLTANG_TYPE_OP_ADD:
    case GLTANG_TYPE_OP_SUBTRACT:
    case GLTANG_TYPE_OP_MULTIPLY:
    case GLTANG_TYPE_OP_DIVIDE:
    case GLTANG_TYPE_OP_MODULO:
      p[0] = R; p[1] = R; p[2] = I; p[3] = I;
      return 4;
    case GLTANG_TYPE_OP_LESS:
    case GLTANG_TYPE_OP_LESS_EQUAL:
    case GLTANG_TYPE_OP_GREATER:
    case GLTANG_TYPE_OP_GREATER_EQUAL:
    case GLTANG_TYPE_OP_EQUAL:
    case GLTANG_TYPE_OP_NOT_EQUAL:
      p[0] = R; p[1] = R; p[2] = I;
      return 3;
    case GLTANG_TYPE_OP_ATTRIBUTE_GET:
    case GLTANG_TYPE_OP_INDEX_GET:
    case GLTANG_TYPE_OP_CALL:
      p[0] = R; p[1] = R;
      return 2;
    case GLTANG_TYPE_OP_ATTRIBUTE_SET:
    case GLTANG_TYPE_OP_INDEX_SET:
      p[0] = R; p[1] = R; p[2] = R;
      return 3;
    case GLTANG_TYPE_OP_SLICE:
      p[0] = R; p[1] = R; p[2] = R; p[3] = R;
      return 4;
    case GLTANG_TYPE_OP_CAST:
      p[0] = R; p[1] = I;
      return 2;
    default:
      p[0] = R;
      return 1;
  }
}

/* Whether a module's export has exactly these parameters and results. */
static GLWASM_Result check_export(const GLWASM_Module * wasm, const char * name,
    const GLWASM_HostValueType * params, uint32_t nparams,
    const GLWASM_HostValueType * results, uint32_t nresults) {
  GLWASM_HostValueType p[8], r[4];
  uint32_t np = 8, nr = 4;
  GLWASM_Result got = glwasm_module_export_function_type(wasm, name,
      strlen(name), p, &np, r, &nr);
  if (got == GLWASM_ERR_LIMIT) {
    return GLWASM_ERR_INVALID;
  }
  if (got != GLWASM_OK) {
    return got;
  }
  if (np != nparams || nr != nresults ||
      memcmp(p, params, nparams * sizeof(*p)) != 0 ||
      memcmp(r, results, nresults * sizeof(*r)) != 0) {
    return GLWASM_ERR_INVALID;
  }
  return GLWASM_OK;
}

static char * copy_string(const GBTW_Allocator * alloc, const char * s) {
  size_t n = strlen(s) + 1u;
  char * out = (char *)gcu_allocator_malloc(alloc, n);
  if (out) {
    memcpy(out, s, n);
  }
  return out;
}

static void module_free(GBTW_Module * m) {
  if (!m) {
    return;
  }
  for (size_t i = 0; m->types && i < m->type_count; ++i) {
    for (size_t o = 0; o < GLTANG_TYPE_OP_COUNT; ++o) {
      gcu_allocator_free(m->alloc, m->types[i].exports[o]);
    }
  }
  for (size_t i = 0; m->natives && i < m->native_count; ++i) {
    gcu_allocator_free(m->alloc, m->natives[i].export_name);
  }
  gcu_allocator_free(m->alloc, m->types);
  gcu_allocator_free(m->alloc, m->natives);
  gltang_type_registry_release(m->registry);
  gltang_library_release(m->library);
  if (m->wasm) {
    glwasm_module_destroy(m->wasm);
  }
  gcu_allocator_free(m->alloc, m);
}

static void error_reset(GBTW_ManifestError * error) {
  if (error) {
    error->type = -1;
    error->native = -1;
    error->operation = -1;
    error->wasm = GLWASM_OK;
    error->tang = GLTANG_OK;
  }
}

static GBTW_Result build_type(GBTW_Module * m, size_t i, const GBTW_TypeSpec * spec,
    GBTW_ManifestError * error) {
  TypeMeta * tm = &m->types[i];
  tm->base.module = m;
  tm->base.index = (uint32_t)i;
  tm->base.is_native = false;
  if (error) {
    error->type = (int64_t)i;
  }
  if (spec->size < sizeof(GBTW_TypeSpec) || !spec->name) {
    return GBTW_ERR_INVALID;
  }
  static const GLWASM_HostValueType answer_results[2] = {I, R};
  static const GLWASM_HostValueType truthy_results[2] = {I, I};
  GLTANG_TypeDescriptor desc = GLTANG_TYPE_DESCRIPTOR_INIT;
  GRCORE_HostType * h = &desc.header;
  GLTANG_TypeTable * d = &desc.table;
  h->name = spec->name;
  h->version = spec->version;
  h->slot_count = spec->slot_count;
  h->byte_count = spec->byte_count;
  // Every operation runs on whichever thread holds the context: the bridge
  // has no thread-affine state of its own. A flag Tang does not know is left
  // in, for the registry to refuse.
  h->flags = spec->flags | GRCORE_HOST_TYPE_THREAD_SAFE;
  h->user = tm;
  h->weak_slots = spec->weak_slots;
  h->weak_slot_count = spec->weak_slot_count;
  if (spec->byte_count) {
    h->encode = encode_bytes;
    h->decode = decode_bytes;
  }
  for (size_t o = 0; o < GLTANG_TYPE_OP_COUNT; ++o) {
    const char * name = spec->exports[o];
    if (!name) {
      continue;
    }
    if (error) {
      error->operation = (int64_t)o;
    }
    GLWASM_HostValueType params[4];
    uint32_t nparams = op_params((GLTANG_TypeOp)o, params);
    GLWASM_Result checked = check_export(m->wasm, name, params, nparams,
        o == GLTANG_TYPE_OP_TRUTHY ? truthy_results : answer_results, 2);
    if (checked != GLWASM_OK) {
      if (error) {
        error->wasm = checked;
      }
      return GBTW_ERR_FORMAT;
    }
    if (!(tm->exports[o] = copy_string(m->alloc, name))) {
      return GBTW_ERR_OOM;
    }
    if (o != GLTANG_TYPE_OP_TRUTHY && o != GLTANG_TYPE_OP_COPY) {
      d->resumable_ops |= 1u << o;
    }
  }
  if (error) {
    error->operation = -1;
  }
  const char * const * e = (const char * const *)tm->exports;
  d->add = e[GLTANG_TYPE_OP_ADD] ? t_add : NULL;
  d->subtract = e[GLTANG_TYPE_OP_SUBTRACT] ? t_subtract : NULL;
  d->multiply = e[GLTANG_TYPE_OP_MULTIPLY] ? t_multiply : NULL;
  d->divide = e[GLTANG_TYPE_OP_DIVIDE] ? t_divide : NULL;
  d->modulo = e[GLTANG_TYPE_OP_MODULO] ? t_modulo : NULL;
  d->negate = e[GLTANG_TYPE_OP_NEGATE] ? t_negate : NULL;
  d->less = e[GLTANG_TYPE_OP_LESS] ? t_less : NULL;
  d->less_equal = e[GLTANG_TYPE_OP_LESS_EQUAL] ? t_less_equal : NULL;
  d->greater = e[GLTANG_TYPE_OP_GREATER] ? t_greater : NULL;
  d->greater_equal = e[GLTANG_TYPE_OP_GREATER_EQUAL] ? t_greater_equal : NULL;
  d->equal = e[GLTANG_TYPE_OP_EQUAL] ? t_equal : NULL;
  d->not_equal = e[GLTANG_TYPE_OP_NOT_EQUAL] ? t_not_equal : NULL;
  d->attribute_get = e[GLTANG_TYPE_OP_ATTRIBUTE_GET] ? t_attribute_get : NULL;
  d->attribute_set = e[GLTANG_TYPE_OP_ATTRIBUTE_SET] ? t_attribute_set : NULL;
  d->index_get = e[GLTANG_TYPE_OP_INDEX_GET] ? t_index_get : NULL;
  d->index_set = e[GLTANG_TYPE_OP_INDEX_SET] ? t_index_set : NULL;
  d->slice = e[GLTANG_TYPE_OP_SLICE] ? t_slice : NULL;
  d->iterator_begin = e[GLTANG_TYPE_OP_ITERATOR_BEGIN] ? t_iterator_begin : NULL;
  d->iterator_next = e[GLTANG_TYPE_OP_ITERATOR_NEXT] ? t_iterator_next : NULL;
  d->call = e[GLTANG_TYPE_OP_CALL] ? t_call : NULL;
  d->cast = e[GLTANG_TYPE_OP_CAST] ? t_cast : NULL;
  d->truthy = e[GLTANG_TYPE_OP_TRUTHY] ? t_truthy : NULL;
  d->print = e[GLTANG_TYPE_OP_PRINT] ? t_print : NULL;
  d->to_string = e[GLTANG_TYPE_OP_TO_STRING] ? t_to_string : NULL;
  d->copy = e[GLTANG_TYPE_OP_COPY] ? t_copy : NULL;
  if (d->resumable_ops) {
    d->continuations = continuations;
    d->continuation_count = 1;
  }
  GLTANG_Result added = gltang_type_registry_add(m->registry, &desc, &tm->type);
  if (added != GLTANG_OK) {
    if (error) {
      error->tang = added;
    }
    return added == GLTANG_ERR_OOM ? GBTW_ERR_OOM : GBTW_ERR_FORMAT;
  }
  if (error) {
    error->type = -1;
  }
  return GBTW_OK;
}

static GBTW_Result build_native(GBTW_Module * m, size_t i, const GBTW_NativeSpec * spec,
    GBTW_ManifestError * error) {
  static const GLWASM_HostValueType params[2] = {R, R};
  static const GLWASM_HostValueType results[2] = {I, R};
  NativeMeta * nm = &m->natives[i];
  nm->base.module = m;
  nm->base.index = (uint32_t)i;
  nm->base.is_native = true;
  nm->resumable = spec->resumable;
  if (error) {
    error->native = (int64_t)i;
  }
  if (spec->size < sizeof(GBTW_NativeSpec) || !spec->name || !spec->export_name) {
    return GBTW_ERR_INVALID;
  }
  GLWASM_Result checked = check_export(m->wasm, spec->export_name, params, 2, results, 2);
  if (checked != GLWASM_OK) {
    if (error) {
      error->wasm = checked;
    }
    return GBTW_ERR_FORMAT;
  }
  if (!(nm->export_name = copy_string(m->alloc, spec->export_name))) {
    return GBTW_ERR_OOM;
  }
  GLTANG_Result r = gltang_library_add_native(m->library, spec->name, native_entry, nm);
  if (r == GLTANG_OK && spec->resumable) {
    r = gltang_library_mark_resumable(m->library, spec->name, continuations, 1);
  }
  if (r != GLTANG_OK) {
    if (error) {
      error->tang = r;
    }
    return r == GLTANG_ERR_OOM ? GBTW_ERR_OOM : GBTW_ERR_FORMAT;
  }
  if (error) {
    error->native = -1;
  }
  return GBTW_OK;
}

GBTW_Result gbtw_module_create(GLWASM_Module * wasm, const GBTW_ModuleSpec * spec,
    GBTW_ManifestError * error, GBTW_Module ** out_module) {
  error_reset(error);
  if (!wasm || !spec || !out_module || spec->size < sizeof(GBTW_ModuleSpec) ||
      (spec->type_count && !spec->types) || (spec->native_count && !spec->natives) ||
      (spec->native_count && !spec->library_name)) {
    return GBTW_ERR_INVALID;
  }
  if (spec->type_count > GBTW_TYPES_MAX || spec->native_count > GBTW_NATIVES_MAX) {
    return GBTW_ERR_LIMIT;
  }
  const GBTW_Allocator * alloc = gbtw_allocator_default();
  GBTW_Module * m = (GBTW_Module *)gcu_allocator_calloc(alloc, 1, sizeof(*m));
  if (!m) {
    return GBTW_ERR_OOM;
  }
  m->alloc = alloc;
  gcu_atomic_size_init(&m->refs, 1);
  m->type_count = spec->type_count;
  m->native_count = spec->native_count;
  GBTW_Result result = GBTW_OK;
  if ((spec->type_count &&
          !(m->types = (TypeMeta *)gcu_allocator_calloc(alloc, spec->type_count, sizeof(TypeMeta)))) ||
      (spec->native_count &&
          !(m->natives = (NativeMeta *)gcu_allocator_calloc(alloc, spec->native_count, sizeof(NativeMeta)))) ||
      gltang_type_registry_create(&m->registry) != GLTANG_OK) {
    result = GBTW_ERR_OOM;
  }
  if (result == GBTW_OK && spec->native_count) {
    GLTANG_Result r = gltang_library_create(spec->library_name, &m->library);
    if (r != GLTANG_OK) {
      if (error) {
        error->tang = r;
      }
      result = r == GLTANG_ERR_OOM ? GBTW_ERR_OOM : GBTW_ERR_INVALID;
    }
  }
  m->wasm = wasm;
  for (size_t i = 0; result == GBTW_OK && i < spec->type_count; ++i) {
    result = build_type(m, i, &spec->types[i], error);
  }
  for (size_t i = 0; result == GBTW_OK && i < spec->native_count; ++i) {
    result = build_native(m, i, &spec->natives[i], error);
  }
  if (result != GBTW_OK) {
    m->wasm = NULL;  /* the caller's on failure */
    module_free(m);
    return result;
  }
  *out_module = m;
  return GBTW_OK;
}

GBTW_Module * gbtw_module_retain(GBTW_Module * module) {
  if (module) {
    gcu_atomic_size_fetch_add(&module->refs, 1);
  }
  return module;
}

void gbtw_module_release(GBTW_Module * module) {
  if (module && gcu_atomic_size_fetch_sub(&module->refs, 1) == 1) {
    module_free(module);
  }
}

GLTANG_TypeRegistry * gbtw_module_types(const GBTW_Module * module) {
  return module ? module->registry : NULL;
}

const GLTANG_Type * gbtw_module_type(const GBTW_Module * module, size_t index) {
  return module && index < module->type_count ? module->types[index].type : NULL;
}

GLTANG_Library * gbtw_module_library(const GBTW_Module * module) {
  return module ? module->library : NULL;
}

/* ------------------------------------------------------------------------- */
/* Bindings                                                                  */
/* ------------------------------------------------------------------------- */

/* Releases every persistent the module still holds. A shared binding's are
 * Tang persistents: once the context is gone the execution went with it (and
 * its persistents with that), so the pointer is not touched; an execution
 * destroyed earlier refuses each release, which is the same answer. A binding
 * on its own context holds table entries as that context, and destroying the
 * context (with the store, after this) releases every one: the table, not a
 * second list here, is what cannot leak them. */
static void persist_release_all(GBTW_Binding * b) {
  for (size_t i = 0; i < b->persist_count; ++i) {
    if (b->persist[i].generation != 0) {
      if (!b->own && !b->context_gone) {
        (void)gltang_execution_persistent_release(b->execution, b->persist[i].persistent);
      }
      b->persist[i].generation = 0;
    }
  }
}

static void binding_free(GBTW_Binding * b) {
  /* The module's own context is taken back first: its suspensions, entries
   * and instance are all of it. */
  if (b->own && b->wasm_context && !grcore_context_is_owner(b->wasm_context)) {
    (void)grcore_context_acquire(b->wasm_context);
  }
  pending_abandon_from(b, 0);
  persist_release_all(b);
  if (b->bound && (b->own || !b->context_gone)) {
    (void)glwasm_runtime_unbind_boundary_context(b->instance);
  }
  if (b->store) {
    glwasm_store_destroy(b->store);
  }
  gcu_allocator_free(b->alloc, b->pending);
  gcu_allocator_free(b->alloc, b->persist);
  gbtw_module_release(b->module);
  gcu_allocator_free(b->alloc, b);
}

GBTW_Result gbtw_binding_create(GBTW_Module * module, GRCORE_Context * context,
    GLTANG_Execution * execution, const GLWASM_Policy * store_policy,
    uint32_t grants, uint32_t flags, GLWASM_InstantiateError * error,
    GBTW_Binding ** out_binding) {
  if (error) {
    memset(error, 0, sizeof(*error));
  }
  if (!module || !context || !execution || !out_binding || (grants & ~(uint32_t)GBTW_GRANT_ALL) ||
      (flags & ~(uint32_t)GBTW_BIND_SHARED_CONTEXT) ||
      grcore_context_state(context) == GRCORE_CONTEXT_RUNNING) {
    return GBTW_ERR_INVALID;
  }
  GRCORE_EngineId tang_engine = gltang_execution_engine(execution);
  if (tang_engine == 0) {
    return GBTW_ERR_INVALID;
  }
  Directory * d = (Directory *)grcore_context_slot(context, &directory_key);
  for (size_t i = 0; d && i < d->count; ++i) {
    if (d->items[i]->module == module) {
      return GBTW_ERR_INVALID;
    }
  }
  const GBTW_Allocator * alloc = module->alloc;
  GBTW_Binding * b = (GBTW_Binding *)gcu_allocator_calloc(alloc, 1, sizeof(*b));
  if (!b) {
    return GBTW_ERR_OOM;
  }
  b->alloc = alloc;
  b->module = gbtw_module_retain(module);
  b->context = context;
  b->tang_engine = tang_engine;
  b->execution = execution;
  b->own = !(flags & GBTW_BIND_SHARED_CONTEXT);
  b->grants = grants;
  b->next_generation = 1;
  b->next_suspension_id = 1;
  GLWASM_HostImport links[IMPORT_COUNT];
  size_t nlinks = 0;
  for (size_t i = 0; i < IMPORT_COUNT; ++i) {
    if (!(imports[i].grant & grants)) {
      continue;
    }
    GLWASM_HostImport * link = &links[nlinks++];
    memset(link, 0, sizeof(*link));
    link->module = "tang.v1";
    link->field = imports[i].field;
    link->kind = GLWASM_HOST_IMPORT_FUNCTION;
    link->user = b;
    link->function_results = imports[i].function;
    link->resume_results = imports[i].resume;
    link->parameters = imports[i].params;
    link->parameter_count = imports[i].nparams;
    link->results = imports[i].results;
    link->result_count = imports[i].nresults;
  }
  GBTW_Result result = GBTW_OK;
  GLWASM_Result made = b->own
      ? glwasm_store_create_in_group(store_policy, grcore_context_group(context), &b->store)
      : glwasm_store_create(store_policy, &b->store);
  if (made != GLWASM_OK) {
    result = made == GLWASM_ERR_OOM ? GBTW_ERR_OOM : GBTW_ERR_INVALID;
  } else if (b->own) {
    /* The module's context: the bridge calls in as an engine of it, it
     * receives the stop requests posted to Tang's context (so stopping the
     * Tang run stops the module at its next poll), and it holds the module's
     * kept values. */
    b->wasm_context = glwasm_store_context(b->store);
    b->table = grcore_group_handles(grcore_context_group(context));
    GRCORE_Result r = grcore_engine_register(b->wasm_context, &bridge_engine, &b->bridge_engine);
    if (r == GRCORE_OK) {
      r = grcore_context_follow(b->wasm_context, context);
    }
    if (r == GRCORE_OK) {
      r = grcore_handles_enroll(b->table, b->wasm_context, &b->holder);
    }
    if (r != GRCORE_OK) {
      result = r == GRCORE_ERR_OOM ? GBTW_ERR_OOM : GBTW_ERR_INVALID;
    }
  }
  if (result == GBTW_OK) {
    GLWASM_InstantiateError local;
    GLWASM_Result r = glwasm_store_instantiate(b->store, module->wasm, links,
        nlinks, 1, error ? error : &local, &b->instance);
    if (r != GLWASM_OK) {
      result = r == GLWASM_ERR_OOM ? GBTW_ERR_OOM : GBTW_ERR_LINK;
    }
  }
  if (result == GBTW_OK) {
    GLWASM_Extern memory;
    if (glwasm_runtime_export(b->instance, "memory", 6, &memory) == GLWASM_OK &&
        memory.kind == GLWASM_EXTERN_MEMORY) {
      b->memory = memory;
      b->has_memory = true;
    }
    GRCORE_EngineId wasm_engine = 0;
    if (glwasm_runtime_bind_boundary_context(b->instance, b->own ? b->wasm_context : context,
            &wasm_engine) != GLWASM_OK) {
      result = GBTW_ERR_INVALID;
    } else {
      b->bound = true;
    }
  }
  if (result == GBTW_OK && !d) {
    d = (Directory *)gcu_allocator_calloc(alloc, 1, sizeof(*d));
    if (!d) {
      result = GBTW_ERR_OOM;
    } else {
      d->alloc = alloc;
      GRCORE_Result registered = grcore_context_register(context, &directory_key, d);
      if (registered != GRCORE_OK) {
        gcu_allocator_free(alloc, d);
        d = NULL;
        result = registered == GRCORE_ERR_OOM ? GBTW_ERR_OOM : GBTW_ERR_INVALID;
      }
    }
  }
  if (result == GBTW_OK && d->count == d->capacity) {
    size_t capacity = d->capacity ? d->capacity * 2u : 2u;
    GBTW_Binding ** grown = (GBTW_Binding **)gcu_allocator_realloc(alloc, d->items,
        capacity * sizeof(*grown));
    if (!grown) {
      result = GBTW_ERR_OOM;
    } else {
      d->items = grown;
      d->capacity = capacity;
    }
  }
  if (result != GBTW_OK) {
    binding_free(b);
    return result;
  }
  d->items[d->count++] = b;
  b->directory = d;
  if (b->own) {
    /* Given back until an operation needs it, on whichever thread then runs
     * Tang's context. */
    (void)grcore_context_release(b->wasm_context);
  }
  *out_binding = b;
  return GBTW_OK;
}

size_t gbtw_binding_collect(GBTW_Binding * binding) {
  if (!binding) {
    return 0;
  }
  size_t n = binding->pending_count;
  pending_abandon_from(binding, 0);
  return n;
}

size_t gbtw_binding_pending(const GBTW_Binding * binding) {
  return binding ? binding->pending_count : 0;
}

GLWASM_Runtime * gbtw_binding_instance(const GBTW_Binding * binding) {
  return binding ? binding->instance : NULL;
}

GLWASM_Result gbtw_binding_last_failure(const GBTW_Binding * binding) {
  return binding ? binding->last_failure : GLWASM_ERR_INVALID;
}

void gbtw_binding_destroy(GBTW_Binding * binding) {
  if (!binding) {
    return;
  }
  Directory * d = binding->directory;
  if (d) {
    for (size_t i = 0; i < d->count; ++i) {
      if (d->items[i] == binding) {
        d->items[i] = d->items[--d->count];
        break;
      }
    }
  }
  binding_free(binding);
}
