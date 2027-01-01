/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (C) 2026 cGTP contributors
 */
#include "x11_pictures.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <X11/Shell.h>
#include <X11/StringDefs.h>
#include <X11/Xutil.h>
#include <X11/Xaw/Box.h>
#include <X11/Xaw/Command.h>
#include <X11/Xaw/Label.h>
#include <X11/Xaw/Paned.h>

#include "pictures.h"

#define MAX_PICTURES 16
#define VIEW_W 1024
#define VIEW_H 768

struct cgtp_x11_pictures {
	cgtp_loader *host;
	const cgtp_pictures_iface *iface;
	int load_failed;
	Widget parent, shell, label, canvas;
	GC gc;
	XImage *image;
	char paths[MAX_PICTURES][1024];
	size_t count, current;
};

static int is_picture_name(const char *s, size_t n)
{
	static const char *const exts[] = { ".png", ".jpg", ".jpeg", ".webp", ".bmp", ".ppm" };
	size_t i;

	for (i = 0; i < sizeof exts / sizeof exts[0]; i++) {
		size_t e = strlen(exts[i]);
		size_t k;

		if (n <= e)
			continue;
		for (k = 0; k < e; k++) {
			char c = s[n - e + k];

			if (c >= 'A' && c <= 'Z')
				c = (char)(c - 'A' + 'a');
			if (c != exts[i][k])
				break;
		}
		if (k == e)
			return 1;
	}
	return 0;
}

size_t cgtp_x11_find_pictures(const char *text, char (*paths)[1024], size_t cap)
{
	size_t found = 0;
	const char *p = text;

	while (*p && found < cap) {
		size_t n;
		size_t i;
		int dup = 0;

		if (*p != '/' || (p > text && !strchr(" \t\n(<`'\"", p[-1]))) {
			p++;
			continue;
		}
		n = strcspn(p, " \t\n)>`'\"");
		if (n >= 1024 || !is_picture_name(p, n)) {
			p += n ? n : 1;
			continue;
		}
		for (i = 0; i < found; i++)
			dup |= strlen(paths[i]) == n && strncmp(paths[i], p, n) == 0;
		if (!dup) {
			memcpy(paths[found], p, n);
			paths[found++][n] = '\0';
		}
		p += n;
	}
	return found;
}

static int shift_of(unsigned long mask)
{
	int s = 0;

	while (mask && !(mask & 1)) {
		mask >>= 1;
		s++;
	}
	return s;
}

static unsigned long channel(unsigned value, unsigned long mask)
{
	unsigned long bits = mask >> shift_of(mask);

	return ((unsigned long)value * bits / 255) << shift_of(mask);
}

/* Converts to the screen's TrueColor layout, scaled to fit, over white. */
static XImage *to_ximage(Display *dpy, const cgtp_picture *pic)
{
	Visual *visual = DefaultVisual(dpy, DefaultScreen(dpy));
	int depth = DefaultDepth(dpy, DefaultScreen(dpy));
	double scale = 1;
	unsigned w, h, x, y;
	XImage *img;
	char *data;

	if (visual->class != TrueColor || depth < 15)
		return NULL;
	if (pic->width > VIEW_W)
		scale = (double)VIEW_W / pic->width;
	if (pic->height * scale > VIEW_H)
		scale = (double)VIEW_H / pic->height;
	w = (unsigned)(pic->width * scale) ? (unsigned)(pic->width * scale) : 1;
	h = (unsigned)(pic->height * scale) ? (unsigned)(pic->height * scale) : 1;
	data = malloc((size_t)w * h * 4);
	if (!data)
		return NULL;
	img = XCreateImage(dpy, visual, (unsigned)depth, ZPixmap, 0, data, w, h, 32, 0);
	if (!img) {
		free(data);
		return NULL;
	}
	for (y = 0; y < h; y++) {
		for (x = 0; x < w; x++) {
			const unsigned char *px = pic->rgba + ((size_t)(y / scale) * pic->width +
			                                       (size_t)(x / scale)) * 4;
			unsigned a = px[3];
			unsigned r = (px[0] * a + 255 * (255 - a)) / 255;
			unsigned g = (px[1] * a + 255 * (255 - a)) / 255;
			unsigned b = (px[2] * a + 255 * (255 - a)) / 255;

			XPutPixel(img, (int)x, (int)y, channel(r, visual->red_mask) |
			          channel(g, visual->green_mask) | channel(b, visual->blue_mask));
		}
	}
	return img;
}

static void paint(cgtp_x11_pictures *p)
{
	if (!p->image || !XtIsRealized(p->canvas))
		return;
	if (!p->gc)
		p->gc = XCreateGC(XtDisplay(p->canvas), XtWindow(p->canvas), 0, NULL);
	XPutImage(XtDisplay(p->canvas), XtWindow(p->canvas), p->gc, p->image, 0, 0, 0, 0,
	          (unsigned)p->image->width, (unsigned)p->image->height);
}

