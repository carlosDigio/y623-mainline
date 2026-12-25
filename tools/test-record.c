/* Host-side integration test: input is Annex B with one AUD per frame. */
#undef NDEBUG
#include <assert.h>
#include <errno.h>
#include <stdint.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/statvfs.h>
static int low;
static int test_space(const char *path, struct statvfs *s)
{
	(void)path;
	s->f_frsize = 4096;
	s->f_bavail = low ? 0 : 1000000;
	low = 0;
	return 0;
}
#define statvfs(path, out) test_space(path, out)
#define LOG(...) fprintf(stderr, __VA_ARGS__)
#define REC_SECONDS 2
#define REC_DIR "./test-clips"
#include "../userspace/camrtsp/recorder.h"

int main(void)
{
	static uint8_t input[4000000];
	size_t size = fread(input, 1, sizeof input, stdin), begin = 0;
	int frames = 0;
	assert(size && size < sizeof input);
	rec_start();
	assert(rec_enabled);
	rec_push(input, REC_LIMIT + 1, 1, 0);
	assert(rec_gap);
	for (size_t i = 1; i <= size; i++) {
		if (i == size || (i+5 <= size && !memcmp(input+i, "\0\0\0\1\11", 5))) {
			rec_push(input+begin, i-begin, !(frames%30), frames/30.0);
			frames++;
			begin = i;
			usleep(1000);
		}
	}
	rec_finish();
	assert(frames == 150 && rec_used == 0);
	unsigned last = 0, oldest = 0;
	assert(!rec_scan(&last, &oldest) && last == 3 && oldest == 1);
	low = 1;
	assert(rec_space(&last, 3) == 0);
	assert(!rec_scan(&last, &oldest) && oldest == 2);
	assert(access(REC_DIR "/OTHER.TS", F_OK) == 0);
	assert(access(REC_DIR "/R9999999.TS.bak", F_OK) == 0);
	low = 1;
	assert(rec_space(&last, 2) < 0);
	assert(!rec_scan(&last, &oldest) && oldest == 2);
	return 0;
}
