/* SPDX-License-Identifier: GPL-2.0-only */
/* Optional early animation. Only the original fbdev BO is ever written.
 * No request to take DRM master, pan the display or alter the backlight. */
#include <stdio.h>
#include <time.h>
#include <sys/inotify.h>

#define CYCLE_MS 3000
#define HALF_MS (CYCLE_MS / 2)
#define MIN_LEVEL 1500 /* 15% in units of 1/10000 */
#define LIMIT_MS 55000
#define FPS 30

/* Same cubic-bezier(.42,0,.58,1) as CSS ease-in-out. Solve x(t) for
 * the elapsed fraction, then evaluate y(t). Once per frame, not per pixel. */
static unsigned pulse_level(unsigned ms)
{
	unsigned phase = ms % CYCLE_MS;
	if (phase > HALF_MS)
		phase = CYCLE_MS - phase;
	double x = (double)phase / HALF_MS, lo = 0, hi = 1;
	for (unsigned i = 0; i < 18; ++i) {
		double t = (lo + hi) / 2;
		double u = 1 - t;
		if (3*t*u*(0.42*u + 0.58*t) + t*t*t < x)
			lo = t;
		else
			hi = t;
	}
	double t = (lo + hi) / 2;
	return 10000 - (unsigned)((10000 - MIN_LEVEL)*t*t*(3 - 2*t) + 0.5);
}

static uint32_t full[LOGO_H][LOGO_W];

static void cache_logo(const struct fb_var_screeninfo *v)
{
	for (int y = 0; y < LOGO_H; ++y)
		for (int x = 0; x < LOGO_W; ++x) {
			uint32_t rgb = logo_pixel(x, y);
			full[y][x] = ((rgb >> 16) << v->red.offset) |
				(rgb & 0x00ff00) | ((rgb & 255) << v->blue.offset);
		}
}

/* Update exactly 268 x 72 pixels. Avoid writing padding or the other
 * 99% of the screen. A short fbdev transfer ends the optional effect. */
static int pulse_frame(int fd, unsigned stride, unsigned level)
{
	uint32_t row[LOGO_W];
	unsigned char lut[256];
	for (unsigned i = 0; i < 256; ++i)
		lut[i] = (i * level + 5000) / 10000;
	for (int y = 0; y < LOGO_H; ++y) {
		for (int x = 0; x < LOGO_W; ++x) {
			uint32_t p = full[y][x];
			row[x] = 0xff000000u | (lut[p >> 16] << 16) |
				(lut[(p >> 8) & 255] << 8) | lut[p & 255];
		}
		off_t pos = (TOP + y) * stride + LEFT * 4;
		ssize_t used;
		do {
			used = pwrite(fd, row, sizeof(row), pos);
		} while (used < 0 && errno == EINTR);
		if (used != (ssize_t)sizeof(row))
			return -1;
	}
	return 0;
}

/* bootanim.rc starts /system/bin/bootanimation. Watch only that inode.
 * IN_OPEN is delivered by execve before the animation can paint. Logging
 * is optional on Android and must never be the handoff mechanism. */
static int handoff(int events)
{
	struct inotify_event event;
	ssize_t n = read(events, &event, sizeof(event));
	if (n < 0 && errno == EAGAIN)
		return 0;
	return n == sizeof(event) && (event.mask & IN_OPEN) ? 1 : -1;
}

#ifndef V500_LOGO_TEST
static int64_t monotonic_ns(void)
{
	struct timespec ts;
	if (clock_gettime(CLOCK_MONOTONIC, &ts))
		return -1;
	return (int64_t)ts.tv_sec * 1000000000 + ts.tv_nsec;
}

static void pulse(int fd, const struct fb_fix_screeninfo *f,
		  const struct fb_var_screeninfo *v, int events)
{
	cache_logo(v);
	const int64_t start = monotonic_ns();
	for (;;) {
		int64_t now = monotonic_ns();
		if (start < 0 || now < start || now-start >= LIMIT_MS * 1000000LL)
			break;
		if (events >= 0 && handoff(events))
			break;
		unsigned level = pulse_level((now - start) / 1000000);
		if (pulse_frame(fd, f->line_length, level))
			break;
		/* Skip missed frames instead of accumulating timing drift. */
		int64_t next = (now - start) * FPS / 1000000000 + 1;
		int64_t target = start + (next * 1000000000 + FPS - 1) / FPS;
		struct timespec ts = { target / 1000000000, target % 1000000000 };
		int ret;
		do {
			ret = clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, &ts, NULL);
		} while (ret == EINTR);
		if (ret)
			break;
	}
}
#else
#include <assert.h>
#include <stdlib.h>

static void check_pulse(const struct fb_fix_screeninfo *f, const struct fb_var_screeninfo *v)
{
	assert(pulse_level(0)==10000 && pulse_level(750)==5750 &&
	       pulse_level(1500)==1500 && pulse_level(2250)==5750 && pulse_level(3000)==10000);
	for (int t = 0; t <= HALF_MS; ++t) {
		assert(pulse_level(t) == pulse_level(CYCLE_MS - t));
		assert(pulse_level(t) == pulse_level(CYCLE_MS + t));
		if (t)
			assert(pulse_level(t) <= pulse_level(t-1));
	}
	int events = inotify_init1(IN_NONBLOCK | IN_CLOEXEC);
	assert(events >= 0);
	assert(handoff(events)==0);
	/* WSL's host share may omit inotify events. Match Android's local
	 * filesystem with a private temporary inode in the Linux guest. */
	char path[] = "/tmp/v500-logo-test.XXXXXX";
	int sample = mkstemp(path);
	assert(sample >= 0);
	assert(inotify_add_watch(events, path, IN_OPEN | IN_ONESHOT) >= 0);
	int other = open("v500_artwork.h", O_RDONLY);
	assert(other >= 0 && handoff(events)==0);
	close(other);
	int animation = open(path, O_RDONLY);
	assert(!unlink(path));
	close(sample);
	assert(animation >= 0 && handoff(events)==1);
	close(animation);
	close(events);
	assert(handoff(-1)==-1);

	FILE *mock = tmpfile();
	assert(mock);
	int fd = fileno(mock);
	assert(!draw(fd, f, v));
	cache_logo(v);
	assert(pulse_frame(-1, f->line_length, 1500)==-1);
	static uint32_t rows[(LOGO_H + 2) * MAX_STRIDE / 4];
	unsigned bytes = (LOGO_H+2) * f->line_length;
	for (unsigned t = 0; t <= CYCLE_MS; t += 750) {
		unsigned level = pulse_level(t);
		assert(!pulse_frame(fd, f->line_length, level));
		assert(pread(fd, rows, bytes, (TOP-1)*f->line_length)==(ssize_t)bytes);
		for (int y = -1; y <= LOGO_H; ++y)
			for (int x = 0; x < (int)f->line_length/4; ++x) {
				uint32_t p = rows[(y+1)*f->line_length/4+x];
				if (x < LEFT || x >= LEFT+LOGO_W || y < 0 || y >= LOGO_H) {
					assert(!p);
					continue;
				}
				uint32_t original = logo_pixel(x-LEFT, y);
				assert(p >> 24 == 255);
				for (int i = 0; i < 24; i += 8)
					assert(((p>>i)&255) == (((original>>i)&255)*level+5000)/10000);
			}
	}
	assert(!fclose(mock));
	fprintf(stderr, "3s pulse 100/57.5/15/57.5/100%%, bounds, bootanim and failure paths OK\n");
}
#endif
