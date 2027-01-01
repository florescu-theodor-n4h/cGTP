/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2026 cGTP contributors
 */
#include "json.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define MAX_DEPTH 64

struct cgtp_json {
	cgtp_json_type type;
	char *str; /* string value */
	size_t str_len;
	double num;
	int boolean;
	char **keys;           /* objects */
	struct cgtp_json **items; /* arrays and objects */
	size_t count, cap;
};

/* ------------------------------------------------------------------ */
/* Buffer                                                             */
/* ------------------------------------------------------------------ */

void cgtp_buf_init(cgtp_buf *buf)
{
	memset(buf, 0, sizeof *buf);
}

void cgtp_buf_free(cgtp_buf *buf)
{
	free(buf->data);
	memset(buf, 0, sizeof *buf);
}

void cgtp_buf_reset(cgtp_buf *buf)
{
	buf->len = 0;
	if (buf->data)
		buf->data[0] = '\0';
}

cgtp_err cgtp_buf_append(cgtp_buf *buf, const char *data, size_t len)
{
	size_t need = buf->len + len + 1;

	if (need < buf->len)
		return CGTP_ERR_NOMEM;
	if (need > buf->cap) {
		size_t ncap = buf->cap ? buf->cap : 256;
		char *nd;

		while (ncap < need)
			ncap *= 2;
		nd = realloc(buf->data, ncap);
		if (!nd)
			return CGTP_ERR_NOMEM;
		buf->data = nd;
		buf->cap = ncap;
	}
	if (len)
		memcpy(buf->data + buf->len, data, len);
	buf->len += len;
	buf->data[buf->len] = '\0';
	return CGTP_OK;
}

cgtp_err cgtp_buf_append_str(cgtp_buf *buf, const char *str)
{
	return cgtp_buf_append(buf, str, strlen(str));
}

char *cgtp_buf_steal(cgtp_buf *buf, size_t *len)
{
	char *data = buf->data;

	if (len)
		*len = buf->len;
	memset(buf, 0, sizeof *buf);
	return data;
}

/* ------------------------------------------------------------------ */
/* Writer                                                             */
/* ------------------------------------------------------------------ */

/* Length of a valid UTF-8 sequence at s, or 0 when malformed. */
static size_t valid_utf8(const unsigned char *s, size_t len)
{
	if (s[0] < 0x80)
		return 1;
	if (s[0] >= 0xC2 && s[0] <= 0xDF)
		return (len >= 2 && (s[1] & 0xC0) == 0x80) ? 2 : 0;
	if (s[0] >= 0xE0 && s[0] <= 0xEF) {
		if (len < 3 || (s[1] & 0xC0) != 0x80 || (s[2] & 0xC0) != 0x80)
			return 0;
		if (s[0] == 0xE0 && s[1] < 0xA0)
			return 0;
		if (s[0] == 0xED && s[1] >= 0xA0)
			return 0;
		return 3;
	}
	if (s[0] >= 0xF0 && s[0] <= 0xF4) {
		if (len < 4 || (s[1] & 0xC0) != 0x80 || (s[2] & 0xC0) != 0x80 || (s[3] & 0xC0) != 0x80)
			return 0;
		if (s[0] == 0xF0 && s[1] < 0x90)
			return 0;
		if (s[0] == 0xF4 && s[1] >= 0x90)
			return 0;
		return 4;
	}
	return 0;
}

