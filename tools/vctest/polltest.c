// SPDX-License-Identifier: GPL-2.0-only
/*
 * polltest: KD-S2 section 7 check 13 (poll readiness) without the capture
 * chain. W2b-6 and W2b-7 showed that through libkvm no picture is ever left
 * pending for a poller. Here the test feeds the encoder itself: it allocates
 * one physically contiguous NV21 frame with the sys driver's SYS_ION_ALLOC,
 * creates a channel with the stock attributes (video-interface.md 4.3, 4.4),
 * starts it, sends the frame with Send frame (0x560b, vendor GPL source
 * cvi_vc_drv.c), and polls the node before and after it collects the picture
 * with Get stream and releases it.
 *
 * Expected (KD-S2 D1): on the MJPEG node POLLIN while the JPU interrupt flag
 * of the channel is set, on the H.264 node while stream frames are pending,
 * the same on the stock module and ours.
 *
 *   polltest mjpeg|h264 [rounds]
 *
 * The frame and channel layouts come from the vendor's uapi headers, so the
 * compiler supplies them; stream and pack offsets are those of
 * video-interface.md 4.6. Output: one "PT ..." line per step.
 */
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <time.h>
#include <unistd.h>
#include <linux/cvi_type.h>
#include <linux/cvi_comm_video.h>
#include <linux/cvi_comm_sys.h>
#include <linux/sys_uapi.h>

#define CREATE     0x5600
#define DESTROY    0x5601
#define RESET      0x5602
#define START      0x5603
#define STOP       0x5604
#define STATUS     0x5605
#define GET_STREAM 0x5608
#define RELEASE    0x5609
#define SEND_FRAME 0x560b

#define W 1920
#define H 1080

/* cvi_vc_drv.h, the Send frame argument */
struct frame_ex {
	VIDEO_FRAME_INFO_S *pstFrame;
	CVI_S32 s32MilliSec;
};

static double now_ms(void)
{
	struct timespec t;

	clock_gettime(CLOCK_MONOTONIC, &t);
	return t.tv_sec * 1e3 + t.tv_nsec / 1e6;
}

static void put32(uint8_t *p, size_t off, uint32_t v)
{
	memcpy(p + off, &v, 4);
}

static uint32_t get32(const uint8_t *p, size_t off)
{
	uint32_t v;

	memcpy(&v, p + off, 4);
	return v;
}

static long call(const char *name, int fd, unsigned long req, void *arg)
{
	double t0 = now_ms();
	long r;

	errno = 0;
	r = ioctl(fd, req, arg);
	printf("PT %s req=0x%04lx rc=0x%08lx errno=%d ms=%.1f\n", name, req,
	       (unsigned long)(uint32_t)r, r == -1 ? errno : 0, now_ms() - t0);
	fflush(stdout);
	return r;
}

/* Stock channel attributes, video-interface.md 4.3 and 4.4, 1920 x 1080. */
static void attr(uint8_t *a, int h264)
{
	memset(a, 0, 112);
	if (h264) {
		put32(a, 0, 96);
		put32(a, 12, 1037312);
		put32(a, 64, 1);	/* H.264 CBR */
		put32(a, 68, 30);
		put32(a, 72, 2);
		put32(a, 76, 30);
		put32(a, 80, 30);
		put32(a, 84, 3000);
		put32(a, 100, 2);
	} else {
		put32(a, 0, 1002);
		put32(a, 12, 3110912);
		put32(a, 64, 10);	/* MJPEG fixed QP */
		put32(a, 68, 30);
		put32(a, 72, 30);
		put32(a, 76, 80);
	}
	put32(a, 4, W);
	put32(a, 8, H);
	a[20] = 1;
	put32(a, 24, W);
	put32(a, 28, H);
}

static void pollnow(const char *name, int fd, int timeout)
{
	struct pollfd p = { .fd = fd, .events = POLLIN };
	double t0 = now_ms();
	int r = poll(&p, 1, timeout);

	printf("PT %s poll(%d) r=%d revents=0x%x ms=%.1f\n", name, timeout, r,
	       r > 0 ? p.revents : 0, now_ms() - t0);
	fflush(stdout);
}

static void status(const char *name, int fd)
{
	static uint8_t st[88];
	int i;

	memset(st, 0, sizeof(st));
	call(name, fd, STATUS, st);
	printf("PT %s hex=", name);
	for (i = 0; i < 24; i++)
		printf("%02x", st[i]);
	printf("\n");
}

