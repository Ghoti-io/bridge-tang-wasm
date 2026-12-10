# Ghoti.io Bridge-tang-wasm

Tang value types and natives written in WebAssembly. A WebAssembly module
supplies the operations of one or more
[Tang](https://github.com/Ghoti-io/lang-tang) types, and natives a Tang program
calls, as its exports; this library turns them into an ordinary Tang type
registry and library, which the interpreter and compiled code call exactly as
they call types written in C. It is part of the
[Ghoti.io suite](https://github.com/Ghoti-io/suite).

## Why a library of its own

The two engines, [lang-tang](https://github.com/Ghoti-io/lang-tang) and
[lang-wasm](https://github.com/Ghoti-io/lang-wasm), never depend on each
other: each meets the other only through
[runtime-core](https://github.com/Ghoti-io/runtime-core)'s boundary. Letting a
WebAssembly module define Tang types needs code that knows both: the
trampolines call lang-wasm from a Tang type descriptor, and the `tang.v1`
imports the module calls are written against lang-tang's handle API. That code
belongs to the host that loads the module, so it lives here, in a library
that depends on both engines, rather than in either engine.

## What it does

- **Manifest.** The host names, for each type, the export behind each
  operation, and for each native its export. `gbtw_module_create` checks every
  export's signature against the one the bridge calls it with, and reports the
  first mismatch by type, native and operation. It builds the type registry
  and the library once; they are immutable and shared by every execution.
- **One instance per context.** `gbtw_binding_create` instantiates the module
  for one runtime-core context. A trampoline finds the instance of the running
  context on each call, so two contexts never share Wasm state.
- **A context of its own.** By default the module runs on a runtime-core
  context of its own in the Tang context's group, nested on the Tang thread
  inside the operation that called it. It spends its own budgets (fuel,
  memory, depth, from the store policy), and running out fails only that
  operation, as a failed host call, while the Tang run goes on. It follows the Tang context,
  so a terminate or a time request posted to the Tang run stops the module at
  its next poll. A module trusted with the Tang context's budgets can be
  bound with `GBTW_BIND_SHARED_CONTEXT` instead and run on that context
  directly.
- **Checked tokens.** A Tang value reaches Wasm code as an `externref` token
  that names a handle of the current call. The imports refuse a token of an
  earlier call, of another binding, a forged one and a released one, and a
  module reads the slots and bytes of its own types only. A value kept past
  its call is promoted to a persistent token, released explicitly or when
  the binding is destroyed. On the module's own context it is a pin in the
  group's cross-heap handle table, held by that context; on the shared
  context, a Tang persistent.
- **Granted imports.** The `tang.v1` imports come in five families (read,
  create, define, call, persist). A binding links only the families it is
  granted; a module that imports another does not instantiate.
- **Re-entry.** An operation, or a native marked resumable, may call Tang code
  with `tang.v1.call`. The Wasm invocation is suspended with its frames off the
  stack while Tang runs the callee, so a pause inside the callee pauses the
  whole run and it may be resumed later, on another thread. An unwind (a
  budget, a terminate request) never resumes the Wasm frames and is never an
  exception Wasm code can catch.
- **Both tiers.** The trampolines are ordinary descriptor operations, so
  compiled Tang code calls them with no exit to the interpreter.

`include/ghoti.io/bridge-tang-wasm/bridge.h` documents the conventions each
export follows and every import.

## What it does not do yet

- **Finalizers.** A Wasm type has no finalizer.
- **Snapshots across a suspension.** A snapshot taken while a Wasm invocation
  is suspended restores with that operation failing, since the suspended
  Wasm frames are not part of the snapshot.

## Example

`tests/unit/test_bridge.cpp` holds a complete host: an `account` type and a
`money` type written once in C and once in WebAssembly text, rendered by the
same templates in both tiers.

```c
#include <ghoti.io/bridge-tang-wasm/bridge-tang-wasm.h>

/* `wasm` is a decoded module whose policy allows tang.v1 imports. */
GBTW_ModuleSpec spec = {sizeof(spec), "bank", types, type_count, natives, native_count};
GBTW_ManifestError error;
GBTW_Module *module = NULL;
if (gbtw_module_create(wasm, &spec, &error, &module) != GBTW_OK) { /* report error */ }

gltang_execution_attach_types(execution, gbtw_module_types(module));
/* add gbtw_module_library(module) to the execution's libraries */

GBTW_Binding *binding = NULL;
gbtw_binding_create(module, context, execution, NULL, GBTW_GRANT_ALL, 0, NULL, &binding);
/* run the execution; then */
gbtw_binding_destroy(binding);
gbtw_module_release(module);
```

Once the library is installed, pkg-config carries the include path, the
library and its dependencies:

```bash
cc -o host host.c $(pkg-config --cflags --libs ghoti.io-bridge-tang-wasm-0)
```

The module name ends in the major version.

## Building

The library is C17; its tests are C++20 and use GoogleTest.
The libraries listed under Dependencies, with what they depend on, must already
be installed where pkg-config can see them. A dependency it
cannot find is a hard error naming the fix.

```bash
make
make test
sudo make install
```

Pass `PREFIX=` to every `make` command to build against, and install into, a
prefix of your own. If a dependency is installed under a different prefix, add
its `share/pkgconfig` to `PKG_CONFIG_PATH`, and pass
`EXTRA_LDFLAGS=-Wl,-rpath,<that prefix>/lib/ghoti.io` so that the built
programs find it at run time.

| Target | What it does |
| --- | --- |
| `make test` | The unit tests, the symbol and build checks, and the example |
| `make test-asan` | The unit tests under AddressSanitizer and UBSan |
| `make test-valgrind` | The unit tests under Valgrind |
| `make coverage` | Line coverage, per file |
| `make examples` | `examples/version.c` |
| `make docs` | The Doxygen manual, into `./docs` |

`make help` lists the rest.

## Dependencies

Found through pkg-config and named in the installed `.pc` file.

- [ghoti.io-cutil](https://github.com/Ghoti-io/cutil): the allocator and
  atomics.
- [ghoti.io-runtime-core](https://github.com/Ghoti-io/runtime-core): contexts,
  the key slot each binding lives in, and polls.
- [ghoti.io-runtime-heap](https://github.com/Ghoti-io/runtime-heap) and
  [ghoti.io-runtime-jit](https://github.com/Ghoti-io/runtime-jit): through
  lang-tang's and lang-wasm's headers.
- [ghoti.io-lang-tang](https://github.com/Ghoti-io/lang-tang): type
  descriptors, handles, persistent handles and the resumable call protocol.
- [ghoti.io-lang-wasm](https://github.com/Ghoti-io/lang-wasm): decoding,
  instances, host imports and suspendable invocations.

## Status

Version 0.0.0, unreleased. Linux is the platform it has been built on; the
macOS and Windows branches of the Makefile have not been run.

## License

LGPL-3.0-only. See [COPYING.LESSER](COPYING.LESSER) for the license, and
[COPYING](COPYING) for the GPL text it is written as additional permissions
on top of.

Contributions are not being accepted at this time; see
[CONTRIBUTING.md](CONTRIBUTING.md) for what is useful instead.
