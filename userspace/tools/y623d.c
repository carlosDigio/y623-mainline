// y623d: small management API for Home Assistant, plus runtime settings.
//
//   y623d            serve the API on port 8623 (needs /etc/y623d.token)
//   y623d -a         only turn the stored settings into control files, then exit
//
//   GET  /api/status            GET  /api/config
//   POST /api/config            (application/x-www-form-urlencoded)
//   POST /api/reboot            POST /api/video/restart
//   GET  /api/phones            (known phones; looks for them for 10 s)
//   GET  /api/recordings?offset=0&limit=50
//   GET  /api/recordings/R0000001.TS
// Every request needs "Authorization: Bearer <token>".
// Y623_ROOT (environment) prefixes every path, for host tests.
#define _GNU_SOURCE
#include <arpa/inet.h>
#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <ifaddrs.h>
#include <net/if.h>
#include <netinet/in.h>
#include <poll.h>
#include <signal.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <sys/time.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>
#ifdef __linux__
#include <linux/gpio.h>
#include <linux/if_packet.h>
#include <sys/ioctl.h>
#endif

#define FW_VERSION "5.9.2"
/* camrtsp -L for this lens (see camera.conf); needs about 7 MB of RAM */
#define LENS "f1100,0.95"
#define GPIO_LED 237
#define GPIO_IR_LED 232

static const char *root = "";

static const char *path(const char *p)
{
	static char buf[4][512];
	static int i;
	i = (i + 1) & 3;
	snprintf(buf[i], sizeof(buf[i]), "%s%s", root, p);
	return buf[i];
}

/* ---------------------------------------------------------------- settings */

enum { T_BOOL, T_INT, T_ENUM, T_URL, T_PHONES };
struct setting { const char *key; int type, min, max; char val[200]; const char *choices; };
static struct setting S[] = {
	{ "privacy", T_BOOL, 0, 1, "0" },
	{ "surveillance", T_BOOL, 0, 1, "1" },
	{ "recording", T_BOOL, 0, 1, "1" },
	{ "mic", T_BOOL, 0, 1, "1" },
	{ "mic_gain", T_INT, 0, 31, "-1" },	/* -1: codec default */
	{ "led", T_BOOL, 0, 1, "1" },
	{ "notify", T_BOOL, 0, 1, "1" },
	{ "night", T_ENUM, 0, 0, "auto", "auto|day|night" },
	{ "rec_mode", T_ENUM, 0, 0, "continuous", "continuous|event" },
	{ "segment_s", T_INT, 60, 900, "300" },
	{ "fps", T_INT, 5, 30, "30" },
	{ "quality", T_ENUM, 0, 0, "high", "high|medium|low" },
	{ "lens_correction", T_BOOL, 0, 1, "0" },
	{ "threshold", T_INT, 20, 95, "45" },
	{ "interval_ms", T_INT, 250, 2000, "250" },
	{ "frames_on", T_INT, 1, 10, "2" },
	{ "hold_s", T_INT, 1, 120, "10" },
	{ "hook", T_URL, 0, 0, "" },
	{ "phones", T_PHONES, 0, 0, "" },	/* MAC or IPv4 addresses, comma separated */
};
#define NS (int)(sizeof(S) / sizeof(S[0]))

static struct setting *find(const char *k)
{
	for (int i = 0; i < NS; i++)
		if (!strcmp(S[i].key, k))
			return &S[i];
	return NULL;
}

static int on(const char *k) { return atoi(find(k)->val); }

static int parse_phones(const char *v, int store);

static int valid(const struct setting *s, const char *v)
{
	size_t n = strlen(v);
	if (n >= sizeof(s->val))
		return 0;
	if (s->type == T_BOOL || s->type == T_INT) {
		if (!n || n > 6 || strspn(v, "0123456789") != n)
			return 0;
		int x = atoi(v);
		return x >= s->min && x <= s->max;
	}
	if (s->type == T_ENUM) {
		for (const char *c = s->choices; n && *c; c += strcspn(c, "|"), c += !!*c)
			if (strcspn(c, "|") == n && !strncmp(c, v, n))
				return 1;
		return 0;
	}
	if (s->type == T_PHONES)
		return parse_phones(v, 0) >= 0;
	/* URL: empty, or plain http without characters that would break JSON */
	if (!n)
		return 1;
	if (strncmp(v, "http://", 7))
		return 0;
	for (size_t i = 0; i < n; i++)
		if (!isgraph((unsigned char)v[i]) || v[i] == '"' || v[i] == '\\')
			return 0;
	return 1;
}

static int write_file(const char *file, const char *fmt, ...)
{
	char tmp[560];
	snprintf(tmp, sizeof(tmp), "%s.new", path(file));
	int fd = open(tmp, O_WRONLY | O_CREAT | O_TRUNC, 0600);
	if (fd < 0)
		return -1;
	FILE *f = fdopen(fd, "w");
	va_list ap;
	va_start(ap, fmt);
	vfprintf(f, fmt, ap);
	va_end(ap);
	if (fclose(f))
		return -1;
	return rename(tmp, path(file));
}

/* value of "key=" in a key=value file, or def */
static void kv(const char *file, const char *key, char *out, size_t n, const char *def)
{
	snprintf(out, n, "%s", def);
	FILE *f = fopen(path(file), "r");
	if (!f)
		return;
	char line[512];
	size_t kl = strlen(key);
	while (fgets(line, sizeof(line), f))
		if (!strncmp(line, key, kl) && line[kl] == '=') {
			line[strcspn(line, "\r\n")] = 0;
			snprintf(out, n, "%s", line + kl + 1);
			break;
		}
	fclose(f);
}

