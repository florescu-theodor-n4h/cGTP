/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2026 cGTP contributors
 *
 * A web front end in the TempleOS style (frontend=web), served by BittyHTTP
 * on the loopback interface only. Every request must carry a random token
 * that is printed once at startup, so other local users and web pages
 * cannot drive the chat. Everything runs on the UI thread: poll() ticks the
 * server, and requests from the browser become the same events the other
 * front ends produce. Model text reaches the page only as text content.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <threads.h>
#include <time.h>

#include "WebServer.h"

#include "json.h"
#include "tui.h"

#define TOKEN_BYTES 16

struct message {
	cgtp_ui_role role;
	cgtp_buf text;
};

struct cgtp_tui {
	struct WebServerInstance *server;
	char token[TOKEN_BYTES * 2 + 1];

	struct message *msgs;
	size_t nmsgs, cap;
	cgtp_buf convs; /* JSON array */
	char *status;
	char *notice;
	char *approval;
	char *search;
	cgtp_buf draft;
	unsigned draft_set; /* bumped when the program replaces the prompt */
	int busy;
	unsigned long version;

	cgtp_ui_event_type pending;
	int64_t pending_id;
	char *event_text;
};

/* The server callbacks carry no user data; there is one server per process. */
static cgtp_tui *instance;

