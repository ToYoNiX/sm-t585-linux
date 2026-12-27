/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * Connects the modem to the tablet's sound card while there is a call.
 *
 * The modem's sound does not pass through Linux: the mixer chip adds it to what the
 * codec plays, and sends the modem what the codec records. That needs the driver's
 * "Modem Switch", and a stream in each direction because the codec has a clock only
 * while one runs. The output, volume and mute chosen in the desktop are copied to the
 * driver and the modem, and never changed here.
 */
#include <alsa/asoundlib.h>
#include <gio/gio.h>
#include <glib-unix.h>
#include <pulse/glib-mainloop.h>
#include <pulse/pulseaudio.h>

#define CARD	"gtaxlwifi"
#define MM	"org.freedesktop.ModemManager1"
#define ROOT	"/org/freedesktop/ModemManager1"
#define VOICE	MM ".Modem.Voice"
#define CALL	MM ".Call"
#define SOUND	"io.github.toyonix.t585.CallSound"
#define STEPS	7	/* of "Modem Playback Volume" */

static GMainLoop *loop;
static GDBusConnection *bus;
static pa_glib_mainloop *pulse_loop;
static pa_context *pulse;
static gboolean in_call;
static gboolean looking, look_again;
static guint calls_timer, reconnect_timer;

static struct side {
	pa_stream *stream;
	uint32_t device;	/* the stream's */
	uint32_t found;		/* the card's, by the last list */
	char *found_name;
	gboolean muted, headset;
	int percent;
} output = { .device = PA_INVALID_INDEX }, input = { .device = PA_INVALID_INDEX };

static struct { char *path; gboolean mute; } told;

/* ---- the driver ---- */

static void control(const char *name, long value)
{
	static snd_ctl_t *card;
	snd_ctl_elem_value_t *v;
	int e;

	if (!card && (e = snd_ctl_open(&card, "hw:" CARD, 0)) < 0) {
		g_message("cannot open the sound card: %s", snd_strerror(e));
		card = NULL;
		return;
	}
	snd_ctl_elem_value_alloca(&v);
	snd_ctl_elem_value_set_interface(v, SND_CTL_ELEM_IFACE_MIXER);
	snd_ctl_elem_value_set_name(v, name);
	snd_ctl_elem_value_set_integer(v, 0, value);
	e = snd_ctl_elem_write(card, v);
	if (e < 0) {
		g_message("%s: %s", name, snd_strerror(e));
		g_clear_pointer(&card, snd_ctl_close);
	}
}

/* ---- the streams and what the desktop has chosen ---- */

static void silence(pa_stream *s, size_t n, void *data)
{
	void *b;

	(void)data;
	while (n && pa_stream_begin_write(s, &b, &n) >= 0 && b && n) {
		memset(b, 0, n);
		pa_stream_write(s, b, n, NULL, 0, PA_SEEK_RELATIVE);
		n = pa_stream_writable_size(s);
		if (n == (size_t)-1)
			break;
	}
}

static void discard(pa_stream *s, size_t n, void *data)
{
	const void *b;

	(void)data;
	while (pa_stream_readable_size(s) > 0 && pa_stream_peek(s, &b, &n) >= 0 && n)
		pa_stream_drop(s);
}

static void let_go(struct side *d)
{
	if (d->stream) {
		pa_stream_set_state_callback(d->stream, NULL, NULL);
		pa_stream_set_write_callback(d->stream, NULL, NULL);
		pa_stream_set_read_callback(d->stream, NULL, NULL);
		pa_stream_disconnect(d->stream);
		pa_stream_unref(d->stream);
	}
	d->stream = NULL;
	d->device = PA_INVALID_INDEX;
}

static void hold(struct side *d)
{
	static const pa_sample_spec spec = { PA_SAMPLE_S16LE, 48000, 2 };
	const pa_buffer_attr buffer = { -1, pa_usec_to_bytes(200000, &spec), -1, -1, pa_usec_to_bytes(200000, &spec) };
	int e;

	if (d->stream && d->device == d->found && PA_STREAM_IS_GOOD(pa_stream_get_state(d->stream)))
		return;
	let_go(d);
	if (d->found == PA_INVALID_INDEX)
		return;
	d->stream = pa_stream_new(pulse, "Phone call", &spec, NULL);
	if (!d->stream)
		return;
	d->device = d->found;
	if (d == &output) {
		pa_stream_set_write_callback(d->stream, silence, NULL);
		e = pa_stream_connect_playback(d->stream, d->found_name, &buffer, PA_STREAM_DONT_MOVE, NULL, NULL);
	} else {
		pa_stream_set_read_callback(d->stream, discard, NULL);
		e = pa_stream_connect_record(d->stream, d->found_name, &buffer, PA_STREAM_DONT_MOVE);
	}
	if (e < 0) {
		g_message("no stream: %s", pa_strerror(pa_context_errno(pulse)));
		let_go(d);
	}
}

