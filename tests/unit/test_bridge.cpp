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

// Tang types defined by a WebAssembly module.
//
// The same three types are written twice: once in C against lang-tang's
// handle API (the reference), once in WebAssembly against the bridge's
// `tang.v1` imports. `account` has a name and roles in its slots and a balance
// in its raw bytes, answers `.name`, `.balance` and `.can(role)` (a method,
// an instance of the second type, whose `call` answers), iterates over its
// roles, and prints as `account(<name>)`. `money` holds units in its raw bytes,
// adds to an integer on either side and to money, compares, is true when not
// zero, and prints as `$<units>`. The templates below must render the same
// bytes from both, interpreted and compiled.

#include <gtest/gtest.h>

#include <ghoti.io/bridge-tang-wasm/bridge-tang-wasm.h>
#include <ghoti.io/lang-tang/compile.h>
#include <ghoti.io/lang-tang/handle.h>
#include <ghoti.io/lang-tang/parse.h>
#include <ghoti.io/lang-tang/program.h>
#include <ghoti.io/lang-tang/value.h>
#include <ghoti.io/lang-wasm/parse.h>
#include <ghoti.io/runtime-core/b/context.h>
#include <ghoti.io/runtime-core/b/group.h>
#include <ghoti.io/runtime-core/b/options.h>
#include <ghoti.io/runtime-core/b/request.h>
#include <ghoti.io/runtime-core/b/run.h>
#include <ghoti.io/runtime-heap/heap.h>

#include <chrono>
#include <cstring>
#include <string>
#include <thread>
#include <vector>

namespace {

// ---------------------------------------------------------------------------
// The WebAssembly module
// ---------------------------------------------------------------------------

const char kModule[] = R"WAT(
(module
 (import "tang.v1" "kind" (func $kind (param externref) (result i32)))
 (import "tang.v1" "int" (func $int (param externref) (result i64)))
 (import "tang.v1" "string_length" (func $slen (param externref) (result i32)))
 (import "tang.v1" "string_read" (func $sread (param externref i32 i32 i32) (result i32)))
 (import "tang.v1" "array_length" (func $alen (param externref) (result i32)))
 (import "tang.v1" "array_get" (func $aget (param externref i32) (result externref)))
 (import "tang.v1" "type_of" (func $type_of (param externref) (result i32)))
 (import "tang.v1" "slot_get" (func $slot_get (param externref i32) (result externref)))
 (import "tang.v1" "bytes_read" (func $bytes_read (param externref i32 i32 i32)))
 (import "tang.v1" "bool_new" (func $bool_new (param i32) (result externref)))
 (import "tang.v1" "int_new" (func $int_new (param i64) (result externref)))
 (import "tang.v1" "string_new" (func $string_new (param i32 i32 i32) (result externref)))
 (import "tang.v1" "concat" (func $concat (param externref externref) (result externref)))
 (import "tang.v1" "array_new" (func $array_new (param i32) (result externref)))
 (import "tang.v1" "array_push" (func $array_push (param externref externref)))
 (import "tang.v1" "new" (func $new (param i32) (result externref)))
 (import "tang.v1" "slot_set" (func $slot_set (param externref i32 externref)))
 (import "tang.v1" "bytes_write" (func $bytes_write (param externref i32 i32 i32)))
 (import "tang.v1" "call" (func $call (param externref externref) (result externref)))
 (import "tang.v1" "promote" (func $promote (param externref) (result externref)))
 (import "tang.v1" "release" (func $release (param externref)))
 (memory (export "memory") 1)
 (data (i32.const 0) "name")
 (data (i32.const 8) "balance")
 (data (i32.const 16) "can")
 (data (i32.const 24) "map")
 (data (i32.const 32) "account(")
 (data (i32.const 48) ")")
 (data (i32.const 56) "$")
 (global $ticks (mut i64) (i64.const 0))
 (global $stash (mut externref) (ref.null extern))
 (global $after_map (mut i32) (i32.const 0))
 (export "after_map" (global $after_map))
 (global $spun (mut i64) (i64.const 0))
 (export "spun" (global $spun))

 (func $mem_eq (param $a i32) (param $b i32) (param $n i32) (result i32)
  (block $no
   (loop $l
    (if (i32.eqz (local.get $n)) (then (return (i32.const 1))))
    (br_if $no (i32.ne (i32.load8_u (local.get $a)) (i32.load8_u (local.get $b))))
    (local.set $a (i32.add (local.get $a) (i32.const 1)))
    (local.set $b (i32.add (local.get $b) (i32.const 1)))
    (local.set $n (i32.sub (local.get $n) (i32.const 1)))
    (br $l)))
  (i32.const 0))
 (func $is (param $s externref) (param $p i32) (param $n i32) (result i32)
  (if (i32.ne (call $kind (local.get $s)) (i32.const 4)) (then (return (i32.const 0))))
  (if (i32.ne (call $slen (local.get $s)) (local.get $n)) (then (return (i32.const 0))))
  (drop (call $sread (local.get $s) (i32.const 0) (i32.const 1024) (local.get $n)))
  (call $mem_eq (i32.const 1024) (local.get $p) (local.get $n)))
 (func $same (param $a externref) (param $b externref) (result i32) (local $n i32)
  (if (i32.ne (call $kind (local.get $a)) (i32.const 4)) (then (return (i32.const 0))))
  (local.set $n (call $slen (local.get $a)))
  (if (i32.gt_u (local.get $n) (i32.const 1024)) (then (return (i32.const 0))))
  (drop (call $sread (local.get $a) (i32.const 0) (i32.const 2048) (local.get $n)))
  (call $is (local.get $b) (i32.const 2048) (local.get $n)))
 (func $units (param $x externref) (result i64)
  (call $bytes_read (local.get $x) (i32.const 0) (i32.const 256) (i32.const 8))
  (i64.load (i32.const 256)))
 (func $make (param $type i32) (param $v i64) (result externref) (local $x externref)
  (local.set $x (call $new (local.get $type)))
  (i64.store (i32.const 256) (local.get $v))
  (call $bytes_write (local.get $x) (i32.const 0) (i32.const 256) (i32.const 8))
  (local.get $x))
 (func $itoa (param $v i64) (result externref) (local $p i32) (local $neg i32)
  (local.set $p (i32.const 192))
  (if (i64.lt_s (local.get $v) (i64.const 0))
   (then (local.set $neg (i32.const 1)) (local.set $v (i64.sub (i64.const 0) (local.get $v)))))
  (loop $l
   (local.set $p (i32.sub (local.get $p) (i32.const 1)))
   (i32.store8 (local.get $p) (i32.add (i32.const 48) (i32.wrap_i64 (i64.rem_u (local.get $v) (i64.const 10)))))
   (local.set $v (i64.div_u (local.get $v) (i64.const 10)))
   (br_if $l (i64.ne (local.get $v) (i64.const 0))))
  (if (local.get $neg)
   (then (local.set $p (i32.sub (local.get $p) (i32.const 1))) (i32.store8 (local.get $p) (i32.const 45))))
  (call $string_new (local.get $p) (i32.sub (i32.const 192) (local.get $p)) (i32.const 0)))

 (func (export "account_get") (param $self externref) (param $name externref) (result i32 externref)
  (local $m externref)
  (if (call $is (local.get $name) (i32.const 0) (i32.const 4))
   (then (return (i32.const 0) (call $slot_get (local.get $self) (i32.const 0)))))
  (if (call $is (local.get $name) (i32.const 8) (i32.const 7))
   (then (return (i32.const 0) (call $int_new (call $units (local.get $self))))))
  (if (i32.or (call $is (local.get $name) (i32.const 16) (i32.const 3))
              (call $is (local.get $name) (i32.const 24) (i32.const 3)))
   (then
    (local.set $m (call $new (i32.const 1)))
    (call $slot_set (local.get $m) (i32.const 0) (local.get $self))
    (call $slot_set (local.get $m) (i32.const 1) (local.get $name))
    (return (i32.const 0) (local.get $m))))
  (i32.const 1) (ref.null extern))
 (func (export "account_text") (param $self externref) (result i32 externref)
  (i32.const 0)
  (call $concat
   (call $concat (call $string_new (i32.const 32) (i32.const 8) (i32.const 0))
                 (call $slot_get (local.get $self) (i32.const 0)))
   (call $string_new (i32.const 48) (i32.const 1) (i32.const 0))))
 (func (export "account_iter") (param $self externref) (result i32 externref)
  (i32.const 0) (call $slot_get (local.get $self) (i32.const 1)))
 (func (export "method_call") (param $self externref) (param $args externref) (result i32 externref)
  (local $who externref) (local $roles externref) (local $arg externref) (local $out externref)
  (local $one externref) (local $i i32) (local $n i32)
  (local.set $who (call $slot_get (local.get $self) (i32.const 0)))
  (local.set $roles (call $slot_get (local.get $who) (i32.const 1)))
  (local.set $n (call $alen (local.get $roles)))
  (if (i32.ne (call $alen (local.get $args)) (i32.const 1))
   (then (return (i32.const 0x70002) (ref.null extern))))
  (local.set $arg (call $aget (local.get $args) (i32.const 0)))
  (if (call $is (call $slot_get (local.get $self) (i32.const 1)) (i32.const 16) (i32.const 3))
   (then
    (block $done
     (loop $l
      (br_if $done (i32.ge_u (local.get $i) (local.get $n)))
      (if (call $same (call $aget (local.get $roles) (local.get $i)) (local.get $arg))
       (then (return (i32.const 0) (call $bool_new (i32.const 1)))))
      (local.set $i (i32.add (local.get $i) (i32.const 1)))
      (br $l)))
    (return (i32.const 0) (call $bool_new (i32.const 0)))))
  (global.set $after_map (i32.const 0))
  (local.set $out (call $array_new (local.get $n)))
  (block $done
   (loop $l
    (br_if $done (i32.ge_u (local.get $i) (local.get $n)))
    (local.set $one (call $array_new (i32.const 1)))
    (call $array_push (local.get $one) (call $aget (local.get $roles) (local.get $i)))
    (call $array_push (local.get $out) (call $call (local.get $arg) (local.get $one)))
    (local.set $i (i32.add (local.get $i) (i32.const 1)))
    (br $l)))
  (global.set $after_map (i32.const 1))
  (i32.const 0) (local.get $out))
 (func (export "money_add") (param $self externref) (param $other externref) (param $lhs i32) (param $assign i32)
  (result i32 externref)
  (if (i32.eq (call $kind (local.get $other)) (i32.const 2))
   (then (return (i32.const 0)
    (call $make (i32.const 2) (i64.add (call $units (local.get $self)) (call $int (local.get $other)))))))
  (if (i32.eq (call $type_of (local.get $other)) (i32.const 2))
   (then (return (i32.const 0)
    (call $make (i32.const 2) (i64.add (call $units (local.get $self)) (call $units (local.get $other)))))))
  (i32.const 1) (ref.null extern))
 (func (export "money_equal") (param $self externref) (param $other externref) (param $lhs i32) (result i32 externref)
  (if (i32.ne (call $type_of (local.get $other)) (i32.const 2)) (then (return (i32.const 1) (ref.null extern))))
  (i32.const 0)
  (call $bool_new (i64.eq (call $units (local.get $self)) (call $units (local.get $other)))))
 (func (export "money_text") (param $self externref) (result i32 externref)
  (i32.const 0)
  (call $concat (call $string_new (i32.const 56) (i32.const 1) (i32.const 0)) (call $itoa (call $units (local.get $self)))))
 (func (export "money_truthy") (param $self externref) (result i32 i32)
  (i32.const 0) (i64.ne (call $units (local.get $self)) (i64.const 0)))

 (func (export "bank_account") (param $args externref) (param $bound externref) (result i32 externref)
  (local $a externref)
  (if (i32.ne (call $alen (local.get $args)) (i32.const 3)) (then (return (i32.const 0x70002) (ref.null extern))))
  (local.set $a (call $make (i32.const 0) (call $int (call $aget (local.get $args) (i32.const 2)))))
  (call $slot_set (local.get $a) (i32.const 0) (call $aget (local.get $args) (i32.const 0)))
  (call $slot_set (local.get $a) (i32.const 1) (call $aget (local.get $args) (i32.const 1)))
  (i32.const 0) (local.get $a))
 (func (export "bank_money") (param $args externref) (param $bound externref) (result i32 externref)
  (i32.const 0) (call $make (i32.const 2) (call $int (call $aget (local.get $args) (i32.const 0)))))
 (func (export "bank_tick") (param $args externref) (param $bound externref) (result i32 externref)
  (global.set $ticks (i64.add (global.get $ticks) (i64.const 1)))
  (i32.const 0) (call $int_new (global.get $ticks)))
 (func (export "bank_stash") (param $args externref) (param $bound externref) (result i32 externref)
  (global.set $stash (call $aget (local.get $args) (i32.const 0)))
  (i32.const 0) (ref.null extern))
 (func (export "bank_stashed") (param $args externref) (param $bound externref) (result i32 externref)
  ;; Issue tokens first, so the stale token's index names a live handle of this
  ;; call: only its generation tells it apart.
  (drop (call $int_new (i64.const 10))) (drop (call $int_new (i64.const 11)))
  (drop (call $int_new (i64.const 12))) (drop (call $int_new (i64.const 13)))
  (i32.const 0) (call $int_new (i64.extend_i32_u (call $kind (global.get $stash)))))
 (func (export "bank_keep") (param $args externref) (param $bound externref) (result i32 externref)
  (global.set $stash (call $promote (call $aget (local.get $args) (i32.const 0))))
  (i32.const 0) (ref.null extern))
 (func (export "bank_kept") (param $args externref) (param $bound externref) (result i32 externref)
  (i32.const 0) (global.get $stash))
 (tag $oops)
 (global $caught (mut i32) (i32.const 0))
 (global $guard_done (mut i32) (i32.const 0))
 (export "caught" (global $caught))
 (export "guard_done" (global $guard_done))
 (func (export "bank_guard") (param $args externref) (param $bound externref) (result i32 externref)
  (local $out externref)
  (global.set $guard_done (i32.const 0))
  (block $handler
   (try_table (catch_all $handler)
    (if (i32.eq (call $alen (local.get $args)) (i32.const 2)) (then (throw $oops)))
    (local.set $out (call $call (call $aget (local.get $args) (i32.const 0)) (call $array_new (i32.const 0)))))
   (global.set $guard_done (i32.const 1))
   (return (i32.const 0) (local.get $out)))
  (global.set $caught (i32.add (global.get $caught) (i32.const 1)))
  (i32.const 0) (call $int_new (i64.const -1)))
 (func (export "bank_peek") (param $args externref) (param $bound externref) (result i32 externref)
  (i32.const 0) (call $slot_get (call $aget (local.get $args) (i32.const 0)) (i32.const 0)))
 (func (export "bank_units") (param $args externref) (param $bound externref) (result i32 externref)
  (i32.const 0) (call $int_new (call $units (call $aget (local.get $args) (i32.const 0)))))
 ;; Never returns: it counts until a poll stops it.
 (func (export "bank_spin") (param $args externref) (param $bound externref) (result i32 externref)
  (loop $again
   (global.set $spun (i64.add (global.get $spun) (i64.const 1)))
   (br $again))
  (i32.const 0) (ref.null extern))
 (func (export "bank_drop") (param $args externref) (param $bound externref) (result i32 externref)
  (call $release (global.get $stash))
  (i32.const 0) (ref.null extern))
)
)WAT";

