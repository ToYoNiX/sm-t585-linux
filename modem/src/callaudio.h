/* SPDX-License-Identifier: GPL-2.0-or-later */
/* What the mute and speaker buttons of a call do. */
#pragma once
#include <glib.h>

struct profile {
	const char *name;	/* of the sound card */
	guint priority;
	gboolean available;
};

/* The profile for the speaker, or for what is used without it. NULL: there is no choice */
const char *output_pick(const struct profile *p, gsize n, gboolean speaker, gboolean headset);

struct mic {
	guint32 source;		/* PulseAudio's index */
	gint64 since;		/* us, when it appeared */
	gboolean call, muted;
	guint left;		/* ports that a call has muted: each remembers its own mute */
};
#define MIC_INIT { .source = G_MAXUINT32 }
#define MIC_SETTLE (1500 * G_TIME_SPAN_MILLISECOND)

enum { MIC_KEEP = -1, MIC_UNMUTE, MIC_MUTE };

/* The card's microphone as it is now; port: a bit for each. Returns what to do with it */
int mic_seen(struct mic *m, guint32 source, guint port, gboolean call, gboolean muted, gint64 now);
