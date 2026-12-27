/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * Positions of the Exynos 7870 GPS as NMEA on a Unix socket, for geoclue.
 * systemd starts it with the first client; it stops a while after the last one.
 * usage: t585-gps FIRMWARE STATE_DIRECTORY
 */
#define _GNU_SOURCE
#include "session.h"
#include <errno.h>
#include <fcntl.h>
#include <math.h>
#include <poll.h>
#include <signal.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>

#define CLIENTS 8
#define IDLE    30	/* s */

static int client[CLIENTS];
static volatile sig_atomic_t stop;

static void on_signal(int sig) { (void)sig; stop = 1; }
static void say(void *arg, const char *text) { (void)arg; fprintf(stderr, "%s\n", text); }

static gtime_t now(void *arg)
{
	struct timespec t;
	gtime_t g = { 0 };

	(void)arg;
	clock_gettime(CLOCK_REALTIME, &t);
	if (t.tv_sec < 1700000000)
		return g;
	g.time = t.tv_sec;
	g.sec = t.tv_nsec * 1e-9;
	return utc2gpst(g);
}

static void drop(int i) { close(client[i]); client[i] = -1; }

static void sentence(const char *body)
{
	char b[160];
	unsigned sum = 0;
	int n;

	for (const char *p = body; *p; p++)
		sum ^= (unsigned char)*p;
	n = snprintf(b, sizeof(b), "$%s*%02X\r\n", body, sum);
	for (int i = 0; i < CLIENTS; i++)
		if (client[i] >= 0 && send(client[i], b, n, MSG_NOSIGNAL | MSG_DONTWAIT) != n)
			drop(i);
}

/* degrees and minutes, rounded first so that the minutes never reach 60 */
static void angle(char *b, size_t size, double deg, int width, const char *sign)
{
	long long m = llround(fabs(deg) * 60 * 100000);

	snprintf(b, size, "%0*lld%08.5f,%c", width, m / 6000000, (m % 6000000) / 100000.0, sign[deg < 0]);
}

/* geoclue knows no accuracy in metres, only steps of the HDOP: take the one that promises no more than is true */
static int hdop(double metres) { return metres <= 3 ? 5 : metres <= 50 ? 10 : metres <= 100 ? 20 : 30; }

static void epoch(void *arg, struct kg_session *s)
{
	const struct kg_fix *f = &s->eng.fix;
	char lat[24], lon[24], b[140];
	double e[6], course = atan2(f->ve, f->vn) * R2D;
	gtime_t t;
	long cs;

	(void)arg;
	if (!f->valid)
		return;
	t = gpst2utc(f->time);
	time2epoch(t, e);
	cs = (long)e[3] * 360000 + (long)e[4] * 6000 + (long)(e[5] * 100);
	angle(lat, sizeof(lat), f->lat, 2, "NS");
	angle(lon, sizeof(lon), f->lon, 3, "EW");
	snprintf(b, sizeof(b), "GNGGA,%02ld%02ld%02ld.%02ld,%s,%s,1,%02d,%d,%.1f,M,0.0,M,,", cs / 360000, cs / 6000 % 60, cs / 100 % 60, cs % 100,
		 lat, lon, f->used, hdop(f->hacc), f->alt);
	sentence(b);
	snprintf(b, sizeof(b), "GNRMC,%02ld%02ld%02ld.%02ld,A,%s,%s,%.2f,%.1f,%02.0f%02.0f%02.0f,,,A", cs / 360000, cs / 6000 % 60, cs / 100 % 60, cs % 100,
		 lat, lon, hypot(f->ve, f->vn) * 1.943844, course < 0 ? course + 360 : course, e[2], e[1], fmod(e[0], 100));
	sentence(b);
}

