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
 * @file core.h
 *
 * Result codes and the version this build reports.
 */

#ifndef GHOTI_IO_GBTW_CORE_H
#define GHOTI_IO_GBTW_CORE_H

#include <ghoti.io/bridge-tang-wasm/macros.h>

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief Result of an operation.
 *
 * Zero is success.  ::GBTW_RESULT_COUNT closes the enum so that a test
 * can check the string table is complete.  This is the vocabulary the Ghoti.io
 * libraries share; no function of this library returns one yet, because none of
 * them can fail.
 */
typedef enum {
  GBTW_OK = 0,          ///< Operation succeeded.
  GBTW_ERR_IO,          ///< I/O error (read/write/seek failed).
  GBTW_ERR_FORMAT,      ///< Unrecognized or invalid format.
  GBTW_ERR_UNSUPPORTED, ///< Feature not supported.
  GBTW_ERR_LIMIT,       ///< Resource or size limit exceeded.
  GBTW_ERR_CORRUPT,     ///< Corrupt or invalid data.
  GBTW_ERR_OOM,         ///< Out of memory.
  GBTW_ERR_INVALID,     ///< Invalid argument.
  GBTW_ERR_INTERNAL,    ///< Internal library error.
  GBTW_ERR_LINK,        ///< A WebAssembly module did not link or instantiate.
  GBTW_RESULT_COUNT     ///< Number of result codes; not itself one.
} GBTW_Result;

/**
 * @brief Convert a result code to a human-readable string.
 *
 * @param result The result code, including a value outside the enum.
 * @return A static description, never NULL; it must not be freed.
 */
GBTW_API const char * gbtw_result_string(GBTW_Result result);

/**
 * @brief The version of the library that is linked.
 *
 * ::GBTW_VERSION_STRING is the version of the headers a program was
 * compiled against; this is the version of the library it runs with.
 *
 * @return A static string such as "1.2.3", never NULL.
 */
GBTW_API const char * gbtw_version_string(void);

/**
 * @brief The linked library's version, packed as ::GBTW_MAKE_VERSION.
 *
 * @return The packed version.
 */
GBTW_API unsigned gbtw_version_number(void);

#ifdef __cplusplus
}
#endif

#endif // GHOTI_IO_GBTW_CORE_H
