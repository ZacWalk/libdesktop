// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: the spelling of finite doubles as RapidJSON's Writer spells them. Written by Grisu2 and laid out as
// RapidJSON lays them out (ported from RapidJSON's internal dtoa.h, diyfp.h and ieee754.h).

#include "txt_internal.h"

#include "libdesktop/base.h"

#include <math.h>
#include <string.h>

enum
{
	TXT_JSON_DOUBLE_BYTES = 25,
};

/* RapidJSON's Writer passes 324 for maxDecimalPlaces by default, so a double is never truncated. */
enum
{
	TXT_JSON_MAX_DECIMAL_PLACES = 324,
};

/* The IEEE 754 layout of a double, which RapidJSON's Double and DiyFp read, and the widths DiyFp's exponents use. */
static const uint64_t TXT_JSON_SIGN_MASK = UINT64_C(0x8000000000000000);
static const uint64_t TXT_JSON_EXPONENT_MASK = UINT64_C(0x7FF0000000000000);
static const uint64_t TXT_JSON_SIGNIFICAND_MASK = UINT64_C(0x000FFFFFFFFFFFFF);
static const uint64_t TXT_JSON_HIDDEN_BIT = UINT64_C(0x0010000000000000);
enum
{
	TXT_JSON_SIGNIFICAND_SIZE = 52,
	TXT_JSON_DIY_SIGNIFICAND_SIZE = 64,
	TXT_JSON_DIY_EXPONENT_BIAS = 1075,
	TXT_JSON_DIY_MIN_EXPONENT = -1075,
};

enum
{
	TXT_JSON_CACHED_POWER_COUNT = 87,
	TXT_JSON_POW10_COUNT = 20,
};

/* The significands of the cached powers of ten 10^-348, 10^-340, ..., 10^340, each normalised to 64 bits. */
// clang-format off
static const uint64_t txt_json_cached_significands[TXT_JSON_CACHED_POWER_COUNT] = {
	UINT64_C(0xfa8fd5a0081c0288), UINT64_C(0xbaaee17fa23ebf76), UINT64_C(0x8b16fb203055ac76),
	UINT64_C(0xcf42894a5dce35ea), UINT64_C(0x9a6bb0aa55653b2d), UINT64_C(0xe61acf033d1a45df),
	UINT64_C(0xab70fe17c79ac6ca), UINT64_C(0xff77b1fcbebcdc4f), UINT64_C(0xbe5691ef416bd60c),
	UINT64_C(0x8dd01fad907ffc3c), UINT64_C(0xd3515c2831559a83), UINT64_C(0x9d71ac8fada6c9b5),
	UINT64_C(0xea9c227723ee8bcb), UINT64_C(0xaecc49914078536d), UINT64_C(0x823c12795db6ce57),
	UINT64_C(0xc21094364dfb5637), UINT64_C(0x9096ea6f3848984f), UINT64_C(0xd77485cb25823ac7),
	UINT64_C(0xa086cfcd97bf97f4), UINT64_C(0xef340a98172aace5), UINT64_C(0xb23867fb2a35b28e),
	UINT64_C(0x84c8d4dfd2c63f3b), UINT64_C(0xc5dd44271ad3cdba), UINT64_C(0x936b9fcebb25c996),
	UINT64_C(0xdbac6c247d62a584), UINT64_C(0xa3ab66580d5fdaf6), UINT64_C(0xf3e2f893dec3f126),
	UINT64_C(0xb5b5ada8aaff80b8), UINT64_C(0x87625f056c7c4a8b), UINT64_C(0xc9bcff6034c13053),
	UINT64_C(0x964e858c91ba2655), UINT64_C(0xdff9772470297ebd), UINT64_C(0xa6dfbd9fb8e5b88f),
	UINT64_C(0xf8a95fcf88747d94), UINT64_C(0xb94470938fa89bcf), UINT64_C(0x8a08f0f8bf0f156b),
	UINT64_C(0xcdb02555653131b6), UINT64_C(0x993fe2c6d07b7fac), UINT64_C(0xe45c10c42a2b3b06),
	UINT64_C(0xaa242499697392d3), UINT64_C(0xfd87b5f28300ca0e), UINT64_C(0xbce5086492111aeb),
	UINT64_C(0x8cbccc096f5088cc), UINT64_C(0xd1b71758e219652c), UINT64_C(0x9c40000000000000),
	UINT64_C(0xe8d4a51000000000), UINT64_C(0xad78ebc5ac620000), UINT64_C(0x813f3978f8940984),
	UINT64_C(0xc097ce7bc90715b3), UINT64_C(0x8f7e32ce7bea5c70), UINT64_C(0xd5d238a4abe98068),
	UINT64_C(0x9f4f2726179a2245), UINT64_C(0xed63a231d4c4fb27), UINT64_C(0xb0de65388cc8ada8),
	UINT64_C(0x83c7088e1aab65db), UINT64_C(0xc45d1df942711d9a), UINT64_C(0x924d692ca61be758),
	UINT64_C(0xda01ee641a708dea), UINT64_C(0xa26da3999aef774a), UINT64_C(0xf209787bb47d6b85),
	UINT64_C(0xb454e4a179dd1877), UINT64_C(0x865b86925b9bc5c2), UINT64_C(0xc83553c5c8965d3d),
	UINT64_C(0x952ab45cfa97a0b3), UINT64_C(0xde469fbd99a05fe3), UINT64_C(0xa59bc234db398c25),
	UINT64_C(0xf6c69a72a3989f5c), UINT64_C(0xb7dcbf5354e9bece), UINT64_C(0x88fcf317f22241e2),
	UINT64_C(0xcc20ce9bd35c78a5), UINT64_C(0x98165af37b2153df), UINT64_C(0xe2a0b5dc971f303a),
	UINT64_C(0xa8d9d1535ce3b396), UINT64_C(0xfb9b7cd9a4a7443c), UINT64_C(0xbb764c4ca7a44410),
	UINT64_C(0x8bab8eefb6409c1a), UINT64_C(0xd01fef10a657842c), UINT64_C(0x9b10a4e5e9913129),
	UINT64_C(0xe7109bfba19c0c9d), UINT64_C(0xac2820d9623bf429), UINT64_C(0x80444b5e7aa7cf85),
	UINT64_C(0xbf21e44003acdd2d), UINT64_C(0x8e679c2f5e44ff8f), UINT64_C(0xd433179d9c8cb841),
	UINT64_C(0x9e19db92b4e31ba9), UINT64_C(0xeb96bf6ebadf77d9), UINT64_C(0xaf87023b9bf0ee6b),
};

