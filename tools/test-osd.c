// Host test: draw on fake frames, check the pixels, dump the main one as PGM.
#include <assert.h>
#include <stdlib.h>
#include "../userspace/camrtsp/osd.h"

int main(int argc, char **argv)
{
	static struct osd main_osd, sub_osd;
	setenv("TZ", OSD_DEFAULT_TZ, 1);
	tzset();
	unsigned w = 640, h = 360, stride = 672;
	uint8_t *f = malloc(stride * h * 3 / 2);

	memset(f, 90, stride * h * 3 / 2);
	unsigned x = w - OSD_W(2) - 8;	/* right aligned, 8 px margin */
	osd_draw(&sub_osd, f, stride, w, h, 0);
	assert(f[9 * stride + x + 1] == 90);		/* clock not set: untouched */
	osd_draw(&sub_osd, f, stride, w, h, 1798400112);
	assert(f[8 * stride + x] == 16 && f[(h + 4) * stride + x] == 128);
	assert(f[8 * stride + x + OSD_W(2)] == 90 && f[8 * stride + x - 1] == 90);
	assert(f[7 * stride + x] == 90 && f[8 * stride + 8] == 90);
	memset(f, 90, stride * h * 3 / 2);
	osd_draw(&main_osd, f, stride, 100, h, 1798400112);	/* too small */
	assert(f[9 * stride + 9] == 90);

	w = 1920, h = 1080, stride = 1920;
	f = realloc(f, stride * h * 3 / 2);
	memset(f, 90, stride * h * 3 / 2);
	osd_draw(&main_osd, f, stride, w, h, argc > 2 ? atol(argv[2]) : 1798400112);
	if (argc > 1) {
		FILE *o = fopen(argv[1], "wb");
		fprintf(o, "P5 640 80 255\n");
		for (int r = 0; r < 80; r++)
			fwrite(f + (size_t)r * stride + w - 640, 1, 640, o);
		fclose(o);
	}
	puts("osd: ok");
	return 0;
}
