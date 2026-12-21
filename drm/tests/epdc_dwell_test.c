// SPDX-License-Identifier: GPL-2.0
/*
 * Copyright (C) 2026 Kuersat Akmaz
 *
 * KUnit tests of epdc_dwell: S35 dwell compensation curves, 4x4 dither and 16-bit timestamps.
 */
#include <kunit/test.h>

#include "../epdc_dwell.h"

static void expect_curve_monotonic_and_bounded(struct kunit *test,
					       const struct epdc_dwell_curve *curve, u32 flash)
{
	u32 seconds, prev = 0;

	KUNIT_EXPECT_EQ(test, epdc_dwell_share(curve, 0), 0);
	KUNIT_EXPECT_EQ(test, epdc_dwell_share(curve, 1), 0);
	for (seconds = 0; seconds < 4000; seconds++) {
		u32 share = epdc_dwell_share(curve, seconds);

		KUNIT_EXPECT_GE(test, share, prev);
		KUNIT_EXPECT_LE(test, share + flash, EPDC_DWELL_SHARE_MAX);
		prev = share;
	}
	KUNIT_EXPECT_GE(test, epdc_dwell_share(curve, 900), 16);
	KUNIT_EXPECT_EQ(test, epdc_dwell_share(curve, 100000), prev);
	KUNIT_EXPECT_EQ(test, epdc_dwell_share(curve, 0x7fffffff), prev);
}

static void share_rises_from_zero_with_dwell_and_plateaus_after_curve_end(struct kunit *test)
{
	const struct epdc_dwell_curve *curve_at_27c = epdc_dwell_curve(&epdc_dwell_ed070kh3, 27);

	KUNIT_ASSERT_NOT_NULL(test, curve_at_27c);

	expect_curve_monotonic_and_bounded(test, curve_at_27c, epdc_dwell_ed070kh3.flash);
	KUNIT_EXPECT_EQ(test, epdc_dwell_share(NULL, 900), 0);
}

static void temperature_selects_warmest_curve_not_above_celsius_or_coldest(struct kunit *test)
{
	const struct epdc_dwell *ed070kh3 = &epdc_dwell_ed070kh3;
	const struct epdc_dwell_curve *band_24c = epdc_dwell_curve(ed070kh3, 24);
	const struct epdc_dwell_curve *band_27c = epdc_dwell_curve(ed070kh3, 27);
	int celsius;

	KUNIT_ASSERT_NOT_NULL(test, band_24c);
	KUNIT_ASSERT_NOT_NULL(test, band_27c);
	KUNIT_EXPECT_PTR_NE(test, band_24c, band_27c);

	KUNIT_EXPECT_PTR_EQ(test, epdc_dwell_curve(ed070kh3, 26), band_24c);
	KUNIT_EXPECT_PTR_EQ(test, epdc_dwell_curve(ed070kh3, 29), band_27c);
	for (celsius = -40; celsius < 24; celsius++)
		KUNIT_EXPECT_PTR_EQ(test, epdc_dwell_curve(ed070kh3, celsius), band_24c);
	for (celsius = 30; celsius < 90; celsius++)
		KUNIT_EXPECT_PTR_EQ(test, epdc_dwell_curve(ed070kh3, celsius), band_27c);
}

static void measured_panel_curves_rise_with_dwell_and_drop_when_warmer(struct kunit *test)
{
	const struct epdc_dwell *ed070kh3 = &epdc_dwell_ed070kh3;
	const struct epdc_dwell_curve *band_24c = epdc_dwell_curve(ed070kh3, 24);
	const struct epdc_dwell_curve *band_27c = epdc_dwell_curve(ed070kh3, 27);
	u32 i, seconds;

	for (i = 0; i < ed070kh3->n; i++) {
		if (i > 0)
			KUNIT_EXPECT_GT(test, ed070kh3->curves[i].from_celsius,
					ed070kh3->curves[i - 1].from_celsius);
		expect_curve_monotonic_and_bounded(test, &ed070kh3->curves[i], ed070kh3->flash);
	}

	KUNIT_EXPECT_GT(test, epdc_dwell_share(band_24c, 2700), epdc_dwell_share(band_24c, 900));
	for (seconds = 30; seconds < 2000; seconds += 30)
		KUNIT_EXPECT_LT(test, epdc_dwell_share(band_27c, seconds),
				epdc_dwell_share(band_24c, seconds));
}

static void unmeasured_panel_gets_no_curve(struct kunit *test)
{
	static const struct epdc_dwell empty_panel = { 0 };

	KUNIT_EXPECT_NULL(test, epdc_dwell_curve(NULL, 25));
	KUNIT_EXPECT_NULL(test, epdc_dwell_curve(&empty_panel, 25));
}

