/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2026 cGTP contributors
 *
 * Looking at the file system: listings through find, contents read here.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "coreutils_internal.h"

#define HASH_MAX (64u * 1024u * 1024u)

static int by_path(const void *a, const void *b)
{
	const char *p = ((const struct cu_entry *)a)->path;
	const char *q = ((const struct cu_entry *)b)->path;

	/* '/' sorts first, so a directory's content follows it directly. */
	while (*p && *p == *q) {
		p++;
		q++;
	}
	return (*p == '/' ? 1 : (unsigned char)*p * 2) - (*q == '/' ? 1 : (unsigned char)*q * 2);
}

/* Records are "type TAB size TAB time TAB path NUL". */
static cgtp_err parse(struct cu_walk *w)
{
	size_t len = w->raw.len;
	size_t pos = 0;
	size_t cap = 0;

	while (len && w->raw.data[len - 1] != '\0')
		len--;
	while (pos < len) {
		char *record = w->raw.data + pos;
		char *size = strchr(record, '\t');
		char *time = size ? strchr(size + 1, '\t') : NULL;
		char *path = time ? strchr(time + 1, '\t') : NULL;
		struct cu_entry *e;

		pos += strlen(record) + 1;
		if (!path)
			continue;
		if (w->count == cap) {
			struct cu_entry *grown;

			cap = cap ? cap * 2 : 256;
			grown = realloc(w->entries, cap * sizeof *grown);
			if (!grown)
				return CGTP_ERR_NOMEM;
			w->entries = grown;
		}
		*size = *time = *path = '\0';
		e = &w->entries[w->count++];
		e->type = record[0];
		e->size = strtoull(size + 1, NULL, 10);
		e->time = time + 1;
		e->path = path + 1;
	}
	if (w->count)
		qsort(w->entries, w->count, sizeof *w->entries, by_path);
	return CGTP_OK;
}

cgtp_err cu_walk(struct cu_call *c, const char *dir, long maxdepth, const char *const *expr,
                 struct cu_walk *w)
{
	char full[CGTP_PROJECT_PATH_MAX];
	char depth[24];
	const char *argv[32];
	size_t n = 0;
	int status = 0;
	cgtp_err err;

	memset(w, 0, sizeof *w);
	cgtp_buf_init(&w->raw);
	if (!cu_dir(c->cu, dir, w->dir, sizeof w->dir) || !cu_full(c->cu, w->dir, full, sizeof full))
		return CGTP_ERR_NOT_FOUND;
	snprintf(depth, sizeof depth, "%ld", maxdepth);
	argv[n++] = "/usr/bin/find";
	argv[n++] = "-P";
	argv[n++] = "--";
	argv[n++] = full;
	argv[n++] = "-mindepth";
	argv[n++] = "1";
	argv[n++] = "-maxdepth";
	argv[n++] = depth;
	argv[n++] = "(";
	argv[n++] = "-name";
	argv[n++] = ".git";
	argv[n++] = "-prune";
	argv[n++] = ")";
	argv[n++] = "-o";
	while (expr && *expr && n < 29)
		argv[n++] = *expr++;
	argv[n++] = "-printf";
	argv[n++] = "%y\\t%s\\t%TY-%Tm-%Td %TH:%TM\\t%P\\0";
	argv[n] = NULL;
	err = cu_run(c, CU_FIND, argv, &w->raw, CU_WALK_LIMIT, &status, &w->truncated);
	/* find reports 1 for a directory it may not enter; the rest is good. */
	if (err == CGTP_OK && status > 1 && !w->truncated)
		err = CGTP_ERR_IO;
	if (err == CGTP_OK)
		err = parse(w);
	return err;
}

void cu_walk_free(struct cu_walk *w)
{
	cgtp_buf_free(&w->raw);
	free(w->entries);
	w->entries = NULL;
}

int cu_entry_name(const struct cu_walk *w, const struct cu_entry *e, char *out, size_t cap)
{
	char probe[CGTP_PROJECT_PATH_MAX];
	int n = snprintf(out, cap, "%s%s%s", w->dir, *w->dir ? "/" : "", e->path);

	if (n <= 0 || (size_t)n >= cap || !cgtp_project_name_ok(out))
		return 0;
	if (e->type != 'd')
		return 1;
	if ((size_t)n + 3 > sizeof probe)
		return 0;
	memcpy(probe, out, (size_t)n);
	memcpy(probe + n, "/_", 3);
	return cgtp_project_name_ok(probe);
}

