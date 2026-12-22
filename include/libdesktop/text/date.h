// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: dates as a count of 100-nanosecond intervals since 1601-01-01, the FILETIME epoch: the calendar fields of a
// date and the conversion between the two, the day arithmetic, the validity test, the text of a date in XMP form, and
// the readers of the dates cameras, XML and ISO 8601 write. Text that is no date is not an error: a reader answers
// false and a date stays as it was. Nothing here allocates or reads a clock. C17 that also compiles as C++.

#ifndef LIBDESKTOP_TEXT_DATE_H
#define LIBDESKTOP_TEXT_DATE_H

#include "libdesktop/base.h"
#include "libdesktop/text/strings.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C"
{
#endif

/* The intervals in a second and in a day, and the intervals from 1601-01-01 to 1970-01-01 and to 2000-01-01. */
static const uint64_t TXT_DATE_INTERVALS_PER_SECOND = UINT64_C(10000000);
static const uint64_t TXT_DATE_INTERVALS_PER_DAY = UINT64_C(864000000000);
static const uint64_t TXT_DATE_OFFSET_1970 = UINT64_C(116444736000000000);
static const uint64_t TXT_DATE_OFFSET_2000 = UINT64_C(125911584000000000);

/* The zone txt_date_parse_xml answers for a date that names none: its time is local, wherever it was written. */
static const int32_t TXT_DATE_NO_ZONE = INT32_MIN;

/* The most bytes txt_date_to_xmp writes. */
enum
{
	TXT_DATE_XMP_MAX = 32
};

/* The calendar fields of a date: year, month (1 to 12), day (1 to 31), hour, minute and second. All zero is no date. */
typedef struct txt_day
{
	int32_t year;
	int32_t month;
	int32_t day;
	int32_t hour;
	int32_t minute;
	int32_t second;
} txt_day;

/* A date: the count of 100-nanosecond intervals since 1601-01-01 00:00:00 UTC. Zero is no date. */
typedef struct txt_date
{
	uint64_t intervals;
} txt_date;

/* Whether day names no date: its year, month and day are all zero. Reads day. */
bool txt_day_is_empty(txt_day day);

/* The calendar fields of date. The fraction of a second is dropped. A count of 2^63 intervals or more, which Windows
   cannot convert, has the zero date on every system. Reads date. */
txt_day txt_date_to_day(txt_date date);

/* The date the fields name, zero when they name none: a year from 1601 to 30827, a month and an hour, minute and second
   in range, and a day within its month, leap years included. A month or day of 0 reads as 1. A field outside its range,
   negative or large, names no date. Reads day. */
txt_date txt_date_from_day(txt_day day);

/* The whole days since 1601-01-01, truncated to 32 bits. Reads date. */
uint32_t txt_date_to_days(txt_date date);

/* The start of the day that is days after 1601-01-01. Reads nothing. */
txt_date txt_date_from_days(uint32_t days);

/* The start of the day before date's day, and zero for the first day. Reads date. */
txt_date txt_date_previous_day(txt_date date);

/* The start of the day days after date's day. The day count wraps at 32 bits. Reads date. */
txt_date txt_date_add_day(txt_date date, int32_t days);

/* The whole seconds since 1601-01-01. Reads date. */
uint64_t txt_date_to_seconds(txt_date date);

/* Whether a and b fall on the same day. Reads a and b. */
bool txt_date_matches(txt_date a, txt_date b);

/* The interval count of date, as its bits in a 64-bit value. Reads date. */
uint64_t txt_date_to_int64(txt_date date);

/* Whether date is a date a document may carry, judged at utc_now: not zero, not before 1800, not later than the day
   after the UTC day of utc_now, and not one of the two null epochs, 1970-01-01 and 1904-01-01. utc_now is the clock's
   count of intervals since 1601, sys_utc_now(), passed in so that the test is pure. Reads date. */
bool txt_date_is_valid(txt_date date, int64_t utc_now);

/* Reads text as an ISO 8601 date and time, a camera's date (with a month name or a number), or a date alone, ignoring
   any text after it. On success writes *date and answers true, and the date is zero when the fields name none, as
   txt_date_from_day decides: a field such as a day of -5 or a year of 67137 names none. On failure leaves *date as it
   was. Reads text and words. */
bool txt_date_parse(txt_date* date, dd_string text, const txt_words* words);

/* As txt_date_parse, but answers true only for a date. When the text reads and its fields name no date, *date is zero
   and the answer is false. Reads text and words. */
bool txt_date_parse_exif(txt_date* date, dd_string text, const txt_words* words);

/* As txt_date_parse_exif, for the forms XML dates take, with a fraction and a time zone after the seconds. *date is
   the clock time the text writes, as a camera's local time is, and *zone_minutes the zone's offset east of UTC: "Z"
   is 0 and "-05:00" is -300, so the UTC time is *date less that many minutes. A text with no zone, or a form with no
   seconds, gives TXT_DATE_NO_ZONE. On failure leaves *date and *zone_minutes as they were. Reads text and words, writes
   *date and *zone_minutes. */
bool txt_date_parse_xml(txt_date* date, int32_t* zone_minutes, dd_string text, const txt_words* words);

/* The date text reads as txt_date_parse reads it, and zero when it reads none. Reads text and words. */
txt_date txt_date_from_text(dd_string text, const txt_words* words);

/* The date in XMP form, "YYYY-MM-DDThh:mm:ss": at least four digits of year and two of each other field, more where a
   field has them, written to the start of out with its length in *len, whatever the date. TXT_DATE_XMP_MAX bytes always
   suffice: DD_TOO_SMALL, writing nothing to out, when out is shorter than the text, and *len is then its length. Reads
   date. */
dd_status txt_date_to_xmp(txt_date date, dd_slice_u8 out, size_t* len);

#ifdef __cplusplus
}
#endif

#endif
