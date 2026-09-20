// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: grading: a picture's tone curve and colour controls, and the per-pixel grade at float and at double, applied
// to the rows of a packed or wide picture. The two forms take the same arithmetic in the same order, so a texture
// graded on a GPU and a picture graded here agree.

#include "libdesktop/draw/grade.h"

#include <math.h>
#include <string.h>

enum
{
	DRAW_MONOTONE_KNOTS = 5
};

// Min and max that choose the first argument unless the other is strictly past it. The
// grade depends on this on ties and with NaN, which fmin and fmax do not share.
static float max_f(float a, float b)
{
	return a < b ? b : a;
}

static float min_f(float a, float b)
{
	return b < a ? b : a;
}

static float clamp_f(float v, float lo, float hi)
{
	if (!(v > lo))
	{
		return lo;
	}
	if (v >= hi)
	{
		return hi;
	}
	return v;
}

static double max_d(double a, double b)
{
	return a < b ? b : a;
}

static double min_d(double a, double b)
{
	return b < a ? b : a;
}

static double clamp_d(double v, double lo, double hi)
{
	if (!(v > lo))
	{
		return lo;
	}
	if (v >= hi)
	{
		return hi;
	}
	return v;
}

static int32_t min_i32(int32_t a, int32_t b)
{
	return b < a ? b : a;
}

static int32_t clamp_i32(int32_t v, int32_t lo, int32_t hi)
{
	return v < lo ? lo : (hi < v ? hi : v);
}

static uint16_t load16(const uint8_t* p)
{
	uint16_t v;
	memcpy(&v, p, sizeof v);
	return v;
}

static void store16(uint8_t* p, uint16_t v)
{
	memcpy(p, &v, sizeof v);
}

// grade_color<float>: one pixel of gamma-encoded RGB through a transform's curve and gains.
static void grade_rgb_f(float* ro, float* go, float* bo, const draw_transform* t)
{
	const float* const curve = t->curve;
	const int32_t curve_len = DRAW_TRANSFORM_CURVE_LEN;
	float r = *ro * t->red_gain;
	float g = *go * t->green_gain;
	float b = *bo * t->blue_gain;

	const float y = (float)0.2126 * r + (float)0.7152 * g + (float)0.0722 * b;
	const float position = clamp_f(y, 0.0f, 1.0f) * (float)(curve_len - 1);
	const int32_t index = min_i32((int32_t)position, curve_len - 2);
	const float luma = curve[index] + (curve[index + 1] - curve[index]) * (position - (float)index);

	if (y > (float)1e-6)
	{
		const float ratio = luma / y;
		r *= ratio;
		g *= ratio;
		b *= ratio;
	}
	else
	{
		r += luma - y;
		g += luma - y;
		b += luma - y;
	}

	float factor = t->saturation;

	if (t->vibrance != 0.0f)
	{
		const float high = max_f(r, max_f(g, b));
		const float low = min_f(r, min_f(g, b));
		const float chroma = high > (float)1e-6 ? clamp_f((high - low) / high, 0.0f, 1.0f) : 0.0f;
		// The hue's distance from skin's, on the opponent axes, wrapped to a half turn.
		const float skin_hue = (float)0.43633231;
		const float skin_width = (float)0.31415927;
		const float turn = (float)6.28318531;
		float from_skin = atan2f((float)0.8660254 * (g - b), r - (float)0.5 * (g + b)) - skin_hue;
		from_skin -= turn * roundf(from_skin / turn);
		const float skin = chroma > 0.0f ? expf(-(from_skin * from_skin) / (skin_width * skin_width)) : 0.0f;
		factor *= 1.0f + t->vibrance * (1.0f - chroma) * (1.0f - chroma) * (1.0f - (float)0.7 * skin);
	}

	r = luma + (r - luma) * factor;
	g = luma + (g - luma) * factor;
	b = luma + (b - luma) * factor;

	if (luma >= 1.0f)
	{
		*ro = 1.0f;
		*go = 1.0f;
		*bo = 1.0f;
		return;
	}
	if (luma <= 0.0f)
	{
		*ro = 0.0f;
		*go = 0.0f;
		*bo = 0.0f;
		return;
	}

	float fit = 1.0f;
	const float channels[3] = {r, g, b};
	for (int i = 0; i < 3; ++i)
	{
		const float c = channels[i];
		if (c > 1.0f)
		{
			fit = min_f(fit, (1.0f - luma) / (c - luma));
		}
		else if (c < 0.0f)
		{
			fit = min_f(fit, luma / (luma - c));
		}
	}

	*ro = luma + (r - luma) * fit;
	*go = luma + (g - luma) * fit;
	*bo = luma + (b - luma) * fit;
}