static long kvl(const char *file, const char *key, long def)
{
	char v[64], d[32];
	snprintf(d, sizeof(d), "%ld", def);
	kv(file, key, v, sizeof(v), d);
	return atol(v);
}

static void load_settings(void)
{
	for (int i = 0; i < NS; i++) {
		char v[200];
		kv("/tmp/y623/settings", S[i].key, v, sizeof(v), S[i].val);
		if (valid(&S[i], v))
			strcpy(S[i].val, v);
	}
}

/* ------------------------------------------------------------ known phones */

/*
 * Which of the listed phones are on the camera's Wi-Fi right now. The proof is
 * an ARP frame received from the phone, never the kernel's neighbour table,
 * which keeps an entry for a while after the phone has left. We send ARP
 * requests ourselves and also hear the ones a phone broadcasts when it joins.
 */
#define MAX_PHONES 10
#define LOOK_S 10	/* a request to /api/phones keeps us looking this long */
#define PROBE_S 30	/* background check of the phones whose IP is known */
/* Whole-network searches are paced: a burst of requests stalls the board (the
 * Wi-Fi driver logs every ARP frame). 4 every 50 ms cover a /24 in 3.2 s. */
#define SWEEP_BATCH 4
#define SWEEP_AGAIN_S 8	/* between searches while looking for a phone */
#define SWEEP_S 300	/* background search for a phone whose IP is not known */
struct phone { char text[18]; int by_mac; unsigned char mac[6]; uint32_t ip; long seen; };
static struct phone ph[MAX_PHONES];
static int nph, arp_fd = -1, arp_if;
static int sweep = 256;		/* next host number to ask for, 256: idle */
static long look_until, last_probe = -PROBE_S, last_sweep = -SWEEP_S;
static uint32_t my_ip, my_mask;	/* network order */
static unsigned char my_mac[6];

static long mono(void)
{
	struct timespec t;
	clock_gettime(CLOCK_MONOTONIC, &t);
	return (long)t.tv_sec;
}

static int parse_mac(const char *s, unsigned char *mac)
{
	unsigned m[6];
	int n = 0;
	if (strlen(s) != 17 || strspn(s, "0123456789abcdefABCDEF:") != 17 ||
	    sscanf(s, "%2x:%2x:%2x:%2x:%2x:%2x%n", &m[0], &m[1], &m[2], &m[3], &m[4], &m[5], &n) != 6 ||
	    n != 17)
		return 0;
	for (int i = 0; i < 6; i++)
		mac[i] = m[i];
	return 1;
}

/* number of phones in a comma separated list, or -1 if any of them is wrong */
static int parse_phones(const char *v, int store)
{
	struct phone list[MAX_PHONES];
	int n = 0;
	memset(list, 0, sizeof(list));
	while (*v) {
		struct phone *p = &list[n];
		size_t len = strcspn(v, ",");
		if (n == MAX_PHONES || !len || len >= sizeof(p->text))
			return -1;
		memcpy(p->text, v, len);
		struct in_addr a;
		if (parse_mac(p->text, p->mac)) {
			if (p->mac[0] & 1)	/* multicast */
				return -1;
			p->by_mac = 1;
		} else if (inet_pton(AF_INET, p->text, &a) == 1 && a.s_addr) {
			p->ip = a.s_addr;
		} else {
			return -1;
		}
		n++;
		v += len;
		if (*v && !*++v)	/* trailing comma */
			return -1;
	}
	if (!store)
		return n;
	for (int i = 0; i < n; i++) {
		list[i].seen = -1;
		for (int j = 0; j < nph; j++)	/* keep what we know of the others */
			if (!strcasecmp(list[i].text, ph[j].text)) {
				list[i].ip = ph[j].ip;
				list[i].seen = ph[j].seen;
			}
	}
	memcpy(ph, list, sizeof(ph));
	nph = n;
	last_probe = -PROBE_S;
	last_sweep = -SWEEP_S;
	return n;
}

/* 28 byte Ethernet/IPv4 ARP body */
static void arp_build(unsigned char *b, int op, const unsigned char *mac, uint32_t ip, uint32_t target)
{
	static const unsigned char head[] = { 0, 1, 8, 0, 6, 4, 0 };
	memset(b, 0, 28);
	memcpy(b, head, sizeof(head));
	b[7] = op;
	memcpy(b + 8, mac, 6);
	memcpy(b + 14, &ip, 4);
	memcpy(b + 24, &target, 4);
}

static void arp_input(const unsigned char *b, ssize_t n)
{
	static const unsigned char head[] = { 0, 1, 8, 0, 6, 4, 0 };
	uint32_t ip;
	if (n < 28 || memcmp(b, head, sizeof(head)) || (b[7] != 1 && b[7] != 2))
		return;
	memcpy(&ip, b + 14, 4);
	for (int i = 0; i < nph; i++) {
		if (ph[i].by_mac ? memcmp(ph[i].mac, b + 8, 6) != 0 : ph[i].ip != ip)
			continue;
		ph[i].seen = mono();
		if (ip)		/* zero while the phone checks that its address is free */
			ph[i].ip = ip;
	}
}

static int on_link(uint32_t ip) { return my_ip && !((ip ^ my_ip) & my_mask); }

