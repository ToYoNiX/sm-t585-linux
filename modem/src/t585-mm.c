/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * The tablet's modem on D-Bus as ModemManager shows one, for NetworkManager and the
 * phone and message programs. shannond drives the modem; this translates.
 * usage: t585-mm [SHANNOND_SOCKET [STATE_DIRECTORY]]
 *
 * Messages are files in the state directory until a program deletes them.
 * The log holds no numbers, texts or identities.
 */
#include "interfaces.h"
#include "sms.h"
#include <gio/gio.h>
#include <gio/gunixsocketaddress.h>
#include <glib-unix.h>
#include <glib/gstdio.h>
#include <string.h>

#define ROOT		"/org/freedesktop/ModemManager1"
#define MODEM		ROOT "/Modem/0"
#define SIM		ROOT "/SIM/0"
#define MM		"org.freedesktop.ModemManager1"
#define ERR		MM ".Error.Core."
#define SOUND		"io.github.toyonix.t585.CallSound"
#define CID		1
#define REGISTER_WAIT	60	/* s */
#define CALL_KEPT	60	/* s an ended call stays, for programs that do not delete it */
#define SMS_KEPT	2000	/* parts; more stay in the network */
#define PART_WAIT	(24 * 3600)	/* s for the rest of a long message */

enum { FAILED = -1, UNKNOWN, INITIALIZING, LOCKED, DISABLED, DISABLING, ENABLING, ENABLED, SEARCHING,
	REGISTERED, DISCONNECTING, CONNECTING, CONNECTED };
enum { CALL_UNKNOWN, DIALING, RINGING_OUT, RINGING_IN, ACTIVE, HELD, WAITING, TERMINATED };
enum { SMS_UNKNOWN, SMS_STORED, SMS_RECEIVING, SMS_RECEIVED, SMS_SENDING, SMS_SENT };
enum { REG_IDLE, REG_HOME, REG_SEARCHING, REG_DENIED, REG_UNKNOWN, REG_ROAMING, REG_EMERGENCY = 8 };

/* ---- objects on the bus ---- */

struct iface {
	const GDBusInterfaceInfo *info;
	GHashTable *values;	/* property -> GVariant */
	guint id;
};

#define NO_CALL	-1

struct call {
	int id;			/* the modem's, from 0; NO_CALL: not dialled or over */
	int state;
	gboolean in, dialled;
	char *number;
};

struct sms {
	GPtrArray *files;	/* the stored parts */
	char *number, *text;
	gboolean in, report, busy;
};

struct object {
	char *path;
	GPtrArray *ifaces;
	struct call *call;
	struct sms *sms;
	GVariant *bearer;	/* the properties it was made with */
};

typedef void (*reply_fn)(gboolean ok, const char *answer, gpointer data);

struct request {
	char *key;
	reply_fn fn;
	gpointer data;
};

static GMainLoop *loop;
static GDBusConnection *bus;
static GHashTable *objects;	/* path -> struct object */
static GPtrArray *calls, *messages, *bearers;	/* struct object, not owned */
static const char *socket_path = "/run/shannond.sock", *state_dir = "/var/lib/t585-mm";
static int exit_code;

static GSocketConnection *modem;
static GDataInputStream *input;
static GQueue requests = G_QUEUE_INIT;
static GHashTable *info, *net;	/* the last "info" and "net" lines */
static gboolean shown;		/* the modem is on the bus */
static int state = UNKNOWN;
static int switching;		/* ENABLING, DISABLING or 0 */
static gboolean data_up;

static struct {
	GDBusMethodInvocation *invocation;
	struct object *bearer;
	GDBusMethodInvocation *cancel;	/* a Disconnect that came meanwhile */
	guint timer;
	gboolean sent;
} connecting;

static GVariant *zero(const char *type)
{
	GVariant *empty = g_variant_ref_sink(g_variant_new_from_data(G_VARIANT_TYPE(type), NULL, 0, FALSE, NULL, NULL));
	GVariant *v = g_variant_get_normal_form(empty);

	g_variant_unref(empty);
	return v;
}

static struct iface *iface(struct object *o, const char *name)
{
	for (guint i = 0; o && i < o->ifaces->len; i++) {
		struct iface *f = o->ifaces->pdata[i];

		if (g_str_equal(f->info->name, name))
			return f;
	}
	return NULL;
}

static struct object *object(const char *path) { return g_hash_table_lookup(objects, path); }

static void set(struct object *o, const char *name, const char *property, GVariant *value)
{
	struct iface *f = iface(o, name);
	GVariant *old;

	g_variant_take_ref(value);
	old = f ? g_hash_table_lookup(f->values, property) : NULL;
	if (!old || g_variant_equal(old, value)) {
		g_variant_unref(value);
		return;
	}
	g_assert(g_variant_is_of_type(value, g_variant_get_type(old)));
	g_hash_table_insert(f->values, g_strdup(property), value);
	if (f->id) {
		GVariantDict changed;

		g_variant_dict_init(&changed, NULL);
		g_variant_dict_insert_value(&changed, property, value);
		g_dbus_connection_emit_signal(bus, NULL, o->path, "org.freedesktop.DBus.Properties", "PropertiesChanged",
			g_variant_new("(s@a{sv}as)", name, g_variant_dict_end(&changed), NULL), NULL);
	}
}

static void emit(struct object *o, const char *name, const char *signal, GVariant *args)
{
	g_dbus_connection_emit_signal(bus, NULL, o->path, name, signal, args, NULL);
}

static GVariant *paths(GPtrArray *list)
{
	GVariantBuilder b;

	g_variant_builder_init(&b, G_VARIANT_TYPE("ao"));
	for (guint i = 0; i < list->len; i++)
		g_variant_builder_add(&b, "o", ((struct object *)list->pdata[i])->path);
	return g_variant_builder_end(&b);
}

static void method(GDBusConnection *c, const char *sender, const char *path, const char *name, const char *member,
	GVariant *args, GDBusMethodInvocation *inv, gpointer data);

static GVariant *property(GDBusConnection *c, const char *sender, const char *path, const char *name,
	const char *member, GError **error, gpointer data)
{
	struct iface *f = iface(object(path), name);
	GVariant *v = f ? g_hash_table_lookup(f->values, member) : NULL;

	(void)c, (void)sender, (void)data;
	if (!v)
		g_set_error(error, G_DBUS_ERROR, G_DBUS_ERROR_UNKNOWN_PROPERTY, "no %s", member);
	return v ? g_variant_ref(v) : NULL;
}

static const GDBusInterfaceVTable vtable = { .method_call = method, .get_property = property };

static void iface_free(gpointer data)
{
	struct iface *f = data;

	if (f->id)
		g_dbus_connection_unregister_object(bus, f->id);
	g_hash_table_unref(f->values);
	g_free(f);
}

static struct object *object_new(const char *path)
{
	struct object *o = g_new0(struct object, 1);

	o->path = g_strdup(path);
	o->ifaces = g_ptr_array_new_with_free_func(iface_free);
	g_hash_table_insert(objects, o->path, o);
	return o;
}

static void add(struct object *o, const GDBusInterfaceInfo *i)
{
	struct iface *f = g_new0(struct iface, 1);

	f->info = i;
	f->values = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, (GDestroyNotify)g_variant_unref);
	for (GDBusPropertyInfo **p = i->properties; p && *p; p++)
		g_hash_table_insert(f->values, g_strdup((*p)->name), zero((*p)->signature));
	g_ptr_array_add(o->ifaces, f);
}

/* On the bus, once its properties are set */
static void publish(struct object *o)
{
	for (guint i = 0; i < o->ifaces->len; i++) {
		struct iface *f = o->ifaces->pdata[i];
		GError *e = NULL;

		if (f->id)
			continue;
		f->id = g_dbus_connection_register_object(bus, o->path, (GDBusInterfaceInfo *)f->info, &vtable, NULL, NULL, &e);
		if (!f->id)
			g_error("%s: %s", o->path, e->message);
	}
}

static void object_free(gpointer data)
{
	struct object *o = data;

	g_ptr_array_unref(o->ifaces);
	if (o->call) {
		g_free(o->call->number);
		g_free(o->call);
	}
	if (o->sms) {
		g_ptr_array_unref(o->sms->files);
		g_free(o->sms->number);
		g_free(o->sms->text);
		g_free(o->sms);
	}
	g_clear_pointer(&o->bearer, g_variant_unref);
	g_free(o->path);
	g_free(o);
}

static struct object *numbered(const char *kind, const GDBusInterfaceInfo *i)
{
	static guint next;
	char *path = g_strdup_printf(ROOT "/%s/%u", kind, next++);
	struct object *o = object_new(path);

	add(o, i);
	g_free(path);
	return o;
}

static GVariant *interfaces_of(struct object *o)
{
	GVariantBuilder b;

	g_variant_builder_init(&b, G_VARIANT_TYPE("a{sa{sv}}"));
	for (guint i = 0; i < o->ifaces->len; i++) {
		struct iface *f = o->ifaces->pdata[i];
		GVariantDict d;
		GHashTableIter it;
		gpointer k, v;

		g_variant_dict_init(&d, NULL);
		g_hash_table_iter_init(&it, f->values);
		while (g_hash_table_iter_next(&it, &k, &v))
			g_variant_dict_insert_value(&d, k, v);
		g_variant_builder_add(&b, "{s@a{sv}}", f->info->name, g_variant_dict_end(&d));
	}
	return g_variant_builder_end(&b);
}

static void fail(GDBusMethodInvocation *inv, const char *error, const char *text)
{
	char *name = g_strconcat(ERR, error, NULL);

	g_dbus_method_invocation_return_dbus_error(inv, name, text);
	g_free(name);
}

static void done(GDBusMethodInvocation *inv) { g_dbus_method_invocation_return_value(inv, NULL); }

/* ---- shannond ---- */

static void sync_modem(void);
static void modem_gone(void);

static void ask(const char *line, const char *key, reply_fn fn, gpointer data)
{
	struct request *r;
	char *out;
	gboolean ok;

	if (!modem) {
		if (fn)
			fn(FALSE, "", data);
		return;
	}
	r = g_new0(struct request, 1);
	r->key = g_strdup(key ? key : line);
	r->fn = fn;
	r->data = data;
	g_queue_push_tail(&requests, r);
	out = g_strconcat(line, "\n", NULL);
	ok = g_output_stream_write_all(g_io_stream_get_output_stream(G_IO_STREAM(modem)), out, strlen(out), NULL, NULL, NULL);
	g_free(out);
	if (!ok)
		g_socket_shutdown(g_socket_connection_get_socket(modem), TRUE, TRUE, NULL);
}

static void tell(const char *line)
{
	char *out = g_strconcat(line, "\n", NULL);

	if (modem)
		g_output_stream_write_all(g_io_stream_get_output_stream(G_IO_STREAM(modem)), out, strlen(out), NULL, NULL, NULL);
	g_free(out);
}

static void answered(gboolean ok, const char *answer)
{
	for (GList *l = requests.head; l; l = l->next) {
		struct request *r = l->data;

		if (!g_str_has_prefix(answer, r->key) &&
			!(ok && g_str_equal(r->key, "data connect") && g_str_has_prefix(answer, "data ") && g_ascii_isdigit(answer[5])))
			continue;
		g_queue_delete_link(&requests, l);
		if (r->fn)
			r->fn(ok, answer, r->data);
		g_free(r->key);
		g_free(r);
		return;
	}
}