static cgtp_err walk_failed(struct cu_call *c, cgtp_err err, const char *dir)
{
	if (err == CGTP_ERR_NOT_FOUND)
		return cu_refuse(c, "no such project directory", dir);
	if (err == CGTP_ERR_UNSUPPORTED)
		return cu_refuse(c, "no trusted /usr/bin/find", NULL);
	if (err == CGTP_ERR_IO)
		return cu_refuse(c, "listing failed", dir);
	return err;
}

/* fs_list, fs_tree and fs_find differ in depth, filter and layout. */
static cgtp_err listing(struct cu_call *c, const char *tool)
{
	const char *dir = cu_string(c->in, "path");
	const char *glob = cu_string(c->in, "name");
	const char *type = cu_string(c->in, "type");
	int list = strcmp(tool, "fs_list") == 0;
	int tree = strcmp(tool, "fs_tree") == 0;
	long depth = list ? 1 : cu_number(c->in, "depth", tree ? 3 : 32, 1, 32);
	long age = cu_number(c->in, "newer_minutes", 0, 0, 10000000);
	const char *expr[12];
	char minutes[32];
	struct cu_walk w;
	size_t i;
	size_t n = 0;
	int cut = 0;
	cgtp_err err;

	if (!list && !tree) {
		if (glob && *glob) {
			expr[n++] = "-name";
			expr[n++] = glob;
		}
		if (type && *type) {
			if (strcmp(type, "f") != 0 && strcmp(type, "d") != 0)
				return cu_refuse(c, "type must be f or d", NULL);
			expr[n++] = "-type";
			expr[n++] = type;
		}
		if (age) {
			snprintf(minutes, sizeof minutes, "-%ld", age);
			expr[n++] = "-mmin";
			expr[n++] = minutes;
		}
	}
	expr[n] = NULL;
	err = cu_walk(c, dir, depth, expr, &w);
	if (err != CGTP_OK) {
		cu_walk_free(&w);
		return walk_failed(c, err, dir);
	}
	for (i = 0; err == CGTP_OK && i < w.count; i++) {
		const struct cu_entry *e = &w.entries[i];
		const char *mark = e->type == 'd' ? "/" : e->type == 'l' ? "@" : "";
		char name[CGTP_PROJECT_PATH_MAX];

		if (!cu_entry_name(&w, e, name, sizeof name))
			continue;
		if (c->out->len >= CU_OUTPUT_LIMIT) {
			cut = 1;
			break;
		}
		if (list) {
			err = cu_printf(c->out, "%c %10llu %s %s%s\n", e->type == 'f' ? '-' : e->type,
			                e->size, e->time, e->path, mark);
		} else if (tree) {
			const char *p = e->path;
			const char *slash;
			int level = 0;

			while ((slash = strchr(p, '/')) != NULL) {
				p = slash + 1;
				level++;
			}
			err = cu_printf(c->out, "%*s%s%s\n", level * 2, "", p, mark);
		} else {
			err = cu_printf(c->out, "%s%s\n", name, mark);
		}
	}
	if (err == CGTP_OK && !c->out->len)
		err = cgtp_buf_append_str(c->out, "(nothing found)");
	else if (err == CGTP_OK && (cut || w.truncated))
		err = cgtp_buf_append_str(c->out, "[cut off; narrow the request]");
	cu_walk_free(&w);
	return err;
}

struct usage {
	const char *name;
	size_t len;
	unsigned long long bytes;
};

static int by_size(const void *a, const void *b)
{
	unsigned long long x = ((const struct usage *)a)->bytes;
	unsigned long long y = ((const struct usage *)b)->bytes;

	return x < y ? 1 : x > y ? -1 : 0;
}

