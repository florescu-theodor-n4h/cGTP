/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2026 cGTP contributors
 */
#include "storage.h"

#include <sqlite3.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

struct cgtp_storage {
	sqlite3 *db;
	char error[256];
};

static const char schema_sql[] =
	"CREATE TABLE IF NOT EXISTS conversations ("
	" id INTEGER PRIMARY KEY AUTOINCREMENT,"
	" title TEXT NOT NULL,"
	" model TEXT NOT NULL DEFAULT '',"
	" created_at INTEGER NOT NULL,"
	" updated_at INTEGER NOT NULL);"
	"CREATE TABLE IF NOT EXISTS messages ("
	" id INTEGER PRIMARY KEY AUTOINCREMENT,"
	" conversation_id INTEGER NOT NULL REFERENCES conversations(id) ON DELETE CASCADE,"
	" seq INTEGER NOT NULL,"
	" role TEXT NOT NULL CHECK (role IN ('user','assistant')),"
	" content TEXT NOT NULL,"
	" created_at INTEGER NOT NULL,"
	" UNIQUE (conversation_id, seq));"
	"CREATE INDEX IF NOT EXISTS idx_conversations_updated ON conversations(updated_at DESC);";

static cgtp_err db_error(cgtp_storage *st, const char *what)
{
	snprintf(st->error, sizeof st->error, "%s: %s", what, sqlite3_errmsg(st->db));
	return CGTP_ERR_STORAGE;
}

const char *cgtp_storage_errmsg(const cgtp_storage *st)
{
	return st && st->error[0] ? st->error : "no error";
}

static cgtp_err exec(cgtp_storage *st, const char *sql)
{
	char *msg = NULL;

	if (sqlite3_exec(st->db, sql, NULL, NULL, &msg) != SQLITE_OK) {
		snprintf(st->error, sizeof st->error, "%s", msg ? msg : sqlite3_errmsg(st->db));
		sqlite3_free(msg);
		return CGTP_ERR_STORAGE;
	}
	return CGTP_OK;
}

static cgtp_err tx_begin(cgtp_storage *st)
{
	return exec(st, "BEGIN IMMEDIATE");
}

static cgtp_err tx_commit(cgtp_storage *st)
{
	cgtp_err err = exec(st, "COMMIT");

	if (err != CGTP_OK)
		sqlite3_exec(st->db, "ROLLBACK", NULL, NULL, NULL);
	return err;
}

static void tx_rollback(cgtp_storage *st)
{
	char saved[sizeof st->error];

	memcpy(saved, st->error, sizeof saved);
	sqlite3_exec(st->db, "ROLLBACK", NULL, NULL, NULL);
	memcpy(st->error, saved, sizeof saved);
}

static cgtp_err migrate(cgtp_storage *st)
{
	sqlite3_stmt *stmt = NULL;
	int version = 0;
	cgtp_err err;

	if (sqlite3_prepare_v2(st->db, "PRAGMA user_version", -1, &stmt, NULL) != SQLITE_OK)
		return db_error(st, "reading schema version");
	if (sqlite3_step(stmt) == SQLITE_ROW)
		version = sqlite3_column_int(stmt, 0);
	sqlite3_finalize(stmt);

	if (version > CGTP_STORAGE_SCHEMA_VERSION) {
		snprintf(st->error, sizeof st->error,
		         "database was created by a newer version of cgtp (schema %d)", version);
		return CGTP_ERR_STORAGE;
	}
	if (version == CGTP_STORAGE_SCHEMA_VERSION)
		return CGTP_OK;

	err = tx_begin(st);
	if (err != CGTP_OK)
		return err;
	err = version < 1 ? exec(st, schema_sql) : CGTP_OK;
	if (err == CGTP_OK && version < 2)
		err = exec(st, "ALTER TABLE conversations ADD COLUMN draft TEXT NOT NULL DEFAULT ''");
	if (err == CGTP_OK && version < 3)
		err = exec(st, "CREATE TABLE IF NOT EXISTS settings (key TEXT PRIMARY KEY, value TEXT NOT NULL)");
	if (err == CGTP_OK && version < 4)
		err = exec(st, "ALTER TABLE conversations ADD COLUMN summary TEXT NOT NULL DEFAULT '';"
		               "ALTER TABLE conversations ADD COLUMN summary_last_id INTEGER NOT NULL DEFAULT 0");
	if (err == CGTP_OK && version < 5)
		err = exec(st,
		           "ALTER TABLE messages ADD COLUMN expanded TEXT;"
		           "CREATE TABLE IF NOT EXISTS pins ("
		           " conversation_id INTEGER NOT NULL,"
		           " name TEXT NOT NULL,"
		           " body TEXT NOT NULL,"
		           " by_user INTEGER NOT NULL,"
		           " PRIMARY KEY (conversation_id, name));"
		           "CREATE TABLE IF NOT EXISTS usage ("
		           " id INTEGER PRIMARY KEY AUTOINCREMENT,"
		           " conversation_id INTEGER NOT NULL,"
		           " created_at INTEGER NOT NULL,"
		           " model TEXT NOT NULL,"
		           " input INTEGER NOT NULL, output INTEGER NOT NULL,"
		           " cache_read INTEGER NOT NULL, cache_write INTEGER NOT NULL,"
		           " cost REAL NOT NULL);"
		           "CREATE INDEX IF NOT EXISTS idx_usage_time ON usage(created_at);"
		           "CREATE TABLE IF NOT EXISTS pastes ("
		           " id INTEGER PRIMARY KEY AUTOINCREMENT,"
		           " body BLOB NOT NULL)");
	if (err == CGTP_OK) {
		char pragma[64];

		snprintf(pragma, sizeof pragma, "PRAGMA user_version = %d", CGTP_STORAGE_SCHEMA_VERSION);
		err = exec(st, pragma);
	}
	if (err != CGTP_OK) {
		tx_rollback(st);
		return err;
	}
	return tx_commit(st);
}

