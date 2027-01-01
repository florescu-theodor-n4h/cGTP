/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2026 cGTP contributors
 *
 * Child process tests: input/output plumbing, environment filtering,
 * output limit, timeout and missing programs.
 */
#include <stdio.h>
#include <string.h>

#include "process.h"

static int failures;

#define CHECK(cond) \
	do { \
		if (!(cond)) { \
			fprintf(stderr, "%s:%d: check failed: %s\n", __FILE__, __LINE__, #cond); \
			failures++; \
		} \
	} while (0)

static cgtp_err run(const char *const *argv, const char *input, cgtp_buf *out, size_t limit,
                    int timeout_ms, cgtp_run_result *res)
{
	static const char *const keep[] = { "PATH", NULL };
	static const char *const set[] = { "CGTP_PROBE=yes", NULL };
	cgtp_spawn_options o = { 0 };

	o.argv = argv;
	o.search_path = 1;
	o.env_keep = keep;
	o.env_set = set;
	o.merge_stderr = 1;
	cgtp_buf_reset(out);
	return cgtp_proc_run(&o, input, strlen(input), out, limit, timeout_ms, NULL, NULL, res);
}

int main(void)
{
	const char *const cat[] = { "cat", NULL };
	const char *const env[] = { "env", NULL };
	const char *const nap[] = { "sleep", "30", NULL };
	const char *const yes[] = { "yes", NULL };
	const char *const missing[] = { "cgtp-no-such-program", NULL };
	cgtp_run_result res;
	cgtp_buf out;

	cgtp_buf_init(&out);
	CHECK(run(cat, "hello\n", &out, 100, 5000, &res) == CGTP_OK);
	CHECK(res.exit_status == 0 && out.data && strcmp(out.data, "hello\n") == 0);

	CHECK(run(env, "", &out, 65536, 5000, &res) == CGTP_OK);
	CHECK(out.data && strstr(out.data, "CGTP_PROBE=yes") != NULL);
	CHECK(out.data && strstr(out.data, "HOME=") == NULL);

	CHECK(run(yes, "", &out, 64, 5000, &res) == CGTP_OK);
	CHECK(res.truncated && out.len == 64);

	CHECK(run(nap, "", &out, 64, 200, &res) == CGTP_OK);
	CHECK(res.timed_out);

	CHECK(run(missing, "", &out, 64, 1000, &res) != CGTP_OK || res.exit_status == 127);

	cgtp_buf_free(&out);
	return failures ? 1 : 0;
}