cgtp_err cgtp_json_write_string(cgtp_buf *out, const char *text, size_t len)
{
	const unsigned char *s = (const unsigned char *)text;
	size_t i = 0;
	cgtp_err err = cgtp_buf_append(out, "\"", 1);

	while (err == CGTP_OK && i < len) {
		unsigned char c = s[i];
		char esc[8];

		if (c == '"' || c == '\\') {
			esc[0] = '\\';
			esc[1] = (char)c;
			err = cgtp_buf_append(out, esc, 2);
			i++;
		} else if (c == '\n') {
			err = cgtp_buf_append(out, "\\n", 2);
			i++;
		} else if (c == '\r') {
			err = cgtp_buf_append(out, "\\r", 2);
			i++;
		} else if (c == '\t') {
			err = cgtp_buf_append(out, "\\t", 2);
			i++;
		} else if (c < 0x20 || c == 0x7F) {
			snprintf(esc, sizeof esc, "\\u%04x", c);
			err = cgtp_buf_append(out, esc, 6);
			i++;
		} else if (c < 0x80) {
			err = cgtp_buf_append(out, (const char *)&s[i], 1);
			i++;
		} else {
			size_t n = valid_utf8(s + i, len - i);

			if (n == 0) {
				err = cgtp_buf_append(out, "\xEF\xBF\xBD", 3);
				i++;
			} else {
				err = cgtp_buf_append(out, (const char *)&s[i], n);
				i += n;
			}
		}
	}
	if (err == CGTP_OK)
		err = cgtp_buf_append(out, "\"", 1);
	return err;
}

cgtp_err cgtp_json_write(cgtp_buf *out, const cgtp_json *node)
{
	int object;
	char num[40];
	size_t i;
	cgtp_err err;

	if (!node)
		return CGTP_ERR_INVALID;
	switch (node->type) {
	case CGTP_JSON_NULL:
		return cgtp_buf_append_str(out, "null");
	case CGTP_JSON_BOOL:
		return cgtp_buf_append_str(out, node->boolean ? "true" : "false");
	case CGTP_JSON_NUMBER:
		/* Infinity cannot be represented; it only arises from overflow. */
		if (node->num - node->num != 0)
			return cgtp_buf_append_str(out, "null");
		snprintf(num, sizeof num, "%.17g", node->num);
		return cgtp_buf_append_str(out, num);
	case CGTP_JSON_STRING:
		return cgtp_json_write_string(out, node->str, node->str_len);
	case CGTP_JSON_ARRAY:
	case CGTP_JSON_OBJECT:
		break;
	}
	object = node->type == CGTP_JSON_OBJECT;
	err = cgtp_buf_append_str(out, object ? "{" : "[");
	for (i = 0; err == CGTP_OK && i < node->count; i++) {
		if (i > 0)
			err = cgtp_buf_append_str(out, ",");
		if (err == CGTP_OK && object) {
			err = cgtp_json_write_string(out, node->keys[i], strlen(node->keys[i]));
			if (err == CGTP_OK)
				err = cgtp_buf_append_str(out, ":");
		}
		if (err == CGTP_OK)
			err = cgtp_json_write(out, node->items[i]);
	}
	if (err == CGTP_OK)
		err = cgtp_buf_append_str(out, object ? "}" : "]");
	return err;
}

/* ------------------------------------------------------------------ */
/* Reader                                                             */
/* ------------------------------------------------------------------ */

struct parser {
	const char *p;
	const char *end;
};

static cgtp_err parse_value(struct parser *ps, int depth, cgtp_json **out);

static void skip_ws(struct parser *ps)
{
	while (ps->p < ps->end && (*ps->p == ' ' || *ps->p == '\t' || *ps->p == '\n' || *ps->p == '\r'))
		ps->p++;
}

static cgtp_json *node_new(cgtp_json_type type)
{
	cgtp_json *node = calloc(1, sizeof *node);

	if (node)
		node->type = type;
	return node;
}

void cgtp_json_free(cgtp_json *node)
{
	size_t i;

	if (!node)
		return;
	for (i = 0; i < node->count; i++) {
		if (node->keys)
			free(node->keys[i]);
		cgtp_json_free(node->items[i]);
	}
	free(node->keys);
	free(node->items);
	free(node->str);
	free(node);
}