cgtp_err cgtp_storage_open(const char *path, cgtp_storage **out, char *errbuf, size_t errcap)
{
	cgtp_storage *st;
	cgtp_err err;

	if (!path || !out)
		return CGTP_ERR_INVALID;
	*out = NULL;
	if (errbuf && errcap)
		errbuf[0] = '\0';
	st = calloc(1, sizeof *st);
	if (!st)
		return CGTP_ERR_NOMEM;
	if (sqlite3_open_v2(path, &st->db, SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE | SQLITE_OPEN_FULLMUTEX,
	                    NULL) != SQLITE_OK) {
		snprintf(st->error, sizeof st->error, "cannot open database '%s': %s", path,
		         st->db ? sqlite3_errmsg(st->db) : "out of memory");
		err = CGTP_ERR_STORAGE;
		goto fail;
	}
	sqlite3_busy_timeout(st->db, 5000);
	err = exec(st, "PRAGMA foreign_keys = ON");
	if (err == CGTP_OK)
		err = exec(st, "PRAGMA synchronous = FULL");
	if (err == CGTP_OK)
		err = migrate(st);
	if (err != CGTP_OK)
		goto fail;
	*out = st;
	return CGTP_OK;

fail:
	if (errbuf && errcap)
		snprintf(errbuf, errcap, "%s", st->error);
	if (st->db)
		sqlite3_close(st->db);
	free(st);
	return err;
}

void cgtp_storage_close(cgtp_storage *st)
{
	if (!st)
		return;
	sqlite3_close(st->db);
	free(st);
}

/* ------------------------------------------------------------------ */
/* Statements                                                         */
/* ------------------------------------------------------------------ */

static cgtp_err prepare(cgtp_storage *st, const char *sql, sqlite3_stmt **stmt)
{
	if (sqlite3_prepare_v2(st->db, sql, -1, stmt, NULL) != SQLITE_OK)
		return db_error(st, "preparing statement");
	return CGTP_OK;
}

static cgtp_err step_done(cgtp_storage *st, sqlite3_stmt *stmt, const char *what)
{
	int rc = sqlite3_step(stmt);

	if (rc != SQLITE_DONE)
		return db_error(st, what);
	return CGTP_OK;
}

static cgtp_err validate(const cgtp_conversation *conv)
{
	size_t i;
	int seen_unsaved = 0;

	if (!conv || !conv->title || !*conv->title)
		return CGTP_ERR_INVALID;
	for (i = 0; i < conv->count; i++) {
		const cgtp_message *m = conv->messages[i];

		if (!m || !m->text || (m->role != CGTP_ROLE_USER && m->role != CGTP_ROLE_ASSISTANT))
			return CGTP_ERR_INVALID;
		if (m->id == 0)
			seen_unsaved = 1;
		else if (seen_unsaved)
			return CGTP_ERR_INVALID;
	}
	return CGTP_OK;
}

