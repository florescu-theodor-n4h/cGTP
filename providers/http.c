/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2026 cGTP contributors
 */
#include "http.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <threads.h>

#include <curl/curl.h>

struct cgtp_http {
	mtx_t lock;
	CURLM *active; /* multi handle of the request in flight, for wake-ups */
};

struct transfer {
	CURL *easy;
	cgtp_http_data_fn on_data;
	void *userdata;
	cgtp_http_response *response;
	int aborted;
};

cgtp_err cgtp_http_global_init(void)
{
	return curl_global_init(CURL_GLOBAL_DEFAULT) == CURLE_OK ? CGTP_OK : CGTP_ERR_MODULE;
}

void cgtp_http_global_cleanup(void)
{
	curl_global_cleanup();
}

cgtp_http *cgtp_http_new(void)
{
	cgtp_http *http = calloc(1, sizeof *http);

	if (http && mtx_init(&http->lock, mtx_plain) != thrd_success) {
		free(http);
		return NULL;
	}
	return http;
}

void cgtp_http_free(cgtp_http *http)
{
	if (!http)
		return;
	mtx_destroy(&http->lock);
	free(http);
}

void cgtp_http_wake(cgtp_http *http)
{
	mtx_lock(&http->lock);
	if (http->active)
		curl_multi_wakeup(http->active);
	mtx_unlock(&http->lock);
}

static void set_active(cgtp_http *http, CURLM *multi)
{
	mtx_lock(&http->lock);
	http->active = multi;
	mtx_unlock(&http->lock);
}

static size_t on_write(char *ptr, size_t size, size_t nmemb, void *userdata)
{
	struct transfer *t = userdata;
	size_t n = size * nmemb;

	if (t->response->status == 0)
		curl_easy_getinfo(t->easy, CURLINFO_RESPONSE_CODE, &t->response->status);
	if (t->on_data(t->userdata, t->response->status, ptr, n) != 0) {
		t->aborted = 1;
		return 0;
	}
	return n;
}

static size_t on_header(char *buffer, size_t size, size_t nitems, void *userdata)
{
	static const char name[] = "retry-after:";
	struct transfer *t = userdata;
	size_t n = size * nitems;
	size_t len = sizeof name - 1;
	char value[32];
	char *end;
	long secs;
	size_t i;
	size_t used = strlen(t->response->headers);

	if (n < sizeof t->response->headers - used && !memchr(buffer, '\0', n)) {
		memcpy(t->response->headers + used, buffer, n);
		t->response->headers[used + n] = '\0';
	}
	if (n <= len)
		return n;
	for (i = 0; i < len; i++) {
		if (tolower((unsigned char)buffer[i]) != name[i])
			return n;
	}
	i = n - len < sizeof value - 1 ? n - len : sizeof value - 1;
	memcpy(value, buffer + len, i);
	value[i] = '\0';
	secs = strtol(value, &end, 10);
	if (end != value && secs > 0 && secs < 86400)
		t->response->retry_after = (int)secs;
	return n;
}

#define MAX_LIST (1024u * 1024u)

static int collect(void *userdata, long status, const char *data, size_t len)
{
	cgtp_buf *body = userdata;

	(void)status;
	return body->len + len > MAX_LIST || cgtp_buf_append(body, data, len) != CGTP_OK;
}

/* The ids reach the terminal and the config, so only plain ones pass. */
static int plain_id(const char *id)
{
	static const char allowed[] =
		"abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789-_.:/@";

	return id && *id && strlen(id) < 128 && id[strspn(id, allowed)] == '\0';
}

cgtp_err cgtp_http_list_ids(cgtp_http *http, const char *url, const char *const *headers,
                            cgtp_cancel_fn cancelled, void *cancel_data, cgtp_buf *out)
{
	cgtp_http_response response;
	cgtp_json *root = NULL;
	const cgtp_json *data;
	cgtp_buf body;
	cgtp_err err;
	size_t i;

	cgtp_buf_init(&body);
	err = cgtp_http_post(http, url, headers, NULL, 0, collect, &body, cancelled, cancel_data,
	                     &response);
	if (err == CGTP_OK && response.status >= 400)
		err = response.status == 401 || response.status == 403 ? CGTP_ERR_AUTH : CGTP_ERR_HTTP;
	if (err == CGTP_OK)
		err = cgtp_json_parse(body.data ? body.data : "", body.len, &root);
	data = cgtp_json_get(root, "data");
	if (err == CGTP_OK && cgtp_json_typeof(data) != CGTP_JSON_ARRAY)
		err = CGTP_ERR_PROTOCOL;
	for (i = 0; err == CGTP_OK && i < cgtp_json_size(data); i++) {
		const char *id = cgtp_json_string(cgtp_json_get(cgtp_json_at(data, i), "id"), NULL);

		if (!plain_id(id))
			continue;
		err = cgtp_buf_append_str(out, id);
		if (err == CGTP_OK)
			err = cgtp_buf_append_str(out, "\n");
	}
	cgtp_json_free(root);
	cgtp_buf_free(&body);
	return err;
}