static cgtp_err du(struct cu_call *c)
{
	static const char *const expr[] = { "-type", "f", NULL };
	const char *dir = cu_string(c->in, "path");
	unsigned long long total = 0;
	struct usage *u = NULL;
	struct cu_walk w;
	size_t n = 0;
	size_t i;
	cgtp_err err = cu_walk(c, dir, 64, expr, &w);

	if (err != CGTP_OK) {
		cu_walk_free(&w);
		return walk_failed(c, err, dir);
	}
	u = malloc((w.count + 1) * sizeof *u);
	if (!u) {
		cu_walk_free(&w);
		return CGTP_ERR_NOMEM;
	}
	/* Entries are sorted, so one child's files are neighbours. */
	for (i = 0; i < w.count; i++) {
		const char *p = w.entries[i].path;
		size_t len = strcspn(p, "/");

		len += p[len] == '/';
		if (!n || u[n - 1].len != len || strncmp(u[n - 1].name, p, len) != 0) {
			u[n].name = p;
			u[n].len = len;
			u[n++].bytes = 0;
		}
		u[n - 1].bytes += w.entries[i].size;
		total += w.entries[i].size;
	}
	if (n)
		qsort(u, n, sizeof *u, by_size);
	for (i = 0; err == CGTP_OK && i < n && c->out->len < CU_OUTPUT_LIMIT; i++)
		err = cu_printf(c->out, "%12llu %.*s\n", u[i].bytes, (int)u[i].len, u[i].name);
	if (err == CGTP_OK)
		err = cu_printf(c->out, "%12llu total%s", total,
		                w.truncated ? " (incomplete: too many files)" : "");
	free(u);
	cu_walk_free(&w);
	return err;
}

static cgtp_err stat_paths(struct cu_call *c)
{
	const cgtp_json *paths = cgtp_json_get(c->in, "paths");
	size_t count = cgtp_json_size(paths);
	size_t i;
	cgtp_err err = CGTP_OK;

	if (!count || count > 20)
		return cu_refuse(c, "give 1 to 20 paths", NULL);
	for (i = 0; err == CGTP_OK && i < count; i++) {
		const char *rel = cgtp_json_string(cgtp_json_at(paths, i), NULL);
		char full[CGTP_PROJECT_PATH_MAX];
		char dir[CU_REL_MAX];
		const char *argv[10];
		cgtp_buf out;
		int status = 0;
		int ok;

		ok = rel && (cu_file(c->cu, rel, full, sizeof full) ||
		             (cu_dir(c->cu, rel, dir, sizeof dir) &&
		              cu_full(c->cu, dir, full, sizeof full)));
		if (!ok) {
			err = cu_refuse(c, "no such project file", rel);
			continue;
		}
		argv[0] = "/usr/bin/find";
		argv[1] = "-P";
		argv[2] = "--";
		argv[3] = full;
		argv[4] = "-maxdepth";
		argv[5] = "0";
		argv[6] = "-printf";
		argv[7] = "%y mode %m, %s bytes, links %n, modified %TY-%Tm-%Td %TH:%TM";
		argv[8] = NULL;
		cgtp_buf_init(&out);
		err = cu_run(c, CU_FIND, argv, &out, 4096, &status, NULL);
		if (err == CGTP_OK && status == 0 && out.len)
			err = cu_printf(c->out, "%s: %s\n", rel, out.data);
		else if (err == CGTP_OK || err == CGTP_ERR_UNSUPPORTED)
			err = cu_refuse(c, "cannot be examined", rel);
		cgtp_buf_free(&out);
	}
	return err;
}

static cgtp_err read_lines(struct cu_call *c)
{
	const char *path = cu_string(c->in, "path");
	long from = cu_number(c->in, "from", 1, 1, 1000000000);
	long want = cu_number(c->in, "lines", 200, 1, 2000);
	long tail = cu_number(c->in, "tail", 0, 0, 2000);
	int number = cu_flag(c->in, "number", 1);
	char *data = NULL;
	size_t len = 0;
	size_t pos = 0;
	long total = 0;
	long line = 0;
	long last = 0;
	size_t i;
	cgtp_err err = CGTP_OK;

	if (!cu_load(c, path, &data, &len, &err))
		return err;
	for (i = 0; i < len; i++)
		total += data[i] == '\n' || i + 1 == len;
	if (tail) {
		from = total > tail ? total - tail + 1 : 1;
		want = tail;
	}
	while (err == CGTP_OK && pos < len && line < from - 1 + want &&
	       c->out->len < CU_OUTPUT_LIMIT) {
		const char *s = data + pos;
		const char *nl = memchr(s, '\n', len - pos);
		size_t n = nl ? (size_t)(nl - s) : len - pos;

		pos += n + 1;
		if (++line < from)
			continue;
		if (number)
			err = cu_printf(c->out, "%6ld\t", line);
		if (err == CGTP_OK)
			err = cgtp_buf_append(c->out, s, n < CU_OUTPUT_LIMIT ? n : CU_OUTPUT_LIMIT);
		if (err == CGTP_OK)
			err = cgtp_buf_append_str(c->out, "\n");
		last = line;
	}
	if (err == CGTP_OK) {
		if (!last)
			err = cu_printf(c->out, "(no lines there; the file has %ld)", total);
		else if (from > 1 || last < total)
			err = cu_printf(c->out, "[lines %ld-%ld of %ld]", from, last, total);
	}
	free(data);
	return err;
}