GLWASM_Module * decode(const char * source = kModule) {
  GLWASM_Policy policy{};
  if (glwasm_policy_preset(GLWASM_POLICY_STANDARD, &policy) != GLWASM_OK) {
    return nullptr;
  }
  policy.allow_tang_v1_imports = 1;
  policy.features |= GLWASM_FEATURE_REFERENCE_TYPES | GLWASM_FEATURE_EXCEPTIONS;
  GLWASM_Module * m = nullptr;
  if (glwasm_wat_module_parse_with_policy(reinterpret_cast<const uint8_t *>(source), std::strlen(source), &policy,
          nullptr, nullptr, &m) != GLWASM_OK) {
    return nullptr;
  }
  return m;
}

constexpr uint32_t kAccount = 0, kMethod = 1, kMoney = 2;

struct Manifest {
  GBTW_TypeSpec types[3];
  GBTW_NativeSpec natives[13];
  GBTW_ModuleSpec spec;
  explicit Manifest(const char * suffix = "") : suffixed{std::string("account") + suffix, std::string("account_method") + suffix, std::string("money") + suffix, std::string("bank") + suffix} {
    std::memset(types, 0, sizeof(types));
    std::memset(natives, 0, sizeof(natives));
    std::memset(&spec, 0, sizeof(spec));
    for (GBTW_TypeSpec & t : types) {
      t.size = sizeof(t);
      t.version = 1;
    }
    types[kAccount].name = suffixed[0].c_str();
    types[kAccount].slot_count = 2;
    types[kAccount].byte_count = 8;
    types[kAccount].exports[GLTANG_TYPE_OP_ATTRIBUTE_GET] = "account_get";
    types[kAccount].exports[GLTANG_TYPE_OP_TO_STRING] = "account_text";
    types[kAccount].exports[GLTANG_TYPE_OP_ITERATOR_BEGIN] = "account_iter";
    types[kMethod].name = suffixed[1].c_str();
    types[kMethod].slot_count = 2;
    types[kMethod].exports[GLTANG_TYPE_OP_CALL] = "method_call";
    types[kMoney].name = suffixed[2].c_str();
    types[kMoney].byte_count = 8;
    types[kMoney].exports[GLTANG_TYPE_OP_ADD] = "money_add";
    types[kMoney].exports[GLTANG_TYPE_OP_EQUAL] = "money_equal";
    types[kMoney].exports[GLTANG_TYPE_OP_TO_STRING] = "money_text";
    types[kMoney].exports[GLTANG_TYPE_OP_TRUTHY] = "money_truthy";
    const char * names[13][2] = {{"account", "bank_account"}, {"money", "bank_money"}, {"tick", "bank_tick"},
        {"stash", "bank_stash"}, {"stashed", "bank_stashed"}, {"keep", "bank_keep"}, {"kept", "bank_kept"},
        {"drop", "bank_drop"}, {"peek", "bank_peek"}, {"units", "bank_units"}, {"guard", "bank_guard"}, {"guard_plain", "bank_guard"},
        {"spin", "bank_spin"}};
    for (size_t i = 0; i < 13; ++i) {
      natives[i].size = sizeof(natives[i]);
      natives[i].name = names[i][0];
      natives[i].export_name = names[i][1];
    }
    natives[10].resumable = true;  // guard calls Tang; guard_plain, the same export, may not
    spec.size = sizeof(spec);
    spec.library_name = suffixed[3].c_str();
    spec.types = types;
    spec.type_count = 3;
    spec.natives = natives;
    spec.native_count = 13;
  }
  Manifest(const Manifest &) = delete;
  Manifest & operator=(const Manifest &) = delete;
  std::string suffixed[4];
};