cgtp_err cgtp_http_post(cgtp_http *http, const char *url, const char *const *headers,
                        const char *body, size_t len, cgtp_http_data_fn on_data, void *userdata,
                        cgtp_cancel_fn cancelled, void *cancel_data, cgtp_http_response *response)
{
	char errbuf[CURL_ERROR_SIZE];
	struct curl_slist *list = NULL;
	struct transfer t = { 0 };
	CURL *easy;
	CURLM *multi;
	CURLMcode mc = CURLM_OK;
	CURLcode rc = CURLE_OK;
	CURLMsg *msg;
	cgtp_err err = CGTP_OK;
	int running = 1;
	int found = 0;
	int pending;
	size_t i;

	if (!http || !url || !headers || !on_data || !response)
		return CGTP_ERR_INVALID;
	memset(response, 0, sizeof *response);
	errbuf[0] = '\0';
	easy = curl_easy_init();
	multi = curl_multi_init();
	for (i = 0; headers[i]; i++) {
		struct curl_slist *next = curl_slist_append(list, headers[i]);

		if (!next) {
			err = CGTP_ERR_NOMEM;
			goto out;
		}
		list = next;
	}
	if (!easy || !multi) {
		err = CGTP_ERR_NETWORK;
		snprintf(response->error, sizeof response->error, "Could not initialise the HTTP client");
		goto out;
	}
	t.easy = easy;
	t.on_data = on_data;
	t.userdata = userdata;
	t.response = response;

	curl_easy_setopt(easy, CURLOPT_URL, url);
	if (body) {
		curl_easy_setopt(easy, CURLOPT_POST, 1L);
		curl_easy_setopt(easy, CURLOPT_POSTFIELDS, body);
		curl_easy_setopt(easy, CURLOPT_POSTFIELDSIZE_LARGE, (curl_off_t)len);
	}
	curl_easy_setopt(easy, CURLOPT_HTTPHEADER, list);
	curl_easy_setopt(easy, CURLOPT_WRITEFUNCTION, on_write);
	curl_easy_setopt(easy, CURLOPT_WRITEDATA, &t);
	curl_easy_setopt(easy, CURLOPT_HEADERFUNCTION, on_header);
	curl_easy_setopt(easy, CURLOPT_HEADERDATA, &t);
	curl_easy_setopt(easy, CURLOPT_ERRORBUFFER, errbuf);
	curl_easy_setopt(easy, CURLOPT_NOSIGNAL, 1L);
	curl_easy_setopt(easy, CURLOPT_USERAGENT, "cgtp/0.1");
	curl_easy_setopt(easy, CURLOPT_CONNECTTIMEOUT, 30L);
	curl_easy_setopt(easy, CURLOPT_LOW_SPEED_LIMIT, 1L);
	/* Local models can take minutes before the first token. */
	curl_easy_setopt(easy, CURLOPT_LOW_SPEED_TIME, 300L);
	curl_easy_setopt(easy, CURLOPT_PROTOCOLS_STR, "http,https");
	curl_multi_add_handle(multi, easy);
	set_active(http, multi);

	while (running) {
		mc = curl_multi_perform(multi, &running);
		if (mc != CURLM_OK || t.aborted || (cancelled && cancelled(cancel_data)))
			break;
		if (running) {
			mc = curl_multi_poll(multi, NULL, 0, 100, NULL);
			if (mc != CURLM_OK)
				break;
		}
	}
	while ((msg = curl_multi_info_read(multi, &pending)) != NULL) {
		if (msg->msg == CURLMSG_DONE && msg->easy_handle == easy) {
			rc = msg->data.result;
			found = 1;
		}
	}
	if (response->status == 0)
		curl_easy_getinfo(easy, CURLINFO_RESPONSE_CODE, &response->status);

	if (cancelled && cancelled(cancel_data)) {
		err = CGTP_ERR_CANCELLED;
	} else if (t.aborted) {
		err = CGTP_ERR_PROTOCOL;
	} else if (mc != CURLM_OK || !found || rc != CURLE_OK) {
		err = CGTP_ERR_NETWORK;
		snprintf(response->error, sizeof response->error, "%s",
		         errbuf[0] ? errbuf : rc != CURLE_OK ? curl_easy_strerror(rc) : curl_multi_strerror(mc));
	}
	set_active(http, NULL);
	curl_multi_remove_handle(multi, easy);
out:
	if (easy)
		curl_easy_cleanup(easy);
	if (multi)
		curl_multi_cleanup(multi);
	curl_slist_free_all(list);
	return err;
}