cgtp_err cgtp_storage_save(cgtp_storage *st, cgtp_conversation *conv)
{
	sqlite3_stmt *stmt = NULL;
	int64_t conv_id;
	int64_t next_seq = 1;
	int64_t *new_ids = NULL;
	size_t i;
	cgtp_err err;

	if (!st)
		return CGTP_ERR_INVALID;
	err = validate(conv);
	if (err != CGTP_OK) {
		snprintf(st->error, sizeof st->error, "invalid conversation structure");
		return err;
	}
	new_ids = calloc(conv->count ? conv->count : 1, sizeof *new_ids);
	if (!new_ids)
		return CGTP_ERR_NOMEM;

	err = tx_begin(st);
	if (err != CGTP_OK)
		goto out;

	conv_id = conv->id;
	if (conv_id == 0) {
		err = prepare(st, "INSERT INTO conversations (title, model, created_at, updated_at, draft)"
		                  " VALUES (?,?,?,?,?)", &stmt);
		if (err != CGTP_OK)
			goto rollback;
		sqlite3_bind_text(stmt, 1, conv->title, -1, SQLITE_STATIC);
		sqlite3_bind_text(stmt, 2, conv->model ? conv->model : "", -1, SQLITE_STATIC);
		sqlite3_bind_int64(stmt, 3, (sqlite3_int64)conv->created);
		sqlite3_bind_int64(stmt, 4, (sqlite3_int64)conv->updated);
		sqlite3_bind_text(stmt, 5, conv->draft ? conv->draft : "", -1, SQLITE_STATIC);
		err = step_done(st, stmt, "inserting conversation");
		sqlite3_finalize(stmt);
		stmt = NULL;
		if (err != CGTP_OK)
			goto rollback;
		conv_id = sqlite3_last_insert_rowid(st->db);
	} else {
		err = prepare(st, "UPDATE conversations SET title=?, model=?, updated_at=?, draft=? WHERE id=?",
		              &stmt);
		if (err != CGTP_OK)
			goto rollback;
		sqlite3_bind_text(stmt, 1, conv->title, -1, SQLITE_STATIC);
		sqlite3_bind_text(stmt, 2, conv->model ? conv->model : "", -1, SQLITE_STATIC);
		sqlite3_bind_int64(stmt, 3, (sqlite3_int64)conv->updated);
		sqlite3_bind_text(stmt, 4, conv->draft ? conv->draft : "", -1, SQLITE_STATIC);
		sqlite3_bind_int64(stmt, 5, (sqlite3_int64)conv_id);
		err = step_done(st, stmt, "updating conversation");
		sqlite3_finalize(stmt);
		stmt = NULL;
		if (err == CGTP_OK && sqlite3_changes(st->db) != 1) {
			snprintf(st->error, sizeof st->error, "conversation %lld does not exist", (long long)conv_id);
			err = CGTP_ERR_NOT_FOUND;
		}
		if (err != CGTP_OK)
			goto rollback;

		err = prepare(st, "SELECT COALESCE(MAX(seq), 0) FROM messages WHERE conversation_id=?", &stmt);
		if (err != CGTP_OK)
			goto rollback;
		sqlite3_bind_int64(stmt, 1, (sqlite3_int64)conv_id);
		if (sqlite3_step(stmt) == SQLITE_ROW)
			next_seq = sqlite3_column_int64(stmt, 0) + 1;
		sqlite3_finalize(stmt);
		stmt = NULL;
	}

	err = prepare(st, "INSERT INTO messages (conversation_id, seq, role, content, created_at, expanded)"
	                  " VALUES (?,?,?,?,?,?)", &stmt);
	if (err != CGTP_OK)
		goto rollback;
	for (i = 0; i < conv->count; i++) {
		const cgtp_message *m = conv->messages[i];

		if (m->id != 0)
			continue;
		sqlite3_reset(stmt);
		sqlite3_clear_bindings(stmt);
		sqlite3_bind_int64(stmt, 1, (sqlite3_int64)conv_id);
		sqlite3_bind_int64(stmt, 2, (sqlite3_int64)next_seq++);
		sqlite3_bind_text(stmt, 3, (int)m->role == CGTP_ROLE_USER ? "user" : "assistant", -1, SQLITE_STATIC);
		sqlite3_bind_text(stmt, 4, m->text, (int)m->len, SQLITE_STATIC);
		sqlite3_bind_int64(stmt, 5, (sqlite3_int64)m->timestamp);
		if (m->expanded)
			sqlite3_bind_text(stmt, 6, m->expanded, -1, SQLITE_STATIC);
		err = step_done(st, stmt, "inserting message");
		if (err != CGTP_OK)
			goto rollback;
		new_ids[i] = sqlite3_last_insert_rowid(st->db);
	}
	sqlite3_finalize(stmt);
	stmt = NULL;

	/* The summary boundary is a message id, so later deletions keep it right. */
	err = prepare(st, "UPDATE conversations SET summary=?, summary_last_id=? WHERE id=?", &stmt);
	if (err != CGTP_OK)
		goto rollback;
	{
		int64_t last = 0;

		if (conv->summary_upto > 0 && conv->summary_upto <= conv->count) {
			size_t k = conv->summary_upto - 1;

			last = conv->messages[k]->id ? conv->messages[k]->id : new_ids[k];
		}
		sqlite3_bind_text(stmt, 1, conv->summary && last ? conv->summary : "", -1, SQLITE_STATIC);
		sqlite3_bind_int64(stmt, 2, (sqlite3_int64)last);
		sqlite3_bind_int64(stmt, 3, (sqlite3_int64)conv_id);
	}
	err = step_done(st, stmt, "saving the summary");
	sqlite3_finalize(stmt);
	stmt = NULL;
	if (err != CGTP_OK)
		goto rollback;

	err = tx_commit(st);
	if (err != CGTP_OK)
		goto out;

	conv->id = conv_id;
	for (i = 0; i < conv->count; i++) {
		if (new_ids[i] != 0)
			conv->messages[i]->id = new_ids[i];
	}
	goto out;

rollback:
	if (stmt)
		sqlite3_finalize(stmt);
	tx_rollback(st);
out:
	free(new_ids);
	return err;
}