// grade_color<double>: the same arithmetic as grade_rgb_f, through a grade's curve and controls.
static void grade_rgb_d(double* ro, double* go, double* bo, const draw_grade* grade)
{
	const double* const curve = grade->curve;
	const int32_t curve_len = DRAW_GRADE_CURVE_LEN;
	const double saturation = grade->saturation;
	const double vibrance = grade->vibrance;
	double r = *ro * grade->red_gain;
	double g = *go * grade->green_gain;
	double b = *bo * grade->blue_gain;

	const double y = 0.2126 * r + 0.7152 * g + 0.0722 * b;
	const double position = clamp_d(y, 0.0, 1.0) * (double)(curve_len - 1);
	const int32_t index = min_i32((int32_t)position, curve_len - 2);
	const double luma = curve[index] + (curve[index + 1] - curve[index]) * (position - (double)index);

	if (y > 1e-6)
	{
		const double ratio = luma / y;
		r *= ratio;
		g *= ratio;
		b *= ratio;
	}
	else
	{
		r += luma - y;
		g += luma - y;
		b += luma - y;
	}

	double factor = saturation;

	if (vibrance != 0.0)
	{
		const double high = max_d(r, max_d(g, b));
		const double low = min_d(r, min_d(g, b));
		const double chroma = high > 1e-6 ? clamp_d((high - low) / high, 0.0, 1.0) : 0.0;
		// The hue's distance from skin's, on the opponent axes, wrapped to a half turn.
		const double skin_hue = 0.43633231;
		const double skin_width = 0.31415927;
		const double turn = 6.28318531;
		double from_skin = atan2(0.8660254 * (g - b), r - 0.5 * (g + b)) - skin_hue;
		from_skin -= turn * round(from_skin / turn);
		const double skin = chroma > 0.0 ? exp(-(from_skin * from_skin) / (skin_width * skin_width)) : 0.0;
		factor *= 1.0 + vibrance * (1.0 - chroma) * (1.0 - chroma) * (1.0 - 0.7 * skin);
	}

	r = luma + (r - luma) * factor;
	g = luma + (g - luma) * factor;
	b = luma + (b - luma) * factor;

	if (luma >= 1.0)
	{
		*ro = 1.0;
		*go = 1.0;
		*bo = 1.0;
		return;
	}
	if (luma <= 0.0)
	{
		*ro = 0.0;
		*go = 0.0;
		*bo = 0.0;
		return;
	}

	double fit = 1.0;
	const double channels[3] = {r, g, b};
	for (int i = 0; i < 3; ++i)
	{
		const double c = channels[i];
		if (c > 1.0)
		{
			fit = min_d(fit, (1.0 - luma) / (c - luma));
		}
		else if (c < 0.0)
		{
			fit = min_d(fit, luma / (luma - c));
		}
	}

	*ro = luma + (r - luma) * fit;
	*go = luma + (g - luma) * fit;
	*bo = luma + (b - luma) * fit;
}

void draw_grade_pixel(float* r, float* g, float* b, const draw_transform* t)
{
	grade_rgb_f(r, g, b, t);
}

void draw_grade_pixel_d(double* r, double* g, double* b, const draw_grade* grade)
{
	grade_rgb_d(r, g, b, grade);
}

// A monotone cubic through five knots that rise strictly, fitted as Fritsch and Carlson's: it never overshoots a knot,
// so the curve neither folds back nor runs past black or white between knots.
typedef struct draw_monotone_curve
{
	double x[DRAW_MONOTONE_KNOTS];
	double y[DRAW_MONOTONE_KNOTS];
	double slope[DRAW_MONOTONE_KNOTS];
} draw_monotone_curve;

// A one-sided three-point estimate at an end, held to the monotone region.
static double end_slope(double h0, double h1, double d0, double d1)
{
	const double slope = ((2.0 * h0 + h1) * d0 - h0 * d1) / (h0 + h1);
	if (slope * d0 <= 0.0)
	{
		return 0.0;
	}
	if (d0 * d1 <= 0.0 && fabs(slope) > fabs(3.0 * d0))
	{
		return 3.0 * d0;
	}
	return slope;
}

static void monotone_fit(draw_monotone_curve* m)
{
	double h[DRAW_MONOTONE_KNOTS - 1];
	double d[DRAW_MONOTONE_KNOTS - 1];
	for (int i = 0; i < DRAW_MONOTONE_KNOTS - 1; ++i)
	{
		h[i] = m->x[i + 1] - m->x[i];
		d[i] = (m->y[i + 1] - m->y[i]) / h[i];
	}
	for (int i = 1; i < DRAW_MONOTONE_KNOTS - 1; ++i)
	{
		if (d[i - 1] * d[i] <= 0.0)
		{
			continue;
		}
		const double w1 = 2.0 * h[i] + h[i - 1];
		const double w2 = h[i] + 2.0 * h[i - 1];
		m->slope[i] = (w1 + w2) / (w1 / d[i - 1] + w2 / d[i]);
	}
	m->slope[0] = end_slope(h[0], h[1], d[0], d[1]);
	m->slope[DRAW_MONOTONE_KNOTS - 1] = end_slope(h[DRAW_MONOTONE_KNOTS - 2], h[DRAW_MONOTONE_KNOTS - 3],
	                                              d[DRAW_MONOTONE_KNOTS - 2], d[DRAW_MONOTONE_KNOTS - 3]);
}