/* For a method that only passes a command on */
static void pass(gboolean ok, const char *answer, gpointer data)
{
	(void)answer;
	if (ok)
		done(data);
	else
		fail(data, "Failed", "the modem or the network refused");
}

static void parse(GHashTable *into, const char *line)
{
	char **words = g_strsplit(line, " ", -1);

	g_hash_table_remove_all(into);
	for (char **w = words; *w; w++) {
		char *eq = strchr(*w, '=');

		if (eq && !g_str_equal(eq + 1, "-"))
			g_hash_table_insert(into, g_strndup(*w, eq - *w), g_strdup(eq + 1));
	}
	g_strfreev(words);
}

static const char *get(GHashTable *t, const char *key)
{
	const char *v = g_hash_table_lookup(t, key);

	return v ? v : "";
}

static gboolean is(GHashTable *t, const char *key, const char *value) { return g_str_equal(get(t, key), value); }
static int number(GHashTable *t, const char *key) { return atoi(get(t, key)); }

static GByteArray *unhex(const char *h)
{
	GByteArray *b = g_byte_array_new();

	for (; g_ascii_isxdigit(h[0]) && g_ascii_isxdigit(h[1]); h += 2) {
		guint8 v = g_ascii_xdigit_value(h[0]) << 4 | g_ascii_xdigit_value(h[1]);

		g_byte_array_append(b, &v, 1);
	}
	return b;
}

static char *hex(const guint8 *b, gsize n)
{
	GString *s = g_string_sized_new(n * 2);

	while (n--)
		g_string_append_printf(s, "%02x", *b++);
	return g_string_free(s, FALSE);
}

static char *text_of(const char *h)
{
	GByteArray *b = unhex(h);
	char *s = b->len ? g_utf8_make_valid((char *)b->data, b->len) : g_strdup("");

	g_byte_array_unref(b);
	return s;
}

/* ---- modem, SIM, registration, signal ---- */

static int registration(const char *domain)
{
	static const struct { const char *name; int value; } map[] = {
		{ "home", REG_HOME }, { "roaming", REG_ROAMING }, { "searching", REG_SEARCHING }, { "denied", REG_DENIED },
		{ "not-registered", REG_IDLE }, { "emergency-only", REG_EMERGENCY },
	};

	for (guint i = 0; i < G_N_ELEMENTS(map); i++)
		if (is(net, domain, map[i].name))
			return map[i].value;
	return REG_UNKNOWN;
}

static gboolean registered(int r) { return r == REG_HOME || r == REG_ROAMING; }

static guint technology(void)
{
	static const struct { const char *name; guint bit; } map[] = {
		{ "gsm", 1 << 1 }, { "gprs", 1 << 3 }, { "edge", 1 << 4 }, { "umts", 1 << 5 }, { "lte", 1 << 14 },
	};

	for (guint i = 0; i < G_N_ELEMENTS(map); i++)
		if (is(net, "tech", map[i].name))
			return map[i].bit;
	return 0;
}

static guint lock(void)
{
	return is(info, "sim", "pin-required") ? 2 : is(info, "sim", "puk-required") ? 4 : is(info, "sim", "network-locked") ? 8 : 1;
}

static int state_now(void)
{
	if (is(info, "sim", "absent") || is(info, "sim", "error") || is(info, "sim", "permanently-blocked"))
		return FAILED;
	if (lock() != 1)
		return LOCKED;
	if (!is(info, "sim", "ready"))
		return INITIALIZING;
	if (switching)
		return switching;
	if (!is(net, "radio", "on"))
		return DISABLED;
	if (data_up)
		return CONNECTED;
	if (connecting.sent)
		return CONNECTING;
	if (registered(registration("data")) || registered(registration("voice")))
		return REGISTERED;
	return is(net, "data", "searching") || is(net, "voice", "searching") ? SEARCHING : ENABLED;
}

static guint quality(void)
{
	int v;

	if (*get(net, "rsrp"))
		v = (120 - number(net, "rsrp")) * 100 / 40;	/* -120 to -80 dBm */
	else if (number(net, "rssi") > 0)
		v = (113 - number(net, "rssi")) * 100 / 62;	/* -113 to -51 dBm */
	else
		v = 0;
	return CLAMP(v, 0, 100);
}

/* A SIM's network code has five or six digits; the network tells which at home */
static char *home_network(void)
{
	const char *imsi = get(info, "imsi"), *plmn = get(net, "plmn");
	gsize n = 5;

	if (strlen(plmn) >= 5 && g_str_has_prefix(imsi, plmn))
		n = strlen(plmn);
	else if (imsi[0] == '3' && (imsi[1] == '0' || imsi[1] == '1') && imsi[2] >= '0')
		n = 6;
	return g_strndup(imsi, n);
}

#define KINDS(gsm, umts, lte) ((gsm) << 1 | (umts) << 2 | (lte) << 3)

static guint modes(void)
{
	int m = number(net, "modes");

	return KINDS(m & 1, m >> 1 & 1, m >> 3 & 1);
}

static void sync_signal(struct object *o)
{
	GVariantDict d;

	g_variant_dict_init(&d, NULL);
	if (is(net, "tech", "lte") && *get(net, "rsrp")) {
		g_variant_dict_insert(&d, "rsrp", "d", -(double)number(net, "rsrp"));
		if (*get(net, "rsrq"))
			g_variant_dict_insert(&d, "rsrq", "d", -(double)number(net, "rsrq"));
		if (*get(net, "snr"))
			g_variant_dict_insert(&d, "snr", "d", number(net, "snr") / 10.);
	}
	set(o, MM ".Modem.Signal", "Lte", g_variant_dict_end(&d));
	set(o, MM ".Modem", "SignalQuality", g_variant_new("(ub)", quality(), TRUE));
}

static void sync_modem(void)
{
	struct object *o = object(MODEM), *s = object(SIM);
	int next, reg = registration("data"), voice = registration("voice"), old = state;
	const char *sim = get(info, "sim");
	char *operator, *home;

	if (!o)
		return;
	if (!registered(reg) && registered(voice))
		reg = voice;
	operator = text_of(*get(net, "long") ? get(net, "long") : get(net, "short"));
	if (!*operator && registered(reg)) {
		g_free(operator);
		operator = g_strdup(get(net, "plmn"));
	}
	home = home_network();

	set(o, MM ".Modem", "EquipmentIdentifier", g_variant_new_string(get(info, "imei")));
	set(o, MM ".Modem", "Sim", g_variant_new_object_path(is(info, "sim", "absent") ? "/" : SIM));
	set(o, MM ".Modem", "UnlockRequired", g_variant_new_uint32(lock()));
	set(o, MM ".Modem", "StateFailedReason", g_variant_new_uint32(is(info, "sim", "absent") ? 2 : state_now() == FAILED ? 3 : 0));
	set(o, MM ".Modem", "PowerState", g_variant_new_uint32(is(net, "radio", "on") ? 3 : 2));
	set(o, MM ".Modem", "AccessTechnologies", g_variant_new_uint32(registered(reg) ? technology() : 0));
	set(o, MM ".Modem", "CurrentModes", g_variant_new("(uu)", modes(), 0));
	set(o, MM ".Modem.Modem3gpp", "Imei", g_variant_new_string(get(info, "imei")));
	set(o, MM ".Modem.Modem3gpp", "OperatorCode", g_variant_new_string(registered(reg) ? get(net, "plmn") : ""));
	set(o, MM ".Modem.Modem3gpp", "OperatorName", g_variant_new_string(registered(reg) ? operator : ""));
	set(o, MM ".Modem.Modem3gpp", "PacketServiceState", g_variant_new_uint32(registered(registration("data")) ? 2 : 1));
	set(o, MM ".Modem.Modem3gpp", "EnabledFacilityLocks", g_variant_new_uint32(is(info, "lock", "on") || lock() == 2 || lock() == 4));
	set(o, MM ".Modem.Modem3gpp", "RegistrationState", g_variant_new_uint32(reg));
	set(o, MM ".Modem.Voice", "EmergencyOnly", g_variant_new_boolean(voice == REG_EMERGENCY));
	set(s, MM ".Sim", "Active", g_variant_new_boolean(*sim && !is(info, "sim", "absent")));
	set(s, MM ".Sim", "SimIdentifier", g_variant_new_string(get(info, "iccid")));
	set(s, MM ".Sim", "Imsi", g_variant_new_string(get(info, "imsi")));
	set(s, MM ".Sim", "OperatorIdentifier", g_variant_new_string(home));
	set(s, MM ".Sim", "OperatorName", g_variant_new_string(registration("data") == REG_HOME ? operator : ""));
	sync_signal(o);
	g_free(operator);
	g_free(home);

	next = state_now();
	if (next != old) {
		state = next;
		set(o, MM ".Modem", "State", g_variant_new_int32(next));
		if (shown) {
			emit(o, MM ".Modem", "StateChanged", g_variant_new("(iiu)", old, next, switching ? 1 : 0));
			g_message("modem state %d", next);
		}
	}
	if (!shown && *get(info, "imei") && *sim && !is(info, "sim", "unknown") && g_hash_table_size(net)) {
		shown = TRUE;
		publish(s);
		publish(o);
		emit(object(ROOT), "org.freedesktop.DBus.ObjectManager", "InterfacesAdded",
			g_variant_new("(o@a{sa{sv}})", MODEM, interfaces_of(o)));
		g_message("modem ready, state %d", state);
	}
}