GBTW_Module * wasm_bank(const char * suffix = "") {
  GLWASM_Module * wasm = decode();
  EXPECT_NE(wasm, nullptr);
  if (!wasm) {
    return nullptr;
  }
  Manifest manifest(suffix);
  GBTW_ManifestError error;
  GBTW_Module * m = nullptr;
  GBTW_Result r = gbtw_module_create(wasm, &manifest.spec, &error, &m);
  EXPECT_EQ(r, GBTW_OK) << "type " << error.type << " native " << error.native << " op " << error.operation
                        << " wasm " << error.wasm << " tang " << error.tang;
  if (r != GBTW_OK) {
    glwasm_module_destroy(wasm);
    return nullptr;
  }
  return m;
}

// ---------------------------------------------------------------------------
// The same types in C
// ---------------------------------------------------------------------------

struct NativeBank {
  GLTANG_TypeRegistry * registry = nullptr;
  GLTANG_Library * library = nullptr;
  const GLTANG_Type * account = nullptr;
  const GLTANG_Type * method = nullptr;
  const GLTANG_Type * money = nullptr;
  NativeBank();
  ~NativeBank() {
    gltang_library_release(library);
    gltang_type_registry_release(registry);
  }
};

NativeBank * bank_of(void * user) {
  return static_cast<NativeBank *>(user);
}

bool is_text(GLTANG_NativeCall * call, GLTANG_Handle h, const char * text) {
  size_t length = 0;
  const char * t = gltang_handle_kind(call, h) == GLTANG_KIND_STRING ? gltang_handle_text(call, h, &length) : nullptr;
  return t && length == std::strlen(text) && std::memcmp(t, text, length) == 0;
}

int64_t units_of(GLTANG_NativeCall * call, GLTANG_Handle h) {
  int64_t v = 0;
  EXPECT_EQ(gltang_handle_custom_read_bytes(call, h, 0, &v, sizeof(v)), GLTANG_OK);
  return v;
}

bool make_units(GLTANG_NativeCall * call, const GLTANG_Type * type, int64_t v, GLTANG_Handle * out) {
  return gltang_handle_make_custom(call, type, out) == GLTANG_OK &&
      gltang_handle_custom_write_bytes(call, *out, 0, &v, sizeof(v)) == GLTANG_OK;
}

GLTANG_OpStatus answer(GLTANG_NativeCall * call, bool ok, GLTANG_Handle h) {
  if (!ok) {
    return GLTANG_OP_ERROR;
  }
  gltang_call_return_handle(call, h);
  return GLTANG_OP_OK;
}

GLTANG_OpStatus c_account_get(GLTANG_NativeCall * call, void * user, GLTANG_Handle self, GLTANG_Handle name) {
  GLTANG_Handle h;
  if (is_text(call, name, "name")) {
    return answer(call, gltang_handle_custom_slot_get(call, self, 0, &h) == GLTANG_OK, h);
  }
  if (is_text(call, name, "balance")) {
    return answer(call, gltang_handle_make_integer(call, units_of(call, self), &h) == GLTANG_OK, h);
  }
  if (is_text(call, name, "can")) {
    bool ok = gltang_handle_make_custom(call, bank_of(user)->method, &h) == GLTANG_OK &&
        gltang_handle_custom_slot_set(call, h, 0, self) == GLTANG_OK && gltang_handle_custom_slot_set(call, h, 1, name) == GLTANG_OK;
    return answer(call, ok, h);
  }
  return GLTANG_OP_DECLINE;
}

GLTANG_OpStatus c_account_text(GLTANG_NativeCall * call, void *, GLTANG_Handle self) {
  GLTANG_Handle open, name, close, a, b;
  bool ok = gltang_handle_make_string(call, "account(", 8, GLTANG_UNICODE_STRING_TYPE_TRUSTED, &open) == GLTANG_OK &&
      gltang_handle_custom_slot_get(call, self, 0, &name) == GLTANG_OK &&
      gltang_handle_make_string(call, ")", 1, GLTANG_UNICODE_STRING_TYPE_TRUSTED, &close) == GLTANG_OK &&
      gltang_handle_make_concat(call, open, name, &a) == GLTANG_OK && gltang_handle_make_concat(call, a, close, &b) == GLTANG_OK;
  return answer(call, ok, b);
}

GLTANG_OpStatus c_account_iter(GLTANG_NativeCall * call, void *, GLTANG_Handle self) {
  GLTANG_Handle roles;
  return answer(call, gltang_handle_custom_slot_get(call, self, 1, &roles) == GLTANG_OK, roles);
}

GLTANG_OpStatus c_method_call(GLTANG_NativeCall * call, void *, GLTANG_Handle self, const GLTANG_Handle * args, size_t argc) {
  if (argc != 1) {
    gltang_call_return_error(call, GLTANG_ERROR_ARGUMENT_COUNT_MISMATCH);
    return GLTANG_OP_ERROR;
  }
  GLTANG_Handle who, roles, role, h;
  if (gltang_handle_custom_slot_get(call, self, 0, &who) != GLTANG_OK || gltang_handle_custom_slot_get(call, who, 1, &roles) != GLTANG_OK) {
    return GLTANG_OP_ERROR;
  }
  size_t length = 0;
  const char * wanted = gltang_handle_kind(call, args[0]) == GLTANG_KIND_STRING ? gltang_handle_text(call, args[0], &length) : nullptr;
  std::string want = wanted ? std::string(wanted, length) : std::string();
  bool found = false;
  for (size_t i = 0; wanted && !found && i < gltang_handle_array_length(call, roles); ++i) {
    found = gltang_handle_array_get(call, roles, i, &role) == GLTANG_OK && is_text(call, role, want.c_str());
  }
  return answer(call, gltang_handle_make_bool(call, found, &h) == GLTANG_OK, h);
}

GLTANG_OpStatus c_money_add(GLTANG_NativeCall * call, void * user, GLTANG_Handle self, GLTANG_Handle other, bool, bool) {
  GLTANG_Handle h;
  if (gltang_handle_kind(call, other) == GLTANG_KIND_INTEGER) {
    return answer(call, make_units(call, bank_of(user)->money, units_of(call, self) + gltang_handle_integer(call, other), &h), h);
  }
  if (gltang_handle_custom_type(call, other) == bank_of(user)->money) {
    return answer(call, make_units(call, bank_of(user)->money, units_of(call, self) + units_of(call, other), &h), h);
  }
  return GLTANG_OP_DECLINE;
}

GLTANG_OpStatus c_money_equal(GLTANG_NativeCall * call, void * user, GLTANG_Handle self, GLTANG_Handle other, bool) {
  if (gltang_handle_custom_type(call, other) != bank_of(user)->money) {
    return GLTANG_OP_DECLINE;
  }
  GLTANG_Handle h;
  return answer(call, gltang_handle_make_bool(call, units_of(call, self) == units_of(call, other), &h) == GLTANG_OK, h);
}

GLTANG_OpStatus c_money_text(GLTANG_NativeCall * call, void *, GLTANG_Handle self) {
  std::string text = "$" + std::to_string(units_of(call, self));
  GLTANG_Handle h;
  return answer(call, gltang_handle_make_string(call, text.data(), text.size(), GLTANG_UNICODE_STRING_TYPE_TRUSTED, &h) == GLTANG_OK, h);
}

GLTANG_OpStatus c_money_truthy(GLTANG_NativeCall * call, void *, GLTANG_Handle self, bool * out) {
  *out = units_of(call, self) != 0;
  return GLTANG_OP_OK;
}

bool c_bank_account(GLTANG_NativeCall * call, void * user) {
  if (gltang_call_count(call) != 3) {
    gltang_call_return_error(call, GLTANG_ERROR_ARGUMENT_COUNT_MISMATCH);
    return true;
  }
  GLTANG_Handle name, roles, a;
  bool ok = gltang_call_arg(call, 0, &name) == GLTANG_OK && gltang_call_arg(call, 1, &roles) == GLTANG_OK &&
      make_units(call, bank_of(user)->account, gltang_call_integer(call, 2), &a) &&
      gltang_handle_custom_slot_set(call, a, 0, name) == GLTANG_OK && gltang_handle_custom_slot_set(call, a, 1, roles) == GLTANG_OK;
  if (ok) {
    gltang_call_return_handle(call, a);
  }
  return ok;
}

bool c_bank_money(GLTANG_NativeCall * call, void * user) {
  GLTANG_Handle m;
  bool ok = make_units(call, bank_of(user)->money, gltang_call_integer(call, 0), &m);
  if (ok) {
    gltang_call_return_handle(call, m);
  }
  return ok;
}

