// Host test driver for userspace/persond/hook.h, see test-hook.sh.
//   test-hook URL_PREFIX step...   step: "1" appeared, "0" gone, "wN" wait N ms
#include <signal.h>
#include <stdarg.h>
#include "../userspace/persond/hook.h"

static void logmsg(const char *fmt, ...)
{
	va_list ap;
	va_start(ap, fmt);
	vfprintf(stderr, fmt, ap);
	va_end(ap);
	fputc('\n', stderr);
}

int main(int argc, char **argv)
{
	char url[256];
	signal(SIGPIPE, SIG_IGN);
	if (argc < 3 || hook_start())
		return 1;
	for (int i = 2; i < argc; i++) {
		if (argv[i][0] == 'w') {
			usleep(atoi(argv[i] + 1) * 1000);
			continue;
		}
		int on = argv[i][0] == '1';
		snprintf(url, sizeof(url), "%s?state=%d", argv[1], on);
		double t = hook_now();
		hook_send(on, url);
		if (hook_now() - t > 0.1)
			return 2;	/* the detector must not wait */
	}
	return 0;
}
