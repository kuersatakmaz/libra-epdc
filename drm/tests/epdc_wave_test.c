// SPDX-License-Identifier: GPL-2.0
/*
 * Copyright (C) 2026 Kuersat Akmaz
 *
 * KUnit tests of epdc_wave with synthetic in-memory waveform files (no device data).
 */
#include <kunit/test.h>
#include <linux/errno.h>
#include <linux/sizes.h>
#include <linux/string.h>

#include "../epdc_wave.h"

#define WAVE_BUF_SIZE	SZ_64K

struct wave_spec {
	u32 modes;
	u32 ranges;
	u8 bounds[EPDC_WAVE_MAX_RANGES + 1];
	u32 base_frames;	/* mode m has base_frames + m frames */
	const char *name;
	u16 vcom_mode0_range1;	/* raw sign-magnitude VCD entry */
};

struct wave_file {
	u8 *bytes;
	size_t size;
	size_t data_offset;
	u64 avc_offset;
};

static void put_le64(u8 *p, u64 v)
{
	int i;

	for (i = 0; i < 8; i++, v >>= 8)
		p[i] = (u8)v;
}

static struct wave_spec default_wave_spec(void)
{
	return (struct wave_spec){
		.modes = 4,
		.ranges = 2,
		.bounds = { 0, 20, 40 },
		.base_frames = 4,
		.name = "TEST_ED070KH3",
		.vcom_mode0_range1 = 0,
	};
}

static struct wave_file build_wave_file(struct kunit *test, struct wave_spec spec)
{
	u8 *f = kunit_kzalloc(test, WAVE_BUF_SIZE, GFP_KERNEL);
	size_t data_offset = EPDC_WAVE_HEADER + spec.ranges + 1;
	size_t o = 8 * spec.modes + 4 * 8, avc, acd, xwi, tt;
	u8 *wv, *x, chk;
	u32 m, t, k, i;

	KUNIT_ASSERT_NOT_NULL(test, f);
	f[EPDC_WAVE_OFF_VERSION] = EPDC_WAVE_LIBRA2;
	f[EPDC_WAVE_OFF_LUTS] = 0x4;
	f[EPDC_WAVE_OFF_MC] = spec.modes - 1;
	f[EPDC_WAVE_OFF_TRC] = spec.ranges - 1;
	f[EPDC_WAVE_OFF_AWV] = 3;
	f[EPDC_WAVE_OFF_XWIA] = 1;
	memcpy(f + EPDC_WAVE_HEADER, spec.bounds, spec.ranges + 1);

	wv = f + data_offset;
	for (m = 0; m < spec.modes; m++) {
		put_le64(wv + 8 * m, o);
		tt = o;
		o += 8 * spec.ranges;
		for (t = 0; t < spec.ranges; t++) {
			put_le64(wv + tt + 8 * t, o);
			put_le64(wv + o, spec.base_frames + m);
			o += 8 + (size_t)(spec.base_frames + m) * EPDC_WAVE_FRAME;
		}
	}

	avc = o;
	acd = avc + EPDC_WAVE_VCD_ENTRY * spec.modes * spec.ranges;
	xwi = acd + 16;
	put_le64(wv + 8 * spec.modes, avc);
	put_le64(wv + 8 * spec.modes + 8, acd);
	put_le64(wv + 8 * spec.modes + 16, 1);
	put_le64(wv + 8 * spec.modes + 24, xwi);

	for (k = 0; k < spec.modes * spec.ranges; k++) {
		u8 *v = wv + avc + EPDC_WAVE_VCD_ENTRY * k;

		if (k == 1) {
			v[EPDC_WAVE_VCD_V5] = spec.vcom_mode0_range1 & 0xff;
			v[EPDC_WAVE_VCD_V5 + 1] = spec.vcom_mode0_range1 >> 8;
		}
		for (chk = 0, i = 0; i < EPDC_WAVE_VCD_ENTRY - 1; i++)
			chk += v[i];
		v[EPDC_WAVE_VCD_ENTRY - 1] = chk;
	}

	x = wv + xwi;
	x[0] = strlen(spec.name);
	memcpy(x + 1, spec.name, x[0]);
	for (chk = 0, i = 0; i <= x[0]; i++)
		chk += x[i];
	x[x[0] + 1] = chk;

	return (struct wave_file){
		.bytes = f,
		.size = data_offset + xwi + x[0] + 2,
		.data_offset = data_offset,
		.avc_offset = avc,
	};
}

