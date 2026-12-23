/*
 * mpc-exit-button <pid> [note] [hold_ms] [log file] [touch device]
 *
 * Watches the MPC's own buttons through the ALSA sequencer and closes <pid> when a button is held:
 * held for hold_ms (default 1000) -> SIGTERM, so the program can ask first (OctaMED: a Quit box;
 *                                    a second time it quits at once);
 * still held 5 s later           -> SIGKILL, for a hung program.
 * (Shared with the miRack launcher: djenzyme/MiRackMPC.)
 * note defaults to 0x51, STOP on the MPC Live III (buttons are sent on MIDI channel 1).
 *
 * Only ports of sequencer clients whose name contains "MPC" are watched, so notes from other MIDI
 * gear never trigger it. The first 60 notes seen are written to the log file (if given), so a
 * different button can be picked.
 *
 * Second way out that needs no MIDI: hold three or more fingers on the touch screen (default
 * /dev/input/event2, read alongside the app) for 2 s -> SIGTERM; still held 5 s later -> SIGKILL.
 *
 * Exits by itself when <pid> is gone. Build: cc -O2 -o mpc-exit-button mpc-exit-button.c -lasound
 */
#include <alsa/asoundlib.h>
#include <fcntl.h>
#include <linux/input.h>
#include <unistd.h>
#include <errno.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

