/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Text messages as the network carries them (3GPP TS 23.040, 23.038). */
#pragma once
#include <glib.h>

#define SMS_PARTS 255

struct sms_part {
	gboolean report;	/* a delivery report, not a message */
	char *number;
	gint64 time;		/* s since 1970, UTC */
	int zone;		/* minutes east of UTC */
	char *text;		/* one of text and data is set */
	GByteArray *data;	/* 8 bit content, such as an MMS notification */
	guint ref, part, parts;	/* of a long message; parts is 1 for a short one */
	guint8 reference;	/* report: of the message it is about */
	guint8 status;		/* report: TP-Status */
};

/* pdu: with the SMSC in front, as the modem delivers it. NULL: not readable */
struct sms_part *sms_decode(const guint8 *pdu, gsize size);
void sms_part_free(struct sms_part *p);

/* The TPDUs of a message (GByteArray), without SMSC. NULL: cannot be sent */
GPtrArray *sms_encode(const char *number, const char *text, guint8 ref, gboolean report);
