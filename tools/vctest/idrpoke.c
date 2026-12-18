// SPDX-License-Identifier: GPL-2.0-only
/*
 * idrpoke: KD-S2 section 7 check 10 (and the VUI part of check 7) against a
 * channel that another process is streaming, written from
 * video-interface.md chapter 4 (requests 0x560d and 0x5615, sections 4.5
 * and 4.9).
 *
 *   idrpoke <seconds> <period-ms> [node]     (node: /dev/cvi_vc_enc0)
 *
 * Every period it opens the node, reads the H.264 VUI (0x5615, 28 bytes),
 * and, if that succeeds (a channel exists), sends Request IDR (0x560d) with
 * the byte 1 and times it. While the streaming process blocks in Get
 * stream, the request waits for that call to return (shared per-channel
 * semaphore), so its time is up to one picture interval. The streaming
 * process should then see one extra IDR picture per request.
 * Output: one "IDR ..." line per step.
 */
#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <time.h>
#include <unistd.h>

#define REQ_IDR 0x560d
#define GET_VUI 0x5615
#define VUI_LEN 28

static double now_ms(void)
{
	struct timespec t;

	clock_gettime(CLOCK_MONOTONIC, &t);
	return t.tv_sec * 1e3 + t.tv_nsec / 1e6;
}

int main(int argc, char **argv)
{
	const char *node = argc > 3 ? argv[3] : "/dev/cvi_vc_enc0";
	double secs, period, t0, end;
	unsigned int n = 0, sent = 0;

	if (argc < 3) {
		fprintf(stderr, "usage: %s seconds period-ms [node]\n", argv[0]);
		return 2;
	}
	secs = atof(argv[1]);
	period = atof(argv[2]);
	t0 = now_ms();
	end = t0 + secs * 1e3;

	while (now_ms() < end) {
		uint8_t vui[VUI_LEN];
		uint8_t one = 1;
		double a, b;
		long r;
		int fd, i;

		fd = open(node, O_RDWR | O_CLOEXEC);
		if (fd < 0) {
			usleep((useconds_t)(period * 1e3));
			continue;
		}
		memset(vui, 0, sizeof(vui));
		errno = 0;
		r = ioctl(fd, GET_VUI, vui);
		if (r != 0) {
			close(fd);
			usleep((useconds_t)(period * 1e3));
			continue;
		}
		printf("IDR %u t=%.0f vui", n, now_ms() - t0);
		for (i = 0; i < VUI_LEN; i++)
			printf("%s%02x", i % 4 ? "" : " ", vui[i]);
		printf("\n");

		a = now_ms();
		errno = 0;
		r = ioctl(fd, REQ_IDR, &one);
		b = now_ms();
		printf("IDR %u t=%.0f req rc=0x%08lx errno=%d wait_ms=%.2f\n", n,
		       b - t0, (unsigned long)(uint32_t)r, r == -1 ? errno : 0,
		       b - a);
		fflush(stdout);
		if (r == 0)
			sent++;
		close(fd);
		n++;
		usleep((useconds_t)(period * 1e3));
	}
	printf("IDR done steps=%u sent=%u\n", n, sent);
	return 0;
}