static void exposed(Widget w, XtPointer client, XEvent *ev, Boolean *more)
{
	(void)w;
	(void)ev;
	(void)more;
	paint(client);
}

static void show_current(cgtp_x11_pictures *p)
{
	cgtp_picture pic;
	char why[160] = "";
	char label[1200];

	if (p->image) {
		XDestroyImage(p->image);
		p->image = NULL;
	}
	if (p->iface->load(p->paths[p->current], &pic, why, sizeof why) == CGTP_OK) {
		p->image = to_ximage(XtDisplay(p->shell), &pic);
		snprintf(label, sizeof label, "%zu/%zu  %s  %ux%u%s", p->current + 1, p->count,
		         p->paths[p->current], pic.width, pic.height,
		         p->image ? "" : "  (unsupported screen)");
		p->iface->release(&pic);
	} else {
		snprintf(label, sizeof label, "%zu/%zu  %s  %s", p->current + 1, p->count,
		         p->paths[p->current], why);
	}
	XtVaSetValues(p->label, XtNlabel, label, NULL);
	XtVaSetValues(p->canvas, XtNwidth, p->image ? p->image->width : 320, XtNheight,
	              p->image ? p->image->height : 80, NULL);
	if (XtIsRealized(p->canvas))
		XClearArea(XtDisplay(p->canvas), XtWindow(p->canvas), 0, 0, 0, 0, True);
}

static void next_pressed(Widget w, XtPointer client, XtPointer call)
{
	cgtp_x11_pictures *p = client;

	(void)w;
	(void)call;
	p->current = (p->current + 1) % p->count;
	show_current(p);
}

static void close_pressed(Widget w, XtPointer client, XtPointer call)
{
	(void)w;
	(void)call;
	XtPopdown(((cgtp_x11_pictures *)client)->shell);
}

static void build(cgtp_x11_pictures *p)
{
	Widget paned, box, button;

	p->shell = XtVaCreatePopupShell("pictures", topLevelShellWidgetClass, p->parent, XtNtitle,
	                                "cGTP pictures", NULL);
	paned = XtVaCreateManagedWidget("paned", panedWidgetClass, p->shell, NULL);
	box = XtVaCreateManagedWidget("box", boxWidgetClass, paned, XtNorientation, XtorientHorizontal,
	                              NULL);
	button = XtVaCreateManagedWidget("Next", commandWidgetClass, box, NULL);
	XtAddCallback(button, XtNcallback, next_pressed, p);
	button = XtVaCreateManagedWidget("Close", commandWidgetClass, box, NULL);
	XtAddCallback(button, XtNcallback, close_pressed, p);
	p->label = XtVaCreateManagedWidget("info", labelWidgetClass, box, XtNborderWidth, 0, NULL);
	p->canvas = XtVaCreateManagedWidget("canvas", widgetClass, paned, XtNwidth, 320, XtNheight, 80,
	                                    NULL);
	XtAddEventHandler(p->canvas, ExposureMask, False, exposed, p);
}

cgtp_x11_pictures *cgtp_x11_pictures_new(cgtp_loader *host, Widget parent)
{
	cgtp_x11_pictures *p = calloc(1, sizeof *p);

	if (p) {
		p->host = host;
		p->parent = parent;
	}
	return p;
}

void cgtp_x11_pictures_free(cgtp_x11_pictures *p)
{
	if (!p)
		return;
	if (p->image)
		XDestroyImage(p->image);
	if (p->gc)
		XFreeGC(XtDisplay(p->canvas), p->gc);
	free(p);
}

int cgtp_x11_pictures_show(cgtp_x11_pictures *p, const char *const *texts, size_t count,
                           char *status, size_t cap)
{
	size_t i;

	if (!p->iface && !p->load_failed) {
		cgtp_module *mod = NULL;

		if (p->host && cgtp_loader_open(p->host, "pictures", CGTP_MODULE_PICTURES,
		                                CGTP_PICTURES_IFACE_VERSION, &mod) == CGTP_OK)
			p->iface = cgtp_module_iface(mod);
		else
			p->load_failed = 1;
	}
	if (!p->iface) {
		snprintf(status, cap, "Pictures need the optional cgtp_pictures module");
		return -1;
	}
	p->count = 0;
	for (i = count; i > 0 && p->count < MAX_PICTURES; i--)
		p->count += cgtp_x11_find_pictures(texts[i - 1], p->paths + p->count,
		                                   MAX_PICTURES - p->count);
	if (p->count == 0) {
		snprintf(status, cap, "No local pictures (%s) mentioned in this chat", p->iface->formats);
		return -1;
	}
	if (!p->shell)
		build(p);
	p->current = 0;
	show_current(p);
	XtPopup(p->shell, XtGrabNone);
	snprintf(status, cap, "%zu picture(s)", p->count);
	return 0;
}