static cgtp_err node_add(cgtp_json *parent, char *key, cgtp_json *child)
{
	if (parent->count == parent->cap) {
		size_t ncap = parent->cap ? parent->cap * 2 : 4;
		cgtp_json **ni = realloc(parent->items, ncap * sizeof *ni);

		if (!ni)
			return CGTP_ERR_NOMEM;
		parent->items = ni;
		if (parent->type == CGTP_JSON_OBJECT) {
			char **nk = realloc(parent->keys, ncap * sizeof *nk);

			if (!nk)
				return CGTP_ERR_NOMEM;
			parent->keys = nk;
		}
		parent->cap = ncap;
	}
	if (parent->type == CGTP_JSON_OBJECT)
		parent->keys[parent->count] = key;
	parent->items[parent->count] = child;
	parent->count++;
	return CGTP_OK;
}

static int hex4(const char *p, unsigned *out)
{
	unsigned v = 0;
	int i;

	for (i = 0; i < 4; i++) {
		char c = p[i];

		v <<= 4;
		if (c >= '0' && c <= '9')
			v |= (unsigned)(c - '0');
		else if (c >= 'a' && c <= 'f')
			v |= (unsigned)(c - 'a' + 10);
		else if (c >= 'A' && c <= 'F')
			v |= (unsigned)(c - 'A' + 10);
		else
			return -1;
	}
	*out = v;
	return 0;
}

static size_t put_utf8(char *out, unsigned cp)
{
	if (cp < 0x80) {
		out[0] = (char)cp;
		return 1;
	}
	if (cp < 0x800) {
		out[0] = (char)(0xC0 | (cp >> 6));
		out[1] = (char)(0x80 | (cp & 0x3F));
		return 2;
	}
	if (cp < 0x10000) {
		out[0] = (char)(0xE0 | (cp >> 12));
		out[1] = (char)(0x80 | ((cp >> 6) & 0x3F));
		out[2] = (char)(0x80 | (cp & 0x3F));
		return 3;
	}
	out[0] = (char)(0xF0 | (cp >> 18));
	out[1] = (char)(0x80 | ((cp >> 12) & 0x3F));
	out[2] = (char)(0x80 | ((cp >> 6) & 0x3F));
	out[3] = (char)(0x80 | (cp & 0x3F));
	return 4;
}

static cgtp_err parse_string(struct parser *ps, char **out, size_t *out_len)
{
	size_t cap = (size_t)(ps->end - ps->p) + 1;
	char *buf = malloc(cap);
	size_t n = 0;

	if (!buf)
		return CGTP_ERR_NOMEM;
	/* ps->p points just past the opening quote. */
	while (ps->p < ps->end) {
		unsigned char c = (unsigned char)*ps->p++;

		if (c == '"') {
			buf[n] = '\0';
			*out = buf;
			*out_len = n;
			return CGTP_OK;
		}
		if (c != '\\') {
			buf[n++] = (char)c;
			continue;
		}
		if (ps->p >= ps->end)
			break;
		c = (unsigned char)*ps->p++;
		switch (c) {
		case '"': buf[n++] = '"'; break;
		case '\\': buf[n++] = '\\'; break;
		case '/': buf[n++] = '/'; break;
		case 'b': buf[n++] = '\b'; break;
		case 'f': buf[n++] = '\f'; break;
		case 'n': buf[n++] = '\n'; break;
		case 'r': buf[n++] = '\r'; break;
		case 't': buf[n++] = '\t'; break;
		case 'u': {
			unsigned cp;
			unsigned low;

			if (ps->end - ps->p < 4 || hex4(ps->p, &cp) != 0)
				goto bad;
			ps->p += 4;
			if (cp >= 0xD800 && cp <= 0xDBFF) {
				if (ps->end - ps->p < 6 || ps->p[0] != '\\' || ps->p[1] != 'u' ||
				    hex4(ps->p + 2, &low) != 0 || low < 0xDC00 || low > 0xDFFF)
					goto bad;
				ps->p += 6;
				cp = 0x10000 + ((cp - 0xD800) << 10) + (low - 0xDC00);
			} else if (cp >= 0xDC00 && cp <= 0xDFFF) {
				goto bad;
			}
			n += put_utf8(buf + n, cp);
			break;
		}
		default:
			goto bad;
		}
	}
bad:
	free(buf);
	return CGTP_ERR_PARSE;
}

