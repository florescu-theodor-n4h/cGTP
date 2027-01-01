/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2026 cGTP contributors
 *
 * Storage tests: persistence, ordering, transactional rollback and
 * schema validation, against a real SQLite database file.
 */
#include <sqlite3.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "storage.h"

#define DB_PATH "cgtp-test-storage.db"

static int failures;

#define CHECK(cond) \
	do { \
		if (!(cond)) { \
			fprintf(stderr, "%s:%d: check failed: %s\n", __FILE__, __LINE__, #cond); \
			failures++; \
		} \
	} while (0)

static cgtp_message *msg(cgtp_role role, const char *text, time_t ts)
{
	return cgtp_message_new(role, text, strlen(text), ts);
}

static long count_rows(const char *sql)
{
	sqlite3 *db = NULL;
	sqlite3_stmt *stmt = NULL;
	long n = -1;

	if (sqlite3_open_v2(DB_PATH, &db, SQLITE_OPEN_READONLY, NULL) == SQLITE_OK &&
	    sqlite3_prepare_v2(db, sql, -1, &stmt, NULL) == SQLITE_OK && sqlite3_step(stmt) == SQLITE_ROW)
		n = (long)sqlite3_column_int64(stmt, 0);
	sqlite3_finalize(stmt);
	sqlite3_close(db);
	return n;
}

static void raw_exec(const char *sql)
{
	sqlite3 *db = NULL;

	if (sqlite3_open(DB_PATH, &db) == SQLITE_OK)
		CHECK(sqlite3_exec(db, sql, NULL, NULL, NULL) == SQLITE_OK);
	sqlite3_close(db);
}

static void test_roundtrip_and_order(cgtp_storage *st)
{
	cgtp_conversation *conv = cgtp_conversation_new("model-a");
	cgtp_conversation *back = NULL;
	cgtp_conv_summary *list = NULL;
	size_t count = 0;

	CHECK(conv != NULL);
	cgtp_conversation_set_title(conv, "First chat");
	cgtp_conversation_add(conv, msg(CGTP_ROLE_USER, "hello \xE2\x82\xAC\nsecond line", 1000));
	cgtp_conversation_add(conv, msg(CGTP_ROLE_ASSISTANT, "hi there", 1001));
	CHECK(cgtp_storage_save(st, conv) == CGTP_OK);
	CHECK(conv->id > 0 && conv->messages[0]->id > 0 && conv->messages[1]->id > conv->messages[0]->id);

	cgtp_conversation_add(conv, msg(CGTP_ROLE_USER, "follow up", 1002));
	CHECK(cgtp_storage_save(st, conv) == CGTP_OK);
	cgtp_conversation_add(conv, msg(CGTP_ROLE_ASSISTANT, "answer", 1003));
	CHECK(cgtp_storage_save(st, conv) == CGTP_OK);
	CHECK(cgtp_storage_save(st, conv) == CGTP_OK); /* idempotent */

	CHECK(cgtp_storage_load(st, conv->id, &back) == CGTP_OK);
	CHECK(back && back->count == 4 && strcmp(back->title, "First chat") == 0);
	CHECK(back && strcmp(back->model, "model-a") == 0);
	CHECK(back && strcmp(back->messages[0]->text, "hello \xE2\x82\xAC\nsecond line") == 0);
	CHECK(back && back->messages[0]->role == CGTP_ROLE_USER && back->messages[0]->timestamp == 1000);
	CHECK(back && strcmp(back->messages[2]->text, "follow up") == 0);
	CHECK(back && strcmp(back->messages[3]->text, "answer") == 0);
	CHECK(back && back->messages[3]->role == CGTP_ROLE_ASSISTANT);

	CHECK(cgtp_storage_list(st, &list, &count) == CGTP_OK);
	CHECK(count == 1 && list[0].messages == 4 && strcmp(list[0].title, "First chat") == 0);
	cgtp_storage_free_list(list, count);

	cgtp_conversation_free(back);
	cgtp_conversation_free(conv);
}

static void test_rollback(cgtp_storage *st)
{
	cgtp_conversation *conv = NULL;
	cgtp_conversation *back = NULL;
	cgtp_conversation *fresh;
	cgtp_conv_summary *list = NULL;
	size_t count = 0;
	cgtp_message *ok;
	cgtp_message *bad;

	raw_exec("CREATE TRIGGER reject_fail BEFORE INSERT ON messages WHEN NEW.content = 'FAIL' "
	         "BEGIN SELECT RAISE(ABORT, 'rejected by trigger'); END;");

	CHECK(cgtp_storage_list(st, &list, &count) == CGTP_OK && count == 1);
	CHECK(cgtp_storage_load(st, list[0].id, &conv) == CGTP_OK);
	cgtp_storage_free_list(list, count);

	CHECK(cgtp_conversation_set_title(conv, "Changed title") == CGTP_OK);
	ok = msg(CGTP_ROLE_USER, "this one is fine", 2000);
	bad = msg(CGTP_ROLE_ASSISTANT, "FAIL", 2001);
	cgtp_conversation_add(conv, ok);
	cgtp_conversation_add(conv, bad);
	CHECK(cgtp_storage_save(st, conv) == CGTP_ERR_STORAGE);
	CHECK(strstr(cgtp_storage_errmsg(st), "rejected") != NULL);
	CHECK(ok->id == 0 && bad->id == 0);

	CHECK(cgtp_storage_load(st, conv->id, &back) == CGTP_OK);
	CHECK(back && back->count == 4);
	CHECK(back && strcmp(back->title, "First chat") == 0); /* metadata rolled back too */
	cgtp_conversation_free(back);

	/* Removing the offender lets the retained message be saved. */
	cgtp_message_free(conv->messages[--conv->count]);
	CHECK(cgtp_storage_save(st, conv) == CGTP_OK);
	CHECK(ok->id > 0);
	CHECK(cgtp_storage_load(st, conv->id, &back) == CGTP_OK);
	CHECK(back && back->count == 5 && strcmp(back->title, "Changed title") == 0);
	cgtp_conversation_free(back);
	cgtp_conversation_free(conv);

	/* A brand new conversation whose message fails leaves no orphan row. */
	fresh = cgtp_conversation_new("m");
	cgtp_conversation_add(fresh, msg(CGTP_ROLE_USER, "FAIL", 3000));
	CHECK(cgtp_storage_save(st, fresh) == CGTP_ERR_STORAGE);
	CHECK(fresh->id == 0 && fresh->messages[0]->id == 0);
	CHECK(count_rows("SELECT COUNT(*) FROM conversations") == 1);
	cgtp_conversation_free(fresh);
}

static void test_validation(cgtp_storage *st)
{
	cgtp_conversation *conv = cgtp_conversation_new("m");
	cgtp_message *saved = msg(CGTP_ROLE_USER, "x", 1);

	saved->id = 99;
	cgtp_conversation_add(conv, msg(CGTP_ROLE_USER, "unsaved first", 1));
	cgtp_conversation_add(conv, saved);
	CHECK(cgtp_storage_save(st, conv) == CGTP_ERR_INVALID);
	cgtp_conversation_free(conv);

	conv = cgtp_conversation_new("m");
	conv->id = 12345;
	cgtp_conversation_add(conv, msg(CGTP_ROLE_USER, "orphan", 1));
	CHECK(cgtp_storage_save(st, conv) == CGTP_ERR_NOT_FOUND);
	CHECK(conv->messages[0]->id == 0);
	cgtp_conversation_free(conv);

	{
		cgtp_conversation *missing = NULL;

		CHECK(cgtp_storage_load(st, 424242, &missing) == CGTP_ERR_NOT_FOUND);
		CHECK(missing == NULL);
	}
}

static void test_persistence_clear_delete(void)
{
	cgtp_storage *st = NULL;
	cgtp_conv_summary *list = NULL;
	cgtp_conversation *conv = NULL;
	size_t count = 0;
	char err[256];

	CHECK(cgtp_storage_open(DB_PATH, &st, err, sizeof err) == CGTP_OK);
	CHECK(cgtp_storage_list(st, &list, &count) == CGTP_OK);
	CHECK(count == 1 && list[0].messages == 5);

	CHECK(cgtp_storage_clear_messages(st, list[0].id, 5000) == CGTP_OK);
	CHECK(count_rows("SELECT COUNT(*) FROM messages") == 0);
	CHECK(cgtp_storage_load(st, list[0].id, &conv) == CGTP_OK && conv->count == 0);
	cgtp_conversation_free(conv);

	CHECK(cgtp_storage_delete(st, list[0].id) == CGTP_OK);
	cgtp_storage_free_list(list, count);
	CHECK(count_rows("SELECT COUNT(*) FROM conversations") == 0);
	cgtp_storage_close(st);
}

static void test_newer_schema_rejected(void)
{
	cgtp_storage *st = NULL;
	char err[256];

	raw_exec("PRAGMA user_version = 99");
	CHECK(cgtp_storage_open(DB_PATH, &st, err, sizeof err) == CGTP_ERR_STORAGE);
	CHECK(st == NULL && strstr(err, "newer version") != NULL);
	raw_exec("PRAGMA user_version = 4");
}

static void test_summary(void)
{
	cgtp_storage *st = NULL;
	cgtp_conversation *conv = cgtp_conversation_new("m");
	cgtp_conversation *back = NULL;
	char err[256];

	CHECK(cgtp_storage_open(DB_PATH, &st, err, sizeof err) == CGTP_OK);
	if (!st)
		return;
	cgtp_conversation_add(conv, msg(CGTP_ROLE_USER, "a", 1));
	cgtp_conversation_add(conv, msg(CGTP_ROLE_ASSISTANT, "b", 2));
	cgtp_conversation_add(conv, msg(CGTP_ROLE_USER, "c", 3));
	CHECK(cgtp_conversation_set_summary(conv, "a then b", 2) == CGTP_OK);
	CHECK(cgtp_storage_save(st, conv) == CGTP_OK);
	CHECK(cgtp_storage_load(st, conv->id, &back) == CGTP_OK);
	CHECK(back && back->summary_upto == 2 && strcmp(back->summary, "a then b") == 0);
	cgtp_conversation_free(back);

	/* Deleting a summarised message moves the boundary with it. */
	CHECK(cgtp_storage_edit_message(st, conv->id, conv->messages[0]->id, NULL, 0, 4) == CGTP_OK);
	cgtp_conversation_remove(conv, 0);
	CHECK(conv->summary_upto == 1);
	CHECK(cgtp_storage_load(st, conv->id, &back) == CGTP_OK);
	CHECK(back && back->count == 2 && back->summary_upto == 1);
	cgtp_conversation_free(back);
	cgtp_conversation_free(conv);
	cgtp_storage_close(st);
}

static void test_settings(void)
{
	cgtp_storage *st = NULL;
	cgtp_conversation *conv = cgtp_conversation_new("m");
	char *value = NULL;
	char err[256];

	CHECK(cgtp_storage_open(DB_PATH, &st, err, sizeof err) == CGTP_OK);
	if (!st)
		return;
	CHECK(cgtp_storage_get_setting(st, "ui.sidebar", &value) == CGTP_ERR_NOT_FOUND && !value);
	CHECK(cgtp_storage_set_setting(st, "ui.sidebar", "1") == CGTP_OK);
	CHECK(cgtp_storage_set_setting(st, "ui.sidebar", "0") == CGTP_OK);
	CHECK(cgtp_storage_get_setting(st, "ui.sidebar", &value) == CGTP_OK && strcmp(value, "0") == 0);
	free(value);
	CHECK(cgtp_storage_save(st, conv) == CGTP_OK);
	{
		char key[48];

		snprintf(key, sizeof key, "scroll.%lld", (long long)conv->id);
		CHECK(cgtp_storage_set_setting(st, key, "42") == CGTP_OK);
		CHECK(cgtp_storage_delete(st, conv->id) == CGTP_OK);
		CHECK(cgtp_storage_get_setting(st, key, &value) == CGTP_ERR_NOT_FOUND);
	}
	cgtp_conversation_free(conv);
	cgtp_storage_close(st);
}

static void test_migration_draft_and_edit(void)
{
	cgtp_storage *st = NULL;
	cgtp_conversation *conv;
	cgtp_conversation *back = NULL;
	char err[256];

	remove(DB_PATH);
	raw_exec("CREATE TABLE conversations (id INTEGER PRIMARY KEY AUTOINCREMENT, title TEXT NOT NULL,"
	         " model TEXT NOT NULL DEFAULT '', created_at INTEGER NOT NULL, updated_at INTEGER NOT NULL);"
	         "CREATE TABLE messages (id INTEGER PRIMARY KEY AUTOINCREMENT, conversation_id INTEGER NOT NULL"
	         " REFERENCES conversations(id) ON DELETE CASCADE, seq INTEGER NOT NULL, role TEXT NOT NULL,"
	         " content TEXT NOT NULL, created_at INTEGER NOT NULL, UNIQUE (conversation_id, seq));"
	         "INSERT INTO conversations VALUES (1, 'old', 'model-old', 1, 1);"
	         "PRAGMA user_version = 1");
	CHECK(cgtp_storage_open(DB_PATH, &st, err, sizeof err) == CGTP_OK);
	CHECK(cgtp_storage_load(st, 1, &back) == CGTP_OK && strcmp(back->draft, "") == 0);
	cgtp_conversation_free(back);

	/* Two chats keep their own model and half written prompt. */
	conv = cgtp_conversation_new("model-b");
	cgtp_conversation_set_draft(conv, "half written\nprompt");
	CHECK(cgtp_storage_save(st, conv) == CGTP_OK);
	CHECK(cgtp_storage_load(st, conv->id, &back) == CGTP_OK);
	CHECK(back && strcmp(back->model, "model-b") == 0 && !back->title_set);
	CHECK(back && strcmp(back->draft, "half written\nprompt") == 0);
	cgtp_conversation_free(back);
	CHECK(cgtp_storage_load(st, 1, &back) == CGTP_OK && strcmp(back->model, "model-old") == 0);
	cgtp_conversation_free(back);

	cgtp_conversation_add(conv, msg(CGTP_ROLE_USER, "first", 1));
	cgtp_conversation_add(conv, msg(CGTP_ROLE_ASSISTANT, "second", 2));
	CHECK(cgtp_storage_save(st, conv) == CGTP_OK);
	CHECK(cgtp_storage_edit_message(st, conv->id, conv->messages[0]->id, "edited", 6, 3) == CGTP_OK);
	CHECK(cgtp_storage_edit_message(st, conv->id, conv->messages[1]->id, NULL, 0, 4) == CGTP_OK);
	CHECK(cgtp_storage_edit_message(st, 1, conv->messages[0]->id, "x", 1, 5) == CGTP_ERR_NOT_FOUND);
	CHECK(cgtp_storage_load(st, conv->id, &back) == CGTP_OK);
	CHECK(back && back->count == 1 && strcmp(back->messages[0]->text, "edited") == 0);
	cgtp_conversation_free(back);
	cgtp_conversation_free(conv);
	cgtp_storage_close(st);
}

/* Schema 5: pins, usage, pastes and the text actually sent. */
static void test_stage2(void)
{
	cgtp_storage *st = NULL;
	cgtp_conversation *conv = cgtp_conversation_new("m");
	cgtp_conversation *back = NULL;
	cgtp_pin *pins = NULL;
	cgtp_usage_total total;
	char err[256];
	char *text = NULL;
	size_t len = 0;
	size_t n = 0;
	int64_t id = 0;
	cgtp_message *m;
	int i;

	remove(DB_PATH);
	CHECK(cgtp_storage_open(DB_PATH, &st, err, sizeof err) == CGTP_OK);
	if (!st) {
		cgtp_conversation_free(conv);
		return;
	}
	m = msg(CGTP_ROLE_USER, "see @x", 1);
	m->expanded = malloc(16);
	strcpy(m->expanded, "see @x\nbody");
	cgtp_conversation_add(conv, m);
	CHECK(cgtp_storage_save(st, conv) == CGTP_OK);
	CHECK(cgtp_storage_load(st, conv->id, &back) == CGTP_OK && back->messages[0]->expanded &&
	      strcmp(back->messages[0]->expanded, "see @x\nbody") == 0);
	cgtp_conversation_free(back);
	/* An edit is sent as edited. */
	CHECK(cgtp_storage_edit_message(st, conv->id, conv->messages[0]->id, "new", 3, 2) == CGTP_OK);
	CHECK(cgtp_storage_load(st, conv->id, &back) == CGTP_OK && !back->messages[0]->expanded);
	cgtp_conversation_free(back);

	CHECK(cgtp_storage_pin_set(st, conv->id, "b", "two", 0) == CGTP_OK);
	CHECK(cgtp_storage_pin_set(st, 0, "z", "project", 1) == CGTP_OK);
	CHECK(cgtp_storage_pin_set(st, conv->id, "a", "one", 1) == CGTP_OK);
	CHECK(cgtp_storage_pin_set(st, conv->id, "a", "one again", 1) == CGTP_OK);
	CHECK(cgtp_storage_pin_list(st, conv->id, &pins, &n) == CGTP_OK && n == 3);
	CHECK(n == 3 && pins[0].project && strcmp(pins[1].name, "a") == 0 &&
	      strcmp(pins[1].text, "one again") == 0 && !pins[2].by_user);
	cgtp_storage_free_pins(pins, n);
	CHECK(cgtp_storage_pin_remove(st, conv->id, "nope") == CGTP_ERR_NOT_FOUND);
	for (i = 0; i < CGTP_PIN_MAX; i++) {
		char name[16];

		snprintf(name, sizeof name, "p%d", i);
		(void)cgtp_storage_pin_set(st, conv->id, name, "x", 0);
	}
	CHECK(cgtp_storage_pin_set(st, conv->id, "more", "x", 0) == CGTP_ERR_BUSY);

	CHECK(cgtp_storage_usage_add(st, conv->id, 100, "m", 10, 20, 1, 2, 0.5) == CGTP_OK);
	CHECK(cgtp_storage_usage_add(st, 999, 200, "m", 1, 1, 0, 0, 0.25) == CGTP_OK);
	CHECK(cgtp_storage_usage_total(st, -1, 0, &total) == CGTP_OK && total.requests == 2 &&
	      total.cost > 0.74 && total.input == 11);
	CHECK(cgtp_storage_usage_total(st, -1, 150, &total) == CGTP_OK && total.requests == 1);
	CHECK(cgtp_storage_usage_total(st, conv->id, 0, &total) == CGTP_OK && total.output == 20);

	CHECK(cgtp_storage_paste_add(st, "line\nline", 9, &id) == CGTP_OK);
	CHECK(cgtp_storage_paste_get(st, id, &text, &len) == CGTP_OK && len == 9 &&
	      strcmp(text, "line\nline") == 0);
	free(text);
	CHECK(cgtp_storage_paste_get(st, id + 1, &text, &len) == CGTP_ERR_NOT_FOUND);

	/* Deleting a chat keeps its usage for the daily budget. */
	CHECK(cgtp_storage_delete(st, conv->id) == CGTP_OK);
	CHECK(cgtp_storage_pin_list(st, conv->id, &pins, &n) == CGTP_OK && n == 1);
	cgtp_storage_free_pins(pins, n);
	CHECK(cgtp_storage_usage_total(st, -1, 0, &total) == CGTP_OK && total.requests == 2);
	cgtp_conversation_free(conv);
	cgtp_storage_close(st);
}

int main(void)
{
	cgtp_storage *st = NULL;
	char err[256];

	remove(DB_PATH);
	CHECK(cgtp_storage_open(DB_PATH, &st, err, sizeof err) == CGTP_OK);
	if (!st) {
		fprintf(stderr, "open failed: %s\n", err);
		return 1;
	}
	test_roundtrip_and_order(st);
	cgtp_storage_close(st);

	/* Reopen: conversations must survive a restart. */
	CHECK(cgtp_storage_open(DB_PATH, &st, err, sizeof err) == CGTP_OK);
	test_rollback(st);
	test_validation(st);
	cgtp_storage_close(st);

	test_persistence_clear_delete();
	test_newer_schema_rejected();
	test_migration_draft_and_edit();
	test_settings();
	test_summary();
	test_stage2();
	remove(DB_PATH);

	if (failures) {
		fprintf(stderr, "%d check(s) failed\n", failures);
		return 1;
	}
	printf("storage tests passed\n");
	return 0;
}