static void dither_distributes_exact_share_across_each_4x4_block_and_rows(struct kunit *test)
{
	u32 share, x, y;

	for (share = 0; share <= EPDC_DWELL_SHARE_MAX; share++) {
		u32 base_pulses = share / 16;
		u32 total = 0, boosted_rows = 0;

		for (y = 8; y < 12; y++) {
			u32 row_total = 0;

			for (x = 20; x < 24; x++) {
				u32 pulses = epdc_dwell_pulses(x, y, share);

				KUNIT_EXPECT_GE(test, pulses, base_pulses);
				KUNIT_EXPECT_LE(test, pulses, base_pulses + 1);
				row_total += pulses;
			}
			total += row_total;
			boosted_rows += row_total > 4 * base_pulses;
		}
		KUNIT_EXPECT_EQ(test, total, share);
		if (share % 16 >= 4)
			KUNIT_EXPECT_GE(test, boosted_rows, 2);
		if (share % 16 >= 8)
			KUNIT_EXPECT_EQ(test, boosted_rows, 4);
	}
}

static void larger_share_never_reduces_pulses_for_any_pixel(struct kunit *test)
{
	u32 share, x, y;

	for (share = 1; share <= EPDC_DWELL_SHARE_MAX; share++)
		for (y = 0; y < 4; y++)
			for (x = 0; x < 4; x++)
				KUNIT_EXPECT_GE(test, epdc_dwell_pulses(x, y, share),
						epdc_dwell_pulses(x, y, share - 1));
}

static void stamp_is_never_zero_even_when_low_16_bits_are_zero(struct kunit *test)
{
	u32 time_with_zero_low_bits = 0x12340000;
	u16 stamp;

	stamp = epdc_dwell_stamp(time_with_zero_low_bits);

	KUNIT_EXPECT_NE(test, stamp, 0);
	KUNIT_EXPECT_LE(test, epdc_dwell_age(stamp, time_with_zero_low_bits), 1);
}

static void age_reports_elapsed_seconds_since_stamp(struct kunit *test)
{
	u16 stamp = epdc_dwell_stamp(1000);

	KUNIT_EXPECT_EQ(test, epdc_dwell_age(stamp, 1000), 0);
	KUNIT_EXPECT_EQ(test, epdc_dwell_age(stamp, 1090), 90);
	KUNIT_EXPECT_EQ(test, epdc_dwell_age(stamp, 31000), 30000);
}

static void keeping_old_stamps_periodically_prevents_16bit_wraparound(struct kunit *test)
{
	const struct epdc_dwell_curve *curve_at_27c = epdc_dwell_curve(&epdc_dwell_ed070kh3, 27);
	u16 stamp = epdc_dwell_stamp(1000);
	u32 now;

	KUNIT_EXPECT_EQ(test, epdc_dwell_keep(stamp, 21000), stamp);

	for (now = 31000; now < 401000; now += 15000) {
		stamp = epdc_dwell_keep(stamp, now);

		KUNIT_EXPECT_NE(test, stamp, 0);
		KUNIT_EXPECT_GE(test, epdc_dwell_age(stamp, now), 15000);
		KUNIT_EXPECT_GE(test, epdc_dwell_share(curve_at_27c, epdc_dwell_age(stamp, now)),
				16);
	}
}

static struct kunit_case epdc_dwell_cases[] = {
	KUNIT_CASE(share_rises_from_zero_with_dwell_and_plateaus_after_curve_end),
	KUNIT_CASE(temperature_selects_warmest_curve_not_above_celsius_or_coldest),
	KUNIT_CASE(measured_panel_curves_rise_with_dwell_and_drop_when_warmer),
	KUNIT_CASE(unmeasured_panel_gets_no_curve),
	KUNIT_CASE(dither_distributes_exact_share_across_each_4x4_block_and_rows),
	KUNIT_CASE(larger_share_never_reduces_pulses_for_any_pixel),
	KUNIT_CASE(stamp_is_never_zero_even_when_low_16_bits_are_zero),
	KUNIT_CASE(age_reports_elapsed_seconds_since_stamp),
	KUNIT_CASE(keeping_old_stamps_periodically_prevents_16bit_wraparound),
	{}
};

static struct kunit_suite epdc_dwell_suite = {
	.name = "libra-epdc-dwell",
	.test_cases = epdc_dwell_cases,
};

kunit_test_suite(epdc_dwell_suite);

MODULE_DESCRIPTION("KUnit tests of the libra-epdc dwell compensation");
MODULE_LICENSE("GPL");
MODULE_IMPORT_NS("EXPORTED_FOR_KUNIT_TESTING");