static cgtp_err parse_number(struct parser *ps, cgtp_json **out)
{
	const char *start = ps->p;
	char tmp[64];
	size_t n;
	cgtp_json *node;

	if (ps->p < ps->end && *ps->p == '-')
		ps->p++;
	while (ps->p < ps->end && ((*ps->p >= '0' && *ps->p <= '9') || *ps->p == '.' || *ps->p == 'e' ||
	                           *ps->p == 'E' || *ps->p == '+' || *ps->p == '-'))
		ps->p++;
	n = (size_t)(ps->p - start);
	if (n == 0 || n >= sizeof tmp)
		return CGTP_ERR_PARSE;
	memcpy(tmp, start, n);
	tmp[n] = '\0';
	node = node_new(CGTP_JSON_NUMBER);
	if (!node)
		return CGTP_ERR_NOMEM;
	{
		char *endp;

		node->num = strtod(tmp, &endp);
		if (*endp != '\0') {
			cgtp_json_free(node);
			return CGTP_ERR_PARSE;
		}
	}
	*out = node;
	return CGTP_OK;
}

static int literal(struct parser *ps, const char *word)
{
	size_t n = strlen(word);

	if ((size_t)(ps->end - ps->p) >= n && memcmp(ps->p, word, n) == 0) {
		ps->p += n;
		return 1;
	}
	return 0;
}

static cgtp_err parse_value(struct parser *ps, int depth, cgtp_json **out)
{
	cgtp_json *node = NULL;
	cgtp_err err;

	if (depth > MAX_DEPTH)
		return CGTP_ERR_PARSE;
	skip_ws(ps);
	if (ps->p >= ps->end)
		return CGTP_ERR_PARSE;

	switch (*ps->p) {
	case '{': {
		ps->p++;
		node = node_new(CGTP_JSON_OBJECT);
		if (!node)
			return CGTP_ERR_NOMEM;
		skip_ws(ps);
		if (ps->p < ps->end && *ps->p == '}') {
			ps->p++;
			break;
		}
		for (;;) {
			char *key = NULL;
			size_t key_len;
			cgtp_json *child = NULL;

			skip_ws(ps);
			if (ps->p >= ps->end || *ps->p != '"') {
				err = CGTP_ERR_PARSE;
				goto fail;
			}
			ps->p++;
			err = parse_string(ps, &key, &key_len);
			if (err != CGTP_OK)
				goto fail;
			skip_ws(ps);
			if (ps->p >= ps->end || *ps->p != ':') {
				free(key);
				err = CGTP_ERR_PARSE;
				goto fail;
			}
			ps->p++;
			err = parse_value(ps, depth + 1, &child);
			if (err != CGTP_OK) {
				free(key);
				goto fail;
			}
			err = node_add(node, key, child);
			if (err != CGTP_OK) {
				free(key);
				cgtp_json_free(child);
				goto fail;
			}
			skip_ws(ps);
			if (ps->p < ps->end && *ps->p == ',') {
				ps->p++;
				continue;
			}
			if (ps->p < ps->end && *ps->p == '}') {
				ps->p++;
				break;
			}
			err = CGTP_ERR_PARSE;
			goto fail;
		}
		break;
	}
	case '[': {
		ps->p++;
		node = node_new(CGTP_JSON_ARRAY);
		if (!node)
			return CGTP_ERR_NOMEM;
		skip_ws(ps);
		if (ps->p < ps->end && *ps->p == ']') {
			ps->p++;
			break;
		}
		for (;;) {
			cgtp_json *child = NULL;

			err = parse_value(ps, depth + 1, &child);
			if (err != CGTP_OK)
				goto fail;
			err = node_add(node, NULL, child);
			if (err != CGTP_OK) {
				cgtp_json_free(child);
				goto fail;
			}
			skip_ws(ps);
			if (ps->p < ps->end && *ps->p == ',') {
				ps->p++;
				continue;
			}
			if (ps->p < ps->end && *ps->p == ']') {
				ps->p++;
				break;
			}
			err = CGTP_ERR_PARSE;
			goto fail;
		}
		break;
	}
	case '"':
		ps->p++;
		node = node_new(CGTP_JSON_STRING);
		if (!node)
			return CGTP_ERR_NOMEM;
		err = parse_string(ps, &node->str, &node->str_len);
		if (err != CGTP_OK)
			goto fail;
		break;
	case 't':
		if (!literal(ps, "true"))
			return CGTP_ERR_PARSE;
		node = node_new(CGTP_JSON_BOOL);
		if (!node)
			return CGTP_ERR_NOMEM;
		node->boolean = 1;
		break;
	case 'f':
		if (!literal(ps, "false"))
			return CGTP_ERR_PARSE;
		node = node_new(CGTP_JSON_BOOL);
		if (!node)
			return CGTP_ERR_NOMEM;
		break;
	case 'n':
		if (!literal(ps, "null"))
			return CGTP_ERR_PARSE;
		node = node_new(CGTP_JSON_NULL);
		if (!node)
			return CGTP_ERR_NOMEM;
		break;
	default:
		err = parse_number(ps, &node);
		if (err != CGTP_OK)
			return err;
		break;
	}
	*out = node;
	return CGTP_OK;

fail:
	cgtp_json_free(node);
	return err;
}