/* address of wlan0; the socket stays open while the interface is the same */
static int arp_open(void)
{
#ifdef __linux__
	struct ifaddrs *all, *a;
	int idx = if_nametoindex("wlan0");
	my_ip = 0;
	if (*root || !idx || getifaddrs(&all))
		return -1;
	for (a = all; a; a = a->ifa_next) {
		if (!a->ifa_addr || strcmp(a->ifa_name, "wlan0"))
			continue;
		if (a->ifa_addr->sa_family == AF_INET && a->ifa_netmask) {
			my_ip = ((struct sockaddr_in *)a->ifa_addr)->sin_addr.s_addr;
			my_mask = ((struct sockaddr_in *)a->ifa_netmask)->sin_addr.s_addr;
		} else if (a->ifa_addr->sa_family == AF_PACKET) {
			memcpy(my_mac, ((struct sockaddr_ll *)a->ifa_addr)->sll_addr, 6);
		}
	}
	freeifaddrs(all);
	if (!my_ip)
		return -1;
	if (arp_fd >= 0 && arp_if == idx)
		return 0;
	if (arp_fd >= 0)
		close(arp_fd);
	arp_fd = socket(AF_PACKET, SOCK_DGRAM | SOCK_CLOEXEC | SOCK_NONBLOCK, htons(0x0806));
	struct sockaddr_ll l = { .sll_family = AF_PACKET, .sll_protocol = htons(0x0806), .sll_ifindex = idx };
	if (arp_fd >= 0 && bind(arp_fd, (struct sockaddr *)&l, sizeof(l))) {
		close(arp_fd);
		arp_fd = -1;
	}
	arp_if = idx;
	return arp_fd < 0 ? -1 : 0;
#else
	return -1;
#endif
}

static void arp_ask(uint32_t ip)
{
#ifdef __linux__
	unsigned char b[28];
	struct sockaddr_ll to = { .sll_family = AF_PACKET, .sll_protocol = htons(0x0806),
				  .sll_ifindex = arp_if, .sll_halen = 6 };
	memset(to.sll_addr, 0xff, 6);
	arp_build(b, 1, my_mac, my_ip, ip);
	sendto(arp_fd, b, sizeof(b), 0, (struct sockaddr *)&to, sizeof(to));
#else
	(void)ip;
#endif
}

/* a packet to the mDNS port also gets an answer from an iPhone that sleeps */
static void wake(uint32_t ip)
{
	static int fd = -1;
	static const char q[12];	/* empty DNS message */
	if (fd < 0 && (fd = socket(AF_INET, SOCK_DGRAM, 0)) >= 0) {
		fcntl(fd, F_SETFD, FD_CLOEXEC);
		fcntl(fd, F_SETFL, O_NONBLOCK);
	}
	struct sockaddr_in to = { .sin_family = AF_INET, .sin_port = htons(5353) };
	to.sin_addr.s_addr = ip;
	sendto(fd, q, sizeof(q), 0, (struct sockaddr *)&to, sizeof(to));
}

/* host tests: every "ip mac" line in arp.test is a phone that answers */
static void arp_fake(void)
{
	FILE *f = fopen(path("/tmp/arp.test"), "r");
	char ip[20], mac[20];
	unsigned char b[28], m[6];
	struct in_addr a;
	while (f && fscanf(f, "%19s %19s", ip, mac) == 2)
		if (parse_mac(mac, m) && inet_pton(AF_INET, ip, &a) == 1) {
			arp_build(b, 2, m, a.s_addr, 0);
			arp_input(b, sizeof(b));
		}
	if (f)
		fclose(f);
}

/* called on every turn of the main loop; returns the longest wait in ms */
static int phones_tick(void)
{
	long now = mono();
	int looking = now < look_until, missing = 0, unknown = 0;
	if (!nph) {
		if (arp_fd >= 0)
			close(arp_fd);
		arp_fd = -1;
		sweep = 256;
		return 1000;
	}
	for (int i = 0; i < nph; i++) {
		int gone = ph[i].seen < 0 || now - ph[i].seen > 3;
		missing |= ph[i].by_mac && gone;
		unknown |= ph[i].by_mac && !ph[i].ip;
	}
	if (now - last_probe >= (looking ? 1 : PROBE_S)) {
		last_probe = now;
		if (*root)
			arp_fake();
		else if (!arp_open())
			for (int i = 0; i < nph; i++)
				if (ph[i].ip && on_link(ph[i].ip) && ph[i].ip != my_ip) {
					arp_ask(ph[i].ip);
					wake(ph[i].ip);
				}
	}
	/* a phone listed by MAC may have a new address: ask the whole /24 */
	if (sweep > 255 && ((looking && missing && now - last_sweep >= SWEEP_AGAIN_S) ||
			    (unknown && now - last_sweep >= SWEEP_S))) {
		last_sweep = now;
		if (!arp_open())
			sweep = 1;
	}
	for (int i = 0; i < SWEEP_BATCH && sweep < 255; i++, sweep++) {
		uint32_t ip = htonl((ntohl(my_ip) & 0xffffff00u) | (unsigned)sweep);
		if (ip != my_ip && on_link(ip))
			arp_ask(ip);
	}
	if (sweep == 255)
		sweep = 256;
	return sweep < 255 ? 50 : 1000;
}

static void phones_receive(void)
{
	unsigned char b[64];
	ssize_t n;
	for (int i = 0; i < 64 && (n = recv(arp_fd, b, sizeof(b), 0)) > 0; i++)
		arp_input(b, n);
}

/* ------------------------------------------------------------ side effects */