/* The binary exponents of the same cached powers. */
static const int16_t txt_json_cached_exponents[TXT_JSON_CACHED_POWER_COUNT] = {
	-1220, -1193, -1166, -1140, -1113, -1087, -1060, -1034, -1007,  -980,
	 -954,  -927,  -901,  -874,  -847,  -821,  -794,  -768,  -741,  -715,
	 -688,  -661,  -635,  -608,  -582,  -555,  -529,  -502,  -475,  -449,
	 -422,  -396,  -369,  -343,  -316,  -289,  -263,  -236,  -210,  -183,
	 -157,  -130,  -103,   -77,   -50,   -24,     3,    30,    56,    83,
	  109,   136,   162,   189,   216,   242,   269,   295,   322,   348,
	  375,   402,   428,   455,   481,   508,   534,   561,   588,   614,
	  641,   667,   694,   720,   747,   774,   800,   827,   853,   880,
	  907,   933,   960,   986,  1013,  1039,  1066,
};

/* The powers of ten that DigitGen rounds by: 10^0 to 10^19. */
static const uint64_t txt_json_pow10[TXT_JSON_POW10_COUNT] = {
	UINT64_C(1), UINT64_C(10), UINT64_C(100),
	UINT64_C(1000), UINT64_C(10000), UINT64_C(100000),
	UINT64_C(1000000), UINT64_C(10000000), UINT64_C(100000000),
	UINT64_C(1000000000), UINT64_C(10000000000), UINT64_C(100000000000),
	UINT64_C(1000000000000), UINT64_C(10000000000000), UINT64_C(100000000000000),
	UINT64_C(1000000000000000), UINT64_C(10000000000000000), UINT64_C(100000000000000000),
	UINT64_C(1000000000000000000), UINT64_C(10000000000000000000),
};
// clang-format on

static uint64_t txt_json_bits_of(const double value)
{
	uint64_t bits;
	memcpy(&bits, &value, sizeof bits);
	return bits;
}

