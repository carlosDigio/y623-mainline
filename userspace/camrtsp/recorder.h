/* One producer, one writer. No disk I/O or waiting for SD on the capture path.
 * MPEG-TS: PAT PID 0, PMT 0x100, AVC/PCR 0x101 and, when the microphone is
 * available, 8 kHz mono G.711 A-law as private data (type 6) on PID 0x102. */
#include <pthread.h>
#include <dirent.h>
#include <sys/statvfs.h>
#ifndef REC_DIR
#define REC_DIR "/record/Y623"
#endif
#ifndef REC_SECONDS
#define REC_SECONDS 300
#endif
#define REC_LIMIT (640u * 1024)
#define REC_AUDIO_MAX 160	/* one TS packet: 20 ms at 8 kHz */
struct rec_frame {
	struct rec_frame *next;
	size_t len;
	double sof;
	int key, split, audio;
	uint8_t data[];
};
static struct rec_frame *rec_head, *rec_tail;
static size_t rec_used;
static pthread_mutex_t rec_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t rec_ready = PTHREAD_COND_INITIALIZER;
static int rec_enabled, rec_gap = 1;
static int rec_audio;		/* list the audio stream in the PMT */
static volatile sig_atomic_t rec_terminate;
static int rec_stop;
static unsigned rec_cc, rec_acc, rec_table;
/* runtime control and status; written under rec_lock or by the writer only */
static int rec_paused, rec_open;
static unsigned rec_last_id, rec_errors, rec_dropped, rec_seconds = REC_SECONDS;

static int rec_psi(FILE *f, unsigned pid, const uint8_t *body, size_t len)
{
	uint8_t p[188];
	uint32_t crc = 0xffffffff;
	memset(p, 0xff, sizeof p);
	p[0] = 0x47; p[1] = 0x40 | (pid >> 8); p[2] = pid;
	p[3] = 0x10 | (rec_table & 15); p[4] = 0;
	memcpy(p + 5, body, len);
	for (size_t i = 0; i < len; i++) {
		crc ^= (uint32_t)body[i] << 24;
		for (int b = 0; b < 8; b++)
			crc = (crc << 1) ^ ((crc >> 31) ? 0x04c11db7u : 0);
	}
	for (int i = 0; i < 4; i++) p[5+len+i] = crc >> (24-8*i);
	return fwrite(p, 1, 188, f) == 188 ? 0 : -1;
}

static int rec_ts(FILE *f, const struct rec_frame *a, double start)
{
	static const uint8_t pat[] = {0,0xb0,13,0,1,0xc1,0,0,0,1,0xe1,0};
	static const uint8_t pmt[] = {2,0xb0,18,0,1,0xc1,0,0,0xe1,1,0xf0,0,0x1b,0xe1,1,0xf0,0};
	if (a->key) {
		static const uint8_t pmt_av[] = {2,0xb0,23,0,1,0xc1,0,0,0xe1,1,0xf0,0,
			0x1b,0xe1,1,0xf0,0,0x06,0xe1,2,0xf0,0};
		if (rec_psi(f, 0, pat, sizeof pat) ||
		    rec_psi(f, 256, rec_audio ? pmt_av : pmt,
			    rec_audio ? sizeof pmt_av : sizeof pmt)) return -1;
		rec_table++;
	}
	uint64_t t = (uint64_t)((a->sof - start)*90000.0 + 0.5);
	uint64_t pts = t + 9000;
	uint8_t pes[] = {0,0,1,0xe0,0,0,0x80,0x80,5,0x21 | ((pts >> 29) & 14),
		pts >> 22, (pts >> 14) | 1, pts >> 7, (pts << 1) | 1};
	size_t off = 0;
	while (off < a->len) {
		uint8_t p[188];
		int first = !off;
		size_t header = first ? sizeof pes : 0, n = a->len - off;
		size_t cap = 184 - header - (first ? 8 : 0);
		if (n > cap) n = cap;
		size_t pad = 184 - header - n;
		p[0] = 0x47; p[1] = first ? 0x41 : 1; p[2] = 1;
		p[3] = (pad ? 0x30 : 0x10) | (rec_cc++ & 15);
		if (pad) {
			memset(p+4, 0xff, pad);
			p[4] = pad-1;
			if (pad > 1) p[5] = 0;
		}
		if (first) {
			p[5] = a->key ? 0x50 : 0x10;
			p[6] = t >> 25; p[7] = t >> 17; p[8] = t >> 9;
			p[9] = t >> 1; p[10] = (t << 7) | 0x7e; p[11] = 0;
			memcpy(p+4+pad, pes, header);
		}
		memcpy(p+188-n, a->data+off, n);
		if (fwrite(p, 1, 188, f) != 188) return -1;
		off += n;
	}
	return 0;
}

