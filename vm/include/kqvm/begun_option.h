/* Copyright (c) 2026 Koloq contributors
 * SPDX-License-Identifier: MIT OR Apache-2.0 */
/* begun_option.h -- the long options a command-line token begins.
 *
 * Every tool takes a long option by its full name only (doc/tools/spec/common-options.md,
 * section 3); given the beginning of one, it refuses it and names the options that begin
 * so. kqvm and kqvm-confine call this when an option is unknown, with their list of long
 * options; the toolchain's tools do the same through kqtc.argparse.begun_option.
 *
 * Header only: kqvm-confine is built alone, without the VM's code.
 */
#ifndef KQVM_BEGUN_OPTION_H
#define KQVM_BEGUN_OPTION_H

#include <stddef.h>
#include <stdio.h>
#include <string.h>

/* Writes into `buf` (`cap` bytes) "did you mean --name?" or "did you mean one of --a, --b?"
 * for `token` (`--na`, or `--na=value`) and the NULL-ended `names`; returns 0, `buf` empty,
 * when `token` is no long option or begins none of them. A name too long for `buf` is left
 * out of it. */
static inline size_t kqvm_begun_option(char* buf, size_t cap, const char* token, const char* const* names) {
    size_t len = 0, found = 0, i;
    const char* eq;
    size_t exact;
    if (cap == 0) {
        return 0;
    }
    buf[0] = '\0';
    if (strncmp(token, "--", 2) != 0) {
        return 0;
    }
    eq = strchr(token, '=');
    exact = eq != NULL ? (size_t)(eq - token) : strlen(token);
    if (exact <= 2) {
        return 0;
    }
    for (i = 0; names[i] != NULL; i++) {
        if (strncmp(names[i], token, exact) == 0 && strlen(names[i]) > exact) {
            found++;
        }
    }
    if (found == 0) {
        return 0;
    }
    len = (size_t)snprintf(buf, cap, "%s", found == 1 ? "did you mean " : "did you mean one of ");
    found = 0;
    for (i = 0; names[i] != NULL && len < cap; i++) {
        if (strncmp(names[i], token, exact) == 0 && strlen(names[i]) > exact) {
            len += (size_t)snprintf(buf + len, cap - len, "%s%s", found > 0 ? ", " : "", names[i]);
            found++;
        }
    }
    if (len < cap) {
        len += (size_t)snprintf(buf + len, cap - len, "%s", "?");
    }
    return found;
}

#ifdef _WIN32
#include <wchar.h>

/* kqvm_begun_option for the wide command line of Windows: the same text, in `buf`. */
static inline size_t kqvm_begun_option_w(wchar_t* buf, size_t cap, const wchar_t* token, const wchar_t* const* names) {
    size_t len = 0, found = 0, i;
    const wchar_t* eq;
    size_t exact;
    if (cap == 0) {
        return 0;
    }
    buf[0] = L'\0';
    if (wcsncmp(token, L"--", 2) != 0) {
        return 0;
    }
    eq = wcschr(token, L'=');
    exact = eq != NULL ? (size_t)(eq - token) : wcslen(token);
    if (exact <= 2) {
        return 0;
    }
    for (i = 0; names[i] != NULL; i++) {
        if (wcsncmp(names[i], token, exact) == 0 && wcslen(names[i]) > exact) {
            found++;
        }
    }
    if (found == 0) {
        return 0;
    }
    len = (size_t)_snwprintf(buf, cap, L"%ls", found == 1 ? L"did you mean " : L"did you mean one of ");
    found = 0;
    for (i = 0; names[i] != NULL && len < cap; i++) {
        if (wcsncmp(names[i], token, exact) == 0 && wcslen(names[i]) > exact) {
            int n = _snwprintf(buf + len, cap - len, L"%ls%ls", found > 0 ? L", " : L"", names[i]);
            if (n < 0) {
                break;
            }
            len += (size_t)n;
            found++;
        }
    }
    if (len < cap) {
        int n = _snwprintf(buf + len, cap - len, L"?");
        if (n > 0) {
            len += (size_t)n;
        }
    }
    buf[cap - 1] = L'\0';
    return found;
}
#endif

#endif
