/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2026 cGTP contributors
 *
 * The program test_gdb.sh debugs; never linked into cgtp.
 */
struct point {
	int x;
	int y;
};

int counter = 42;
struct point origin = { 3, 4 };

static int helper(int depth)
{
	int local = depth * 2;

	counter += local;
	return counter;
}

int main(void)
{
	int total = helper(3);

	return total == 0;
}