/* In parts, as C99 compilers need only accept short string literals. */
static const char *const page[] = {
"<!DOCTYPE html><html><head><meta charset=utf-8><title>cGTP</title><style>"
"body{background:#fff;color:#0000aa;font:16px/1.35 'Fixed','Courier New',monospace;margin:0}"
"header{background:#0000aa;color:#fff;padding:4px 8px}"
"button{background:#ffff55;color:#0000aa;border:2px solid #0000aa;font:inherit;margin:2px;cursor:pointer}"
"button:disabled{color:#888}"
"main{display:flex;gap:8px;padding:8px}"
"nav{width:220px;border-right:2px solid #0000aa;overflow:auto;max-height:70vh}"
"nav a{display:block;cursor:pointer;padding:2px}nav a.a{background:#0000aa;color:#fff}"
"#t{flex:1;white-space:pre-wrap;overflow:auto;height:65vh;border:2px solid #0000aa;padding:8px;margin:0}"
"textarea{width:calc(100% - 20px);margin:0 8px;border:2px solid #0000aa;color:#0000aa;font:inherit;height:5em}"
"#s,#f{padding:2px 8px}#n{color:#aa0000;padding:0 8px;white-space:pre-wrap}"
"#ap{position:fixed;inset:5%;background:#fff;border:4px double #aa0000;padding:12px;display:none;overflow:auto}"
"#ap pre{white-space:pre-wrap}mark{background:#ffff55;color:#000}"
".add{color:#007000}.del{color:#aa0000}"
"</style></head><body><header>cGTP * In the beginning was the prompt</header>"
"<div id=bar></div>"
"<div id=f>Find: <input id=q placeholder='* ? # @ | ^ $'> <span id=fc></span></div>"
"<main><nav id=c></nav><pre id=t></pre></main><div id=n></div><div id=s></div>"
"<textarea id=i placeholder='Enter sends, Shift+Enter adds a line, /help'></textarea>"
"<div id=ap><h3>Approval needed</h3><pre id=apt></pre>"
"<button id=run>Run</button><button id=deny>Deny</button></div>",
"<script>"
"const T=new URLSearchParams(location.search).get('t');let v=-1,ds=-1,msgs=[],timer;"
"const $=x=>document.getElementById(x);"
"function send(a,extra){const b=new URLSearchParams({a:a,...extra});"
"return fetch('/do?t='+T,{method:'POST',headers:{'Content-Type':'application/x-www-form-urlencoded'},body:b})}"
"for(const [l,f] of [['Send',()=>go()],['Stop',()=>send('stop')],['Pause',()=>send('pause')],['New',()=>send('new')],"
"['Delete',()=>confirm('Delete this chat?')&&send('delete')],['Copy prompt',()=>navigator.clipboard.writeText($('i').value)],"
"['Clear',()=>{$('i').value=''}],['Cost',()=>cmd('/cost')],['Activity',()=>cmd('/stats')],['Changes',()=>cmd('/changes')],"
"['Diff',()=>cmd('/diff')],['Pins',()=>cmd('/pins')],['IDE',()=>cmd('/ide')],['Help',()=>cmd('/help')],['Quit',()=>send('quit')]]){"
"const b=document.createElement('button');b.textContent=l;b.onclick=f;$('bar').appendChild(b)}"
"function cmd(c){send('submit',{text:c})}"
"function go(){const x=$('i').value;if(x.trim()){send('submit',{text:x});$('i').value=''}}"
"$('i').onkeydown=e=>{if(e.key==='Enter'&&!e.shiftKey){e.preventDefault();go()}else if(e.key==='Escape')send('stop');"
"else if(e.key==='Pause')send('pause')};"
"$('i').oninput=()=>{clearTimeout(timer);timer=setTimeout(()=>send('draft',{text:$('i').value}),1000)};"
"$('run').onclick=()=>send('approve');$('deny').onclick=()=>send('deny');",
"function re(p){if(!p)return null;let o='';for(let k=0;k<p.length;k++){const c=p[k];"
"if(c==='\\\\'&&k+1<p.length)o+=p[++k].replace(/[.*+?^${}()|[\\]\\\\]/g,'\\\\$&');"
"else if(c==='*')o+='[^\\\\n]*?';else if(c==='?')o+='[^\\\\n]';else if(c==='#')o+='\\\\d+';"
"else if(c==='@')o+='[\\\\p{L}\\\\p{N}_]+';else if(c==='|'||c==='^'||c==='$')o+=c;"
"else o+=c.replace(/[.*+?^${}()|[\\]\\\\]/g,'\\\\$&')}"
"try{return new RegExp(o,/[A-Z]/.test(p)?'gmu':'gimu')}catch(e){return null}}"
"function draw(){const t=$('t'),r=re($('q').value);let n=0;const end=t.scrollHeight-t.scrollTop-t.clientHeight<40;"
"t.textContent='';for(const m of msgs){const s=(m.r==0?'\\nC:/You> ':m.r==2?'\\nC:/cGTP> ':'\\nC:/Oracle> ')+m.text+'\\n';"
"let at=0;if(r)for(const x of s.matchAll(r)){if(!x[0])continue;t.append(s.slice(at,x.index));"
"const k=document.createElement('mark');k.textContent=x[0];t.append(k);at=x.index+x[0].length;n++}t.append(s.slice(at))}"
"$('fc').textContent=r?n+' found':'';if(end)t.scrollTop=t.scrollHeight}"
"function diff(e,x){e.textContent='';const d=x.includes('\\n@@ -');for(const l of x.split('\\n')){"
"const k=document.createElement('span');k.textContent=l+'\\n';"
"if(d&&l[0]=='+')k.className='add';if(d&&l[0]=='-')k.className='del';e.appendChild(k)}}"
"$('q').oninput=draw;"
"async function poll(){try{const s=await(await fetch('/state?t='+T+'&v='+v)).json();if(s.v!==v){v=s.v;msgs=s.messages;"
"$('s').textContent=(s.busy?'[working] ':'')+s.status;$('n').textContent=s.notice;"
"$('ap').style.display=s.approval?'block':'none';diff($('apt'),s.approval||'');"
"if(s.search!==null)$('q').value=s.search;"
"if(s.draftSet!==ds){ds=s.draftSet;$('i').value=s.draft}"
"const c=$('c');c.textContent='';for(const x of s.convs){const a=document.createElement('a');a.textContent=x.title;"
"if(x.active)a.className='a';a.onclick=()=>send('switch',{id:x.id});c.appendChild(a)}draw()}}catch(e){"
"$('s').textContent='cgtp is not reachable'}setTimeout(poll,500)}poll();"
"</script></body></html>"
};

static char *dup_string(const char *s)
{
	char *d = malloc(strlen(s) + 1);

	if (d)
		strcpy(d, s);
	return d;
}