/* Any file of the project, text or not. */
static FILE *open_binary(struct cu_call *c, const char *rel, cgtp_err *err)
{
	char full[CGTP_PROJECT_PATH_MAX];
	FILE *fp = NULL;

	*err = CGTP_OK;
	if (cu_file(c->cu, rel, full, sizeof full))
		fp = fopen(full, "rb");
	if (!fp)
		*err = cu_refuse(c, "no such project file", rel);
	return fp;
}

static cgtp_err hexdump(struct cu_call *c)
{
	long offset = cu_number(c->in, "offset", 0, 0, 2000000000);
	long length = cu_number(c->in, "length", 256, 1, 4096);
	unsigned char row[16];
	long done = 0;
	cgtp_err err;
	FILE *fp = open_binary(c, cu_string(c->in, "path"), &err);

	if (!fp)
		return err;
	if (fseek(fp, offset, SEEK_SET) != 0)
		err = cu_refuse(c, "cannot seek there", NULL);
	while (err == CGTP_OK && !*c->is_error && done < length) {
		size_t want = length - done < 16 ? (size_t)(length - done) : 16;
		size_t n = fread(row, 1, want, fp);
		size_t i;

		if (!n)
			break;
		err = cu_printf(c->out, "%08lx ", offset + done);
		for (i = 0; err == CGTP_OK && i < 16; i++)
			err = i < n ? cu_printf(c->out, " %02x", row[i]) :
			      cgtp_buf_append_str(c->out, "   ");
		if (err == CGTP_OK)
			err = cgtp_buf_append_str(c->out, "  |");
		for (i = 0; err == CGTP_OK && i < n; i++)
			err = cu_printf(c->out, "%c", row[i] >= 0x20 && row[i] < 0x7F ? row[i] : '.');
		if (err == CGTP_OK)
			err = cgtp_buf_append_str(c->out, "|\n");
		done += (long)n;
	}
	if (err == CGTP_OK && !c->out->len)
		err = cgtp_buf_append_str(c->out, "(nothing there)");
	fclose(fp);
	return err;
}

/* SHA-256 as in FIPS 180-4. */
static void sha_block(unsigned long h[8], const unsigned char *p)
{
	static const unsigned long k[64] = {
		0x428a2f98, 0x71374491, 0xb5c0fbcf, 0xe9b5dba5, 0x3956c25b, 0x59f111f1, 0x923f82a4,
		0xab1c5ed5, 0xd807aa98, 0x12835b01, 0x243185be, 0x550c7dc3, 0x72be5d74, 0x80deb1fe,
		0x9bdc06a7, 0xc19bf174, 0xe49b69c1, 0xefbe4786, 0x0fc19dc6, 0x240ca1cc, 0x2de92c6f,
		0x4a7484aa, 0x5cb0a9dc, 0x76f988da, 0x983e5152, 0xa831c66d, 0xb00327c8, 0xbf597fc7,
		0xc6e00bf3, 0xd5a79147, 0x06ca6351, 0x14292967, 0x27b70a85, 0x2e1b2138, 0x4d2c6dfc,
		0x53380d13, 0x650a7354, 0x766a0abb, 0x81c2c92e, 0x92722c85, 0xa2bfe8a1, 0xa81a664b,
		0xc24b8b70, 0xc76c51a3, 0xd192e819, 0xd6990624, 0xf40e3585, 0x106aa070, 0x19a4c116,
		0x1e376c08, 0x2748774c, 0x34b0bcb5, 0x391c0cb3, 0x4ed8aa4a, 0x5b9cca4f, 0x682e6ff3,
		0x748f82ee, 0x78a5636f, 0x84c87814, 0x8cc70208, 0x90befffa, 0xa4506ceb, 0xbef9a3f7,
		0xc67178f2
	};
	unsigned long w[64];
	unsigned long v[8];
	int i;

#define M32(x) ((x) & 0xffffffffUL)
#define ROR(x, n) M32((x) >> (n) | (x) << (32 - (n)))
	for (i = 0; i < 16; i++)
		w[i] = (unsigned long)p[4 * i] << 24 | (unsigned long)p[4 * i + 1] << 16 |
		       (unsigned long)p[4 * i + 2] << 8 | p[4 * i + 3];
	for (i = 16; i < 64; i++)
		w[i] = M32(w[i - 16] + (ROR(w[i - 15], 7) ^ ROR(w[i - 15], 18) ^ w[i - 15] >> 3) +
		           w[i - 7] + (ROR(w[i - 2], 17) ^ ROR(w[i - 2], 19) ^ w[i - 2] >> 10));
	memcpy(v, h, sizeof v);
	for (i = 0; i < 64; i++) {
		unsigned long t1 = M32(v[7] + (ROR(v[4], 6) ^ ROR(v[4], 11) ^ ROR(v[4], 25)) +
		                       ((v[4] & v[5]) ^ (M32(~v[4]) & v[6])) + k[i] + w[i]);
		unsigned long t2 = M32((ROR(v[0], 2) ^ ROR(v[0], 13) ^ ROR(v[0], 22)) +
		                       ((v[0] & v[1]) ^ (v[0] & v[2]) ^ (v[1] & v[2])));

		memmove(v + 1, v, 7 * sizeof v[0]);
		v[4] = M32(v[4] + t1);
		v[0] = M32(t1 + t2);
	}
	for (i = 0; i < 8; i++)
		h[i] = M32(h[i] + v[i]);
#undef ROR
#undef M32
}