NativeBank::NativeBank() {
  EXPECT_EQ(gltang_type_registry_create(&registry), GLTANG_OK);
  // Each starts from the initialiser, which sets both sizes and zeroes the rest.
  const GLTANG_TypeDescriptor blank = GLTANG_TYPE_DESCRIPTOR_INIT;
  GLTANG_TypeDescriptor d = blank;
  d.header.version = 1;
  d.header.flags = GRCORE_HOST_TYPE_THREAD_SAFE;
  d.header.user = this;
  d.header.name = "account";
  d.header.slot_count = 2;
  d.header.byte_count = 8;
  d.table.attribute_get = c_account_get;
  d.table.to_string = c_account_text;
  d.table.iterator_begin = c_account_iter;
  EXPECT_EQ(gltang_type_registry_add(registry, &d, &account), GLTANG_OK);
  d = blank;
  d.header.version = 1;
  d.header.flags = GRCORE_HOST_TYPE_THREAD_SAFE;
  d.header.user = this;
  d.header.name = "account_method";
  d.header.slot_count = 2;
  d.table.call = c_method_call;
  EXPECT_EQ(gltang_type_registry_add(registry, &d, &method), GLTANG_OK);
  d = blank;
  d.header.version = 1;
  d.header.flags = GRCORE_HOST_TYPE_THREAD_SAFE;
  d.header.user = this;
  d.header.name = "money";
  d.header.byte_count = 8;
  d.table.add = c_money_add;
  d.table.equal = c_money_equal;
  d.table.to_string = c_money_text;
  d.table.truthy = c_money_truthy;
  EXPECT_EQ(gltang_type_registry_add(registry, &d, &money), GLTANG_OK);
  EXPECT_EQ(gltang_library_create("bank", &library), GLTANG_OK);
  EXPECT_EQ(gltang_library_add_native(library, "account", c_bank_account, this), GLTANG_OK);
  EXPECT_EQ(gltang_library_add_native(library, "money", c_bank_money, this), GLTANG_OK);
}

// ---------------------------------------------------------------------------
// A host: a context, a heap, an execution, and the `h` library of controls
// ---------------------------------------------------------------------------

struct Options {
  long jit_threshold = -1;
  bool template_mode = true;
  bool torture = false;
  uint32_t grants = GBTW_GRANT_ALL;
  uint32_t flags = 0;  // the module on a context of its own
  const GLWASM_Policy * store_policy = nullptr;
  bool bind = true;
};

struct Controls {
  GRCORE_Port * port = nullptr;
  int pauses = 0;
  int stops = 0;
};

bool h_pause(GLTANG_NativeCall *, void * user) {
  Controls * c = static_cast<Controls *>(user);
  ++c->pauses;
  return grcore_port_post(c->port, GRCORE_REQUEST_INTERRUPT) == GRCORE_OK;
}

bool h_stop(GLTANG_NativeCall *, void * user) {
  Controls * c = static_cast<Controls *>(user);
  ++c->stops;
  return grcore_port_post(c->port, GRCORE_REQUEST_TERMINATE) == GRCORE_OK;
}

class Host {
 public:
  GRCORE_Group * group = nullptr;
  GRCORE_Context * context = nullptr;
  GRHEAP_Heap * heap = nullptr;
  GLTANG_Program * program = nullptr;
  GLTANG_Execution * execution = nullptr;
  GLTANG_Library * root = nullptr;
  GBTW_Binding * binding = nullptr;
  GBTW_Result bound = GBTW_ERR_INTERNAL;
  GLWASM_InstantiateError link{};
  Controls controls;
  GRCORE_Outcome outcome{};
  GRCORE_Result ran = GRCORE_ERR_INTERNAL;
  bool made = false;

  /// A host for `source` with the Wasm module's types and natives (when `module`) or the C ones.
  Host(const std::string & source, GBTW_Module * module, NativeBank * native, const Options & o = Options()) {
    GLTANG_ParseError error{};
    GLTANG_Tree * tree = nullptr;
    if (gltang_parse(source.c_str(), o.template_mode ? GLTANG_PARSE_TEMPLATE : GLTANG_PARSE_SCRIPT, &error, &tree) != GLTANG_OK ||
        gltang_compile(tree, "bank.tang", &error, &program) != GLTANG_OK) {
      ADD_FAILURE() << "does not compile: " << source;
      gltang_tree_destroy(tree);
      return;
    }
    gltang_tree_destroy(tree);
    GRCORE_Options * options = nullptr;
    GRHEAP_Options * heap_options = nullptr;
    EXPECT_EQ(grcore_group_create(nullptr, nullptr, &group), GRCORE_OK);
    EXPECT_EQ(grcore_options_create(nullptr, &options), GRCORE_OK);
    EXPECT_EQ(grcore_options_set_native_stack_bytes(options, UINT64_C(4) << 20), GRCORE_OK);
    EXPECT_EQ(grcore_context_create(group, options, &context), GRCORE_OK);
    grcore_options_destroy(options);
    EXPECT_EQ(grheap_options_create(nullptr, &heap_options), GRHEAP_OK);
    EXPECT_EQ(gltang_heap_options_configure(heap_options), GLTANG_OK);
    if (o.torture) {
      EXPECT_EQ(grheap_options_set_torture(heap_options, true), GRHEAP_OK);
    }
    if (o.torture) {
      EXPECT_EQ(grheap_options_set_verify(heap_options, GRHEAP_VERIFY_ABORT), GRHEAP_OK);
    }
    EXPECT_EQ(grheap_heap_create(context, heap_options, &heap), GRHEAP_OK);
    grheap_options_destroy(heap_options);
    EXPECT_EQ(gltang_execution_create(context, program, &execution), GLTANG_OK);
    if (!execution) {
      return;
    }
    if (o.jit_threshold >= 0) {
      EXPECT_EQ(gltang_execution_set_jit_threshold(execution, static_cast<uint32_t>(o.jit_threshold)), GLTANG_OK);
    }
    EXPECT_EQ(grcore_context_port(context, &controls.port), GRCORE_OK);
    EXPECT_EQ(gltang_library_create("root", &root), GLTANG_OK);
    GLTANG_Library * h = nullptr;
    EXPECT_EQ(gltang_library_create("h", &h), GLTANG_OK);
    EXPECT_EQ(gltang_library_add_native(h, "pause", h_pause, &controls), GLTANG_OK);
    EXPECT_EQ(gltang_library_add_native(h, "stop", h_stop, &controls), GLTANG_OK);
    EXPECT_EQ(gltang_library_add_library(root, h), GLTANG_OK);
    gltang_library_release(h);
    if (module) {
      EXPECT_EQ(gltang_library_add_library(root, gbtw_module_library(module)), GLTANG_OK);
      EXPECT_EQ(gltang_execution_attach_types(execution, gbtw_module_types(module)), GLTANG_OK);
      bound = o.bind ? gbtw_binding_create(module, context, execution, o.store_policy, o.grants, o.flags, &link, &binding) : GBTW_OK;
    } else if (native) {
      EXPECT_EQ(gltang_library_add_library(root, native->library), GLTANG_OK);
      EXPECT_EQ(gltang_execution_attach_types(execution, native->registry), GLTANG_OK);
      bound = GBTW_OK;
    }
    EXPECT_EQ(gltang_execution_set_libraries(execution, root), GLTANG_OK);
    made = true;
  }

  Host(const Host &) = delete;
  Host & operator=(const Host &) = delete;

  ~Host() {
    gbtw_binding_destroy(binding);
    gltang_library_release(root);
    grcore_port_release(controls.port);
    if (context) {
      EXPECT_EQ(grcore_context_destroy(context), GRCORE_OK);
    }
    if (group) {
      EXPECT_EQ(grcore_group_destroy(group), GRCORE_OK);
    }
    gltang_program_release(program);
  }

  bool run() {
    ran = grcore_run(context, gltang_execution_entry, execution, &outcome);
    return ran == GRCORE_OK && outcome == GRCORE_OUTCOME_FINISHED;
  }

  bool paused() const { return ran == GRCORE_OK && outcome == GRCORE_OUTCOME_PAUSED; }

  /// Resumes a paused run on another thread, handing the context over and back.
  bool resume_elsewhere() {
    EXPECT_EQ(grcore_context_release(context), GRCORE_OK);
    GRCORE_Result acquired = GRCORE_ERR_INTERNAL;
    std::thread t([&]() {
      acquired = grcore_context_acquire(context);
      if (acquired == GRCORE_OK) {
        ran = grcore_resume(context, &outcome);
        grcore_context_release(context);
      }
    });
    t.join();
    EXPECT_EQ(acquired, GRCORE_OK);
    EXPECT_EQ(grcore_context_acquire(context), GRCORE_OK);
    return ran == GRCORE_OK && outcome == GRCORE_OUTCOME_FINISHED;
  }

  std::string output() const {
    size_t length = 0;
    const char * raw = gltang_execution_output_raw(execution, &length);
    return raw ? std::string(raw, length) : std::string();
  }

  std::string result() const {
    char * text = nullptr;
    size_t length = 0;
    if (gltang_execution_result_describe(execution, &text, &length) != GLTANG_OK) {
      return "<describe failed>";
    }
    std::string s(text, length);
    gltang_buffer_free(text);
    return s;
  }

  GLTANG_JitStats stats() const {
    GLTANG_JitStats s;
    std::memset(&s, 0, sizeof(s));
    EXPECT_EQ(gltang_execution_jit_stats(execution, &s), GLTANG_OK);
    return s;
  }

  uint64_t wasm_global(const char * name) const {
    GLWASM_Runtime * instance = gbtw_binding_instance(binding);
    GLWASM_Extern global;
    uint64_t value = UINT64_MAX;
    EXPECT_EQ(glwasm_runtime_export(instance, name, std::strlen(name), &global), GLWASM_OK);
    EXPECT_EQ(glwasm_store_global_get(glwasm_runtime_store(instance), global, &value), GLWASM_OK);
    return value;
  }
};

// ---------------------------------------------------------------------------
// The account, from C and from WebAssembly
// ---------------------------------------------------------------------------

