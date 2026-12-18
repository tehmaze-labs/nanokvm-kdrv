// SPDX-License-Identifier: GPL-2.0-only
/*
 * vctest: kernel-level conformance checks of soph_vc_driver (KD-S2 section 7,
 * checks 3 to 6, 9, 11 and 14), written from video-interface.md chapter 4.
 * No capture and no bind: channels are created, inspected and destroyed.
 *
 * Every argument is placed so that it ends exactly at a PROT_NONE guard page,
 * so a driver that copies more than the documented size fails the request.
 * Output: one "VC <name> ..." line per step, for a stock-vs-ours diff.
 */
#define _GNU_SOURCE
#include <errno.h>
#include <signal.h>
#include <ucontext.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <time.h>
#include <unistd.h>

#define REQ(n) (0x5600 + (n))
#define CREATE     REQ(0x00)
#define DESTROY    REQ(0x01)
#define RESET      REQ(0x02)
#define START      REQ(0x03)
#define STOP       REQ(0x04)
#define STATUS     REQ(0x05)
#define SET_ATTR   REQ(0x06)
#define GET_ATTR   REQ(0x07)
#define GET_STREAM REQ(0x08)
#define REQ_IDR    REQ(0x0d)
#define SET_VUI    REQ(0x14)
#define GET_VUI    REQ(0x15)

static long pagesz;
static volatile const char *cur = "start"; /* step in progress, for the handler */

static void segv(int sig, siginfo_t *si, void *uc)
{
	ucontext_t *u = uc;
	char b[200];
	int n = snprintf(b, sizeof(b),
			 "VC SIGNAL %d code=%d addr=%p pc=0x%lx ra=0x%lx sp=0x%lx during=%s\n",
			 sig, si->si_code, si->si_addr,
			 (unsigned long)u->uc_mcontext.__gregs[0],
			 (unsigned long)u->uc_mcontext.__gregs[1],
			 (unsigned long)u->uc_mcontext.__gregs[2], cur);

	write(1, b, n);
	_exit(128 + sig);
}

static void maps(const char *tag)
{
	char line[256];
	FILE *f = fopen("/proc/self/maps", "r");

	if (!f)
		return;
	while (fgets(line, sizeof(line), f))
		printf("VC maps %s %s", tag, line);
	fclose(f);
}
static uint8_t *area; /* two pages: data page, then guard page */

/* A buffer of n bytes that ends right at the guard page. */
static uint8_t *guarded(size_t n)
{
	uint8_t *p = area + pagesz - n;

	memset(area, 0xa5, pagesz);
	memset(p, 0, n);
	return p;
}

static double now_ms(void)
{
	struct timespec t;

	clock_gettime(CLOCK_MONOTONIC, &t);
	return t.tv_sec * 1e3 + t.tv_nsec / 1e6;
}

static void hex(const char *name, const uint8_t *p, size_t n)
{
	size_t i;

	printf("VC %s hex=", name);
	for (i = 0; i < n; i++)
		printf("%02x", p[i]);
	printf("\n");
}

/* Prints the low 32 bits of the driver's return value, and errno for -1. */
static long call(const char *name, int fd, unsigned long req, void *arg)
{
	long r;
	double t0 = now_ms();

	cur = name;
	errno = 0;
	r = ioctl(fd, req, arg);
	cur = "after";
	printf("VC %s req=0x%04lx rc=0x%08lx errno=%d ms=%.1f\n", name, req,
	       (unsigned long)(uint32_t)r, r == -1 ? errno : 0, now_ms() - t0);
	fflush(stdout);
	return r;
}

static void put32(uint8_t *p, size_t off, uint32_t v)
{
	memcpy(p + off, &v, 4);
}

/* Stock channel attributes, video-interface.md 4.3 and 4.4, 1920 x 1080. */
static void attr_h264(uint8_t *a)
{
	put32(a, 0, 96);
	put32(a, 4, 1920);
	put32(a, 8, 1080);
	put32(a, 12, 1037312);
	put32(a, 16, 0);
	a[20] = 1;
	put32(a, 24, 1920);
	put32(a, 28, 1080);
	put32(a, 64, 1);	/* H.264 CBR */
	put32(a, 68, 30);
	put32(a, 72, 2);
	put32(a, 76, 30);
	put32(a, 80, 30);
	put32(a, 84, 3000);
	put32(a, 96, 0);	/* normal P */
	put32(a, 100, 2);
}

static void attr_mjpeg(uint8_t *a)
{
	put32(a, 0, 1002);
	put32(a, 4, 1920);
	put32(a, 8, 1080);
	put32(a, 12, 3110912);
	a[20] = 1;
	put32(a, 24, 1920);
	put32(a, 28, 1080);
	put32(a, 64, 10);	/* MJPEG fixed QP */
	put32(a, 68, 30);
	put32(a, 72, 30);
	put32(a, 76, 80);
}

static int open_enc(int n)
{
	char path[32];
	int fd;

	snprintf(path, sizeof(path), "/dev/cvi_vc_enc%d", n);
	fd = open(path, O_RDWR | O_CLOEXEC);
	printf("VC open %s fd=%s errno=%d\n", path, fd < 0 ? "fail" : "ok",
	       fd < 0 ? errno : 0);
	return fd;
}

