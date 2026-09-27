// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: the date suite: the calendar fields against a day count made apart from the library's, round trips, the day
// arithmetic and the validity rule at a fixed clock, the XMP text into the caller's slice, the readers by hand, and the
// fields and readers' answers on the golden corpora of intervals, forms, random dates, junk and the seconds at every
// rounding boundary against golden/text_date.digest.

#include "text_tests.h"

#include <math.h>
#include <stdio.h>
#include <string.h>

/* What a date holds before a reader that fails writes nothing: no date's intervals, so a write is seen. */
static const uint64_t date_untouched = UINT64_C(0x5EED5EED5EED5EED);
static const uint64_t date_windows_limit = UINT64_C(1) << 63;

/* The clock the validity tests read: 2026-12-14 18:21:45 UTC. */
static int64_t date_fixed_now(void)
{
	const txt_day now = {2026, 12, 14, 18, 21, 45};
	return (int64_t)txt_date_from_day(now).intervals;
}

static uint64_t date_last_valid_second(void)
{
	const txt_day last = {30827, 12, 31, 23, 59, 59};
	return txt_date_from_day(last).intervals;
}

/* The same xorshift on every run, so a failure is the same failure each time. */
static uint64_t date_next(uint64_t* state)
{
	*state ^= *state << 13;
	*state ^= *state >> 7;
	*state ^= *state << 17;
	return *state;
}

static const uint64_t date_seed = UINT64_C(0x9E3779B97F4A7C15);

/* Intervals at the edges: the first day's, each epoch's, the last valid second's, 1800's and 1601's, 2^63's and 2^32's,
   and a little either side of each. */
typedef struct date_edges
{
	uint64_t v[48];
	size_t count;
} date_edges;

static void date_edges_add(date_edges* e, const uint64_t v)
{
	if (e->count < sizeof e->v / sizeof e->v[0])
	{
		e->v[e->count++] = v;
	}
}

static date_edges date_interval_edges(void)
{
	static const uint64_t firsts[] = {0, 1, 9999999, 10000000, 10000001, 863999999999, 864000000000};
	static const uint64_t steps[] = {0, 1, 9999999, 10000000};
	const uint64_t bases[] = {TXT_DATE_OFFSET_1970,
	                          TXT_DATE_OFFSET_2000,
	                          date_last_valid_second(),
	                          date_last_valid_second() + TXT_DATE_INTERVALS_PER_SECOND,
	                          txt_date_from_day((txt_day){1800, 1, 1, 0, 0, 0}).intervals,
	                          txt_date_from_day((txt_day){1601, 1, 1, 0, 0, 0}).intervals};
	date_edges e;
	e.count = 0;
	for (size_t i = 0; i < sizeof firsts / sizeof firsts[0]; ++i)
	{
		date_edges_add(&e, firsts[i]);
	}
	for (size_t i = 0; i < sizeof bases / sizeof bases[0]; ++i)
	{
		for (size_t k = 0; k < sizeof steps / sizeof steps[0]; ++k)
		{
			date_edges_add(&e, bases[i] + steps[k]);
		}
		if (bases[i] >= 1)
		{
			date_edges_add(&e, bases[i] - 1);
		}
	}
	date_edges_add(&e, UINT64_MAX);
	date_edges_add(&e, date_windows_limit);
	date_edges_add(&e, date_windows_limit - 1);
	date_edges_add(&e, date_windows_limit + 1);
	date_edges_add(&e, UINT64_C(1) << 32);
	return e;
}

/* Days from 1601-01-01 to a valid civil date, counted year by year and month by month: a count made apart from the
   library's era arithmetic. */
static int64_t date_days_since_1601(const int64_t y, const int64_t m, const int64_t d)
{
	static const int64_t before_month[12] = {0, 31, 59, 90, 120, 151, 181, 212, 243, 273, 304, 334};
	const int64_t leaps_before = ((y - 1) / 4 - (y - 1) / 100 + (y - 1) / 400) - (1600 / 4 - 1600 / 100 + 1600 / 400);
	const bool leap = (y % 4 == 0 && y % 100 != 0) || y % 400 == 0;
	return 365 * (y - 1601) + leaps_before + before_month[m - 1] + (m > 2 && leap ? 1 : 0) + d - 1;
}

/* The intervals the fields name, by the rule the header states: a month or day of 0 read as 1, and zero for fields that
   name no date, whatever their size or sign. */