/// Uses every operation of the three types, in a function compiled code runs.
const char kAccountPage[] =
    "<% use bank;\n"
    "function show(a, m, n) {\n"
    "  out = \"\"; i = 0;\n"
    "  while (i < n) {\n"
    "    out = a.name + \" \" + (a.balance as string) + \" \" + (a.can(\"edit\") as string) + \"/\" + (a.can(\"drop\") as string);\n"
    "    for (r : a) { out = out + \" [\" + r + \"]\"; }\n"
    "    m2 = 3 + m; m3 = m + 4;\n"
    "    out = out + \" \" + (m2 as string) + \" \" + (m3 as string) + \" \" + ((m2 == m3) as string) + \" \" + ((m2 == m2) as string);\n"
    "    out = out + \" \" + (a as string);\n"
    "    if (m) { out = out + \" rich\"; }\n"
    "    if (bank.money(0)) { out = out + \" never\"; }\n"
    "    i += 1;\n"
    "  }\n"
    "  return out;\n"
    "} %>"
    "<%= show(bank.account(\"Ada\", [\"view\", \"edit\"], 1250), bank.money(50), 30) %>|<%= bank.money(7) %>|<%= bank.account(\"Bo\", [], -3) %>";

const char kAccountRendered[] = "Ada 1250 true/false [view] [edit] $53 $54 false true account(Ada) rich|$7|account(Bo)";

struct Rendered {
  std::string output, result;
  GLTANG_JitStats stats;
  bool finished = false;
};

Rendered render(GBTW_Module * module, NativeBank * native, const Options & o) {
  Host host(kAccountPage, module, native, o);
  Rendered r;
  if (!host.made) {
    return r;
  }
  EXPECT_EQ(host.bound, GBTW_OK);
  r.finished = host.run();
  r.output = host.output();
  r.result = host.result();
  r.stats = host.stats();
  return r;
}

TEST(BridgeAccount, TheSameTypeRendersTheSameFromCAndFromWasmInBothTiers) {
  NativeBank native;
  GBTW_Module * module = wasm_bank();
  ASSERT_NE(module, nullptr);
  for (long threshold : {-1l, 1l}) {
    SCOPED_TRACE(threshold);
    Options o;
    o.jit_threshold = threshold;
    Rendered c = render(nullptr, &native, o);
    Rendered w = render(module, nullptr, o);
    ASSERT_TRUE(c.finished) << c.result;
    ASSERT_TRUE(w.finished) << w.result;
    EXPECT_EQ(c.output, kAccountRendered);
    EXPECT_EQ(w.output, c.output);
    if (threshold == 1) {
      // Compiled, and leaving compiled code exactly where the C types do (the
      // page's own Tang code exits once; the test below shows no operation
      // on a Wasm value exits).
      EXPECT_GT(w.stats.functions_compiled, 0u);
      EXPECT_GT(w.stats.entries, 0u);
      EXPECT_EQ(w.stats.functions_compiled, c.stats.functions_compiled);
      EXPECT_EQ(w.stats.deopts, c.stats.deopts);
    }
  }
  gbtw_module_release(module);
}

TEST(BridgeAccount, EveryOperationOnAWasmValueRunsCompiledWithNoExit) {
  // One operation per loop, so an exit is the operation's own: the page above
  // has the exits its Tang code has, the same count from C and from Wasm.
  NativeBank native;
  GBTW_Module * module = wasm_bank();
  ASSERT_NE(module, nullptr);
  const char * bodies[] = {
      "out = a.name;",
      "out = (a.balance as string);",
      "out = (a.can(\"edit\") as string);",
      "out = \"\"; for (r : a) { out = out + r; }",
      "out = ((3 + m) as string) + ((m + 4) as string) + ((m + m) as string);",
      "out = ((m == m) as string);",
      "out = (a as string);",
      "if (m) { out = \"x\"; }",
      "out = \"z\"; if (bank.money(0)) { out = \"y\"; }",
  };
  for (const char * body : bodies) {
    SCOPED_TRACE(body);
    std::string source = std::string("<% use bank;\nfunction show(a, m, n) { use bank; out = \"\"; i = 0; while (i < n) { ") +
        body + " i += 1; } return out; } %><%= show(bank.account(\"Ada\", [\"view\", \"edit\"], 1250), bank.money(50), 30) %>";
    Options o;
    o.jit_threshold = 1;
    Host w(source, module, nullptr, o);
    Host c(source, nullptr, &native, o);
    ASSERT_TRUE(w.made && c.made);
    ASSERT_TRUE(w.run()) << w.result();
    ASSERT_TRUE(c.run()) << c.result();
    EXPECT_EQ(w.output(), c.output());
    EXPECT_FALSE(w.output().empty());
    GLTANG_JitStats st = w.stats();
    EXPECT_GT(st.functions_compiled, 0u);
    EXPECT_EQ(st.deopts, 0u);
    EXPECT_EQ(st.native_status_deopts, 0u);
    EXPECT_EQ(st.native_call_exits_guard, 0u);
  }
  gbtw_module_release(module);
}

TEST(BridgeAccount, UnderGcTortureTheAccountRendersTheSame) {
  GBTW_Module * module = wasm_bank();
  ASSERT_NE(module, nullptr);
  for (long threshold : {-1l, 1l}) {
    SCOPED_TRACE(threshold);
    Options o;
    o.jit_threshold = threshold;
    o.torture = true;
    Rendered w = render(module, nullptr, o);
    ASSERT_TRUE(w.finished) << w.result;
    EXPECT_EQ(w.output, kAccountRendered);
  }
  gbtw_module_release(module);
}

TEST(BridgeAccount, AnOperationErrorAndAnArgumentCountErrorCrossAsTangErrors) {
  NativeBank native;
  GBTW_Module * module = wasm_bank();
  ASSERT_NE(module, nullptr);
  const char * cases[] = {"a.can()", "a.can(\"view\", 2)", "a.nothing", "bank.account(1)", "a + 1"};
  for (const char * expression : cases) {
    SCOPED_TRACE(expression);
    std::string source = std::string("use bank; a = bank.account(\"Ada\", [\"view\"], 1); ") + expression + ";";
    Options o;
    o.template_mode = false;
    Host c(source, nullptr, &native, o);
    Host w(source, module, nullptr, o);
    ASSERT_TRUE(c.made && w.made);
    c.run();
    w.run();
    EXPECT_EQ(w.result(), c.result());
    EXPECT_NE(w.result().find("rror"), std::string::npos) << w.result();
  }
  gbtw_module_release(module);
}

// ---------------------------------------------------------------------------
// Instances, tokens, grants
// ---------------------------------------------------------------------------

TEST(BridgeBinding, TwoContextsHaveTwoInstancesThatShareNoState) {
  GBTW_Module * module = wasm_bank();
  ASSERT_NE(module, nullptr);
  Host a("<% use bank; bank.tick(); bank.tick(); %><%= bank.tick() %>", module, nullptr);
  Host b("<% use bank; %><%= bank.tick() %>", module, nullptr);
  ASSERT_TRUE(a.made && b.made);
  ASSERT_EQ(a.bound, GBTW_OK);
  ASSERT_EQ(b.bound, GBTW_OK);
  EXPECT_TRUE(a.run());
  EXPECT_TRUE(b.run());
  EXPECT_EQ(a.output(), "3");
  EXPECT_EQ(b.output(), "1");
  // A second binding of the module on one context is refused.
  GBTW_Binding * again = nullptr;
  EXPECT_EQ(gbtw_binding_create(module, a.context, a.execution, nullptr, GBTW_GRANT_ALL, 0, nullptr, &again), GBTW_ERR_INVALID);
  gbtw_module_release(module);
}

TEST(BridgeBinding, AnOperationOnAContextWithNoBindingFailsCleanly) {
  GBTW_Module * module = wasm_bank();
  ASSERT_NE(module, nullptr);
  // The types are attached and the library is there, but no instance is
  // bound to this context: every operation and native is an error, and the
  // run goes on.
  Options o;
  o.bind = false;
  o.template_mode = false;
  Host host("use bank; [bank.money(3), 4];", module, nullptr, o);
  ASSERT_TRUE(host.made);
  EXPECT_TRUE(host.run()) << host.result();
  EXPECT_NE(host.result().find("rror"), std::string::npos) << host.result();
  EXPECT_NE(host.result().find(", 4]"), std::string::npos) << host.result();
  gbtw_module_release(module);
}

TEST(BridgeTokens, ATokenKeptPastItsCallIsRefused) {
  GBTW_Module * module = wasm_bank();
  ASSERT_NE(module, nullptr);
  // `stash` keeps the token of its argument in a global; `stashed` reads its kind in a later call.
  Options o;
  o.template_mode = false;
  Host host("use bank; bank.stash(\"x\"); [bank.stashed(), 7];", module, nullptr, o);
  ASSERT_TRUE(host.made);
  ASSERT_TRUE(host.run()) << host.result();
  EXPECT_NE(host.result().find("rror"), std::string::npos) << host.result();
  EXPECT_NE(host.result().find(", 7]"), std::string::npos) << host.result();
  // The import refused the token, and the call failed with the import's answer.
  EXPECT_EQ(gbtw_binding_last_failure(host.binding), GLWASM_ERR_INVALID);
  gbtw_module_release(module);
}