cgtp_err cgtp_storage_load(cgtp_storage *st, int64_t id, cgtp_conversation **out)
{
	sqlite3_stmt *stmt = NULL;
	cgtp_conversation *conv = NULL;
	char *summary = NULL;
	int64_t summary_last = 0;
	size_t upto = 0;
	cgtp_err err;

	if (!st || !out)
		return CGTP_ERR_INVALID;
	*out = NULL;
	/* A read transaction gives a consistent snapshot of both tables. */
	err = exec(st, "BEGIN");
	if (err != CGTP_OK)
		return err;

	err = prepare(st, "SELECT title, model, created_at, updated_at, draft, summary, summary_last_id"
	                  " FROM conversations WHERE id=?", &stmt);
	if (err != CGTP_OK)
		goto out;
	sqlite3_bind_int64(stmt, 1, (sqlite3_int64)id);
	if (sqlite3_step(stmt) != SQLITE_ROW) {
		snprintf(st->error, sizeof st->error, "conversation %lld not found", (long long)id);
		err = CGTP_ERR_NOT_FOUND;
		goto out;
	}
	conv = cgtp_conversation_new((const char *)sqlite3_column_text(stmt, 1));
	if (!conv) {
		err = CGTP_ERR_NOMEM;
		goto out;
	}
	if (cgtp_conversation_set_title(conv, (const char *)sqlite3_column_text(stmt, 0)) != CGTP_OK ||
	    cgtp_conversation_set_draft(conv, (const char *)sqlite3_column_text(stmt, 4)) != CGTP_OK) {
		err = CGTP_ERR_NOMEM;
		goto out;
	}
	conv->id = id;
	conv->created = (time_t)sqlite3_column_int64(stmt, 2);
	conv->updated = (time_t)sqlite3_column_int64(stmt, 3);
	summary_last = sqlite3_column_int64(stmt, 6);
	if (summary_last > 0) {
		const char *s = (const char *)sqlite3_column_text(stmt, 5);

		summary = malloc(strlen(s ? s : "") + 1);
		if (!summary) {
			err = CGTP_ERR_NOMEM;
			goto out;
		}
		strcpy(summary, s ? s : "");
	}
	sqlite3_finalize(stmt);
	stmt = NULL;

	err = prepare(st, "SELECT id, role, content, created_at, expanded FROM messages"
	                  " WHERE conversation_id=? ORDER BY seq", &stmt);
	if (err != CGTP_OK)
		goto out;
	sqlite3_bind_int64(stmt, 1, (sqlite3_int64)id);
	while (sqlite3_step(stmt) == SQLITE_ROW) {
		cgtp_role role;
		cgtp_message *msg;
		const char *text = (const char *)sqlite3_column_text(stmt, 2);
		int len = sqlite3_column_bytes(stmt, 2);

		if (cgtp_role_parse((const char *)sqlite3_column_text(stmt, 1), &role) != CGTP_OK) {
			snprintf(st->error, sizeof st->error, "message %lld has an invalid role",
			         (long long)sqlite3_column_int64(stmt, 0));
			err = CGTP_ERR_STORAGE;
			goto out;
		}
		msg = cgtp_message_new(role, text ? text : "", (size_t)len, (time_t)sqlite3_column_int64(stmt, 3));
		if (!msg) {
			err = CGTP_ERR_NOMEM;
			goto out;
		}
		msg->id = sqlite3_column_int64(stmt, 0);
		if (sqlite3_column_type(stmt, 4) != SQLITE_NULL) {
			const char *sent = (const char *)sqlite3_column_text(stmt, 4);

			msg->expanded = malloc(strlen(sent ? sent : "") + 1);
			if (!msg->expanded) {
				cgtp_message_free(msg);
				err = CGTP_ERR_NOMEM;
				goto out;
			}
			strcpy(msg->expanded, sent ? sent : "");
		}
		if (cgtp_conversation_add(conv, msg) != CGTP_OK) {
			cgtp_message_free(msg);
			err = CGTP_ERR_NOMEM;
			goto out;
		}
		if (msg->id <= summary_last)
			upto = conv->count;
	}
	if (summary && upto > 0 && cgtp_conversation_set_summary(conv, summary, upto) != CGTP_OK) {
		err = CGTP_ERR_NOMEM;
		goto out;
	}
	/* A chat saved only for its draft still wants a title later. */
	conv->title_set = strcmp(conv->title, CGTP_DEFAULT_TITLE) != 0;
	*out = conv;
	conv = NULL;

out:
	if (stmt)
		sqlite3_finalize(stmt);
	sqlite3_exec(st->db, "ROLLBACK", NULL, NULL, NULL);
	cgtp_conversation_free(conv);
	free(summary);
	return err;
}