static void changed(cgtp_tui *tui)
{
	tui->version++;
}

static void replace(cgtp_tui *tui, char **field, const char *value)
{
	free(*field);
	*field = value ? dup_string(value) : NULL;
	changed(tui);
}

/* ------------------------------------------------------------------ */
/* HTTP                                                               */
/* ------------------------------------------------------------------ */

static cgtp_err json_field(cgtp_buf *out, const char *key, const char *value)
{
	cgtp_err err = cgtp_buf_append_str(out, key);

	if (err == CGTP_OK)
		err = value ? cgtp_json_write_string(out, value, strlen(value)) :
		              cgtp_buf_append_str(out, "null");
	return err;
}

static cgtp_err state(cgtp_tui *tui, unsigned long seen, cgtp_buf *out)
{
	char head[96];
	cgtp_err err;
	size_t i;

	if (seen == tui->version) {
		snprintf(head, sizeof head, "{\"v\":%lu}", tui->version);
		return cgtp_buf_append_str(out, head);
	}
	snprintf(head, sizeof head, "{\"v\":%lu,\"busy\":%s,\"draftSet\":%u,\"messages\":[",
	         tui->version, tui->busy ? "true" : "false", tui->draft_set);
	err = cgtp_buf_append_str(out, head);
	for (i = 0; err == CGTP_OK && i < tui->nmsgs; i++) {
		const struct message *m = &tui->msgs[i];

		snprintf(head, sizeof head, "%s{\"r\":%d,\"text\":", i ? "," : "", (int)m->role);
		err = cgtp_buf_append_str(out, head);
		if (err == CGTP_OK)
			err = cgtp_json_write_string(out, m->text.data ? m->text.data : "", m->text.len);
		if (err == CGTP_OK)
			err = cgtp_buf_append_str(out, "}");
	}
	if (err == CGTP_OK)
		err = cgtp_buf_append_str(out, "],\"convs\":[");
	if (err == CGTP_OK && tui->convs.len)
		err = cgtp_buf_append(out, tui->convs.data, tui->convs.len);
	if (err == CGTP_OK)
		err = json_field(out, "],\"status\":", tui->status ? tui->status : "");
	if (err == CGTP_OK)
		err = json_field(out, ",\"notice\":", tui->notice ? tui->notice : "");
	if (err == CGTP_OK)
		err = json_field(out, ",\"approval\":", tui->approval);
	if (err == CGTP_OK)
		err = json_field(out, ",\"search\":", tui->search);
	if (err == CGTP_OK)
		err = json_field(out, ",\"draft\":", tui->draft.data ? tui->draft.data : "");
	if (err == CGTP_OK)
		err = cgtp_buf_append_str(out, "}");
	return err;
}

static int token_ok(const cgtp_tui *tui, const char *given)
{
	unsigned diff = 0;
	size_t i;

	if (!given || strlen(given) != TOKEN_BYTES * 2)
		return 0;
	for (i = 0; i < TOKEN_BYTES * 2; i++)
		diff |= (unsigned char)(given[i] ^ tui->token[i]);
	return diff == 0;
}

static void request(cgtp_tui *tui, cgtp_ui_event_type type, int64_t id, const char *text)
{
	free(tui->event_text);
	tui->event_text = text ? dup_string(text) : NULL;
	if (text && !tui->event_text)
		return;
	tui->pending = type;
	tui->pending_id = id;
}