int main(int argc, char **argv)
{
	int h264 = argc > 1 && !strcmp(argv[1], "h264");
	int rounds = argc > 2 ? atoi(argv[2]) : 3;
	const char *node = h264 ? "/dev/cvi_vc_enc0" : "/dev/cvi_vc_enc1";
	static uint8_t a[112], stream[384], packs[12 * 144], rq[16];
	struct sys_ion_data ion;
	VIDEO_FRAME_INFO_S frame;
	struct frame_ex fx;
	int sys, fd, i, n;
	uint32_t size = W * H * 3 / 2;
	int32_t recv = -1, to = 1000;
	uint64_t sp;
	uint8_t *va;
	char name[48];

	setvbuf(stdout, NULL, _IOLBF, 0);
	printf("PT mode %s node %s sizeof(VIDEO_FRAME_INFO_S)=%zu ion_alloc=0x%lx\n",
	       h264 ? "h264" : "mjpeg", node, sizeof(VIDEO_FRAME_INFO_S),
	       (unsigned long)SYS_ION_ALLOC);

	sys = open("/dev/cvi-sys", O_RDWR | O_CLOEXEC);
	if (sys < 0) {
		printf("PT open cvi-sys errno=%d\n", errno);
		return 2;
	}
	memset(&ion, 0, sizeof(ion));
	ion.size = size;
	ion.cached = 0;
	strcpy((char *)ion.name, "kd-polltest");
	if (call("ion_alloc", sys, SYS_ION_ALLOC, &ion) != 0)
		return 2;
	printf("PT ion addr_p=0x%llx fd=%u\n", (unsigned long long)ion.addr_p,
	       ion.dmabuf_fd);
	va = mmap(NULL, size, PROT_READ | PROT_WRITE, MAP_SHARED,
		  (int)ion.dmabuf_fd, 0);
	if (va == MAP_FAILED) {
		printf("PT mmap errno=%d\n", errno);
		call("ion_free", sys, SYS_ION_FREE, &ion);
		return 2;
	}
	/* a horizontal luma ramp, neutral chroma */
	for (i = 0; i < H; i++)
		memset(va + (size_t)i * W, 16 + (i * 219) / H, W);
	memset(va + W * H, 0x80, W * H / 2);
	munmap(va, size);

	memset(&frame, 0, sizeof(frame));
	frame.stVFrame.u32Width = W;
	frame.stVFrame.u32Height = H;
	frame.stVFrame.enPixelFormat = PIXEL_FORMAT_NV21;
	frame.stVFrame.u32Stride[0] = W;
	frame.stVFrame.u32Stride[1] = W;
	frame.stVFrame.u64PhyAddr[0] = ion.addr_p;
	frame.stVFrame.u64PhyAddr[1] = ion.addr_p + W * H;
	frame.stVFrame.u32Length[0] = W * H;
	frame.stVFrame.u32Length[1] = W * H / 2;

	fd = open(node, O_RDWR | O_CLOEXEC);
	if (fd < 0) {
		printf("PT open %s errno=%d\n", node, errno);
		call("ion_free", sys, SYS_ION_FREE, &ion);
		return 2;
	}
	attr(a, h264);
	if (call("create", fd, CREATE, a) != 0)
		goto out;
	call("start", fd, START, &recv);
	pollnow("idle", fd, 0);

	for (n = 0; n < rounds; n++) {
		frame.stVFrame.u64PTS = 33333ULL * (n + 1);
		frame.stVFrame.u32TimeRef = 2 * n;
		fx.pstFrame = &frame;
		fx.s32MilliSec = 1000;
		snprintf(name, sizeof(name), "r%d.send", n);
		call(name, fd, SEND_FRAME, &fx);
		snprintf(name, sizeof(name), "r%d.after_send", n);
		pollnow(name, fd, 0);
		snprintf(name, sizeof(name), "r%d.after_send_wait", n);
		pollnow(name, fd, 300);
		snprintf(name, sizeof(name), "r%d.status_pending", n);
		status(name, fd);

		memset(stream, 0, sizeof(stream));
		memset(packs, 0, sizeof(packs));
		memcpy(stream, &(uint64_t){ (uintptr_t)packs }, 8);
		put32(stream, 8, 12);
		sp = (uintptr_t)stream;
		memcpy(rq, &sp, 8);
		memcpy(rq + 8, &to, 4);
		snprintf(name, sizeof(name), "r%d.getstream", n);
		if (call(name, fd, GET_STREAM, rq) == 0) {
			printf("PT r%d.stream packs=%u seq=%u size=%u", n,
			       get32(stream, 8), get32(stream, 12),
			       get32(stream, 16));
			for (i = 0; i < (int)get32(stream, 8) && i < 12; i++)
				printf(" [len=%u off=%u type=%u]",
				       get32(packs + i * 144, 16),
				       get32(packs + i * 144, 40),
				       get32(packs + i * 144, 36));
			printf("\n");
			snprintf(name, sizeof(name), "r%d.after_get", n);
			pollnow(name, fd, 0);
			snprintf(name, sizeof(name), "r%d.release", n);
			call(name, fd, RELEASE, stream);
		}
		snprintf(name, sizeof(name), "r%d.after_release", n);
		pollnow(name, fd, 0);
		snprintf(name, sizeof(name), "r%d.after_release_wait", n);
		pollnow(name, fd, 300);
		snprintf(name, sizeof(name), "r%d.status_done", n);
		status(name, fd);
	}

	call("stop", fd, STOP, NULL);
	call("reset", fd, RESET, NULL);
	call("destroy", fd, DESTROY, NULL);
out:
	close(fd);
	call("ion_free", sys, SYS_ION_FREE, &ion);
	close(sys);
	printf("PT done\n");
	return 0;
}
