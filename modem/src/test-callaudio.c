/* SPDX-License-Identifier: GPL-2.0-or-later */
#include "callaudio.h"

#define S G_TIME_SPAN_SECOND

enum { TABLET = 1, HEADSET = 2 };

static struct profile card[] = {
	{ "off", 0, TRUE },
	{ "HiFi (Headphones, Headset)", 8400, FALSE },
	{ "HiFi (Mic, Speaker)", 8200, TRUE },
	{ "HiFi (Bluetooth)", 8100, FALSE },
	{ "Voice Call (Headphones, Headset)", 4400, FALSE },
	{ "Voice Call (Mic, Speaker)", 4200, TRUE },
	{ "Voice Call (Bluetooth)", 4100, FALSE },
};

static void outputs(void)
{
	gsize n = G_N_ELEMENTS(card);

	g_assert_cmpstr(output_pick(card, n, TRUE, TRUE), ==, "Voice Call (Mic, Speaker)");
	g_assert_cmpstr(output_pick(card, n, FALSE, TRUE), ==, "Voice Call (Bluetooth)");
	/* its Bluetooth profile is available only while it is in use */
	g_assert_null(output_pick(card, n, FALSE, FALSE));
	g_assert_null(output_pick(card, n, TRUE, FALSE));
	card[4].available = TRUE;
	g_assert_cmpstr(output_pick(card, n, FALSE, TRUE), ==, "Voice Call (Headphones, Headset)");
	g_assert_cmpstr(output_pick(card, n, TRUE, FALSE), ==, "Voice Call (Mic, Speaker)");
	card[4].available = FALSE;
	g_assert_null(output_pick(NULL, 0, TRUE, TRUE));
}

static void starts_unmuted(void)
{
	struct mic m = MIC_INIT;

	g_assert_cmpint(mic_seen(&m, 1, TABLET, FALSE, FALSE, 0), ==, MIC_KEEP);
	g_assert_cmpint(mic_seen(&m, 2, TABLET, TRUE, FALSE, 10 * S), ==, MIC_KEEP);
	/* WirePlumber brings back the mute of an earlier call a moment later */
	g_assert_cmpint(mic_seen(&m, 2, TABLET, TRUE, TRUE, 10 * S + S / 5), ==, MIC_UNMUTE);
	g_assert_cmpint(mic_seen(&m, 2, TABLET, TRUE, FALSE, 10 * S + S / 4), ==, MIC_KEEP);
	g_assert_false(m.muted);
}

static void follows_the_sound_menu(void)
{
	struct mic m = MIC_INIT;

	mic_seen(&m, 2, TABLET, TRUE, FALSE, 0);
	g_assert_cmpint(mic_seen(&m, 2, TABLET, TRUE, TRUE, 5 * S), ==, MIC_KEEP);
	g_assert_true(m.muted);
	g_assert_cmpint(mic_seen(&m, 2, TABLET, TRUE, FALSE, 6 * S), ==, MIC_KEEP);
	g_assert_false(m.muted);
}

static void stays_muted_on_another_output(void)
{
	struct mic m = MIC_INIT;

	mic_seen(&m, 2, TABLET, TRUE, FALSE, 0);
	mic_seen(&m, 2, TABLET, TRUE, TRUE, 5 * S);
	g_assert_cmpint(mic_seen(&m, 3, TABLET, TRUE, FALSE, 9 * S), ==, MIC_MUTE);
	g_assert_cmpint(mic_seen(&m, 3, TABLET, TRUE, TRUE, 9 * S + S / 10), ==, MIC_KEEP);
	g_assert_cmpint(mic_seen(&m, 3, TABLET, TRUE, FALSE, 9 * S + S / 5), ==, MIC_MUTE);
	g_assert_true(m.muted);
}

