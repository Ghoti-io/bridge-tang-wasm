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
 * @file
 *
 * Result strings.
 */

#include <ghoti.io/bridge-tang-wasm/macros.h>

#include <ghoti.io/bridge-tang-wasm/core.h>

const char * gbtw_result_string(GBTW_Result result) {
  switch (result) {
  case GBTW_OK:
    return "No error";
  case GBTW_ERR_IO:
    return "I/O error";
  case GBTW_ERR_FORMAT:
    return "Invalid format";
  case GBTW_ERR_UNSUPPORTED:
    return "Unsupported feature";
  case GBTW_ERR_LIMIT:
    return "Limit exceeded";
  case GBTW_ERR_CORRUPT:
    return "Corrupt data";
  case GBTW_ERR_OOM:
    return "Out of memory";
  case GBTW_ERR_INVALID:
    return "Invalid argument";
  case GBTW_ERR_INTERNAL:
    return "Internal error";
  case GBTW_ERR_LINK:
    return "Module did not link";
  case GBTW_RESULT_COUNT:
    break;
  }
  return "Unknown error";
}
