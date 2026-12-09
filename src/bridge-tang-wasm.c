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
 * Library-wide entry points: the version this build reports.
 */

#include <ghoti.io/bridge-tang-wasm/macros.h>

#include <ghoti.io/bridge-tang-wasm/core.h>

const char * gbtw_version_string(void) {
  return GBTW_VERSION_STRING;
}

unsigned gbtw_version_number(void) {
  return GBTW_VERSION_NUMBER;
}