static uint8_t txt_json_at(const dd_slice_u8 buffer, const size_t i)
{
	LD_CHECK(buffer.p != NULL && i < buffer.len);
	return buffer.p[i];
}

static void txt_json_set(const dd_slice_u8 buffer, const size_t i, const uint8_t value)
{
	LD_CHECK(buffer.p != NULL && i < buffer.len);
	buffer.p[i] = value;
}

/* Moves count bytes from one place in buffer to another, overlap allowed. */
static void txt_json_move(const dd_slice_u8 buffer, const size_t to, const size_t from, const size_t count)
{
	ld_slice_u8_copy(ld_slice_u8_sub(buffer, to, count), ld_view_u8_sub(ld_slice_u8_view(buffer), from, count));
}

/* The number Grisu2 works on: a significand f of up to 64 bits, scaled by two to the power e. */
typedef struct txt_json_diyfp
{
	uint64_t f;
	int32_t e;
} txt_json_diyfp;

/* RapidJSON's DiyFp(double): the significand with its hidden bit, and the exponent. A subnormal has no hidden bit. */
static txt_json_diyfp txt_json_diyfp_of(const double value)
{
	const uint64_t bits = txt_json_bits_of(value);
	const int32_t biased_e = (int32_t)((bits & TXT_JSON_EXPONENT_MASK) >> TXT_JSON_SIGNIFICAND_SIZE);
	const uint64_t significand = bits & TXT_JSON_SIGNIFICAND_MASK;
	txt_json_diyfp r;
	if (biased_e != 0)
	{
		r.f = significand + TXT_JSON_HIDDEN_BIT;
		r.e = biased_e - TXT_JSON_DIY_EXPONENT_BIAS;
	}
	else
	{
		r.f = significand;
		r.e = TXT_JSON_DIY_MIN_EXPONENT + 1;
	}
	return r;
}

/* The high 64 bits of x * y, rounded as RapidJSON rounds them: the 128-bit product is built from 32-bit halves, and
   bit 63 of its low half adds one. The same value as its __int128 and _umul128 paths. */
static txt_json_diyfp txt_json_diyfp_mul(const txt_json_diyfp x, const txt_json_diyfp y)
{
	const uint64_t m32 = UINT64_C(0xFFFFFFFF);
	const uint64_t x_hi = x.f >> 32;
	const uint64_t x_lo = x.f & m32;
	const uint64_t y_hi = y.f >> 32;
	const uint64_t y_lo = y.f & m32;
	const uint64_t hi_hi = x_hi * y_hi;
	const uint64_t lo_hi = x_lo * y_hi;
	const uint64_t hi_lo = x_hi * y_lo;
	const uint64_t lo_lo = x_lo * y_lo;
	uint64_t tmp = (lo_lo >> 32) + (hi_lo & m32) + (lo_hi & m32);
	tmp += UINT64_C(0x80000000);
	const txt_json_diyfp r = {hi_hi + (hi_lo >> 32) + (lo_hi >> 32) + (tmp >> 32), x.e + y.e + 64};
	return r;
}

static txt_json_diyfp txt_json_diyfp_sub(const txt_json_diyfp a, const txt_json_diyfp b)
{
	const txt_json_diyfp r = {a.f - b.f, a.e};
	return r;
}

/* The number of leading zero bits of x, which must not be zero. */
static int32_t txt_json_clz64(uint64_t x)
{
	LD_CHECK(x != 0);
	int32_t r = 0;
	while ((x & (UINT64_C(1) << 63)) == 0)
	{
		x <<= 1;
		++r;
	}
	return r;
}

static txt_json_diyfp txt_json_diyfp_normalize(const txt_json_diyfp a)
{
	const int32_t s = txt_json_clz64(a.f);
	const txt_json_diyfp r = {a.f << s, a.e - s};
	return r;
}

static txt_json_diyfp txt_json_diyfp_normalize_boundary(txt_json_diyfp r)
{
	while ((r.f & (TXT_JSON_HIDDEN_BIT << 1)) == 0)
	{
		r.f <<= 1;
		--r.e;
	}
	r.f <<= TXT_JSON_DIY_SIGNIFICAND_SIZE - TXT_JSON_SIGNIFICAND_SIZE - 2;
	r.e -= TXT_JSON_DIY_SIGNIFICAND_SIZE - TXT_JSON_SIGNIFICAND_SIZE - 2;
	return r;
}

