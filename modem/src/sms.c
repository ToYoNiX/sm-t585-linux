/* SPDX-License-Identifier: GPL-2.0-or-later */
#include "sms.h"
#include <string.h>

#define ESC 0x1b

static const gunichar gsm7[128] = {
	'@', 0xa3, '$', 0xa5, 0xe8, 0xe9, 0xf9, 0xec, 0xf2, 0xc7, '\n', 0xd8, 0xf8, '\r', 0xc5, 0xe5,
	0x394, '_', 0x3a6, 0x393, 0x39b, 0x3a9, 0x3a0, 0x3a8, 0x3a3, 0x398, 0x39e, 0, 0xc6, 0xe6, 0xdf, 0xc9,
	' ', '!', '"', '#', 0xa4, '%', '&', '\'', '(', ')', '*', '+', ',', '-', '.', '/',
	'0', '1', '2', '3', '4', '5', '6', '7', '8', '9', ':', ';', '<', '=', '>', '?',
	0xa1, 'A', 'B', 'C', 'D', 'E', 'F', 'G', 'H', 'I', 'J', 'K', 'L', 'M', 'N', 'O',
	'P', 'Q', 'R', 'S', 'T', 'U', 'V', 'W', 'X', 'Y', 'Z', 0xc4, 0xd6, 0xd1, 0xdc, 0xa7,
	0xbf, 'a', 'b', 'c', 'd', 'e', 'f', 'g', 'h', 'i', 'j', 'k', 'l', 'm', 'n', 'o',
	'p', 'q', 'r', 's', 't', 'u', 'v', 'w', 'x', 'y', 'z', 0xe4, 0xf6, 0xf1, 0xfc, 0xe0,
};
static const struct { guint8 code; gunichar c; } gsm7_escaped[] = {
	{ 0x0a, '\f' }, { 0x14, '^' }, { 0x28, '{' }, { 0x29, '}' }, { 0x2f, '\\' },
	{ 0x3c, '[' }, { 0x3d, '~' }, { 0x3e, ']' }, { 0x40, '|' }, { 0x65, 0x20ac },
};

/* skip: septets before the text, which the user data header takes */
static char *decode7(const guint8 *b, gsize size, guint septets, guint skip)
{
	GString *s = g_string_new(NULL);
	gboolean escaped = FALSE;

	for (guint i = skip; i < septets; i++) {
		gsize at = i * 7 / 8;
		guint shift = i * 7 % 8, v;
		gunichar c;

		if (at >= size)
			break;
		v = b[at] >> shift;
		if (shift > 1 && at + 1 < size)
			v |= b[at + 1] << (8 - shift);
		v &= 0x7f;
		if (!escaped && v == ESC) {
			escaped = TRUE;
			continue;
		}
		c = gsm7[v] ? gsm7[v] : ' ';
		for (guint k = 0; escaped && k < G_N_ELEMENTS(gsm7_escaped); k++)
			if (gsm7_escaped[k].code == v)
				c = gsm7_escaped[k].c;
		escaped = FALSE;
		g_string_append_unichar(s, c);
	}
	return g_string_free(s, FALSE);
}

static char *decode16(const guint8 *b, gsize size)
{
	GString *s = g_string_new(NULL);

	for (gsize i = 0; i + 1 < size; i += 2) {
		gunichar c = b[i] << 8 | b[i + 1];

		if (c >= 0xd800 && c < 0xdc00 && i + 3 < size && (b[i + 2] & 0xfc) == 0xdc) {
			c = 0x10000 + ((c & 0x3ff) << 10) + ((b[i + 2] & 3) << 8 | b[i + 3]);
			i += 2;
		}
		if (c && g_unichar_validate(c))
			g_string_append_unichar(s, c);
		else
			g_string_append_unichar(s, 0xfffd);
	}
	return g_string_free(s, FALSE);
}

/* An address: digits, type, then the digits in BCD or a name in 7 bit */
static char *address(const guint8 **p, const guint8 *end)
{
	static const char digits[] = "0123456789*#abc";
	guint count, type, bytes;
	const guint8 *b;
	GString *s;

	if (end - *p < 2)
		return NULL;
	count = (*p)[0];
	type = (*p)[1];
	bytes = (count + 1) / 2;
	b = *p + 2;
	if (count > 20 || end - b < bytes)
		return NULL;
	*p = b + bytes;
	if ((type & 0x70) == 0x50)
		return decode7(b, bytes, count * 4 / 7, 0);
	s = g_string_new((type & 0x70) == 0x10 ? "+" : "");
	for (guint i = 0; i < count; i++) {
		guint d = i & 1 ? b[i / 2] >> 4 : b[i / 2] & 15;

		if (d < 15)
			g_string_append_c(s, digits[d]);
	}
	return g_string_free(s, FALSE);
}

