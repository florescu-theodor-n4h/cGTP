/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2026 cGTP contributors
 */
#include "expand.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "sandbox.h"

#define MAX_REFERENCES 32
#define PATH_CAP 4096

int cgtp_expand_is_text(const char *data, size_t len)
{
	const unsigned char *s = (const unsigned char *)data;
	size_t i = 0;

	while (i < len) {
		unsigned char c = s[i];
		size_t n = c < 0x80 ? 1 : c >= 0xC2 && c <= 0xDF ? 2 : c >= 0xE0 && c <= 0xEF ? 3 :
		           c >= 0xF0 && c <= 0xF4 ? 4 : 0;
		size_t k;

		if (c == 0 || n == 0 || n > len - i)
			return 0;
		for (k = 1; k < n; k++) {
			if ((s[i + k] & 0xC0) != 0x80)
				return 0;
		}
		i += n;
	}
	return 1;
}

static int has_suffix(const char *s, const char *suffix)
{
	size_t n = strlen(s);
	size_t m = strlen(suffix);

	return n >= m && strcmp(s + n - m, suffix) == 0;
}

int cgtp_expand_is_secret(const char *path)
{
	static const char *const prefixes[] = {
		".env", "id_rsa", "id_dsa", "id_ecdsa", "id_ed25519", ".netrc", ".npmrc", ".pypirc",
		".git-credentials", "credentials", ".cgtp", "htpasswd", ".htpasswd", "shadow"
	};
	static const char *const suffixes[] = {
		".pem", ".key", ".p12", ".pfx", ".keystore", ".jks", ".db", ".sqlite", ".gpg", ".asc"
	};
	static const char *const dirs[] = { ".ssh", ".gnupg", ".aws", ".git", ".kube" };
	const char *p = path;
	const char *name = path;
	size_t i;

	while (*p) {
		size_t n = strcspn(p, "/");

		for (i = 0; p[n] == '/' && i < sizeof dirs / sizeof dirs[0]; i++) {
			if (strlen(dirs[i]) == n && strncmp(p, dirs[i], n) == 0)
				return 1;
		}
		name = p;
		p += n + (p[n] == '/');
	}
	for (i = 0; i < sizeof prefixes / sizeof prefixes[0]; i++) {
		if (strncmp(name, prefixes[i], strlen(prefixes[i])) == 0)
			return 1;
	}
	for (i = 0; i < sizeof suffixes / sizeof suffixes[0]; i++) {
		if (has_suffix(name, suffixes[i]))
			return 1;
	}
	return 0;
}

cgtp_err cgtp_expand_read_file(const char *path, size_t max, char **data, size_t *len)
{
	FILE *fp = fopen(path, "rb");
	char *buf;
	size_t n;
	int failed;

	*data = NULL;
	*len = 0;
	if (!fp)
		return CGTP_ERR_IO;
	buf = malloc(max + 1);
	if (!buf) {
		fclose(fp);
		return CGTP_ERR_NOMEM;
	}
	n = fread(buf, 1, max + 1, fp);
	failed = ferror(fp);
	fclose(fp);
	if (failed || n > max) {
		free(buf);
		return failed ? CGTP_ERR_IO : CGTP_ERR_UNSUPPORTED;
	}
	buf[n] = '\0';
	*data = buf;
	*len = n;
	return CGTP_OK;
}

/* The file below an allowed root that `name` refers to. */
static int resolve(const char *roots, const char *name, char *resolved, size_t cap)
{
	const char *list = roots && *roots ? roots : ".";
	char canonical[PATH_CAP];

	while (*list) {
		char root[PATH_CAP];
		size_t n;

		list += strspn(list, ", ");
		n = strcspn(list, ",");
		if (n > 0 && n < sizeof root) {
			memcpy(root, list, n);
			root[n] = '\0';
			if (cgtp_sandbox_canonical_dir(root, canonical, sizeof canonical) == CGTP_OK &&
			    cgtp_sandbox_file_under(canonical, name, resolved, cap))
				return 1;
		}
		list += n;
	}
	return 0;
}

static int exists(const char *path)
{
	FILE *fp = fopen(path, "rb");

	if (fp)
		fclose(fp);
	return fp != NULL;
}

/* Appends one referenced text; its closing tag cannot occur inside it
 * unnoticed, since the model sees the name and size first. */
static cgtp_err append_block(cgtp_buf *out, const char *kind, const char *name, const char *text,
                             size_t len)
{
	char head[PATH_CAP + 64];
	cgtp_err err;

	snprintf(head, sizeof head, "\n\n<%s name=\"%s\" bytes=\"%zu\">\n", kind, name, len);
	err = cgtp_buf_append_str(out, head);
	if (err == CGTP_OK)
		err = cgtp_buf_append(out, text, len);
	if (err == CGTP_OK && len > 0 && text[len - 1] != '\n')
		err = cgtp_buf_append_str(out, "\n");
	snprintf(head, sizeof head, "</%s>", kind);
	if (err == CGTP_OK)
		err = cgtp_buf_append_str(out, head);
	return err;
}

