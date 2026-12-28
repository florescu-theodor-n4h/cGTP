/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2026 cGTP contributors
 *
 * Command line driver for test_sandbox.sh: verifies one launcher.
 *
 * usage: test_sandbox LAUNCHER python|perl|shell
 */
#include <stdio.h>
#include <string.h>

#include "sandbox.h"

int main(int argc, char **argv)
{
	char resolved[CGTP_SANDBOX_PATH_MAX];
	char reason[512] = "";
	cgtp_interp interp;

	if (argc != 3)
		return 2;
	interp = strcmp(argv[2], "perl") == 0 ? CGTP_INTERP_PERL :
	         strcmp(argv[2], "shell") == 0 ? CGTP_INTERP_SHELL : CGTP_INTERP_PYTHON;
	if (cgtp_sandbox_verify(argv[1], interp, NULL, NULL, resolved, sizeof resolved, reason,
	                        sizeof reason) != CGTP_OK) {
		printf("refused: %s\n", reason);
		return 1;
	}
	printf("accepted: %s\n", resolved);
	return 0;
}
