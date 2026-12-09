/* Copyright (c) 2026 Koloq contributors
 * SPDX-License-Identifier: MIT OR Apache-2.0 */
/* The IANA time-zone database the standard library ships, `tzdata.dat`,
 * for platforms that have none of their own (Windows today).
 *
 * The rule, the same on both VMs (2026-10-01): the system's own zoneinfo
 * directories are used whenever ONE of them exists -- macOS and Linux are
 * unchanged -- and KOLOQ_STD_LIB/resources/datetime/tzdata.dat only when none does. Never a mix:
 * per-zone fallback could answer two zones from two IANA releases. Under a resource host
 * (include/kqvm/resource_host.h), the zones come from the tzdata.dat it serves as datetime's
 * resource, never from the system: every node of a cluster answers from the same release.
 *
 * The data is the `tzdata` PyPI package (the files CPython's zoneinfo falls
 * back to), written by tools/gen_tzdata.py, which also documents the layout.
 * Uncompressed and indexed: a lookup reads the index and one zone at its offset,
 * nothing is cached.
 */
#ifndef KQVM_TZ_DATA_H
#define KQVM_TZ_DATA_H

#include <stddef.h>
#include <stdint.h>

/* What tz_data_status() (native 0x1803) reports. `datetime` turns 1/2 into
 * a DateTimeException that names the file and KOLOQ_STD_LIB, instead of the
 * misleading "unknown zone" a missing database would otherwise look like. */
#define KQVM_TZ_DATA_OK       0 /* zone data available (system or tzdata.dat) */
#define KQVM_TZ_DATA_NO_FILE  1 /* needed, but KOLOQ_STD_LIB/resources/datetime/tzdata.dat is missing */
#define KQVM_TZ_DATA_BAD_FILE 2 /* needed, but unusable: magic, format, or truncated */
#define KQVM_TZ_DATA_HOST_NO_FILE  3 /* under a resource host, which serves no datetime/tzdata.dat */
#define KQVM_TZ_DATA_HOST_BAD_FILE 4 /* under a resource host, whose datetime/tzdata.dat is unusable */

/* Whether a system zoneinfo directory exists, i.e. tzdata.dat is NOT used. */
int kqvm_tz_system_available(void);

/* KQVM_TZ_DATA_OK when zone data is available on this platform, otherwise why
 * not. Checks tzdata.dat's header only when the system has no database. */
int kqvm_tz_data_status(void);

/* Looks `name` up in the tzdata.dat at `path`. Returns an KQVM_TZ_DATA_*
 * status; on KQVM_TZ_DATA_OK, `*out_data` is the zone's TZif bytes (free with
 * pal_free) or NULL when the file has no such zone. Exposed for tests, which
 * read the committed file whatever the platform. */
int kqvm_tz_data_read_zone(const char* path, const char* name, uint8_t** out_data, size_t* out_len);

#endif /* KQVM_TZ_DATA_H */