/* pid of the first process called name, or 0 */
static int pid_of(const char *name)
{
	DIR *d = opendir(path("/proc"));
	if (!d)
		return 0;
	struct dirent *e;
	int pid = 0;
	while (!pid && (e = readdir(d))) {
		if (!isdigit((unsigned char)e->d_name[0]))
			continue;
		char p[320], comm[32] = "";
		snprintf(p, sizeof(p), "/proc/%s/comm", e->d_name);
		FILE *f = fopen(path(p), "r");
		if (!f)
			continue;
		if (fgets(comm, sizeof(comm), f))
			comm[strcspn(comm, "\n")] = 0;
		fclose(f);
		if (!strcmp(comm, name))
			pid = atoi(e->d_name);
	}
	closedir(d);
	return pid;
}

/* request one output line; returns the line fd (keeps the value while open) */
static int gpio_hold(unsigned line, int value)
{
#ifdef __linux__
	if (*root)
		return -1;
	struct gpio_v2_line_request r = { 0 };
	int fd = open("/dev/gpiochip0", O_RDWR | O_CLOEXEC);
	if (fd < 0)
		return -1;
	r.offsets[0] = line;
	r.num_lines = 1;
	r.config.flags = GPIO_V2_LINE_FLAG_OUTPUT;
	r.config.num_attrs = 1;
	r.config.attrs[0].attr.id = GPIO_V2_LINE_ATTR_ID_OUTPUT_VALUES;
	r.config.attrs[0].attr.values = value;
	r.config.attrs[0].mask = 1;
	strcpy(r.consumer, "y623d");
	int rc = ioctl(fd, GPIO_V2_GET_LINE_IOCTL, &r);
	close(fd);
	return rc < 0 ? -1 : r.fd;
#else
	(void)line; (void)value;
	return -1;
#endif
}

static int led_fd = -1, led_restore, ir_pending;

/* called about once a second: things that may need a retry */
static void housekeeping(void)
{
	if (!on("led") && led_fd < 0) {
		led_fd = gpio_hold(GPIO_LED, 1);	/* active low; busy while wifi-up blinks */
	} else if (on("led") && (led_fd >= 0 || led_restore)) {
		if (led_fd >= 0)
			close(led_fd);
		led_fd = -1;
		int fd = gpio_hold(GPIO_LED, 0);
		if (fd >= 0) {
			close(fd);
			led_restore = 0;
		}
	}
	if (ir_pending && !pid_of("camrtsp")) {
		int fd = gpio_hold(GPIO_IR_LED, 0);
		if (fd >= 0)
			close(fd);
		ir_pending = 0;
	}
}

/* turn the settings into the files camrtsp, persond and camera-up read */
static void apply(void)
{
	static char night_applied[8], args_applied[32];
	int privacy = on("privacy");
	const char *hook = find("hook")->val, *q = find("quality")->val;
	const char *sep = strchr(hook, '?') ? "&" : "?";
	int restart = 0;

	parse_phones(find("phones")->val, 1);
	mkdir(path("/tmp/y623"), 0700);
	write_file("/tmp/y623/ctl", "mic=%d\ngain=%d\nrecord=%d\nevent=%d\nsegment=%d\nfps=%d\n",
		   on("mic"), on("mic_gain"), on("recording"), !strcmp(find("rec_mode")->val, "event"),
		   on("segment_s"), on("fps"));
	/* shared with onvifd (IrCutFilter): only write when our setting changes */
	if (strcmp(night_applied, find("night")->val)) {
		snprintf(night_applied, sizeof(night_applied), "%s", find("night")->val);
		write_file("/tmp/camrtsp.ctl", "mode=%s\n", night_applied);
	}
	/* encoder settings camera-up appends to the camrtsp command line */
	char args[32], old[32] = "";
	int qp = !strcmp(q, "low") ? 38 : !strcmp(q, "medium") ? 34 : 30;
	snprintf(args, sizeof(args), "-q %d%s", qp, on("lens_correction") ? " -L " LENS : "");
	FILE *f = fopen(path("/tmp/y623/camrtsp.args"), "r");
	if (f) {
		if (fgets(old, sizeof(old), f))
			old[strcspn(old, "\n")] = 0;
		fclose(f);
	}
	if (strcmp(args, args_applied[0] ? args_applied : old)) {
		write_file("/tmp/y623/camrtsp.args", "%s\n", args);
		restart = args_applied[0] || old[0];
	}
	snprintf(args_applied, sizeof(args_applied), "%s", args);
	char on_url[240] = "", off_url[240] = "";
	if (*hook) {
		snprintf(on_url, sizeof(on_url), "%s%sstate=1", hook, sep);
		snprintf(off_url, sizeof(off_url), "%s%sstate=0", hook, sep);
	}
	write_file("/tmp/y623/persond.ctl",
		   "enabled=%d\nthreshold=%d\ninterval_ms=%s\nframes_on=%s\nhold_s=%s\non_url=%s\noff_url=%s\n",
		   on("surveillance") && !privacy, on("threshold"), find("interval_ms")->val,
		   find("frames_on")->val, find("hold_s")->val, on_url, off_url);
	if (privacy) {
		if (access(path("/tmp/y623/privacy"), F_OK)) {
			/* flag first: camera-up and camrtsp both honour it */
			write_file("/tmp/y623/privacy", "1\n");
			restart = 1;	/* SIGTERM closes the current recording */
			ir_pending = 1;
		}
		unlink(path("/tmp/detframe"));	/* last picture, in RAM */
	} else {
		unlink(path("/tmp/y623/privacy"));
		ir_pending = 0;
	}
	if (restart && !*root) {
		int pid = pid_of("camrtsp");
		if (pid)
			kill(pid, SIGTERM);
	}
}