static void modem_new(void)
{
	static const guint combinations[] = { KINDS(1, 1, 1), KINDS(0, 1, 1), KINDS(1, 1, 0), KINDS(0, 0, 1), KINDS(0, 1, 0), KINDS(1, 0, 0) };
	const char *drivers[] = { "exynos_modem" };
	struct object *o = object_new(MODEM), *s = object_new(SIM);
	GVariantBuilder b;
	guint caps = 1 << 2 | 1 << 3, me = 2;
	char *id;

	add(o, &org_freedesktop_modem_manager1_modem_interface);
	add(o, &org_freedesktop_modem_manager1_modem_modem3gpp_interface);
	add(o, &org_freedesktop_modem_manager1_modem_simple_interface);
	add(o, &org_freedesktop_modem_manager1_modem_signal_interface);
	add(o, &org_freedesktop_modem_manager1_modem_voice_interface);
	add(o, &org_freedesktop_modem_manager1_modem_messaging_interface);
	add(s, &org_freedesktop_modem_manager1_sim_interface);

	id = g_compute_checksum_for_string(G_CHECKSUM_SHA1, get(info, "imei"), -1);
	set(o, MM ".Modem", "DeviceIdentifier", g_variant_new_string(id));
	g_free(id);
	id = text_of(get(info, "version"));
	set(o, MM ".Modem", "Revision", g_variant_new_string(g_strstrip(id)));
	g_free(id);
	set(o, MM ".Modem", "Manufacturer", g_variant_new_string("Samsung"));
	set(o, MM ".Modem", "Model", g_variant_new_string("Shannon"));
	set(o, MM ".Modem", "Plugin", g_variant_new_string("t585"));
	set(o, MM ".Modem", "Device", g_variant_new_string("/sys/class/wwan/wwan0"));
	set(o, MM ".Modem", "Physdev", g_variant_new_string("/sys/class/wwan/wwan0"));
	set(o, MM ".Modem", "Drivers", g_variant_new_strv(drivers, 1));
	set(o, MM ".Modem", "PrimaryPort", g_variant_new_string("wwan0"));
	g_variant_builder_init(&b, G_VARIANT_TYPE("a(su)"));
	g_variant_builder_add(&b, "(su)", "wwan0", 1);
	set(o, MM ".Modem", "Ports", g_variant_builder_end(&b));
	set(o, MM ".Modem", "SupportedCapabilities", g_variant_new_fixed_array(G_VARIANT_TYPE_UINT32, &caps, 1, 4));
	set(o, MM ".Modem", "CurrentCapabilities", g_variant_new_uint32(caps));
	set(o, MM ".Modem", "MaxBearers", g_variant_new_uint32(1));
	set(o, MM ".Modem", "MaxActiveBearers", g_variant_new_uint32(1));
	set(o, MM ".Modem", "SupportedIpFamilies", g_variant_new_uint32(1 | 2 | 4));
	g_variant_builder_init(&b, G_VARIANT_TYPE("a(uu)"));
	for (guint i = 0; i < G_N_ELEMENTS(combinations); i++)
		g_variant_builder_add(&b, "(uu)", combinations[i], 0);
	set(o, MM ".Modem", "SupportedModes", g_variant_builder_end(&b));
	set(o, MM ".Modem.Messaging", "SupportedStorages", g_variant_new_fixed_array(G_VARIANT_TYPE_UINT32, &me, 1, 4));
	set(o, MM ".Modem.Messaging", "DefaultStorage", g_variant_new_uint32(me));
	set(o, MM ".Modem.Messaging", "Messages", paths(messages));
	set(s, MM ".Sim", "SimType", g_variant_new_uint32(1));
	set(s, MM ".Sim", "Removability", g_variant_new_uint32(1));
	state = UNKNOWN;
}

/* ---- data ---- */

static void bearer_gone(struct object *o)
{
	g_ptr_array_remove(bearers, o);
	set(object(MODEM), MM ".Modem", "Bearers", paths(bearers));
	g_hash_table_remove(objects, o->path);
}

static void bearer_down(void)
{
	data_up = FALSE;
	for (guint i = 0; i < bearers->len; i++) {
		struct object *o = bearers->pdata[i];

		set(o, MM ".Bearer", "Connected", g_variant_new_boolean(FALSE));
		set(o, MM ".Bearer", "Interface", g_variant_new_string(""));
		set(o, MM ".Bearer", "Ip4Config", zero("a{sv}"));
		set(o, MM ".Bearer", "Ip6Config", zero("a{sv}"));
	}
}

/* An APN has no space in it, and nothing else may end up in the command */
static gboolean apn_valid(const char *apn)
{
	return *apn && strlen(apn) <= 100 &&
		strspn(apn, "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789.-_") == strlen(apn);
}

static struct object *bearer_new(GVariant *properties, const char **error)
{
	struct object *o;
	const char *apn = NULL;

	g_variant_lookup(properties, "apn", "&s", &apn);
	if (!apn || !apn_valid(apn)) {
		*error = "an APN is needed, without spaces or special characters";
		return NULL;
	}
	for (guint i = bearers->len; i-- > 0;)
		bearer_gone(bearers->pdata[i]);
	o = numbered("Bearer", &org_freedesktop_modem_manager1_bearer_interface);
	o->bearer = g_variant_ref(properties);
	set(o, MM ".Bearer", "BearerType", g_variant_new_uint32(1));
	set(o, MM ".Bearer", "IpTimeout", g_variant_new_uint32(20));
	set(o, MM ".Bearer", "ProfileId", g_variant_new_int32(-1));
	set(o, MM ".Bearer", "Properties", g_variant_ref(properties));
	publish(o);
	g_ptr_array_add(bearers, o);
	set(object(MODEM), MM ".Modem", "Bearers", paths(bearers));
	return o;
}

static void connect_end(const char *error, const char *text)
{
	GDBusMethodInvocation *inv = connecting.invocation;
	struct object *o = connecting.bearer;

	g_clear_handle_id(&connecting.timer, g_source_remove);
	memset(&connecting, 0, sizeof(connecting));
	if (error)
		g_message("no data connection: %s", text);
	sync_modem();
	if (error)
		fail(inv, error, text);
	else if (g_str_equal(g_dbus_method_invocation_get_method_name(inv), "Connect") &&
		g_str_equal(g_dbus_method_invocation_get_interface_name(inv), MM ".Modem.Simple"))
		g_dbus_method_invocation_return_value(inv, g_variant_new("(o)", o->path));
	else
		done(inv);
}

static GVariant *ip_config(gboolean six, const char *address, GPtrArray *dns, guint mtu)
{
	GVariantDict d;
	guint n = 0;

	g_variant_dict_init(&d, NULL);
	if (!address) {
		g_variant_dict_insert(&d, "method", "u", 0);
		return g_variant_dict_end(&d);
	}
	/* IPv6: the link's own address; the network announces the rest */
	g_variant_dict_insert(&d, "method", "u", six ? 3 : 2);
	g_variant_dict_insert(&d, "address", "s", address);
	g_variant_dict_insert(&d, "prefix", "u", six ? 64 : 32);
	if (mtu)
		g_variant_dict_insert(&d, "mtu", "u", mtu);
	for (guint i = 0; i < dns->len && n < 3; i++) {
		char key[8];

		if ((strchr(dns->pdata[i], ':') != NULL) != six)
			continue;
		g_snprintf(key, sizeof(key), "dns%u", ++n);
		g_variant_dict_insert(&d, key, "s", (char *)dns->pdata[i]);
	}
	return g_variant_dict_end(&d);
}

/*
 * LTE keeps a modem only if it knows the APN when it registers, so the APN has to be there before
 * anybody connects: the one that worked last with this SIM, or the one the provider list has for it.
 */
#define PROVIDERS	"/usr/share/mobile-broadband-provider-info/serviceproviders.xml"

static char *apn_now;		/* what the modem has: APN and options */
static gboolean apn_looked;
static guint apn_waiting;

static void connect_step(void);
static void disconnect(GDBusMethodInvocation *inv);

static void apn_set(gboolean ok, const char *answer, gpointer data)
{
	(void)answer, (void)data;
	apn_waiting--;
	if (!ok)
		g_message("the modem refused the APN for its first connection");
	connect_step();
}

static void apn_give(const char *options)
{
	char *line;

	if (g_strcmp0(apn_now, options) == 0)
		return;
	g_free(apn_now);
	apn_now = g_strdup(options);
	apn_waiting++;
	line = g_strconcat("data attach ", options, NULL);
	ask(line, "data attach", apn_set, NULL);
	g_free(line);
}

static void apn_save(void)
{
	char *file = g_build_filename(state_dir, "apn", NULL), *line = g_strdup_printf("%.6s %s\n", get(info, "imsi"), apn_now), *old = NULL;
	GError *e = NULL;

	g_file_get_contents(file, &old, NULL, NULL);
	if (g_strcmp0(old, line) && !g_file_set_contents_full(file, line, -1, G_FILE_SET_CONTENTS_CONSISTENT, 0600, &e)) {
		g_message("cannot store the APN: %s", e->message);
		g_error_free(e);
	}
	g_free(old);
	g_free(line);
	g_free(file);
}

static char *apn_options(const char *apn, guint type, guint auth, const char *user, const char *password)
{
	GString *o = g_string_new(apn);

	g_string_append(o, type == 1 ? " ip=4" : type == 2 ? " ip=6" : " ip=46");
	if (*user) {
		char *u = hex((const guint8 *)user, strlen(user)), *s = hex((const guint8 *)password, strlen(password));

		g_string_append_printf(o, " auth=%s user=%s", (auth & 2) && !(auth & 4) ? "pap" : "chap", u);
		if (*s)
			g_string_append_printf(o, " password=%s", s);
		g_free(u);
		g_free(s);
	}
	return g_string_free(o, FALSE);
}

struct provider {
	const char *imsi;
	gsize digits, best;	/* of the network code that fits: this provider's, the best so far */
	gboolean internet;
	char *apn, *user, *password, *found;
	GString *text;
};

static void provider_start(GMarkupParseContext *c, const char *name, const char **keys, const char **values, gpointer data, GError **e)
{
	struct provider *p = data;
	const char *a = "", *b = "";

	(void)c, (void)e;
	for (guint i = 0; keys[i]; i++) {
		if (g_str_equal(keys[i], "mcc") || g_str_equal(keys[i], "value") || g_str_equal(keys[i], "type"))
			a = values[i];
		else if (g_str_equal(keys[i], "mnc"))
			b = values[i];
	}
	g_string_truncate(p->text, 0);
	if (g_str_equal(name, "gsm")) {
		p->digits = 0;
	} else if (g_str_equal(name, "network-id")) {
		if (strlen(a) == 3 && g_str_has_prefix(p->imsi, a) && *b && g_str_has_prefix(p->imsi + 3, b))
			p->digits = MAX(p->digits, 3 + strlen(b));
	} else if (g_str_equal(name, "apn")) {
		g_free(p->apn);
		p->apn = g_strdup(a);
		g_clear_pointer(&p->user, g_free);
		g_clear_pointer(&p->password, g_free);
		p->internet = FALSE;
	} else if (g_str_equal(name, "usage")) {
		p->internet |= g_str_equal(a, "internet");
	}
}

static void provider_end(GMarkupParseContext *c, const char *name, gpointer data, GError **e)
{
	struct provider *p = data;

	(void)c, (void)e;
	if (g_str_equal(name, "username")) {
		g_free(p->user);
		p->user = g_strdup(g_strstrip(p->text->str));
	} else if (g_str_equal(name, "password")) {
		g_free(p->password);
		p->password = g_strdup(g_strstrip(p->text->str));
	} else if (g_str_equal(name, "apn") && p->internet && p->digits > p->best && apn_valid(p->apn)) {
		p->best = p->digits;
		g_free(p->found);
		p->found = apn_options(p->apn, 0, 0, p->user ? p->user : "", p->password ? p->password : "");
	}
}

static void provider_text(GMarkupParseContext *c, const char *text, gsize n, gpointer data, GError **e)
{
	(void)c, (void)e;
	g_string_append_len(((struct provider *)data)->text, text, n);
}

static char *apn_listed(const char *imsi)
{
	static const GMarkupParser parser = { provider_start, provider_end, provider_text, NULL, NULL };
	struct provider p = { .imsi = imsi, .text = g_string_new(NULL) };
	GMarkupParseContext *c;
	char *xml = NULL;
	gsize n;

	if (g_file_get_contents(PROVIDERS, &xml, &n, NULL)) {
		c = g_markup_parse_context_new(&parser, 0, &p, NULL);
		if (!g_markup_parse_context_parse(c, xml, n, NULL))
			g_message("cannot read all of the provider list");
		g_markup_parse_context_free(c);
	}
	g_free(xml);
	g_free(p.apn);
	g_free(p.user);
	g_free(p.password);
	g_string_free(p.text, TRUE);
	return p.found;
}