/* Returns zero when the action has to be tried again. */
static int action(cgtp_tui *tui, const char *a, const char *text, const char *id)
{
	int64_t number = id ? (int64_t)strtoll(id, NULL, 10) : 0;

	if (!a)
		return 1;
	if (strcmp(a, "draft") == 0) {
		cgtp_buf_reset(&tui->draft);
		(void)cgtp_buf_append_str(&tui->draft, text ? text : "");
		return 1;
	}
	if (tui->pending != CGTP_UI_EV_NONE)
		return 0;
	if (strcmp(a, "submit") == 0 && text && !tui->approval) {
		cgtp_buf_reset(&tui->draft);
		request(tui, CGTP_UI_EV_SUBMIT, 0, text);
	} else if (strcmp(a, "stop") == 0) {
		request(tui, CGTP_UI_EV_CANCEL, 0, NULL);
	} else if (strcmp(a, "pause") == 0) {
		request(tui, CGTP_UI_EV_PAUSE, 0, NULL);
	} else if (strcmp(a, "new") == 0) {
		request(tui, CGTP_UI_EV_NEW, 0, NULL);
	} else if (strcmp(a, "switch") == 0 && number) {
		request(tui, CGTP_UI_EV_SWITCH, number, NULL);
	} else if (strcmp(a, "delete") == 0) {
		request(tui, CGTP_UI_EV_SUBMIT, 0, "/delete");
	} else if ((strcmp(a, "approve") == 0 || strcmp(a, "deny") == 0) && tui->approval) {
		request(tui, CGTP_UI_EV_APPROVAL, a[0] == 'a', NULL);
		replace(tui, &tui->approval, NULL);
	} else if (strcmp(a, "quit") == 0) {
		request(tui, CGTP_UI_EV_QUIT, 0, NULL);
	}
	return 1;
}

static const char *get_args[] = { "t", "v", NULL };
static const char *post_args[] = { "a", "text", "id", NULL };

static bool file_properties(struct WebServer *web, const char *filename, struct WSPageProp *prop)
{
	(void)web;
	prop->DynamicFile = true;
	prop->Gets = get_args;
	prop->Posts = post_args;
	if (strcmp(filename, "/") == 0)
		prop->FileID = 1;
	else if (strcmp(filename, "/state") == 0)
		prop->FileID = 2;
	else if (strcmp(filename, "/do") == 0)
		prop->FileID = 3;
	else
		return false;
	return true;
}

static void send_file(struct WebServer *web, uintptr_t id)
{
	cgtp_tui *tui = instance;
	cgtp_buf out;

	if (!token_ok(tui, WS_GET(web, "t"))) {
		(void)WS_SetHTTPStatusCode(web, e_ReplyStatus_Forbidden);
		WS_WriteWholeStr(web, "forbidden");
		return;
	}
	(void)WS_Header(web, "Cache-Control: no-store");
	(void)WS_Header(web, "Referrer-Policy: no-referrer");
	(void)WS_Header(web, "X-Content-Type-Options: nosniff");
	if (id == 1) {
		(void)WS_Header(web, "Content-Type: text/html; charset=utf-8");
		(void)WS_Header(web, "Content-Security-Policy: default-src 'none'; script-src "
		                     "'unsafe-inline'; style-src 'unsafe-inline'; connect-src 'self'");
		{
			cgtp_buf html;
			size_t i;

			/* WS_WriteChunk() would repeat the status line after headers. */
			cgtp_buf_init(&html);
			for (i = 0; i < sizeof page / sizeof page[0]; i++) {
				if (cgtp_buf_append_str(&html, page[i]) != CGTP_OK)
					break;
			}
			WS_WriteWhole(web, html.data ? html.data : "", (int)html.len);
			cgtp_buf_free(&html);
		}
		return;
	}
	(void)WS_Header(web, "Content-Type: application/json");
	if (id == 3) {
		int done = action(tui, WS_POST(web, "a"), WS_POST(web, "text"), WS_POST(web, "id"));

		WS_WriteWholeStr(web, done ? "{\"ok\":true}" : "{\"ok\":false}");
		return;
	}
	cgtp_buf_init(&out);
	{
		const char *v = WS_GET(web, "v");

		if (state(tui, v ? strtoul(v, NULL, 10) : 0, &out) == CGTP_OK && out.len)
			WS_WriteWhole(web, out.data, (int)out.len);
		else
			WS_WriteWholeStr(web, "{}");
	}
	cgtp_buf_free(&out);
}