static cgtp_err say(cgtp_buf *report, const char *name, const char *what)
{
	cgtp_err err = cgtp_buf_append_str(report, report->len ? "\n" : "");

	if (err == CGTP_OK)
		err = cgtp_buf_append_str(report, name);
	if (err == CGTP_OK)
		err = cgtp_buf_append_str(report, what);
	return err;
}

/* One reference; CGTP_ERR_NOT_FOUND means it is ordinary text. */
static cgtp_err include(const cgtp_expand_options *options, const char *ref, cgtp_buf *out,
                        cgtp_buf *report)
{
	const char *name = ref;
	const char *kind = "file";
	char resolved[PATH_CAP];
	char *data = NULL;
	size_t len = 0;
	char what[64];
	cgtp_err err;

	if (strncmp(ref, "paste:", 6) == 0) {
		char *end;
		long long id;

		name = ref + 6;
		kind = "paste";
		id = strtoll(name, &end, 10);
		if (end != name && (strcmp(end, ".txt") == 0 || !*end) && options->paste) {
			err = options->paste(options->userdata, id, &data, &len);
			if (err != CGTP_OK) {
				(void)say(report, ref, ": no such paste");
				return CGTP_ERR_INVALID;
			}
			goto add;
		}
	}
	if (!resolve(options->roots, name, resolved, sizeof resolved)) {
		if (!exists(name) && kind[0] == 'f')
			return CGTP_ERR_NOT_FOUND;
		(void)say(report, name, ": not a file inside the allowed folders (files.roots)");
		return CGTP_ERR_INVALID;
	}
	if (cgtp_expand_is_secret(resolved)) {
		(void)say(report, name, ": looks like a secret, not sent");
		return CGTP_ERR_INVALID;
	}
	err = cgtp_expand_read_file(resolved, CGTP_EXPAND_FILE_MAX, &data, &len);
	if (err != CGTP_OK) {
		(void)say(report, name, err == CGTP_ERR_UNSUPPORTED ? ": larger than 256 KiB" :
		                                                      ": cannot be read");
		return CGTP_ERR_INVALID;
	}

add:
	if (!cgtp_expand_is_text(data, len)) {
		free(data);
		(void)say(report, name, ": not a text file");
		return CGTP_ERR_INVALID;
	}
	err = append_block(out, kind, name, data, len);
	free(data);
	snprintf(what, sizeof what, " (%zu bytes)", len);
	if (err == CGTP_OK)
		err = say(report, name, what);
	return err;
}

static int is_space(char c)
{
	return c == ' ' || c == '\t' || c == '\n' || c == '\r';
}

cgtp_err cgtp_expand(const cgtp_expand_options *options, const char *text, size_t len,
                     cgtp_buf *out, cgtp_buf *report, int *count)
{
	char seen[MAX_REFERENCES][256];
	cgtp_buf blocks;
	cgtp_buf body;
	cgtp_err err = CGTP_OK;
	size_t i;
	int n = 0;

	*count = 0;
	cgtp_buf_init(&blocks);
	cgtp_buf_init(&body);
	for (i = 0; err == CGTP_OK && i < len; i++) {
		char ref[256];
		size_t start;
		size_t end;
		size_t size;
		int k;

		if (text[i] == '\\' && i + 1 < len && text[i + 1] == '@') {
			err = cgtp_buf_append_str(&body, "@");
			i++;
			continue;
		}
		err = cgtp_buf_append(&body, text + i, 1);
		/* Addresses such as a@b.c are not references. */
		if (text[i] != '@' || (i > 0 && !is_space(text[i - 1]) && text[i - 1] != '('))
			continue;
		start = i + 1;
		if (start < len && text[start] == '"') {
			for (end = ++start; end < len && text[end] != '"' && text[end] != '\n'; end++)
				;
			if (end == len || text[end] != '"')
				continue;
		} else {
			for (end = start; end < len && !is_space(text[end]); end++)
				;
			/* Sentence punctuation is not part of the name. */
			while (end > start && strchr(".,;:!?)", text[end - 1]))
				end--;
		}
		size = end - start;
		if (size == 0 || size >= sizeof ref)
			continue;
		memcpy(ref, text + start, size);
		ref[size] = '\0';
		for (k = 0; k < n && strcmp(seen[k], ref) != 0; k++)
			;
		if (k < n)
			continue;
		if (n == MAX_REFERENCES) {
			(void)say(report, ref, ": too many references in one message");
			err = CGTP_ERR_INVALID;
			break;
		}
		err = include(options, ref, &blocks, report);
		if (err == CGTP_ERR_NOT_FOUND) {
			err = CGTP_OK;
			continue;
		}
		strcpy(seen[n++], ref);
		if (err == CGTP_OK && blocks.len > CGTP_EXPAND_TOTAL_MAX) {
			(void)say(report, ref, ": the message would exceed 1 MiB");
			err = CGTP_ERR_INVALID;
		}
	}
	if (err == CGTP_OK && n > 0) {
		err = cgtp_buf_append(out, body.data, body.len);
		if (err == CGTP_OK)
			err = cgtp_buf_append(out, blocks.data, blocks.len);
		*count = n;
	}
	cgtp_buf_free(&blocks);
	cgtp_buf_free(&body);
	return err;
}