static void apn_look(void)
{
	const char *imsi = get(info, "imsi");
	char *file, *saved = NULL, *options = NULL;

	if (apn_looked || apn_now || !is(info, "sim", "ready") || strlen(imsi) < 6)
		return;
	apn_looked = TRUE;
	file = g_build_filename(state_dir, "apn", NULL);
	if (g_file_get_contents(file, &saved, NULL, NULL) && !strncmp(saved, imsi, 6) && saved[6] == ' ' && saved[7])
		options = g_strdup(g_strstrip(saved + 7));
	if (!options || !*options || strpbrk(options, "\r\n")) {
		g_free(options);
		options = apn_listed(imsi);
	}
	if (options)
		apn_give(options);
	else
		g_message("no APN is known for this SIM: LTE may not keep the tablet until one is set");
	g_free(options);
	g_free(saved);
	g_free(file);
}

static void connected(gboolean ok, const char *answer, gpointer data)
{
	struct object *o = connecting.bearer;
	char **w;
	const char *four = NULL, *six = NULL;
	GPtrArray *dns;
	guint mtu = 0;

	(void)data;
	if (!connecting.invocation)
		return;
	if (connecting.cancel) {
		GDBusMethodInvocation *inv = connecting.cancel;

		connect_end("Cancelled", "disconnected meanwhile");
		data_up = ok;
		disconnect(inv);
		return;
	}
	if (!ok) {
		connect_end("Failed", "the network gave no data connection");
		return;
	}
	apn_save();
	w = g_strsplit(answer, " ", -1);
	dns = g_ptr_array_new();
	for (guint i = 3; w[0] && w[1] && w[2] && w[i] && w[i + 1]; i += 2) {
		if (g_str_equal(w[i], "ipv4"))
			four = w[i + 1];
		else if (g_str_equal(w[i], "ipv6"))
			six = w[i + 1];
		else if (g_str_equal(w[i], "dns"))
			g_ptr_array_add(dns, w[i + 1]);
		else if (g_str_equal(w[i], "mtu"))
			mtu = atoi(w[i + 1]);
	}
	set(o, MM ".Bearer", "Interface", g_variant_new_string(w[2]));
	set(o, MM ".Bearer", "Ip4Config", ip_config(FALSE, four, dns, mtu));
	set(o, MM ".Bearer", "Ip6Config", ip_config(TRUE, six, dns, mtu));
	set(o, MM ".Bearer", "Connected", g_variant_new_boolean(TRUE));
	data_up = TRUE;
	g_message("data connection up on %s", w[2]);
	g_ptr_array_unref(dns);
	g_strfreev(w);
	connect_end(NULL, NULL);
}

/* Goes on once the modem is registered */
static void connect_step(void)
{
	GVariant *p;
	const char *apn = NULL, *user = "", *password = "";
	guint auth = 0, type = 0;
	gboolean roaming = TRUE;
	char *options, *line;

	if (!connecting.invocation || connecting.sent || lock() != 1)
		return;
	p = connecting.bearer->bearer;
	g_variant_lookup(p, "apn", "&s", &apn);
	g_variant_lookup(p, "user", "&s", &user);
	g_variant_lookup(p, "password", "&s", &password);
	g_variant_lookup(p, "allowed-auth", "u", &auth);
	g_variant_lookup(p, "ip-type", "u", &type);
	g_variant_lookup(p, "allow-roaming", "b", &roaming);
	options = apn_options(apn, type, auth, user, password);
	apn_give(options);
	if (!connecting.invocation || connecting.sent || apn_waiting || !registered(registration("data"))) {
		g_free(options);
		return;
	}
	if (!roaming && registration("data") == REG_ROAMING) {
		g_free(options);
		connect_end("Unauthorized", "roaming is not allowed");
		return;
	}
	connecting.sent = TRUE;
	sync_modem();
	line = g_strdup_printf("data connect %d %s", CID, options);
	ask(line, "data connect", connected, NULL);
	g_free(line);
	g_free(options);
}

static gboolean connect_late(gpointer data)
{
	(void)data;
	connecting.timer = 0;
	if (!connecting.sent)
		connect_end("Timeout", "no network");
	return G_SOURCE_REMOVE;
}

static void connect_radio(gboolean ok, const char *answer, gpointer data)
{
	(void)answer, (void)data;
	if (!ok && connecting.invocation && !connecting.sent)
		connect_end("Failed", "the modem did not switch the radio on");
}

static void connect_unlocked(gboolean ok, const char *answer, gpointer data)
{
	(void)answer, (void)data;
	if (!connecting.invocation)
		return;
	if (!ok)
		connect_end("Failed", "the SIM refused the PIN");
	else if (!is(net, "radio", "on"))
		ask("radio on", NULL, connect_radio, NULL);
}

static gboolean pin_valid(const char *pin)
{
	gsize n = strlen(pin);

	return n >= 4 && n <= 8 && strspn(pin, "0123456789") == n;
}

static void connect_start(GDBusMethodInvocation *inv, struct object *bearer)
{
	const char *pin = NULL;

	if (state_now() == FAILED) {
		fail(inv, "WrongState", "no usable SIM");
		return;
	}
	g_variant_lookup(bearer->bearer, "pin", "&s", &pin);
	if (lock() != 1 && (lock() != 2 || !pin || !pin_valid(pin))) {
		fail(inv, "WrongState", "the SIM is locked");
		return;
	}
	connecting.invocation = inv;
	connecting.bearer = bearer;
	connecting.timer = g_timeout_add_seconds(REGISTER_WAIT, connect_late, NULL);
	if (lock() == 2) {
		char *line = g_strconcat("pin enter ", pin, NULL);

		ask(line, "pin", connect_unlocked, NULL);
		g_free(line);
	} else {
		connect_unlocked(TRUE, NULL, NULL);
		connect_step();
	}
}

static void disconnected(gboolean ok, const char *answer, gpointer data)
{
	(void)answer;
	if (ok) {
		bearer_down();
		sync_modem();
	}
	pass(ok, answer, data);
}

static void disconnect(GDBusMethodInvocation *inv)
{
	char line[32];

	if (connecting.invocation && connecting.sent) {
		if (connecting.cancel)
			fail(inv, "InProgress", "already disconnecting");
		else
			connecting.cancel = inv;	/* goes on when the modem has answered */
		return;
	}
	if (connecting.invocation)
		connect_end("Cancelled", "disconnected meanwhile");
	if (!data_up) {
		done(inv);
		return;
	}
	g_snprintf(line, sizeof(line), "data disconnect %d", CID);
	ask(line, "data disconnect", disconnected, inv);
}

/* ---- calls ---- */

static void call_state(struct object *o, int next, int reason)
{
	int old = o->call->state;

	if (old == next)
		return;
	o->call->state = next;
	set(o, MM ".Call", "StateReason", g_variant_new_int32(reason));
	set(o, MM ".Call", "State", g_variant_new_int32(next));
	emit(o, MM ".Call", "StateChanged", g_variant_new("(iiu)", old, next, reason));
}

static void call_gone(struct object *o)
{
	char *path = g_strdup(o->path);

	g_ptr_array_remove(calls, o);
	g_hash_table_remove(objects, path);
	set(object(MODEM), MM ".Modem.Voice", "Calls", paths(calls));
	if (object(MODEM))
		emit(object(MODEM), MM ".Modem.Voice", "CallDeleted", g_variant_new("(o)", path));
	g_free(path);
}

static gboolean call_expired(gpointer path)
{
	if (object(path))
		call_gone(object(path));
	return G_SOURCE_REMOVE;
}

static void call_over(struct object *o, int reason)
{
	o->call->id = NO_CALL;
	if (o->call->state == TERMINATED)
		return;
	call_state(o, TERMINATED, reason);
	g_timeout_add_seconds_full(G_PRIORITY_DEFAULT, CALL_KEPT, call_expired, g_strdup(o->path), g_free);
}

static struct object *call_new(gboolean in, const char *number)
{
	struct object *o = numbered("Call", &org_freedesktop_modem_manager1_call_interface);

	o->call = g_new0(struct call, 1);
	o->call->id = NO_CALL;
	o->call->in = in;
	o->call->number = g_strdup(number);
	set(o, MM ".Call", "Direction", g_variant_new_int32(in ? 1 : 2));
	set(o, MM ".Call", "Number", g_variant_new_string(number));
	g_ptr_array_add(calls, o);
	return o;
}

static void call_show(struct object *o)
{
	publish(o);
	set(object(MODEM), MM ".Modem.Voice", "Calls", paths(calls));
	emit(object(MODEM), MM ".Modem.Voice", "CallAdded", g_variant_new("(o)", o->path));
}

static struct object *call_by_id(int id)
{
	for (guint i = 0; i < calls->len; i++) {
		struct object *o = calls->pdata[i];

		if (o->call->id == id)
			return o;
	}
	return NULL;
}

/* "1:active:out:123 2:waiting:in:456", or "none": all calls there are */
static void calls_now(const char *list)
{
	static const struct { const char *name; int state; } map[] = {
		{ "active", ACTIVE }, { "holding", HELD }, { "dialing", DIALING }, { "alerting", RINGING_OUT },
		{ "incoming", RINGING_IN }, { "waiting", WAITING },
	};
	char **w = g_strsplit(list, " ", -1);
	GArray *seen = g_array_new(FALSE, FALSE, sizeof(int));

	for (char **c = w; *c && object(MODEM); c++) {
		char **f = g_strsplit(*c, ":", 4);
		int id = f[0] && g_ascii_isdigit(*f[0]) ? atoi(f[0]) : NO_CALL, next = CALL_UNKNOWN;
		gboolean in;
		struct object *o;

		if (id == NO_CALL || g_strv_length(f) != 4) {
			g_strfreev(f);
			continue;
		}
		in = g_str_equal(f[2], "in");
		for (guint i = 0; i < G_N_ELEMENTS(map); i++)
			if (g_str_equal(f[1], map[i].name))
				next = map[i].state;
		g_array_append_val(seen, id);
		o = call_by_id(id);
		if (o && o->call->in != in) {
			call_over(o, 4);
			o = NULL;
		}
		for (guint i = 0; !o && !in && i < calls->len; i++) {
			struct object *d = calls->pdata[i];

			if (d->call->dialled && d->call->id == NO_CALL && !d->call->in && d->call->state != TERMINATED)
				o = d;
		}
		if (!o) {
			o = call_new(in, f[3]);
			o->call->id = id;
			o->call->state = next;
			set(o, MM ".Call", "State", g_variant_new_int32(next));
			set(o, MM ".Call", "StateReason", g_variant_new_int32(in ? 2 : 1));
			call_show(o);
			if (in)
				g_message("incoming call");
		}
		o->call->id = id;
		if (in && *f[3])
			set(o, MM ".Call", "Number", g_variant_new_string(f[3]));
		call_state(o, next, next == ACTIVE && o->call->state < ACTIVE ? 3 : in ? 2 : 1);
		g_strfreev(f);
	}
	for (guint i = 0; i < calls->len; i++) {
		struct object *o = calls->pdata[i];
		gboolean there = o->call->id == NO_CALL;

		for (guint k = 0; k < seen->len; k++)
			there |= g_array_index(seen, int, k) == o->call->id;
		if (!there)
			call_over(o, 4);
	}
	g_array_unref(seen);
	g_strfreev(w);
}

