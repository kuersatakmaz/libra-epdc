/* SPDX-License-Identifier: GPL-2.0 WITH Linux-syscall-note */
/*
 * Copyright (C) 2026 Kuersat Akmaz
 *
 * libra-epdc: what the DRM driver adds to the standard KMS interface (docs/interface.md).
 *
 * Everything else is standard DRM/KMS. The one addition is a per-plane enum property that says
 * what kind of content the plane carries; the driver chooses waveform and cleaning from it
 * (it never guesses from the pixels). Programs that do not know the property get "graphics".
 */
#ifndef _UAPI_LIBRA_EPDC_H
#define _UAPI_LIBRA_EPDC_H

/* the driver's name (DRM_IOCTL_VERSION) - S1 */
#define LIBRA_EPDC_DRIVER_NAME		"libra-epdc"

/* the per-plane enum property - S13 */
#define LIBRA_EPDC_PROP_CONTENT		"EPD_CONTENT"

enum libra_epdc_content {
	LIBRA_EPDC_CONTENT_GRAPHICS = 0,	/* text, lines, controls (default) */
	LIBRA_EPDC_CONTENT_PHOTO = 1,		/* a grayscale picture that is to stand as it is */
	/*
	 * follows the finger: the driver may trade quality for speed and show images in between
	 * coarsely. A permission, not a promise: a driver may show it as graphics (this one does).
	 */
	LIBRA_EPDC_CONTENT_MOTION = 2,
};

/* the enum's value names, as DRM_IOCTL_MODE_GETPROPERTY lists them */
#define LIBRA_EPDC_CONTENT_GRAPHICS_NAME	"graphics"
#define LIBRA_EPDC_CONTENT_PHOTO_NAME		"photo"
#define LIBRA_EPDC_CONTENT_MOTION_NAME		"motion"

#endif /* _UAPI_LIBRA_EPDC_H */
