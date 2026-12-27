/* SPDX-License-Identifier: GPL-2.0-or-later */
#include "sms.h"
#include <string.h>

static GByteArray *unhex(const char *h)
{
	GByteArray *b = g_byte_array_new();

	for (; h[0] && h[1]; h += 2) {
		guint8 v = g_ascii_xdigit_value(h[0]) << 4 | g_ascii_xdigit_value(h[1]);

		g_byte_array_append(b, &v, 1);
	}
	return b;
}

static struct sms_part *decode(const char *h)
{
	GByteArray *b = unhex(h);
	guint8 *copy = g_memdup2(b->data, b->len);	/* exact size, for ASan */
	struct sms_part *p = sms_decode(copy, b->len);

	g_free(copy);
	g_byte_array_unref(b);
	return p;
}

static void known(void)
{
	struct sms_part *p = decode("07911326040000F0040B911346610089F60000208062917314080CC8F71D14969741F977FD07");
	GPtrArray *a;
	GByteArray *want;

	g_assert_nonnull(p);
	g_assert_cmpstr(p->number, ==, "+31641600986");
	g_assert_cmpstr(p->text, ==, "How are you?");
	g_assert_cmpint(p->zone, ==, 0);
	{
		GDateTime *t = g_date_time_new_from_unix_utc(p->time);
		char *s = g_date_time_format(t, "%F %T");

		g_assert_cmpstr(s, ==, "2002-08-26 19:37:41");
		g_free(s);
		g_date_time_unref(t);
	}
	sms_part_free(p);

	a = sms_encode("+46708251358", "hellohello", 0, FALSE);
	want = unhex("01000B916407281553F800000AE8329BFD4697D9EC37");
	g_assert_cmpuint(a->len, ==, 1);
	g_assert_cmpmem(((GByteArray *)a->pdata[0])->data, ((GByteArray *)a->pdata[0])->len, want->data, want->len);
	g_byte_array_unref(want);
	g_ptr_array_unref(a);
}

static void special(void)
{
	/* a name instead of a number */
	struct sms_part *p = decode("0004" "0ED0" "C7F7FBCC2E0301" "0000" "62217212000000" "02" "C834");

	g_assert_nonnull(p);
	g_assert_true(g_str_has_prefix(p->number, "Goog"));
	g_assert_cmpstr(p->text, ==, "Hi");
	sms_part_free(p);
	/* data to a port: an MMS notification */
	p = decode("0044" "039121F3" "00F5" "62217212000080" "0B" "0605040B8423F0" "01020304");
	g_assert_nonnull(p);
	g_assert_null(p->text);
	g_assert_cmpmem(p->data->data, p->data->len, "\1\2\3\4", 4);
	sms_part_free(p);
	/* a delivery report */
	p = decode("0006" "2A" "039121F3" "62217212000000" "62217212100000" "00");
	g_assert_true(p->report);
	g_assert_cmpuint(p->reference, ==, 0x2a);
	g_assert_cmpuint(p->status, ==, 0);
	sms_part_free(p);
	/* a time that cannot be: now */
	p = decode("0004" "039121F3" "0000" "FFFFFFFFFFFFFF" "02" "C834");
	g_assert_cmpint(ABS(p->time - g_get_real_time() / G_USEC_PER_SEC), <=, 2);
	sms_part_free(p);
}

/* What we send, turned into what a phone receives, must read the same */
static void both_ways(void)
{
	const char *unit[] = { "a", "[", "\xe2\x82\xac", "\xd8\xa7", "\xf0\x9f\x98\x80", "x\xc3\xa9\n@", "a{\xe2\x82\xac" };
	guint lengths[] = { 0, 1, 7, 8, 66, 67, 68, 69, 70, 71, 76, 77, 80, 81, 133, 134, 135, 152, 153, 154, 160, 161, 306, 307, 459, 460, 1000 };

	for (guint u = 0; u < G_N_ELEMENTS(unit); u++) {
		for (guint l = 0; l < G_N_ELEMENTS(lengths); l++) {
			GString *text = g_string_new(NULL), *back = g_string_new(NULL);
			GPtrArray *a;

			for (guint i = 0; i < lengths[l]; i++)
				g_string_append(text, unit[u]);
			a = sms_encode("0123", text->str, 9, FALSE);
			g_assert_nonnull(a);
			for (guint i = 0; i < a->len; i++) {
				GByteArray *t = a->pdata[i], *r = g_byte_array_new();
				guint8 smsc = 0, first = t->data[0] & 0x40, time[7] = { 0x62, 0x21, 0x72, 0x12, 0, 0, 0x8a };
				struct sms_part *p;
				guint8 *copy;

				g_assert_cmpuint(t->len, <=, 164);
				g_byte_array_append(r, &smsc, 1);
				g_byte_array_append(r, &first, 1);
				g_byte_array_append(r, t->data + 2, 6);
				g_byte_array_append(r, time, 7);
				g_byte_array_append(r, t->data + 8, t->len - 8);
				copy = g_memdup2(r->data, r->len);
				p = sms_decode(copy, r->len);
				g_assert_nonnull(p);
				g_assert_cmpstr(p->number, ==, "0123");
				g_assert_cmpint(p->zone, ==, -420);
				g_assert_cmpuint(p->parts, ==, a->len);
				g_assert_cmpuint(p->part, ==, i + 1);
				g_assert_true(g_utf8_validate(p->text, -1, NULL));
				g_string_append(back, p->text);
				sms_part_free(p);
				g_free(copy);
				g_byte_array_unref(r);
			}
			g_assert_cmpstr(back->str, ==, text->str);
			g_ptr_array_unref(a);
			g_string_free(text, TRUE);
			g_string_free(back, TRUE);
		}
	}
}

static void refused(void)
{
	g_assert_null(sms_encode("", "a", 0, FALSE));
	g_assert_null(sms_encode("+", "a", 0, FALSE));
	g_assert_null(sms_encode("12\n3", "a", 0, FALSE));
	g_assert_null(sms_encode("123456789012345678901", "a", 0, FALSE));
	g_assert_null(sms_encode("1", "\xff", 0, FALSE));
}

static void noise(void)
{
	GRand *r = g_rand_new_with_seed(585);

	for (int i = 0; i < 400000; i++) {
		gsize n = g_rand_int_range(r, 0, 60);
		guint8 *b = g_malloc(n);

		for (gsize k = 0; k < n; k++)
			b[k] = g_rand_int(r) >> (g_rand_int(r) & 7);
		if (n)
			b[0] = g_rand_int_range(r, 0, 3);
		sms_part_free(sms_decode(b, n));
		g_free(b);
	}
	g_rand_free(r);
}

int main(int argc, char **argv)
{
	g_test_init(&argc, &argv, NULL);
	g_test_add_func("/sms/known", known);
	g_test_add_func("/sms/special", special);
	g_test_add_func("/sms/both-ways", both_ways);
	g_test_add_func("/sms/refused", refused);
	g_test_add_func("/sms/noise", noise);
	return g_test_run();
}