static void call_started(gboolean ok, const char *answer, gpointer data)
{
	GDBusMethodInvocation *inv = data;
	struct object *o = object(g_dbus_method_invocation_get_object_path(inv));

	if (!ok && o)
		call_over(o, 6);
	pass(ok, answer, data);
}

static gboolean only(const char *s, const char *chars, gsize max)
{
	gsize n = strlen(s);

	return n && n <= max && strspn(s, chars) == n;
}

struct tones { GDBusMethodInvocation *inv; char *left; guint at; };

static void next_tone(gboolean ok, const char *answer, gpointer data)
{
	struct tones *t = data;

	(void)answer;
	if (ok && t->left[t->at]) {
		char line[] = "dtmf ?";

		line[5] = t->left[t->at++];
		ask(line, NULL, next_tone, t);
		return;
	}
	pass(ok, NULL, t->inv);
	g_free(t->left);
	g_free(t);
}

static void call_method(struct object *o, const char *member, GVariant *args, GDBusMethodInvocation *inv)
{
	struct call *c = o->call;
	char line[80];

	if (g_str_equal(member, "Start")) {
		if (c->in || c->state == TERMINATED) {
			fail(inv, "WrongState", "this call cannot be started");
		} else if (c->dialled) {
			done(inv);	/* some programs start it twice */
		} else {
			c->dialled = TRUE;
			g_snprintf(line, sizeof(line), "call dial %s", c->number);
			ask(line, NULL, call_started, inv);
		}
	} else if (g_str_equal(member, "SendDtmf")) {
		const char *tones;

		g_variant_get(args, "(&s)", &tones);
		if (!only(tones, "0123456789*#ABCD", 64)) {
			fail(inv, "InvalidArgs", "not a tone");
		} else {
			struct tones *t = g_new0(struct tones, 1);

			t->inv = inv;
			t->left = g_strdup(tones);
			next_tone(TRUE, NULL, t);
		}
	} else if (c->id == NO_CALL && g_str_equal(member, "Hangup")) {
		if (c->dialled && c->state != TERMINATED)
			ask("call hangup", NULL, NULL, NULL);	/* the modem has not listed it yet */
		call_over(o, 4);
		done(inv);
	} else if (c->id == NO_CALL) {
		fail(inv, "WrongState", "the call is over or not started");
	} else if (g_str_equal(member, "Accept")) {
		gboolean other = FALSE;

		for (guint i = 0; i < calls->len; i++)
			other |= ((struct object *)calls->pdata[i])->call->state == ACTIVE;
		if (c->state != RINGING_IN && c->state != WAITING)
			fail(inv, "WrongState", "the call does not ring");
		else
			ask(other ? "call swap" : "call answer", NULL, pass, inv);
	} else if (g_str_equal(member, "Hangup")) {
		g_snprintf(line, sizeof(line), "call hangup %d", c->id);
		ask(line, NULL, pass, inv);
	} else if (g_str_equal(member, "JoinMultiparty")) {
		ask("call join", NULL, pass, inv);
	} else if (g_str_equal(member, "LeaveMultiparty")) {
		g_snprintf(line, sizeof(line), "call split %d", c->id);
		ask(line, NULL, pass, inv);
	} else {
		fail(inv, "Unsupported", "not supported by this modem");
	}
}

static void voice_method(struct object *o, const char *member, GVariant *args, GDBusMethodInvocation *inv)
{
	(void)o;
	if (g_str_equal(member, "ListCalls")) {
		g_dbus_method_invocation_return_value(inv, g_variant_new("(@ao)", paths(calls)));
	} else if (g_str_equal(member, "CreateCall")) {
		GVariant *p = g_variant_get_child_value(args, 0);
		const char *to = "";

		g_variant_lookup(p, "number", "&s", &to);
		if (!only(to + (to[0] == '+'), "0123456789*#", 40)) {
			fail(inv, "InvalidArgs", "not a phone number");
		} else {
			struct object *c = call_new(FALSE, to);

			call_show(c);
			g_dbus_method_invocation_return_value(inv, g_variant_new("(o)", c->path));
		}
		g_variant_unref(p);
	} else if (g_str_equal(member, "DeleteCall")) {
		const char *path;
		struct object *c;

		g_variant_get(args, "(&o)", &path);
		c = object(path);
		if (!c || !c->call) {
			fail(inv, "NotFound", "no such call");
			return;
		}
		if (c->call->id != NO_CALL) {
			char line[32];

			g_snprintf(line, sizeof(line), "call hangup %d", c->call->id);
			ask(line, NULL, NULL, NULL);
		} else if (c->call->dialled && c->call->state != TERMINATED) {
			ask("call hangup", NULL, NULL, NULL);
		}
		call_gone(c);
		done(inv);
	} else if (g_str_equal(member, "HoldAndAccept")) {
		ask("call swap", NULL, pass, inv);
	} else if (g_str_equal(member, "HangupAll")) {
		for (guint i = 0; i < calls->len; i++) {
			struct object *c = calls->pdata[i];
			char line[32];

			g_snprintf(line, sizeof(line), "call hangup %d", c->call->id);
			if (c->call->id != NO_CALL) {
				ask(line, NULL, NULL, NULL);
			} else if (c->call->dialled && c->call->state != TERMINATED) {
				ask("call hangup", NULL, NULL, NULL);
				call_over(c, 4);
			}
		}
		done(inv);
	} else {
		fail(inv, "Unsupported", "not supported by this modem");
	}
}

/* From t585-call-sound: what calls are heard on, and whether the microphone is off */
static void sound_method(struct object *o, const char *member, GVariant *args, GDBusMethodInvocation *inv)
{
	static const char *const outputs[] = { "speaker", "headphones", "headset", NULL };
	const char *output;
	gboolean mute;
	char *line;

	(void)o, (void)member;
	g_variant_get(args, "(&sb)", &output, &mute);
	if (!g_strv_contains(outputs, output)) {
		fail(inv, "InvalidArgs", "not an output");
		return;
	}
	line = g_strconcat("call path ", output, NULL);
	ask(line, NULL, NULL, NULL);
	g_free(line);
	ask(mute ? "call mute on" : "call mute off", NULL, pass, inv);
}

/* ---- messages ---- */

struct stored {
	char *file;
	struct sms_part *part;
	char *pdu;	/* hex */
	gint64 arrived;	/* s */
};
static GPtrArray *waiting;	/* struct stored: parts of long messages that are not complete */
static guint parts_kept;

static void stored_free(gpointer data)
{
	struct stored *s = data;

	g_free(s->file);
	g_free(s->pdu);
	sms_part_free(s->part);
	g_free(s);
}

static char *iso_time(gint64 t, int zone)
{
	GTimeZone *z = g_time_zone_new_offset(zone * 60);
	GDateTime *u = g_date_time_new_from_unix_utc(t), *l = g_date_time_to_timezone(u, z);
	char *s = g_date_time_format(l, "%Y-%m-%dT%H:%M:%S%:z");

	g_date_time_unref(l);
	g_date_time_unref(u);
	g_time_zone_unref(z);
	return s;
}

static struct object *sms_new(const char *number, const char *text)
{
	struct object *o = numbered("SMS", &org_freedesktop_modem_manager1_sms_interface);

	o->sms = g_new0(struct sms, 1);
	o->sms->files = g_ptr_array_new_with_free_func(g_free);
	o->sms->number = g_strdup(number);
	o->sms->text = g_strdup(text);
	set(o, MM ".Sms", "Number", g_variant_new_string(number));
	set(o, MM ".Sms", "Text", g_variant_new_string(text ? text : ""));
	set(o, MM ".Sms", "Storage", g_variant_new_uint32(2));
	set(o, MM ".Sms", "Class", g_variant_new_int32(-1));
	set(o, MM ".Sms", "Validity", g_variant_new("(uv)", 0, g_variant_new_uint32(0)));
	g_ptr_array_add(messages, o);
	return o;
}

static void sms_show(struct object *o, gboolean received)
{
	publish(o);
	set(object(MODEM), MM ".Modem.Messaging", "Messages", paths(messages));
	if (object(MODEM))
		emit(object(MODEM), MM ".Modem.Messaging", "Added", g_variant_new("(ob)", o->path, received));
}

static gboolean same_message(const struct stored *a, const struct stored *b)
{
	return a->part->ref == b->part->ref && a->part->parts == b->part->parts && g_str_equal(a->part->number, b->part->number);
}

/* Shows the message s belongs to, if all of it is there or the wait is over */
static gboolean complete(struct stored *s)
{
	struct stored *have[SMS_PARTS + 1] = { 0 };
	guint n = 0;
	gint64 newest = 0;
	GString *text;
	GByteArray *data;
	struct object *o;
	char *time;

	for (guint i = 0; i < waiting->len; i++) {
		struct stored *w = waiting->pdata[i];

		if (!same_message(w, s))
			continue;
		n += !have[w->part->part];
		have[w->part->part] = w;
		newest = MAX(newest, w->arrived);
	}
	if (n < s->part->parts && g_get_real_time() / G_USEC_PER_SEC - newest < PART_WAIT)
		return FALSE;
	text = g_string_new(NULL);
	data = g_byte_array_new();
	for (guint i = 1; i <= s->part->parts; i++) {
		if (!have[i])
			g_string_append(text, "[...]");
		else if (have[i]->part->text)
			g_string_append(text, have[i]->part->text);
		else
			g_byte_array_append(data, have[i]->part->data->data, have[i]->part->data->len);
	}
	o = sms_new(s->part->number, text->str);
	o->sms->in = TRUE;
	o->sms->report = s->part->report;
	time = iso_time(s->part->time, s->part->zone);
	set(o, MM ".Sms", "Timestamp", g_variant_new_string(time));
	set(o, MM ".Sms", "PduType", g_variant_new_uint32(s->part->report ? 3 : 1));
	set(o, MM ".Sms", "State", g_variant_new_uint32(SMS_RECEIVED));
	set(o, MM ".Sms", "DeliveryState", g_variant_new_uint32(s->part->report ? s->part->status : 0x100));
	set(o, MM ".Sms", "MessageReference", g_variant_new_uint32(s->part->reference));
	set(o, MM ".Sms", "Data", g_variant_new_fixed_array(G_VARIANT_TYPE_BYTE, data->data, data->len, 1));
	g_free(time);
	g_string_free(text, TRUE);
	g_byte_array_unref(data);
	{
		struct stored key = *s;	/* s goes with the others */
		struct sms_part part = *s->part;

		key.part = &part;
		part.number = g_strdup(part.number);
		for (guint i = waiting->len; i-- > 0;) {
			struct stored *w = waiting->pdata[i];

			if (same_message(w, &key)) {
				g_ptr_array_add(o->sms->files, g_strdup(w->file));
				g_ptr_array_remove_index(waiting, i);
			}
		}
		g_free(part.number);
	}
	sms_show(o, TRUE);
	return TRUE;
}

