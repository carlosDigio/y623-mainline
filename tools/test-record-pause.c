/* Pausing (event recording, record=0) closes the file; resuming starts a new
 * one on the next keyframe. */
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
#define REC_DIR "./paused"
#include "../userspace/camrtsp/recorder.h"

static void wait_closed(void)
{
	for (int i = 0; i < 300 && rec_open; i++)
		usleep(10000);
	assert(!rec_open);
}

int main(void)
{
	static const uint8_t frame[100];
	unsigned last = 0, oldest = 0;
	assert(!mkdir(REC_DIR, 0700));
	rec_start();
	rec_push(frame, sizeof frame, 1, 0);
	rec_push(frame, sizeof frame, 0, 0.1);
	rec_pause(1);
	sleep(1);
	wait_closed();
	rec_push(frame, sizeof frame, 1, 1);	/* ignored while paused */
	assert(!rec_used);
	rec_pause(0);
	rec_push(frame, sizeof frame, 0, 2);	/* waits for a keyframe */
	rec_push(frame, sizeof frame, 1, 3);
	rec_finish();
	assert(!rec_scan(&last, &oldest) && oldest == 1 && last == 2 && !rec_errors);
	return 0;
}