/* one audio PES per TS packet, on the same 90 kHz timeline as the video */
static int rec_ts_audio(FILE *f, const struct rec_frame *a, double start)
{
	if (a->sof < start) return 0;
	uint64_t pts = (uint64_t)((a->sof - start)*90000.0 + 0.5) + 9000;
	uint8_t p[188];
	size_t n = a->len, pad = 184 - 14 - n;
	p[0] = 0x47; p[1] = 0x41; p[2] = 2;
	p[3] = (pad ? 0x30 : 0x10) | (rec_acc++ & 15);
	if (pad) {
		memset(p+4, 0xff, pad);
		p[4] = pad-1;
		if (pad > 1) p[5] = 0;
	}
	uint8_t pes[14] = {0,0,1,0xbd,0,n+8,0x80,0x80,5,0x21 | ((pts >> 29) & 14),
		pts >> 22, (pts >> 14) | 1, pts >> 7, (pts << 1) | 1};
	memcpy(p+4+pad, pes, sizeof pes);
	memcpy(p+188-n, a->data, n);
	return fwrite(p, 1, 188, f) == 188 ? 0 : -1;
}

/* Sequence numbers survive missing NTP and clock jumps. Never remove files
 * outside the opt-in directory or names outside our exact namespace. */
static int rec_scan(unsigned *last, unsigned *oldest)
{
	DIR *d = opendir(REC_DIR);
	if (!d) return -1;
	*oldest = 0;
	struct dirent *e;
	errno = 0;
	while ((e = readdir(d))) {
		const char *s = e->d_name;
		if (strlen(s) != 11 || (s[0] != 'R' && s[0] != 'r') || strcasecmp(s+8, ".TS") ||
		    strspn(s+1, "0123456789") != 7) continue;
		unsigned id = atoi(s+1);
		if (id > *last) *last = id;
		if (id && (!*oldest || id < *oldest)) *oldest = id;
	}
	int rc = errno;
	closedir(d);
	return rc ? -1 : 0;
}

static int rec_space(unsigned *last, unsigned active)
{
	struct statvfs v;
	for (int i = 0; i < 32; i++) {
		if (statvfs(REC_DIR, &v)) return -1;
		if ((uint64_t)v.f_bavail * v.f_frsize >= 256ULL*1024*1024) return 0;
		unsigned oldest;
		if (rec_scan(last, &oldest) || !oldest || oldest == active) return -1;
		char name[256];
		snprintf(name, sizeof name, REC_DIR "/R%07u.TS", oldest);
		if (unlink(name)) return -1;
	}
	return -1;
}

static void rec_close(FILE **fp)
{
	if (!*fp) return;
	int bad = fflush(*fp) || fsync(fileno(*fp));
	if (fclose(*fp) || bad) LOG("record: flush failed");
	*fp = NULL;
}