static void tell_modem(const char *path, gboolean mute)
{
	if (told.path && g_str_equal(told.path, path) && told.mute == mute)
		return;
	g_free(told.path);
	told.path = g_strdup(path);
	told.mute = mute;
	g_dbus_connection_call(bus, MM, ROOT, SOUND, "Set", g_variant_new("(sb)", path, mute), NULL,
		G_DBUS_CALL_FLAGS_NO_AUTO_START, -1, NULL, NULL, NULL);
}

static void follow(void)
{
	if (!in_call)
		return;
	hold(&output);
	hold(&input);
	if (output.found != PA_INVALID_INDEX) {
		control("Modem Playback Volume", CLAMP((output.percent * (STEPS + 1) + 99) / 100 - 1, 0, STEPS));
		control("Modem Playback Switch", !output.muted && output.percent > 0);
	}
	tell_modem(!output.headset ? "speaker" : input.headset ? "headset" : "headphones",
		input.muted);
}

static gboolean ours(pa_proplist *p)
{
	const char *number = pa_proplist_gets(p, "alsa.card");

	return number && atoi(number) == snd_card_get_index(CARD);
}

static void found(struct side *d, uint32_t index, const char *name, const pa_cvolume *volume, int mute, const char *port)
{
	d->found = index;
	g_free(d->found_name);
	d->found_name = g_strdup(name);
	d->percent = (pa_cvolume_max(volume) * 100ULL + PA_VOLUME_NORM / 2) / PA_VOLUME_NORM;
	d->muted = mute || (d == &input && !d->percent);
	d->headset = port && strstr(port, "Head");
}

static void on_sink(pa_context *c, const pa_sink_info *i, int end, void *data)
{
	(void)c, (void)data;
	if (!end && ours(i->proplist))
		found(&output, i->index, i->name, &i->volume, i->mute, i->active_port ? i->active_port->name : NULL);
}

static void look(void);

static void on_source(pa_context *c, const pa_source_info *i, int end, void *data)
{
	(void)c, (void)data;
	if (end) {
		looking = FALSE;
		if (look_again)
			look();
		else
			follow();
	} else if (i->monitor_of_sink == PA_INVALID_INDEX && ours(i->proplist)) {
		found(&input, i->index, i->name, &i->volume, i->mute, i->active_port ? i->active_port->name : NULL);
	}
}

static void look(void)
{
	pa_operation *o;

	if (!in_call || !pulse || pa_context_get_state(pulse) != PA_CONTEXT_READY)
		return;
	look_again = looking;
	if (looking)
		return;
	looking = TRUE;
	output.found = input.found = PA_INVALID_INDEX;
	if ((o = pa_context_get_sink_info_list(pulse, on_sink, NULL)))
		pa_operation_unref(o);
	if ((o = pa_context_get_source_info_list(pulse, on_source, NULL)))
		pa_operation_unref(o);
}

static void on_change(pa_context *c, pa_subscription_event_type_t t, uint32_t index, void *data)
{
	(void)c, (void)t, (void)index, (void)data;
	look();
}

static gboolean pulse_connect(gpointer data);

static void on_pulse(pa_context *c, void *data)
{
	pa_operation *o;

	(void)data;
	if (pa_context_get_state(c) == PA_CONTEXT_READY) {
		pa_context_set_subscribe_callback(c, on_change, NULL);
		o = pa_context_subscribe(c, PA_SUBSCRIPTION_MASK_SINK | PA_SUBSCRIPTION_MASK_SOURCE, NULL, NULL);
		if (o)
			pa_operation_unref(o);
		look();
	} else if (!PA_CONTEXT_IS_GOOD(pa_context_get_state(c)) && !reconnect_timer) {
		reconnect_timer = g_timeout_add_seconds(1, pulse_connect, NULL);
	}
}

static void pulse_leave(void)
{
	g_clear_handle_id(&reconnect_timer, g_source_remove);
	looking = look_again = FALSE;
	let_go(&output);
	let_go(&input);
	if (pulse) {
		pa_context_set_state_callback(pulse, NULL, NULL);
		pa_context_disconnect(pulse);
		pa_context_unref(pulse);
		pulse = NULL;
	}
}