static int random_token(char *out)
{
	unsigned char bytes[TOKEN_BYTES];
	FILE *fp = fopen("/dev/urandom", "rb");
	size_t i;
	int ok;

	if (!fp)
		return 0;
	ok = fread(bytes, 1, sizeof bytes, fp) == sizeof bytes;
	fclose(fp);
	for (i = 0; ok && i < sizeof bytes; i++)
		snprintf(out + 2 * i, 3, "%02x", bytes[i]);
	return ok;
}

/* ------------------------------------------------------------------ */
/* Front end interface                                                */
/* ------------------------------------------------------------------ */

static void web_close(cgtp_tui *tui);

static cgtp_err web_open(const cgtp_tui_options *options, cgtp_tui **out)
{
	cgtp_tui *tui;
	int port = options && options->web_port ? options->web_port : 8737;

	*out = NULL;
	tui = calloc(1, sizeof *tui);
	if (!tui)
		return CGTP_ERR_NOMEM;
	tui->server = calloc(1, sizeof *tui->server);
	if (!tui->server || !random_token(tui->token)) {
		web_close(tui);
		return CGTP_ERR_IO;
	}
	tui->version = 1;
	instance = tui;
	(void)SocketsCon_InitSocketConSystem();
	WS_Init(tui->server, (uint16_t)port, file_properties, send_file, NULL, NULL);
	/* Never reachable from the network. */
	if (!SocketsCon_Listen(&tui->server->ListeningSocket, "127.0.0.1", port)) {
		fprintf(stderr, "cgtp: port %d is not free; set web_port\n", port);
		web_close(tui);
		return CGTP_ERR_IO;
	}
	printf("cgtp web interface: http://127.0.0.1:%d/?t=%s\n", port, tui->token);
	fflush(stdout);
	*out = tui;
	return CGTP_OK;
}

static void free_messages(cgtp_tui *tui)
{
	size_t i;

	for (i = 0; i < tui->nmsgs; i++)
		cgtp_buf_free(&tui->msgs[i].text);
	tui->nmsgs = 0;
}

static void web_close(cgtp_tui *tui)
{
	if (!tui)
		return;
	if (tui->server && instance == tui)
		WS_Shutdown(tui->server);
	free(tui->server);
	free_messages(tui);
	free(tui->msgs);
	cgtp_buf_free(&tui->convs);
	cgtp_buf_free(&tui->draft);
	free(tui->status);
	free(tui->notice);
	free(tui->approval);
	free(tui->search);
	free(tui->event_text);
	free(tui);
	instance = NULL;
}

static int web_poll(cgtp_tui *tui, int timeout_ms, cgtp_ui_event *ev)
{
	struct timespec tick = { 0, 5000000L };
	int waited = 0;

	memset(ev, 0, sizeof *ev);
	for (;;) {
		WS_Tick(tui->server);
		if (tui->pending != CGTP_UI_EV_NONE || waited >= timeout_ms)
			break;
		thrd_sleep(&tick, NULL);
		waited += 5;
	}
	if (tui->pending == CGTP_UI_EV_NONE)
		return 0;
	ev->type = tui->pending;
	ev->id = tui->pending_id;
	ev->text = tui->event_text;
	tui->pending = CGTP_UI_EV_NONE;
	return 1;
}

static void web_clear_messages(cgtp_tui *tui)
{
	free_messages(tui);
	changed(tui);
}

static cgtp_err web_append_to_last(cgtp_tui *tui, const char *text, size_t len)
{
	if (tui->nmsgs == 0)
		return CGTP_ERR_INVALID;
	changed(tui);
	return cgtp_buf_append(&tui->msgs[tui->nmsgs - 1].text, text, len);
}

static cgtp_err web_add_message(cgtp_tui *tui, cgtp_ui_role role, const char *text, size_t len,
                                time_t when)
{
	(void)when;
	if (tui->nmsgs == tui->cap) {
		size_t cap = tui->cap ? tui->cap * 2 : 16;
		struct message *m = realloc(tui->msgs, cap * sizeof *m);

		if (!m)
			return CGTP_ERR_NOMEM;
		tui->msgs = m;
		tui->cap = cap;
	}
	tui->msgs[tui->nmsgs].role = role;
	cgtp_buf_init(&tui->msgs[tui->nmsgs].text);
	tui->nmsgs++;
	return web_append_to_last(tui, text, len);
}