static long long nowMs(void) {
	struct timespec ts;
	clock_gettime(CLOCK_MONOTONIC, &ts);
	return (long long)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

static int alive(pid_t pid) {
	return kill(pid, 0) == 0 || errno == EPERM;
}

static int connectMpcPorts(snd_seq_t *seq, int myPort, FILE *log) {
	snd_seq_client_info_t *ci;
	snd_seq_port_info_t *pi;
	snd_seq_client_info_alloca(&ci);
	snd_seq_port_info_alloca(&pi);
	int me = snd_seq_client_id(seq), n = 0;
	snd_seq_client_info_set_client(ci, -1);
	while (snd_seq_query_next_client(seq, ci) >= 0) {
		int client = snd_seq_client_info_get_client(ci);
		const char *name = snd_seq_client_info_get_name(ci);
		if (client == me || !strstr(name, "MPC"))
			continue;
		snd_seq_port_info_set_client(pi, client);
		snd_seq_port_info_set_port(pi, -1);
		while (snd_seq_query_next_port(seq, pi) >= 0) {
			unsigned caps = snd_seq_port_info_get_capability(pi);
			if ((caps & (SND_SEQ_PORT_CAP_READ | SND_SEQ_PORT_CAP_SUBS_READ)) != (SND_SEQ_PORT_CAP_READ | SND_SEQ_PORT_CAP_SUBS_READ))
				continue;
			int port = snd_seq_port_info_get_port(pi);
			if (snd_seq_connect_from(seq, myPort, client, port) == 0) {
				n++;
				if (log) fprintf(log, "exit-button: watching %d:%d %s / %s\n", client, port, name, snd_seq_port_info_get_name(pi));
			}
		}
	}
	return n;
}

int main(int argc, char **argv) {
	if (argc < 2) {
		fprintf(stderr, "usage: %s <pid> [note] [hold_ms] [log file]\n", argv[0]);
		return 2;
	}
	pid_t pid = (pid_t)atoi(argv[1]);
	int note = argc > 2 ? (int)strtol(argv[2], NULL, 0) : 0x51;
	int holdMs = argc > 3 ? atoi(argv[3]) : 1000;
	FILE *log = argc > 4 ? fopen(argv[4], "a") : NULL;
	const char *touchDev = argc > 5 ? argv[5] : "/dev/input/event2";
	if (log) setvbuf(log, NULL, _IOLBF, 0);

	snd_seq_t *seq;
	if (snd_seq_open(&seq, "default", SND_SEQ_OPEN_INPUT, SND_SEQ_NONBLOCK) < 0) {
		if (log) fprintf(log, "exit-button: cannot open ALSA sequencer\n");
		return 1;
	}
	snd_seq_set_client_name(seq, "mpc-exit-button");
	int myPort = snd_seq_create_simple_port(seq, "in", SND_SEQ_PORT_CAP_WRITE | SND_SEQ_PORT_CAP_SUBS_WRITE, SND_SEQ_PORT_TYPE_APPLICATION);
	int watched = connectMpcPorts(seq, myPort, log);
	if (log) fprintf(log, "exit-button: pid %d, note 0x%02x, hold %d ms, %d port(s)\n", (int)pid, note, holdMs, watched);

	int npfd = snd_seq_poll_descriptors_count(seq, POLLIN);
	struct pollfd *pfd = calloc(npfd + 1, sizeof(*pfd));
	snd_seq_poll_descriptors(seq, pfd, npfd, POLLIN);

	/* touch screen: count fingers via multitouch tracking ids (shared read, the app still gets events) */
	int touchFd = open(touchDev, O_RDONLY | O_NONBLOCK);
	if (log) fprintf(log, "exit-button: touch %s %s\n", touchDev, touchFd >= 0 ? "open (hold 3 fingers 2 s to exit)" : "not available");
	int slotActive[16] = {0}, curSlot = 0, nfds = npfd;
	if (touchFd >= 0) { pfd[npfd].fd = touchFd; pfd[npfd].events = POLLIN; nfds++; }
	long long touchSince = -1;
	int touchTerm = 0;

	long long heldSince = -1;
	int termSent = 0, logged = 0;
	while (alive(pid)) {
		poll(pfd, nfds, 100);
		if (touchFd >= 0) {
			struct input_event ie;
			while (read(touchFd, &ie, sizeof(ie)) == sizeof(ie)) {
				if (ie.type == EV_ABS && ie.code == ABS_MT_SLOT)
					curSlot = ie.value >= 0 && ie.value < 16 ? ie.value : 0;
				else if (ie.type == EV_ABS && ie.code == ABS_MT_TRACKING_ID)
					slotActive[curSlot] = ie.value >= 0;
			}
			int fingers = 0;
			for (int i = 0; i < 16; i++) fingers += slotActive[i];
			if (fingers >= 3) {
				if (touchSince < 0) touchSince = nowMs();
				long long held = nowMs() - touchSince;
				if (!touchTerm && held >= 2000) {
					if (log) fprintf(log, "exit-button: %d fingers held, sending SIGTERM\n", fingers);
					kill(pid, SIGTERM);
					touchTerm = 1;
				}
				else if (touchTerm && held >= 7000) {
					if (log) fprintf(log, "exit-button: fingers still held, sending SIGKILL\n");
					kill(pid, SIGKILL);
					touchSince = -1;
				}
			}
			else {
				touchSince = -1;
				touchTerm = 0;
			}
		}
		snd_seq_event_t *ev;
		while (snd_seq_event_input(seq, &ev) >= 0 && ev) {
			if (log && logged < 60 && ev->type != SND_SEQ_EVENT_NOTEON && ev->type != SND_SEQ_EVENT_NOTEOFF) {
				fprintf(log, "exit-button: event type %d from %d:%d (ch %d, data %d/%d)\n", ev->type, ev->source.client,
					ev->source.port, ev->data.control.channel + 1, ev->data.control.param, ev->data.control.value);
				logged++;
			}
			if (ev->type == SND_SEQ_EVENT_NOTEON || ev->type == SND_SEQ_EVENT_NOTEOFF) {
				int on = ev->type == SND_SEQ_EVENT_NOTEON && ev->data.note.velocity > 0;
				if (log && logged < 60) {
					fprintf(log, "exit-button: note 0x%02x ch %d %s (from %d:%d)\n", ev->data.note.note, ev->data.note.channel + 1,
						on ? "on" : "off", ev->source.client, ev->source.port);
					logged++;
				}
				if (ev->data.note.note == note) {
					if (on && heldSince < 0)
						heldSince = nowMs();
					else if (!on) {
						heldSince = -1;
						termSent = 0;
					}
				}
			}
		}
		if (heldSince >= 0) {
			long long held = nowMs() - heldSince;
			if (!termSent && held >= holdMs) {
				if (log) fprintf(log, "exit-button: held %lld ms, sending SIGTERM\n", held);
				kill(pid, SIGTERM);
				termSent = 1;
			}
			else if (termSent && held >= holdMs + 5000) {
				if (log) fprintf(log, "exit-button: still held, sending SIGKILL\n");
				kill(pid, SIGKILL);
				heldSince = -1;
			}
		}
	}
	snd_seq_close(seq);
	return 0;
}
