// SPDX-License-Identifier: GPL-2.0-only
/*
 * pollpoke: KD-S2 section 7 check 13 (poll) against a channel that another
 * process is streaming. On an MJPEG node, poll reports POLLIN while the JPU
 * interrupt flag of that channel is set; on an H.264 node, while stream
 * frames are pending.
 *
 *   pollpoke <seconds> <node> [timeout-ms]     (timeout default 200)
 *
 * It opens the node and polls it in a loop, each time only after Get
 * channel attributes (0x5607) succeeds, so an empty slot is never polled. A ready return is followed by a
 * 5 ms pause, so a level that stays set shows as a run of immediate returns.
 * Output: a summary line with the counts of ready and timed-out polls, the
 * revents values seen, and a histogram of the poll wait in ms.
 */
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/ioctl.h>
#include <time.h>
#include <unistd.h>

static double now_ms(void)
{
	struct timespec t;

	clock_gettime(CLOCK_MONOTONIC, &t);
	return t.tv_sec * 1e3 + t.tv_nsec / 1e6;
}

int main(int argc, char **argv)
{
	/* wait buckets in ms: <1, <10, <50, <100, <timeout, timeout */
	static const double edge[] = { 1, 10, 50, 100 };
	unsigned long hist[6] = { 0 }, ready = 0, tout = 0, err = 0, opened = 0, nochn = 0;
	unsigned long rev[256] = { 0 };
	double secs, end, t0;
	int timeout = 200, fd = -1, i;
	const char *node;

	if (argc < 3) {
		fprintf(stderr, "usage: %s seconds node [timeout-ms]\n", argv[0]);
		return 2;
	}
	secs = atof(argv[1]);
	node = argv[2];
	if (argc > 3)
		timeout = atoi(argv[3]);
	t0 = now_ms();
	end = t0 + secs * 1e3;

	while (now_ms() < end) {
		struct pollfd p;
		double a, w;
		int r;

		if (fd < 0) {
			fd = open(node, O_RDWR | O_CLOEXEC);
			if (fd < 0) {
				usleep(100000);
				continue;
			}
			opened++;
		}
		{
			static unsigned char attr[4096];

			if (ioctl(fd, 0x5607, attr) != 0) {
				nochn++;
				usleep(20000);
				continue;
			}
		}
		p.fd = fd;
		p.events = POLLIN;
		p.revents = 0;
		a = now_ms();
		r = poll(&p, 1, timeout);
		w = now_ms() - a;
		if (r < 0) {
			err++;
			usleep(100000);
			continue;
		}
		if (r == 0) {
			tout++;
			hist[5]++;
			continue;
		}
		ready++;
		for (i = 0; i < 4 && w >= edge[i]; i++)
			;
		hist[i]++;
		/* POLLIN 0x1, POLLRDNORM 0x40, POLLERR 0x8, POLLHUP 0x10 */
		rev[p.revents & 0xff]++;
		if (p.revents & (POLLERR | POLLHUP | POLLNVAL)) {
			printf("POLL revents=0x%x t=%.0f\n", p.revents, now_ms() - t0);
			close(fd);
			fd = -1;
			usleep(100000);
			continue;
		}
		usleep(5000);
	}
	printf("POLL %s opened=%lu nochn=%lu ready=%lu timeout=%lu err=%lu wait<1=%lu <10=%lu <50=%lu <100=%lu <%d=%lu to=%lu revents",
	       node, opened, nochn, ready, tout, err, hist[0], hist[1], hist[2],
	       hist[3], timeout, hist[4], hist[5]);
	for (i = 0; i < 256; i++)
		if (rev[i])
			printf(" 0x%x:%lu", i, rev[i]);
	printf("\n");
	return 0;
}