static void web_set_notice(cgtp_tui *tui, const char *message)
{
	replace(tui, &tui->notice, message);
}

static void web_set_status(cgtp_tui *tui, const char *text)
{
	replace(tui, &tui->status, text);
}

static void web_set_busy(cgtp_tui *tui, int busy)
{
	tui->busy = busy;
	changed(tui);
}

static cgtp_err web_set_conversations(cgtp_tui *tui, const cgtp_ui_conv *list, size_t count,
                                      int64_t active)
{
	cgtp_err err = CGTP_OK;
	size_t i;

	cgtp_buf_reset(&tui->convs);
	for (i = 0; err == CGTP_OK && i < count; i++) {
		char head[96];

		snprintf(head, sizeof head, "%s{\"id\":\"%lld\",\"active\":%s,\"title\":", i ? "," : "",
		         (long long)list[i].id, list[i].id == active ? "true" : "false");
		err = cgtp_buf_append_str(&tui->convs, head);
		if (err == CGTP_OK)
			err = cgtp_json_write_string(&tui->convs, list[i].title ? list[i].title : "",
			                             strlen(list[i].title ? list[i].title : ""));
		if (err == CGTP_OK)
			err = cgtp_buf_append_str(&tui->convs, "}");
	}
	changed(tui);
	return err;
}

static void web_redraw(cgtp_tui *tui)
{
	changed(tui);
}

static cgtp_err web_ask_approval(cgtp_tui *tui, const char *title, const char *body)
{
	char *text = NULL;

	if (body) {
		size_t size = strlen(body) + strlen(title ? title : "") + 8;

		text = malloc(size);
		if (!text)
			return CGTP_ERR_NOMEM;
		snprintf(text, size, "%s\n\n%s", title ? title : "", body);
	}
	free(tui->approval);
	tui->approval = text;
	changed(tui);
	return CGTP_OK;
}

static const char *web_get_draft(cgtp_tui *tui)
{
	return tui->draft.data ? tui->draft.data : "";
}

static cgtp_err web_set_draft(cgtp_tui *tui, const char *text)
{
	cgtp_buf_reset(&tui->draft);
	tui->draft_set++;
	changed(tui);
	return cgtp_buf_append_str(&tui->draft, text ? text : "");
}

static void web_get_view(cgtp_tui *tui, cgtp_ui_view *view)
{
	(void)tui;
	view->scroll = 0;
	view->sidebar = 0;
}

static void web_set_view(cgtp_tui *tui, const cgtp_ui_view *view)
{
	(void)tui;
	(void)view;
}

static void web_suspend(cgtp_tui *tui)
{
	(void)tui;
}

static void web_alert(cgtp_tui *tui, int level, const char *sound, const char *text)
{
	(void)level;
	(void)sound;
	web_set_notice(tui, text);
}

static void web_set_search(cgtp_tui *tui, const char *pattern)
{
	replace(tui, &tui->search, pattern ? pattern : "");
}

static cgtp_err web_insert_input(cgtp_tui *tui, const char *text)
{
	tui->draft_set++;
	changed(tui);
	return cgtp_buf_append_str(&tui->draft, text);
}

static const cgtp_tui_iface web_iface = {
	web_open,
	web_close,
	web_poll,
	web_clear_messages,
	web_add_message,
	web_append_to_last,
	web_set_notice,
	web_set_status,
	web_set_busy,
	web_set_conversations,
	web_redraw,
	web_ask_approval,
	web_get_draft,
	web_set_draft,
	web_get_view,
	web_set_view,
	web_suspend,
	web_alert,
	web_set_search,
	web_insert_input
};

static const cgtp_module_info web_info = {
	CGTP_MODULE_ABI_VERSION,
	CGTP_MODULE_TUI,
	"tui_web",
	CGTP_TUI_IFACE_VERSION,
	NULL,
	NULL,
	&web_iface
};

CGTP_MODULE_ENTRY(&web_info)
