// SPDX-License-Identifier: GPL-2.0
/*
 * Copyright (C) 2026 Kuersat Akmaz
 *
 * Contract tests of the DRM interface (docs/interface.md): every rule that can be seen from
 * outside, checked through the standard ioctls only (no libdrm). Each check names its rule (S1..).
 * Runs in the emulator and on the device as root:
 *
 *	contract [/dev/dri/cardN]	exit 0: all rules hold
 *
 * CONTRACT_DRIVER=<name> accepts another DRM driver: only to check this program itself against a
 * standard driver (vkms), whose answers differ where our rules go beyond the standard.
 *
 * Before the DRM driver exists, it fails at S1 - that is the red of "test first".
 */
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <time.h>
#include <unistd.h>

#include <drm/drm.h>
#include <drm/drm_fourcc.h>
#include <drm/drm_mode.h>

#include "../../drm/uapi/libra_epdc.h"

/* the values of the standard plane property "type" (enum drm_plane_type, not in the uapi headers) */
enum { PLANE_OVERLAY = 0, PLANE_PRIMARY = 1, PLANE_CURSOR = 2 };

#define W 1680		/* native, landscape (S5) */
#define H 1264
#define OVERLAYS 16	/* S7 */
#define MAX_PROPS 64
#define MAX_PLANES 32

static int fd = -1;
static int failures, checks;

static void check(const char *rule, int ok, const char *fmt, ...)
{
	va_list ap;

	checks++;
	if (!ok)
		failures++;
	printf("%s %-4s ", ok ? "ok  " : "FAIL", rule);
	va_start(ap, fmt);
	vprintf(fmt, ap);
	va_end(ap);
	putchar('\n');
}