/* Shown as well, so that it can be deleted */
static void unreadable(const char *file, gint64 arrived)
{
	struct object *o = sms_new("Unknown", "[a message of a kind that cannot be shown]");
	char *time = iso_time(arrived, 0);

	o->sms->in = TRUE;
	g_ptr_array_add(o->sms->files, g_strdup(file));
	set(o, MM ".Sms", "Timestamp", g_variant_new_string(time));
	set(o, MM ".Sms", "PduType", g_variant_new_uint32(1));
	set(o, MM ".Sms", "State", g_variant_new_uint32(SMS_RECEIVED));
	set(o, MM ".Sms", "DeliveryState", g_variant_new_uint32(0x100));
	g_free(time);
	sms_show(o, TRUE);
}

static void take(const char *file, const char *pdu, gint64 arrived)
{
	GByteArray *b = unhex(pdu);
	struct sms_part *p = sms_decode(b->data, b->len);
	struct stored *s;

	g_byte_array_unref(b);
	parts_kept++;
	if (!p) {
		g_message("a message of an unknown kind");
		unreadable(file, arrived);
		return;
	}
	s = g_new0(struct stored, 1);
	s->file = g_strdup(file);
	s->pdu = g_strdup(pdu);
	s->part = p;
	s->arrived = arrived;
	if (p->parts == 1) {
		static guint single;	/* never joined with another one */

		p->ref = 0x80000000u + single++;
	}
	g_ptr_array_add(waiting, s);
	complete(s);
}

static void sms_arrived(const char *pdu)
{
	static guint count;
	char *name, *file, *line, *sum;
	GError *e = NULL;
	gint64 now = g_get_real_time();
	gboolean ok;

	/* the network sends it again if our answer got lost */
	for (guint i = 0; i < waiting->len; i++) {
		if (g_str_equal(((struct stored *)waiting->pdata[i])->pdu, pdu)) {
			tell("sms ack ok");
			return;
		}
	}
	if (parts_kept >= SMS_KEPT) {
		g_message("%u messages are stored and nobody deletes them: the network keeps the next", parts_kept);
		tell("sms ack full");
		return;
	}
	sum = g_compute_checksum_for_string(G_CHECKSUM_MD5, pdu, -1);
	name = g_strdup_printf("%016" G_GINT64_FORMAT "-%u-%.8s.sms", now, count++, sum);
	file = g_build_filename(state_dir, name, NULL);
	line = g_strconcat(pdu, "\n", NULL);
	ok = g_file_set_contents_full(file, line, -1, G_FILE_SET_CONTENTS_CONSISTENT | G_FILE_SET_CONTENTS_DURABLE, 0600, &e);
	if (!ok) {
		g_message("cannot store a message: %s", e->message);
		g_error_free(e);
		tell("sms ack full");
	} else {
		tell("sms ack ok");
		take(file, pdu, now / G_USEC_PER_SEC);
	}
	g_free(sum);
	g_free(name);
	g_free(file);
	g_free(line);
}

static gint by_name(gconstpointer a, gconstpointer b) { return strcmp(*(char **)a, *(char **)b); }

static void sms_load(void)
{
	GDir *d = g_dir_open(state_dir, 0, NULL);
	GPtrArray *names = g_ptr_array_new_with_free_func(g_free);
	const char *n;

	while (d && (n = g_dir_read_name(d)))
		if (g_str_has_suffix(n, ".sms"))
			g_ptr_array_add(names, g_strdup(n));
	g_clear_pointer(&d, g_dir_close);
	g_ptr_array_sort(names, by_name);
	for (guint i = 0; i < names->len; i++) {
		char *file = g_build_filename(state_dir, names->pdata[i], NULL), *pdu = NULL;

		if (g_file_get_contents(file, &pdu, NULL, NULL))
			take(file, g_strstrip(pdu), g_ascii_strtoll(names->pdata[i], NULL, 10) / G_USEC_PER_SEC);
		g_free(pdu);
		g_free(file);
	}
	g_ptr_array_unref(names);
}

static gboolean sms_overdue(gpointer data)
{
	(void)data;
	for (guint i = 0; i < waiting->len;)
		i = complete(waiting->pdata[i]) ? 0 : i + 1;
	return G_SOURCE_CONTINUE;
}

struct sending { GDBusMethodInvocation *inv; char *path; GPtrArray *parts; guint next, reference; };

static void sending_free(gpointer data)
{
	struct sending *s = data;

	g_ptr_array_unref(s->parts);
	g_free(s->path);
	g_free(s);
}

static gboolean send_reference(gpointer data)
{
	struct sending *s = data;

	set(object(s->path), MM ".Sms", "MessageReference", g_variant_new_uint32(s->reference));
	return G_SOURCE_REMOVE;
}

static void send_next(gboolean ok, const char *answer, gpointer data)
{
	struct sending *s = data;
	struct object *o = object(s->path);
	const char *ref = answer ? strstr(answer, " ref ") : NULL;

	if (ref)
		s->reference = atoi(ref + 5);
	if (ok && s->next < s->parts->len) {
		GByteArray *t = s->parts->pdata[s->next++];
		char *h = hex(t->data, t->len), *line = g_strconcat("sms send ", h, NULL);

		ask(line, "sms", send_next, s);
		g_free(line);
		g_free(h);
		return;
	}
	if (o) {
		o->sms->busy = FALSE;
		set(o, MM ".Sms", "State", g_variant_new_uint32(ok ? SMS_SENT : SMS_STORED));
	}
	g_message(ok ? "message sent" : "message not sent");
	pass(ok, NULL, s->inv);
	/* After the reply, as ModemManager does: Chatty 0.8.7 crashes if it is there already,
	 * and looks for it 100 ms later */
	g_timeout_add_full(G_PRIORITY_DEFAULT, 40, send_reference, s, sending_free);
}

static void sms_method(struct object *o, const char *member, GVariant *args, GDBusMethodInvocation *inv)
{
	static guint8 long_ref;
	struct sending *s;
	GVariant *report;
	GPtrArray *parts;

	(void)args;
	if (g_str_equal(member, "Store")) {
		done(inv);
		return;
	}
	report = g_hash_table_lookup(iface(o, MM ".Sms")->values, "DeliveryReportRequest");
	parts = o->sms->in || o->sms->busy ? NULL :
		sms_encode(o->sms->number, o->sms->text, long_ref++, g_variant_get_boolean(report));
	if (!parts) {
		fail(inv, "WrongState", "this message cannot be sent");
		return;
	}
	s = g_new0(struct sending, 1);
	s->inv = inv;
	s->path = g_strdup(o->path);
	s->parts = parts;
	o->sms->busy = TRUE;
	set(o, MM ".Sms", "MessageReference", g_variant_new_uint32(0));
	set(o, MM ".Sms", "State", g_variant_new_uint32(SMS_SENDING));
	send_next(TRUE, NULL, s);
}

static char *phone_number(const char *n)
{
	GString *s = g_string_new(NULL);

	for (; *n; n++)
		if (!strchr(" -()./", *n))
			g_string_append_c(s, *n);
	return g_string_free(s, FALSE);
}

static void messaging_method(struct object *o, const char *member, GVariant *args, GDBusMethodInvocation *inv)
{
	(void)o;
	if (g_str_equal(member, "List")) {
		g_dbus_method_invocation_return_value(inv, g_variant_new("(@ao)", paths(messages)));
	} else if (g_str_equal(member, "Create")) {
		GVariant *p = g_variant_get_child_value(args, 0);
		const char *to = "", *text = NULL;
		gboolean report = FALSE;
		char *clean;
		GPtrArray *parts;

		g_variant_lookup(p, "number", "&s", &to);
		g_variant_lookup(p, "text", "&s", &text);
		g_variant_lookup(p, "delivery-report-request", "b", &report);
		clean = phone_number(to);
		parts = text ? sms_encode(clean, text, 0, FALSE) : NULL;
		if (!parts) {
			fail(inv, "InvalidArgs", "a message needs a phone number and a text");
		} else {
			struct object *m = sms_new(clean, text);

			set(m, MM ".Sms", "PduType", g_variant_new_uint32(2));
			set(m, MM ".Sms", "State", g_variant_new_uint32(SMS_UNKNOWN));
			set(m, MM ".Sms", "DeliveryState", g_variant_new_uint32(0x100));
			set(m, MM ".Sms", "DeliveryReportRequest", g_variant_new_boolean(report));
			sms_show(m, FALSE);
			g_dbus_method_invocation_return_value(inv, g_variant_new("(o)", m->path));
			g_ptr_array_unref(parts);
		}
		g_free(clean);
		g_variant_unref(p);
	} else if (g_str_equal(member, "Delete")) {
		const char *path;
		struct object *m;

		g_variant_get(args, "(&o)", &path);
		m = object(path);
		if (!m || !m->sms) {
			fail(inv, "NotFound", "no such message");
			return;
		}
		for (guint i = 0; i < m->sms->files->len; i++) {
			g_unlink(m->sms->files->pdata[i]);
			parts_kept--;
		}
		g_ptr_array_remove(messages, m);
		path = g_strdup(path);
		g_hash_table_remove(objects, path);
		set(object(MODEM), MM ".Modem.Messaging", "Messages", paths(messages));
		if (object(MODEM))
			emit(object(MODEM), MM ".Modem.Messaging", "Deleted", g_variant_new("(o)", path));
		done(inv);
		g_free((char *)path);
	} else {
		fail(inv, "Unsupported", "not supported by this modem");
	}
}

/* ---- the other interfaces ---- */

static void switched(gboolean ok, const char *answer, gpointer data)
{
	if (ok)
		g_hash_table_insert(net, g_strdup("radio"), g_strdup(switching == ENABLING ? "on" : "off"));
	switching = 0;
	sync_modem();
	pass(ok, answer, data);
}

static void radio(gboolean on, GDBusMethodInvocation *inv)
{
	if (lock() != 1 || state_now() == FAILED) {
		fail(inv, "WrongState", "the SIM is missing or locked");
	} else if (on == is(net, "radio", "on")) {
		done(inv);
	} else {
		switching = on ? ENABLING : DISABLING;
		if (!on && connecting.invocation)
			connect_end("Aborted", "the modem is switched off");
		sync_modem();
		ask(on ? "radio on" : "radio off", NULL, switched, inv);
	}
}