static gboolean pulse_connect(gpointer data)
{
	(void)data;
	reconnect_timer = 0;
	pulse_leave();
	pulse = pa_context_new(pa_glib_mainloop_get_api(pulse_loop), "Phone call");
	pa_context_set_state_callback(pulse, on_pulse, NULL);
	if (pa_context_connect(pulse, NULL, PA_CONTEXT_NOFAIL, NULL) < 0 && !reconnect_timer)
		reconnect_timer = g_timeout_add_seconds(1, pulse_connect, NULL);
	return G_SOURCE_REMOVE;
}

/* ---- calls ---- */

static void set_in_call(gboolean on)
{
	if (on == in_call)
		return;
	in_call = on;
	g_message(on ? "call: the modem is connected" : "no call: the modem is disconnected");
	g_clear_pointer(&told.path, g_free);
	control("Modem Switch", on);
	if (on)
		pulse_connect(NULL);
	else
		pulse_leave();
}

static GVariant *ask(const char *path, const char *interface, const char *method, GVariant *args, const char *type)
{
	return g_dbus_connection_call_sync(bus, MM, path, interface, method, args, G_VARIANT_TYPE(type),
		G_DBUS_CALL_FLAGS_NO_AUTO_START, 2000, NULL, NULL);
}

static gboolean calls_look(gpointer data)
{
	GVariant *list = ask(ROOT "/Modem/0", VOICE, "ListCalls", NULL, "(ao)");
	GVariantIter *it;
	const char *path;
	gboolean on = FALSE;

	(void)data;
	calls_timer = 0;
	if (list) {
		g_variant_get(list, "(ao)", &it);
		while (g_variant_iter_next(it, "&o", &path)) {
			GVariant *r = ask(path, "org.freedesktop.DBus.Properties", "Get", g_variant_new("(ss)", CALL, "State"), "(v)"), *v;

			if (!r)
				continue;
			g_variant_get(r, "(v)", &v);
			switch (g_variant_get_int32(v)) {
			case 1:	/* dialing */
			case 2:	/* ringing at the other end */
			case 4:	/* active */
			case 5:	/* held */
				on = TRUE;
			}
			g_variant_unref(v);
			g_variant_unref(r);
		}
		g_variant_iter_free(it);
		g_variant_unref(list);
	}
	set_in_call(on);
	return G_SOURCE_REMOVE;
}

static void calls_changed(void)
{
	if (!calls_timer)
		calls_timer = g_idle_add(calls_look, NULL);
}

static void on_signal(GDBusConnection *c, const char *sender, const char *path, const char *interface, const char *name,
	GVariant *args, gpointer data)
{
	(void)c, (void)sender, (void)path, (void)interface, (void)name, (void)args, (void)data;
	calls_changed();
}

static void on_owner(GDBusConnection *c, const char *name, const char *owner, gpointer data)
{
	(void)c, (void)name, (void)owner, (void)data;
	calls_changed();
}

static void on_no_owner(GDBusConnection *c, const char *name, gpointer data) { on_owner(c, name, NULL, data); }

static gboolean quit(gpointer data)
{
	(void)data;
	g_main_loop_quit(loop);
	return G_SOURCE_CONTINUE;
}

int main(void)
{
	GError *e = NULL;

	bus = g_bus_get_sync(G_BUS_TYPE_SYSTEM, NULL, &e);
	if (!bus) {
		g_printerr("%s\n", e->message);
		return 1;
	}
	loop = g_main_loop_new(NULL, FALSE);
	pulse_loop = pa_glib_mainloop_new(NULL);
	control("Modem Switch", 0);	/* on still if this program was killed in a call */
	g_dbus_connection_signal_subscribe(bus, MM, VOICE, NULL, NULL, NULL, G_DBUS_SIGNAL_FLAGS_NONE, on_signal, NULL, NULL);
	g_dbus_connection_signal_subscribe(bus, MM, CALL, NULL, NULL, NULL, G_DBUS_SIGNAL_FLAGS_NONE, on_signal, NULL, NULL);
	g_bus_watch_name_on_connection(bus, MM, G_BUS_NAME_WATCHER_FLAGS_NONE, on_owner, on_no_owner, NULL, NULL);
	g_unix_signal_add(SIGTERM, quit, NULL);
	g_unix_signal_add(SIGINT, quit, NULL);
	g_main_loop_run(loop);
	set_in_call(FALSE);
	pa_glib_mainloop_free(pulse_loop);
	g_dbus_connection_flush_sync(bus, NULL, NULL);
	return 0;
}
