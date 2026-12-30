/* SPDX-License-Identifier: GPL-2.0-or-later */
#include "callaudio.h"
#include <string.h>

const char *output_pick(const struct profile *p, gsize n, gboolean speaker, gboolean headset)
{
	const struct profile *best[2] = { NULL, NULL };

	for (gsize i = 0; i < n; i++) {
		const struct profile **b = &best[strstr(p[i].name, "Speaker") != NULL];

		if (!g_str_has_prefix(p[i].name, "Voice Call") ||
		    !(strstr(p[i].name, "Bluetooth") ? headset : p[i].available))
			continue;
		if (!*b || (*b)->priority < p[i].priority)
			*b = &p[i];
	}
	return best[0] && best[1] ? best[!!speaker]->name : NULL;
}

int mic_seen(struct mic *m, guint32 source, guint port, gboolean call, gboolean muted, gint64 now)
{
	int act = MIC_KEEP;

	if (source != m->source) {
		m->source = source;
		m->since = now;
		if (!call || !m->call)
			m->muted = FALSE;
		m->call = call;
	}
	if (now - m->since >= MIC_SETTLE) {
		if (call)
			m->muted = muted;
		else
			m->left &= ~port;
	} else if (call ? muted != m->muted : muted && m->left & port) {
		/* WirePlumber is still bringing back what it remembers of this port */
		act = call && m->muted ? MIC_MUTE : MIC_UNMUTE;
	}
	if (call)
		m->left = m->muted ? m->left | port : m->left & ~port;
	return act;
}