cgtp_err cgtp_storage_edit_message(cgtp_storage *st, int64_t conv_id, int64_t msg_id,
                                   const char *text, size_t len, time_t now)
{
	sqlite3_stmt *stmt = NULL;
	cgtp_err err;
	int n = 1;

	if (!st)
		return CGTP_ERR_INVALID;
	err = tx_begin(st);
	if (err != CGTP_OK)
		return err;
	err = prepare(st, text ? "UPDATE messages SET content=?, expanded=NULL"
	                         " WHERE id=? AND conversation_id=?" :
	                         "DELETE FROM messages WHERE id=? AND conversation_id=?", &stmt);
	if (err == CGTP_OK) {
		if (text)
			sqlite3_bind_text(stmt, n++, text, (int)len, SQLITE_STATIC);
		sqlite3_bind_int64(stmt, n++, (sqlite3_int64)msg_id);
		sqlite3_bind_int64(stmt, n, (sqlite3_int64)conv_id);
		err = step_done(st, stmt, "editing message");
		if (err == CGTP_OK && sqlite3_changes(st->db) != 1) {
			snprintf(st->error, sizeof st->error, "message %lld does not exist", (long long)msg_id);
			err = CGTP_ERR_NOT_FOUND;
		}
	}
	sqlite3_finalize(stmt);
	stmt = NULL;
	if (err == CGTP_OK)
		err = prepare(st, "UPDATE conversations SET updated_at=? WHERE id=?", &stmt);
	if (err == CGTP_OK) {
		sqlite3_bind_int64(stmt, 1, (sqlite3_int64)now);
		sqlite3_bind_int64(stmt, 2, (sqlite3_int64)conv_id);
		err = step_done(st, stmt, "updating conversation");
	}
	sqlite3_finalize(stmt);
	if (err != CGTP_OK) {
		tx_rollback(st);
		return err;
	}
	return tx_commit(st);
}

cgtp_err cgtp_storage_clear_messages(cgtp_storage *st, int64_t id, time_t now)
{
	sqlite3_stmt *stmt = NULL;
	cgtp_err err = tx_begin(st);

	if (err != CGTP_OK)
		return err;
	err = prepare(st, "DELETE FROM messages WHERE conversation_id=?", &stmt);
	if (err == CGTP_OK) {
		sqlite3_bind_int64(stmt, 1, (sqlite3_int64)id);
		err = step_done(st, stmt, "deleting messages");
	}
	sqlite3_finalize(stmt);
	stmt = NULL;
	if (err == CGTP_OK)
		err = prepare(st, "UPDATE conversations SET updated_at=? WHERE id=?", &stmt);
	if (err == CGTP_OK) {
		sqlite3_bind_int64(stmt, 1, (sqlite3_int64)now);
		sqlite3_bind_int64(stmt, 2, (sqlite3_int64)id);
		err = step_done(st, stmt, "updating conversation");
		if (err == CGTP_OK && sqlite3_changes(st->db) != 1)
			err = CGTP_ERR_NOT_FOUND;
	}
	sqlite3_finalize(stmt);
	if (err != CGTP_OK) {
		tx_rollback(st);
		return err;
	}
	return tx_commit(st);
}

cgtp_err cgtp_storage_delete(cgtp_storage *st, int64_t id)
{
	sqlite3_stmt *stmt = NULL;
	cgtp_err err = tx_begin(st);

	if (err != CGTP_OK)
		return err;
	err = prepare(st, "DELETE FROM conversations WHERE id=?", &stmt);
	if (err == CGTP_OK) {
		sqlite3_bind_int64(stmt, 1, (sqlite3_int64)id);
		err = step_done(st, stmt, "deleting conversation");
	}
	sqlite3_finalize(stmt);
	stmt = NULL;
	if (err == CGTP_OK)
		err = prepare(st, "DELETE FROM settings WHERE key = 'scroll.' || ?", &stmt);
	if (err == CGTP_OK) {
		sqlite3_bind_int64(stmt, 1, (sqlite3_int64)id);
		err = step_done(st, stmt, "deleting conversation settings");
	}
	sqlite3_finalize(stmt);
	stmt = NULL;
	/* Usage stays: it still counts against the daily budget. */
	if (err == CGTP_OK)
		err = prepare(st, "DELETE FROM pins WHERE conversation_id=? AND conversation_id<>0", &stmt);
	if (err == CGTP_OK) {
		sqlite3_bind_int64(stmt, 1, (sqlite3_int64)id);
		err = step_done(st, stmt, "deleting pins");
	}
	sqlite3_finalize(stmt);
	if (err != CGTP_OK) {
		tx_rollback(st);
		return err;
	}
	return tx_commit(st);
}