static void modem_method(struct object *o, const char *member, GVariant *args, GDBusMethodInvocation *inv)
{
	(void)o;
	if (g_str_equal(member, "Enable")) {
		gboolean on;

		g_variant_get(args, "(b)", &on);
		radio(on, inv);
	} else if (g_str_equal(member, "SetPowerState")) {
		guint power;

		g_variant_get(args, "(u)", &power);
		if (power == 2 || power == 3)
			radio(power == 3, inv);
		else
			fail(inv, "Unsupported", "not supported by this modem");
	} else if (g_str_equal(member, "ListBearers")) {
		g_dbus_method_invocation_return_value(inv, g_variant_new("(@ao)", paths(bearers)));
	} else if (g_str_equal(member, "CreateBearer")) {
		GVariant *p = g_variant_get_child_value(args, 0);
		const char *error = "a data connection is in use";
		struct object *b = data_up || connecting.invocation ? NULL : bearer_new(p, &error);

		if (b)
			g_dbus_method_invocation_return_value(inv, g_variant_new("(o)", b->path));
		else
			fail(inv, "InvalidArgs", error);
		g_variant_unref(p);
	} else if (g_str_equal(member, "DeleteBearer")) {
		const char *path;
		struct object *b;

		g_variant_get(args, "(&o)", &path);
		b = object(path);
		if (!b || !b->bearer) {
			fail(inv, "NotFound", "no such bearer");
		} else if (connecting.bearer == b) {
			fail(inv, "WrongState", "it is being connected");
		} else {
			if (data_up) {
				char line[32];

				g_snprintf(line, sizeof(line), "data disconnect %d", CID);
				ask(line, "data disconnect", NULL, NULL);
				bearer_down();
			}
			bearer_gone(b);
			sync_modem();
			done(inv);
		}
	} else if (g_str_equal(member, "SetCurrentModes")) {
		guint allowed, preferred;
		char line[32];

		g_variant_get(args, "((uu))", &allowed, &preferred);
		if (allowed == 0xffffffff)
			allowed = KINDS(1, 1, 1);
		if (preferred || !allowed || allowed & ~KINDS(1, 1, 1)) {
			fail(inv, "Unsupported", "this modem has no such mode");
			return;
		}
		g_snprintf(line, sizeof(line), "net modes %d", (allowed >> 1 & 1) | (allowed >> 2 & 1) << 1 | (allowed >> 3 & 1) << 3);
		ask(line, NULL, pass, inv);
	} else {
		fail(inv, "Unsupported", "not supported by this modem");
	}
}

static void simple_method(struct object *o, const char *member, GVariant *args, GDBusMethodInvocation *inv)
{
	if (g_str_equal(member, "GetStatus")) {
		static const char *const from[][3] = {
			{ "signal-quality", MM ".Modem", "SignalQuality" },
			{ "access-technologies", MM ".Modem", "AccessTechnologies" },
			{ "current-modes", MM ".Modem", "CurrentModes" },
			{ "m3gpp-registration-state", MM ".Modem.Modem3gpp", "RegistrationState" },
			{ "m3gpp-operator-code", MM ".Modem.Modem3gpp", "OperatorCode" },
			{ "m3gpp-operator-name", MM ".Modem.Modem3gpp", "OperatorName" },
		};
		GVariantDict d;

		g_variant_dict_init(&d, NULL);
		g_variant_dict_insert(&d, "state", "u", (guint)MAX(state, 0));
		for (guint i = 0; i < G_N_ELEMENTS(from); i++)
			g_variant_dict_insert_value(&d, from[i][0], g_hash_table_lookup(iface(o, from[i][1])->values, from[i][2]));
		g_dbus_method_invocation_return_value(inv, g_variant_new("(@a{sv})", g_variant_dict_end(&d)));
	} else if (g_str_equal(member, "Connect")) {
		GVariant *p = g_variant_get_child_value(args, 0);
		const char *error = "";
		struct object *b;

		if (connecting.invocation) {
			fail(inv, "InProgress", "already connecting");
		} else if (data_up && bearers->len && g_variant_equal(((struct object *)bearers->pdata[0])->bearer, p)) {
			g_dbus_method_invocation_return_value(inv, g_variant_new("(o)", ((struct object *)bearers->pdata[0])->path));
		} else if (data_up) {
			fail(inv, "WrongState", "another data connection is in use");
		} else if (!(b = bearer_new(p, &error))) {
			fail(inv, "InvalidArgs", error);
		} else {
			connect_start(inv, b);
		}
		g_variant_unref(p);
	} else {
		disconnect(inv);
	}
}

static void bearer_method(struct object *o, const char *member, GVariant *args, GDBusMethodInvocation *inv)
{
	(void)args;
	if (g_str_equal(member, "Disconnect"))
		disconnect(inv);
	else if (connecting.invocation)
		fail(inv, "InProgress", "already connecting");
	else if (data_up)
		done(inv);
	else
		connect_start(inv, o);
}

static void scanned(gboolean ok, const char *answer, gpointer data)
{
	static const char *const status[] = { "unknown", "available", "current", "forbidden" };
	static const struct { const char *name; guint bit; } tech[] = {
		{ "gsm", 1 << 1 }, { "gprs", 1 << 3 }, { "edge", 1 << 4 }, { "umts", 1 << 5 }, { "lte", 1 << 14 },
	};
	GVariantBuilder b;
	char **w;

	if (!ok) {
		pass(FALSE, NULL, data);
		return;
	}
	g_variant_builder_init(&b, G_VARIANT_TYPE("aa{sv}"));
	w = g_strsplit(answer + strlen("net search"), " ", -1);
	for (char **n = w; *n; n++) {
		char **f = g_strsplit(*n, ":", 3);
		GVariantDict d;
		guint s = 0, t = 0;

		if (g_strv_length(f) == 3) {
			for (guint i = 0; i < G_N_ELEMENTS(status); i++)
				s = g_str_equal(f[1], status[i]) ? i : s;
			for (guint i = 0; i < G_N_ELEMENTS(tech); i++)
				t = g_str_equal(f[2], tech[i].name) ? tech[i].bit : t;
			g_variant_dict_init(&d, NULL);
			g_variant_dict_insert(&d, "status", "u", s);
			g_variant_dict_insert(&d, "operator-code", "s", f[0]);
			if (g_str_equal(f[0], get(net, "plmn"))) {
				char *name = text_of(get(net, "long"));

				g_variant_dict_insert(&d, "operator-long", "s", name);
				g_free(name);
			}
			g_variant_dict_insert(&d, "access-technology", "u", t);
			g_variant_builder_add_value(&b, g_variant_dict_end(&d));
		}
		g_strfreev(f);
	}
	g_strfreev(w);
	g_dbus_method_invocation_return_value(data, g_variant_new("(aa{sv})", &b));
}

static void network_method(struct object *o, const char *member, GVariant *args, GDBusMethodInvocation *inv)
{
	(void)o;
	if (g_str_equal(member, "Scan")) {
		ask("net search", NULL, scanned, inv);
	} else if (g_str_equal(member, "Register")) {
		const char *id;
		char *line;

		g_variant_get(args, "(&s)", &id);
		if (*id && !only(id, "0123456789", 6)) {
			fail(inv, "InvalidArgs", "not a network");
			return;
		}
		line = g_strconcat("net select ", *id ? id : "auto", NULL);
		ask(line, NULL, pass, inv);
		g_free(line);
	} else {
		fail(inv, "Unsupported", "not supported by this modem");
	}
}

static void unlocked(gboolean ok, const char *answer, gpointer data)
{
	const char *name = MM ".Error.MobileEquipment.IncorrectPassword";
	int left = atoi(answer + MIN(strlen("pin "), strlen(answer)));

	if (!ok) {
		GVariantBuilder b;
		guint need = lock();

		g_variant_builder_init(&b, G_VARIANT_TYPE("a{uu}"));
		if (left >= 0 && (need == 2 || need == 4))
			g_variant_builder_add(&b, "{uu}", need, left);
		set(object(MODEM), MM ".Modem", "UnlockRetries", g_variant_builder_end(&b));
		g_dbus_method_invocation_return_dbus_error(data, name, "the SIM refused");
		return;
	}
	set(object(MODEM), MM ".Modem", "UnlockRetries", zero("a{uu}"));
	done(data);
}

static void sim_method(struct object *o, const char *member, GVariant *args, GDBusMethodInvocation *inv)
{
	const char *a = "", *b = NULL;
	gboolean on = FALSE;
	char *line = NULL;

	(void)o;
	if (g_str_equal(member, "SendPin"))
		g_variant_get(args, "(&s)", &a);
	else if (g_str_equal(member, "SendPuk") || g_str_equal(member, "ChangePin"))
		g_variant_get(args, "(&s&s)", &a, &b);
	else if (g_str_equal(member, "EnablePin"))
		g_variant_get(args, "(&sb)", &a, &on);
	if (!pin_valid(a) || (b && !pin_valid(b))) {
		if (g_str_equal(member, "SetPreferredNetworks"))
			fail(inv, "Unsupported", "not supported by this modem");
		else
			g_dbus_method_invocation_return_dbus_error(inv, MM ".Error.MobileEquipment.IncorrectPassword", "a PIN has 4 to 8 digits");
		return;
	}
	if (g_str_equal(member, "SendPin"))
		line = g_strdup_printf("pin enter %s", a);
	else if (g_str_equal(member, "SendPuk"))
		line = g_strdup_printf("pin unblock %s %s", a, b);
	else if (g_str_equal(member, "ChangePin"))
		line = g_strdup_printf("pin change %s %s", a, b);
	else
		line = g_strdup_printf("pin lock %s %s", on ? "on" : "off", a);
	ask(line, "pin", unlocked, inv);
	g_free(line);
}

static void signal_method(struct object *o, const char *member, GVariant *args, GDBusMethodInvocation *inv)
{
	if (g_str_equal(member, "Setup")) {
		guint rate;

		g_variant_get(args, "(u)", &rate);
		set(o, MM ".Modem.Signal", "Rate", g_variant_new_uint32(rate));
		done(inv);
	} else {
		fail(inv, "Unsupported", "not supported by this modem");
	}
}

static void manager_method(struct object *o, const char *member, GVariant *args, GDBusMethodInvocation *inv)
{
	(void)o, (void)args;
	if (g_str_equal(member, "InhibitDevice"))
		fail(inv, "Unsupported", "not supported by this modem");
	else
		done(inv);
}

static const struct {
	const char *name;
	void (*fn)(struct object *o, const char *member, GVariant *args, GDBusMethodInvocation *inv);
	const char *action, *open;	/* polkit's action, and what needs none */
} handlers[] = {
	{ MM, manager_method, "Control", "" },
	{ MM ".Modem", modem_method, "Device.Control", "ListBearers" },
	{ MM ".Modem.Simple", simple_method, "Device.Control", "GetStatus" },
	{ MM ".Modem.Modem3gpp", network_method, "Device.Control", "" },
	{ MM ".Modem.Signal", signal_method, "Device.Control", "" },
	{ MM ".Bearer", bearer_method, "Device.Control", "" },
	{ MM ".Sim", sim_method, "Device.Control", "" },
	{ MM ".Modem.Voice", voice_method, "Voice", "ListCalls" },
	{ MM ".Call", call_method, "Voice", "" },
	{ SOUND, sound_method, "Voice", "" },
	{ MM ".Modem.Messaging", messaging_method, "Messaging", "List" },
	{ MM ".Sms", sms_method, "Messaging", "" },
};

static void dispatch(guint h, GDBusMethodInvocation *inv)
{
	struct object *o = object(g_dbus_method_invocation_get_object_path(inv));

	/* it may have gone while polkit asked */
	if (!iface(o, handlers[h].name))
		fail(inv, "NotFound", "the object is gone");
	else
		handlers[h].fn(o, g_dbus_method_invocation_get_method_name(inv), g_dbus_method_invocation_get_parameters(inv), inv);
}

