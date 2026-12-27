/* Video plus audio: writes clips that tools/test-record.sh inspects with ffmpeg. */
#undef NDEBUG
#include <assert.h>
#include <errno.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <unistd.h>

static int test_space(const char *path, struct statvfs *s)
{
	(void)path;
	s->f_frsize = 4096;
	s->f_bavail = 1000000;
	return 0;
}
#define statvfs(path, out) test_space(path, out)
#define LOG(...) fprintf(stderr, __VA_ARGS__)
#define REC_DIR "./audio"
#include "../userspace/camrtsp/recorder.h"

int main(void)
{
	static const uint8_t frame[1000] = { 0, 0, 0, 1, 9 };
	uint8_t tone[REC_AUDIO_MAX];
	unsigned last = 0, oldest = 0;

	memset(tone, 0xaa, sizeof tone);
	assert(!mkdir(REC_DIR, 0700));
	rec_audio = 1;
	rec_start();
	rec_push_audio(tone, sizeof tone, 9.0);	/* before the first keyframe: dropped */
	assert(!rec_used);
	rec_push(frame, sizeof frame, 1, 10.0);
	rec_push_audio(tone, sizeof tone, 9.99);	/* older than the segment */
	for (int i = 0; i < 100; i++) {
		rec_push_audio(tone, i == 99 ? 100 : sizeof tone, 10.0 + i * 0.02);
		usleep(500);
	}
	rec_push(frame, sizeof frame, 0, 12.0);
	rec_finish();
	assert(!rec_used && !rec_errors);
	assert(!rec_scan(&last, &oldest) && last == 1);
	return 0;
}