/* Get stream with a 1000 ms timeout on a channel that gets no pictures. */
static void no_input(const char *tag, int fd)
{
	static uint8_t stream[384], packs[12 * 144];
	uint8_t *rq = guarded(16);
	uint64_t sp = (uintptr_t)stream;
	int32_t to = 1000;
	char name[48];

	memset(stream, 0x5a, sizeof(stream));
	memset(packs, 0x5a, sizeof(packs));
	memcpy(stream, &(uint64_t){ (uintptr_t)packs }, 8);
	put32(stream, 8, 12);
	memcpy(rq, &sp, 8);
	memcpy(rq + 8, &to, 4);
	snprintf(name, sizeof(name), "%s.getstream_noinput", tag);
	call(name, fd, GET_STREAM, rq);
	snprintf(name, sizeof(name), "%s.stream_untouched", tag);
	printf("VC %s %s\n", name,
	       stream[16] == 0x5a && packs[0] == 0x5a ? "yes" : "NO");
}

static void channel(const char *tag, int fd, int other_fd, int h264)
{
	uint8_t *p;
	uint8_t want[112];
	char name[48];
	int32_t recv = -1;
	unsigned long r;

	memset(want, 0, sizeof(want));
	if (h264)
		attr_h264(want);
	else
		attr_mjpeg(want);

	p = guarded(112);
	memcpy(p, want, 112);
	snprintf(name, sizeof(name), "%s.create", tag);
	if (call(name, fd, CREATE, p) != 0)
		return;

	p = guarded(112);
	snprintf(name, sizeof(name), "%s.get_attr", tag);
	call(name, fd, GET_ATTR, p);
	hex(name, p, 112);
	printf("VC %s.attr_roundtrip %s\n", tag,
	       memcmp(p, want, 112) ? "DIFFERS" : "same");

	p = guarded(112);
	snprintf(name, sizeof(name), "%s.empty_slot_get_attr", tag);
	call(name, other_fd, GET_ATTR, p);

	if (h264) {
		p = guarded(28);
		snprintf(name, sizeof(name), "%s.get_vui", tag);
		call(name, fd, GET_VUI, p);
		hex(name, p, 28);
	}

	p = guarded(88);
	snprintf(name, sizeof(name), "%s.status_created", tag);
	call(name, fd, STATUS, p);
	hex(name, p, 88);

	/* Unknown requests: KD-S2 checklist 5. */
	for (r = 0x562f; r <= 0x5650; r++) {
		if (r > 0x5643 && r < 0x564e)
			continue;
		snprintf(name, sizeof(name), "%s.unknown", tag);
		call(name, fd, r, guarded(16));
	}

	p = guarded(4);
	memcpy(p, &recv, 4);
	snprintf(name, sizeof(name), "%s.start", tag);
	call(name, fd, START, p);

	no_input(tag, fd);

	p = guarded(1);
	p[0] = 1;
	snprintf(name, sizeof(name), "%s.request_idr", tag);
	call(name, fd, REQ_IDR, p);

	p = guarded(88);
	snprintf(name, sizeof(name), "%s.status_started", tag);
	call(name, fd, STATUS, p);
	hex(name, p, 88);

	snprintf(name, sizeof(name), "%s.stop", tag);
	call(name, fd, STOP, NULL);
	snprintf(name, sizeof(name), "%s.reset", tag);
	call(name, fd, RESET, NULL);
	maps(tag);
	snprintf(name, sizeof(name), "%s.destroy", tag);
	call(name, fd, DESTROY, NULL);
	maps(tag);

	p = guarded(112);
	snprintf(name, sizeof(name), "%s.get_attr_after_destroy", tag);
	call(name, fd, GET_ATTR, p);
}

int main(int argc, char **argv)
{
	int e0, e1;
	struct sigaction sa;
	/*
	 * Modes: "all" (default), "mjpeg" (one MJPEG channel only) or "h264"
	 * (one H.264 channel only, for KD-S2 checklist 14).
	 */
	const char *mode = argc > 1 ? argv[1] : "all";

	memset(&sa, 0, sizeof(sa));
	sa.sa_sigaction = segv;
	sa.sa_flags = SA_SIGINFO;
	sigaction(SIGSEGV, &sa, NULL);
	sigaction(SIGBUS, &sa, NULL);
	sigaction(SIGILL, &sa, NULL);

	setvbuf(stdout, NULL, _IOLBF, 0);
	pagesz = sysconf(_SC_PAGESIZE);
	area = mmap(NULL, 2 * pagesz, PROT_READ | PROT_WRITE,
		    MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
	if (area == MAP_FAILED || mprotect(area + pagesz, pagesz, PROT_NONE)) {
		perror("mmap");
		return 2;
	}

	e0 = open_enc(0);
	e1 = open_enc(1);
	if (e0 < 0 || e1 < 0)
		return 2;

	printf("VC mode %s\n", mode);
	if (!strcmp(mode, "mjpeg")) {
		channel("mjpeg", e1, e0, 0);
		printf("VC done\n");
		return 0;
	}
	if (!strcmp(mode, "h264")) {
		channel("h264", e0, e1, 1);
		printf("VC done\n");
		return 0;
	}

	/* No channel at all: KD-S2 checklist 6, first half. */
	call("none.get_attr0", e0, GET_ATTR, guarded(112));
	call("none.get_attr1", e1, GET_ATTR, guarded(112));
	call("none.status0", e0, STATUS, guarded(88));

	/* A too-small argument must fail with a copy error. */
	call("guard.create_short", e0, CREATE, area + pagesz - 64);

	channel("h264", e0, e1, 1);
	channel("mjpeg", e1, e0, 0);

	/* Create again after the lifecycle: KD-S2 checklist 11. */
	channel("h264b", e0, e1, 1);

	close(e1);
	close(e0);
	printf("VC done\n");
	return 0;
}