cgtp_err cgtp_storage_get_setting(cgtp_storage *st, const char *key, char **value)
{
	sqlite3_stmt *stmt = NULL;
	cgtp_err err;

	if (!st || !key || !value)
		return CGTP_ERR_INVALID;
	*value = NULL;
	err = prepare(st, "SELECT value FROM settings WHERE key=?", &stmt);
	if (err != CGTP_OK)
		return err;
	sqlite3_bind_text(stmt, 1, key, -1, SQLITE_STATIC);
	if (sqlite3_step(stmt) == SQLITE_ROW) {
		const char *v = (const char *)sqlite3_column_text(stmt, 0);

		*value = malloc(strlen(v ? v : "") + 1);
		if (*value)
			strcpy(*value, v ? v : "");
		else
			err = CGTP_ERR_NOMEM;
	} else {
		err = CGTP_ERR_NOT_FOUND;
	}
	sqlite3_finalize(stmt);
	return err;
}

cgtp_err cgtp_storage_set_setting(cgtp_storage *st, const char *key, const char *value)
{
	sqlite3_stmt *stmt = NULL;
	cgtp_err err;

	if (!st || !key || !value)
		return CGTP_ERR_INVALID;
	err = prepare(st, "INSERT INTO settings (key, value) VALUES (?, ?)"
	                  " ON CONFLICT(key) DO UPDATE SET value = excluded.value", &stmt);
	if (err != CGTP_OK)
		return err;
	sqlite3_bind_text(stmt, 1, key, -1, SQLITE_STATIC);
	sqlite3_bind_text(stmt, 2, value, -1, SQLITE_STATIC);
	err = step_done(st, stmt, "saving a setting");
	sqlite3_finalize(stmt);
	return err;
}

cgtp_err cgtp_storage_pin_set(cgtp_storage *st, int64_t conv_id, const char *name,
                              const char *text, int by_user)
{
	sqlite3_stmt *stmt = NULL;
	cgtp_err err;

	if (!st || !name || !*name || strlen(name) >= CGTP_PIN_NAME_MAX || !text || !*text ||
	    strlen(text) > CGTP_PIN_TEXT_MAX)
		return CGTP_ERR_INVALID;
	err = tx_begin(st);
	if (err != CGTP_OK)
		return err;
	err = prepare(st, "SELECT COUNT(*) FROM pins WHERE conversation_id=? AND name<>?", &stmt);
	if (err == CGTP_OK) {
		sqlite3_bind_int64(stmt, 1, (sqlite3_int64)conv_id);
		sqlite3_bind_text(stmt, 2, name, -1, SQLITE_STATIC);
		if (sqlite3_step(stmt) != SQLITE_ROW)
			err = db_error(st, "counting pins");
		else if (sqlite3_column_int(stmt, 0) >= CGTP_PIN_MAX)
			err = CGTP_ERR_BUSY;
	}
	sqlite3_finalize(stmt);
	stmt = NULL;
	if (err == CGTP_OK)
		err = prepare(st, "INSERT OR REPLACE INTO pins (conversation_id, name, body, by_user)"
		                  " VALUES (?,?,?,?)", &stmt);
	if (err == CGTP_OK) {
		sqlite3_bind_int64(stmt, 1, (sqlite3_int64)conv_id);
		sqlite3_bind_text(stmt, 2, name, -1, SQLITE_STATIC);
		sqlite3_bind_text(stmt, 3, text, -1, SQLITE_STATIC);
		sqlite3_bind_int(stmt, 4, by_user != 0);
		err = step_done(st, stmt, "saving a pin");
	}
	sqlite3_finalize(stmt);
	if (err != CGTP_OK) {
		tx_rollback(st);
		return err;
	}
	return tx_commit(st);
}