static void ends_with_the_call(void)
{
	struct mic m = MIC_INIT;

	mic_seen(&m, 2, TABLET, TRUE, FALSE, 0);
	mic_seen(&m, 2, TABLET, TRUE, TRUE, 5 * S);
	g_assert_cmpint(mic_seen(&m, 4, TABLET, FALSE, FALSE, 20 * S), ==, MIC_KEEP);
	g_assert_cmpint(mic_seen(&m, 4, TABLET, FALSE, TRUE, 20 * S + S / 5), ==, MIC_UNMUTE);
	g_assert_false(m.muted);
	/* later it is the user's own choice */
	g_assert_cmpint(mic_seen(&m, 4, TABLET, FALSE, TRUE, 40 * S), ==, MIC_KEEP);
}

static void leaves_no_microphone_muted(void)
{
	struct mic m = MIC_INIT;

	/* muted on the tablet, unmuted on the headset */
	mic_seen(&m, 2, TABLET, TRUE, FALSE, 0);
	mic_seen(&m, 2, TABLET, TRUE, TRUE, 5 * S);
	g_assert_cmpint(mic_seen(&m, 3, HEADSET, TRUE, FALSE, 9 * S), ==, MIC_MUTE);
	mic_seen(&m, 3, HEADSET, TRUE, TRUE, 9 * S + S / 10);
	mic_seen(&m, 3, HEADSET, TRUE, FALSE, 15 * S);
	g_assert_false(m.muted);
	g_assert_cmpint(mic_seen(&m, 4, TABLET, FALSE, TRUE, 20 * S), ==, MIC_UNMUTE);
	g_assert_cmpint(mic_seen(&m, 4, TABLET, FALSE, FALSE, 25 * S), ==, MIC_KEEP);
	/* the headset was unmuted in the call: a mute there is the user's own */
	g_assert_cmpint(mic_seen(&m, 5, HEADSET, FALSE, TRUE, 30 * S), ==, MIC_KEEP);
}

static void takes_it_back_much_later(void)
{
	struct mic m = MIC_INIT;

	/* muted on the headset, unmuted on the tablet; the headset is used again later */
	mic_seen(&m, 2, HEADSET, TRUE, FALSE, 0);
	mic_seen(&m, 2, HEADSET, TRUE, TRUE, 5 * S);
	mic_seen(&m, 3, TABLET, TRUE, TRUE, 9 * S);
	mic_seen(&m, 3, TABLET, TRUE, FALSE, 15 * S);
	g_assert_cmpint(mic_seen(&m, 4, TABLET, FALSE, FALSE, 20 * S), ==, MIC_KEEP);
	g_assert_cmpint(mic_seen(&m, 5, HEADSET, FALSE, TRUE, 900 * S), ==, MIC_UNMUTE);
}

static void leaves_the_users_mute(void)
{
	struct mic m = MIC_INIT;

	g_assert_cmpint(mic_seen(&m, 1, TABLET, FALSE, TRUE, 0), ==, MIC_KEEP);
	mic_seen(&m, 2, TABLET, TRUE, FALSE, 5 * S);
	g_assert_cmpint(mic_seen(&m, 3, TABLET, FALSE, TRUE, 9 * S), ==, MIC_KEEP);
}

int main(int argc, char **argv)
{
	g_test_init(&argc, &argv, NULL);
	g_test_add_func("/output/pick", outputs);
	g_test_add_func("/mic/starts-unmuted", starts_unmuted);
	g_test_add_func("/mic/follows-the-sound-menu", follows_the_sound_menu);
	g_test_add_func("/mic/stays-muted-on-another-output", stays_muted_on_another_output);
	g_test_add_func("/mic/ends-with-the-call", ends_with_the_call);
	g_test_add_func("/mic/leaves-no-microphone-muted", leaves_no_microphone_muted);
	g_test_add_func("/mic/takes-it-back-much-later", takes_it_back_much_later);
	g_test_add_func("/mic/leaves-the-users-mute", leaves_the_users_mute);
	return g_test_run();
}