static long now_ms(void)
{
	struct timespec ts;

	clock_gettime(CLOCK_MONOTONIC, &ts);
	return ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

static int xioctl(unsigned long req, void *arg)
{
	int r;

	do
		r = ioctl(fd, req, arg);
	while (r == -1 && (errno == EINTR || errno == EAGAIN));
	return r == -1 ? -errno : 0;
}

/* ---- objects and properties ---------------------------------------------------------------- */

struct prop {
	uint32_t id;
	uint64_t value;
	uint32_t flags;
	char name[DRM_PROP_NAME_LEN];
};

struct props {
	uint32_t n;
	struct prop p[MAX_PROPS];
};

static void get_props(uint32_t obj, uint32_t type, struct props *out)
{
	uint32_t ids[MAX_PROPS];
	uint64_t vals[MAX_PROPS];
	struct drm_mode_obj_get_properties g = {
		.props_ptr = (uintptr_t)ids, .prop_values_ptr = (uintptr_t)vals,
		.count_props = MAX_PROPS, .obj_id = obj, .obj_type = type,
	};
	uint32_t i;

	memset(out, 0, sizeof(*out));
	if (xioctl(DRM_IOCTL_MODE_OBJ_GETPROPERTIES, &g) || g.count_props > MAX_PROPS)
		return;
	out->n = g.count_props;
	for (i = 0; i < out->n; i++) {
		struct drm_mode_get_property p = { .prop_id = ids[i] };

		out->p[i].id = ids[i];
		out->p[i].value = vals[i];
		if (!xioctl(DRM_IOCTL_MODE_GETPROPERTY, &p)) {
			out->p[i].flags = p.flags;
			memcpy(out->p[i].name, p.name, DRM_PROP_NAME_LEN);
		}
	}
}

static const struct prop *find(const struct props *ps, const char *name)
{
	uint32_t i;

	for (i = 0; i < ps->n; i++)
		if (!strncmp(ps->p[i].name, name, DRM_PROP_NAME_LEN))
			return &ps->p[i];
	return NULL;
}

/* the enum entries (or bitmask entries) of a property */
static int enums(uint32_t prop, struct drm_mode_property_enum *e, int max)
{
	struct drm_mode_get_property p = { .prop_id = prop };

	if (xioctl(DRM_IOCTL_MODE_GETPROPERTY, &p) || (int)p.count_enum_blobs > max)
		return -1;
	p.enum_blob_ptr = (uintptr_t)e;
	p.count_values = 0;
	if (xioctl(DRM_IOCTL_MODE_GETPROPERTY, &p))
		return -1;
	return (int)p.count_enum_blobs;
}

/* ---- buffers --------------------------------------------------------------------------------- */

struct fb {
	uint32_t id, handle, pitch, w, h, format;
	uint64_t size;
};

static int make_fb(struct fb *f, uint32_t w, uint32_t h, uint32_t format, uint8_t gray)
{
	struct drm_mode_create_dumb c = { .width = w, .height = h,
					  .bpp = format == DRM_FORMAT_R8 ? 8 : 32 };
	struct drm_mode_map_dumb m = { 0 };
	struct drm_mode_fb_cmd2 a = { 0 };
	void *p;
	int r;

	memset(f, 0, sizeof(*f));
	if ((r = xioctl(DRM_IOCTL_MODE_CREATE_DUMB, &c)))
		return r;
	m.handle = c.handle;
	if ((r = xioctl(DRM_IOCTL_MODE_MAP_DUMB, &m)))
		return r;
	p = mmap(NULL, c.size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, m.offset);
	if (p == MAP_FAILED)
		return -errno;
	memset(p, gray, c.size);	/* R8: that gray; XRGB8888: that gray in every channel */
	munmap(p, c.size);
	a.width = w;
	a.height = h;
	a.pixel_format = format;
	a.handles[0] = c.handle;
	a.pitches[0] = c.pitch;
	if ((r = xioctl(DRM_IOCTL_MODE_ADDFB2, &a)))
		return r;
	*f = (struct fb){ .id = a.fb_id, .handle = c.handle, .pitch = c.pitch, .w = w, .h = h,
			  .format = format, .size = c.size };
	return 0;
}

/* ---- atomic commits --------------------------------------------------------------------------- */

#define MAX_SET 64

struct commit {
	uint32_t n;
	uint32_t obj[MAX_SET], prop[MAX_SET];
	uint64_t val[MAX_SET];
};

static void set(struct commit *c, uint32_t obj, uint32_t type, const char *name, uint64_t val)
{
	struct props ps;
	const struct prop *p;

	get_props(obj, type, &ps);
	p = find(&ps, name);
	if (!p || c->n == MAX_SET) {
		fprintf(stderr, "no property %s on object %u\n", name, obj);
		return;
	}
	c->obj[c->n] = obj;
	c->prop[c->n] = p->id;
	c->val[c->n] = val;
	c->n++;
}

/* the commit to the kernel: objects with their properties grouped, in the order first seen */
static int commit(const struct commit *c, uint32_t flags)
{
	uint32_t objs[MAX_SET], counts[MAX_SET], props[MAX_SET], nobj = 0, k = 0, i, j;
	uint64_t vals[MAX_SET];
	struct drm_mode_atomic a = { 0 };

	for (i = 0; i < c->n; i++) {
		for (j = 0; j < nobj && objs[j] != c->obj[i]; j++)
			;
		if (j == nobj) {
			objs[nobj] = c->obj[i];
			counts[nobj++] = 0;
		}
	}
	for (j = 0; j < nobj; j++)
		for (i = 0; i < c->n; i++)
			if (c->obj[i] == objs[j]) {
				props[k] = c->prop[i];
				vals[k++] = c->val[i];
				counts[j]++;
			}
	a.flags = flags;
	a.count_objs = nobj;
	a.objs_ptr = (uintptr_t)objs;
	a.count_props_ptr = (uintptr_t)counts;
	a.props_ptr = (uintptr_t)props;
	a.prop_values_ptr = (uintptr_t)vals;
	return xioctl(DRM_IOCTL_MODE_ATOMIC, &a);
}

static void plane_on(struct commit *c, uint32_t plane, uint32_t crtc, const struct fb *f,
		     int32_t x, int32_t y, uint32_t cw, uint32_t ch)
{
	set(c, plane, DRM_MODE_OBJECT_PLANE, "FB_ID", f->id);
	set(c, plane, DRM_MODE_OBJECT_PLANE, "CRTC_ID", crtc);
	set(c, plane, DRM_MODE_OBJECT_PLANE, "SRC_X", 0);
	set(c, plane, DRM_MODE_OBJECT_PLANE, "SRC_Y", 0);
	set(c, plane, DRM_MODE_OBJECT_PLANE, "SRC_W", (uint64_t)f->w << 16);
	set(c, plane, DRM_MODE_OBJECT_PLANE, "SRC_H", (uint64_t)f->h << 16);
	set(c, plane, DRM_MODE_OBJECT_PLANE, "CRTC_X", (uint64_t)(int64_t)x);
	set(c, plane, DRM_MODE_OBJECT_PLANE, "CRTC_Y", (uint64_t)(int64_t)y);
	set(c, plane, DRM_MODE_OBJECT_PLANE, "CRTC_W", cw);
	set(c, plane, DRM_MODE_OBJECT_PLANE, "CRTC_H", ch);
}

/* ---- the device ----------------------------------------------------------------------------- */

static uint32_t crtc, conn, primary, overlays[MAX_PLANES], noverlays, mode_blob;
static struct drm_mode_modeinfo mode;
static uint32_t mw, mh;	/* the mode's size: what the commits fill (S5 checks that it is W x H) */

static int open_device(const char *path)
{
	const char *want = getenv("CONTRACT_DRIVER") ? getenv("CONTRACT_DRIVER") : LIBRA_EPDC_DRIVER_NAME;
	char name[64] = "", p[32];
	struct drm_version v = { .name = name, .name_len = sizeof(name) - 1 };
	int i;

	for (i = 0; i < 8; i++) {
		snprintf(p, sizeof(p), "/dev/dri/card%d", i);
		if (path && strcmp(path, p))
			continue;
		fd = open(p, O_RDWR | O_CLOEXEC);
		if (fd < 0)
			continue;
		memset(name, 0, sizeof(name));
		v.name_len = sizeof(name) - 1;
		if (!xioctl(DRM_IOCTL_VERSION, &v) && !strcmp(name, want))
			return 0;
		close(fd);
		fd = -1;
	}
	return -1;
}

static void device_and_objects(void)
{
	struct drm_get_cap cap = { .capability = DRM_CAP_DUMB_BUFFER };
	struct drm_set_client_cap up = { .capability = DRM_CLIENT_CAP_UNIVERSAL_PLANES, .value = 1 };
	struct drm_set_client_cap at = { .capability = DRM_CLIENT_CAP_ATOMIC, .value = 1 };
	uint32_t crtcs[4], conns[4], encs[4], planes[MAX_PLANES], i;
	struct drm_mode_card_res res = { .crtc_id_ptr = (uintptr_t)crtcs, .connector_id_ptr = (uintptr_t)conns,
					 .encoder_id_ptr = (uintptr_t)encs, .count_crtcs = 4,
					 .count_connectors = 4, .count_encoders = 4 };
	struct drm_mode_get_plane_res pr = { .plane_id_ptr = (uintptr_t)planes, .count_planes = MAX_PLANES };
	struct drm_mode_get_encoder enc = { 0 };
	struct drm_mode_modeinfo modes[64];
	struct drm_mode_get_connector gc = { 0 };
	struct drm_mode_create_blob blob = { 0 };
	struct props ps;
	int primaries = 0, others = 0;
	uint64_t zpos_seen = 0;

	int r;

	/* each ioctl first, then its check: the message shows the values after the call */
	r = xioctl(DRM_IOCTL_GET_CAP, &cap);
	check("S3", !r && cap.value == 1, "dumb buffers (DRM_CAP_DUMB_BUFFER = %llu)", (unsigned long long)cap.value);
	r = xioctl(DRM_IOCTL_SET_CLIENT_CAP, &up) ?: xioctl(DRM_IOCTL_SET_CLIENT_CAP, &at);
	check("S1", !r, "universal planes and atomic accepted (%d)", r);

	r = xioctl(DRM_IOCTL_MODE_GETRESOURCES, &res);
	check("S4", !r && res.count_crtcs == 1 && res.count_connectors == 1 && res.count_encoders == 1,
	      "one CRTC, connector, encoder (%u, %u, %u)", res.count_crtcs, res.count_connectors, res.count_encoders);
	crtc = crtcs[0];
	conn = conns[0];
	enc.encoder_id = encs[0];
	r = xioctl(DRM_IOCTL_MODE_GETENCODER, &enc);
	check("S4", !r && enc.encoder_type == DRM_MODE_ENCODER_NONE, "encoder type NONE (%u)", enc.encoder_type);

	/* the modes: first with count_modes 0, which makes the kernel probe them; then fetch them */
	gc.connector_id = conn;
	if (xioctl(DRM_IOCTL_MODE_GETCONNECTOR, &gc))
		gc.count_modes = 0;
	if (gc.count_modes) {		/* the kernel copies them only into room for all */
		uint32_t n = gc.count_modes <= 64 ? gc.count_modes : 0;

		gc = (struct drm_mode_get_connector){ .connector_id = conn, .modes_ptr = (uintptr_t)modes,
						      .count_modes = n };
		if (!n || xioctl(DRM_IOCTL_MODE_GETCONNECTOR, &gc) || gc.count_modes > n)
			gc.count_modes = 0;
	}
	check("S4", gc.connector_type == DRM_MODE_CONNECTOR_DPI && gc.connection == 1,
	      "connector DPI (%u), connected (%u)", gc.connector_type, gc.connection);
	check("S5", gc.count_modes == 1 && modes[0].hdisplay == W && modes[0].vdisplay == H &&
	      modes[0].vrefresh == 85 && (modes[0].type & DRM_MODE_TYPE_PREFERRED),
	      "one preferred mode 1680x1264@85 (%u modes, %ux%u@%u)", gc.count_modes,
	      gc.count_modes ? modes[0].hdisplay : 0, gc.count_modes ? modes[0].vdisplay : 0,
	      gc.count_modes ? modes[0].vrefresh : 0);
	if (gc.count_modes)
		mode = modes[0];
	mw = gc.count_modes ? mode.hdisplay : W;
	mh = gc.count_modes ? mode.vdisplay : H;
	get_props(conn, DRM_MODE_OBJECT_CONNECTOR, &ps);
	check("S6", find(&ps, "panel orientation") != NULL, "connector has \"panel orientation\"");

	get_props(crtc, DRM_MODE_OBJECT_CRTC, &ps);
	check("S15", find(&ps, "ACTIVE") && find(&ps, "MODE_ID"), "CRTC has ACTIVE and MODE_ID");
	check("S17", find(&ps, "OUT_FENCE_PTR") != NULL, "CRTC has OUT_FENCE_PTR");

	if (xioctl(DRM_IOCTL_MODE_GETPLANERESOURCES, &pr))
		pr.count_planes = 0;
	check("S7", pr.count_planes == 1 + OVERLAYS, "%d planes (%u)", 1 + OVERLAYS,
	      pr.count_planes);
	for (i = 0; i < pr.count_planes && i < MAX_PLANES; i++) {
		uint32_t fmts[128];
		struct drm_mode_get_plane gp = { .plane_id = planes[i] };
		const struct prop *type, *zpos, *rot, *content;
		int xrgb = 0, r8 = 0, n, k, ok;
		uint32_t f;
		struct drm_mode_property_enum e[16];

		get_props(planes[i], DRM_MODE_OBJECT_PLANE, &ps);
		type = find(&ps, "type");
		zpos = find(&ps, "zpos");
		rot = find(&ps, "rotation");
		content = find(&ps, LIBRA_EPDC_PROP_CONTENT);
		if (type && type->value == PLANE_PRIMARY) {
			primaries++;
			primary = planes[i];
		} else if (type && type->value == PLANE_OVERLAY) {
			overlays[noverlays++] = planes[i];
		} else {
			others++;
		}
		/* the formats: first their number, then room for all (the kernel copies only so) */
		if (!xioctl(DRM_IOCTL_MODE_GETPLANE, &gp) && gp.count_format_types <= 128) {
			gp.format_type_ptr = (uintptr_t)fmts;
			if (xioctl(DRM_IOCTL_MODE_GETPLANE, &gp))
				gp.count_format_types = 0;
			for (f = 0; f < gp.count_format_types; f++) {
				xrgb |= fmts[f] == DRM_FORMAT_XRGB8888;
				r8 |= fmts[f] == DRM_FORMAT_R8;
			}
		}
		check("S8", xrgb && r8 && find(&ps, "IN_FORMATS"), "plane %u: XRGB8888 %s, R8 %s, IN_FORMATS %s",
		      planes[i], xrgb ? "yes" : "no", r8 ? "yes" : "no", find(&ps, "IN_FORMATS") ? "yes" : "no");
		check("S7", zpos && (zpos->flags & DRM_MODE_PROP_IMMUTABLE) && zpos->value <= OVERLAYS &&
		      !(zpos_seen & (1ull << zpos->value)) &&
		      ((type && type->value == PLANE_PRIMARY) == (zpos->value == 0)),
		      "plane %u: immutable zpos %llu, unique, 0 only for the primary", planes[i],
		      zpos ? (unsigned long long)zpos->value : 99ull);
		if (zpos && zpos->value < 64)
			zpos_seen |= 1ull << zpos->value;
		n = rot ? enums(rot->id, e, 16) : -1;
		ok = 0;
		for (k = 0; k < n; k++)
			ok |= 1 << e[k].value;
		check("S11", rot && (rot->flags & DRM_MODE_PROP_BITMASK) &&
		      (ok & 0xf) == 0xf,	/* bits 0..3: DRM_MODE_ROTATE_0/90/180/270 */
		      "plane %u: rotation 0/90/180/270", planes[i]);
		{
			static const char *const std[] = { "FB_ID", "CRTC_ID", "SRC_X", "SRC_Y", "SRC_W", "SRC_H",
							    "CRTC_X", "CRTC_Y", "CRTC_W", "CRTC_H", "IN_FENCE_FD",
							    "FB_DAMAGE_CLIPS" };
			char missing[160] = "";
			size_t m;

			for (m = 0; m < sizeof(std) / sizeof(std[0]); m++)
				if (!find(&ps, std[m]) && strlen(missing) + strlen(std[m]) + 2 < sizeof(missing)) {
					strcat(missing, " ");
					strcat(missing, std[m]);
				}
			check("S12", !missing[0], "plane %u: the standard properties%s%s", planes[i],
			      missing[0] ? "; missing:" : "", missing);
		}
		n = content ? enums(content->id, e, 16) : -1;
		ok = n == 3;
		for (k = 0; ok && k < n; k++)
			ok = (e[k].value == LIBRA_EPDC_CONTENT_GRAPHICS &&
			      !strcmp(e[k].name, LIBRA_EPDC_CONTENT_GRAPHICS_NAME)) ||
			     (e[k].value == LIBRA_EPDC_CONTENT_PHOTO && !strcmp(e[k].name, LIBRA_EPDC_CONTENT_PHOTO_NAME)) ||
			     (e[k].value == LIBRA_EPDC_CONTENT_MOTION &&
			      !strcmp(e[k].name, LIBRA_EPDC_CONTENT_MOTION_NAME));
		check("S13", content && (content->flags & DRM_MODE_PROP_ENUM) && ok &&
		      content->value == LIBRA_EPDC_CONTENT_GRAPHICS,
		      "plane %u: %s with graphics/photo/motion, graphics by default", planes[i],
		      LIBRA_EPDC_PROP_CONTENT);
	}
	check("S7", primaries == 1 && noverlays == OVERLAYS && others == 0,
	      "one primary, %d overlays, nothing else (%d, %u, %d)", OVERLAYS, primaries, noverlays,
	      others);

	if (gc.count_modes) {
		blob.data = (uintptr_t)&mode;
		blob.length = sizeof(mode);
		if (!xioctl(DRM_IOCTL_MODE_CREATEPROPBLOB, &blob))
			mode_blob = blob.blob_id;
	}
}

/* ---- behaviour ------------------------------------------------------------------------------ */

static int modeset(const struct fb *f, uint32_t flags)
{
	struct commit c = { 0 };

	set(&c, conn, DRM_MODE_OBJECT_CONNECTOR, "CRTC_ID", crtc);
	set(&c, crtc, DRM_MODE_OBJECT_CRTC, "MODE_ID", mode_blob);
	set(&c, crtc, DRM_MODE_OBJECT_CRTC, "ACTIVE", 1);
	plane_on(&c, primary, crtc, f, 0, 0, mw, mh);
	return commit(&c, DRM_MODE_ATOMIC_ALLOW_MODESET | flags);
}

static void behaviour(void)
{
	struct fb white, xrgb, portrait, small, photo;
	struct commit c;
	int32_t out_fence = -1;
	struct pollfd pf;
	long t0, t;
	char ev[64];
	int r;

	if (!primary || !crtc || !conn || !mode_blob) {
		check("S15", 0, "no objects to commit to");
		return;
	}
	check("S3", !make_fb(&white, mw, mh, DRM_FORMAT_R8, 0xff) && !make_fb(&xrgb, mw, mh, DRM_FORMAT_XRGB8888, 0xff) &&
	      !make_fb(&portrait, mh, mw, DRM_FORMAT_R8, 0xff) && !make_fb(&small, 100, 100, DRM_FORMAT_R8, 0x80) &&
	      !make_fb(&photo, 300, 400, DRM_FORMAT_R8, 0x40), "dumb buffers in R8 and XRGB8888");

	r = modeset(&white, 0);
	check("S15", r == 0, "modeset with an R8 primary (%d)", r);
	r = modeset(&xrgb, DRM_MODE_ATOMIC_TEST_ONLY);
	check("S8", r == 0, "XRGB8888 primary accepted (%d)", r);

	/* S9: the primary covers the whole CRTC */
	memset(&c, 0, sizeof(c));
	plane_on(&c, primary, crtc, &small, 0, 0, 100, 100);
	r = commit(&c, DRM_MODE_ATOMIC_TEST_ONLY);
	check("S9", r == -EINVAL, "a primary smaller than the CRTC: EINVAL (%d)",
	      r);
	/* S10: no scaling */
	memset(&c, 0, sizeof(c));
	plane_on(&c, overlays[0], crtc, &small, 10, 10, 200, 200);
	r = commit(&c, DRM_MODE_ATOMIC_TEST_ONLY);
	check("S10", r == -ERANGE, "a scaled overlay: ERANGE, as drm_atomic_helper_check_plane_state (%d)", r);
	/* S26: an unknown EPD_CONTENT value */
	memset(&c, 0, sizeof(c));
	plane_on(&c, overlays[0], crtc, &photo, 100, 100, 300, 400);
	set(&c, overlays[0], DRM_MODE_OBJECT_PLANE, LIBRA_EPDC_PROP_CONTENT, 7);
	r = commit(&c, DRM_MODE_ATOMIC_TEST_ONLY);
	check("S26", r == -EINVAL, "%s = 7: EINVAL (%d)",
	      LIBRA_EPDC_PROP_CONTENT, r);
	/* S13, S9: a photo overlay, partly outside the CRTC (clipped) */
	memset(&c, 0, sizeof(c));
	plane_on(&c, overlays[0], crtc, &photo, (int32_t)mw - 150, 100, 300, 400);
	set(&c, overlays[0], DRM_MODE_OBJECT_PLANE, LIBRA_EPDC_PROP_CONTENT, LIBRA_EPDC_CONTENT_PHOTO);
	r = commit(&c, DRM_MODE_ATOMIC_TEST_ONLY);
	check("S13", r == 0, "a photo overlay over the CRTC's edge (%d)", r);
	/* S11: portrait drawing on the landscape panel */
	memset(&c, 0, sizeof(c));
	plane_on(&c, primary, crtc, &portrait, 0, 0, mw, mh);
	set(&c, primary, DRM_MODE_OBJECT_PLANE, "rotation", DRM_MODE_ROTATE_90);
	r = commit(&c, DRM_MODE_ATOMIC_TEST_ONLY);
	check("S11", r == 0, "a portrait primary turned by 90 (%d)", r);

	/* S17: taken over within milliseconds - out-fence and flip event */
	memset(&c, 0, sizeof(c));
	plane_on(&c, overlays[0], crtc, &photo, 100, 100, 300, 400);
	set(&c, overlays[0], DRM_MODE_OBJECT_PLANE, LIBRA_EPDC_PROP_CONTENT, LIBRA_EPDC_CONTENT_PHOTO);
	set(&c, crtc, DRM_MODE_OBJECT_CRTC, "OUT_FENCE_PTR", (uintptr_t)&out_fence);
	t0 = now_ms();
	r = commit(&c, DRM_MODE_ATOMIC_NONBLOCK | DRM_MODE_PAGE_FLIP_EVENT);
	check("S17", r == 0 && out_fence >= 0, "nonblocking commit with an out-fence (%d, fence %d)", r, out_fence);
	pf = (struct pollfd){ .fd = out_fence, .events = POLLIN };
	r = out_fence >= 0 && poll(&pf, 1, 2000) == 1;
	t = now_ms() - t0;
	check("S17", r && t <= 100, "the out-fence is set within 100 ms (after %ld ms)", t);
	pf = (struct pollfd){ .fd = fd, .events = POLLIN };
	r = poll(&pf, 1, 2000) == 1 ? (int)read(fd, ev, sizeof(ev)) : -1;
	t = now_ms() - t0;
	check("S17", r >= (int)sizeof(struct drm_event) && ((struct drm_event *)ev)->type == DRM_EVENT_FLIP_COMPLETE &&
	      t <= 100, "the flip event comes within 100 ms (after %ld ms)", t);
	if (out_fence >= 0)
		close(out_fence);

	/* S22: inactive and active again */
	memset(&c, 0, sizeof(c));
	set(&c, crtc, DRM_MODE_OBJECT_CRTC, "ACTIVE", 0);
	r = commit(&c, DRM_MODE_ATOMIC_ALLOW_MODESET);
	check("S22", r == 0, "ACTIVE = 0 (%d)", r);
	r = modeset(&white, 0);
	check("S22", r == 0, "ACTIVE = 1 again (%d)", r);

	/* left as found: the overlay's content kind back to graphics (properties stay, as DRM keeps them) */
	memset(&c, 0, sizeof(c));
	set(&c, overlays[0], DRM_MODE_OBJECT_PLANE, LIBRA_EPDC_PROP_CONTENT, LIBRA_EPDC_CONTENT_GRAPHICS);
	commit(&c, 0);
}

int main(int argc, char **argv)
{
	if (open_device(argc > 1 ? argv[1] : NULL)) {
		check("S1", 0, "a DRM device named %s (/dev/dri/card*)", LIBRA_EPDC_DRIVER_NAME);
		printf("%d of %d checks failed\n", failures, checks);
		return 1;
	}
	check("S1", 1, "a DRM device named %s", LIBRA_EPDC_DRIVER_NAME);
	device_and_objects();
	behaviour();
	printf("%d of %d checks failed\n", failures, checks);
	return failures ? 1 : 0;
}