cgtp_err cgtp_json_parse(const char *text, size_t len, cgtp_json **out)
{
	struct parser ps;
	cgtp_json *root = NULL;
	cgtp_err err;

	if (!text || !out)
		return CGTP_ERR_INVALID;
	*out = NULL;
	ps.p = text;
	ps.end = text + len;
	err = parse_value(&ps, 0, &root);
	if (err != CGTP_OK)
		return err;
	skip_ws(&ps);
	if (ps.p != ps.end) {
		cgtp_json_free(root);
		return CGTP_ERR_PARSE;
	}
	*out = root;
	return CGTP_OK;
}

cgtp_json_type cgtp_json_typeof(const cgtp_json *node)
{
	return node ? node->type : CGTP_JSON_NULL;
}

const cgtp_json *cgtp_json_get(const cgtp_json *node, const char *key)
{
	size_t i;

	if (!node || node->type != CGTP_JSON_OBJECT || !key)
		return NULL;
	for (i = 0; i < node->count; i++) {
		if (strcmp(node->keys[i], key) == 0)
			return node->items[i];
	}
	return NULL;
}

size_t cgtp_json_size(const cgtp_json *node)
{
	if (!node || (node->type != CGTP_JSON_ARRAY && node->type != CGTP_JSON_OBJECT))
		return 0;
	return node->count;
}

const cgtp_json *cgtp_json_at(const cgtp_json *node, size_t index)
{
	if (!node || (node->type != CGTP_JSON_ARRAY && node->type != CGTP_JSON_OBJECT) ||
	    index >= node->count)
		return NULL;
	return node->items[index];
}

const char *cgtp_json_string(const cgtp_json *node, size_t *len)
{
	if (!node || node->type != CGTP_JSON_STRING)
		return NULL;
	if (len)
		*len = node->str_len;
	return node->str;
}

double cgtp_json_number(const cgtp_json *node)
{
	return node && node->type == CGTP_JSON_NUMBER ? node->num : 0.0;
}

int cgtp_json_bool(const cgtp_json *node)
{
	return node && node->type == CGTP_JSON_BOOL ? node->boolean : 0;
}
