/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * The mute and speaker buttons of the Calls app, in place of callaudiod.
 *
 * WirePlumber connects the calls: it picks the sound card's "Voice Call" profiles, and
 * their microphone mute is a switch of the mixer chip. This only presses the same
 * switches as the sound menu does.
 */
#include <gio/gio.h>
#include <glib-unix.h>
#include <pulse/glib-mainloop.h>
#include <pulse/pulseaudio.h>
#include <string.h>
#include "callaudio.h"

#define NAME	"org.mobian_project.CallAudio"
#define PATH	"/org/mobian_project/CallAudio"
#define CARD	"alsa_card.platform-sound"
#define SOURCE	"alsa_input.platform-sound."
#define HEADSET	"bluez_card."

enum { OFF, ON, UNKNOWN = 255 };

static const char xml[] =
	"<node><interface name='" NAME "'>"
	"<method name='SelectMode'><arg direction='in' name='mode' type='u'/><arg direction='out' name='success' type='b'/></method>"
	"<method name='EnableSpeaker'><arg direction='in' name='enable' type='b'/><arg direction='out' name='success' type='b'/></method>"
	"<method name='MuteMic'><arg direction='in' name='mute' type='b'/><arg direction='out' name='success' type='b'/></method>"
	"<property name='AudioMode' type='u' access='read'/>"
	"<property name='SpeakerState' type='u' access='read'/>"
	"<property name='MicState' type='u' access='read'/>"
	"</interface></node>";

static GMainLoop *loop;
static GDBusConnection *bus;
static pa_glib_mainloop *pulse_loop;
static pa_context *pulse;
static guint reconnect_timer;
static int status;

static struct mic mic = MIC_INIT;
static struct { const char *name; guint32 value; } state[] = {
	{ "AudioMode", OFF }, { "SpeakerState", UNKNOWN }, { "MicState", UNKNOWN },
};
enum { MODE, SPEAKER, MIC };

static void set_state(int which, guint32 value)
{
	GVariantBuilder b;

	if (state[which].value == value)
		return;
	state[which].value = value;
	if (!bus)
		return;
	g_variant_builder_init(&b, G_VARIANT_TYPE("a{sv}"));
	g_variant_builder_add(&b, "{sv}", state[which].name, g_variant_new_uint32(value));
	g_dbus_connection_emit_signal(bus, NULL, PATH, "org.freedesktop.DBus.Properties", "PropertiesChanged",
		g_variant_new("(sa{sv}as)", NAME, &b, NULL), NULL);
}

static void reply(GDBusMethodInvocation *inv, gboolean success)
{
	g_dbus_method_invocation_return_value(inv, g_variant_new("(b)", success));
}

/* ---- the sound card ---- */

static gboolean ready(void) { return pulse && pa_context_get_state(pulse) == PA_CONTEXT_READY; }

static void on_done(pa_context *c, int success, void *data)
{
	if (!success)
		g_message("not changed: %s", pa_strerror(pa_context_errno(c)));
	if (data)
		reply(data, success);
}

/* o: what to wait for, with on_done; NULL if it could not be asked */
static void started(pa_operation *o, GDBusMethodInvocation *inv)
{
	if (o)
		pa_operation_unref(o);
	else if (inv)
		reply(inv, FALSE);
}

static guint port(const char *source)
{
	return strstr(source, "Bluetooth") ? 1 : strstr(source, "Headset") ? 2 : 4;
}

/* A quick change of profiles can leave a dead source behind: the newest one counts */
static struct { guint32 index; guint port; gboolean call, mute; } newest;

static void on_source(pa_context *c, const pa_source_info *i, int end, void *data)
{
	int act;

	(void)data;
	if (!end) {
		if (g_str_has_prefix(i->name, SOURCE) && i->monitor_of_sink == PA_INVALID_INDEX &&
		    (newest.index == PA_INVALID_INDEX || i->index > newest.index)) {
			newest.index = i->index;
			newest.port = port(i->name);
			newest.call = strstr(i->name, "Voice_Call") != NULL;
			newest.mute = i->mute;
		}
		return;
	}
	if (end > 0 && newest.index != PA_INVALID_INDEX) {
		act = mic_seen(&mic, newest.index, newest.port, newest.call, newest.mute, g_get_monotonic_time());
		if (act != MIC_KEEP)
			started(pa_context_set_source_mute_by_index(c, newest.index, act == MIC_MUTE, on_done, NULL), NULL);
		set_state(MIC, (act == MIC_KEEP ? newest.mute : act == MIC_MUTE) ? OFF : ON);
	}
	newest.index = PA_INVALID_INDEX;
}