TEST(BridgeTokens, APersistentTokenLivesUntilReleasedAndIsRefusedAfter) {
  GBTW_Module * module = wasm_bank();
  ASSERT_NE(module, nullptr);
  for (long threshold : {-1l, 1l}) {
    Options o;
    o.jit_threshold = threshold;
    o.torture = true;
    Host host("<% use bank; bank.keep([1, \"two\"]); x = 0; while (x < 50) { y = [x]; x += 1; } %>"
              "<%= bank.kept() %>|<%= bank.kept()[1] %><% bank.drop(); %>|<%= bank.kept() %>",
        module, nullptr, o);
    ASSERT_TRUE(host.made);
    host.run();
    const std::string out = host.output();
    EXPECT_EQ(out.substr(0, out.find('|', out.find('|') + 1)), "[1, two]|two") << out;
    EXPECT_EQ(out.find("[1, two]", 1), std::string::npos) << "released: " << out;
  }
  gbtw_module_release(module);
}

TEST(BridgeTokens, DestroyingABindingReleasesThePersistentsItsModuleHolds) {
  // Tang refuses a snapshot while the execution holds a persistent handle, so
  // a snapshot of the paused run says whether the module's persistent is still
  // held: refused while the binding lives, taken once it is destroyed, before
  // the execution ends.
  GBTW_Module * module = wasm_bank();
  ASSERT_NE(module, nullptr);
  const char * kept = "use bank; use h; bank.keep([1, \"two\"]); h.pause(); k = 0; while (k < 20) { k += 1; }";
  const char * dropped = "use bank; use h; bank.keep([1, \"two\"]); bank.drop(); h.pause(); k = 0; while (k < 20) { k += 1; }";
  Options o;
  o.template_mode = false;
  o.flags = GBTW_BIND_SHARED_CONTEXT;  // a kept value is a Tang persistent here
  {
    Host host(kept, module, nullptr, o);
    ASSERT_TRUE(host.made);
    ASSERT_EQ(host.bound, GBTW_OK);
    host.run();
    ASSERT_TRUE(host.paused()) << host.result();
    GLTANG_Snapshot * snapshot = nullptr;
    EXPECT_EQ(gltang_snapshot_take(host.execution, &snapshot), GLTANG_ERR_UNSUPPORTED);
    gbtw_binding_destroy(host.binding);
    host.binding = nullptr;
    EXPECT_EQ(gltang_snapshot_take(host.execution, &snapshot), GLTANG_OK);
    gltang_snapshot_release(snapshot);
  }
  {
    // A persistent the module released itself is not released again.
    Host host(dropped, module, nullptr, o);
    ASSERT_TRUE(host.made);
    host.run();
    ASSERT_TRUE(host.paused()) << host.result();
    GLTANG_Snapshot * snapshot = nullptr;
    EXPECT_EQ(gltang_snapshot_take(host.execution, &snapshot), GLTANG_OK);
    gltang_snapshot_release(snapshot);
    gbtw_binding_destroy(host.binding);
    host.binding = nullptr;
  }
  {
    // The execution destroyed first took its persistents with it; destroying
    // the binding after it touches none of them.
    Host host(kept, module, nullptr, o);
    ASSERT_TRUE(host.made);
    host.run();
    ASSERT_TRUE(host.paused()) << host.result();
    gltang_execution_destroy(host.execution);
    gbtw_binding_destroy(host.binding);
    host.binding = nullptr;
  }
  gbtw_module_release(module);
}

/// The module's own context, taken for a moment (the binding gives it back between operations).
struct OwnContext {
  GRCORE_Context * context;
  explicit OwnContext(GBTW_Binding * binding) : context(glwasm_runtime_context(gbtw_binding_instance(binding))) {
    EXPECT_EQ(grcore_context_acquire(context), GRCORE_OK);
  }
  ~OwnContext() { EXPECT_EQ(grcore_context_release(context), GRCORE_OK); }
};

uint64_t spun(GBTW_Binding * binding) {
  GLWASM_Runtime * instance = gbtw_binding_instance(binding);
  GLWASM_Extern global{};
  uint64_t value = 0;
  EXPECT_EQ(glwasm_runtime_export(instance, "spun", 4, &global), GLWASM_OK);
  EXPECT_EQ(glwasm_store_global_get(glwasm_runtime_store(instance), global, &value), GLWASM_OK);
  return value;
}

TEST(BridgeContext, TheModuleRunsOnAContextOfItsOwnInTangsGroup) {
  GBTW_Module * module = wasm_bank();
  ASSERT_NE(module, nullptr);
  for (uint32_t flags : {0u, static_cast<uint32_t>(GBTW_BIND_SHARED_CONTEXT)}) {
    Options o;
    o.flags = flags;
    Host host(kAccountPage, module, nullptr, o);
    ASSERT_TRUE(host.made);
    ASSERT_EQ(host.bound, GBTW_OK);
    GRCORE_Context * wasm = glwasm_runtime_context(gbtw_binding_instance(host.binding));
    if (flags) {
      EXPECT_NE(wasm, host.context) << "the store keeps a context, unused by a shared binding";
      EXPECT_NE(grcore_context_group(wasm), host.group);
    } else {
      EXPECT_NE(wasm, host.context);
      EXPECT_EQ(grcore_context_group(wasm), host.group);
      EXPECT_FALSE(grcore_context_is_owner(wasm)) << "given back between operations";
    }
    ASSERT_TRUE(host.run()) << host.result();
    EXPECT_EQ(host.output(), kAccountRendered);
  }
  gbtw_module_release(module);
}

TEST(BridgeContext, AKeptValueIsAPinTheModulesContextHolds) {
  GBTW_Module * module = wasm_bank();
  ASSERT_NE(module, nullptr);
  Options o;
  o.template_mode = false;
  o.torture = true;
  Host host("use bank; use h; bank.keep([1, \"two\"]); h.pause(); k = 0; while (k < 20) { y = [k]; k += 1; }"
            " r = bank.kept()[1]; bank.drop(); h.pause(); k = 0; while (k < 20) { k += 1; } r;",
      module, nullptr, o);
  ASSERT_TRUE(host.made);
  ASSERT_EQ(host.bound, GBTW_OK);
  GRCORE_HandleTable * table = grcore_group_handles(host.group);
  host.run();
  ASSERT_TRUE(host.paused()) << host.result();
  EXPECT_EQ(grcore_handles_owned_count(table, host.context), 1u) << "Tang's heap roots the kept value";
  {
    OwnContext own(host.binding);
    EXPECT_EQ(grcore_handles_held_count(table, own.context), 1u);
  }
  // The value is read and released on another thread, so the module's
  // context is taken there too.
  EXPECT_FALSE(host.resume_elsewhere());
  ASSERT_TRUE(host.paused()) << host.result();
  EXPECT_EQ(grcore_handles_owned_count(table, host.context), 0u) << "released by the module";
  {
    OwnContext own(host.binding);
    EXPECT_EQ(grcore_handles_held_count(table, own.context), 0u);
  }
  host.ran = grcore_resume(host.context, &host.outcome);
  ASSERT_EQ(host.ran, GRCORE_OK);
  ASSERT_EQ(host.outcome, GRCORE_OUTCOME_FINISHED);
  EXPECT_EQ(host.result(), "two");
  gbtw_module_release(module);
}

TEST(BridgeContext, DestroyingTheBindingReleasesItsPins) {
  GBTW_Module * module = wasm_bank();
  ASSERT_NE(module, nullptr);
  Options o;
  o.template_mode = false;
  Host host("use bank; use h; bank.keep([1, \"two\"]); h.pause(); k = 0; while (k < 20) { k += 1; }", module, nullptr, o);
  ASSERT_TRUE(host.made);
  GRCORE_HandleTable * table = grcore_group_handles(host.group);
  host.run();
  ASSERT_TRUE(host.paused()) << host.result();
  EXPECT_EQ(grcore_handles_owned_count(table, host.context), 1u);
  gbtw_binding_destroy(host.binding);
  host.binding = nullptr;
  EXPECT_EQ(grcore_handles_owned_count(table, host.context), 0u);
  EXPECT_EQ(grcore_handles_count(table), 0u);
  gbtw_module_release(module);
}

TEST(BridgeContext, TheModuleSpendsItsOwnBudgetsAndRunningOutFailsOnlyTheOperation) {
  GBTW_Module * module = wasm_bank();
  ASSERT_NE(module, nullptr);
  GLWASM_Policy policy{};
  ASSERT_EQ(glwasm_policy_preset(GLWASM_POLICY_UNTRUSTED, &policy), GLWASM_OK);
  policy.default_fuel = 200000;
  Options o;
  o.template_mode = false;
  o.store_policy = &policy;
  Host host("use bank; r = bank.spin(); [r, \"after\"];", module, nullptr, o);
  ASSERT_TRUE(host.made);
  ASSERT_EQ(host.bound, GBTW_OK);
  ASSERT_TRUE(host.run()) << "the Tang run goes on: " << host.result();
  EXPECT_NE(host.result().find("after"), std::string::npos) << host.result();
  EXPECT_NE(host.result().find("rror"), std::string::npos) << host.result();
  EXPECT_EQ(gbtw_binding_last_failure(host.binding), GLWASM_ERR_LIMIT);
  EXPECT_GT(spun(host.binding), 0u);
  gbtw_module_release(module);
}

// The module has fuel for far more than these tests wait for (at about five
// units a turn of its loop, some 800 million turns): only the Tang run's
// terminate, received by the module's context, stops it early.
GLWASM_Policy plenty_of_fuel() {
  GLWASM_Policy policy{};
  EXPECT_EQ(glwasm_policy_preset(GLWASM_POLICY_UNTRUSTED, &policy), GLWASM_OK);
  policy.default_fuel = UINT64_C(4000000000);
  return policy;
}