/* The midpoints to the neighbours of v, as RapidJSON's NormalizedBoundaries finds them: minus below and plus above. */
static void txt_json_diyfp_boundaries(const txt_json_diyfp v, txt_json_diyfp* minus, txt_json_diyfp* plus)
{
	const txt_json_diyfp pl = txt_json_diyfp_normalize_boundary((txt_json_diyfp){(v.f << 1) + 1, v.e - 1});
	txt_json_diyfp mi;
	if (v.f == TXT_JSON_HIDDEN_BIT)
	{
		mi.f = (v.f << 2) - 1;
		mi.e = v.e - 2;
	}
	else
	{
		mi.f = (v.f << 1) - 1;
		mi.e = v.e - 1;
	}
	const int32_t shift = mi.e - pl.e;
	LD_CHECK(shift >= 0 && shift < 64);
	mi.f <<= shift;
	mi.e = pl.e;
	*plus = pl;
	*minus = mi;
}

static txt_json_diyfp txt_json_cached_power_at(const size_t index)
{
	LD_CHECK(index < TXT_JSON_CACHED_POWER_COUNT);
	const txt_json_diyfp r = {txt_json_cached_significands[index], txt_json_cached_exponents[index]};
	return r;
}

/* The cached power of ten that brings e into the range Grisu2 works in, where the product's exponent falls in
   [-60, -32]; *k is its decimal exponent. */
static txt_json_diyfp txt_json_cached_power(const int32_t e, int32_t* k)
{
	/* dk is positive, so its ceiling is its truncation, plus one when anything is left over. */
	const double dk = (double)(-61 - e) * 0.30102999566398114 + 347;
	int32_t kk = (int32_t)dk;
	if (dk - kk > 0.0)
	{
		++kk;
	}
	const size_t index = (size_t)(kk >> 3) + 1;
	*k = -(-348 + (int32_t)(index << 3));
	return txt_json_cached_power_at(index);
}

/* Lowers the last digit while the rounding moves the candidate nearer to w. */
static void txt_json_grisu_round(const dd_slice_u8 buffer, const int32_t len, const uint64_t delta, uint64_t rest,
                                 const uint64_t ten_kappa, const uint64_t wp_w)
{
	while (rest < wp_w && delta - rest >= ten_kappa &&
	       (rest + ten_kappa < wp_w || wp_w - rest > rest + ten_kappa - wp_w))
	{
		LD_CHECK(len > 0);
		const size_t last = (size_t)len - 1;
		txt_json_set(buffer, last, (uint8_t)(txt_json_at(buffer, last) - 1));
		rest += ten_kappa;
	}
}

/* The number of decimal digits in n, which digit generation never takes above nine. */
static int32_t txt_json_count_decimal_digits32(const uint32_t n)
{
	if (n < 10)
	{
		return 1;
	}
	if (n < 100)
	{
		return 2;
	}
	if (n < 1000)
	{
		return 3;
	}
	if (n < 10000)
	{
		return 4;
	}
	if (n < 100000)
	{
		return 5;
	}
	if (n < 1000000)
	{
		return 6;
	}
	if (n < 10000000)
	{
		return 7;
	}
	if (n < 100000000)
	{
		return 8;
	}
	return 9;
}

static void txt_json_digit_put(const dd_slice_u8 buffer, int32_t* len, const uint8_t digit)
{
	txt_json_set(buffer, (size_t)*len, digit);
	*len += 1;
}

/* Grisu2's digit generation: the digits of the shortest decimal in the interval of width delta around w, written from
   buffer's first byte, with *len their count and *k the decimal exponent they stand at. */
