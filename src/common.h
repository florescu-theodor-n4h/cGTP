/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2026 cGTP contributors
 *
 * Common definitions shared by every cgtp module: symbol export macro,
 * error codes and small helpers.
 */
#ifndef CGTP_COMMON_H
#define CGTP_COMMON_H

#include <stddef.h>
#include <stdint.h>

#if defined(_WIN32)
#define CGTP_API __declspec(dllexport)
#elif defined(__GNUC__) || defined(__clang__)
#define CGTP_API __attribute__((visibility("default")))
#else
#define CGTP_API
#endif

#ifdef __cplusplus
extern "C" {
#endif

/* Explicit error codes. CGTP_OK is always zero. */
typedef enum cgtp_err {
	CGTP_OK = 0,
	CGTP_ERR_NOMEM,       /* allocation failure */
	CGTP_ERR_INVALID,     /* invalid argument or state */
	CGTP_ERR_IO,          /* file I/O failure */
	CGTP_ERR_PARSE,       /* malformed input (config, JSON, SSE) */
	CGTP_ERR_NOT_FOUND,   /* requested item does not exist */
	CGTP_ERR_MODULE,      /* module could not be loaded */
	CGTP_ERR_ABI,         /* module ABI/interface version mismatch */
	CGTP_ERR_STORAGE,     /* database failure */
	CGTP_ERR_NETWORK,     /* transport failure or interrupted connection */
	CGTP_ERR_HTTP,        /* non-success HTTP status */
	CGTP_ERR_AUTH,        /* missing or rejected credentials */
	CGTP_ERR_RATE_LIMIT,  /* provider rate limit / overload */
	CGTP_ERR_PROTOCOL,    /* malformed provider response */
	CGTP_ERR_CANCELLED,   /* operation cancelled by the user */
	CGTP_ERR_BUSY,        /* a request is already in flight */
	CGTP_ERR_UNSUPPORTED, /* feature not available */
	CGTP_ERR_INTERNAL     /* bug */
} cgtp_err;

/* Long running operations poll this and stop once it returns non-zero. */
typedef int (*cgtp_cancel_fn)(void *userdata);

/* Returns a static, human readable description of an error code. */
CGTP_API const char *cgtp_strerror(cgtp_err err);

#ifdef __cplusplus
}
#endif

#endif /* CGTP_COMMON_H */