static void persist(void)
{
	char buf[2048];
	size_t n = 0;
	for (int i = 0; i < NS; i++)
		n += snprintf(buf + n, sizeof(buf) - n, "%s=%s\n", S[i].key, S[i].val);
	mkdir(path("/tmp/y623"), 0700);
	write_file("/tmp/y623/settings", "%s", buf);
	if (!*root && !fork()) {
		execl("/bin/y-settings", "y-settings", "save", (char *)NULL);
		_exit(127);
	}
}

/* ------------------------------------------------------------------ output */

struct str { char b[8192]; size_t n; };
static void add(struct str *s, const char *fmt, ...)
{
	va_list ap;
	va_start(ap, fmt);
	int n = vsnprintf(s->b + s->n, sizeof(s->b) - s->n, fmt, ap);
	va_end(ap);
	if (n > 0)
		s->n = s->n + n < sizeof(s->b) ? s->n + n : sizeof(s->b) - 1;
}

static void send_all(int fd, const void *p, size_t n)
{
	while (n) {
		ssize_t w = write(fd, p, n);
		if (w <= 0)
			return;
		p = (const char *)p + w;
		n -= w;
	}
}

static void reply(int fd, int code, const char *body)
{
	char h[256];
	int n = snprintf(h, sizeof(h), "HTTP/1.1 %d %s\r\nContent-Type: application/json\r\n"
			 "Content-Length: %zu\r\nCache-Control: no-store\r\nConnection: close\r\n\r\n",
			 code, code == 200 ? "OK" : "Error", strlen(body));
	send_all(fd, h, n);
	send_all(fd, body, strlen(body));
}

static void config_json(struct str *s)
{
	add(s, "{");
	for (int i = 0; i < NS; i++) {
		if (S[i].type == T_BOOL || S[i].type == T_INT)
			add(s, "%s\"%s\":%d", i ? "," : "", S[i].key, atoi(S[i].val));
		else
			add(s, "%s\"%s\":\"%s\"", i ? "," : "", S[i].key, S[i].val);
	}
	add(s, "}");
}

/* seconds since each phone was last heard, -1: never */
static void phones_json(struct str *s)
{
	add(s, "[");
	for (int i = 0; i < nph; i++) {
		char ip[20] = "";
		if (ph[i].ip)
			inet_ntop(AF_INET, &ph[i].ip, ip, sizeof(ip));
		add(s, "%s{\"address\":\"%s\",\"ip\":\"%s\",\"age\":%ld}", i ? "," : "",
		    ph[i].text, ip, ph[i].seen < 0 ? -1L : mono() - ph[i].seen);
	}
	add(s, "]");
}

/* ------------------------------------------------------------------ status */

static int is_segment(const char *s)
{
	return strlen(s) == 11 && (s[0] == 'R' || s[0] == 'r') &&
	       strspn(s + 1, "0123456789") == 7 && !strcasecmp(s + 8, ".TS");
}

static int cmp_name_desc(const void *a, const void *b) { return strcasecmp(b, a); }

/* newest first; caller frees */
static int segments(char (**out)[12])
{
	DIR *d = opendir(path("/record/Y623"));
	int n = 0, cap = 0;
	*out = NULL;
	if (!d)
		return 0;
	struct dirent *e;
	while ((e = readdir(d))) {
		if (!is_segment(e->d_name))
			continue;
		if (n == cap) {
			void *p = realloc(*out, (cap = cap ? cap * 2 : 256) * sizeof(**out));
			if (!p)
				break;
			*out = p;
		}
		memcpy((*out)[n++], e->d_name, 12);
	}
	closedir(d);
	qsort(*out, n, sizeof(**out), cmp_name_desc);
	return n;
}

static long seg_stat(const char *name, long long *size)
{
	char p[64];
	struct stat st;
	snprintf(p, sizeof(p), "/record/Y623/%s", name);
	if (stat(path(p), &st))
		return 0;
	if (size)
		*size = st.st_size;
	return (long)st.st_mtime;
}

static int cpu_percent(void)
{
	static unsigned long long last_total, last_idle;
	unsigned long long v[8] = { 0 }, total = 0;
	FILE *f = fopen(path("/proc/stat"), "r");
	if (!f)
		return -1;
	int n = fscanf(f, "cpu %llu %llu %llu %llu %llu %llu %llu %llu",
		       &v[0], &v[1], &v[2], &v[3], &v[4], &v[5], &v[6], &v[7]);
	fclose(f);
	if (n < 4)
		return -1;
	for (int i = 0; i < n; i++)
		total += v[i];
	unsigned long long idle = v[3] + v[4], dt = total - last_total, di = idle - last_idle;
	last_total = total;
	last_idle = idle;
	return dt ? (int)((dt - di) * 100 / dt) : -1;
}

static long meminfo(const char *key)
{
	FILE *f = fopen(path("/proc/meminfo"), "r");
	char line[128];
	long v = -1;
	size_t kl = strlen(key);
	while (f && fgets(line, sizeof(line), f))
		if (!strncmp(line, key, kl) && line[kl] == ':')
			v = atol(line + kl + 1);
	if (f)
		fclose(f);
	return v;
}