static void on_card(pa_context *c, const pa_card_info *i, int end, void *data)
{
	(void)c, (void)data;
	if (!end && g_str_equal(i->name, CARD) && i->active_profile2)
		set_state(SPEAKER, strstr(i->active_profile2->name, "Speaker") ? ON : OFF);
}

static void look(void)
{
	started(pa_context_get_source_info_list(pulse, on_source, NULL), NULL);
	started(pa_context_get_card_info_by_name(pulse, CARD, on_card, NULL), NULL);
}

static void on_change(pa_context *c, pa_subscription_event_type_t t, uint32_t index, void *data)
{
	(void)c, (void)t, (void)index, (void)data;
	look();
}

static void pulse_connect(void);

static gboolean reconnect(gpointer data)
{
	(void)data;
	reconnect_timer = 0;
	pulse_connect();
	return G_SOURCE_REMOVE;
}

static void on_pulse(pa_context *c, void *data)
{
	pa_context_state_t s = pa_context_get_state(c);

	(void)data;
	if (s == PA_CONTEXT_READY) {
		pa_context_set_subscribe_callback(c, on_change, NULL);
		started(pa_context_subscribe(c, PA_SUBSCRIPTION_MASK_SOURCE | PA_SUBSCRIPTION_MASK_CARD, NULL, NULL), NULL);
		look();
	} else if (!PA_CONTEXT_IS_GOOD(s) && !reconnect_timer) {
		reconnect_timer = g_timeout_add_seconds(1, reconnect, NULL);
	}
}

static void pulse_connect(void)
{
	if (pulse) {
		pa_context_set_state_callback(pulse, NULL, NULL);
		pa_context_disconnect(pulse);
		pa_context_unref(pulse);
	}
	mic = (struct mic)MIC_INIT;	/* a new server counts from the start */
	pulse = pa_context_new(pa_glib_mainloop_get_api(pulse_loop), "Call buttons");
	pa_context_set_state_callback(pulse, on_pulse, NULL);
	if (pa_context_connect(pulse, NULL, PA_CONTEXT_NOFAIL, NULL) < 0 && !reconnect_timer)
		reconnect_timer = g_timeout_add_seconds(1, reconnect, NULL);
}

/* ---- the buttons ---- */

static void mute(gboolean on, GDBusMethodInvocation *inv)
{
	if (!ready() || mic.source == G_MAXUINT32) {
		if (inv)
			reply(inv, FALSE);
		return;
	}
	if (mic.call)
		mic.muted = on;
	started(pa_context_set_source_mute_by_index(pulse, mic.source, on, on_done, inv), inv);
}

struct press {
	GDBusMethodInvocation *inv;
	gboolean speaker, call, headset;
	GArray *profiles;	/* struct profile */
};

static void no_choice(void)
{
	GVariantBuilder hints;

	g_variant_builder_init(&hints, G_VARIANT_TYPE("a{sv}"));
	g_variant_builder_add(&hints, "{sv}", "transient", g_variant_new_boolean(TRUE));
	g_dbus_connection_call(bus, "org.freedesktop.Notifications", "/org/freedesktop/Notifications",
		"org.freedesktop.Notifications", "Notify",
		g_variant_new("(susssasa{sv}i)", "Calls", 0, "audio-speakers-symbolic", "The call is on the speaker",
			"Connect headphones or a headset to switch between them. "
			"All outputs are in the sound menu.", NULL, &hints, -1),
		NULL, G_DBUS_CALL_FLAGS_NONE, -1, NULL, NULL, NULL);
}

