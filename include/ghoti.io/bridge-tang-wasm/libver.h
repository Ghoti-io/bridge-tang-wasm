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
 * @file libver.h
 *
 * Version numbering and the symbol namespace for the Ghoti.io Bridge-tang-wasm
 * library.
 *
 * Every exported symbol carries a per-version token so that two versions of
 * this library can be loaded into one process without the dynamic linker
 * binding one caller to the other version's implementation.
 */

#ifndef GHOTI_IO_GBTW_LIBVER_H
#define GHOTI_IO_GBTW_LIBVER_H

/**
 * GHOTIIO_BRIDGE_TANG_WASM_NAME and GHOTIIO_BRIDGE_TANG_WASM_VERSION come from here.
 * They are generated at build time from the Makefile's BRANCH, so that the
 * token inside every exported symbol is the same one that names the .pc file,
 * the install directory and the shared library.
 */
#include <ghoti.io/bridge-tang-wasm/libver_gen.h>

/**
 * Produce the namespaced form of an identifier.
 *
 * @param NAME The identifier to prefix with GHOTIIO_BRIDGE_TANG_WASM_NAME.
 */
#define GHOTIIO_BRIDGE_TANG_WASM(NAME)                                             \
  GHOTIIO_BRIDGE_TANG_WASM_RENAME(GHOTIIO_BRIDGE_TANG_WASM_NAME, _##NAME)

/** Helper.  Concatenation needs two levels of expansion. */
#define GHOTIIO_BRIDGE_TANG_WASM_RENAME_INNER(a, b) a##b

/** Helper.  Concatenation needs two levels of expansion. */
#define GHOTIIO_BRIDGE_TANG_WASM_RENAME(a, b)                                      \
  GHOTIIO_BRIDGE_TANG_WASM_RENAME_INNER(a, b)


//-----------------------------------------------------------------------------
// Version
//-----------------------------------------------------------------------------
//
// The numbers come from libver_gen.h, which the Makefile writes from
// MAJOR_VERSION and MINOR_VERSION. Writing them out here instead is correct
// only until someone bumps the Makefile, at which point the soname, the .pc
// Version: and the install directory all move and these do not.

/** This build's major version. */
#define GBTW_VERSION_MAJOR GHOTIIO_BRIDGE_TANG_WASM_VERSION_MAJOR
/** This build's minor version. */
#define GBTW_VERSION_MINOR GHOTIIO_BRIDGE_TANG_WASM_VERSION_MINOR
/** This build's patch version. */
#define GBTW_VERSION_PATCH GHOTIIO_BRIDGE_TANG_WASM_VERSION_PATCH
/** This build's version as a string, e.g. "1.2.3" or "1.2.3-dev". */
#define GBTW_VERSION_STRING GHOTIIO_BRIDGE_TANG_WASM_VERSION

/**
 * Pack a version into one comparable integer, one byte per component.
 *
 * This is libcurl's LIBCURL_VERSION_NUM layout, which is the common spelling
 * across C libraries: 1.2.3 becomes 0x010203, and a plain `<` compares two
 * versions correctly. Every library in the suite uses it, so a consumer
 * checking one checks them all the same way.
 */
#define GBTW_MAKE_VERSION(major, minor, patch)                            \
  ((((unsigned)(major)) << 16) | (((unsigned)(minor)) << 8) |                  \
      ((unsigned)(patch)))

/** This build's version, packed. Compare against GBTW_MAKE_VERSION(1, 2,
 * 3). */
#define GBTW_VERSION_NUMBER                                               \
  GBTW_MAKE_VERSION(GBTW_VERSION_MAJOR, GBTW_VERSION_MINOR,     \
      GBTW_VERSION_PATCH)

#endif // GHOTI_IO_GBTW_LIBVER_H
