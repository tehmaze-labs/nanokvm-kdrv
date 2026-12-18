// SPDX-License-Identifier: GPL-2.0-only
/*
 * jpgfail: regression test for a failed MJPEG encoder create in
 * soph_vc_driver (vc-driver-v2, patches 11 to 13).
 *
 * The stock module can leave a JPEG instance pending after a get-stream
 * times out on a channel without input; the next MJPEG create then
 * half-fails ("Open Encode Device fail, ret 9" in the kernel log) but
 * returns 0, and destroying that channel oopses the kernel. This program
 * reads /dev/kmsg after every create, as a workaround in user space would, and never
 * destroys a channel whose create half-failed.
 *
 * Modes:
 *   repro   three cycles of MJPEG create, start, two get-streams without
 *           input (2 s JPU timeout), stop, destroy; then create and destroy
 *           again.
 *   fault   needs the test build's nk_fault_jpg_open parameter: forced
 *           create failures, with and without a live H.264 channel, then
 *           the requests on the failed channel number and a recreate.
 *   h264    one H.264 create and destroy (for a run with the encoder
 *           firmware hidden).
 *
 * Output: one "JF ..." line per step, for a stock-vs-ours diff.
 */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <time.h>
#include <unistd.h>

#define REQ(n) (0x5600 + (n))
#define CREATE     REQ(0x00)
#define DESTROY    REQ(0x01)
#define RESET      REQ(0x02)
#define START      REQ(0x03)
#define STOP       REQ(0x04)
#define STATUS     REQ(0x05)
#define GET_ATTR   REQ(0x07)
#define GET_STREAM REQ(0x08)

#define FAULT "/sys/module/soph_vc_driver/parameters/nk_fault_jpg_open"

static int kmsg = -1;

static double now_ms(void)
{
	struct timespec t;

	clock_gettime(CLOCK_MONOTONIC, &t);
	return t.tv_sec * 1e3 + t.tv_nsec / 1e6;
}

