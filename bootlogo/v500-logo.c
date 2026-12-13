// SPDX-License-Identifier: GPL-2.0-only
/* V500 Android init service, started after ueventd coldboot.
 * Do not change the mode, panel, power, brightness, KMS ownership or VT.
 * The first Android scanout replaces this buffer without a handoff timer.
 */
#include <errno.h>
#include <fcntl.h>
#include <linux/fb.h>
#include <stdint.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <sys/sysmacros.h>
#include <unistd.h>

#define WIDTH 1200
#define HEIGHT 1920
#define LOGO_W (804 / 3)
#define LOGO_H (216 / 3)
#define LEFT ((WIDTH - LOGO_W) / 2)
#define TOP (HEIGHT * 5 / 6 - LOGO_H / 2)
#define MAX_STRIDE 5120
#define BATCH 16

/* The PNG is indexed, without alpha. The two checkerboard entries are
 * background. Invert the coverage of the dark type on its light matte.
 * Use a separate coverage table for the green head and the eye cutouts.
 * The original pixels, including the space after the artwork, are retained.
 */
#include "v500_artwork.h"
static const uint32_t colors[2][12] = {
	{ 0, 0, 0xffffff, 0, 0x020202, 0, 0x262626, 0xc6c6c6,
	  0x979797, 0, 0x464646, 0x6e6e6e },
	{ 0, 0x3ddc84, 0, 0, 0x020703, 0, 0x0d301d, 0,
	  0, 0x3ddc84, 0x154b2d, 0 },
};

/* The mark occupies x = 56..859 and y = 0..215 in the indexed raster.
 * Average all nine samples, including the background at letter edges.
 * Picking every third pixel would erase strokes in the small caption. */
static uint32_t logo_pixel(int x, int y)
{
	unsigned r = 0, g = 0, b = 0;
	for (int dy = 0; dy < 3; dy++)
		for (int dx = 0; dx < 3; dx++) {
			int sx = 56 + x * 3 + dx;
			uint32_t rgb = colors[sx >= 630][artwork[y * 3 + dy][sx]];
			r += rgb >> 16;
			g += (rgb >> 8) & 255;
			b += rgb & 255;
		}
	return ((r + 4) / 9 << 16) | ((g + 4) / 9 << 8) | ((b + 4) / 9);
}

static int suitable(const struct fb_fix_screeninfo *f, const struct fb_var_screeninfo *v)
{
	return !strncmp(f->id, "msmdrmfb", sizeof(f->id)) &&
	       f->type == FB_TYPE_PACKED_PIXELS && f->visual == FB_VISUAL_TRUECOLOR &&
	       v->xres == WIDTH && v->yres == HEIGHT && !v->xoffset && !v->yoffset &&
	       v->xres_virtual >= WIDTH && v->yres_virtual >= HEIGHT &&
	       v->bits_per_pixel == 32 && !v->nonstd && !v->grayscale &&
	       v->red.length == 8 && v->green.length == 8 && v->blue.length == 8 &&
	       !v->red.msb_right && !v->green.msb_right && !v->blue.msb_right &&
	       (v->red.offset == 16 || v->red.offset == 0) &&
	       v->blue.offset == 16 - v->red.offset && v->green.offset == 8 &&
	       f->line_length >= WIDTH * 4 && f->line_length <= MAX_STRIDE &&
	       !(f->line_length % 4) && f->smem_len >= f->line_length * HEIGHT;
}

static int draw(int fd, const struct fb_fix_screeninfo *f, const struct fb_var_screeninfo *v)
{
	static uint32_t rows[BATCH * MAX_STRIDE / 4];
	const unsigned stride = f->line_length / 4;
	if (!suitable(f, v))
		return 2;
	for (int y = 0; y < HEIGHT; y += BATCH) {
		memset(rows, 0, sizeof(rows));
		for (int n = 0; n < BATCH; n++) {
			int sy = y + n - TOP;
			if (sy < 0 || sy >= LOGO_H)
				continue;
			for (int x = 0; x < LOGO_W; x++) {
				uint32_t rgb = logo_pixel(x, sy);
				uint32_t p = ((rgb >> 16) << v->red.offset) |
					(rgb & 0x00ff00) | ((rgb & 255) << v->blue.offset);
				rows[n * stride + LEFT + x] = p | 0xff000000u;
			}
		}
		size_t todo = BATCH * f->line_length;
		const unsigned char *p = (const unsigned char *)rows;
		while (todo) {
			ssize_t used = write(fd, p, todo);
			if (used < 0 && errno == EINTR)
				continue;
			if (used <= 0)
				return 3;
			p += used;
			todo -= used;
		}
	}
	return 0;
}