cgtp_err cgtp_storage_pin_remove(cgtp_storage *st, int64_t conv_id, const char *name)
{
	sqlite3_stmt *stmt = NULL;
	cgtp_err err;

	if (!st || !name)
		return CGTP_ERR_INVALID;
	err = prepare(st, "DELETE FROM pins WHERE conversation_id=? AND name=?", &stmt);
	if (err != CGTP_OK)
		return err;
	sqlite3_bind_int64(stmt, 1, (sqlite3_int64)conv_id);
	sqlite3_bind_text(stmt, 2, name, -1, SQLITE_STATIC);
	err = step_done(st, stmt, "removing a pin");
	if (err == CGTP_OK && sqlite3_changes(st->db) == 0)
		err = CGTP_ERR_NOT_FOUND;
	sqlite3_finalize(stmt);
	return err;
}

cgtp_err cgtp_storage_pin_list(cgtp_storage *st, int64_t conv_id, cgtp_pin **out, size_t *count)
{
	sqlite3_stmt *stmt = NULL;
	cgtp_pin *list;
	size_t n = 0;
	cgtp_err err;

	if (!st || !out || !count)
		return CGTP_ERR_INVALID;
	*out = NULL;
	*count = 0;
	/* The chat's pins and the project's, each capped by pin_set. */
	list = calloc(2 * CGTP_PIN_MAX, sizeof *list);
	if (!list)
		return CGTP_ERR_NOMEM;
	err = prepare(st, "SELECT conversation_id, name, body, by_user FROM pins"
	                  " WHERE conversation_id IN (0, ?) ORDER BY conversation_id<>0, name", &stmt);
	if (err != CGTP_OK) {
		free(list);
		return err;
	}
	sqlite3_bind_int64(stmt, 1, (sqlite3_int64)conv_id);
	while (n < 2 * CGTP_PIN_MAX && sqlite3_step(stmt) == SQLITE_ROW) {
		const char *name = (const char *)sqlite3_column_text(stmt, 1);
		const char *body = (const char *)sqlite3_column_text(stmt, 2);

		list[n].project = sqlite3_column_int64(stmt, 0) == 0;
		snprintf(list[n].name, sizeof list[n].name, "%s", name ? name : "");
		list[n].text = malloc(strlen(body ? body : "") + 1);
		if (!list[n].text) {
			err = CGTP_ERR_NOMEM;
			break;
		}
		strcpy(list[n].text, body ? body : "");
		list[n].by_user = sqlite3_column_int(stmt, 3);
		n++;
	}
	sqlite3_finalize(stmt);
	if (err != CGTP_OK) {
		cgtp_storage_free_pins(list, n);
		return err;
	}
	*out = list;
	*count = n;
	return CGTP_OK;
}

void cgtp_storage_free_pins(cgtp_pin *pins, size_t count)
{
	size_t i;

	for (i = 0; pins && i < count; i++)
		free(pins[i].text);
	free(pins);
}

cgtp_err cgtp_storage_usage_add(cgtp_storage *st, int64_t conv_id, time_t when, const char *model,
                                long input, long output, long cache_read, long cache_write,
                                double cost)
{
	sqlite3_stmt *stmt = NULL;
	cgtp_err err;

	if (!st || !model)
		return CGTP_ERR_INVALID;
	err = prepare(st, "INSERT INTO usage (conversation_id, created_at, model, input, output,"
	                  " cache_read, cache_write, cost) VALUES (?,?,?,?,?,?,?,?)", &stmt);
	if (err != CGTP_OK)
		return err;
	sqlite3_bind_int64(stmt, 1, (sqlite3_int64)conv_id);
	sqlite3_bind_int64(stmt, 2, (sqlite3_int64)when);
	sqlite3_bind_text(stmt, 3, model, -1, SQLITE_STATIC);
	sqlite3_bind_int64(stmt, 4, input);
	sqlite3_bind_int64(stmt, 5, output);
	sqlite3_bind_int64(stmt, 6, cache_read);
	sqlite3_bind_int64(stmt, 7, cache_write);
	sqlite3_bind_double(stmt, 8, cost);
	err = step_done(st, stmt, "recording usage");
	sqlite3_finalize(stmt);
	return err;
}

cgtp_err cgtp_storage_usage_total(cgtp_storage *st, int64_t conv_id, time_t since,
                                  cgtp_usage_total *out)
{
	sqlite3_stmt *stmt = NULL;
	cgtp_err err;

	if (!st || !out)
		return CGTP_ERR_INVALID;
	memset(out, 0, sizeof *out);
	err = prepare(st, "SELECT COUNT(*), COALESCE(SUM(input),0), COALESCE(SUM(output),0),"
	                  " COALESCE(SUM(cache_read),0), COALESCE(SUM(cache_write),0),"
	                  " COALESCE(SUM(cost),0) FROM usage"
	                  " WHERE (?1 < 0 OR conversation_id = ?1) AND created_at >= ?2", &stmt);
	if (err != CGTP_OK)
		return err;
	sqlite3_bind_int64(stmt, 1, (sqlite3_int64)conv_id);
	sqlite3_bind_int64(stmt, 2, (sqlite3_int64)since);
	if (sqlite3_step(stmt) == SQLITE_ROW) {
		out->requests = (long)sqlite3_column_int64(stmt, 0);
		out->input = (long)sqlite3_column_int64(stmt, 1);
		out->output = (long)sqlite3_column_int64(stmt, 2);
		out->cache_read = (long)sqlite3_column_int64(stmt, 3);
		out->cache_write = (long)sqlite3_column_int64(stmt, 4);
		out->cost = sqlite3_column_double(stmt, 5);
	} else {
		err = db_error(st, "reading usage");
	}
	sqlite3_finalize(stmt);
	return err;
}