TEST(BridgeContext, ATerminatePostedWhileTheModuleRunsStopsItAtItsNextPoll) {
  GBTW_Module * module = wasm_bank();
  ASSERT_NE(module, nullptr);
  GLWASM_Policy policy = plenty_of_fuel();
  Options o;
  o.template_mode = false;
  o.store_policy = &policy;
  Host host("use bank; bank.spin();", module, nullptr, o);
  ASSERT_TRUE(host.made);
  ASSERT_EQ(host.bound, GBTW_OK);
  GRCORE_Port * port = nullptr;
  ASSERT_EQ(grcore_context_port(host.context, &port), GRCORE_OK);
  // Posted to the Tang context from another thread once the module is
  // spinning, as a host's watchdog would.
  std::thread watchdog([port] {
    std::this_thread::sleep_for(std::chrono::milliseconds(50));
    EXPECT_EQ(grcore_port_post(port, GRCORE_REQUEST_TERMINATE), GRCORE_OK);
  });
  EXPECT_FALSE(host.run());
  watchdog.join();
  grcore_port_release(port);
  EXPECT_EQ(host.ran, GRCORE_ERR_LIMIT) << host.result();
  const uint64_t n = spun(host.binding);
  EXPECT_GT(n, 0u) << "the module ran before it was stopped";
  EXPECT_LT(n, UINT64_C(400000000)) << "stopped at a poll, not by its own fuel";
  gbtw_module_release(module);
}

TEST(BridgeContext, ATerminatePostedBeforeTheCallStopsTheModuleAtItsFirstPoll) {
  GBTW_Module * module = wasm_bank();
  ASSERT_NE(module, nullptr);
  GLWASM_Policy policy = plenty_of_fuel();
  Options o;
  o.template_mode = false;
  o.store_policy = &policy;
  // h.stop() posts the terminate inside the Tang run, before the module's run
  // starts: the module's context takes it as that run begins.
  Host host("use bank; use h; function go() { use h; use bank; h.stop(); return bank.spin(); } go();", module, nullptr, o);
  ASSERT_TRUE(host.made);
  ASSERT_EQ(host.bound, GBTW_OK);
  EXPECT_FALSE(host.run());
  EXPECT_EQ(host.ran, GRCORE_ERR_LIMIT) << host.result();
  EXPECT_LT(spun(host.binding), 2u) << "stopped at its first poll";
  gbtw_module_release(module);
}

TEST(BridgeTokens, AModuleReachesIntoItsOwnValuesOnly) {
  // Two modules on one execution: each reads the slots and bytes of its own
  // types, and the slots and bytes of the other's values are refused, as are
  // those of a built-in value.
  GBTW_Module * one = wasm_bank();
  GBTW_Module * two = wasm_bank("2");
  ASSERT_NE(one, nullptr);
  ASSERT_NE(two, nullptr);
  Options o;
  o.template_mode = false;
  Host host("use bank; use bank2; a = bank.account(\"Ada\", [], 1); b = bank2.account(\"Bo\", [], 2);\n"
            "[bank.peek(a), bank2.peek(b), bank.units(a), bank2.units(b), bank2.peek(a), bank.units(b), bank.peek(\"s\"), bank.units([1])];",
      one, nullptr, o);
  ASSERT_TRUE(host.made);
  ASSERT_EQ(host.bound, GBTW_OK);
  // The host above attached `one`; attach `two` to the same execution and context.
  GLTANG_Library * root = nullptr;
  ASSERT_EQ(gltang_library_create("root", &root), GLTANG_OK);
  ASSERT_EQ(gltang_library_add_library(root, gbtw_module_library(one)), GLTANG_OK);
  ASSERT_EQ(gltang_library_add_library(root, gbtw_module_library(two)), GLTANG_OK);
  ASSERT_EQ(gltang_execution_attach_types(host.execution, gbtw_module_types(two)), GLTANG_OK);
  ASSERT_EQ(gltang_execution_set_libraries(host.execution, root), GLTANG_OK);
  gltang_library_release(root);
  GBTW_Binding * second = nullptr;
  ASSERT_EQ(gbtw_binding_create(two, host.context, host.execution, nullptr, GBTW_GRANT_ALL, 0, nullptr, &second), GBTW_OK);
  ASSERT_TRUE(host.run()) << host.result();
  const std::string r = host.result();
  EXPECT_EQ(r.substr(0, r.find(", 1, 2, ") + 8), "[Ada, Bo, 1, 2, ") << r;
  size_t errors = 0;
  for (size_t at = r.find("rror"); at != std::string::npos; at = r.find("rror", at + 1)) {
    ++errors;
  }
  EXPECT_EQ(errors, 4u) << r;
  gbtw_binding_destroy(second);
  gbtw_module_release(two);
  gbtw_module_release(one);
}

TEST(BridgeGrants, AnImportThatIsNotGrantedDoesNotLink) {
  GBTW_Module * module = wasm_bank();
  ASSERT_NE(module, nullptr);
  Options o;
  o.grants = GBTW_GRANT_ALL & ~GBTW_GRANT_CALL;
  Host host("<%= 1 %>", module, nullptr, o);
  ASSERT_TRUE(host.made);
  EXPECT_EQ(host.bound, GBTW_ERR_LINK);
  EXPECT_EQ(host.binding, nullptr);
  EXPECT_EQ(host.link.stage, GLWASM_INSTANTIATE_LINK);
  ASSERT_NE(host.link.link.field, nullptr);
  EXPECT_STREQ(host.link.link.field, "call");
  gbtw_module_release(module);
}

TEST(BridgeManifest, AModuleIsCheckedAgainstItsManifest) {
  struct Case {
    const char * name;
    void (*change)(Manifest &);
    int64_t type, native, operation;
  };
  const Case cases[] = {
      {"an absent export", [](Manifest & m) { m.types[kMoney].exports[GLTANG_TYPE_OP_SUBTRACT] = "money_subtract"; }, kMoney, -1,
          GLTANG_TYPE_OP_SUBTRACT},
      {"an export of another operation's type", [](Manifest & m) { m.types[kMoney].exports[GLTANG_TYPE_OP_LESS] = "money_add"; }, kMoney, -1,
          GLTANG_TYPE_OP_LESS},
      {"truthy's results for an answer", [](Manifest & m) { m.types[kMoney].exports[GLTANG_TYPE_OP_NEGATE] = "money_truthy"; }, kMoney, -1,
          GLTANG_TYPE_OP_NEGATE},
      {"a native of an operation's type", [](Manifest & m) { m.natives[2].export_name = "money_text"; }, -1, 2, -1},
      {"a flag Tang does not know", [](Manifest & m) { m.types[kMoney].flags = 0x80u; }, kMoney, -1, -1},
  };
  for (const Case & c : cases) {
    SCOPED_TRACE(c.name);
    GLWASM_Module * wasm = decode();
    ASSERT_NE(wasm, nullptr);
    Manifest manifest;
    c.change(manifest);
    GBTW_ManifestError error;
    GBTW_Module * m = nullptr;
    EXPECT_EQ(gbtw_module_create(wasm, &manifest.spec, &error, &m), GBTW_ERR_FORMAT);
    EXPECT_EQ(m, nullptr);
    EXPECT_EQ(error.type, c.type);
    EXPECT_EQ(error.native, c.native);
    EXPECT_EQ(error.operation, c.operation);
    glwasm_module_destroy(wasm);  // left to the caller on failure
  }
  Manifest manifest;
  manifest.spec.size = 1;
  GLWASM_Module * wasm = decode();
  GBTW_Module * m = nullptr;
  EXPECT_EQ(gbtw_module_create(wasm, &manifest.spec, nullptr, &m), GBTW_ERR_INVALID);
  glwasm_module_destroy(wasm);
}

/// The table hash of the module's `money` when its spec carries `flags`, or 0
/// if the module is refused.
uint64_t money_hash(uint32_t flags) {
  GLWASM_Module * wasm = decode();
  EXPECT_NE(wasm, nullptr);
  Manifest manifest;
  manifest.types[kMoney].flags = flags;
  GBTW_Module * m = nullptr;
  if (gbtw_module_create(wasm, &manifest.spec, nullptr, &m) != GBTW_OK) {
    glwasm_module_destroy(wasm);
    return 0;
  }
  const GLTANG_Type * money = gltang_type_registry_find(gbtw_module_types(m), "money", 1);
  uint64_t hash = money ? gltang_type_table_hash(money) : 0;
  gbtw_module_release(m);
  return hash;
}

TEST(BridgeManifest, AValueFlagReachesTheTypeAndThreadSafetyIsTheBridges) {
  // The table hash covers the header's flags, so a value type and a reference
  // type of the same spec hash apart, and a spec that asks for thread safety
  // itself is the type the bridge would have made anyway.
  uint64_t reference = money_hash(0);
  uint64_t value = money_hash(GRCORE_HOST_TYPE_VALUE);
  ASSERT_NE(reference, 0u);
  ASSERT_NE(value, 0u);
  EXPECT_NE(reference, value);
  EXPECT_EQ(money_hash(GRCORE_HOST_TYPE_THREAD_SAFE), reference);
  EXPECT_EQ(money_hash(GRCORE_HOST_TYPE_VALUE | GRCORE_HOST_TYPE_THREAD_SAFE), value);
}

// ---------------------------------------------------------------------------
// Snapshots: a module's raw bytes
// ---------------------------------------------------------------------------