static int wifi_dbm(void)
{
	FILE *f = fopen(path("/proc/net/wireless"), "r");
	char line[160];
	int dbm = 0;
	while (f && fgets(line, sizeof(line), f)) {
		char *p = strstr(line, "wlan0:");
		int q, level;
		if (p && sscanf(p + 6, "%*x %d%*[. ]%d", &q, &level) == 2 && level < 0)
			dbm = level;
	}
	if (f)
		fclose(f);
	return dbm;
}

static void if_addr(const char *name, char *out, size_t n)
{
	struct ifaddrs *all, *a;
	out[0] = 0;
	if (getifaddrs(&all))
		return;
	for (a = all; a; a = a->ifa_next)
		if (a->ifa_addr && a->ifa_addr->sa_family == AF_INET && !strcmp(a->ifa_name, name))
			inet_ntop(AF_INET, &((struct sockaddr_in *)a->ifa_addr)->sin_addr, out, n);
	freeifaddrs(all);
}

static void wg_stats(long *handshake, unsigned long long *rx, unsigned long long *tx)
{
	char cmd[640], line[256];
	*handshake = 0;
	*rx = *tx = 0;
	snprintf(cmd, sizeof(cmd), "'%s' show wg0 dump 2>/dev/null", path("/bin/wg"));
	FILE *p = popen(cmd, "r");
	if (!p)
		return;
	for (int i = 0; fgets(line, sizeof(line), p); i++) {
		/* peer line: pubkey psk endpoint allowed-ips handshake rx tx keepalive */
		char *f = line;
		for (int col = 0; i && f && col < 4; col++)
			if ((f = strchr(f, '\t')))
				f++;
		if (i && f)
			sscanf(f, "%ld %llu %llu", handshake, rx, tx);
	}
	pclose(p);
}

/* -1000 when the kernel exposes no thermal zone */
static double temperature(void)
{
	long v = 0;
	FILE *f = fopen(path("/sys/class/thermal/thermal_zone0/temp"), "r");
	int ok = f && fscanf(f, "%ld", &v) == 1;
	if (f)
		fclose(f);
	return ok ? v / 1000.0 : -1000;
}

static void status_json(struct str *s)
{
	const char *cam = "/tmp/camrtsp.status", *per = "/tmp/person.state";
	long now = (long)time(NULL), handshake, uptime = 0;
	unsigned long long rx, tx;
	char ip[32], vpn[32], fps[16], seg_name[12] = "";
	int privacy = on("privacy");
	int video = pid_of("camrtsp") != 0, detector = pid_of("persond") != 0;

	FILE *f = fopen(path("/proc/uptime"), "r");
	if (f) {
		if (fscanf(f, "%ld", &uptime) != 1)
			uptime = 0;
		fclose(f);
	}
	wg_stats(&handshake, &rx, &tx);
	if_addr("wlan0", ip, sizeof(ip));
	if_addr("wg0", vpn, sizeof(vpn));
	kv(cam, "fps", fps, sizeof(fps), "0");

	/* SD card and recorder */
	int sd = !access(path("/dev/mmcblk0p2"), F_OK);
	int mounted = !access(path("/record/Y623"), F_OK);
	struct statvfs v;
	long total_mb = 0, free_mb = 0;
	int writable = 0;
	if (mounted && !statvfs(path("/record/Y623"), &v)) {
		total_mb = (long)((unsigned long long)v.f_blocks * v.f_frsize >> 20);
		free_mb = (long)((unsigned long long)v.f_bavail * v.f_frsize >> 20);
		writable = !(v.f_flag & ST_RDONLY);
	}
	char (*seg)[12];
	int nseg = segments(&seg);
	long oldest = 0, newest = 0;
	if (nseg) {
		newest = seg_stat(seg[0], NULL);
		oldest = seg_stat(seg[nseg - 1], NULL);
		memcpy(seg_name, seg[0], 12);
	}
	free(seg);
	int rec_active = video && kvl(cam, "rec_active", 0);
	long rec_errors = video ? kvl(cam, "rec_errors", 0) : 0;

	const char *health = "ok";
	struct str why = { .n = 0 };
	why.b[0] = 0;
#define PROBLEM(sev, txt) do { add(&why, "%s\"%s\"", why.n ? "," : "", txt); \
	if (strcmp(health, "error")) health = sev; } while (0)
	if (!privacy) {
		if (!video)
			PROBLEM("error", "video_down");
		if (on("surveillance") && !detector)
			PROBLEM("error", "detector_down");
		/* give camrtsp time to open the first segment after boot */
		int event = !strcmp(find("rec_mode")->val, "event");
		if (on("recording") && event && !on("surveillance"))
			PROBLEM("warning", "event_recording_without_detector");
		if (on("recording") && !event && mounted && !rec_active && uptime > 180)
			PROBLEM("error", "not_recording");
		if (on("recording") && !mounted)
			PROBLEM("warning", "recording_unavailable");
		if (rec_errors)
			PROBLEM("warning", "write_errors");
	}
	if (privacy && !strcmp(health, "ok"))
		health = "privacy";

	add(s, "{\"firmware\":\"%s\",\"health\":\"%s\",\"problems\":[%s],\"uptime\":%ld,",
	    FW_VERSION, health, why.b, uptime);
	add(s, "\"cpu\":%d,\"mem_available_kib\":%ld,\"mem_total_kib\":%ld,\"wifi_dbm\":%d,",
	    cpu_percent(), meminfo("MemAvailable"), meminfo("MemTotal"), wifi_dbm());
	char mac[24] = "";
	f = fopen(path("/sys/class/net/wlan0/address"), "r");
	if (f) {
		if (fscanf(f, "%23[0-9a-fA-F:]", mac) != 1)
			mac[0] = 0;
		fclose(f);
	}
	add(s, "\"mac\":\"%s\",\"ip\":\"%s\",\"vpn_ip\":\"%s\",", mac, ip, vpn);
	add(s, "\"wg\":{\"handshake_age\":%ld,\"rx\":%llu,\"tx\":%llu},",
	    handshake ? now - handshake : -1L, rx, tx);
	add(s, "\"video\":%d,\"detector\":%d,\"clients\":%ld,\"fps\":%.1f,\"night\":%ld,",
	    video, detector, video ? kvl(cam, "clients", 0) : 0, video ? atof(fps) : 0.0,
	    kvl(cam, "night", 0));
	add(s, "\"skipped\":%ld,\"temp_c\":%.1f,", video ? kvl(cam, "skipped", 0) : 0,
	    temperature());
	add(s, "\"person\":%ld,\"last_detection\":%ld,",
	    detector && on("surveillance") && !privacy ? kvl(per, "person", 0) : 0,
	    kvl(per, "person_last", 0));
	add(s, "\"sd\":{\"present\":%d,\"mounted\":%d,\"writable\":%d,\"total_mb\":%ld,\"free_mb\":%ld,"
	    "\"segments\":%d,\"oldest\":%ld,\"newest\":%ld,\"latest\":\"%s\",\"recording\":%d,\"errors\":%ld},",
	    sd, mounted, writable, total_mb, free_mb, nseg, oldest, newest, seg_name,
	    rec_active, rec_errors);
	add(s, "\"mic_gain\":%ld,", video ? kvl(cam, "mic_gain", -1) : -1);
	add(s, "\"phones\":");
	phones_json(s);
	add(s, ",\"config\":");
	config_json(s);
	add(s, "}");
}