static void authorized(GObject *source, GAsyncResult *res, gpointer data)
{
	GDBusMethodInvocation *inv = data;
	GVariant *v = g_dbus_connection_call_finish(G_DBUS_CONNECTION(source), res, NULL);
	guint h = GPOINTER_TO_UINT(g_object_get_data(G_OBJECT(inv), "handler"));
	gboolean ok = FALSE;

	if (v)
		g_variant_get(v, "((bba{ss}))", &ok, NULL, NULL);
	g_clear_pointer(&v, g_variant_unref);
	if (ok)
		dispatch(h, inv);
	else
		fail(inv, "Unauthorized", "not allowed");
}

static void method(GDBusConnection *c, const char *sender, const char *path, const char *name, const char *member,
	GVariant *args, GDBusMethodInvocation *inv, gpointer data)
{
	GVariantBuilder subject;
	char *action;
	guint h;

	(void)args, (void)data;
	if (g_str_equal(member, "GetManagedObjects")) {
		GVariantBuilder b;

		g_variant_builder_init(&b, G_VARIANT_TYPE("a{oa{sa{sv}}}"));
		if (shown)
			g_variant_builder_add(&b, "{o@a{sa{sv}}}", MODEM, interfaces_of(object(MODEM)));
		g_dbus_method_invocation_return_value(inv, g_variant_new("(a{oa{sa{sv}}})", &b));
		return;
	}
	for (h = 0; h < G_N_ELEMENTS(handlers) && !g_str_equal(handlers[h].name, name); h++)
		;
	g_return_if_fail(h < G_N_ELEMENTS(handlers) && object(path));
	if (g_str_equal(handlers[h].open, member)) {
		dispatch(h, inv);
		return;
	}
	g_object_set_data(G_OBJECT(inv), "handler", GUINT_TO_POINTER(h));
	g_variant_builder_init(&subject, G_VARIANT_TYPE("a{sv}"));
	g_variant_builder_add(&subject, "{sv}", "name", g_variant_new_string(sender));
	action = g_strconcat(MM ".", handlers[h].action, NULL);
	g_dbus_connection_call(c, "org.freedesktop.PolicyKit1", "/org/freedesktop/PolicyKit1/Authority",
		"org.freedesktop.PolicyKit1.Authority", "CheckAuthorization",
		g_variant_new("((sa{sv})sa{ss}us)", "system-bus-name", &subject, action, NULL, 1, ""),
		G_VARIANT_TYPE("((bba{ss}))"), G_DBUS_CALL_FLAGS_NONE, 120000, NULL, authorized, inv);
	g_free(action);
}

/* ---- the connection to shannond ---- */

static void line_read(GObject *source, GAsyncResult *res, gpointer data);

static void event(const char *e)
{
	if (g_str_has_prefix(e, "info ")) {
		parse(info, e);
	} else if (g_str_has_prefix(e, "net ")) {
		parse(net, e);
	} else if (g_str_has_prefix(e, "calls ")) {
		if (object(MODEM))
			calls_now(e + strlen("calls "));
		return;
	} else if (g_str_has_prefix(e, "sms ")) {
		sms_arrived(e + strlen("sms "));
		return;
	} else if (g_str_has_prefix(e, "sms-report ")) {
		sms_arrived(e + strlen("sms-report "));
		return;
	} else if (g_str_has_prefix(e, "data ")) {
		if (atoi(e + 5) == CID && g_str_has_suffix(e, " down") && data_up) {
			g_message("the network ended the data connection");
			bearer_down();
		}
	} else {
		return;
	}
	if (!object(MODEM) && *get(info, "imei"))
		modem_new();
	sync_modem();
	connect_step();
	apn_look();
}

static void read_next(void)
{
	g_data_input_stream_read_line_async(input, G_PRIORITY_DEFAULT, NULL, line_read, g_object_ref(input));
}

/* A connection of an earlier run of this program: NetworkManager starts anew */
static void left_over(const char *list)
{
	char key[16], line[32];

	g_snprintf(key, sizeof(key), " %d:", CID);
	g_snprintf(line, sizeof(line), "data disconnect %d", CID);
	if (strstr(list, key))
		ask(line, "data disconnect", NULL, NULL);
}

static void line_read(GObject *source, GAsyncResult *res, gpointer data)
{
	char *line = g_data_input_stream_read_line_finish(G_DATA_INPUT_STREAM(source), res, NULL, NULL);

	if (G_DATA_INPUT_STREAM(source) == input) {
		if (!line) {
			modem_gone();
		} else {
			if (g_str_has_prefix(line, "event "))
				event(line + 6);
			else if (g_str_has_prefix(line, "ok "))
				answered(TRUE, line + 3);
			else if (g_str_has_prefix(line, "error "))
				answered(FALSE, line + 6);
			else if (g_str_has_prefix(line, "data: "))
				left_over(line);
			if (input)
				read_next();
		}
	}
	g_free(line);
	g_object_unref(data);
}

static void modem_open(void)
{
	GSocketClient *client;
	GSocketAddress *address;

	if (modem || !g_file_test(socket_path, G_FILE_TEST_EXISTS))
		return;
	client = g_socket_client_new();
	address = g_unix_socket_address_new(socket_path);
	modem = g_socket_client_connect(client, G_SOCKET_CONNECTABLE(address), NULL, NULL);
	g_object_unref(address);
	g_object_unref(client);
	if (!modem)
		return;
	g_message("shannond is there");
	input = g_data_input_stream_new(g_io_stream_get_input_stream(G_IO_STREAM(modem)));
	read_next();
	tell("data list");
	ask("watch", NULL, NULL, NULL);
}

static void modem_gone(void)
{
	const char *names[] = { MM ".Modem", MM ".Modem.Modem3gpp", MM ".Modem.Simple", MM ".Modem.Signal",
		MM ".Modem.Voice", MM ".Modem.Messaging", NULL };
	struct request *r;

	g_message("the modem is gone");
	g_clear_object(&input);
	g_clear_object(&modem);
	while ((r = g_queue_pop_head(&requests))) {
		if (r->fn)
			r->fn(FALSE, "", r->data);
		g_free(r->key);
		g_free(r);
	}
	if (connecting.invocation)
		connect_end("Aborted", "the modem is gone");
	g_clear_pointer(&apn_now, g_free);
	apn_looked = FALSE;
	bearer_down();
	while (calls->len)
		call_gone(calls->pdata[0]);
	while (bearers->len)
		bearer_gone(bearers->pdata[0]);
	switching = 0;
	g_hash_table_remove_all(info);
	g_hash_table_remove_all(net);
	g_hash_table_remove(objects, MODEM);
	g_hash_table_remove(objects, SIM);
	if (shown)
		emit(object(ROOT), "org.freedesktop.DBus.ObjectManager", "InterfacesRemoved", g_variant_new("(o^as)", MODEM, names));
	shown = FALSE;
	modem_open();
}

static void socket_changed(GFileMonitor *m, GFile *file, GFile *other, GFileMonitorEvent e, gpointer data)
{
	(void)m, (void)file, (void)other, (void)data;
	if (e != G_FILE_MONITOR_EVENT_DELETED)
		modem_open();
}

/* ---- */

static const GDBusArgInfo object_arg = { -1, "object", "o", NULL }, all_arg = { -1, "objects", "a{oa{sa{sv}}}", NULL },
	added_arg = { -1, "interfaces", "a{sa{sv}}", NULL }, removed_arg = { -1, "interfaces", "as", NULL };
static const GDBusArgInfo *const all_args[] = { &all_arg, NULL }, *const added_args[] = { &object_arg, &added_arg, NULL },
	*const removed_args[] = { &object_arg, &removed_arg, NULL };
static const GDBusMethodInfo managed = { -1, "GetManagedObjects", NULL, (GDBusArgInfo **)all_args, NULL };
static const GDBusMethodInfo *const manager_methods[] = { &managed, NULL };
static const GDBusSignalInfo added = { -1, "InterfacesAdded", (GDBusArgInfo **)added_args, NULL },
	removed = { -1, "InterfacesRemoved", (GDBusArgInfo **)removed_args, NULL };
static const GDBusSignalInfo *const manager_signals[] = { &added, &removed, NULL };
static const GDBusInterfaceInfo object_manager = { -1, "org.freedesktop.DBus.ObjectManager",
	(GDBusMethodInfo **)manager_methods, (GDBusSignalInfo **)manager_signals, NULL, NULL };

static const GDBusArgInfo output_arg = { -1, "output", "s", NULL }, mute_arg = { -1, "mute", "b", NULL };
static const GDBusArgInfo *const sound_args[] = { &output_arg, &mute_arg, NULL };
static const GDBusMethodInfo set_sound = { -1, "Set", (GDBusArgInfo **)sound_args, NULL, NULL };
static const GDBusMethodInfo *const sound_methods[] = { &set_sound, NULL };
static const GDBusInterfaceInfo call_sound = { -1, SOUND, (GDBusMethodInfo **)sound_methods, NULL, NULL, NULL };

static void name_lost(GDBusConnection *c, const char *name, gpointer data)
{
	(void)c, (void)data;
	g_printerr("%s belongs to another program\n", name);
	exit_code = 1;
	g_main_loop_quit(loop);
}

static gboolean quit(gpointer data)
{
	(void)data;
	g_main_loop_quit(loop);
	return G_SOURCE_CONTINUE;
}

int main(int argc, char **argv)
{
	GError *e = NULL;
	GFile *f;
	GFileMonitor *monitor;
	struct object *root;

	if (argc > 1)
		socket_path = argv[1];
	if (argc > 2)
		state_dir = argv[2];
	bus = g_bus_get_sync(G_BUS_TYPE_SYSTEM, NULL, &e);
	if (!bus) {
		g_printerr("%s\n", e->message);
		return 1;
	}
	loop = g_main_loop_new(NULL, FALSE);
	objects = g_hash_table_new_full(g_str_hash, g_str_equal, NULL, object_free);
	info = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, g_free);
	net = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, g_free);
	calls = g_ptr_array_new();
	messages = g_ptr_array_new();
	bearers = g_ptr_array_new();
	waiting = g_ptr_array_new_with_free_func(stored_free);

	root = object_new(ROOT);
	add(root, &org_freedesktop_modem_manager1_interface);
	add(root, &object_manager);
	add(root, &call_sound);
	set(root, MM, "Version", g_variant_new_string("1.24.0"));
	publish(root);
	sms_load();
	g_timeout_add_seconds(3600, sms_overdue, NULL);
	g_bus_own_name_on_connection(bus, MM, G_BUS_NAME_OWNER_FLAGS_DO_NOT_QUEUE, NULL, name_lost, NULL, NULL);

	f = g_file_new_for_path(socket_path);
	monitor = g_file_monitor_file(f, G_FILE_MONITOR_NONE, NULL, NULL);
	if (monitor)
		g_signal_connect(monitor, "changed", G_CALLBACK(socket_changed), NULL);
	modem_open();
	g_unix_signal_add(SIGTERM, quit, NULL);
	g_unix_signal_add(SIGINT, quit, NULL);
	g_main_loop_run(loop);
	g_dbus_connection_flush_sync(bus, NULL, NULL);
	g_clear_object(&monitor);
	g_object_unref(f);
	return exit_code;
}