cgtp_err cgtp_storage_paste_add(cgtp_storage *st, const char *text, size_t len, int64_t *id)
{
	sqlite3_stmt *stmt = NULL;
	cgtp_err err;

	if (!st || !text || !id || len > 0x7FFFFFFF)
		return CGTP_ERR_INVALID;
	err = prepare(st, "INSERT INTO pastes (body) VALUES (?)", &stmt);
	if (err != CGTP_OK)
		return err;
	sqlite3_bind_blob(stmt, 1, text, (int)len, SQLITE_STATIC);
	err = step_done(st, stmt, "saving a paste");
	if (err == CGTP_OK)
		*id = sqlite3_last_insert_rowid(st->db);
	sqlite3_finalize(stmt);
	return err;
}

cgtp_err cgtp_storage_paste_get(cgtp_storage *st, int64_t id, char **text, size_t *len)
{
	sqlite3_stmt *stmt = NULL;
	cgtp_err err;

	if (!st || !text || !len)
		return CGTP_ERR_INVALID;
	*text = NULL;
	*len = 0;
	err = prepare(st, "SELECT body FROM pastes WHERE id=?", &stmt);
	if (err != CGTP_OK)
		return err;
	sqlite3_bind_int64(stmt, 1, (sqlite3_int64)id);
	if (sqlite3_step(stmt) == SQLITE_ROW) {
		const void *body = sqlite3_column_blob(stmt, 0);
		size_t n = (size_t)sqlite3_column_bytes(stmt, 0);

		*text = malloc(n + 1);
		if (*text) {
			if (n)
				memcpy(*text, body, n);
			(*text)[n] = '\0';
			*len = n;
		} else {
			err = CGTP_ERR_NOMEM;
		}
	} else {
		err = CGTP_ERR_NOT_FOUND;
	}
	sqlite3_finalize(stmt);
	return err;
}

cgtp_err cgtp_storage_list(cgtp_storage *st, cgtp_conv_summary **out, size_t *count)
{
	sqlite3_stmt *stmt = NULL;
	cgtp_conv_summary *list = NULL;
	size_t n = 0;
	size_t cap = 0;
	cgtp_err err;

	if (!st || !out || !count)
		return CGTP_ERR_INVALID;
	*out = NULL;
	*count = 0;
	err = prepare(st,
	              "SELECT c.id, c.title, c.updated_at,"
	              " (SELECT COUNT(*) FROM messages m WHERE m.conversation_id = c.id)"
	              " FROM conversations c ORDER BY c.updated_at DESC, c.id DESC",
	              &stmt);
	if (err != CGTP_OK)
		return err;
	while (sqlite3_step(stmt) == SQLITE_ROW) {
		const char *title = (const char *)sqlite3_column_text(stmt, 1);
		size_t tlen = title ? strlen(title) : 0;

		if (n == cap) {
			size_t ncap = cap ? cap * 2 : 16;
			cgtp_conv_summary *nl = realloc(list, ncap * sizeof *nl);

			if (!nl) {
				err = CGTP_ERR_NOMEM;
				goto fail;
			}
			list = nl;
			cap = ncap;
		}
		list[n].id = sqlite3_column_int64(stmt, 0);
		list[n].updated = (time_t)sqlite3_column_int64(stmt, 2);
		list[n].messages = (size_t)sqlite3_column_int64(stmt, 3);
		list[n].title = malloc(tlen + 1);
		if (!list[n].title) {
			err = CGTP_ERR_NOMEM;
			goto fail;
		}
		memcpy(list[n].title, title ? title : "", tlen + 1);
		n++;
	}
	sqlite3_finalize(stmt);
	*out = list;
	*count = n;
	return CGTP_OK;

fail:
	sqlite3_finalize(stmt);
	cgtp_storage_free_list(list, n);
	return err;
}

void cgtp_storage_free_list(cgtp_conv_summary *list, size_t count)
{
	size_t i;

	for (i = 0; i < count; i++)
		free(list[i].title);
	free(list);
}