TEST(BridgeSnapshot, ARestoredRunReadsEachInstancesBytesAsTheyWereAtThePause) {
  // money and account keep their amount and balance in raw bytes, which the
  // bridge writes into the snapshot verbatim and reads back at their length.
  // The run restored from a snapshot of the pause prints what the run resumed
  // in place does.
  GBTW_Module * module = wasm_bank();
  ASSERT_NE(module, nullptr);
  const char * source =
      "use bank; use h; m = bank.money(7); a = bank.account(\"Ada\", [\"view\"], 1250); h.pause();\n"
      "k = 0; while (k < 20) { k += 1; }\n"
      "print(m + 1); print(\"|\"); print(a.balance); print(\"|\"); print(a);";
  Options o;
  o.template_mode = false;
  GLTANG_Snapshot * snapshot = nullptr;
  std::string resumed;
  {
    Host src(source, module, nullptr, o);
    ASSERT_TRUE(src.made);
    ASSERT_EQ(src.bound, GBTW_OK);
    src.run();
    ASSERT_TRUE(src.paused()) << src.result();
    ASSERT_EQ(gltang_snapshot_take(src.execution, &snapshot), GLTANG_OK);
    src.ran = grcore_resume(src.context, &src.outcome);
    ASSERT_EQ(src.ran, GRCORE_OK);
    ASSERT_EQ(src.outcome, GRCORE_OUTCOME_FINISHED) << src.result();
    resumed = src.output();
  }
  EXPECT_NE(resumed.find("$8"), std::string::npos) << resumed;
  EXPECT_NE(resumed.find("1250"), std::string::npos) << resumed;
  {
    Host dst(source, module, nullptr, o);
    ASSERT_TRUE(dst.made);
    ASSERT_EQ(dst.bound, GBTW_OK);
    ASSERT_EQ(gltang_snapshot_restore(dst.execution, snapshot), GLTANG_OK);
    dst.ran = grcore_resume(dst.context, &dst.outcome);
    EXPECT_EQ(dst.ran, GRCORE_OK);
    EXPECT_EQ(dst.outcome, GRCORE_OUTCOME_FINISHED) << dst.result();
    EXPECT_EQ(dst.output(), resumed);
  }
  gltang_snapshot_release(snapshot);
  gbtw_module_release(module);
}

// ---------------------------------------------------------------------------
// Re-entry: a Wasm operation that calls Tang
// ---------------------------------------------------------------------------

TEST(BridgeReentry, MapCallsTangForEachRoleThroughTheSuspendedWasmFrames) {
  GBTW_Module * module = wasm_bank();
  ASSERT_NE(module, nullptr);
  for (long threshold : {-1l, 1l, 2l}) {
    SCOPED_TRACE(threshold);
    Options o;
    o.jit_threshold = threshold;
    o.template_mode = false;
    Host host("use bank; function up(r) { return r + \"!\"; }\n"
              "function inner(r) { use bank; b = bank.account(\"in\", [r, r + r], 0); return b.map(up); }\n"
              "a = bank.account(\"Ada\", [\"view\", \"edit\", \"own\"], 1);\n"
              "[a.map(up), a.map(inner), a.can(\"own\")];",
        module, nullptr, o);
    ASSERT_TRUE(host.made);
    ASSERT_TRUE(host.run()) << host.result();
    EXPECT_EQ(host.result(),
        "[[view!, edit!, own!], [[view!, viewview!], [edit!, editedit!], [own!, ownown!]], true]");
    EXPECT_EQ(host.wasm_global("after_map"), 1u);
    EXPECT_EQ(gbtw_binding_pending(host.binding), 0u);
  }
  gbtw_module_release(module);
}

TEST(BridgeReentry, APauseInsideTheCalleeKeepsTheWasmFramesAndResumesOnAnotherThread) {
  GBTW_Module * module = wasm_bank();
  ASSERT_NE(module, nullptr);
  const char source[] =
      "use bank; use h; function slow(r) { use h; h.pause(); k = 0; while (k < 20) { k += 1; } return r + \"?\"; }\n"
      "a = bank.account(\"Ada\", [\"view\", \"edit\", \"own\"], 1); a.map(slow);";
  for (long threshold : {-1l, 1l}) {
    SCOPED_TRACE(threshold);
    Options o;
    o.jit_threshold = threshold;
    o.template_mode = false;
    Host host(source, module, nullptr, o);
    ASSERT_TRUE(host.made);
    EXPECT_FALSE(host.run());
    int hops = 0;
    while (host.paused()) {
      // Paused inside Tang code with the map's Wasm frames held off the stack.
      EXPECT_EQ(gbtw_binding_pending(host.binding), 1u);
      EXPECT_EQ(host.wasm_global("after_map"), 0u);
      ++hops;
      if (host.resume_elsewhere()) {
        break;
      }
      ASSERT_LT(hops, 10);
    }
    EXPECT_EQ(hops, 3);
    EXPECT_EQ(host.outcome, GRCORE_OUTCOME_FINISHED);
    EXPECT_EQ(host.result(), "[view?, edit?, own?]");
    EXPECT_EQ(host.wasm_global("after_map"), 1u);
    EXPECT_EQ(gbtw_binding_pending(host.binding), 0u);
  }
  gbtw_module_release(module);
}

TEST(BridgeReentry, ALimitUnwindInsideTheCalleeRunsNoWasmCodeAndIsCollected) {
  GBTW_Module * module = wasm_bank();
  ASSERT_NE(module, nullptr);
  for (long threshold : {-1l, 1l}) {
    SCOPED_TRACE(threshold);
    Options o;
    o.jit_threshold = threshold;
    o.template_mode = false;
    Host host("use bank; use h; function stop(r) { use h; h.stop(); k = 0; while (k < 20) { k += 1; } return r; }\n"
              "a = bank.account(\"Ada\", [\"view\", \"edit\"], 1); a.map(stop);",
        module, nullptr, o);
    ASSERT_TRUE(host.made);
    EXPECT_FALSE(host.run());
    EXPECT_FALSE(host.paused());
    EXPECT_EQ(host.controls.stops, 1);
    // The unwind called no continuation: the map's frames were never resumed,
    // so no Wasm code after the call ran, and no Wasm handler saw it.
    EXPECT_EQ(host.wasm_global("after_map"), 0u);
    EXPECT_EQ(gbtw_binding_pending(host.binding), 1u);
    EXPECT_EQ(gbtw_binding_collect(host.binding), 1u);
    EXPECT_EQ(gbtw_binding_pending(host.binding), 0u);
    // The instance is still usable.
    uint64_t value = 0;
    uint32_t count = 1;
    GLWASM_Runtime * instance = gbtw_binding_instance(host.binding);
    EXPECT_EQ(glwasm_runtime_invoke_export_results(instance, "account_iter", &value, 1, nullptr, &count), GLWASM_ERR_LIMIT)
        << "two results: a capacity of one is refused";
  }
  gbtw_module_release(module);
}

TEST(BridgeReentry, ALimitUnwindIsNeverCaughtByAWasmCatchAll) {
  GBTW_Module * module = wasm_bank();
  ASSERT_NE(module, nullptr);
  for (long threshold : {-1l, 1l}) {
    SCOPED_TRACE(threshold);
    Options o;
    o.jit_threshold = threshold;
    o.template_mode = false;
    // The control: the handler catches the module's own exception, and a
    // guarded call that returns goes on past the handler.
    {
      Host host("use bank; function f() { return 5; } [bank.guard(f, 1), bank.guard(f)];", module, nullptr, o);
      ASSERT_TRUE(host.made);
      ASSERT_TRUE(host.run()) << host.result();
      EXPECT_EQ(host.result(), "[-1, 5]") << "failure " << gbtw_binding_last_failure(host.binding);
      EXPECT_EQ(host.wasm_global("caught"), 1u);
      EXPECT_EQ(host.wasm_global("guard_done"), 1u);
    }
    // A native the manifest does not mark resumable may not call Tang: the
    // import is refused, which is a trap, not an exception the handler sees.
    {
      Host host("use bank; function f() { return 5; } [bank.guard_plain(f), 6];", module, nullptr, o);
      ASSERT_TRUE(host.made);
      ASSERT_TRUE(host.run()) << host.result();
      EXPECT_NE(host.result().find("rror"), std::string::npos) << host.result();
      EXPECT_EQ(gbtw_binding_last_failure(host.binding), GLWASM_ERR_INVALID);
      EXPECT_EQ(host.wasm_global("caught"), 0u);
      EXPECT_EQ(host.wasm_global("guard_done"), 0u);
    }
    // A terminate request inside the guarded call: the run unwinds through the
    // Wasm frames and the catch_all never runs.
    Host host("use bank; use h; function f() { use h; h.stop(); k = 0; while (k < 20) { k += 1; } return 5; } bank.guard(f);",
        module, nullptr, o);
    ASSERT_TRUE(host.made);
    EXPECT_FALSE(host.run());
    EXPECT_FALSE(host.paused());
    EXPECT_EQ(host.controls.stops, 1);
    EXPECT_EQ(host.wasm_global("caught"), 0u);
    EXPECT_EQ(host.wasm_global("guard_done"), 0u);
    EXPECT_EQ(gbtw_binding_collect(host.binding), 1u);
  }
  gbtw_module_release(module);
}

}  // namespace

int main(int argc, char ** argv) {
  ::testing::InitGoogleTest(&argc, argv);
  return RUN_ALL_TESTS();
}