#include "pulse.h"

static int skip_mode(const char *mode)
{
	return !strcmp(mode, "charger") || !strcmp(mode, "chargerlogo") ||
		!strcmp(mode, "recovery");
}

#ifndef V500_LOGO_TEST
#include <sys/system_properties.h>

static int normal_boot(void)
{
	char mode[PROP_VALUE_MAX] = {0};
	__system_property_get("ro.bootmode", mode);
	if (skip_mode(mode))
		return 0;
	__system_property_get("ro.boot.mode", mode);
	return !skip_mode(mode);
}

int main(void)
{
	struct fb_fix_screeninfo f;
	struct fb_var_screeninfo v;
	struct stat st;
	if (!normal_boot())
		return 0;

	int fd = open("/dev/graphics/fb0", O_RDWR | O_CLOEXEC | O_NOFOLLOW);
	if (fd < 0 || fstat(fd, &st) || !S_ISCHR(st.st_mode) ||
	    major(st.st_rdev) != 29 || minor(st.st_rdev) != 0 ||
	    ioctl(fd, FBIOGET_FSCREENINFO, &f) || ioctl(fd, FBIOGET_VSCREENINFO, &v) ||
	    !suitable(&f, &v))
		return 1;

	/* Arm before drawing. The init property trigger is an independent
	 * fallback if the inotify watch cannot be established. */
	int events = inotify_init1(IN_NONBLOCK | IN_CLOEXEC);
	if (events >= 0 && inotify_add_watch(events, "/system/bin/bootanimation",
					    IN_OPEN | IN_ONESHOT) < 0) {
		close(events);
		events = -1;
	}
	int ret = draw(fd, &f, &v);
	if (!ret)
		pulse(fd, &f, &v, events);
	if (events >= 0)
		close(events);
	close(fd);
	return ret;
}
#else
#include <assert.h>
int main(void)
{
	assert(LEFT == 466 && TOP == 1564 && LOGO_W == 268 && LOGO_H == 72);
	assert(logo_pixel(235, 62) == 0x3ddc84);
	assert(logo_pixel(0, 0) == 0);
	struct fb_fix_screeninfo f = { .id = "msmdrmfb", .visual = FB_VISUAL_TRUECOLOR,
		.smem_len = 4864 * HEIGHT, .line_length = 4864 };
	struct fb_var_screeninfo v = { .xres = WIDTH, .yres = HEIGHT,
		.xres_virtual = WIDTH, .yres_virtual = HEIGHT, .bits_per_pixel = 32,
		.red = {16,8,0}, .green = {8,8,0}, .blue = {0,8,0} };
	assert(suitable(&f,&v));
	--f.smem_len; assert(draw(-1,&f,&v)==2); ++f.smem_len;
	v.bits_per_pixel=16; assert(draw(-1,&f,&v)==2); v.bits_per_pixel=32;
	v.yoffset=1; assert(draw(-1,&f,&v)==2); v.yoffset=0;
	f.line_length=4096; assert(draw(-1,&f,&v)==2); f.line_length=4864;
	f.id[0]='x'; assert(draw(-1,&f,&v)==2); f.id[0]='m';
	v.red.offset=0; v.blue.offset=16; assert(suitable(&f,&v));
	v.red.offset=16; v.blue.offset=0;
	assert(draw(-1,&f,&v)==3);
	assert(skip_mode("charger") && skip_mode("chargerlogo") && skip_mode("recovery"));
	assert(!skip_mode("normal") && !skip_mode("unknown") && !skip_mode(""));
	check_pulse(&f, &v);
	return draw(1, &f, &v);
}
#endif