static double monotone_eval(const draw_monotone_curve* m, double x)
{
	if (x <= m->x[0])
	{
		return m->y[0];
	}
	if (x >= m->x[DRAW_MONOTONE_KNOTS - 1])
	{
		return m->y[DRAW_MONOTONE_KNOTS - 1];
	}
	size_t k = 0;
	while (x > m->x[k + 1])
	{
		++k;
	}
	const double h = m->x[k + 1] - m->x[k];
	const double t = (x - m->x[k]) / h;
	const double t2 = t * t;
	const double t3 = t2 * t;
	return (2.0 * t3 - 3.0 * t2 + 1.0) * m->y[k] + (t3 - 2.0 * t2 + t) * h * m->slope[k] +
	       (-2.0 * t3 + 3.0 * t2) * m->y[k + 1] + (t3 - t2) * h * m->slope[k + 1];
}

// The steepness k of the tanh S-curve whose slope at its pivot is c, for c above one: k / tanh(k) = c.
static double contrast_steepness(double c)
{
	double low = 0.0;
	double high = 40.0;
	for (int i = 0; i < 64; ++i)
	{
		const double k = (low + high) * 0.5;
		if (k / tanh(k) < c)
		{
			low = k;
		}
		else
		{
			high = k;
		}
	}
	return (low + high) * 0.5;
}

void draw_grade_identity(draw_grade* g)
{
	for (int32_t i = 0; i < DRAW_GRADE_CURVE_LEN; ++i)
	{
		g->curve[i] = (double)i / (double)(DRAW_GRADE_CURVE_LEN - 1);
	}
	g->saturation = 1.0;
	g->vibrance = 0.0;
	g->red_gain = 1.0;
	g->green_gain = 1.0;
	g->blue_gain = 1.0;
}

void draw_grade_set(draw_grade* g, double vibrance, double saturation, double darks, double midtones, double lights,
                    double contrast, double brightness, double temperature, double tint)
{
	vibrance = clamp_d(vibrance, -1.0, 1.0);
	saturation = clamp_d(saturation, -1.0, 1.0);
	darks = clamp_d(darks, -1.0, 1.0);
	midtones = clamp_d(midtones, -1.0, 1.0);
	lights = clamp_d(lights, -1.0, 1.0);
	contrast = clamp_d(contrast, -1.0, 1.0);
	brightness = clamp_d(brightness, -1.0, 1.0);
	temperature = clamp_d(temperature, -1.0, 1.0);
	tint = clamp_d(tint, -1.0, 1.0);

	g->saturation = 1.0 + saturation;
	g->vibrance = vibrance;

	// Temperature runs from blue to amber and tint from green to magenta. The gains are scaled together so a neutral
	// keeps its luma.
	const double red = 1.0 + 0.2 * temperature + 0.1 * tint;
	const double green = 1.0 - 0.2 * tint;
	const double blue = 1.0 - 0.2 * temperature + 0.1 * tint;
	const double neutral = 1.0 / (0.2126 * red + 0.7152 * green + 0.0722 * blue);
	g->red_gain = red * neutral;
	g->green_gain = green * neutral;
	g->blue_gain = blue * neutral;

	draw_monotone_curve shape = {
		.x = {0.0, 0.2, 0.5, 0.8, 1.0},
		.y = {0.0, 0.2 + darks * 0.1, 0.5 + midtones * 0.1, 0.8 + lights * 0.1, 1.0},
	};
	monotone_fit(&shape);
	const double steepness = fabs(contrast) > 1e-9 ? contrast_steepness(exp2(fabs(contrast))) : 0.0;
	const double steepness_tanh = tanh(steepness);
	const double lift = exp(1.2 * brightness) - 1.0;

	for (int32_t i = 0; i < DRAW_GRADE_CURVE_LEN; ++i)
	{
		double v = monotone_eval(&shape, (double)i / (double)(DRAW_GRADE_CURVE_LEN - 1));
		if (steepness > 0.0)
		{
			v = contrast > 0.0 ? 0.5 + 0.5 * tanh(steepness * (2.0 * v - 1.0)) / steepness_tanh
			                   : 0.5 + 0.5 * atanh((2.0 * v - 1.0) * steepness_tanh) / steepness;
		}
		v = v * (1.0 + lift) / (1.0 + lift * v);
		g->curve[i] = clamp_d(v, 0.0, 1.0);
	}
}

