// SPDX-License-Identifier: GPL-2.0
// Date and time burned into NV12 frames before encoding, so streams,
// recordings and snapshots all carry it.
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <time.h>

#define OSD_CHARS	19	/* "27/12/2026 20:35:12" */
#define OSD_MAXSCALE	4
#define OSD_W(s)	((OSD_CHARS * 6 + 2) * (s))
#define OSD_H(s)	(9 * (s))

/* spain (peninsula); override with the TZ environment variable */
#define OSD_DEFAULT_TZ	"CET-1CEST,M3.5.0,M10.5.0/3"

struct osd {
	time_t when;
	int scale;
	uint8_t px[OSD_W(OSD_MAXSCALE) * OSD_H(OSD_MAXSCALE)];
};

static void osd_render(struct osd *o, time_t now, int s)
{
	/* 5x7 glyphs, one byte per row, bit 4 = left column: 0-9 / : */
	static const uint8_t font[12][7] = {
		{ 14, 17, 19, 21, 25, 17, 14 }, { 4, 12, 4, 4, 4, 4, 14 },
		{ 14, 17, 1, 2, 4, 8, 31 },	{ 31, 2, 4, 2, 1, 17, 14 },
		{ 2, 6, 10, 18, 31, 2, 2 },	{ 31, 16, 30, 1, 1, 17, 14 },
		{ 6, 8, 16, 30, 17, 17, 14 },	{ 31, 1, 2, 4, 8, 8, 8 },
		{ 14, 17, 17, 14, 17, 17, 14 },	{ 14, 17, 17, 15, 1, 2, 12 },
		{ 0, 1, 2, 4, 8, 16, 0 },	{ 0, 4, 0, 0, 0, 4, 0 },
	};
	char text[48];
	struct tm tm;
	int w = OSD_W(s);

	localtime_r(&now, &tm);
	snprintf(text, sizeof(text), "%02d/%02d/%04d %02d:%02d:%02d", tm.tm_mday, tm.tm_mon + 1,
		 tm.tm_year + 1900, tm.tm_hour, tm.tm_min, tm.tm_sec);
	memset(o->px, 16, (size_t)w * OSD_H(s));
	for (int i = 0; i < OSD_CHARS && text[i]; i++) {
		int g = text[i] >= '0' && text[i] <= '9' ? text[i] - '0' :
			text[i] == '/' ? 10 : text[i] == ':' ? 11 : -1;
		if (g < 0)
			continue;
		for (int y = 0; y < 7 * s; y++)
			for (int x = 0; x < 5 * s; x++)
				if (font[g][y / s] & (16 >> (x / s)))
					o->px[(y + s) * w + (i * 6 + 1) * s + x] = 235;
	}
	o->when = now;
	o->scale = s;
}

/* top left corner; writes only, safe on uncached mappings */
static void osd_draw(struct osd *o, uint8_t *nv12, unsigned stride, unsigned width,
		     unsigned height, time_t now)
{
	int s = width >= 1280 ? 4 : 2;
	int w = OSD_W(s), h = OSD_H(s), x = 4 * s, y = 4 * s;

	/* nothing to show until ntpd has set the clock (2025-01-01) */
	if (now < 1735689600 || (unsigned)(x + w) > width || (unsigned)(y + h) > height)
		return;
	if (o->when != now || o->scale != s)
		osd_render(o, now, s);
	for (int r = 0; r < h; r++)
		memcpy(nv12 + (size_t)(y + r) * stride + x, o->px + r * w, w);
	/* neutral chroma so the box stays black and white */
	for (int r = y / 2; r < (y + h) / 2; r++)
		memset(nv12 + (size_t)(height + r) * stride + x, 128, w);
}