/* -------------------------------------------------------------- recordings */

static void list_recordings(struct str *s, const char *query)
{
	int offset = 0, limit = 50;
	const char *p;
	if (query && (p = strstr(query, "offset=")))
		offset = atoi(p + 7);
	if (query && (p = strstr(query, "limit=")))
		limit = atoi(p + 6);
	if (offset < 0)
		offset = 0;
	if (limit < 1 || limit > 100)
		limit = 50;
	char (*seg)[12];
	int n = segments(&seg);
	long active = pid_of("camrtsp") ? kvl("/tmp/camrtsp.status", "rec_segment", 0) : 0;
	add(s, "{\"total\":%d,\"offset\":%d,\"items\":[", n, offset);
	for (int i = offset; i < n && i < offset + limit; i++) {
		long long size = 0;
		long t = seg_stat(seg[i], &size);
		add(s, "%s{\"name\":\"%s\",\"size\":%lld,\"modified\":%ld,\"active\":%d}",
		    i > offset ? "," : "", seg[i], size, t, atol(seg[i] + 1) == active);
	}
	add(s, "]}");
	free(seg);
}

static void download(int fd, const char *name)
{
	char p[64], h[256];
	static char buf[16384];
	struct stat st;
	if (!is_segment(name)) {
		reply(fd, 404, "{\"error\":\"not found\"}");
		return;
	}
	snprintf(p, sizeof(p), "/record/Y623/%s", name);
	int in = open(path(p), O_RDONLY);
	if (in < 0 || fstat(in, &st)) {
		reply(fd, 404, "{\"error\":\"not found\"}");
		return;
	}
	int n = snprintf(h, sizeof(h), "HTTP/1.1 200 OK\r\nContent-Type: video/mp2t\r\n"
			 "Content-Length: %lld\r\nConnection: close\r\n\r\n", (long long)st.st_size);
	send_all(fd, h, n);
	long long left = st.st_size;	/* the active segment keeps growing */
	while (left > 0) {
		ssize_t r = read(in, buf, left < (long long)sizeof(buf) ? (size_t)left : sizeof(buf));
		if (r <= 0 || write(fd, buf, r) != r)
			break;
		left -= r;
	}
	close(in);
}

/* ----------------------------------------------------------------- request */

static char token[129];

static int authorized(const char *req)
{
	const char *p = req;
	while ((p = strstr(p, "\r\n"))) {
		p += 2;
		if (!strncasecmp(p, "Authorization: Bearer ", 22)) {
			p += 22;
			size_t n = strcspn(p, "\r\n"), tl = strlen(token);
			unsigned diff = n != tl;
			for (size_t i = 0; i < tl; i++)	/* constant time */
				diff |= (unsigned char)token[i] ^ (unsigned char)p[i < n ? i : 0];
			return !diff;
		}
	}
	return 0;
}

static void url_decode(char *s)
{
	char *o = s;
	for (; *s; s++) {
		if (*s == '%' && isxdigit((unsigned char)s[1]) && isxdigit((unsigned char)s[2])) {
			char h[3] = { s[1], s[2], 0 };
			*o++ = (char)strtol(h, NULL, 16);
			s += 2;
		} else {
			*o++ = *s == '+' ? ' ' : *s;
		}
	}
	*o = 0;
}

/* all pairs are validated before any of them is applied */
static int set_config(char *body)
{
	struct setting *k[32];
	char *v[32], *save = NULL;
	int n = 0;
	for (char *p = strtok_r(body, "&", &save); p; p = strtok_r(NULL, "&", &save)) {
		char *eq = strchr(p, '=');
		if (!eq || n == 32)
			return -1;
		*eq = 0;
		url_decode(p);
		url_decode(eq + 1);
		k[n] = find(p);
		if (!k[n] || !valid(k[n], eq + 1))
			return -1;
		v[n++] = eq + 1;
	}
	if (!n)
		return -1;
	int led_before = on("led");
	for (int i = 0; i < n; i++)
		strcpy(k[i]->val, v[i]);
	if (!led_before && on("led"))
		led_restore = 1;
	persist();
	apply();
	return 0;
}