void draw_grade_transform(const draw_grade* g, draw_transform* t)
{
	for (int32_t i = 0; i < DRAW_TRANSFORM_CURVE_LEN; ++i)
	{
		t->curve[i] = (float)draw_grade_tone(g, (double)i / (double)(DRAW_TRANSFORM_CURVE_LEN - 1));
	}
	t->saturation = (float)g->saturation;
	t->vibrance = (float)g->vibrance;
	t->red_gain = (float)g->red_gain;
	t->green_gain = (float)g->green_gain;
	t->blue_gain = (float)g->blue_gain;
	t->has_color_changes = true;
}

double draw_grade_tone(const draw_grade* g, double x)
{
	const double position = clamp_d(x, 0.0, 1.0) * (double)(DRAW_GRADE_CURVE_LEN - 1);
	const int32_t index = min_i32((int32_t)position, DRAW_GRADE_CURVE_LEN - 2);
	return g->curve[index] + (g->curve[index + 1] - g->curve[index]) * (position - (double)index);
}

// Rounds halves away from zero, and answers zero for a value that is not normal.
static int32_t round_int(double d)
{
	if (!isnormal(d))
	{
		return 0;
	}
	return (int32_t)round(d);
}

static uint8_t from_unit8(double v)
{
	return (uint8_t)clamp_i32(round_int(v * 255.0), 0, 255);
}

static uint16_t from_unit16(double v)
{
	return (uint16_t)clamp_i32(round_int(v * 65535.0), 0, 65535);
}

// One packed pixel of a row, graded: the fourth byte is copied as it is.
static void grade_packed_pixel(const uint8_t* from, uint8_t* to, const draw_grade* grade)
{
	double r = (double)from[2] / 255.0;
	double g = (double)from[1] / 255.0;
	double b = (double)from[0] / 255.0;
	grade_rgb_d(&r, &g, &b, grade);
	to[0] = from_unit8(b);
	to[1] = from_unit8(g);
	to[2] = from_unit8(r);
	to[3] = from[3];
}

// One wide pixel of a row, graded at its own sixteen bits; the fourth channel is copied as it is.
static void grade_wide_pixel(const uint8_t* from, uint8_t* to, const draw_grade* grade)
{
	double r = (double)load16(from + 0) / 65535.0;
	double g = (double)load16(from + 2) / 65535.0;
	double b = (double)load16(from + 4) / 65535.0;
	grade_rgb_d(&r, &g, &b, grade);
	store16(to + 0, from_unit16(r));
	store16(to + 2, from_unit16(g));
	store16(to + 4, from_unit16(b));
	store16(to + 6, load16(from + 6));
}

dd_status draw_grade_apply(const draw_grade* g, dd_image_view src, dd_image_slice dst)
{
	if (g == NULL || src.pixels == NULL || src.width < 1 || src.height < 1 || dst.pixels == NULL)
	{
		return DD_INVALID_ARGUMENT;
	}
	const bool wide = draw_pixel_is_wide(src.format);
	if (!wide && !draw_pixel_is_packed(src.format))
	{
		return DD_INVALID_ARGUMENT;
	}
	if (dst.format != src.format || dst.width != src.width || dst.height != src.height)
	{
		return DD_INVALID_ARGUMENT;
	}
	const size_t pixel_bytes = wide ? 8 : 4;
	size_t row;
	if (!dd_mul_size((size_t)src.width, pixel_bytes, &row))
	{
		return DD_INVALID_ARGUMENT;
	}
	if (src.stride < 0 || (size_t)src.stride < row || dst.stride < 0 || (size_t)dst.stride < row)
	{
		return DD_INVALID_ARGUMENT;
	}
	if (wide)
	{
		for (int32_t y = 0; y < src.height; ++y)
		{
			const uint8_t* from = src.pixels + (ptrdiff_t)y * src.stride;
			uint8_t* to = dst.pixels + (ptrdiff_t)y * dst.stride;
			for (int32_t x = 0; x < src.width; ++x, from += 8, to += 8)
			{
				grade_wide_pixel(from, to, g);
			}
		}
	}
	else
	{
		for (int32_t y = 0; y < src.height; ++y)
		{
			const uint8_t* from = src.pixels + (ptrdiff_t)y * src.stride;
			uint8_t* to = dst.pixels + (ptrdiff_t)y * dst.stride;
			for (int32_t x = 0; x < src.width; ++x, from += 4, to += 4)
			{
				grade_packed_pixel(from, to, g);
			}
		}
	}
	return DD_OK;
}