static void parse_reads_header_waveform_bounds_and_frame_counts(struct kunit *test)
{
	struct wave_spec spec = default_wave_spec();
	struct wave_file wf;
	struct epdc_wave_info wi;
	const u8 *wv;

	spec.modes = 4;
	spec.ranges = 2;
	spec.base_frames = 4;
	wf = build_wave_file(test, spec);

	KUNIT_ASSERT_EQ(test, epdc_wave_parse(wf.bytes, wf.size, &wi), 0);
	wv = wf.bytes + wi.data;

	KUNIT_EXPECT_EQ(test, wi.nm, 4);
	KUNIT_EXPECT_EQ(test, wi.nt, 2);
	KUNIT_EXPECT_EQ(test, wi.awv, 3);
	KUNIT_EXPECT_EQ(test, wi.version, EPDC_WAVE_LIBRA2);
	KUNIT_EXPECT_EQ(test, wi.size, wf.avc_offset);
	KUNIT_EXPECT_EQ(test, epdc_wave_frames(wv, &wi, EPDC_WAVE_GC16, 1), 6);
	KUNIT_EXPECT_EQ(test, epdc_wave_frames(wv, &wi, 4, 0), 0);
	KUNIT_EXPECT_EQ(test, epdc_wave_at(wv, &wi, 0, 2), 0);
}

static void extra_waveform_name_is_extracted_when_buffer_fits_and_checksum_holds(struct kunit *test)
{
	struct wave_spec spec = default_wave_spec();
	struct wave_file wf;
	struct epdc_wave_info wi;
	char name[64];
	int len;

	spec.name = "TEST_ED070KH3";
	wf = build_wave_file(test, spec);
	KUNIT_ASSERT_EQ(test, epdc_wave_parse(wf.bytes, wf.size, &wi), 0);

	len = epdc_wave_name(wf.bytes + wi.data, wf.size - wi.data, &wi, name, sizeof(name) - 1);

	KUNIT_EXPECT_EQ(test, len, 13);
	KUNIT_EXPECT_STREQ(test, name, "TEST_ED070KH3");
}

static void extra_waveform_name_fails_when_buffer_too_small_or_checksum_corrupt(struct kunit *test)
{
	struct wave_spec spec = default_wave_spec();
	struct wave_file wf;
	struct epdc_wave_info wi;
	char name[64];
	const u32 too_small_len = 5;

	spec.name = "TEST_ED070KH3";
	wf = build_wave_file(test, spec);
	KUNIT_ASSERT_EQ(test, epdc_wave_parse(wf.bytes, wf.size, &wi), 0);

	KUNIT_EXPECT_EQ(test, epdc_wave_name(wf.bytes + wi.data, wf.size - wi.data, &wi, name,
					     too_small_len), -1);

	wf.bytes[wf.size - 1] ^= 1;
	KUNIT_EXPECT_EQ(test, epdc_wave_name(wf.bytes + wi.data, wf.size - wi.data, &wi, name,
					     sizeof(name) - 1), -1);
}

static void vcom_offset_decodes_negative_and_positive_sign_magnitude_values(struct kunit *test)
{
	struct wave_spec neg_spec = default_wave_spec();
	struct wave_spec pos_spec = default_wave_spec();
	struct wave_file neg_file, pos_file;
	struct epdc_wave_info wi;
	const u8 *vcd;

	neg_spec.vcom_mode0_range1 = EPDC_WAVE_VCD_SIGN | 5;
	neg_file = build_wave_file(test, neg_spec);
	KUNIT_ASSERT_EQ(test, epdc_wave_parse(neg_file.bytes, neg_file.size, &wi), 0);
	vcd = neg_file.bytes + wi.data + wi.vcd;

	KUNIT_EXPECT_EQ(test, epdc_wave_vcom_offset(vcd, wi.vcd_end - wi.vcd, wi.nt, 0, 1), -5);
	KUNIT_EXPECT_EQ(test, epdc_wave_vcom_offset(vcd, wi.vcd_end - wi.vcd, wi.nt, 0, 0), 0);

	pos_spec.vcom_mode0_range1 = 7;
	pos_file = build_wave_file(test, pos_spec);
	KUNIT_ASSERT_EQ(test, epdc_wave_parse(pos_file.bytes, pos_file.size, &wi), 0);
	vcd = pos_file.bytes + wi.data + wi.vcd;

	KUNIT_EXPECT_EQ(test, epdc_wave_vcom_offset(vcd, wi.vcd_end - wi.vcd, wi.nt, 0, 1), 7);
}

static void vcom_offset_returns_zero_when_missing_or_checksum_corrupt(struct kunit *test)
{
	struct wave_spec spec = default_wave_spec();
	struct wave_file wf;
	struct epdc_wave_info wi;
	u8 *vcd;

	spec.vcom_mode0_range1 = 7;
	wf = build_wave_file(test, spec);
	KUNIT_ASSERT_EQ(test, epdc_wave_parse(wf.bytes, wf.size, &wi), 0);
	vcd = wf.bytes + wi.data + wi.vcd;

	KUNIT_EXPECT_EQ(test, epdc_wave_vcom_offset(NULL, 0, wi.nt, 0, 1), 0);

	vcd[EPDC_WAVE_VCD_ENTRY + 3] ^= 1;
	KUNIT_EXPECT_EQ(test, epdc_wave_vcom_offset(vcd, wi.vcd_end - wi.vcd, wi.nt, 0, 1), 0);
}