static void load(struct kg_session *s)
{
	double lat, lon, alt, drift;
	long long when;
	char zone[256];
	ssize_t n;
	char *z;
	FILE *f = fopen("position", "r");

	fprintf(stderr, "%d saved orbits are still good\n", kg_orbits_load(&s->eng.nav, "orbits.rnx", now(NULL)));
	if (f && fscanf(f, "%lf %lf %lf %lf %lld", &lat, &lon, &alt, &drift, &when) == 5) {
		double age = fmax(0, (double)(now(NULL).time - when));

		s->eng.coff = drift;
		s->eng.cunc = 800;
		kg_set_position(&s->eng, lat, lon, alt, fmin(3000 + 28 * age, 5e6));
	}
	if (f)
		fclose(f);
	n = readlink("/etc/localtime", zone, sizeof(zone) - 1);
	if (!s->eng.hinted && n > 0) {
		zone[n] = '\0';
		z = strstr(zone, "zoneinfo/");
		if (z && kg_hint_zone(&s->eng, z + 9))
			fprintf(stderr, "rough position from the time zone\n");
	}
}

static void save(struct kg_session *s)
{
	const struct kg_fix *p = &s->eng.fix;
	FILE *f;

	kg_orbits_save(&s->eng.nav, "orbits.rnx");
	if (!p->valid || p->hacc > 200 || !(f = fopen("position.new", "w")))
		return;
	fprintf(f, "%.5f %.5f %.0f %.9f %lld\n", p->lat, p->lon, p->alt, p->drift, (long long)p->time.time);
	if (!fclose(f))
		rename("position.new", "position");
}

/* takes new clients, forgets those that have gone; returns how many there are */
static int clients(int listener, int wait_ms)
{
	struct pollfd p[CLIENTS + 1] = { { .fd = listener, .events = POLLIN } };
	char b[256];
	int n = 0;

	for (int i = 0; i < CLIENTS; i++)
		p[i + 1] = (struct pollfd){ .fd = client[i], .events = POLLIN };
	if (poll(p, CLIENTS + 1, wait_ms) > 0) {
		for (int i = 0; i < CLIENTS; i++)
			if (client[i] >= 0 && p[i + 1].revents && recv(client[i], b, sizeof(b), MSG_DONTWAIT) <= 0 && errno != EAGAIN)
				drop(i);
		if (p[0].revents & POLLIN) {
			int fd = accept4(listener, NULL, NULL, SOCK_CLOEXEC | SOCK_NONBLOCK), i = 0;

			while (i < CLIENTS && client[i] >= 0)
				i++;
			if (i < CLIENTS)
				client[i] = fd;
			else if (fd >= 0)
				close(fd);
		}
	}
	for (int i = 0; i < CLIENTS; i++)
		n += client[i] >= 0;
	return n;
}

int main(int argc, char **argv)
{
	static struct kg_session s = { .fd = -1, .now = now, .log = say, .epoch = epoch };
	struct sigaction a = { .sa_handler = on_signal };
	const char *fds = getenv("LISTEN_FDS"), *pid = getenv("LISTEN_PID");
	double last = kg_boottime(), saved = last, tried = 0;
	bool on = false;

	if (argc != 3 || !fds || !pid || atoi(fds) != 1 || atoi(pid) != getpid()) {
		fprintf(stderr, "usage: t585-gps FIRMWARE STATE_DIRECTORY, started by t585-gps.socket\n");
		return 2;
	}
	sigaction(SIGTERM, &a, NULL);
	sigaction(SIGINT, &a, NULL);
	memset(client, -1, sizeof(client));
	fcntl(3, F_SETFD, FD_CLOEXEC);
	fcntl(3, F_SETFL, O_NONBLOCK);
	kg_engine_init(&s.eng);
	kg_session_galileo(&s, -1);
	if (!kg_session_firmware(&s, argv[1]) || chdir(argv[2])) {
		fprintf(stderr, "%s or %s: %s\n", argv[1], argv[2], strerror(errno));
		return 1;
	}
	load(&s);
	while (!stop) {
		double t = kg_boottime();

		if (clients(3, on ? 0 : 500))
			last = t;
		else if (t - last > IDLE)
			break;
		if (!on && t - tried > 5) {
			tried = t;
			on = kg_session_start(&s);
		} else if (on) {
			on = kg_session_step(&s, 1000, -1);
		}
		if (on && t - saved > 60) {
			saved = t;
			save(&s);
		}
	}
	if (on)
		save(&s);
	kg_session_stop(&s);
	kg_engine_free(&s.eng);
	return 0;
}