static void *rec_writer(void *unused)
{
	(void)unused;
	FILE *f = NULL;
	double start = 0, check = 0, retry = 0;
	unsigned last = 0, oldest;
	int scanned = 0;
	for (;;) {
		pthread_mutex_lock(&rec_lock);
		while (!rec_head && !rec_stop && !(rec_paused && f)) {
			struct timespec until;
			clock_gettime(CLOCK_REALTIME, &until);
			until.tv_sec++;
			pthread_cond_timedwait(&rec_ready, &rec_lock, &until);
		}
		if (rec_stop && !rec_head) {
			pthread_mutex_unlock(&rec_lock);
			rec_close(&f);
			return NULL;
		}
		if (!rec_head) {	/* paused: queue drained, close the file */
			pthread_mutex_unlock(&rec_lock);
			rec_close(&f);
			rec_open = 0;
			continue;
		}
		struct rec_frame *a = rec_head;
		rec_head = a->next;
		if (!rec_head) rec_tail = NULL;
		pthread_mutex_unlock(&rec_lock);
		if (a->key && f && (a->split || a->sof-start >= rec_seconds ||
		    ftello(f) >= 1024LL*1024*1024)) rec_close(&f);
		if (!f && a->key && a->sof >= retry) {
			if (!scanned && rec_scan(&last, &oldest)) goto fail;
			scanned = 1;
			if (rec_space(&last, 0) || last >= 9999999) goto fail;
			char path[256];
			snprintf(path, sizeof path, REC_DIR "/R%07u.TS", ++last);
			f = fopen(path, "wbx");
			if (!f) goto fail;
			setvbuf(f, NULL, _IOFBF, 32768);
			start = check = a->sof;
			rec_cc = rec_acc = rec_table = 0;
			if (last == 1 || !(last % 288)) LOG("record: %s", path);
		}
		if (f && (a->audio ? rec_ts_audio(f, a, start) : rec_ts(f, a, start))) goto fail;
		if (f && a->sof-check >= 10) {
			if (fflush(f) || fsync(fileno(f)) || rec_space(&last, last)) goto fail;
			check = a->sof;
		}
		goto done;
fail:
		LOG("record: storage unavailable; retry in 30s");
		rec_errors++;
		rec_close(&f);
		retry = a->sof + 30;
done:
		rec_open = f != NULL;
		rec_last_id = last;
		pthread_mutex_lock(&rec_lock);
		rec_used -= sizeof *a + a->len;
		pthread_mutex_unlock(&rec_lock);
		free(a);
	}
}

static pthread_t rec_thread;
static void rec_term(int sig) { (void)sig; rec_terminate = 1; }
static void rec_finish(void)
{
	pthread_mutex_lock(&rec_lock);
	rec_stop = 1;
	pthread_cond_signal(&rec_ready);
	pthread_mutex_unlock(&rec_lock);
	pthread_join(rec_thread, NULL);
}
static __attribute__((unused)) void rec_pause(int paused)
{
	pthread_mutex_lock(&rec_lock);
	rec_paused = paused;
	pthread_cond_signal(&rec_ready);
	pthread_mutex_unlock(&rec_lock);
}
static void rec_start(void)
{
	if (pthread_create(&rec_thread, NULL, rec_writer, NULL)) {
		LOG("record: thread unavailable");
		return;
	}
	signal(SIGTERM, rec_term);
	rec_enabled = 1;
}

static void rec_push(const uint8_t *data, size_t len, int key, double sof)
{
	if (!rec_enabled || !len || rec_paused) {
		rec_gap = 1;
		return;
	}
	if (rec_gap && !key) return;
	pthread_mutex_lock(&rec_lock);
	struct rec_frame *a = NULL;
	if (len <= REC_LIMIT && sizeof *a + len <= REC_LIMIT - rec_used)
		a = malloc(sizeof *a + len);
	if (!a) {
		pthread_mutex_unlock(&rec_lock);
		if (!rec_gap) LOG("record: queue full, waiting for IDR");
		rec_gap = 1;
		rec_dropped++;
		return;
	}
	a->next = NULL; a->audio = 0; a->sof = sof; a->key = key; a->split = rec_gap; a->len = len;
	rec_gap = 0;
	memcpy(a->data, data, len);
	rec_used += sizeof *a + len;
	if (rec_tail) rec_tail->next = a;
	else rec_head = a;
	rec_tail = a;
	pthread_cond_signal(&rec_ready);
	pthread_mutex_unlock(&rec_lock);
}

/* Audio is best effort: it never starts, splits or interrupts a recording. */
static __attribute__((unused)) void rec_push_audio(const uint8_t *data, size_t len, double t)
{
	if (!rec_enabled || rec_paused || rec_gap || !len || len > REC_AUDIO_MAX)
		return;
	pthread_mutex_lock(&rec_lock);
	struct rec_frame *a = NULL;
	if (sizeof *a + len <= REC_LIMIT - rec_used)
		a = malloc(sizeof *a + len);
	if (a) {
		a->next = NULL; a->audio = 1; a->sof = t; a->key = a->split = 0; a->len = len;
		memcpy(a->data, data, len);
		rec_used += sizeof *a + len;
		if (rec_tail) rec_tail->next = a;
		else rec_head = a;
		rec_tail = a;
		pthread_cond_signal(&rec_ready);
	}
	pthread_mutex_unlock(&rec_lock);
}