static void txt_json_digit_gen(const txt_json_diyfp w, const txt_json_diyfp mp, uint64_t delta,
                               const dd_slice_u8 buffer, int32_t* len, int32_t* k)
{
	const int32_t shift = -mp.e;
	LD_CHECK(shift >= 0 && shift < 64);
	const txt_json_diyfp one = {UINT64_C(1) << shift, mp.e};
	const txt_json_diyfp wp_w = txt_json_diyfp_sub(mp, w);
	uint32_t p1 = (uint32_t)(mp.f >> shift);
	uint64_t p2 = mp.f & (one.f - 1);
	int32_t kappa = txt_json_count_decimal_digits32(p1);
	*len = 0;

	while (kappa > 0)
	{
		uint32_t d = 0;
		switch (kappa)
		{
		case 9:
			d = p1 / 100000000;
			p1 %= 100000000;
			break;
		case 8:
			d = p1 / 10000000;
			p1 %= 10000000;
			break;
		case 7:
			d = p1 / 1000000;
			p1 %= 1000000;
			break;
		case 6:
			d = p1 / 100000;
			p1 %= 100000;
			break;
		case 5:
			d = p1 / 10000;
			p1 %= 10000;
			break;
		case 4:
			d = p1 / 1000;
			p1 %= 1000;
			break;
		case 3:
			d = p1 / 100;
			p1 %= 100;
			break;
		case 2:
			d = p1 / 10;
			p1 %= 10;
			break;
		case 1:
			d = p1;
			p1 = 0;
			break;
		default: break;
		}
		if (d != 0 || *len != 0)
		{
			txt_json_digit_put(buffer, len, (uint8_t)('0' + d));
		}
		--kappa;
		const uint64_t tmp = ((uint64_t)p1 << shift) + p2;
		if (tmp <= delta)
		{
			*k += kappa;
			txt_json_grisu_round(buffer, *len, delta, tmp, txt_json_pow10[kappa] << shift, wp_w.f);
			return;
		}
	}

	for (;;)
	{
		p2 *= 10;
		delta *= 10;
		const uint8_t d = (uint8_t)(p2 >> shift);
		if (d != 0 || *len != 0)
		{
			txt_json_digit_put(buffer, len, (uint8_t)('0' + d));
		}
		p2 &= one.f - 1;
		--kappa;
		if (p2 < delta)
		{
			*k += kappa;
			const int32_t index = -kappa;
			txt_json_grisu_round(buffer, *len, delta, p2, one.f,
			                     wp_w.f * (index < TXT_JSON_POW10_COUNT ? txt_json_pow10[index] : 0));
			return;
		}
	}
}

static void txt_json_grisu2(const double value, const dd_slice_u8 buffer, int32_t* length, int32_t* k)
{
	const txt_json_diyfp v = txt_json_diyfp_of(value);
	txt_json_diyfp w_m;
	txt_json_diyfp w_p;
	txt_json_diyfp_boundaries(v, &w_m, &w_p);

	const txt_json_diyfp c_mk = txt_json_cached_power(w_p.e, k);
	const txt_json_diyfp w_scaled = txt_json_diyfp_mul(txt_json_diyfp_normalize(v), c_mk);
	txt_json_diyfp wp = txt_json_diyfp_mul(w_p, c_mk);
	txt_json_diyfp wm = txt_json_diyfp_mul(w_m, c_mk);
	++wm.f;
	--wp.f;
	txt_json_digit_gen(w_scaled, wp, wp.f - wm.f, buffer, length, k);
}

/* RapidJSON's WriteExponent: a sign only when k is negative, then its digits, written from pos. */
static size_t txt_json_write_exponent(int32_t k, const dd_slice_u8 buffer, size_t pos)
{
	if (k < 0)
	{
		txt_json_set(buffer, pos++, '-');
		k = -k;
	}
	if (k >= 100)
	{
		txt_json_set(buffer, pos++, (uint8_t)('0' + k / 100));
		k %= 100;
		txt_json_set(buffer, pos++, (uint8_t)('0' + k / 10));
		txt_json_set(buffer, pos++, (uint8_t)('0' + k % 10));
	}
	else if (k >= 10)
	{
		txt_json_set(buffer, pos++, (uint8_t)('0' + k / 10));
		txt_json_set(buffer, pos++, (uint8_t)('0' + k % 10));
	}
	else
	{
		txt_json_set(buffer, pos++, (uint8_t)('0' + k));
	}
	return pos;
}