static void handle(int fd)
{
	static char req[4096];
	size_t n = 0, want = 0;
	char *body = NULL;
	time_t deadline = time(NULL) + 5;
	while (n < sizeof(req) - 1 && time(NULL) <= deadline) {
		ssize_t r = read(fd, req + n, sizeof(req) - 1 - n);
		if (r <= 0)
			return;
		n += r;
		req[n] = 0;
		if (!body && (body = strstr(req, "\r\n\r\n"))) {
			body += 4;
			char *cl = strcasestr(req, "\r\nContent-Length:");
			long len = cl && cl < body ? atol(cl + 17) : 0;
			if (len < 0 || len > 2048)
				return;
			want = (body - req) + len;
		}
		if (body && n >= want)
			break;
	}
	if (!body || n < want)
		return;
	if (!authorized(req)) {
		reply(fd, 401, "{\"error\":\"unauthorized\"}");
		return;
	}
	req[want] = 0;
	char method[8], target[160];
	if (sscanf(req, "%7s %159s", method, target) != 2)
		return;
	char *query = strchr(target, '?');
	if (query)
		*query++ = 0;
	static struct str s;
	s.n = 0;
	s.b[0] = 0;
	int get = !strcmp(method, "GET"), post = !strcmp(method, "POST");

	if (get && !strcmp(target, "/api/status")) {
		status_json(&s);
	} else if (get && !strcmp(target, "/api/config")) {
		config_json(&s);
	} else if (post && !strcmp(target, "/api/config")) {
		if (set_config(body)) {
			reply(fd, 400, "{\"error\":\"invalid setting\"}");
			return;
		}
		config_json(&s);
	} else if (get && !strcmp(target, "/api/phones")) {
		look_until = mono() + LOOK_S;
		add(&s, "{\"phones\":");
		phones_json(&s);
		add(&s, "}");
	} else if (get && !strcmp(target, "/api/recordings")) {
		list_recordings(&s, query);
	} else if (get && !strncmp(target, "/api/recordings/", 16)) {
		static pid_t child;
		if (child > 0 && !waitpid(child, NULL, WNOHANG)) {
			reply(fd, 429, "{\"error\":\"one download at a time\"}");
			return;
		}
		child = fork();
		if (!child) {
			struct timeval tv = { .tv_sec = 60 };
			setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
			download(fd, target + 16);
			_exit(0);
		}
		return;
	} else if (post && !strcmp(target, "/api/video/restart")) {
		int pid = *root ? 0 : pid_of("camrtsp");
		if (pid)
			kill(pid, SIGTERM);
		add(&s, "{\"ok\":true}");
	} else if (post && !strcmp(target, "/api/reboot")) {
		reply(fd, 200, "{\"ok\":true}");
		if (!*root && !fork()) {
			sleep(1);
			execl("/bin/busybox", "reboot", (char *)NULL);
			_exit(127);
		}
		return;
	} else {
		reply(fd, 404, "{\"error\":\"not found\"}");
		return;
	}
	reply(fd, 200, s.b);
}

int main(int argc, char **argv)
{
	if (getenv("Y623_ROOT"))
		root = getenv("Y623_ROOT");
	signal(SIGPIPE, SIG_IGN);
	load_settings();
	apply();
	if (argc > 1 && !strcmp(argv[1], "-a"))
		return 0;

	FILE *f = fopen(path("/etc/y623d.token"), "r");
	if (f) {
		if (fscanf(f, "%128s", token) != 1)
			token[0] = 0;
		fclose(f);
	}
	if (strlen(token) < 32) {
		fprintf(stderr, "y623d: no usable /etc/y623d.token (32+ characters), API disabled\n");
		return 1;
	}
	int port = getenv("Y623_PORT") ? atoi(getenv("Y623_PORT")) : 8623;
	int l = socket(AF_INET, SOCK_STREAM, 0), one = 1;
	fcntl(l, F_SETFD, FD_CLOEXEC);
	setsockopt(l, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
	struct sockaddr_in a = { .sin_family = AF_INET, .sin_port = htons(port) };
	if (bind(l, (struct sockaddr *)&a, sizeof(a)) || listen(l, 4)) {
		perror("y623d: listen");
		return 1;
	}
	struct timeval tv = { .tv_sec = 1 };
	setsockopt(l, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
	long housekept = -1;
	for (;;) {
		struct pollfd w[2] = { { .fd = l, .events = POLLIN }, { .fd = -1, .events = POLLIN } };
		int wait_ms = phones_tick();
		w[1].fd = arp_fd;	/* negative: ignored */
		poll(w, 2, wait_ms);
		if (w[1].revents)
			phones_receive();	/* also clears the error after wlan0 goes down */
		int fd = w[0].revents ? accept(l, NULL, NULL) : -1;
		if (fd >= 0) {
			struct timeval rt = { .tv_sec = 3 };
			setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &rt, sizeof(rt));
			setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &rt, sizeof(rt));
			fcntl(fd, F_SETFD, FD_CLOEXEC);
			handle(fd);
			close(fd);
		}
		while (waitpid(-1, NULL, WNOHANG) > 0)
			;
		if (mono() != housekept) {
			housekept = mono();
			housekeeping();
		}
	}
}
