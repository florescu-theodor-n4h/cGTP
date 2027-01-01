/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2026 cGTP contributors
 */
#include "debug.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* Credentials belong to api_key; framing belongs to the transport. */
static const char *const refused_headers[] = {
	"x-api-key", "authorization", "proxy-authorization", "cookie", "host",
	"content-length", "transfer-encoding"
};

/*
 * These would change the conversation or the policy prompt, offer server side
 * tools outside the closed set, bypass the model lock or break streaming.
 */
static const char *const refused_fields[] = {
	"model", "messages", "system", "stream", "tools", "functions", "mcp_servers",
	"container", "web_search_options"
};

static int same(const char *a, const char *b)
{
	while (*a && tolower((unsigned char)*a) == tolower((unsigned char)*b)) {
		a++;
		b++;
	}
	return !*a && !*b;
}

static int listed(const char *const *list, size_t n, const char *name)
{
	size_t i;

	for (i = 0; i < n; i++) {
		if (same(list[i], name))
			return 1;
	}
	return 0;
}

static cgtp_err refuse(char *why, size_t cap, const char *reason)
{
	if (why && cap)
		snprintf(why, cap, "%s", reason);
	return CGTP_ERR_INVALID;
}

static cgtp_err check(int body, const char *name, const char *value, char *why, size_t cap)
{
	const char *p;

	if (!*name || strlen(name) >= CGTP_OVERRIDE_NAME)
		return refuse(why, cap, "the name is empty or too long");
	for (p = name; *p; p++) {
		if (!isalnum((unsigned char)*p) && *p != '-' && *p != '_')
			return refuse(why, cap, "names use letters, digits, - and _");
	}
	if (body ? listed(refused_fields, sizeof refused_fields / sizeof refused_fields[0], name) :
	           listed(refused_headers, sizeof refused_headers / sizeof refused_headers[0], name))
		return refuse(why, cap, body ? "that field cannot be overridden" :
		                               "that header cannot be overridden");
	if (strlen(value) >= CGTP_OVERRIDE_VALUE)
		return refuse(why, cap, "the value is too long");
	for (p = value; *p; p++) {
		if ((unsigned char)*p < 0x20 || *p == 0x7F)
			return refuse(why, cap, "the value must be one line of printable text");
	}
	if (body && *value) {
		cgtp_json *json = NULL;

		if (cgtp_json_parse(value, strlen(value), &json) != CGTP_OK)
			return refuse(why, cap, "the value must be JSON, e.g. 0.5, true or \"text\"");
		cgtp_json_free(json);
	}
	return CGTP_OK;
}

static size_t find(const cgtp_overrides *o, int body, const char *name)
{
	size_t i;

	for (i = 0; i < o->count; i++) {
		if (o->item[i].body == body &&
		    (body ? strcmp(o->item[i].name, name) == 0 : same(o->item[i].name, name)))
			break;
	}
	return i;
}

cgtp_err cgtp_override_set(cgtp_overrides *o, int body, const char *name, const char *value,
                           char *why, size_t cap)
{
	cgtp_override *item;
	cgtp_err err;
	size_t i;

	if (!value)
		value = "";
	err = check(body, name, value, why, cap);
	if (err != CGTP_OK)
		return err;
	i = find(o, body, name);
	if (!*value) {
		if (i < o->count) {
			memmove(&o->item[i], &o->item[i + 1], (o->count - i - 1) * sizeof o->item[0]);
			o->count--;
		}
		return CGTP_OK;
	}
	if (i == CGTP_OVERRIDE_MAX)
		return refuse(why, cap, "too many overrides");
	item = &o->item[i];
	item->body = body;
	snprintf(item->name, sizeof item->name, "%s", name);
	if (!body) {
		char *p;

		for (p = item->name; *p; p++)
			*p = (char)tolower((unsigned char)*p);
	}
	snprintf(item->value, sizeof item->value, "%s", value);
	if (i == o->count)
		o->count++;
	return CGTP_OK;
}

const char *cgtp_override_get(const cgtp_overrides *o, int body, const char *name)
{
	size_t i = o ? find(o, body, name) : 0;

	return o && i < o->count ? o->item[i].value : NULL;
}

void cgtp_override_headers(const cgtp_overrides *o, const char *const *builtin, const char **out,
                           char lines[][CGTP_HEADER_LINE])
{
	size_t n = 0;
	size_t used = 0;
	size_t i;

	for (; *builtin; builtin++) {
		char name[CGTP_OVERRIDE_NAME];
		size_t len = strcspn(*builtin, ":");

		snprintf(name, sizeof name, "%.*s", (int)(len < sizeof name ? len : sizeof name - 1),
		         *builtin);
		if (!cgtp_override_get(o, 0, name))
			out[n++] = *builtin;
	}
	for (i = 0; o && i < o->count; i++) {
		if (o->item[i].body)
			continue;
		snprintf(lines[used], CGTP_HEADER_LINE, "%s: %s", o->item[i].name, o->item[i].value);
		out[n++] = lines[used++];
	}
	out[n] = NULL;
}