static void on_cards(pa_context *c, const pa_card_info *i, int end, void *data)
{
	struct press *p = data;

	if (!end) {
		if (g_str_has_prefix(i->name, HEADSET)) {
			for (pa_card_profile_info2 **q = i->profiles2; q && *q; q++)
				p->headset |= g_str_has_prefix((*q)->name, "headset-head-unit") && (*q)->available;
		} else if (g_str_equal(i->name, CARD)) {
			p->call = i->active_profile2 && g_str_has_prefix(i->active_profile2->name, "Voice Call");
			for (pa_card_profile_info2 **q = i->profiles2; q && *q; q++) {
				struct profile r = { g_strdup((*q)->name), (*q)->priority, (*q)->available };

				g_array_append_val(p->profiles, r);
			}
		}
		return;
	}
	{
		const char *name = output_pick((struct profile *)p->profiles->data, p->profiles->len, p->speaker, p->headset);

		if (end > 0 && p->call && name) {
			started(pa_context_set_card_profile_by_name(c, CARD, name, on_done, p->inv), p->inv);
		} else {
			if (end > 0 && p->call)
				no_choice();
			reply(p->inv, FALSE);
		}
	}
	for (guint k = 0; k < p->profiles->len; k++)
		g_free((char *)g_array_index(p->profiles, struct profile, k).name);
	g_array_unref(p->profiles);
	g_free(p);
}

static void speaker(gboolean on, GDBusMethodInvocation *inv)
{
	struct press *p;
	pa_operation *o;

	if (!ready()) {
		reply(inv, FALSE);
		return;
	}
	p = g_new0(struct press, 1);
	p->inv = inv;
	p->speaker = on;
	p->profiles = g_array_new(FALSE, FALSE, sizeof(struct profile));
	o = pa_context_get_card_info_list(pulse, on_cards, p);
	if (o)
		pa_operation_unref(o);
	else
		on_cards(pulse, NULL, -1, p);
}

static void on_method(GDBusConnection *c, const char *sender, const char *path, const char *interface, const char *method,
	GVariant *args, GDBusMethodInvocation *inv, gpointer data)
{
	gboolean on;
	guint32 mode;

	(void)c, (void)sender, (void)path, (void)interface, (void)data;
	if (g_str_equal(method, "SelectMode")) {
		g_variant_get(args, "(u)", &mode);
		if (mode > ON) {
			g_dbus_method_invocation_return_error(inv, G_DBUS_ERROR, G_DBUS_ERROR_INVALID_ARGS, "no such mode");
			return;
		}
		if (mode == OFF && mic.call && mic.muted)
			mute(FALSE, NULL);
		set_state(MODE, mode);
		reply(inv, TRUE);
		return;
	}
	g_variant_get(args, "(b)", &on);
	if (g_str_equal(method, "MuteMic"))
		mute(on, inv);
	else
		speaker(on, inv);
}

static GVariant *on_get(GDBusConnection *c, const char *sender, const char *path, const char *interface, const char *name,
	GError **error, gpointer data)
{
	(void)c, (void)sender, (void)path, (void)interface, (void)error, (void)data;
	for (gsize i = 0; i < G_N_ELEMENTS(state); i++)
		if (g_str_equal(name, state[i].name))
			return g_variant_new_uint32(state[i].value);
	return NULL;
}

static void on_bus(GDBusConnection *c, const char *name, gpointer data)
{
	static const GDBusInterfaceVTable table = { on_method, on_get, NULL, { 0 } };
	GDBusNodeInfo *info = g_dbus_node_info_new_for_xml(xml, NULL);

	(void)name, (void)data;
	bus = c;
	g_dbus_connection_register_object(c, PATH, info->interfaces[0], &table, NULL, NULL, NULL);
	g_dbus_node_info_unref(info);
}

static void on_lost(GDBusConnection *c, const char *name, gpointer data)
{
	(void)c, (void)data;
	g_message("%s is taken, or there is no session bus", name);
	status = 1;
	g_main_loop_quit(loop);
}

static gboolean quit(gpointer data)
{
	(void)data;
	g_main_loop_quit(loop);
	return G_SOURCE_CONTINUE;
}

int main(void)
{
	newest.index = PA_INVALID_INDEX;
	loop = g_main_loop_new(NULL, FALSE);
	pulse_loop = pa_glib_mainloop_new(NULL);
	pulse_connect();
	g_bus_own_name(G_BUS_TYPE_SESSION, NAME, G_BUS_NAME_OWNER_FLAGS_DO_NOT_QUEUE, on_bus, NULL, on_lost, NULL, NULL);
	g_unix_signal_add(SIGTERM, quit, NULL);
	g_unix_signal_add(SIGINT, quit, NULL);
	g_main_loop_run(loop);
	return status;
}