/* The digits laid out as RapidJSON's Prettify lays them: plain for a small exponent, with one otherwise. */
static size_t txt_json_prettify(const dd_slice_u8 buffer, const int32_t length, const int32_t k,
                                const int32_t max_decimal_places)
{
	const int32_t kk = length + k; /* 10^(kk-1) <= v < 10^kk */

	if (0 <= k && kk <= 21)
	{
		/* 1234e7 -> 12340000000 */
		for (int32_t i = length; i < kk; ++i)
		{
			txt_json_set(buffer, (size_t)i, '0');
		}
		txt_json_set(buffer, (size_t)kk, '.');
		txt_json_set(buffer, (size_t)kk + 1, '0');
		return (size_t)kk + 2;
	}
	if (0 < kk && kk <= 21)
	{
		/* 1234e-2 -> 12.34 */
		txt_json_move(buffer, (size_t)kk + 1, (size_t)kk, (size_t)(length - kk));
		txt_json_set(buffer, (size_t)kk, '.');
		if (0 > k + max_decimal_places)
		{
			/* When maxDecimalPlaces = 2, 1.2345 -> 1.23 and 1.102 -> 1.1: trailing zeros left by the truncation go. */
			for (int32_t i = kk + max_decimal_places; i > kk + 1; --i)
			{
				if (txt_json_at(buffer, (size_t)i) != '0')
				{
					return (size_t)i + 1;
				}
			}
			return (size_t)kk + 2;
		}
		return (size_t)length + 1;
	}
	if (-6 < kk && kk <= 0)
	{
		/* 1234e-6 -> 0.001234 */
		const int32_t offset = 2 - kk;
		txt_json_move(buffer, (size_t)offset, 0, (size_t)length);
		txt_json_set(buffer, 0, '0');
		txt_json_set(buffer, 1, '.');
		for (int32_t i = 2; i < offset; ++i)
		{
			txt_json_set(buffer, (size_t)i, '0');
		}
		if (length - kk > max_decimal_places)
		{
			for (int32_t i = max_decimal_places + 1; i > 2; --i)
			{
				if (txt_json_at(buffer, (size_t)i) != '0')
				{
					return (size_t)i + 1;
				}
			}
			return 3;
		}
		return (size_t)length + (size_t)offset;
	}
	if (kk < -max_decimal_places)
	{
		txt_json_set(buffer, 0, '0');
		txt_json_set(buffer, 1, '.');
		txt_json_set(buffer, 2, '0');
		return 3;
	}
	if (length == 1)
	{
		/* 1e30 */
		txt_json_set(buffer, 1, 'e');
		return txt_json_write_exponent(kk - 1, buffer, 2);
	}
	/* 1234e30 -> 1.234e33 */
	txt_json_move(buffer, 2, 1, (size_t)(length - 1));
	txt_json_set(buffer, 1, '.');
	txt_json_set(buffer, (size_t)length + 1, 'e');
	return txt_json_write_exponent(kk - 1, buffer, (size_t)length + 2);
}

/* RapidJSON's dtoa for a finite value: a sign, then the digits. Answers the length, counted from buffer's start. */
static size_t txt_json_dtoa(double value, const dd_slice_u8 buffer, const int32_t max_decimal_places)
{
	const uint64_t bits = txt_json_bits_of(value);
	size_t pos = 0;
	if ((bits & (TXT_JSON_EXPONENT_MASK | TXT_JSON_SIGNIFICAND_MASK)) == 0)
	{
		if ((bits & TXT_JSON_SIGN_MASK) != 0)
		{
			txt_json_set(buffer, pos++, '-');
		}
		txt_json_set(buffer, pos, '0');
		txt_json_set(buffer, pos + 1, '.');
		txt_json_set(buffer, pos + 2, '0');
		return pos + 3;
	}
	if (value < 0)
	{
		txt_json_set(buffer, pos++, '-');
		value = -value;
	}
	const dd_slice_u8 rest = ld_slice_u8_sub(buffer, pos, buffer.len - pos);
	int32_t length;
	int32_t k;
	txt_json_grisu2(value, rest, &length, &k);
	return pos + txt_json_prettify(rest, length, k, max_decimal_places);
}

/* The spelling of a finite double, as RapidJSON's writer spells it, written from out's first byte: its length is the
   answer. out holds at least TXT_JSON_DOUBLE_BYTES. */
size_t txt_json_format_double(const double value, const dd_slice_u8 out)
{
	LD_CHECK(out.len >= TXT_JSON_DOUBLE_BYTES);
	LD_CHECK(isfinite(value));
	return txt_json_dtoa(value, out, TXT_JSON_MAX_DECIMAL_PLACES);
}