cgtp_err cgtp_override_body(const cgtp_overrides *o, cgtp_buf *body)
{
	cgtp_err err = CGTP_OK;
	size_t i;

	for (i = 0; err == CGTP_OK && o && i < o->count; i++) {
		const cgtp_override *item = &o->item[i];

		if (!item->body)
			continue;
		if (body->len < 3 || body->data[body->len - 1] != '}')
			return CGTP_ERR_INVALID;
		body->data[--body->len] = '\0';
		err = cgtp_buf_append_str(body, ",");
		if (err == CGTP_OK)
			err = cgtp_json_write_string(body, item->name, strlen(item->name));
		if (err == CGTP_OK)
			err = cgtp_buf_append_str(body, ":");
		if (err == CGTP_OK)
			err = cgtp_buf_append_str(body, item->value);
		if (err == CGTP_OK)
			err = cgtp_buf_append_str(body, "}");
	}
	return err;
}

static int secret_header(const char *line, size_t len)
{
	static const char *const names[] = { "x-api-key", "authorization", "proxy-authorization",
	                                     "cookie", "set-cookie" };
	char name[32];
	size_t n = 0;

	while (n < len && n < sizeof name - 1 && line[n] != ':') {
		name[n] = line[n];
		n++;
	}
	name[n] = '\0';
	return listed(names, sizeof names / sizeof names[0], name);
}

static cgtp_err header_line(cgtp_buf *out, const char *line, size_t len)
{
	cgtp_err err;

	if (secret_header(line, len)) {
		err = cgtp_buf_append(out, line, strcspn(line, ":"));
		return err == CGTP_OK ? cgtp_buf_append_str(out, ": [redacted]\n") : err;
	}
	err = cgtp_buf_append(out, line, len);
	return err == CGTP_OK ? cgtp_buf_append_str(out, "\n") : err;
}

static cgtp_err shown_body(cgtp_buf *out, const char *body, size_t len)
{
	size_t n = len < CGTP_DEBUG_BODY_SHOWN ? len : CGTP_DEBUG_BODY_SHOWN;
	cgtp_err err;

	while (n > 0 && n < len && ((unsigned char)body[n] & 0xC0) == 0x80)
		n--;
	err = cgtp_buf_append_str(out, "\n");
	if (err == CGTP_OK)
		err = cgtp_buf_append(out, body, n);
	if (err == CGTP_OK)
		err = cgtp_buf_append_str(out, n < len ? "\n[cut]\n" : "\n");
	return err;
}

cgtp_err cgtp_debug_request(cgtp_buf *out, const char *url, const char *const *headers,
                            const char *body, size_t len)
{
	cgtp_err err = cgtp_buf_append_str(out, "POST ");

	if (err == CGTP_OK)
		err = cgtp_buf_append_str(out, url);
	if (err == CGTP_OK)
		err = cgtp_buf_append_str(out, "\n");
	for (; err == CGTP_OK && *headers; headers++)
		err = header_line(out, *headers, strlen(*headers));
	if (err == CGTP_OK)
		err = shown_body(out, body, len);
	return err;
}

cgtp_err cgtp_debug_response(cgtp_buf *out, long status, const char *headers, const char *body,
                             size_t len)
{
	char line[48];
	cgtp_err err;

	snprintf(line, sizeof line, "\nResponse: HTTP %ld\n", status);
	err = cgtp_buf_append_str(out, line);
	while (err == CGTP_OK && headers && *headers) {
		size_t n = strcspn(headers, "\r\n");

		if (n > 0 && strncmp(headers, "HTTP/", 5) != 0)
			err = header_line(out, headers, n);
		headers += n + strspn(headers + n, "\r\n");
	}
	if (err == CGTP_OK && body && len)
		err = shown_body(out, body, len);
	return err;
}

int cgtp_debug_suggest(const char *message, const cgtp_overrides *o, char *command, size_t cap)
{
	const char *p;
	size_t i;

	if (!message)
		return 0;
	for (i = 0; o && i < o->count; i++) {
		if (strstr(message, o->item[i].name)) {
			snprintf(command, cap, "unset %s %s", o->item[i].body ? "body" : "header",
			         o->item[i].name);
			return 1;
		}
	}
	/* "max_tokens: 100000 > 64000, which is the maximum allowed ..." */
	p = strstr(message, "max_tokens: ");
	if (p) {
		char *end;
		long asked = strtol(p + 12, &end, 10);
		long limit = strncmp(end, " > ", 3) == 0 ? strtol(end + 3, NULL, 10) : 0;

		if (limit > 0 && asked > limit) {
			snprintf(command, cap, "body max_tokens %ld", limit);
			return 1;
		}
	}
	return 0;
}

cgtp_err cgtp_debug_config_line(cgtp_buf *out, int body, const char *name, const char *value)
{
	cgtp_err err = cgtp_buf_append_str(out, body ? "debug.body." : "debug.header.");

	if (err == CGTP_OK)
		err = cgtp_buf_append_str(out, name);
	if (err == CGTP_OK)
		err = cgtp_buf_append_str(out, "=\"");
	for (; err == CGTP_OK && *value; value++) {
		if (*value == '"' || *value == '\\')
			err = cgtp_buf_append_str(out, "\\");
		if (err == CGTP_OK)
			err = cgtp_buf_append(out, value, 1);
	}
	if (err == CGTP_OK)
		err = cgtp_buf_append_str(out, "\"\n");
	return err;
}