static void temperature_range_matches_bounds_and_clamps_outside_them(struct kunit *test)
{
	static const struct {
		int celsius;
		u32 expected_range;
	} cases[] = {
		{ -5, 0 }, { 0, 0 }, { 19, 0 }, { 20, 1 }, { 45, 1 },
	};
	struct wave_spec spec = default_wave_spec();
	struct wave_file wf;
	struct epdc_wave_info wi;
	u32 i;

	spec.ranges = 2;
	spec.bounds[0] = 0;
	spec.bounds[1] = 20;
	spec.bounds[2] = 40;
	wf = build_wave_file(test, spec);
	KUNIT_ASSERT_EQ(test, epdc_wave_parse(wf.bytes, wf.size, &wi), 0);

	for (i = 0; i < ARRAY_SIZE(cases); i++)
		KUNIT_EXPECT_EQ_MSG(test, epdc_wave_range(&wi, cases[i].celsius),
				    cases[i].expected_range, "at %d C", cases[i].celsius);
}

static void parse_rejects_unknown_mode_version(struct kunit *test)
{
	struct wave_file wf = build_wave_file(test, default_wave_spec());
	struct epdc_wave_info wi;

	wf.bytes[EPDC_WAVE_OFF_VERSION] = 0x31;

	KUNIT_EXPECT_EQ(test, epdc_wave_parse(wf.bytes, wf.size, &wi), -EPROTONOSUPPORT);
}

static void parse_rejects_truncated_file(struct kunit *test)
{
	struct wave_file wf = build_wave_file(test, default_wave_spec());
	struct epdc_wave_info wi;
	const size_t shorter_than_header = 40;
	const size_t shorter_than_mode_table = wf.data_offset + 30;

	KUNIT_EXPECT_EQ(test, epdc_wave_parse(wf.bytes, shorter_than_header, &wi), -EINVAL);
	KUNIT_EXPECT_NE(test, epdc_wave_parse(wf.bytes, shorter_than_mode_table, &wi), 0);
}

static void parse_rejects_mode_table_offset_outside_file(struct kunit *test)
{
	struct wave_file wf = build_wave_file(test, default_wave_spec());
	struct epdc_wave_info wi;
	u8 *mode1_offset_slot = wf.bytes + wf.data_offset + 8;

	put_le64(mode1_offset_slot, SZ_1M);

	KUNIT_EXPECT_EQ(test, epdc_wave_parse(wf.bytes, wf.size, &wi), -ERANGE);
}

static void parse_rejects_file_missing_gl16_mode(struct kunit *test)
{
	struct wave_file wf = build_wave_file(test, default_wave_spec());
	struct epdc_wave_info wi;

	wf.bytes[EPDC_WAVE_OFF_MC] = EPDC_WAVE_GL16 - 1;

	KUNIT_EXPECT_EQ(test, epdc_wave_parse(wf.bytes, wf.size, &wi), -ENODATA);
}

static void parse_rejects_more_temperature_ranges_than_supported(struct kunit *test)
{
	struct wave_file wf = build_wave_file(test, default_wave_spec());
	struct epdc_wave_info wi;

	wf.bytes[EPDC_WAVE_OFF_TRC] = EPDC_WAVE_MAX_RANGES;

	KUNIT_EXPECT_EQ(test, epdc_wave_parse(wf.bytes, wf.size, &wi), -ERANGE);
}

static struct kunit_case epdc_wave_cases[] = {
	KUNIT_CASE(parse_reads_header_waveform_bounds_and_frame_counts),
	KUNIT_CASE(extra_waveform_name_is_extracted_when_buffer_fits_and_checksum_holds),
	KUNIT_CASE(extra_waveform_name_fails_when_buffer_too_small_or_checksum_corrupt),
	KUNIT_CASE(vcom_offset_decodes_negative_and_positive_sign_magnitude_values),
	KUNIT_CASE(vcom_offset_returns_zero_when_missing_or_checksum_corrupt),
	KUNIT_CASE(temperature_range_matches_bounds_and_clamps_outside_them),
	KUNIT_CASE(parse_rejects_unknown_mode_version),
	KUNIT_CASE(parse_rejects_truncated_file),
	KUNIT_CASE(parse_rejects_mode_table_offset_outside_file),
	KUNIT_CASE(parse_rejects_file_missing_gl16_mode),
	KUNIT_CASE(parse_rejects_more_temperature_ranges_than_supported),
	{}
};

static struct kunit_suite epdc_wave_suite = {
	.name = "libra-epdc-wave",
	.test_cases = epdc_wave_cases,
};

kunit_test_suite(epdc_wave_suite);

MODULE_DESCRIPTION("KUnit tests of the libra-epdc waveform file");
MODULE_LICENSE("GPL");
MODULE_IMPORT_NS("EXPORTED_FOR_KUNIT_TESTING");