static int bcd(guint8 b) { return (b & 15) * 10 + (b >> 4); }

static void timestamp(const guint8 *b, struct sms_part *p)
{
	int quarters = (b[6] & 7) * 10 + (b[6] >> 4);
	GDateTime *t = g_date_time_new_utc(2000 + bcd(b[0]), bcd(b[1]), bcd(b[2]), bcd(b[3]), bcd(b[4]), bcd(b[5]));

	p->zone = quarters * (b[6] & 8 ? -15 : 15);
	if (!t || ABS(p->zone) > 14 * 60) {
		p->zone = 0;
		p->time = g_get_real_time() / G_USEC_PER_SEC;
	} else {
		p->time = g_date_time_to_unix(t) - p->zone * 60;
	}
	g_clear_pointer(&t, g_date_time_unref);
}

static void header(const guint8 *b, gsize size, struct sms_part *p)
{
	for (gsize i = 0; i + 2 <= size && i + 2 + b[i + 1] <= size; i += 2 + b[i + 1]) {
		const guint8 *v = b + i + 2;
		guint n = b[i + 1], total = 0, part = 0, ref = 0;

		if (b[i] == 0x00 && n == 3) {
			ref = v[0];
			total = v[1];
			part = v[2];
		} else if (b[i] == 0x08 && n == 4) {
			ref = 0x10000 | v[0] << 8 | v[1];
			total = v[2];
			part = v[3];
		}
		if (part > 0 && part <= total) {
			p->ref = ref;
			p->parts = total;
			p->part = part;
		}
	}
}

static int alphabet(guint8 dcs)
{
	if ((dcs & 0xc0) == 0x00 || (dcs & 0xc0) == 0x40)
		return dcs & 0x20 ? 1 : dcs >> 2 & 3;	/* compressed text: as data */
	if ((dcs & 0xf0) == 0xe0)
		return 2;
	if ((dcs & 0xf0) == 0xf0)
		return dcs & 4 ? 1 : 0;
	return 0;
}

struct sms_part *sms_decode(const guint8 *pdu, gsize size)
{
	const guint8 *b = pdu, *end = pdu + size;
	struct sms_part *p;
	guint8 first, dcs;
	guint length, head = 0;
	int code;

	if (!size || size < (gsize)pdu[0] + 2)
		return NULL;
	b += 1 + pdu[0];
	first = *b++;
	p = g_new0(struct sms_part, 1);
	p->part = p->parts = 1;
	p->report = (first & 3) == 2;
	if ((first & 3) == 1 || (first & 3) == 3)
		goto bad;
	if (p->report) {
		if (b == end)
			goto bad;
		p->reference = *b++;
	}
	p->number = address(&b, end);
	if (!p->number)
		goto bad;
	if (p->report) {
		if (end - b < 15)
			goto bad;
		timestamp(b, p);
		p->status = b[14];
		p->text = g_strdup("");
		return p;
	}
	if (end - b < 10)
		goto bad;
	dcs = b[1];
	timestamp(b + 2, p);
	length = b[9];
	b += 10;
	code = alphabet(dcs);
	if (first & 0x40) {
		if (b == end || end - b < 1 + b[0])
			goto bad;
		head = 1 + b[0];
		header(b + 1, b[0], p);
	}
	if (code == 0) {
		p->text = decode7(b, end - b, length, (head * 8 + 6) / 7);
		return p;
	}
	length = MIN(length, end - b);
	if (length < head)
		goto bad;
	if (code == 1) {
		p->data = g_byte_array_new();
		g_byte_array_append(p->data, b + head, length - head);
	} else {
		p->text = decode16(b + head, length - head);
	}
	return p;
bad:
	sms_part_free(p);
	return NULL;
}

void sms_part_free(struct sms_part *p)
{
	if (!p)
		return;
	g_free(p->number);
	g_free(p->text);
	g_clear_pointer(&p->data, g_byte_array_unref);
	g_free(p);
}

/* One character as septets (0, 1 or 2 of them) */
static guint encode7(gunichar c, guint8 out[2])
{
	for (guint i = 0; i < 128; i++) {
		if (gsm7[i] == c && i != ESC) {
			out[0] = i;
			return 1;
		}
	}
	for (guint i = 0; i < G_N_ELEMENTS(gsm7_escaped); i++) {
		if (gsm7_escaped[i].c == c) {
			out[0] = ESC;
			out[1] = gsm7_escaped[i].code;
			return 2;
		}
	}
	return 0;
}