static uint64_t date_expected_from_day(const txt_day day)
{
	static const int64_t days_in_month[12] = {31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
	const int64_t y = day.year;
	const int64_t m = day.month == 0 ? 1 : day.month;
	const int64_t d = day.day == 0 ? 1 : day.day;
	const int64_t h = day.hour;
	const int64_t mi = day.minute;
	const int64_t s = day.second;
	if (y < 1601 || y > 30827 || m < 1 || m > 12 || d < 1 || h < 0 || h > 23 || mi < 0 || mi > 59 || s < 0 || s > 59)
	{
		return 0;
	}
	const bool leap = (y % 4 == 0 && y % 100 != 0) || y % 400 == 0;
	if (d > days_in_month[m - 1] + (m == 2 && leap ? 1 : 0))
	{
		return 0;
	}
	const int64_t seconds = date_days_since_1601(y, m, d) * 86400 + h * 3600 + mi * 60 + s;
	return (uint64_t)seconds * TXT_DATE_INTERVALS_PER_SECOND;
}

static void the_calendar_fields_name_the_epochs(dd_test* t)
{
	const txt_day first = txt_date_to_day((txt_date){0});
	DD_EXPECT(t, first.year == 1601 && first.month == 1 && first.day == 1 && first.hour == 0);
	const txt_day unix_epoch = txt_date_to_day((txt_date){TXT_DATE_OFFSET_1970});
	DD_EXPECT(t, unix_epoch.year == 1970 && unix_epoch.month == 1 && unix_epoch.day == 1 && unix_epoch.second == 0);
	const txt_day y2k = txt_date_to_day((txt_date){TXT_DATE_OFFSET_2000 + 9999999});
	DD_EXPECT(t, y2k.year == 2000 && y2k.month == 1 && y2k.day == 1 && y2k.second == 0);
	const txt_day last = txt_date_to_day((txt_date){date_last_valid_second()});
	DD_EXPECT(t, last.year == 30827 && last.month == 12 && last.day == 31 && last.hour == 23 && last.minute == 59 &&
	                 last.second == 59);
	DD_EXPECT(t, txt_day_is_empty(txt_date_to_day((txt_date){date_windows_limit})));
	DD_EXPECT(t, txt_day_is_empty(txt_date_to_day((txt_date){date_windows_limit + 1})));
	DD_EXPECT(t, txt_day_is_empty(txt_date_to_day((txt_date){UINT64_MAX})));
	DD_EXPECT(t, !txt_day_is_empty(txt_date_to_day((txt_date){date_windows_limit - 1})));
	DD_EXPECT_EQ_U64(t, TXT_DATE_OFFSET_1970, txt_date_from_day((txt_day){1970, 1, 1, 0, 0, 0}).intervals);
	DD_EXPECT_EQ_U64(t, TXT_DATE_OFFSET_2000, txt_date_from_day((txt_day){2000, 1, 1, 0, 0, 0}).intervals);
}

/* The calendar's edges: years at each end of the range and past it, fields at and past their limits, and the fields a
   16-bit truncation would fold back into range. */
static void from_day_follows_its_rule_at_every_edge(dd_test* t)
{
	static const int32_t years[] = {-1,   0,    1,     1600,  1601,  1602,  1700,  1900,  2000, 2004,
	                                2024, 2100, 30826, 30827, 30828, 65535, 65536, 67636, 65537};
	static const int32_t months[] = {-65535, -1, 0, 1, 2, 4, 12, 13, 65537};
	static const int32_t days[] = {-1, 0, 1, 28, 29, 30, 31, 32, 65537};
	static const int32_t hours[] = {-1, 0, 23, 24, 65539};
	static const int32_t minutes[] = {0, 59, 60};
	static const int32_t seconds[] = {0, 59, 60, 65536, INT32_MIN, INT32_MAX};
	txt_diff diff = {0, {0}};
	for (size_t a = 0; a < sizeof years / sizeof years[0]; ++a)
	{
		for (size_t b = 0; b < sizeof months / sizeof months[0]; ++b)
		{
			for (size_t c = 0; c < sizeof days / sizeof days[0]; ++c)
			{
				for (size_t d = 0; d < sizeof hours / sizeof hours[0]; ++d)
				{
					for (size_t e = 0; e < sizeof minutes / sizeof minutes[0]; ++e)
					{
						for (size_t f = 0; f < sizeof seconds / sizeof seconds[0]; ++f)
						{
							const txt_day day = {years[a], months[b], days[c], hours[d], minutes[e], seconds[f]};
							const uint64_t expected = date_expected_from_day(day);
							const uint64_t actual = txt_date_from_day(day).intervals;
							if (expected != actual)
							{
								char what[160];
								(void)snprintf(what, sizeof what,
								               "%" PRId32 "-%" PRId32 "-%" PRId32 " %" PRId32 ":%" PRId32 ":%" PRId32
								               ": %" PRIu64 ", expected %" PRIu64,
								               day.year, day.month, day.day, day.hour, day.minute, day.second, actual,
								               expected);
								txt_diff_note(&diff, what);
							}
						}
					}
				}
			}
		}
	}
	txt_diff_none(t, &diff);
}

static void days_round_trip_to_the_whole_second(dd_test* t)
{
	uint64_t state = date_seed;
	txt_diff diff = {0, {0}};
	const uint64_t range = date_last_valid_second() + TXT_DATE_INTERVALS_PER_SECOND;
	for (size_t i = 0; i < 4000; ++i)
	{
		const uint64_t v = date_next(&state) % range;
		const uint64_t whole = v - v % TXT_DATE_INTERVALS_PER_SECOND;
		const uint64_t back = txt_date_from_day(txt_date_to_day((txt_date){v})).intervals;
		if (back != whole)
		{
			char what[96];
			(void)snprintf(what, sizeof what, "%" PRIu64 " comes back as %" PRIu64, v, back);
			txt_diff_note(&diff, what);
		}
	}
	txt_diff_none(t, &diff);
}

/* Whether each piece of the day arithmetic of v follows its rule, the next values of state giving the other date and
   the day count. */
static bool date_arithmetic_holds(const uint64_t v, uint64_t* state)
{
	static const int32_t offsets[] = {0, 1, -1, 2, -2, 1000, -1000, 65536, INT32_MAX, INT32_MIN, INT32_MAX - 1};
	const txt_date d = {v};
	const uint64_t days = v / TXT_DATE_INTERVALS_PER_DAY;
	bool ok = txt_date_to_days(d) == (uint32_t)days && txt_date_to_seconds(d) == v / TXT_DATE_INTERVALS_PER_SECOND &&
	          txt_date_to_int64(d) == v &&
	          txt_date_previous_day(d).intervals == (days == 0 ? 0 : (days - 1) * TXT_DATE_INTERVALS_PER_DAY);
	const txt_date other = {v + (date_next(state) % 3) * TXT_DATE_INTERVALS_PER_DAY};
	ok = ok &&
	     txt_date_matches(d, other) == ((uint32_t)days == (uint32_t)(other.intervals / TXT_DATE_INTERVALS_PER_DAY));
	for (size_t k = 0; k < sizeof offsets / sizeof offsets[0]; ++k)
	{
		const uint32_t moved = (uint32_t)days + (uint32_t)offsets[k];
		ok = ok && txt_date_add_day(d, offsets[k]).intervals == (uint64_t)moved * TXT_DATE_INTERVALS_PER_DAY;
	}
	const uint32_t from = (uint32_t)date_next(state);
	return ok && txt_date_from_days(from).intervals == (uint64_t)from * TXT_DATE_INTERVALS_PER_DAY;
}

static void the_day_arithmetic_follows_its_rules(dd_test* t)
{
	const date_edges edges = date_interval_edges();
	uint64_t state = date_seed;
	txt_diff diff = {0, {0}};
	for (size_t i = 0; i < edges.count + 1500; ++i)
	{
		const uint64_t v = i < edges.count ? edges.v[i] : date_next(&state);
		if (!date_arithmetic_holds(v, &state))
		{
			char what[64];
			(void)snprintf(what, sizeof what, "the arithmetic of %" PRIu64, v);
			txt_diff_note(&diff, what);
		}
	}
	DD_EXPECT_EQ_U64(t, 0, txt_date_previous_day((txt_date){TXT_DATE_INTERVALS_PER_DAY - 1}).intervals);
	DD_EXPECT_EQ_U64(t, 0, txt_date_add_day((txt_date){TXT_DATE_INTERVALS_PER_DAY}, -1).intervals);
	txt_diff_none(t, &diff);
}

static void validity_follows_its_rule_at_a_fixed_clock(dd_test* t)
{
	static const int32_t around[] = {-3000, -1000, -2, -1, 0, 1, 2, 3, 100000};
	const uint32_t min = txt_date_to_days(txt_date_from_day((txt_day){1800, 1, 1, 0, 0, 0}));
	const uint32_t null_unix = txt_date_to_days(txt_date_from_day((txt_day){1970, 1, 1, 0, 0, 0}));
	const uint32_t null_mac = txt_date_to_days(txt_date_from_day((txt_day){1904, 1, 1, 0, 0, 0}));
	const txt_date fixed = {(uint64_t)date_fixed_now()};
	const int64_t nows[] = {0,
	                        1,
	                        -1,
	                        date_fixed_now(),
	                        date_fixed_now() - INT64_C(864000000000),
	                        date_fixed_now() + INT64_C(864000000000),
	                        (int64_t)txt_date_from_day((txt_day){1800, 1, 1, 0, 0, 0}).intervals,
	                        (int64_t)txt_date_from_day((txt_day){1904, 1, 1, 0, 0, 0}).intervals,
	                        INT64_MAX,
	                        INT64_MIN};
	const date_edges edges = date_interval_edges();
	const size_t count = edges.count + sizeof around / sizeof around[0] + 2000;
	txt_diff diff = {0, {0}};
	for (size_t n = 0; n < sizeof nows / sizeof nows[0]; ++n)
	{
		const uint32_t max = txt_date_to_days((txt_date){(uint64_t)nows[n]}) + 1u;
		uint64_t state = date_seed;
		for (size_t i = 0; i < count; ++i)
		{
			const size_t k = i - edges.count;
			const uint64_t v = i < edges.count                        ? edges.v[i]
			                   : k < sizeof around / sizeof around[0] ? txt_date_add_day(fixed, around[k]).intervals
			                                                          : date_next(&state);
			const uint32_t days = txt_date_to_days((txt_date){v});
			const bool expected = v != 0 && days >= min && days <= max && days != null_unix && days != null_mac;
			if (txt_date_is_valid((txt_date){v}, nows[n]) != expected)
			{
				char what[96];
				(void)snprintf(what, sizeof what, "%" PRIu64 " at %" PRId64, v, nows[n]);
				txt_diff_note(&diff, what);
			}
		}
	}
	txt_diff_none(t, &diff);
}

static void a_local_date_a_day_past_utc_today_is_valid(dd_test* t)
{
	const int64_t now = date_fixed_now();
	const txt_date today = txt_date_from_day((txt_day){2026, 12, 14, 18, 21, 45});
	DD_EXPECT(t, txt_date_is_valid(today, now));
	DD_EXPECT(t, txt_date_is_valid(txt_date_add_day(today, 1), now));
	DD_EXPECT(t, !txt_date_is_valid(txt_date_add_day(today, 2), now));
	DD_EXPECT(t, !txt_date_is_valid((txt_date){TXT_DATE_OFFSET_1970}, now));
	DD_EXPECT(t, !txt_date_is_valid((txt_date){0}, now));
}

static void date_expect_xmp(dd_test* t, const uint64_t intervals, const char* expected)
{
	uint8_t out[TXT_DATE_XMP_MAX];
	size_t len = 0;
	if (DD_EXPECT_OK(t, txt_date_to_xmp((txt_date){intervals}, dd_slice_u8_make(out, sizeof out), &len)))
	{
		DD_EXPECT_STR(t, expected, dd_string_make(out, len));
	}
}

static void the_xmp_text_is_written_into_the_slice(dd_test* t)
{
	date_expect_xmp(t, 0, "1601-01-01T00:00:00");
	date_expect_xmp(t, TXT_DATE_OFFSET_1970, "1970-01-01T00:00:00");
	date_expect_xmp(t, txt_date_from_day((txt_day){2006, 1, 14, 15, 51, 31}).intervals + 1234, "2006-01-14T15:51:31");
	date_expect_xmp(t, date_last_valid_second(), "30827-12-31T23:59:59");
	date_expect_xmp(t, date_windows_limit, "0000-00-00T00:00:00");
	date_expect_xmp(t, UINT64_MAX, "0000-00-00T00:00:00");

	uint8_t small[8] = {0};
	size_t len = 0;
	DD_EXPECT_STATUS(t, DD_TOO_SMALL, txt_date_to_xmp((txt_date){0}, dd_slice_u8_make(small, sizeof small), &len));
	DD_EXPECT_EQ_U64(t, 19, len);
	DD_EXPECT_EQ_U64(t, 0, small[0]);
	DD_EXPECT_STATUS(t, DD_TOO_SMALL, txt_date_to_xmp((txt_date){0}, dd_slice_u8_make(NULL, 0), &len));
	DD_EXPECT_EQ_U64(t, 19, len);
}

/* The XMP text of a date with a four-digit year reads back, through the XML reader, as its whole second. */
static void the_xmp_text_reads_back(dd_test* t)
{
	const date_edges edges = date_interval_edges();
	const uint64_t last_four_digit = txt_date_from_day((txt_day){9999, 12, 31, 23, 59, 59}).intervals;
	uint64_t state = date_seed;
	txt_diff diff = {0, {0}};
	for (size_t i = 0; i < edges.count + 3000; ++i)
	{
		const uint64_t v = i < edges.count ? edges.v[i] : date_next(&state) % (last_four_digit + 1);
		if (v > last_four_digit)
		{
			continue;
		}
		uint8_t out[TXT_DATE_XMP_MAX];
		size_t len = 0;
		txt_date back = {date_untouched};
		int32_t zone = 0;
		const bool ok = txt_date_to_xmp((txt_date){v}, dd_slice_u8_make(out, sizeof out), &len) == DD_OK &&
		                txt_date_parse_xml(&back, &zone, dd_string_make(out, len), txt_words_english());
		if ((v >= TXT_DATE_INTERVALS_PER_SECOND && !ok) ||
		    (ok && back.intervals != v - v % TXT_DATE_INTERVALS_PER_SECOND))
		{
			char what[96];
			(void)snprintf(what, sizeof what, "%" PRIu64 " reads back as %" PRIu64, v, back.intervals);
			txt_diff_note(&diff, what);
		}
	}
	txt_diff_none(t, &diff);
}

typedef struct date_read
{
	bool ok;
	uint64_t value;
} date_read;

static date_read date_parse(const char* text)
{
	txt_date d = {date_untouched};
	const bool ok = txt_date_parse(&d, dd_string_cstr(text), txt_words_english());
	const date_read r = {ok, d.intervals};
	return r;
}

static date_read date_exif(const char* text)
{
	txt_date d = {date_untouched};
	const bool ok = txt_date_parse_exif(&d, dd_string_cstr(text), txt_words_english());
	const date_read r = {ok, d.intervals};
	return r;
}

static txt_day date_parsed_day(const char* text)
{
	const date_read r = date_parse(text);
	return r.ok ? txt_date_to_day((txt_date){r.value}) : (txt_day){0, 0, 0, 0, 0, 0};
}

static void iso_exif_and_xml_dates_read(dd_test* t)
{
	DD_EXPECT_EQ_I64(t, 2006, date_parsed_day("2006-01-14 15:51:31").year);
	DD_EXPECT_EQ_I64(t, 31, date_parsed_day("2006-01-14 15:51:31").second);
	DD_EXPECT_EQ_I64(t, 2006, date_parsed_day("2006:01:14 15:51:31").year);
	DD_EXPECT_EQ_I64(t, 13, date_parsed_day("2011-10-03T02:59:13.000000Z").second);
	/* XMP may leave the seconds out. */
	DD_EXPECT_EQ_U64(t, txt_date_from_day((txt_day){2006, 10, 26, 12, 30, 0}).intervals,
	                 date_exif("2006-10-26T12:30").value);
	DD_EXPECT_EQ_U64(t, txt_date_from_day((txt_day){2006, 10, 26, 12, 30, 0}).intervals,
	                 date_parse("2006-10-26T12:30-07:00").value);

	DD_EXPECT(t, !date_parse("2006-01-14 15:51:inf").ok);
	DD_EXPECT(t, !date_parse("2006-01-14 15:51:nan").ok);
	DD_EXPECT(t, !date_parse("2006-01-14 15:51:1e400").ok);
	DD_EXPECT(t, !date_parse("2006-01-14 15:51:-1").ok);
	DD_EXPECT(t, !date_parse("2006-01-14 15:51:99").ok);
	DD_EXPECT(t, date_parse("2006-01-14 15:51:60").ok);

	txt_date d = {date_untouched};
	int32_t zone = 0;
	DD_EXPECT(t, txt_date_parse_xml(&d, &zone, dd_string_cstr("2019-09-23T18:45:46.309-07:00"), txt_words_english()));
	const txt_day xml = txt_date_to_day(d);
	DD_EXPECT(t, xml.year == 2019 && xml.month == 9 && xml.day == 23 && xml.hour == 18 && xml.second == 46);
	DD_EXPECT_EQ_I64(t, -420, zone);

	const txt_day camera = date_parsed_day("THU OCT 26 16:46:04 2006");
	DD_EXPECT(t, camera.year == 2006 && camera.month == 10 && camera.day == 26 && camera.minute == 46);

	DD_EXPECT_EQ_U64(t, 0, txt_date_from_text(dd_string_cstr("garbage"), txt_words_english()).intervals);
	d.intervals = date_untouched;
	DD_EXPECT(t, !txt_date_parse(&d, dd_string_cstr("garbage"), txt_words_english()));
	DD_EXPECT_EQ_U64(t, date_untouched, d.intervals);
}

static int32_t date_zone_of(const char* text)
{
	txt_date d = {date_untouched};
	int32_t zone = 12345;
	return txt_date_parse_xml(&d, &zone, dd_string_cstr(text), txt_words_english()) ? zone : 12345;
}

static void an_xml_date_keeps_its_zone(dd_test* t)
{
	DD_EXPECT_EQ_I64(t, 0, date_zone_of("2011-10-03T02:59:13Z"));
	DD_EXPECT_EQ_I64(t, 0, date_zone_of("2011-10-03T02:59:13.000000Z"));
	DD_EXPECT_EQ_I64(t, 330, date_zone_of("2011-10-03T02:59:13+05:30"));
	DD_EXPECT_EQ_I64(t, 330, date_zone_of("2011-10-03T02:59:13+0530"));
	DD_EXPECT_EQ_I64(t, -300, date_zone_of("2011-10-03T02:59:13-05"));
	DD_EXPECT_EQ_I64(t, TXT_DATE_NO_ZONE, date_zone_of("2011-10-03T02:59:13"));
	DD_EXPECT_EQ_I64(t, TXT_DATE_NO_ZONE, date_zone_of("2011-10-03T02:59:13 +05:30"));
	DD_EXPECT_EQ_I64(t, TXT_DATE_NO_ZONE, date_zone_of("2011-10-03T02:59:13+25:00"));
	DD_EXPECT_EQ_I64(t, TXT_DATE_NO_ZONE, date_zone_of("2011-10-03"));
	DD_EXPECT_EQ_I64(t, 12345, date_zone_of("garbage"));

	txt_date local = {date_untouched};
	int32_t zone = 0;
	DD_EXPECT(t, txt_date_parse_xml(&local, &zone, dd_string_cstr("2011-10-03T02:59:13-07:00"), txt_words_english()));
	DD_EXPECT_EQ_U64(t, txt_date_from_day((txt_day){2011, 10, 3, 2, 59, 13}).intervals, local.intervals);
}

static void a_field_out_of_range_names_no_date(dd_test* t)
{
	DD_EXPECT_EQ_U64(t, 0, txt_date_from_day((txt_day){2024, 1, 1, -1, 0, 0}).intervals);
	DD_EXPECT_EQ_U64(t, 0, txt_date_from_day((txt_day){2024, 1, 65537, 0, 0, 0}).intervals);
	DD_EXPECT_EQ_U64(t, 0, txt_date_from_day((txt_day){67137, 1, 1, 0, 0, 0}).intervals);
	DD_EXPECT(t, !date_exif("2024-01-01 00:00:4294967356").ok);
	DD_EXPECT(t, !date_exif("2024-01-99999999999 00:00:00").ok);
	DD_EXPECT(t, date_exif("2024-01-31 23:59:59").ok);
}

static int32_t date_second_of(const char* text)
{
	const date_read r = date_parse(text);
	return r.ok ? txt_date_to_day((txt_date){r.value}).second : -1;
}

static void a_date_reads_alike_on_every_platform(dd_test* t)
{
	DD_EXPECT(t, !date_exif("2005:08:1\xFF 11:42:43").ok);
	DD_EXPECT(t, date_exif("2005:08:17 11:42:43\xFF").ok);
	DD_EXPECT_EQ_I64(t, 1, date_second_of("2006-01-14 15:51:1e"));
	DD_EXPECT_EQ_I64(t, 1, date_second_of("2006-01-14 15:51:1e+"));
	DD_EXPECT_EQ_I64(t, 1, date_second_of("2006-01-14 15:51:0x1p"));
	DD_EXPECT_EQ_I64(t, 0, date_second_of("2006-01-14 15:51:0x."));
	DD_EXPECT_EQ_I64(t, -1, date_second_of("2006-01-14 15:51:nan("));
}

static void a_field_out_of_range_is_refused(dd_test* t)
{
	DD_EXPECT(t, !date_exif("0000:00:00 00:00:00").ok);
	DD_EXPECT(t, !date_exif("2005:13:01 10:00:00").ok);
	DD_EXPECT(t, !date_exif("2005:04:31 10:00:00").ok);
	DD_EXPECT(t, !date_exif("2005:02:29 10:00:00").ok);
	DD_EXPECT(t, date_exif("2004:02:29 10:00:00").ok);
	DD_EXPECT(t, !date_exif("2005:06:15 24:00:00").ok);
	DD_EXPECT(t, !date_exif("2005:06:15 10:60:00").ok);
	DD_EXPECT(t, !date_exif("2005:06:15 10:00:60").ok);
	DD_EXPECT(t, !date_exif("1600:12:31 23:59:59").ok);

	DD_EXPECT(t, date_exif("2005:00:00 12:00:00").ok);
	DD_EXPECT_EQ_U64(t, txt_date_from_day((txt_day){2005, 1, 1, 12, 0, 0}).intervals,
	                 date_exif("2005:00:00 12:00:00").value);
	DD_EXPECT(t, date_exif("1969:12:31 23:59:59").ok);
	DD_EXPECT(t, date_exif("1700:03:01 00:00:00").ok);
	DD_EXPECT_EQ_I64(t, 1700, date_parsed_day("1700:03:01 00:00:00").year);
}

/* ---- The golden digest -------------------------------------------------------------------------------------- */

/* The generators the goldens were made with, so each corpus is the one the golden answers were taken on: a fresh
   generator for each section that draws. */

static uint64_t date_below(uint64_t* state, const uint64_t n)
{
	return date_next(state) % n;
}

/* The texts cameras, XML, ISO 8601 and people write, and the ones each form refuses. */
static const dd_string date_corpus[] = {
	DD_STR("2006-01-14 15:51:31"),
	DD_STR("2006:01:14 15:51:31"),
	DD_STR("2006-01-14T15:51:31"),
	DD_STR("2006-01-14t15:51:31"),
	DD_STR("20060114T155131"),
	DD_STR("20060114155131"),
	DD_STR("2006-01-14"),
	DD_STR("2006-jan-14"),
	DD_STR("2006-JAN-14"),
	DD_STR("2006-Jan-4"),
	DD_STR("2006-Foo-14"),
	DD_STR("2011-10-03T02:59:13.000000Z"),
	DD_STR("2019-09-23T18:45:46.309-07:00"),
	DD_STR("2007-11-09T08:00:00Z"),
	DD_STR("2006-01-14 15:51:31xyz"),
	DD_STR("2006-01-14 15:51:31\xFF"),
	DD_STR("2005:08:17 11:42:43\xFF"),
	DD_STR("2005:08:1\xFF 11:42:43"),
	DD_STR("2006-01-14\t15:51:31"),
	DD_STR("  2006-01-14 15:51:31"),
	DD_STR("\t2006:01:14\t15:51:31"),
	DD_STR("2006-01-14 15:51"),
	DD_STR("2006-01-14 15:51:"),
	DD_STR("2006-01-14 15:51:31.5"),
	DD_STR("2006-01-14 15:51:30.5"),
	DD_STR("2006-01-14 15:51:59.5"),
	DD_STR("2006-01-14 15:51:59.4"),
	DD_STR("2006-01-14 15:51:60"),
	DD_STR("2006-01-14 15:51:61"),
	DD_STR("2006-01-14 15:51:-1"),
	DD_STR("2006-01-14 15:51:-0"),
	DD_STR("2006-01-14 15:51:+5"),
	DD_STR("2006-01-14 15:51:inf"),
	DD_STR("2006-01-14 15:51:-inf"),
	DD_STR("2006-01-14 15:51:infinity"),
	DD_STR("2006-01-14 15:51:infin"),
	DD_STR("2006-01-14 15:51:nan"),
	DD_STR("2006-01-14 15:51:nan("),
	DD_STR("2006-01-14 15:51:1e"),
	DD_STR("2006-01-14 15:51:1e+"),
	DD_STR("2006-01-14 15:51:1e400"),
	DD_STR("2006-01-14 15:51:1E2"),
	DD_STR("2006-01-14 15:51:.5"),
	DD_STR("2006-01-14 15:51:."),
	DD_STR("2006-01-14 15:51:0x1p"),
	DD_STR("2006-01-14 15:51:0x1p1"),
	DD_STR("2006-01-14 15:51:0x."),
	DD_STR("2006-01-14 15:51:0x.8p2"),
	DD_STR("2006-01-14 15:51:0x1P-1"),
	DD_STR("2006-01-14 15:51:0X1A"),
	DD_STR("2006-01-14 15:51:0xg"),
	DD_STR("2006-01-14 15:51:0x"),
	DD_STR("2006-01-14 15:51:1.5e1"),
	DD_STR("2006-01-14 15:51:31e-400"),
	DD_STR("2006-01-14 15:51:3.1e1"),
	DD_STR("2006-01-14 15:51:-1e-320"),
	DD_STR("2006-01-14 15:51:1e-320"),
	DD_STR("2006-01-14 15:51:-1e-400"),
	DD_STR("2006-01-14 15:51:1e-400"),
	DD_STR("2006-01-14 15:51:0000000000000000000000000000000000000000000000000000000031"),
	DD_STR("2006-01-14 15:51:31.00000000000000000000000000000000000000000000000000000001"),
	DD_STR("2006-01-14 15:51:30.99999999999999999999999999999999999999999999999999999"),
	DD_STR("2005:06:15 10:00:60"),
	DD_STR("2005:06:15 10:00:00"),
	DD_STR("1600:12:31 23:59:59"),
	DD_STR("1601:01:01 00:00:00"),
	DD_STR("1601-01-01 00:00:00"),
	DD_STR("0000:00:00 00:00:00"),
	DD_STR("2004:02:29 10:00:00"),
	DD_STR("2005:02:29 10:00:00"),
	DD_STR("2005:13:01 10:00:00"),
	DD_STR("2005:04:31 10:00:00"),
	DD_STR("2005:00:00 12:00:00"),
	DD_STR("1969:12:31 23:59:59"),
	DD_STR("1700:03:01 00:00:00"),
	DD_STR("2005:06:15 24:00:00"),
	DD_STR("2005:06:15 10:60:00"),
	DD_STR("9999:12:31 23:59:59"),
	DD_STR("30827:12:31 23:59:59"),
	DD_STR("2006-13-14"),
	DD_STR("2006-01-32"),
	DD_STR("2006-00-14"),
	DD_STR("2006-01-00"),
	DD_STR("2006-1-4"),
	DD_STR("2006-01"),
	DD_STR("2006/01/14 15:51:31"),
	DD_STR("2006-01-14X15:51:31"),
	DD_STR("2006-01-14T"),
	DD_STR("THU OCT 26 16:46:04 2006"),
	DD_STR("TUE MAY 08 10:00:1: 2007"),
	DD_STR("Mon Mar 3 09:44:56 2008"),
	DD_STR("THU Oct 26 16:46:04 2006"),
	DD_STR("THU OCT 26 16:46:04"),
	DD_STR("THU OCT 26 16:46:04: 2006"),
	DD_STR("XXX OCT 26 16:46:04 2006"),
	DD_STR("THU OXX 26 16:46:04 2006"),
	DD_STR("THU OCTOBER 26 16:46:04 2006"),
	DD_STR("THU OCT 26 16:46:04 2006 extra"),
	DD_STR("THU OCT 26 16:46:04 4294969901"),
	DD_STR("THU OCT 26 16:46:04 4294967296"),
	DD_STR("THU OCT 26 16:46:04 2147483648"),
	DD_STR("THU OCT 26 16:46:04 -2006"),
	DD_STR("THU OCT 26 16:46:04 65537"),
	DD_STR("THU OCT 26 16:46:04 9223372036854775808"),
	DD_STR("THU OCT 26 16:46:04 -9223372036854775808"),
	DD_STR("THU OCT 26 16:46:04 -9223372036854775809"),
	DD_STR("THU OCT 26 16:46:04 99999999999999999999999"),
	DD_STR("4294969901:01:01 00:00:00"),
	DD_STR("-2006-01-14 15:51:31"),
	DD_STR("+2006-01-14 15:51:31"),
	DD_STR("2006-+1-14"),
	DD_STR("2006-01-+4"),
	DD_STR("2006-01-14 +15:51:31"),
	DD_STR(""),
	DD_STR(" "),
	DD_STR("0"),
	DD_STR("2006"),
	DD_STR("2006-"),
	DD_STR("2006-01-"),
	DD_STR("2006-jan-"),
	DD_STR("2006-jan-14 extra"),
	DD_STR("garbage"),
	DD_STR("1234567890123456789012345678901234567890"),
	DD_STR("2006-01-14\0 15:51:31"),
	DD_STR("\0"),
	DD_STR("2006-01-14 15:51:\0"
           "31"),
};

/* A text the generators build: long enough for 900 random digits, or a double's exact decimal expansion, after the
   longest prefix. */
typedef struct date_text
{
	char bytes[2048];
	size_t len;
} date_text;

static void date_text_add(date_text* t, const char* s, const size_t n)
{
	if (n < sizeof t->bytes - t->len)
	{
		memcpy(t->bytes + t->len, s, n);
		t->len += n;
		t->bytes[t->len] = '\0';
	}
}

static void date_text_cstr(date_text* t, const char* s)
{
	date_text_add(t, s, strlen(s));
}

static void date_text_char(date_text* t, const char c)
{
	date_text_add(t, &c, 1);
}

static void date_text_clear(date_text* t)
{
	t->len = 0;
	t->bytes[0] = '\0';
}

static dd_string date_text_string(const date_text* t)
{
	return dd_string_make((const uint8_t*)t->bytes, t->len);
}

static void date_random_digits(uint64_t* state, const uint64_t max, date_text* out)
{
	for (uint64_t n = date_below(state, max + 1); n > 0; --n)
	{
		date_text_char(out, (char)('0' + date_below(state, 10)));
	}
}

/* A seconds field as the forms take it: a sign, digits, a point, an exponent, or hexadecimal. */
static void date_random_seconds(uint64_t* state, date_text* out)
{
	if (date_below(state, 8) == 0)
	{
		date_text_cstr(out, date_below(state, 2) != 0 ? "0x" : "-0x");
		for (uint64_t n = date_below(state, 20); n > 0; --n)
		{
			date_text_char(out, "0123456789abcdefABCDEF"[date_below(state, 22)]);
		}
		if (date_below(state, 2) != 0)
		{
			date_text_char(out, '.');
		}
		for (uint64_t n = date_below(state, 8); n > 0; --n)
		{
			date_text_char(out, "0123456789abcdef"[date_below(state, 16)]);
		}
		if (date_below(state, 3) != 0)
		{
			date_text_char(out, date_below(state, 2) != 0 ? 'p' : 'P');
			if (date_below(state, 2) != 0)
			{
				date_text_char(out, '-');
			}
			date_random_digits(state, 4, out);
		}
		return;
	}
	if (date_below(state, 4) == 0)
	{
		date_text_char(out, date_below(state, 2) != 0 ? '-' : '+');
	}
	date_random_digits(state, 5, out);
	if (date_below(state, 2) != 0)
	{
		date_text_char(out, '.');
		date_random_digits(state, 14, out);
	}
	if (date_below(state, 3) == 0)
	{
		date_text_char(out, date_below(state, 2) != 0 ? 'e' : 'E');
		if (date_below(state, 3) == 0)
		{
			date_text_char(out, date_below(state, 2) != 0 ? '-' : '+');
		}
		date_random_digits(state, 3, out);
	}
}

/* The text of a date in one of the forms, with fields that are sometimes out of range. */
static void date_random_date_text(uint64_t* state, date_text* out)
{
	const bool early = date_below(state, 2) != 0;
	const int year = (int)(early ? 1595 + date_below(state, 20) : 2000 + date_below(state, 30));
	const int month = (int)date_below(state, 14);
	const int day = (int)date_below(state, 33);
	const int hour = (int)date_below(state, 26);
	const int minute = (int)date_below(state, 62);
	date_text seconds;
	date_text_clear(&seconds);
	date_random_seconds(state, &seconds);
	char text[128];
	int n = 0;
	switch (date_below(state, 7))
	{
	case 0:
		n = snprintf(text, sizeof text, "%04d-%02d-%02d %02d:%02d:%s", year, month, day, hour, minute, seconds.bytes);
		break;
	case 1:
		n = snprintf(text, sizeof text, "%04d:%02d:%02d %02d:%02d:%s", year, month, day, hour, minute, seconds.bytes);
		break;
	case 2:
		n = snprintf(text, sizeof text, "%04d-%02d-%02dT%02d:%02d:%s", year, month, day, hour, minute, seconds.bytes);
		break;
	case 3:
		n = snprintf(text, sizeof text, "%04d%02d%02dT%02d%02d%s", year, month, day, hour, minute, seconds.bytes);
		break;
	case 4: n = snprintf(text, sizeof text, "%04d-%02d-%02d", year, month, day); break;
	case 5:
		n = snprintf(text, sizeof text, "THU OCT %d %02d:%02d:%s %d", day, hour, minute, seconds.bytes, year);
		break;
	default:
		n = snprintf(text, sizeof text, "%04d-%02d-%02dT%02d:%02d:%sZ", year, month, day, hour, minute, seconds.bytes);
		break;
	}
	date_text_add(out, text, n > 0 && (size_t)n < sizeof text ? (size_t)n : 0);
}

/* Bytes of the kinds the readers look at, in no particular order, to find what no form-shaped text would. */
static void date_random_junk(uint64_t* state, date_text* out)
{
	static const dd_string pieces[] = {
		DD_STR("0"),        DD_STR("1"),
		DD_STR("5"),        DD_STR("9"),
		DD_STR("-"),        DD_STR("+"),
		DD_STR(":"),        DD_STR("."),
		DD_STR(" "),        DD_STR("\t"),
		DD_STR("T"),        DD_STR("t"),
		DD_STR("Z"),        DD_STR("x"),
		DD_STR("X"),        DD_STR("p"),
		DD_STR("e"),        DD_STR("E"),
		DD_STR("n"),        DD_STR("a"),
		DD_STR("i"),        DD_STR("f"),
		DD_STR("nan"),      DD_STR("inf"),
		DD_STR("infinity"), DD_STR("0x"),
		DD_STR("Oct"),      DD_STR("Jan"),
		DD_STR("THU"),      DD_STR("2006"),
		DD_STR("2005"),     DD_STR("31"),
		DD_STR("60"),       DD_STR("\xFF"),
		DD_STR("\0"),       DD_STR("\x80"),
		DD_STR("-1"),       DD_STR("99999999999999999999"),
		DD_STR("1e400"),    DD_STR("("),
		DD_STR("%"),        DD_STR("\x0b"),
		DD_STR("\x0d"),
	};
	for (uint64_t n = date_below(state, 24); n > 0; --n)
	{
		const dd_string piece = pieces[date_below(state, sizeof pieces / sizeof pieces[0])];
		date_text_add(out, (const char*)piece.p, piece.len);
	}
}

/* The four readers' records of one text, each reader starting from the untouched date. */
static void date_reader_records(txt_digest* d, const dd_string s)
{
	static txt_line line;
	const dd_view_u8 bytes = dd_string_bytes(s);
	txt_date parsed = {date_untouched};
	const bool parse_ok = txt_date_parse(&parsed, s, txt_words_english());
	txt_line_start(&line, "parse");
	txt_line_hex(&line, bytes);
	txt_line_u64(&line, parse_ok ? 1 : 0);
	txt_line_u64(&line, parsed.intervals);
	txt_digest_record(d, &line);

	txt_date exif = {date_untouched};
	const bool exif_ok = txt_date_parse_exif(&exif, s, txt_words_english());
	txt_line_start(&line, "exif");
	txt_line_hex(&line, bytes);
	txt_line_u64(&line, exif_ok ? 1 : 0);
	txt_line_u64(&line, exif.intervals);
	txt_digest_record(d, &line);

	txt_date xml = {date_untouched};
	int32_t zone = 0;
	const bool xml_ok = txt_date_parse_xml(&xml, &zone, s, txt_words_english());
	txt_line_start(&line, "xml");
	txt_line_hex(&line, bytes);
	txt_line_u64(&line, xml_ok ? 1 : 0);
	txt_line_u64(&line, xml.intervals);
	txt_digest_record(d, &line);

	txt_line_start(&line, "from");
	txt_line_hex(&line, bytes);
	txt_line_u64(&line, txt_date_from_text(s, txt_words_english()).intervals);
	txt_digest_record(d, &line);
}

static void date_prefixed_records(txt_digest* d, const char* prefix, const char* seconds, const size_t len)
{
	static date_text text;
	date_text_clear(&text);
	date_text_cstr(&text, prefix);
	date_text_add(&text, seconds, len);
	date_reader_records(d, date_text_string(&text));
}

/* A seconds field at a rounding boundary, under each of the three prefixes the forms read it after. */
static void date_boundary_records(txt_digest* d, const char* seconds)
{
	static const char* const prefixes[] = {"2006-01-14 15:51:", "2006-01-14T15:51:", "2006:01:14 15:51:"};
	for (size_t i = 0; i < sizeof prefixes / sizeof prefixes[0]; ++i)
	{
		date_prefixed_records(d, prefixes[i], seconds, strlen(seconds));
	}
}

/* The shortest form that reads back to v, as printf's %.17g writes it, with a prefix. */
static void date_shortest(char* out, const size_t size, const char* sign, const double v)
{
	(void)snprintf(out, size, "%s%.17g", sign, v);
}

/* The exact decimal expansion of v, as printf's %.1100f writes it, with a prefix. */
static void date_exact(char* out, const size_t size, const char* sign, const double v)
{
	(void)snprintf(out, size, "%s%.1100f", sign, v);
}

/* The seconds that decide a whole second: for each k, the doubles either side of the one at which the rounding of
   seconds + 0.1 reaches k, in the shortest form that reads back to them and in their exact decimal expansion; then the
   smallest and largest doubles, signed. */
static void date_boundaries(txt_digest* d)
{
	static char text[1500];
	for (int k = 1; k <= 61; ++k)
	{
		double t = k - 0.1;
		while (t + 0.1 >= k)
		{
			t = nextafter(t, (double)-INFINITY);
		}
		t = nextafter(t, (double)INFINITY);
		for (int i = 0; i < 4; ++i)
		{
			date_shortest(text, sizeof text, "", t);
			date_boundary_records(d, text);
			date_exact(text, sizeof text, "", t);
			date_boundary_records(d, text);
			t = nextafter(t, (double)INFINITY);
		}
	}
	const double tiny[] = {ldexp(1.0, -1074),
	                       ldexp(1.0, -1075),
	                       ldexp(1.5, -1075),
	                       ldexp(1.0, -1076),
	                       ldexp(1.0, -1022),
	                       1e-320,
	                       0.0,
	                       2.4703282292062328e-324,
	                       1e-310,
	                       2.5e-308};
	for (size_t i = 0; i < sizeof tiny / sizeof tiny[0]; ++i)
	{
		date_exact(text, sizeof text, "", tiny[i]);
		date_boundary_records(d, text);
		date_exact(text, sizeof text, "-", tiny[i]);
		date_boundary_records(d, text);
		date_shortest(text, sizeof text, "-", tiny[i]);
		date_boundary_records(d, text);
	}
	static const char* const large[] = {"1e308", "1.7976931348623157e308", "1.7976931348623159e308",
	                                    "-1.7976931348623159e308"};
	for (size_t i = 0; i < sizeof large / sizeof large[0]; ++i)
	{
		date_boundary_records(d, large[i]);
	}
}

/* The golden file's records, section by section:
     day <intervals> <year> <month> <day> <hour> <minute> <second>   the fields of each edge and of random intervals
     parse|exif|xml <text> <0|1> <intervals>, from <text> <intervals>   each reader on the corpus, random dates and
       junk, the seconds at every rounding boundary, and random seconds
   Text is hex; a reader starts from 5EED5EED5EED5EED, so a reader that fails and writes nothing leaves it. */
static void date_generate(txt_digest* d)
{
	static txt_line line;
	static date_text text;
	uint64_t state = date_seed;

	txt_digest_section(d, "day");
	const date_edges edges = date_interval_edges();
	for (size_t i = 0; i < edges.count + 4000; ++i)
	{
		const uint64_t v = i < edges.count ? edges.v[i] : date_next(&state);
		const txt_day day = txt_date_to_day((txt_date){v});
		txt_line_start(&line, "day");
		txt_line_u64(&line, v);
		txt_line_i64(&line, day.year);
		txt_line_i64(&line, day.month);
		txt_line_i64(&line, day.day);
		txt_line_i64(&line, day.hour);
		txt_line_i64(&line, day.minute);
		txt_line_i64(&line, day.second);
		txt_digest_record(d, &line);
	}

	txt_digest_section(d, "corpus");
	for (size_t i = 0; i < sizeof date_corpus / sizeof date_corpus[0]; ++i)
	{
		date_reader_records(d, date_corpus[i]);
	}

	txt_digest_section(d, "random");
	state = date_seed;
	for (int i = 0; i < 2500; ++i)
	{
		date_text_clear(&text);
		date_random_date_text(&state, &text);
		date_reader_records(d, date_text_string(&text));
	}
	for (int i = 0; i < 4000; ++i)
	{
		date_text_clear(&text);
		date_random_junk(&state, &text);
		date_reader_records(d, date_text_string(&text));
	}

	txt_digest_section(d, "boundaries");
	date_boundaries(d);

	txt_digest_section(d, "seconds");
	state = date_seed;
	for (int i = 0; i < 3000; ++i)
	{
		date_text_clear(&text);
		date_random_seconds(&state, &text);
		date_prefixed_records(d, "2006-01-14 15:51:", text.bytes, text.len);
	}
	for (int i = 0; i < 200; ++i)
	{
		date_text_clear(&text);
		date_random_digits(&state, 900, &text);
		date_text_cstr(&text, "31");
		date_prefixed_records(d, "2006-01-14 15:51:", text.bytes, text.len);
		text.len -= 2;
		char exponent[32];
		(void)snprintf(exponent, sizeof exponent, "e-%" PRIu64, date_below(&state, 1200));
		date_text_cstr(&text, exponent);
		date_prefixed_records(d, "2006-01-14 15:51:0.", text.bytes, text.len);
	}
}

static void the_fields_and_readers_match_the_golden_digest(dd_test* t)
{
	(void)txt_digest_check(t, "text_date", date_generate);
}

static const dd_test_case date_cases[] = {
	{"the_calendar_fields_name_the_epochs", the_calendar_fields_name_the_epochs},
	{"from_day_follows_its_rule_at_every_edge", from_day_follows_its_rule_at_every_edge},
	{"days_round_trip_to_the_whole_second", days_round_trip_to_the_whole_second},
	{"the_day_arithmetic_follows_its_rules", the_day_arithmetic_follows_its_rules},
	{"validity_follows_its_rule_at_a_fixed_clock", validity_follows_its_rule_at_a_fixed_clock},
	{"a_local_date_a_day_past_utc_today_is_valid", a_local_date_a_day_past_utc_today_is_valid},
	{"the_xmp_text_is_written_into_the_slice", the_xmp_text_is_written_into_the_slice},
	{"the_xmp_text_reads_back", the_xmp_text_reads_back},
	{"iso_exif_and_xml_dates_read", iso_exif_and_xml_dates_read},
	{"an_xml_date_keeps_its_zone", an_xml_date_keeps_its_zone},
	{"a_field_out_of_range_names_no_date", a_field_out_of_range_names_no_date},
	{"a_date_reads_alike_on_every_platform", a_date_reads_alike_on_every_platform},
	{"a_field_out_of_range_is_refused", a_field_out_of_range_is_refused},
	{"the_fields_and_readers_match_the_golden_digest", the_fields_and_readers_match_the_golden_digest},
};

const dd_test_suite txt_date_suite = {"text.date", date_cases, sizeof date_cases / sizeof date_cases[0]};
