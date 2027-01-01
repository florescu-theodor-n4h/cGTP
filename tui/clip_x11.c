/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2026 cGTP contributors
 *
 * Optional clipboard module: owns the X11 CLIPBOARD and PRIMARY selections
 * for the terminal UI. A C11 thread watches its own display connection and
 * answers selection requests; the UI thread only swaps the text under a
 * lock and claims ownership.
 */
#include <stdlib.h>
#include <string.h>
#include <threads.h>

#include <X11/Xatom.h>
#include <X11/Xlib.h>

#include "clipsink.h"

/* Larger transfers would need the INCR protocol. */
#define MAX_CLIP (256u * 1024u)

struct cgtp_clip_sink {
	Display *dpy;
	Window win;
	Atom clipboard, targets, utf8, text, quit;
	mtx_t lock;
	/* CLIPBOARD and PRIMARY keep their own text. */
	char *data[2];
	size_t len[2];
	unsigned targets_mask;
	thrd_t thread;
};

static void answer(struct cgtp_clip_sink *s, const XSelectionRequestEvent *req)
{
	XSelectionEvent ev;
	Atom property = req->property != None ? req->property : req->target;

	memset(&ev, 0, sizeof ev);
	ev.type = SelectionNotify;
	ev.display = req->display;
	ev.requestor = req->requestor;
	ev.selection = req->selection;
	ev.target = req->target;
	ev.time = req->time;
	ev.property = None;
	if (req->target == s->targets) {
		Atom offered[4];

		offered[0] = s->targets;
		offered[1] = s->utf8;
		offered[2] = XA_STRING;
		offered[3] = s->text;
		XChangeProperty(s->dpy, req->requestor, property, XA_ATOM, 32, PropModeReplace,
		                (unsigned char *)offered, 4);
		ev.property = property;
	} else if (req->target == s->utf8 || req->target == XA_STRING || req->target == s->text) {
		int which = req->selection == XA_PRIMARY;

		mtx_lock(&s->lock);
		if (s->data[which]) {
			XChangeProperty(s->dpy, req->requestor, property,
			                req->target == XA_STRING ? XA_STRING : s->utf8, 8, PropModeReplace,
			                (unsigned char *)s->data[which], (int)s->len[which]);
			ev.property = property;
		}
		mtx_unlock(&s->lock);
	}
	XSendEvent(s->dpy, req->requestor, False, NoEventMask, (XEvent *)&ev);
	XFlush(s->dpy);
}

static int watch(void *arg)
{
	struct cgtp_clip_sink *s = arg;

	for (;;) {
		XEvent ev;

		XNextEvent(s->dpy, &ev);
		if (ev.type == ClientMessage && ev.xclient.message_type == s->quit)
			return 0;
		if (ev.type == SelectionRequest)
			answer(s, &ev.xselectionrequest);
	}
}

static void sink_close(struct cgtp_clip_sink *s)
{
	XEvent ev;

	if (!s)
		return;
	memset(&ev, 0, sizeof ev);
	ev.xclient.type = ClientMessage;
	ev.xclient.window = s->win;
	ev.xclient.message_type = s->quit;
	ev.xclient.format = 32;
	XSendEvent(s->dpy, s->win, False, NoEventMask, &ev);
	XFlush(s->dpy);
	thrd_join(s->thread, NULL);
	XDestroyWindow(s->dpy, s->win);
	XCloseDisplay(s->dpy);
	mtx_destroy(&s->lock);
	free(s->data[0]);
	free(s->data[1]);
	free(s);
}

static cgtp_err sink_open(struct cgtp_clip_sink **out)
{
	struct cgtp_clip_sink *s;

	*out = NULL;
	/* The watch thread and the UI thread share the connection. */
	if (!XInitThreads())
		return CGTP_ERR_UNSUPPORTED;
	s = calloc(1, sizeof *s);
	if (!s)
		return CGTP_ERR_NOMEM;
	s->dpy = XOpenDisplay(NULL);
	if (!s->dpy) {
		free(s);
		return CGTP_ERR_UNSUPPORTED;
	}
	if (mtx_init(&s->lock, mtx_plain) != thrd_success) {
		XCloseDisplay(s->dpy);
		free(s);
		return CGTP_ERR_INTERNAL;
	}
	s->targets_mask = CGTP_SEL_CLIPBOARD | CGTP_SEL_PRIMARY;
	s->win = XCreateSimpleWindow(s->dpy, DefaultRootWindow(s->dpy), 0, 0, 1, 1, 0, 0, 0);
	s->clipboard = XInternAtom(s->dpy, "CLIPBOARD", False);
	s->targets = XInternAtom(s->dpy, "TARGETS", False);
	s->utf8 = XInternAtom(s->dpy, "UTF8_STRING", False);
	s->text = XInternAtom(s->dpy, "TEXT", False);
	s->quit = XInternAtom(s->dpy, "_CGTP_QUIT", False);
	if (thrd_create(&s->thread, watch, s) != thrd_success) {
		XDestroyWindow(s->dpy, s->win);
		XCloseDisplay(s->dpy);
		mtx_destroy(&s->lock);
		free(s);
		return CGTP_ERR_INTERNAL;
	}
	*out = s;
	return CGTP_OK;
}

static void sink_set_targets(struct cgtp_clip_sink *s, unsigned targets)
{
	s->targets_mask = targets;
}

static cgtp_err sink_copy(struct cgtp_clip_sink *s, const char *text, size_t len)
{
	Atom selection[2];
	int owned = 1;
	int i;

	if (len > MAX_CLIP)
		return CGTP_ERR_INVALID;
	selection[0] = s->clipboard;
	selection[1] = XA_PRIMARY;
	for (i = 0; i < 2; i++) {
		char *copy;

		if (!(s->targets_mask & (i ? CGTP_SEL_PRIMARY : CGTP_SEL_CLIPBOARD)))
			continue;
		copy = malloc(len + 1);
		if (!copy)
			return CGTP_ERR_NOMEM;
		memcpy(copy, text, len);
		copy[len] = '\0';
		mtx_lock(&s->lock);
		free(s->data[i]);
		s->data[i] = copy;
		s->len[i] = len;
		mtx_unlock(&s->lock);
		XSetSelectionOwner(s->dpy, selection[i], s->win, CurrentTime);
		owned = owned && XGetSelectionOwner(s->dpy, selection[i]) == s->win;
	}
	XFlush(s->dpy);
	return owned ? CGTP_OK : CGTP_ERR_IO;
}

static const cgtp_clip_iface x11_clip_iface = {
	"X11",
	sink_open,
	sink_close,
	sink_copy,
	sink_set_targets
};

static const cgtp_module_info x11_clip_info = {
	CGTP_MODULE_ABI_VERSION,
	CGTP_MODULE_CLIPBOARD,
	"clip_x11",
	CGTP_CLIP_IFACE_VERSION,
	NULL,
	NULL,
	&x11_clip_iface
};

CGTP_MODULE_ENTRY(&x11_clip_info)