static guint encode16(gunichar c, guint8 out[4])
{
	if (c < 0x10000) {
		out[0] = c >> 8;
		out[1] = c;
		return 2;
	}
	c -= 0x10000;
	out[0] = 0xd8 | c >> 18;
	out[1] = c >> 10;
	out[2] = 0xdc | (c >> 8 & 3);
	out[3] = c;
	return 4;
}

static GByteArray *start(const char *number, gboolean report, gboolean long_message, gboolean wide)
{
	GByteArray *t = g_byte_array_new();
	gboolean plus = number[0] == '+';
	const char *digits = number + plus;
	guint count = strlen(digits);
	guint8 h[] = { 0x01 | (report ? 0x20 : 0) | (long_message ? 0x40 : 0), 0, count, plus ? 0x91 : 0x81 };
	guint8 tail[] = { 0, wide ? 0x08 : 0x00 };

	g_byte_array_append(t, h, sizeof(h));
	for (guint i = 0; i < count; i += 2) {
		guint8 v = 0;

		for (guint k = 0; k < 2; k++) {
			char c = i + k < count ? digits[i + k] : 0;

			v |= (!c ? 15 : c == '*' ? 10 : c == '#' ? 11 : c - '0') << (4 * k);
		}
		g_byte_array_append(t, &v, 1);
	}
	g_byte_array_append(t, tail, sizeof(tail));
	return t;
}

GPtrArray *sms_encode(const char *number, const char *text, guint8 ref, gboolean report)
{
	const char *digits = number + (number[0] == '+');
	gsize count = strlen(digits);
	GByteArray *units;	/* septets, or bytes of UTF-16 */
	GArray *cuts;
	GPtrArray *out;
	gboolean wide = FALSE;
	guint single, many, size;

	if (!count || count > 20 || strspn(digits, "0123456789*#") != count || !g_utf8_validate(text, -1, NULL))
		return NULL;
	for (const char *c = text; *c; c = g_utf8_next_char(c)) {
		guint8 b[2];

		wide |= !encode7(g_utf8_get_char(c), b);
	}
	single = wide ? 140 : 160;
	many = wide ? 134 : 153;
	units = g_byte_array_new();
	cuts = g_array_new(FALSE, FALSE, sizeof(guint));
	g_array_append_val(cuts, units->len);
	for (const char *c = text; *c; c = g_utf8_next_char(c)) {
		guint8 b[4];
		guint n = wide ? encode16(g_utf8_get_char(c), b) : encode7(g_utf8_get_char(c), b);

		if (units->len + n - g_array_index(cuts, guint, cuts->len - 1) > many)
			g_array_append_val(cuts, units->len);
		g_byte_array_append(units, b, n);
	}
	size = units->len;
	if (size <= single)
		g_array_set_size(cuts, 1);
	out = g_ptr_array_new_with_free_func((GDestroyNotify)g_byte_array_unref);
	if (cuts->len > SMS_PARTS) {
		g_ptr_array_unref(out);
		out = NULL;
	}
	for (guint i = 0; out && i < cuts->len; i++) {
		guint from = g_array_index(cuts, guint, i);
		guint to = i + 1 < cuts->len ? g_array_index(cuts, guint, i + 1) : size;
		gboolean part = cuts->len > 1;
		guint8 head[] = { 5, 0, 3, ref, cuts->len, i + 1 };
		GByteArray *t = start(number, report, part, wide);
		guint8 length = to - from + (part ? wide ? 6 : 7 : 0);
		guint bit = 0;

		g_byte_array_append(t, &length, 1);
		if (part)
			g_byte_array_append(t, head, sizeof(head));
		if (wide) {
			g_byte_array_append(t, units->data + from, to - from);
		} else {
			guint base = t->len;

			if (part)
				bit = 1;	/* the header is 48 bits, the text starts at a septet */
			g_byte_array_set_size(t, base + (bit + (to - from) * 7 + 7) / 8);
			memset(t->data + base, 0, t->len - base);
			for (guint k = from; k < to; k++, bit += 7) {
				guint v = units->data[k] << (bit % 8);

				t->data[base + bit / 8] |= v;
				if (v >> 8)
					t->data[base + bit / 8 + 1] |= v >> 8;
			}
		}
		g_ptr_array_add(out, t);
	}
	g_array_unref(cuts);
	g_byte_array_unref(units);
	return out;
}
