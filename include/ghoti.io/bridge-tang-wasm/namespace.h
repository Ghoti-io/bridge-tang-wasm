/*
 * SPDX-License-Identifier: LGPL-3.0-only
 *
 * Copyright (C) 2026 Corey Pennycuff
 *
 * This file is part of Ghoti.io Bridge-tang-wasm.
 *
 * Ghoti.io Bridge-tang-wasm is free software: you can redistribute it and/or modify
 * it under the terms of the GNU Lesser General Public License version 3 as
 * published by the Free Software Foundation.
 *
 * Ghoti.io Bridge-tang-wasm is distributed in the hope that it will be useful, but
 * WITHOUT ANY WARRANTY; without even the implied warranty of MERCHANTABILITY
 * or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU Lesser General Public
 * License for more details.
 *
 * You should have received a copy of the GNU Lesser General Public License
 * along with this program.  If not, see <https://www.gnu.org/licenses/>.
 */

/**
 * @file namespace.h
 *
 * Maps every public name of this library into its version namespace.
 *
 * Kept in one file rather than beside each declaration: a type rename has to
 * be in effect before any struct tag that uses the name, and an internal
 * header may define such a tag without including the public header that
 * declares the typedef.
 *
 * `make check-symbols` fails if an exported symbol is missing from this list.
 */

#ifndef GHOTI_IO_GBTW_NAMESPACE_H
#define GHOTI_IO_GBTW_NAMESPACE_H

#include <ghoti.io/bridge-tang-wasm/libver.h>

/// @cond HIDDEN_SYMBOLS

/* Public types. */
#define GBTW_Allocator GHOTIIO_BRIDGE_TANG_WASM(GBTW_Allocator)
#define GBTW_Result GHOTIIO_BRIDGE_TANG_WASM(GBTW_Result)

/* Public functions. */
#define gbtw_allocator_default                                            \
  GHOTIIO_BRIDGE_TANG_WASM(gbtw_allocator_default)
#define gbtw_binding_collect GHOTIIO_BRIDGE_TANG_WASM(gbtw_binding_collect)
#define gbtw_binding_create GHOTIIO_BRIDGE_TANG_WASM(gbtw_binding_create)
#define gbtw_binding_destroy GHOTIIO_BRIDGE_TANG_WASM(gbtw_binding_destroy)
#define gbtw_binding_instance GHOTIIO_BRIDGE_TANG_WASM(gbtw_binding_instance)
#define gbtw_binding_last_failure GHOTIIO_BRIDGE_TANG_WASM(gbtw_binding_last_failure)
#define gbtw_binding_pending GHOTIIO_BRIDGE_TANG_WASM(gbtw_binding_pending)
#define gbtw_module_create GHOTIIO_BRIDGE_TANG_WASM(gbtw_module_create)
#define gbtw_module_library GHOTIIO_BRIDGE_TANG_WASM(gbtw_module_library)
#define gbtw_module_release GHOTIIO_BRIDGE_TANG_WASM(gbtw_module_release)
#define gbtw_module_retain GHOTIIO_BRIDGE_TANG_WASM(gbtw_module_retain)
#define gbtw_module_type GHOTIIO_BRIDGE_TANG_WASM(gbtw_module_type)
#define gbtw_module_types GHOTIIO_BRIDGE_TANG_WASM(gbtw_module_types)
#define gbtw_result_string GHOTIIO_BRIDGE_TANG_WASM(gbtw_result_string)
#define gbtw_version_number GHOTIIO_BRIDGE_TANG_WASM(gbtw_version_number)
#define gbtw_version_string GHOTIIO_BRIDGE_TANG_WASM(gbtw_version_string)

/// @endcond

#endif // GHOTI_IO_GBTW_NAMESPACE_H