/* Zero when the file is too large or cannot be read. */
static int sha256(FILE *fp, char *hex)
{
	unsigned long h[8] = {
		0x6a09e667, 0xbb67ae85, 0x3c6ef372, 0xa54ff53a,
		0x510e527f, 0x9b05688c, 0x1f83d9ab, 0x5be0cd19
	};
	unsigned char block[128];
	unsigned long total = 0;
	unsigned long long bits;
	size_t n;
	size_t end;
	int i;

	while ((n = fread(block, 1, 64, fp)) == 64) {
		sha_block(h, block);
		total += 64;
		if (total > HASH_MAX)
			return 0;
	}
	if (ferror(fp))
		return 0;
	bits = (unsigned long long)(total + n) * 8;
	end = n < 56 ? 64 : 128;
	memset(block + n, 0, end - n);
	block[n] = 0x80;
	for (i = 0; i < 8; i++)
		block[end - 1 - (size_t)i] = (unsigned char)(bits >> (8 * i));
	sha_block(h, block);
	if (end == 128)
		sha_block(h, block + 64);
	for (i = 0; i < 8; i++)
		snprintf(hex + 8 * i, 9, "%08lx", h[i]);
	return 1;
}

static cgtp_err hash_paths(struct cu_call *c)
{
	const cgtp_json *paths = cgtp_json_get(c->in, "paths");
	size_t count = cgtp_json_size(paths);
	size_t i;
	cgtp_err err = CGTP_OK;

	if (!count || count > 20)
		return cu_refuse(c, "give 1 to 20 paths", NULL);
	for (i = 0; err == CGTP_OK && i < count; i++) {
		const char *rel = cgtp_json_string(cgtp_json_at(paths, i), NULL);
		char hex[65];
		FILE *fp = open_binary(c, rel, &err);

		if (!fp)
			continue;
		if (sha256(fp, hex))
			err = cu_printf(c->out, "%s  %s\n", hex, rel);
		else
			err = cu_refuse(c, "cannot be read (at most 64 MiB)", rel);
		fclose(fp);
		if (err == CGTP_OK && c->cancelled && c->cancelled(c->cancel_data))
			err = CGTP_ERR_CANCELLED;
	}
	return err;
}

cgtp_err cu_files_tool(struct cu_call *c, const char *name, int *handled)
{
	*handled = 1;
	if (strcmp(name, "fs_list") == 0 || strcmp(name, "fs_tree") == 0 ||
	    strcmp(name, "fs_find") == 0)
		return listing(c, name);
	if (strcmp(name, "fs_du") == 0)
		return du(c);
	if (strcmp(name, "fs_stat") == 0)
		return stat_paths(c);
	if (strcmp(name, "fs_read") == 0)
		return read_lines(c);
	if (strcmp(name, "fs_hexdump") == 0)
		return hexdump(c);
	if (strcmp(name, "fs_hash") == 0)
		return hash_paths(c);
	*handled = 0;
	return CGTP_OK;
}