static long call(const char *name, int fd, unsigned long req, void *arg)
{
	long r;
	double t0 = now_ms();

	errno = 0;
	r = ioctl(fd, req, arg);
	printf("JF %s req=0x%04lx rc=0x%08lx errno=%d ms=%.1f\n", name, req,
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
	memset(a, 0, 112);
	put32(a, 0, 96);
	put32(a, 4, 1920);
	put32(a, 8, 1080);
	put32(a, 12, 1037312);
	a[20] = 1;
	put32(a, 24, 1920);
	put32(a, 28, 1080);
	put32(a, 64, 1);	/* H.264 CBR */
	put32(a, 68, 30);
	put32(a, 72, 2);
	put32(a, 76, 30);
	put32(a, 80, 30);
	put32(a, 84, 3000);
	put32(a, 100, 2);
}

static void attr_mjpeg(uint8_t *a)
{
	memset(a, 0, 112);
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
	printf("JF open %s %s errno=%d\n", path, fd < 0 ? "fail" : "ok",
	       fd < 0 ? errno : 0);
	return fd;
}

/* Skip the kernel log written so far. */
static void kmsg_mark(void)
{
	if (kmsg >= 0)
		lseek(kmsg, 0, SEEK_END);
}

/* 1 if a record since the mark contains s; prints each matching record. */
static int kmsg_seen(const char *tag, const char *s)
{
	char rec[1024];
	ssize_t n;
	int found = 0;

	if (kmsg < 0)
		return 0;
	for (;;) {
		n = read(kmsg, rec, sizeof(rec) - 1);
		if (n < 0 && errno == EPIPE)
			continue;
		if (n <= 0)
			break;
		rec[n] = 0;
		if (strstr(rec, s)) {
			char *m = strchr(rec, ';');

			found = 1;
			printf("JF %s kmsg [%s]\n", tag,
			       strtok(m ? m + 1 : rec, "\n"));
		}
	}
	return found;
}

/*
 * Create a channel. Returns 0 when the create returned 0 and the kernel
 * logged no failed open, 1 for a half-failed create (returned 0, open
 * failed: do not destroy) and -1 for a create that returned an error.
 */
static int create(const char *tag, int fd, int h264)
{
	uint8_t a[112];
	char name[64];
	long r;
	int half;

	if (h264)
		attr_h264(a);
	else
		attr_mjpeg(a);
	kmsg_mark();
	snprintf(name, sizeof(name), "%s.create", tag);
	r = call(name, fd, CREATE, a);
	half = kmsg_seen(tag, "Open Encode Device fail");
	kmsg_seen(tag, "NK-FAULT");
	if (r != 0) {
		printf("JF %s.result error%s\n", tag,
		       half ? " (open failed)" : "");
		return -1;
	}
	printf("JF %s.result %s\n", tag, half ? "HALF-FAILED" : "ok");
	return half;
}

/* Get stream with a 1000 ms timeout on a channel that gets no pictures. */
static void getstream(const char *tag, int fd)
{
	static uint8_t stream[384], packs[12 * 144];
	uint8_t rq[16];
	uint64_t sp = (uintptr_t)stream;
	int32_t to = 1000;
	char name[64];

	memset(stream, 0, sizeof(stream));
	memcpy(stream, &(uint64_t){ (uintptr_t)packs }, 8);
	put32(stream, 8, 12);
	memcpy(rq, &sp, 8);
	memcpy(rq + 8, &to, 4);
	snprintf(name, sizeof(name), "%s.getstream_noinput", tag);
	call(name, fd, GET_STREAM, rq);
}

static void req(const char *tag, const char *what, int fd, unsigned long r,
		size_t n)
{
	uint8_t buf[112];
	char name[64];

	memset(buf, 0, sizeof(buf));
	if (r == START)
		put32(buf, 0, (uint32_t)-1);
	snprintf(name, sizeof(name), "%s.%s", tag, what);
	call(name, fd, r, n ? buf : NULL);
}

/* Start, get-stream without input, stop and destroy a created channel. */
static void lifecycle(const char *tag, int fd)
{
	char again[48];

	req(tag, "start", fd, START, 4);
	getstream(tag, fd);
	/* A second wait shows whether an early return happens only once. */
	snprintf(again, sizeof(again), "%s.again", tag);
	getstream(again, fd);
	req(tag, "stop", fd, STOP, 0);
	kmsg_mark();
	req(tag, "destroy", fd, DESTROY, 0);
	kmsg_seen(tag, "pending instance released");
	kmsg_seen(tag, "Buffer not in the pool");
}

/* The requests on a channel number whose create failed. */
static void absent(const char *tag, int fd)
{
	req(tag, "get_attr", fd, GET_ATTR, 112);
	req(tag, "status", fd, STATUS, 88);
	getstream(tag, fd);
	req(tag, "reset", fd, RESET, 0);
	req(tag, "destroy", fd, DESTROY, 0);
}

static int arm(int n)
{
	FILE *f = fopen(FAULT, "w");

	if (!f) {
		printf("JF arm %d fail errno=%d\n", n, errno);
		return -1;
	}
	fprintf(f, "%d\n", n);
	fclose(f);
	printf("JF arm %d ok\n", n);
	return 0;
}

static int mode_repro(int e1)
{
	char tag[32];
	int i, h;

	for (i = 1; i <= 3; i++) {
		snprintf(tag, sizeof(tag), "cycle%d", i);
		h = create(tag, e1, 0);
		if (h == 1) {
			printf("JF stop: half-failed channel left undestroyed\n");
			return 1;
		}
		if (h == 0)
			lifecycle(tag, e1);
	}
	h = create("final", e1, 0);
	if (h == 1) {
		printf("JF stop: half-failed channel left undestroyed\n");
		return 1;
	}
	if (h == 0) {
		req("final", "get_attr", e1, GET_ATTR, 112);
		req("final", "destroy", e1, DESTROY, 0);
	}
	return 0;
}

static int mode_fault(int e0, int e1)
{
	int h;

	/* a. A forced failure with no other channel. */
	if (arm(1))
		return 2;
	h = create("a.fail", e1, 0);
	if (h == 1)
		return 1;
	if (h == 0) {
		printf("JF a.fail was not forced\n");
		req("a.fail", "destroy", e1, DESTROY, 0);
	}
	absent("a.absent", e1);

	/* b. Recreate, time out, destroy, create once more. */
	h = create("b.recreate", e1, 0);
	if (h == 1)
		return 1;
	if (h == 0)
		lifecycle("b.recreate", e1);
	h = create("b.after_timeout", e1, 0);
	if (h == 1)
		return 1;
	if (h == 0) {
		req("b.after_timeout", "get_attr", e1, GET_ATTR, 112);
		req("b.after_timeout", "destroy", e1, DESTROY, 0);
	}

	/* c. Two forced failures while an H.264 channel is live. */
	if (create("c.h264", e0, 1) != 0)
		return 1;
	if (arm(2))
		return 2;
	create("c.fail1", e1, 0);
	create("c.fail2", e1, 0);
	absent("c.absent", e1);
	req("c.h264", "get_attr", e0, GET_ATTR, 112);
	h = create("c.recreate", e1, 0);
	if (h == 1)
		return 1;
	if (h == 0) {
		req("c.recreate", "get_attr", e1, GET_ATTR, 112);
		req("c.recreate", "destroy", e1, DESTROY, 0);
	}
	req("c.h264", "destroy", e0, DESTROY, 0);

	/* d. A forced failure, then the node is closed and opened again. */
	if (arm(1))
		return 2;
	create("d.fail", e1, 0);
	close(e1);
	printf("JF d.closed\n");
	e1 = open_enc(1);
	if (e1 < 0)
		return 2;
	absent("d.absent", e1);
	h = create("d.recreate", e1, 0);
	if (h == 0)
		req("d.recreate", "destroy", e1, DESTROY, 0);
	return h == 1;
}

static int mode_h264(int e0)
{
	int h = create("h264", e0, 1);

	if (h == 0)
		req("h264", "destroy", e0, DESTROY, 0);
	else if (h == -1)
		absent("h264.absent", e0);
	return h == 1;
}

int main(int argc, char **argv)
{
	const char *mode = argc > 1 ? argv[1] : "repro";
	int e0, e1, rc;

	setvbuf(stdout, NULL, _IOLBF, 0);
	kmsg = open("/dev/kmsg", O_RDONLY | O_NONBLOCK | O_CLOEXEC);
	printf("JF mode %s kmsg=%s\n", mode, kmsg < 0 ? "none" : "ok");
	e0 = open_enc(0);
	e1 = open_enc(1);
	if (e0 < 0 || e1 < 0)
		return 2;

	if (!strcmp(mode, "repro"))
		rc = mode_repro(e1);
	else if (!strcmp(mode, "fault"))
		rc = mode_fault(e0, e1);
	else if (!strcmp(mode, "h264"))
		rc = mode_h264(e0);
	else
		rc = 2;
	printf("JF done rc=%d\n", rc);
	return rc;
}
