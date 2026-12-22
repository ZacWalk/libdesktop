// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: UI_CHART: records bound to it - each value field a series, a time field its x or else each record's
// position, open, high, low and close for candles - drawn as a line, an area, bars, candles with their overlays and
// volume, a pie, a histogram, a timeline of spans in lanes, or a spectrum of levels; with axes, a legend, a crosshair
// and its readout, and a minimap of the whole below, in which a drag moves what shows. The records are read in place -
// a ring buffer's oldest first, as sys-mate's histories are - and nothing is kept of them but the window of x that
// shows and the key under the pointer. The records are in the order of their x. Zoom and pan move the window; a press
// selects the record under it.

#include "controls_internal.h"

#include <math.h>

enum
{
	CHART_SERIES = UI_SERIES, /* the value fields drawn, each a series */
	CHART_TICKS = 16,         /* the most ticks an axis labels */
	CHART_RECORDS = 32,       /* the most records the snapshot lists */
	CHART_TEXT = 96,          /* a label's bytes */
	CHART_READOUT = 320,      /* the readout's bytes */
	CHART_ARC = 96,           /* the most points one slice of a pie is drawn with */
	CHART_LANES = 64          /* the most lanes a timeline has */
};

enum
{
	CHART_DRAG_NONE = 0,
	CHART_DRAG_PAN = 1,    /* what shows is panned */
	CHART_DRAG_MAP = 2,    /* the minimap's window is dragged */
	CHART_DRAG_PRESSED = 3 /* pressed, not yet moved far enough to be a drag: its release selects */
};

static const float chart_pad = 4.0f;          /* round the chart, in dips */
static const float chart_gap = 6.0f;          /* between the plot and its labels */
static const float chart_map_height = 32.0f;  /* the minimap */
static const float chart_stroke = 1.5f;       /* a series' line */
static const float chart_y_room = 40.0f;      /* the least height a y tick takes */
static const float chart_x_room = 96.0f;      /* the width an x label takes */
static const float chart_lift = 6.0f;         /* how far the slice under the pointer stands out */
static const float chart_mark = 6.0f;         /* a line's point, as the snapshot gives it */
static const float chart_legend_room = 96.0f; /* the least a pie's legend takes beside it */
static const float chart_natural_width = 320.0f;
static const float chart_natural_height = 160.0f;
static const float chart_notch = 48.0f; /* a notch of the wheel, in dips: a fifth of a doubling of zoom */
static const double chart_pi = 3.14159265358979323846;
static const double chart_tiny = 1e-300;

/* What the snapshot calls each style. */
static const dd_string chart_names[] = {DD_STR("line chart"),   DD_STR("area chart"), DD_STR("bar chart"),
                                        DD_STR("candle chart"), DD_STR("pie chart"),  DD_STR("histogram"),
                                        DD_STR("timeline"),     DD_STR("spectrum")};

/* The steps a time axis is ticked by, in seconds. */
static const double chart_time_steps[] = {1.0,      2.0,      5.0,       10.0,      15.0,      30.0,
                                          60.0,     120.0,    300.0,     600.0,     900.0,     1800.0,
                                          3600.0,   7200.0,   10800.0,   21600.0,   43200.0,   86400.0,
                                          172800.0, 604800.0, 2592000.0, 7776000.0, 31536000.0};

static dd_string chart_empty(void)
{
	return dd_string_make(NULL, 0);
}

/* ---- The records ---------------------------------------------------------------------------------------------- */

/* The fields a chart reads, found once for each call. */
typedef struct chart_data
{
	const ui_binding* b;
	uint32_t count;                       /* the positions bound */
	uint32_t series;                      /* the value fields */
	const ui_field* values[CHART_SERIES]; /* each a series */
	const ui_field* time;                 /* x, where it is time; null: positions */
	const ui_field* time_end;             /* a timeline span's end; null: its start and its first value, in seconds */
	const ui_field* open;
	const ui_field* high;
	const ui_field* low;
	const ui_field* close;
	const ui_field* volume;
	const ui_field* title;
	const ui_field* color;
	const ui_field* group;
	const ui_field* state;
} chart_data;

static chart_data chart_data_of(const ui_binding* b)
{
	chart_data cd;
	uint32_t i;
	memset(&cd, 0, sizeof cd);
	cd.b = b;
	if (b->fields == NULL)
	{
		return cd;
	}
	/* An empty ring, before its first sample, is bound as any other: its fields are found, and it has no positions. */
	cd.count = b->records != NULL && b->count != 0 ? ui_binding_count(b) : 0;
	for (i = 0; i < (uint32_t)CHART_SERIES; ++i)
	{
		const ui_field* f = ui_binding_field(b, (uint32_t)UI_USE_VALUE, i);
		if (f == NULL)
		{
			break;
		}
		cd.values[i] = f;
		cd.series = i + 1;
	}
	cd.time = ui_binding_field(b, (uint32_t)UI_USE_TIME, 0);
	cd.time_end = ui_binding_field(b, (uint32_t)UI_USE_TIME, 1);
	cd.open = ui_binding_field(b, (uint32_t)UI_USE_OPEN, 0);
	cd.high = ui_binding_field(b, (uint32_t)UI_USE_HIGH, 0);
	cd.low = ui_binding_field(b, (uint32_t)UI_USE_LOW, 0);
	cd.close = ui_binding_field(b, (uint32_t)UI_USE_CLOSE, 0);
	cd.volume = ui_binding_field(b, (uint32_t)UI_USE_VOLUME, 0);
	cd.title = ui_binding_field(b, (uint32_t)UI_USE_TITLE, 0);
	cd.color = ui_binding_field(b, (uint32_t)UI_USE_COLOR, 0);
	cd.group = ui_binding_field(b, (uint32_t)UI_USE_GROUP, 0);
	cd.state = ui_binding_field(b, (uint32_t)UI_USE_STATE, 0);
	return cd;
}

static uint8_t* chart_record(const chart_data* cd, uint32_t pos)
{
	return ui_binding_at(cd->b, ui_binding_record(cd->b, pos));
}

static uint64_t chart_key(const chart_data* cd, uint32_t pos)
{
	return ui_record_key(cd->b, chart_record(cd, pos));
}

/* A position's x: its time, or the position itself. */
static double chart_x(const chart_data* cd, uint32_t pos)
{
	if (cd->time != NULL)
	{
		return (double)ui_field_i64(cd->time, chart_record(cd, pos));
	}
	return (double)pos;
}

/* A timeline span's end. */
static double chart_end(const chart_data* cd, uint32_t pos)
{
	const uint8_t* rec = chart_record(cd, pos);
	if (cd->time_end != NULL)
	{
		return (double)ui_field_i64(cd->time_end, rec);
	}
	return chart_x(cd, pos) + (cd->series > 0 ? ui_field_f64(cd->values[0], rec) : 0.0);
}

/* The first position whose x is at least x. */
static uint32_t chart_lower(const chart_data* cd, double x)
{
	uint32_t lo = 0;
	uint32_t hi = cd->count;
	while (lo < hi)
	{
		const uint32_t mid = lo + (hi - lo) / 2;
		if (chart_x(cd, mid) < x)
		{
			lo = mid + 1;
		}
		else
		{
			hi = mid;
		}
	}
	return lo;
}

/* The position whose x is nearest x, or UINT32_MAX where none is bound. */
static uint32_t chart_nearest(const chart_data* cd, double x)
{
	uint32_t pos;
	if (cd->count == 0)
	{
		return UINT32_MAX;
	}
	pos = chart_lower(cd, x);
	if (pos >= cd->count)
	{
		return cd->count - 1;
	}
	if (pos > 0 && fabs(x - chart_x(cd, pos - 1)) <= fabs(chart_x(cd, pos) - x))
	{
		return pos - 1;
	}
	return pos;
}

/* The position of key, the hint first, or UINT32_MAX. */
static uint32_t chart_find(const chart_data* cd, uint64_t key, uint32_t hint)
{
	if (key == 0 || cd->count == 0)
	{
		return UINT32_MAX;
	}
	return ui_binding_find(cd->b, key, hint);
}

static uint32_t chart_style(const ui_def* d)
{
	return d->style <= (uint16_t)UI_CHART_SPECTRUM ? (uint32_t)d->style : (uint32_t)UI_CHART_LINE;
}

/* Bars, candles and a histogram give each record a slot of x, centred on its x. */
static bool chart_slotted(uint32_t style)
{
	return style == (uint32_t)UI_CHART_BAR || style == (uint32_t)UI_CHART_CANDLE ||
	       style == (uint32_t)UI_CHART_HISTOGRAM;
}

/* A pie and a spectrum show every record, with no axis to zoom along. */
static bool chart_zooms(uint32_t style)
{
	return style != (uint32_t)UI_CHART_PIE && style != (uint32_t)UI_CHART_SPECTRUM;
}

/* A series' colour: its field's, or the theme's in turn. */
static ui_color chart_series_color(const ui_ctx* c, const ui_field* f, uint32_t i)
{
	return f != NULL && f->color != 0 ? f->color : c->theme->series[i % (uint32_t)UI_SERIES];
}

/* A field's name, as a series or a column is called: its string, else its text. */
static dd_string chart_field_name(const ui_ctx* c, const ui_field* f)
{
	if (f == NULL)
	{
		return chart_empty();
	}
	return f->label != 0 ? ui_ctx_string(c, f->label) : f->text;
}

/* ---- The window of x, and of y -------------------------------------------------------------------------------- */

/* All of x the records span: a slot's half more at each end where they are slotted, a timeline's spans whole. */
static void chart_data_range(const chart_data* cd, uint32_t style, double* lo, double* hi, double* slot)
{
	uint32_t pos;
	*lo = 0.0;
	*hi = 1.0;
	*slot = 1.0;
	if (cd->count == 0)
	{
		return;
	}
	if (style == (uint32_t)UI_CHART_TIMELINE)
	{
		*lo = chart_x(cd, 0);
		*hi = chart_end(cd, 0);
		for (pos = 1; pos < cd->count; ++pos)
		{
			*lo = fmin(*lo, chart_x(cd, pos));
			*hi = fmax(*hi, chart_end(cd, pos));
		}
		*slot = 0.0;
	}
	else
	{
		*lo = chart_x(cd, 0);
		*hi = chart_x(cd, cd->count - 1);
		if (cd->count > 1 && *hi > *lo)
		{
			*slot = (*hi - *lo) / (double)(cd->count - 1);
		}
		if (chart_slotted(style))
		{
			*lo -= *slot * 0.5;
			*hi += *slot * 0.5;
		}
	}
	if (!(*hi > *lo))
	{
		*lo -= 0.5;
		*hi += 0.5;
	}
}

static double chart_log(double y)
{
	return log10(y > chart_tiny ? y : chart_tiny);
}

/* The lowest and highest values of [first, last), every series - a candle's low and high - and the zero bars and areas
   stand on. False where there is none. */
static bool chart_scan(const chart_data* cd, uint32_t style, uint32_t first, uint32_t last, bool log, double* lo,
                       double* hi)
{
	bool any = false;
	uint32_t pos;
	uint32_t i;
	*lo = 0.0;
	*hi = 0.0;
	for (pos = first; pos < last && pos < cd->count; ++pos)
	{
		const uint8_t* rec = chart_record(cd, pos);
		double v[CHART_SERIES + 2];
		uint32_t n = 0;
		for (i = 0; i < cd->series; ++i)
		{
			v[n] = ui_field_f64(cd->values[i], rec);
			n += 1;
		}
		if (style == (uint32_t)UI_CHART_CANDLE && cd->high != NULL && cd->low != NULL)
		{
			v[n] = ui_field_f64(cd->high, rec);
			v[n + 1] = ui_field_f64(cd->low, rec);
			n += 2;
		}
		for (i = 0; i < n; ++i)
		{
			if (!isfinite(v[i]) || (log && !(v[i] > 0.0)))
			{
				continue;
			}
			if (!any || v[i] < *lo)
			{
				*lo = v[i];
			}
			if (!any || v[i] > *hi)
			{
				*hi = v[i];
			}
			any = true;
		}
	}
	if (any && !log &&
	    (style == (uint32_t)UI_CHART_AREA || style == (uint32_t)UI_CHART_BAR || style == (uint32_t)UI_CHART_HISTOGRAM ||
	     style == (uint32_t)UI_CHART_SPECTRUM))
	{
		*lo = fmin(*lo, 0.0);
		*hi = fmax(*hi, 0.0);
	}
	return any;
}

/* A step of 1, 2, 2.5 or 5 times a power of ten near span over wanted. */
static double chart_nice_step(double span, double wanted)
{
	const double raw = span / (wanted > 1.0 ? wanted : 1.0);
	double magnitude;
	double f;
	if (!(raw > 0.0) || !isfinite(raw))
	{
		return 1.0;
	}
	magnitude = pow(10.0, floor(log10(raw)));
	f = raw / magnitude;
	f = f <= 1.0 ? 1.0 : (f <= 2.0 ? 2.0 : (f <= 2.5 ? 2.5 : (f <= 5.0 ? 5.0 : 10.0)));
	return f * magnitude;
}

/* The y that shows: the state's where it names it, the definition's where it fixes it, else what shows fitted, with a
   twentieth more at each end - from zero for what stands on it - and, logarithmic, whole decades. In log10 where
   log. */
static void chart_y_range(const ui_chart_state* s, const ui_def* d, const chart_data* cd, uint32_t style,
                          uint32_t first, uint32_t last, bool log, double* lo, double* hi)
{
	double a;
	double b;
	if (s->y_max > s->y_min)
	{
		a = s->y_min;
		b = s->y_max;
	}
	else if (d->max > d->min)
	{
		a = d->min;
		b = d->max;
	}
	else
	{
		if (!chart_scan(cd, style, first, last, log, &a, &b))
		{
			a = log ? 1.0 : 0.0;
			b = log ? 10.0 : 1.0;
		}
		if (style == (uint32_t)UI_CHART_SPECTRUM)
		{
			a = fmin(a, 0.0);
			b = fmax(b, 1.0);
		}
		else if (log)
		{
			a = pow(10.0, floor(chart_log(a)));
			b = pow(10.0, ceil(chart_log(b)));
		}
		else
		{
			const double span = b > a ? b - a : (fabs(b) > 0.0 ? fabs(b) * 0.1 : 1.0);
			const bool floor_zero = a == 0.0 && style != (uint32_t)UI_CHART_LINE && style != (uint32_t)UI_CHART_CANDLE;
			if (!floor_zero)
			{
				a -= span * 0.05;
			}
			b += span * 0.05;
			if (!(b > a))
			{
				b = a + 1.0;
			}
		}
	}
	if (log)
	{
		a = chart_log(a);
		b = chart_log(b);
		if (!(b > a))
		{
			b = a + 1.0;
		}
	}
	*lo = a;
	*hi = b;
}

/* ---- Where it lies -------------------------------------------------------------------------------------------- */

/* Ticks along an axis: from first, step apart. */
typedef struct chart_ticks
{
	double first;
	double step;
	uint32_t count;
	uint32_t digits; /* the decimals a label takes */
} chart_ticks;

static chart_ticks chart_ticks_of(double lo, double hi, double wanted, bool integral)
{
	chart_ticks t;
	double step = chart_nice_step(hi - lo, wanted);
	double n;
	memset(&t, 0, sizeof t);
	if (integral && step < 1.0)
	{
		step = 1.0;
	}
	t.step = step;
	t.first = ceil(lo / step - 1e-9) * step;
	n = floor((hi - t.first) / step + 1e-9) + 1.0;
	t.count = n > 0.0 ? (uint32_t)fmin(n, (double)CHART_TICKS) : 0;
	t.digits = step >= 1.0 ? 0 : (uint32_t)fmin(ceil(-log10(step) - 1e-9), 9.0);
	return t;
}

/* A time axis's ticks: the shortest step of the steps that leaves each label its room. */
static chart_ticks chart_time_ticks(double lo, double hi, double wanted)
{
	const size_t steps = sizeof chart_time_steps / sizeof chart_time_steps[0];
	const double want = (hi - lo) / (wanted > 1.0 ? wanted : 1.0);
	chart_ticks t;
	size_t i;
	double n;
	memset(&t, 0, sizeof t);
	t.step = chart_time_steps[steps - 1];
	for (i = 0; i < steps; ++i)
	{
		if (chart_time_steps[i] >= want)
		{
			t.step = chart_time_steps[i];
			break;
		}
	}
	if (want > t.step)
	{
		t.step = ceil(want / t.step) * t.step;
	}
	t.first = ceil(lo / t.step) * t.step;
	n = floor((hi - t.first) / t.step) + 1.0;
	t.count = n > 0.0 ? (uint32_t)fmin(n, (double)CHART_TICKS) : 0;
	return t;
}

/* The chart laid out, in the view's dips. */
typedef struct chart_layout
{
	ld_rectf inner;  /* the control, its pad taken */
	ld_rectf plot;   /* where the records are drawn */
	ld_rectf y_axis; /* the y labels, right of the plot; empty: none */
	ld_rectf x_axis; /* the x labels, below it; empty: none */
	ld_rectf map;    /* the minimap; empty: none */
	ld_rectf legend; /* the series' names, above it - beside a pie; empty: none */
	double x_lo;     /* the x that shows */
	double x_hi;
	double data_lo; /* all of x */
	double data_hi;
	double slot; /* the x one record takes */
	double y_lo; /* the y that shows: log10 where log */
	double y_hi;
	chart_ticks y_ticks;
	uint32_t first; /* the positions drawn: [first, last), one past each edge where there is one */
	uint32_t last;
	uint32_t style;
	bool log;
	bool zoomed; /* less than all of x shows */
} chart_layout;

/* A y label: the value of a tick, in its axis's terms. */
static void chart_format_y(const chart_layout* l, double v, ld_string_buf* out)
{
	if (l->log)
	{
		const double value = pow(10.0, v);
		ui_format_number(value, v < 0.0 ? (uint32_t)fmin(-floor(v), 9.0) : 0u, out);
		return;
	}
	ui_format_number(fabs(v) < l->y_ticks.step * 1e-6 ? 0.0 : v, l->y_ticks.digits, out);
}

static float chart_text_width(ui_ctx* c, dd_string text)
{
	return ui_text_size(c, UI_FACE_SMALL, text, INFINITY, false).width;
}

static chart_layout chart_lay_out(ui_ctx* c, const ui_def* d, const ui_chart_state* s, const chart_data* cd)
{
	chart_layout l;
	const float line = ui_text_line_height(c, UI_FACE_SMALL);
	float top;
	float bottom;
	float right = 0.0f;
	const bool axes = (d->flags & UI_CHART_HIDE_AXES) == 0;
	memset(&l, 0, sizeof l);
	l.style = chart_style(d);
	l.log = s->log_scale != 0 && l.style != (uint32_t)UI_CHART_PIE && l.style != (uint32_t)UI_CHART_TIMELINE;
	l.inner = ui_rectf_inset(ui_ctx_control(c)->bounds, chart_pad);
	l.plot = l.inner;
	l.first = 0;
	l.last = cd->count;
	if (l.style == (uint32_t)UI_CHART_PIE)
	{
		const float side = ui_minf(l.inner.width, l.inner.height);
		if (l.inner.width - side >= chart_legend_room)
		{
			l.plot = ui_rectf(l.inner.x, l.inner.y + (l.inner.height - side) * 0.5f, side, side);
			l.legend = ui_rectf(l.inner.x + side + chart_gap, l.inner.y, l.inner.width - side - chart_gap,
			                    l.inner.height);
		}
		else
		{
			l.plot = ui_rectf(l.inner.x + (l.inner.width - side) * 0.5f, l.inner.y + (l.inner.height - side) * 0.5f,
			                  side, side);
		}
		return l;
	}
	if (l.style == (uint32_t)UI_CHART_SPECTRUM)
	{
		chart_y_range(s, d, cd, l.style, 0, cd->count, l.log, &l.y_lo, &l.y_hi);
		return l;
	}
	chart_data_range(cd, l.style, &l.data_lo, &l.data_hi, &l.slot);
	l.x_lo = l.data_lo;
	l.x_hi = l.data_hi;
	if (s->x_last > s->x_first && (s->x_first > l.data_lo || s->x_last < l.data_hi))
	{
		l.x_lo = s->x_first;
		l.x_hi = s->x_last;
		l.zoomed = true;
	}
	if (l.style != (uint32_t)UI_CHART_TIMELINE && cd->count != 0)
	{
		l.first = chart_lower(cd, l.x_lo);
		l.last = chart_lower(cd, l.x_hi);
		if (l.last < cd->count && chart_x(cd, l.last) <= l.x_hi)
		{
			l.last += 1;
		}
		/* One record past each edge, so that a line runs on to the edge rather than stopping short of it. */
		if (l.first > 0)
		{
			l.first -= 1;
		}
		if (l.last < cd->count)
		{
			l.last += 1;
		}
	}
	top = l.inner.y;
	bottom = l.inner.y + l.inner.height;
	if (cd->series >= 2 || (l.style == (uint32_t)UI_CHART_CANDLE && cd->series >= 1))
	{
		l.legend = ui_rectf(l.inner.x, top, l.inner.width, line);
		top += line + chart_gap * 0.5f;
	}
	if (s->minimap != 0)
	{
		l.map = ui_rectf(l.inner.x, bottom - chart_map_height, l.inner.width, chart_map_height);
		bottom -= chart_map_height + chart_gap * 0.5f;
	}
	if (axes)
	{
		l.x_axis = ui_rectf(l.inner.x, bottom - line, l.inner.width, line);
		bottom -= line + chart_gap * 0.5f;
	}
	if (l.style != (uint32_t)UI_CHART_TIMELINE)
	{
		chart_y_range(s, d, cd, l.style, l.first, l.last, l.log, &l.y_lo, &l.y_hi);
	}
	if (axes && l.style != (uint32_t)UI_CHART_TIMELINE)
	{
		/* The y labels take the room their widest asks, right of the plot. */
		uint8_t storage[CHART_TEXT];
		uint32_t i;
		l.y_ticks = l.log ? chart_ticks_of(l.y_lo, l.y_hi, (double)((bottom - top) / chart_y_room), true)
		                  : chart_ticks_of(l.y_lo, l.y_hi, (double)((bottom - top) / chart_y_room), false);
		for (i = 0; i < l.y_ticks.count; ++i)
		{
			ld_string_buf buf = ld_string_buf_make(dd_slice_u8_make(storage, sizeof storage));
			chart_format_y(&l, l.y_ticks.first + (double)i * l.y_ticks.step, &buf);
			right = ui_maxf(right, chart_text_width(c, ld_string_buf_text(&buf)));
		}
		right += chart_gap;
		l.y_axis = ui_rectf(l.inner.x + l.inner.width - right, top, right, bottom - top);
	}
	l.plot = ui_rectf(l.inner.x, top, ui_maxf(0.0f, l.inner.width - right), ui_maxf(0.0f, bottom - top));
	l.x_axis.width = l.plot.width;
	if (!ld_rectf_is_empty(l.legend))
	{
		l.legend.width = l.plot.width;
	}
	return l;
}

/* x and y as the plot's dips, and back. */
static float chart_px_x(const chart_layout* l, double x)
{
	const double span = l->x_hi - l->x_lo;
	return (float)((double)l->plot.x + (span > 0.0 ? (x - l->x_lo) / span : 0.5) * (double)l->plot.width);
}

static double chart_x_at(const chart_layout* l, float dips)
{
	const double width = (double)l->plot.width;
	return l->x_lo + (width > 0.0 ? (double)(dips - l->plot.x) / width : 0.0) * (l->x_hi - l->x_lo);
}

static float chart_px_y(const chart_layout* l, double y)
{
	const double v = l->log ? chart_log(y) : y;
	const double span = l->y_hi - l->y_lo;
	return (float)((double)(l->plot.y + l->plot.height) -
	               (span > 0.0 ? (v - l->y_lo) / span : 0.5) * (double)l->plot.height);
}

/* The y bars and areas stand on: zero, held to what shows. */
static float chart_base_y(const chart_layout* l)
{
	if (l->log)
	{
		return l->plot.y + l->plot.height;
	}
	return ui_clampf(chart_px_y(l, 0.0), l->plot.y, l->plot.y + l->plot.height);
}

/* A slot's width in dips. */
static float chart_slot_width(const chart_layout* l)
{
	const double span = l->x_hi - l->x_lo;
	return span > 0.0 ? (float)(l->slot / span * (double)l->plot.width) : l->plot.width;
}

/* A gap elsewhere in the series must not let a candle crowd its neighbours. */
static float chart_candle_slot(const chart_data* cd, const chart_layout* l, uint32_t pos, double x, float nominal)
{
	if (cd->time == NULL)
	{
		return nominal;
	}
	double slot = l->slot;
	if (pos > 0)
	{
		slot = fmin(slot, x - chart_x(cd, pos - 1));
	}
	if (pos + 1 < cd->count)
	{
		slot = fmin(slot, chart_x(cd, pos + 1) - x);
	}
	return nominal * (float)(fmax(0.0, slot) / l->slot);
}

/* A value in its axis's terms - log10 where log - as the plot's dips. */
static float chart_axis_y(const chart_layout* l, double v)
{
	const double span = l->y_hi - l->y_lo;
	return (float)((double)(l->plot.y + l->plot.height) -
	               (span > 0.0 ? (v - l->y_lo) / span : 0.5) * (double)l->plot.height);
}

/* ---- Where each record lies ----------------------------------------------------------------------------------- */

/* A timeline's lanes: its group field's largest value and one, to CHART_LANES; one where it has none. */
static uint32_t chart_lanes(const chart_data* cd)
{
	uint32_t lanes = 1;
	uint32_t pos;
	if (cd->group == NULL)
	{
		return 1;
	}
	for (pos = 0; pos < cd->count; ++pos)
	{
		const uint64_t g = ui_field_u64(cd->group, chart_record(cd, pos));
		if (g >= (uint64_t)lanes)
		{
			lanes = g >= (uint64_t)CHART_LANES - 1 ? (uint32_t)CHART_LANES : (uint32_t)g + 1;
		}
	}
	return lanes;
}

static uint32_t chart_lane_of(const chart_data* cd, uint32_t pos, uint32_t lanes)
{
	uint64_t g;
	if (cd->group == NULL)
	{
		return 0;
	}
	g = ui_field_u64(cd->group, chart_record(cd, pos));
	return g < (uint64_t)lanes ? (uint32_t)g : lanes - 1;
}

/* A timeline span's rectangle: at least a dip wide, in its lane. */
static ld_rectf chart_span_rect(const chart_layout* l, double start, double end, uint32_t lane, uint32_t lanes)
{
	const float lane_height = lanes > 0 ? l->plot.height / (float)lanes : l->plot.height;
	const float left = chart_px_x(l, start);
	const float right = ui_maxf(left + 1.0f, chart_px_x(l, end));
	return ui_rectf(left, l->plot.y + lane_height * (float)lane + 1.0f, right - left,
	                ui_maxf(1.0f, lane_height - 2.0f));
}

/* A record's colour on a pie or a timeline: its colour field's, else the theme's series in turn. */
static ui_color chart_record_color(const ui_ctx* c, const chart_data* cd, const uint8_t* rec, uint32_t turn)
{
	if (cd->color != NULL)
	{
		const ui_color color = (ui_color)ui_field_u64(cd->color, rec);
		if (color != 0)
		{
			return color;
		}
	}
	return c->theme->series[turn % (uint32_t)UI_SERIES];
}

/* A pie: its centre and radius in dips, and the total of its first series' positive values. */
typedef struct chart_pie
{
	ld_pointf centre;
	float radius;
	double total;
} chart_pie;

static double chart_share(const chart_data* cd, uint32_t pos)
{
	const double v = cd->series > 0 ? ui_field_f64(cd->values[0], chart_record(cd, pos)) : 0.0;
	return isfinite(v) && v > 0.0 ? v : 0.0;
}

static chart_pie chart_pie_of(const chart_data* cd, const chart_layout* l)
{
	chart_pie pie;
	uint32_t pos;
	pie.centre = ui_pointf(l->plot.x + l->plot.width * 0.5f, l->plot.y + l->plot.height * 0.5f);
	pie.radius = ui_maxf(0.0f, ui_minf(l->plot.width, l->plot.height) * 0.5f - chart_lift);
	pie.total = 0.0;
	for (pos = 0; pos < cd->count; ++pos)
	{
		pie.total += chart_share(cd, pos);
	}
	return pie;
}

/* The angles a slice spans, in radians clockwise from the top. False for a slice of nothing. */
static bool chart_slice(const chart_data* cd, const chart_pie* pie, uint32_t pos, double* from, double* to)
{
	double before = 0.0;
	uint32_t i;
	if (!(pie->total > 0.0) || chart_share(cd, pos) <= 0.0)
	{
		return false;
	}
	for (i = 0; i < pos; ++i)
	{
		before += chart_share(cd, i);
	}
	*from = before / pie->total * 2.0 * chart_pi;
	*to = (before + chart_share(cd, pos)) / pie->total * 2.0 * chart_pi;
	return true;
}

static ld_pointf chart_on_circle(ld_pointf centre, float radius, double angle)
{
	return ui_pointf(centre.x + radius * (float)sin(angle), centre.y - radius * (float)cos(angle));
}

/* Where a record lies, in the view's dips: its bar, its candle, its slice's middle, its span, its point. */
static ld_rectf chart_record_bounds(const chart_data* cd, const chart_layout* l, uint32_t pos)
{
	const uint8_t* rec = chart_record(cd, pos);
	switch (l->style)
	{
	case UI_CHART_PIE:
	{
		const chart_pie pie = chart_pie_of(cd, l);
		double from = 0.0;
		double to = 0.0;
		ld_pointf at;
		if (!chart_slice(cd, &pie, pos, &from, &to))
		{
			return ui_rectf(pie.centre.x, pie.centre.y, 0.0f, 0.0f);
		}
		at = chart_on_circle(pie.centre, pie.radius * 0.6f, (from + to) * 0.5);
		return ui_rectf(at.x - 2.0f, at.y - 2.0f, 4.0f, 4.0f);
	}
	case UI_CHART_SPECTRUM:
	{
		const float width = cd->count > 0 ? l->plot.width / (float)cd->count : l->plot.width;
		const double v = cd->series > 0 ? ui_field_f64(cd->values[0], rec) : 0.0;
		const double span = l->y_hi - l->y_lo;
		const float level = span > 0.0 && isfinite(v) ? ui_clampf((float)((v - l->y_lo) / span), 0.0f, 1.0f) : 0.0f;
		const float height = ui_maxf(1.0f, level * l->plot.height);
		return ui_rectf(l->plot.x + width * (float)pos, l->plot.y + l->plot.height - height, width, height);
	}
	case UI_CHART_TIMELINE:
	{
		const uint32_t lanes = chart_lanes(cd);
		return chart_span_rect(l, chart_x(cd, pos), chart_end(cd, pos), chart_lane_of(cd, pos, lanes), lanes);
	}
	case UI_CHART_BAR:
	case UI_CHART_HISTOGRAM:
	case UI_CHART_CANDLE:
	{
		const float slot = chart_slot_width(l);
		const double at = chart_x(cd, pos);
		const float x = chart_px_x(l, at);
		const float width = l->style == (uint32_t)UI_CHART_CANDLE      ? chart_candle_slot(cd, l, pos, at, slot) * 0.7f
		                    : l->style == (uint32_t)UI_CHART_HISTOGRAM ? slot
		                                                               : slot * 0.8f;
		float top = chart_base_y(l);
		float bottom = top;
		uint32_t i;
		if (l->style == (uint32_t)UI_CHART_CANDLE && cd->high != NULL && cd->low != NULL)
		{
			top = chart_px_y(l, ui_field_f64(cd->high, rec));
			bottom = chart_px_y(l, ui_field_f64(cd->low, rec));
		}
		else
		{
			const uint32_t series = l->style == (uint32_t)UI_CHART_HISTOGRAM && cd->series > 1 ? 1 : cd->series;
			for (i = 0; i < series; ++i)
			{
				const float y = chart_px_y(l, ui_field_f64(cd->values[i], rec));
				top = ui_minf(top, y);
				bottom = ui_maxf(bottom, y);
			}
		}
		return ui_rectf(x - width * 0.5f, top, width, ui_maxf(1.0f, bottom - top));
	}
	case UI_CHART_LINE:
	case UI_CHART_AREA:
	default:
	{
		const float x = chart_px_x(l, chart_x(cd, pos));
		const float y = cd->series > 0 ? chart_px_y(l, ui_field_f64(cd->values[0], rec)) : chart_base_y(l);
		return ui_rectf(x - chart_mark * 0.5f, y - chart_mark * 0.5f, chart_mark, chart_mark);
	}
	}
}

/* The record under a point of the view: the slice it is in, the span, the spectrum's band, else the record nearest its
   x in the plot. UINT32_MAX for none. */
static uint32_t chart_hit(const chart_data* cd, const chart_layout* l, ld_pointf at)
{
	uint32_t pos;
	if (cd->count == 0)
	{
		return UINT32_MAX;
	}
	switch (l->style)
	{
	case UI_CHART_PIE:
	{
		const chart_pie pie = chart_pie_of(cd, l);
		const double dx = (double)(at.x - pie.centre.x);
		const double dy = (double)(at.y - pie.centre.y);
		double angle = atan2(dx, -dy);
		double before = 0.0;
		if (!(pie.total > 0.0) || sqrt(dx * dx + dy * dy) > (double)(pie.radius + chart_lift))
		{
			return UINT32_MAX;
		}
		if (angle < 0.0)
		{
			angle += 2.0 * chart_pi;
		}
		for (pos = 0; pos < cd->count; ++pos)
		{
			const double share = chart_share(cd, pos);
			before += share;
			if (share > 0.0 && angle < before / pie.total * 2.0 * chart_pi)
			{
				return pos;
			}
		}
		return UINT32_MAX;
	}
	case UI_CHART_SPECTRUM:
		if (!ld_rectf_contains(l->plot, at) || l->plot.width <= 0.0f)
		{
			return UINT32_MAX;
		}
		pos = (uint32_t)((at.x - l->plot.x) / l->plot.width * (float)cd->count);
		return pos < cd->count ? pos : cd->count - 1;
	case UI_CHART_TIMELINE:
	{
		const uint32_t lanes = chart_lanes(cd);
		if (!ld_rectf_contains(l->plot, at))
		{
			return UINT32_MAX;
		}
		for (pos = 0; pos < cd->count; ++pos)
		{
			const ld_rectf r = chart_span_rect(l, chart_x(cd, pos), chart_end(cd, pos), chart_lane_of(cd, pos, lanes),
			                                   lanes);
			if (ld_rectf_contains(ld_rectf_inflate(r, ui_sizef(0.0f, 1.0f)), at))
			{
				return pos;
			}
		}
		return UINT32_MAX;
	}
	default:
		if (!ld_rectf_contains(l->plot, at))
		{
			return UINT32_MAX;
		}
		return chart_nearest(cd, chart_x_at(l, at.x));
	}
}

/* ---- Words ---------------------------------------------------------------------------------------------------- */

/* What a record is called: its title, its time, or its position from one. */
static void chart_record_label(ui_ctx* c, const chart_data* cd, uint32_t pos, ld_string_buf* out)
{
	const uint8_t* rec = chart_record(cd, pos);
	if (cd->title != NULL)
	{
		ld_string_buf_add(out, ui_field_string(c, cd->b, cd->title, rec));
		return;
	}
	if (cd->time != NULL)
	{
		ui_format_time(c, ui_field_i64(cd->time, rec), (uint32_t)UI_TIME_DATE_TIME, out);
		return;
	}
	ld_string_buf_add_u64(out, (uint64_t)pos + 1);
}

static void chart_add_field(ui_ctx* c, const chart_data* cd, const ui_field* f, const uint8_t* rec, uint64_t key,
                            dd_string name, size_t start, ld_string_buf* out)
{
	if (f == NULL)
	{
		return;
	}
	if (out->len > start)
	{
		ld_string_buf_add(out, dd_string_cstr(", "));
	}
	if (name.len != 0)
	{
		ld_string_buf_add(out, name);
		ld_string_buf_add(out, dd_string_cstr(" "));
	}
	ui_field_format(c, cd->b, f, rec, key, out);
}

/* A record's values as a person reads them, added to out after its first start bytes: each series by its name, a
   candle's open, high, low and close, a span's ends. */
static void chart_record_values(ui_ctx* c, const chart_data* cd, uint32_t style, uint32_t pos, size_t start,
                                ld_string_buf* out)
{
	const uint8_t* rec = chart_record(cd, pos);
	const uint64_t key = ui_record_key(cd->b, rec);
	uint32_t i;
	if (style == (uint32_t)UI_CHART_CANDLE)
	{
		chart_add_field(c, cd, cd->open, rec, key, dd_string_cstr("open"), start, out);
		chart_add_field(c, cd, cd->high, rec, key, dd_string_cstr("high"), start, out);
		chart_add_field(c, cd, cd->low, rec, key, dd_string_cstr("low"), start, out);
		chart_add_field(c, cd, cd->close, rec, key, dd_string_cstr("close"), start, out);
		chart_add_field(c, cd, cd->volume, rec, key, dd_string_cstr("volume"), start, out);
	}
	else if (style == (uint32_t)UI_CHART_TIMELINE && cd->time != NULL)
	{
		chart_add_field(c, cd, cd->time, rec, key, dd_string_cstr("from"), start, out);
		chart_add_field(c, cd, cd->time_end, rec, key, dd_string_cstr("to"), start, out);
	}
	for (i = 0; i < cd->series; ++i)
	{
		chart_add_field(c, cd, cd->values[i], rec, key, chart_field_name(c, cd->values[i]), start, out);
	}
}

/* An x label: a time, or the record at a position by its title or its number. */
static void chart_x_label(ui_ctx* c, const chart_data* cd, const chart_ticks* t, double x, ld_string_buf* out)
{
	const double rounded = floor(x + 0.5);
	if (cd->time != NULL)
	{
		ui_format_time(c, (int64_t)rounded, t->step < 86400.0 ? (uint32_t)UI_TIME_TIME : (uint32_t)UI_TIME_DATE, out);
		return;
	}
	if (rounded >= 0.0 && rounded < (double)cd->count)
	{
		chart_record_label(c, cd, (uint32_t)rounded, out);
	}
}

/* ---- Drawing -------------------------------------------------------------------------------------------------- */

/* A rectangle of dips as the layer's pixels, at least a pixel each way. */
static ld_rect chart_px_rect(const ui_ctx* c, float left, float top, float right, float bottom)
{
	ld_rect r;
	r.left = (int32_t)floorf(ui_px(c, left) + 0.5f);
	r.top = (int32_t)floorf(ui_px(c, top) + 0.5f);
	r.right = (int32_t)floorf(ui_px(c, right) + 0.5f);
	r.bottom = (int32_t)floorf(ui_px(c, bottom) + 0.5f);
	if (r.right <= r.left)
	{
		r.right = r.left + 1;
	}
	if (r.bottom <= r.top)
	{
		r.bottom = r.top + 1;
	}
	return r;
}

static ld_pointf chart_px_point(const ui_ctx* c, float x, float y)
{
	return ui_pointf(ui_px(c, x), ui_px(c, y));
}

/* A dip's worth of one pixel. */
static float chart_pixel(const ui_ctx* c)
{
	return c->scale > 0.0f ? 1.0f / c->scale : 1.0f;
}

/* The record under the pointer, lighter. */
static ui_color chart_hot_color(ui_color color)
{
	return draw_color32_lighten(color, 0.25f);
}

static bool chart_is_hot(const ui_chart_state* s, const chart_data* cd, const uint8_t* rec)
{
	return s->hot != 0 && ui_record_key(cd->b, rec) == s->hot;
}

/* Two extremes of a column of the plot, in the order they came; one where they are one point. */
static size_t chart_flush(ld_pointf* points, size_t used, size_t room, ld_pointf top, uint32_t top_at, ld_pointf bottom,
                          uint32_t bottom_at)
{
	if (used + 2 > room)
	{
		return used;
	}
	if (top_at == bottom_at)
	{
		points[used] = top;
		return used + 1;
	}
	points[used] = top_at < bottom_at ? top : bottom;
	points[used + 1] = top_at < bottom_at ? bottom : top;
	return used + 2;
}

/* A series' points over the positions drawn, in the layer's pixels, into *out from the frame's arena with room for two
   more after them: each one where they are no more than two a column of the plot, else each column's highest and
   lowest in the order they came. Their count; 0 where the arena refused. */
static size_t chart_series_points(ui_ctx* c, const chart_data* cd, const chart_layout* l, const ui_field* f,
                                  ld_pointf** out)
{
	const uint32_t n = l->last > l->first ? l->last - l->first : 0;
	const float columns = ui_maxf(1.0f, ui_px(c, l->plot.width));
	const bool thin = (float)n > columns * 2.0f;
	const size_t room = thin ? (size_t)columns * 2 + 8 : (size_t)n;
	ld_pointf* points;
	size_t used = 0;
	uint32_t pos;
	*out = NULL;
	if (n == 0 || c->scratch == NULL)
	{
		return 0;
	}
	points = (ld_pointf*)dd_arena_array(c->scratch, room + 2, sizeof(ld_pointf), _Alignof(ld_pointf));
	if (points == NULL)
	{
		return 0;
	}
	if (!thin)
	{
		for (pos = l->first; pos < l->last && used < room; ++pos)
		{
			const double v = ui_field_f64(f, chart_record(cd, pos));
			if (isfinite(v) && (!l->log || v > 0.0))
			{
				points[used] = chart_px_point(c, chart_px_x(l, chart_x(cd, pos)), chart_px_y(l, v));
				used += 1;
			}
		}
	}
	else
	{
		bool open = false;
		int32_t column = 0;
		ld_pointf top = ui_pointf(0.0f, 0.0f);
		ld_pointf bottom = top;
		uint32_t top_at = 0;
		uint32_t bottom_at = 0;
		for (pos = l->first; pos < l->last; ++pos)
		{
			const double v = ui_field_f64(f, chart_record(cd, pos));
			ld_pointf at;
			int32_t col;
			if (!isfinite(v) || (l->log && !(v > 0.0)))
			{
				continue;
			}
			at = chart_px_point(c, chart_px_x(l, chart_x(cd, pos)), chart_px_y(l, v));
			col = (int32_t)floorf(at.x);
			if (!open || col != column)
			{
				if (open)
				{
					used = chart_flush(points, used, room, top, top_at, bottom, bottom_at);
				}
				open = true;
				column = col;
				top = at;
				bottom = at;
				top_at = pos;
				bottom_at = pos;
			}
			else if (at.y < top.y)
			{
				top = at;
				top_at = pos;
			}
			else if (at.y > bottom.y)
			{
				bottom = at;
				bottom_at = pos;
			}
		}
		if (open)
		{
			used = chart_flush(points, used, room, top, top_at, bottom, bottom_at);
		}
	}
	*out = points;
	return used;
}

/* Each series as a line, filled down to its base for an area. */
static void chart_paint_series(ui_paint* p, ui_ctx* c, const chart_data* cd, const chart_layout* l, bool area)
{
	draw_recorder* rec = ui_paint_recorder(p);
	const float base = ui_px(c, chart_base_y(l));
	const float stroke = ui_maxf(1.0f, ui_px(c, chart_stroke));
	uint32_t i;
	for (i = 0; i < cd->series; ++i)
	{
		const ui_color color = chart_series_color(c, cd->values[i], i);
		ld_pointf* points = NULL;
		const size_t n = chart_series_points(c, cd, l, cd->values[i], &points);
		draw_pointf_view line;
		if (n == 0 || points == NULL)
		{
			continue;
		}
		if (n == 1)
		{
			const float r = stroke * 1.5f;
			ld_rect dot;
			dot.left = (int32_t)floorf(points[0].x - r);
			dot.top = (int32_t)floorf(points[0].y - r);
			dot.right = (int32_t)ceilf(points[0].x + r);
			dot.bottom = (int32_t)ceilf(points[0].y + r);
			draw_list_fill_ellipse(rec, dot, ui_color_draw(color));
			continue;
		}
		if (area)
		{
			draw_polygon_style style;
			draw_pointf_view outline;
			points[n] = ui_pointf(points[n - 1].x, base);
			points[n + 1] = ui_pointf(points[0].x, base);
			memset(&style, 0, sizeof style);
			style.fill = draw_paint_solid(ui_color_draw(ui_ctrl_color_fade(color, 0.3f)));
			outline.p = points;
			outline.len = n + 2;
			draw_list_polygon(rec, outline, &style);
		}
		line.p = points;
		line.len = n;
		draw_list_polyline(rec, line, stroke, ui_color_draw(color));
	}
}

/* Records thinner than a pixel: one bar a column of the plot, from the base to the extremes of what falls in it. */
static void chart_paint_dense(ui_paint* p, ui_ctx* c, const chart_data* cd, const chart_layout* l, uint32_t series)
{
	draw_recorder* rec = ui_paint_recorder(p);
	const float base = chart_base_y(l);
	const float pixel = chart_pixel(c);
	const draw_color color = ui_color_draw(chart_series_color(c, cd->values[0], 0));
	bool open = false;
	int32_t column = 0;
	float top = base;
	float bottom = base;
	uint32_t pos;
	uint32_t i;
	for (pos = l->first; pos < l->last; ++pos)
	{
		const uint8_t* bytes = chart_record(cd, pos);
		const int32_t col = (int32_t)floorf(ui_px(c, chart_px_x(l, chart_x(cd, pos))));
		if (!open || col != column)
		{
			if (open)
			{
				draw_list_fill_rect(rec,
				                    chart_px_rect(c, (float)column * pixel, top, (float)(column + 1) * pixel, bottom),
				                    color);
			}
			open = true;
			column = col;
			top = base;
			bottom = base;
		}
		for (i = 0; i < series; ++i)
		{
			const double v = ui_field_f64(cd->values[i], bytes);
			if (isfinite(v) && (!l->log || v > 0.0))
			{
				const float y = chart_px_y(l, v);
				top = ui_minf(top, y);
				bottom = ui_maxf(bottom, y);
			}
		}
	}
	if (open)
	{
		draw_list_fill_rect(rec, chart_px_rect(c, (float)column * pixel, top, (float)(column + 1) * pixel, bottom),
		                    color);
	}
}

/* Bars: each record's slot holding a bar for each series, side by side; a histogram's one series, slot to slot. */
static void chart_paint_bars(ui_paint* p, ui_ctx* c, const ui_chart_state* s, const chart_data* cd,
                             const chart_layout* l)
{
	draw_recorder* rec = ui_paint_recorder(p);
	const bool histogram = l->style == (uint32_t)UI_CHART_HISTOGRAM;
	const uint32_t series = histogram && cd->series > 1 ? 1 : cd->series;
	const float slot = chart_slot_width(l);
	const float group = histogram ? slot : slot * 0.8f;
	const float bar = series > 0 ? group / (float)series : group;
	const float base = chart_base_y(l);
	const float gap = !histogram && ui_px(c, bar) >= 4.0f ? chart_pixel(c) : 0.0f;
	uint32_t pos;
	uint32_t i;
	if (series == 0)
	{
		return;
	}
	if (ui_px(c, slot) < 1.0f)
	{
		chart_paint_dense(p, c, cd, l, series);
		return;
	}
	for (pos = l->first; pos < l->last; ++pos)
	{
		const uint8_t* bytes = chart_record(cd, pos);
		const bool hot = chart_is_hot(s, cd, bytes);
		const float left = chart_px_x(l, chart_x(cd, pos)) - group * 0.5f;
		for (i = 0; i < series; ++i)
		{
			const double v = ui_field_f64(cd->values[i], bytes);
			const ui_color color = chart_series_color(c, cd->values[i], i);
			float y;
			if (!isfinite(v) || (l->log && !(v > 0.0)))
			{
				continue;
			}
			y = chart_px_y(l, v);
			draw_list_fill_rect(rec,
			                    chart_px_rect(c, left + bar * (float)i + gap * 0.5f, ui_minf(y, base),
			                                  left + bar * (float)(i + 1) - gap * 0.5f, ui_maxf(y, base)),
			                    ui_color_draw(hot ? chart_hot_color(color) : color));
		}
	}
}

/* Candles: a wick from low to high, a body from open to close in the rising or the falling colour, the volume under
   them, and the series - moving averages, bands - drawn over them as lines. */
static void chart_paint_candles(ui_paint* p, ui_ctx* c, const ui_chart_state* s, const chart_data* cd,
                                const chart_layout* l)
{
	draw_recorder* rec = ui_paint_recorder(p);
	const ui_theme* th = c->theme;
	const float slot = chart_slot_width(l);
	const float pixel = chart_pixel(c);
	const float plot_bottom = l->plot.y + l->plot.height;
	double volume_max = 0.0;
	uint32_t pos;
	if (cd->open == NULL || cd->high == NULL || cd->low == NULL || cd->close == NULL)
	{
		chart_paint_series(p, c, cd, l, false);
		return;
	}
	if (cd->volume != NULL)
	{
		for (pos = l->first; pos < l->last; ++pos)
		{
			const double v = ui_field_f64(cd->volume, chart_record(cd, pos));
			if (isfinite(v) && v > 0.0)
			{
				volume_max = fmax(volume_max, v);
			}
		}
	}
	if (ui_px(c, slot) < 3.0f)
	{
		/* Candles thinner than three pixels: one a column, its first open and last close, its highest and lowest. */
		bool open = false;
		int32_t column = 0;
		double o = 0.0;
		double h = 0.0;
		double lo = 0.0;
		double cl = 0.0;
		for (pos = l->first; pos <= l->last; ++pos)
		{
			const bool end = pos == l->last;
			const uint8_t* bytes = end ? NULL : chart_record(cd, pos);
			const int32_t col = end ? 0 : (int32_t)floorf(ui_px(c, chart_px_x(l, chart_x(cd, pos))));
			if (open && (end || col != column))
			{
				draw_list_fill_rect(rec,
				                    chart_px_rect(c, (float)column * pixel, chart_px_y(l, h),
				                                  (float)(column + 1) * pixel, chart_px_y(l, lo)),
				                    ui_color_draw(cl >= o ? th->chart_up : th->chart_down));
				open = false;
			}
			if (end)
			{
				break;
			}
			{
				const double ro = ui_field_f64(cd->open, bytes);
				const double rh = ui_field_f64(cd->high, bytes);
				const double rl = ui_field_f64(cd->low, bytes);
				const double rc = ui_field_f64(cd->close, bytes);
				if (!isfinite(ro) || !isfinite(rh) || !isfinite(rl) || !isfinite(rc))
				{
					continue;
				}
				if (!open)
				{
					open = true;
					column = col;
					o = ro;
					h = rh;
					lo = rl;
				}
				h = fmax(h, rh);
				lo = fmin(lo, rl);
				cl = rc;
			}
		}
	}
	else
	{
		for (pos = l->first; pos < l->last; ++pos)
		{
			const uint8_t* bytes = chart_record(cd, pos);
			const double o = ui_field_f64(cd->open, bytes);
			const double h = ui_field_f64(cd->high, bytes);
			const double lo = ui_field_f64(cd->low, bytes);
			const double cl = ui_field_f64(cd->close, bytes);
			const double at = chart_x(cd, pos);
			const float x = chart_px_x(l, at);
			const float local = chart_candle_slot(cd, l, pos, at, slot);
			const float half = local * 0.35f;
			float left = x - half;
			float right = x + half;
			float wick_left = x - pixel * 0.5f;
			float wick_right = x + pixel * 0.5f;
			ui_color color = cl >= o ? th->chart_up : th->chart_down;
			if (!isfinite(o) || !isfinite(h) || !isfinite(lo) || !isfinite(cl))
			{
				continue;
			}
			if (ui_px(c, local) < 2.0f)
			{
				/* Only draw a pixel the slot owns; forcing a minimum width could cross into the next slot. */
				const float first = floorf(ui_px(c, x - local * 0.5f) + 0.5f);
				const float last = floorf(ui_px(c, x + local * 0.5f) + 0.5f);
				if (first >= last)
				{
					continue;
				}
				left = wick_left = first * pixel;
				right = wick_right = (first + 1.0f) * pixel;
			}
			if (chart_is_hot(s, cd, bytes))
			{
				color = chart_hot_color(color);
			}
			if (volume_max > 0.0)
			{
				const double v = ui_field_f64(cd->volume, bytes);
				if (isfinite(v) && v > 0.0)
				{
					const float tall = (float)(v / volume_max) * l->plot.height * 0.2f;
					draw_list_fill_rect(rec, chart_px_rect(c, left, plot_bottom - tall, right, plot_bottom),
					                    ui_color_draw(ui_ctrl_color_fade(color, 0.35f)));
				}
			}
			draw_list_fill_rect(rec, chart_px_rect(c, wick_left, chart_px_y(l, h), wick_right, chart_px_y(l, lo)),
			                    ui_color_draw(color));
			draw_list_fill_rect(rec,
			                    chart_px_rect(c, left, chart_px_y(l, fmax(o, cl)), right, chart_px_y(l, fmin(o, cl))),
			                    ui_color_draw(color));
		}
	}
	chart_paint_series(p, c, cd, l, false);
}

/* A timeline: each span in its lane, its title inside it where it fits. */
static void chart_paint_timeline(ui_paint* p, ui_ctx* c, const ui_chart_state* s, const chart_data* cd,
                                 const chart_layout* l)
{
	const uint32_t lanes = chart_lanes(cd);
	const float line = ui_text_line_height(c, UI_FACE_SMALL);
	uint32_t pos;
	for (pos = 0; pos < cd->count; ++pos)
	{
		const uint8_t* bytes = chart_record(cd, pos);
		const double start = chart_x(cd, pos);
		const double end = chart_end(cd, pos);
		const uint32_t lane = chart_lane_of(cd, pos, lanes);
		ld_rectf r;
		ui_color color;
		if (end < l->x_lo || start > l->x_hi)
		{
			continue;
		}
		r = chart_span_rect(l, start, end, lane, lanes);
		color = chart_record_color(c, cd, bytes, lane);
		ui_paint_rect(p, r, chart_is_hot(s, cd, bytes) ? chart_hot_color(color) : color);
		if (cd->title != NULL && r.width > line * 2.0f && r.height >= line)
		{
			const dd_string title = ui_field_string(c, cd->b, cd->title, bytes);
			if (chart_text_width(c, title) + 4.0f <= r.width)
			{
				ui_paint_text(p, ui_rectf(r.x + 2.0f, r.y + (r.height - line) * 0.5f, r.width - 4.0f, line),
				              UI_FACE_SMALL, title, c->theme->accent_text, (uint32_t)UI_JUSTIFY_START, false);
			}
		}
	}
}

/* A pie's legend: a swatch, a name and a share for each slice that fits. */
static void chart_paint_pie_legend(ui_paint* p, ui_ctx* c, const chart_data* cd, const chart_layout* l,
                                   const chart_pie* pie)
{
	const float line = ui_text_line_height(c, UI_FACE_SMALL);
	const float row = line + 4.0f;
	float y = l->legend.y;
	uint8_t storage[CHART_TEXT];
	uint32_t pos;
	for (pos = 0; pos < cd->count; ++pos)
	{
		const double share = chart_share(cd, pos);
		ld_string_buf buf;
		if (share <= 0.0)
		{
			continue;
		}
		if (y + row > l->legend.y + l->legend.height)
		{
			break;
		}
		ui_paint_rect(p, ui_rectf(l->legend.x, y + (row - 8.0f) * 0.5f, 8.0f, 8.0f),
		              chart_record_color(c, cd, chart_record(cd, pos), pos));
		buf = ld_string_buf_make(dd_slice_u8_make(storage, sizeof storage));
		chart_record_label(c, cd, pos, &buf);
		ld_string_buf_add(&buf, dd_string_cstr(" "));
		ui_format_number(share / pie->total * 100.0, 0, &buf);
		ld_string_buf_add(&buf, dd_string_cstr("%"));
		ui_paint_text(p, ui_rectf(l->legend.x + 12.0f, y + 2.0f, ui_maxf(0.0f, l->legend.width - 12.0f), line),
		              UI_FACE_SMALL, ld_string_buf_text(&buf), c->theme->text, (uint32_t)UI_JUSTIFY_START, false);
		y += row;
	}
}

/* A pie: each record's share of its first series, clockwise from the top, the slice under the pointer standing out. */
static void chart_paint_pie(ui_paint* p, ui_ctx* c, const ui_chart_state* s, const chart_data* cd,
                            const chart_layout* l)
{
	draw_recorder* rec = ui_paint_recorder(p);
	const chart_pie pie = chart_pie_of(cd, l);
	ld_pointf points[CHART_ARC + 2];
	double before = 0.0;
	uint32_t pos;
	if (!(pie.total > 0.0) || pie.radius <= 0.0f)
	{
		return;
	}
	for (pos = 0; pos < cd->count; ++pos)
	{
		const double share = chart_share(cd, pos);
		const uint8_t* bytes = chart_record(cd, pos);
		const double from = before / pie.total * 2.0 * chart_pi;
		const double to = (before + share) / pie.total * 2.0 * chart_pi;
		const bool hot = chart_is_hot(s, cd, bytes);
		const ld_pointf centre = hot ? chart_on_circle(pie.centre, chart_lift, (from + to) * 0.5) : pie.centre;
		const ui_color color = chart_record_color(c, cd, bytes, pos);
		draw_polygon_style style;
		draw_pointf_view outline;
		uint32_t steps;
		uint32_t k;
		before += share;
		if (share <= 0.0)
		{
			continue;
		}
		steps = (uint32_t)fmin(fmax(ceil((to - from) / (2.0 * chart_pi) * (double)CHART_ARC), 2.0), (double)CHART_ARC);
		points[0] = chart_px_point(c, centre.x, centre.y);
		for (k = 0; k <= steps; ++k)
		{
			const ld_pointf at = chart_on_circle(centre, pie.radius, from + (to - from) * (double)k / (double)steps);
			points[k + 1] = chart_px_point(c, at.x, at.y);
		}
		memset(&style, 0, sizeof style);
		style.fill = draw_paint_solid(ui_color_draw(hot ? chart_hot_color(color) : color));
		style.border = ui_color_draw(c->theme->ground);
		style.border_width = ui_px(c, 1.0f);
		outline.p = points;
		outline.len = (size_t)steps + 2;
		draw_list_polygon(rec, outline, &style);
	}
	if (!ld_rectf_is_empty(l->legend))
	{
		chart_paint_pie_legend(p, c, cd, l, &pie);
	}
}

/* A spectrum: a bar for each level, up from the foot, and a faint line under a bar at rest. */
static void chart_paint_spectrum(ui_paint* p, ui_ctx* c, const ui_chart_state* s, const chart_data* cd,
                                 const chart_layout* l)
{
	draw_recorder* rec = ui_paint_recorder(p);
	const ui_color color = chart_series_color(c, cd->series > 0 ? cd->values[0] : NULL, 0);
	const float width = cd->count > 0 ? l->plot.width / (float)cd->count : 0.0f;
	const float pixel = chart_pixel(c);
	const float gap = ui_px(c, width) > 2.0f ? pixel : 0.0f;
	const float bottom = l->plot.y + l->plot.height;
	const double span = l->y_hi - l->y_lo;
	uint32_t pos;
	if (cd->series == 0 || !(span > 0.0))
	{
		return;
	}
	for (pos = 0; pos < cd->count; ++pos)
	{
		const uint8_t* bytes = chart_record(cd, pos);
		const double v = ui_field_f64(cd->values[0], bytes);
		const float level = isfinite(v) ? ui_clampf((float)((v - l->y_lo) / span), 0.0f, 1.0f) : 0.0f;
		const float left = l->plot.x + width * (float)pos + gap * 0.5f;
		const float right = l->plot.x + width * (float)(pos + 1) - gap * 0.5f;
		const ui_color shown = chart_is_hot(s, cd, bytes) ? chart_hot_color(color) : color;
		if (level <= 0.0f)
		{
			draw_list_fill_rect(rec, chart_px_rect(c, left, bottom - pixel, right, bottom),
			                    ui_color_draw(ui_ctrl_color_fade(shown, 0.25f)));
		}
		else
		{
			draw_list_fill_rect(rec, chart_px_rect(c, left, bottom - level * l->plot.height, right, bottom),
			                    ui_color_draw(shown));
		}
	}
}

/* The grid and the labels of both axes, and the axis under the plot. */
static void chart_paint_axes(ui_paint* p, ui_ctx* c, const chart_data* cd, const chart_layout* l)
{
	const ui_theme* th = c->theme;
	const float line = ui_text_line_height(c, UI_FACE_SMALL);
	const float bottom = l->plot.y + l->plot.height;
	const float right = l->plot.x + l->plot.width;
	uint8_t storage[CHART_TEXT];
	uint32_t i;
	if (!ld_rectf_is_empty(l->y_axis))
	{
		for (i = 0; i < l->y_ticks.count; ++i)
		{
			const double v = l->y_ticks.first + (double)i * l->y_ticks.step;
			const float y = chart_axis_y(l, v);
			ld_string_buf buf = ld_string_buf_make(dd_slice_u8_make(storage, sizeof storage));
			if (y < l->plot.y - 0.5f || y > bottom + 0.5f)
			{
				continue;
			}
			ui_paint_line(p, ui_pointf(l->plot.x, y), ui_pointf(right, y), 1.0f, th->chart_grid);
			chart_format_y(l, v, &buf);
			ui_paint_text(p,
			              ui_rectf(l->y_axis.x + chart_gap, y - line * 0.5f, ui_maxf(0.0f, l->y_axis.width - chart_gap),
			                       line),
			              UI_FACE_SMALL, ld_string_buf_text(&buf), th->text_muted, (uint32_t)UI_JUSTIFY_START, false);
		}
	}
	if (!ld_rectf_is_empty(l->x_axis) && l->plot.width > 0.0f)
	{
		const double wanted = (double)(l->plot.width / chart_x_room);
		const chart_ticks t = cd->time != NULL ? chart_time_ticks(l->x_lo, l->x_hi, wanted)
		                                       : chart_ticks_of(l->x_lo, l->x_hi, wanted, true);
		for (i = 0; i < t.count; ++i)
		{
			const double x = t.first + (double)i * t.step;
			const float at = chart_px_x(l, x);
			ld_string_buf buf = ld_string_buf_make(dd_slice_u8_make(storage, sizeof storage));
			if (at < l->plot.x - 0.5f || at > right + 0.5f)
			{
				continue;
			}
			ui_paint_line(p, ui_pointf(at, l->plot.y), ui_pointf(at, bottom), 1.0f, th->chart_grid);
			chart_x_label(c, cd, &t, x, &buf);
			ui_paint_text(p, ui_rectf(at - chart_x_room * 0.5f, l->x_axis.y, chart_x_room, line), UI_FACE_SMALL,
			              ld_string_buf_text(&buf), th->text_muted, (uint32_t)UI_JUSTIFY_CENTRE, false);
		}
	}
	ui_paint_line(p, ui_pointf(l->plot.x, bottom), ui_pointf(right, bottom), 1.0f, th->chart_axis);
}

/* The series' names, each beside its colour, above the plot. */
static void chart_paint_legend(ui_paint* p, ui_ctx* c, const chart_data* cd, const chart_layout* l)
{
	const float line = ui_text_line_height(c, UI_FACE_SMALL);
	float x = l->legend.x;
	uint32_t i;
	for (i = 0; i < cd->series; ++i)
	{
		const dd_string name = chart_field_name(c, cd->values[i]);
		const float width = chart_text_width(c, name);
		if (name.len == 0)
		{
			continue;
		}
		if (x + 12.0f + width > l->legend.x + l->legend.width)
		{
			break;
		}
		ui_paint_rect(p, ui_rectf(x, l->legend.y + (line - 8.0f) * 0.5f, 8.0f, 8.0f),
		              chart_series_color(c, cd->values[i], i));
		ui_paint_text(p, ui_rectf(x + 12.0f, l->legend.y, width + 1.0f, line), UI_FACE_SMALL, name,
		              c->theme->text_muted, (uint32_t)UI_JUSTIFY_START, false);
		x += 24.0f + width;
	}
}

/* The crosshair at the record under the pointer, and its readout: its name and its values. */
static void chart_paint_pointer(ui_paint* p, ui_ctx* c, const ui_chart_state* s, const chart_data* cd,
                                const chart_layout* l)
{
	const ui_theme* th = c->theme;
	const uint32_t pos = chart_find(cd, s->hot, s->hot_at);
	const float line = ui_text_line_height(c, UI_FACE_SMALL);
	const ld_rectf area = l->style == (uint32_t)UI_CHART_PIE || l->style == (uint32_t)UI_CHART_SPECTRUM ? l->inner
	                                                                                                    : l->plot;
	uint8_t storage[CHART_READOUT];
	ld_string_buf buf;
	ld_rectf box;
	if (pos == UINT32_MAX)
	{
		return;
	}
	if (chart_zooms(l->style) && l->style != (uint32_t)UI_CHART_TIMELINE && s->dragging == (uint8_t)CHART_DRAG_NONE &&
	    ld_rectf_contains(l->plot, s->pointer))
	{
		const ui_color hair = ui_ctrl_color_fade(th->chart_axis, 0.7f);
		const float x = chart_px_x(l, chart_x(cd, pos));
		ui_paint_line(p, ui_pointf(x, l->plot.y), ui_pointf(x, l->plot.y + l->plot.height), 1.0f, hair);
		ui_paint_line(p, ui_pointf(l->plot.x, s->pointer.y), ui_pointf(l->plot.x + l->plot.width, s->pointer.y), 1.0f,
		              hair);
	}
	buf = ld_string_buf_make(dd_slice_u8_make(storage, sizeof storage));
	chart_record_label(c, cd, pos, &buf);
	ld_string_buf_add(&buf, dd_string_cstr(": "));
	chart_record_values(c, cd, l->style, pos, buf.len, &buf);
	box = ui_rectf(area.x + 4.0f, area.y + 4.0f,
	               ui_minf(chart_text_width(c, ld_string_buf_text(&buf)) + 8.0f, ui_maxf(0.0f, area.width - 8.0f)),
	               line + 4.0f);
	ui_paint_round(p, box, 0.0f, th->popup);
	ui_paint_text(p, ui_rectf(box.x + 4.0f, box.y + 2.0f, ui_maxf(0.0f, box.width - 8.0f), line), UI_FACE_SMALL,
	              ld_string_buf_text(&buf), th->popup_text, (uint32_t)UI_JUSTIFY_START, false);
}

/* The minimap: all of the first series, and the band of what shows. */
static void chart_paint_map(ui_paint* p, ui_ctx* c, const chart_data* cd, const chart_layout* l)
{
	const ui_theme* th = c->theme;
	const ui_field* f = cd->series > 0 ? cd->values[0] : cd->close;
	const double span = l->data_hi - l->data_lo;
	float x0;
	float x1;
	if (ld_rectf_is_empty(l->map) || !(span > 0.0))
	{
		return;
	}
	ui_paint_rect(p, l->map, th->minimap);
	if (f != NULL && cd->count > 1 && c->scratch != NULL && l->style != (uint32_t)UI_CHART_TIMELINE)
	{
		/* Two samples a column at most: an overview, not every record. */
		const uint32_t columns = (uint32_t)ui_maxf(1.0f, ui_px(c, l->map.width));
		const uint32_t step = cd->count / columns / 2 > 0 ? cd->count / columns / 2 : 1;
		const size_t cap = (size_t)(cd->count / step) + 2;
		ld_pointf* points = (ld_pointf*)dd_arena_array(c->scratch, cap, sizeof(ld_pointf), _Alignof(ld_pointf));
		double lo = 0.0;
		double hi = 0.0;
		bool any = false;
		size_t n = 0;
		uint32_t pos;
		for (pos = 0; pos<cd->count; pos = cd->count - pos> step ? pos + step : cd->count)
		{
			const double v = ui_field_f64(f, chart_record(cd, pos));
			if (isfinite(v))
			{
				lo = any ? fmin(lo, v) : v;
				hi = any ? fmax(hi, v) : v;
				any = true;
			}
		}
		if (points != NULL && any)
		{
			draw_pointf_view line;
			if (!(hi > lo))
			{
				hi = lo + 1.0;
			}
			for (pos = 0; pos < cd->count && n<cap; pos = cd->count - pos> step ? pos + step : cd->count)
			{
				const double v = ui_field_f64(f, chart_record(cd, pos));
				if (isfinite(v))
				{
					const float x = l->map.x + (float)((chart_x(cd, pos) - l->data_lo) / span) * l->map.width;
					const float y = l->map.y + l->map.height - 2.0f -
					                (float)((v - lo) / (hi - lo)) * (l->map.height - 4.0f);
					points[n] = chart_px_point(c, x, y);
					n += 1;
				}
			}
			line.p = points;
			line.len = n;
			if (n >= 2)
			{
				draw_list_polyline(ui_paint_recorder(p), line, 1.0f,
				                   ui_color_draw(ui_ctrl_color_fade(chart_series_color(c, f, 0), 0.8f)));
			}
		}
	}
	{
		const float map_right = l->map.x + l->map.width;
		x0 = ui_clampf(l->map.x + (float)((l->x_lo - l->data_lo) / span) * l->map.width, l->map.x, map_right);
		x1 = ui_clampf(l->map.x + (float)((l->x_hi - l->data_lo) / span) * l->map.width, x0, map_right);
		ui_paint_rect(p, ui_rectf(x0, l->map.y, ui_maxf(1.0f, ui_minf(x1 - x0, map_right - x0)), l->map.height),
		              th->minimap_view);
	}
}

static void chart_paint(ui_paint* p, const ui_def* d, void* state)
{
	ui_ctx* c = ui_paint_base(p);
	ui_chart_state* s = state;
	const chart_data cd = chart_data_of(&s->binding);
	chart_layout l;
	if (cd.count == 0)
	{
		return;
	}
	l = chart_lay_out(c, d, s, &cd);
	if (l.style == (uint32_t)UI_CHART_PIE)
	{
		chart_paint_pie(p, c, s, &cd, &l);
	}
	else if (l.style == (uint32_t)UI_CHART_SPECTRUM)
	{
		chart_paint_spectrum(p, c, s, &cd, &l);
	}
	else
	{
		if ((d->flags & UI_CHART_HIDE_AXES) == 0)
		{
			chart_paint_axes(p, c, &cd, &l);
		}
		if (ui_paint_clip_push(p, l.plot))
		{
			switch (l.style)
			{
			case UI_CHART_AREA: chart_paint_series(p, c, &cd, &l, true); break;
			case UI_CHART_BAR:
			case UI_CHART_HISTOGRAM: chart_paint_bars(p, c, s, &cd, &l); break;
			case UI_CHART_CANDLE: chart_paint_candles(p, c, s, &cd, &l); break;
			case UI_CHART_TIMELINE: chart_paint_timeline(p, c, s, &cd, &l); break;
			case UI_CHART_LINE:
			default: chart_paint_series(p, c, &cd, &l, false); break;
			}
			ui_paint_clip_pop(p);
		}
		if (!ld_rectf_is_empty(l.legend))
		{
			chart_paint_legend(p, c, &cd, &l);
		}
		chart_paint_map(p, c, &cd, &l);
	}
	chart_paint_pointer(p, c, s, &cd, &l);
}

/* ---- Moving what shows ---------------------------------------------------------------------------------------- */

/* A window of x held to all of it: no wider - which is all of it, both 0 in the state - no narrower than two records,
   and inside it. */
static void chart_set_window(ui_chart_state* s, const chart_layout* l, double lo, double hi)
{
	const double all = l->data_hi - l->data_lo;
	const double least = l->slot > 0.0 ? l->slot * 2.0 : all * 0.001;
	double width = hi - lo;
	if (!(width < all) || !(least < all) || !isfinite(lo) || !isfinite(hi))
	{
		s->x_first = 0.0;
		s->x_last = 0.0;
		return;
	}
	if (width < least)
	{
		const double middle = (lo + hi) * 0.5;
		lo = middle - least * 0.5;
		hi = middle + least * 0.5;
		width = least;
	}
	if (lo < l->data_lo)
	{
		lo = l->data_lo;
		hi = lo + width;
	}
	if (hi > l->data_hi)
	{
		hi = l->data_hi;
		lo = hi - width;
	}
	s->x_first = lo;
	s->x_last = hi;
}

/* Zooms x by factor about the x about: above 1 shows less. */
static void chart_zoom(ui_chart_state* s, const chart_layout* l, double factor, double about)
{
	if (!(factor > 0.0) || !isfinite(factor))
	{
		return;
	}
	chart_set_window(s, l, about - (about - l->x_lo) / factor, about + (l->x_hi - about) / factor);
}

/* Pans x by delta, positive to later x. Nothing where all of it shows. */
static void chart_pan(ui_chart_state* s, const chart_layout* l, double delta)
{
	if (l->zoomed)
	{
		chart_set_window(s, l, l->x_lo + delta, l->x_hi + delta);
	}
}

/* Centres the window on the x of the minimap under a point of the view. */
static void chart_map_to(ui_chart_state* s, const chart_layout* l, float x)
{
	const double width = l->x_hi - l->x_lo;
	const double at = l->data_lo + (double)((x - l->map.x) / ui_maxf(1.0f, l->map.width)) * (l->data_hi - l->data_lo);
	if (l->zoomed)
	{
		chart_set_window(s, l, at - width * 0.5, at + width * 0.5);
	}
}

/* Pans the least that shows the record at pos: whether it moved. */
static bool chart_reveal_pos(ui_chart_state* s, const chart_data* cd, const chart_layout* l, uint32_t pos)
{
	const double margin = chart_slotted(l->style) ? l->slot * 0.5 : 0.0;
	const double x = chart_x(cd, pos);
	const double width = l->x_hi - l->x_lo;
	if (!l->zoomed || !chart_zooms(l->style) || (x - margin >= l->x_lo && x + margin <= l->x_hi))
	{
		return false;
	}
	if (x - margin < l->x_lo)
	{
		chart_set_window(s, l, x - margin, x - margin + width);
	}
	else
	{
		chart_set_window(s, l, x + margin - width, x + margin);
	}
	return true;
}

/* The newest record stays in view as records come, where the application asks: the window's right edge at the end. */
static void chart_follow(const ui_def* d, ui_chart_state* s)
{
	const chart_data cd = chart_data_of(&s->binding);
	const uint32_t style = chart_style(d);
	double lo;
	double hi;
	double slot;
	double width;
	if (s->follow == 0 || !(s->x_last > s->x_first) || cd.count == 0 || !chart_zooms(style))
	{
		return;
	}
	chart_data_range(&cd, style, &lo, &hi, &slot);
	width = s->x_last - s->x_first;
	if (width >= hi - lo)
	{
		s->x_first = 0.0;
		s->x_last = 0.0;
		return;
	}
	s->x_last = hi;
	s->x_first = hi - width;
}

/* The record under the pointer, or the keyboard's: its key, and its position as a hint. */
static void chart_set_hot(ui_chart_state* s, const chart_data* cd, uint32_t pos)
{
	s->hot = pos != UINT32_MAX ? chart_key(cd, pos) : 0;
	s->hot_at = pos != UINT32_MAX ? pos : 0;
}

/* Selects the record at pos - its state byte, where it has one, the only one selected - puts the keyboard's cursor on
   it, and tells the view: UI_EV_SELECT with its key and its position. */
static void chart_select(ui_input_ctx* ic, ui_chart_state* s, const chart_data* cd, uint32_t pos)
{
	const uint8_t* chosen = chart_record(cd, pos);
	uint32_t i;
	if (cd->state != NULL)
	{
		for (i = 0; i < cd->b->count; ++i)
		{
			uint8_t* bytes = ui_binding_at(cd->b, i);
			const uint8_t was = ui_record_state(cd->b, bytes);
			const uint8_t now = bytes == chosen ? (uint8_t)(was | UI_ITEM_SELECTED | UI_ITEM_FOCUSED)
			                                    : (uint8_t)(was & ~(UI_ITEM_SELECTED | UI_ITEM_FOCUSED));
			if (now != was)
			{
				ui_record_set_state(cd->b, bytes, now);
			}
		}
	}
	chart_set_hot(s, cd, pos);
	ui_ctx_dirty(ui_input_base(ic));
	(void)ui_emit_value(ic, (uint16_t)UI_EV_SELECT, s->hot, (int64_t)pos);
}

static void chart_changed_view(ui_input_ctx* ic)
{
	ui_ctx_dirty(ui_input_base(ic));
	(void)ui_emit(ic, (uint16_t)UI_EV_VIEW, 0);
}

/* ---- Input ---------------------------------------------------------------------------------------------------- */

static bool chart_move(ui_input_ctx* ic, ui_ctx* c, const ui_def* d, ui_chart_state* s, const chart_data* cd,
                       const ui_input* in)
{
	const chart_layout l = chart_lay_out(c, d, s, cd);
	if (s->dragging == (uint8_t)CHART_DRAG_PRESSED)
	{
		if (!ui_input_dragged(ic, s->pointer, in->at))
		{
			return true;
		}
		s->dragging = (uint8_t)CHART_DRAG_PAN;
		s->grab_first = l.x_lo;
	}
	if (s->dragging == (uint8_t)CHART_DRAG_PAN)
	{
		/* What is under the pointer stays under it. */
		const double delta = l.plot.width > 0.0f
		                         ? (double)((in->at.x - s->pointer.x) / l.plot.width) * (l.x_hi - l.x_lo)
		                         : 0.0;
		chart_pan(s, &l, -delta);
		s->pointer = in->at;
		ui_ctx_dirty(c);
		ui_input_cursor(ic, UI_CURSOR_GRABBING);
		return true;
	}
	if (s->dragging == (uint8_t)CHART_DRAG_MAP)
	{
		chart_map_to(s, &l, in->at.x);
		ui_ctx_dirty(c);
		return true;
	}
	{
		const uint64_t prev_hot = s->hot;
		const ld_pointf prev_ptr = s->pointer;
		const bool has_crosshair = chart_zooms(l.style) && l.style != (uint32_t)UI_CHART_TIMELINE;
		const bool was_in_plot = has_crosshair && prev_hot != 0 && ld_rectf_contains(l.plot, prev_ptr);
		const bool now_in_plot = has_crosshair && ld_rectf_contains(l.plot, in->at);
		s->pointer = in->at;
		chart_set_hot(s, cd, chart_hit(cd, &l, in->at));
		if (s->hot != prev_hot || (s->hot != 0 && now_in_plot && (in->at.y != prev_ptr.y || !was_in_plot)) ||
		    (was_in_plot && !now_in_plot))
		{
			ui_ctx_dirty(c);
		}
	}
	ui_input_cursor(ic, l.zoomed && ld_rectf_contains(l.plot, in->at) ? UI_CURSOR_GRAB : UI_CURSOR_ARROW);
	return true;
}

static bool chart_press(ui_input_ctx* ic, ui_ctx* c, const ui_def* d, ui_chart_state* s, const chart_data* cd,
                        const ui_input* in)
{
	const chart_layout l = chart_lay_out(c, d, s, cd);
	const bool whole = l.style == (uint32_t)UI_CHART_PIE || l.style == (uint32_t)UI_CHART_SPECTRUM;
	if (in->button != (uint16_t)UI_POINTER_LEFT)
	{
		return false;
	}
	if ((ui_ctx_control(c)->flags & UI_FOCUSABLE) != 0)
	{
		ui_input_focus(ic);
	}
	if (!ld_rectf_is_empty(l.map) && ld_rectf_contains(l.map, in->at))
	{
		s->dragging = (uint8_t)CHART_DRAG_MAP;
		s->grab_first = l.x_lo;
		ui_input_capture(ic);
		chart_map_to(s, &l, in->at.x);
		ui_ctx_dirty(c);
		return true;
	}
	if (!ld_rectf_contains(whole ? l.inner : l.plot, in->at))
	{
		return false;
	}
	if (in->clicks >= 2)
	{
		const uint32_t pos = chart_hit(cd, &l, in->at);
		if (pos != UINT32_MAX)
		{
			(void)ui_emit(ic, (uint16_t)UI_EV_OPEN, chart_key(cd, pos));
		}
		return true;
	}
	s->dragging = (uint8_t)CHART_DRAG_PRESSED;
	s->pointer = in->at;
	ui_input_capture(ic);
	return true;
}

static bool chart_release(ui_input_ctx* ic, ui_ctx* c, const ui_def* d, ui_chart_state* s, const chart_data* cd,
                          const ui_input* in)
{
	const uint8_t was = s->dragging;
	if (in->button != (uint16_t)UI_POINTER_LEFT || was == (uint8_t)CHART_DRAG_NONE)
	{
		return false;
	}
	s->dragging = (uint8_t)CHART_DRAG_NONE;
	ui_input_release(ic);
	s->pointer = in->at;
	if (was == (uint8_t)CHART_DRAG_PRESSED)
	{
		const chart_layout l = chart_lay_out(c, d, s, cd);
		const uint32_t pos = chart_hit(cd, &l, in->at);
		if (pos != UINT32_MAX)
		{
			chart_select(ic, s, cd, pos);
		}
		ui_ctx_dirty(c);
		return true;
	}
	chart_changed_view(ic);
	return true;
}

static bool chart_wheel(ui_input_ctx* ic, ui_ctx* c, const ui_def* d, ui_chart_state* s, const chart_data* cd,
                        const ui_input* in)
{
	const chart_layout l = chart_lay_out(c, d, s, cd);
	if (!chart_zooms(l.style) || cd->count == 0)
	{
		return false;
	}
	if (ui_ctrl_has_primary_mod(in->mods))
	{
		/* Control and the wheel zoom about the pointer, a notch a fifth of a doubling. */
		const double notches = (double)(-in->delta.y / chart_notch);
		const double about = ld_rectf_contains(l.plot, in->at) ? chart_x_at(&l, in->at.x) : (l.x_lo + l.x_hi) * 0.5;
		chart_zoom(s, &l, pow(2.0, notches / 5.0), about);
		chart_changed_view(ic);
		return true;
	}
	if (!l.zoomed)
	{
		return false;
	}
	{
		/* The wheel pans what shows, a dip of the wheel a dip of the plot. */
		const float by = in->delta.x != 0.0f ? in->delta.x : in->delta.y;
		const float width = l.plot.width;
		chart_pan(s, &l, width > 0.0f ? (double)(by / width) * (l.x_hi - l.x_lo) : 0.0);
	}
	chart_changed_view(ic);
	return true;
}

static bool chart_on_key(ui_input_ctx* ic, ui_ctx* c, const ui_def* d, ui_chart_state* s, const chart_data* cd,
                         const ui_input* in)
{
	const chart_layout l = chart_lay_out(c, d, s, cd);
	const uint32_t pos = chart_find(cd, s->hot, s->hot_at);
	const double about = pos != UINT32_MAX ? chart_x(cd, pos) : (l.x_lo + l.x_hi) * 0.5;
	uint32_t target = 0;
	if (!ui_key_plain(in) || cd->count == 0)
	{
		return false;
	}
	switch (in->key)
	{
	case UI_KEY_LEFT: target = pos == UINT32_MAX ? (l.last > 0 ? l.last - 1 : 0) : (pos > 0 ? pos - 1 : 0); break;
	case UI_KEY_RIGHT: target = pos == UINT32_MAX ? l.first : (pos + 1 < cd->count ? pos + 1 : pos); break;
	case UI_KEY_HOME: target = 0; break;
	case UI_KEY_END: target = cd->count - 1; break;
	case UI_KEY_ENTER:
		if (pos == UINT32_MAX)
		{
			return false;
		}
		(void)ui_emit(ic, (uint16_t)UI_EV_OPEN, s->hot);
		return true;
	case UI_KEY_ESCAPE:
		if (!l.zoomed)
		{
			return false;
		}
		s->x_first = 0.0;
		s->x_last = 0.0;
		chart_changed_view(ic);
		return true;
	case UI_KEY_ADD:
	case UI_KEY_EQUALS:
	case UI_KEY_SUBTRACT:
	case UI_KEY_MINUS:
		if (!chart_zooms(l.style))
		{
			return false;
		}
		chart_zoom(s, &l, in->key == (uint16_t)UI_KEY_ADD || in->key == (uint16_t)UI_KEY_EQUALS ? 1.5 : 1.0 / 1.5,
		           about);
		chart_changed_view(ic);
		return true;
	default: return false;
	}
	if (chart_reveal_pos(s, cd, &l, target))
	{
		chart_changed_view(ic);
	}
	chart_select(ic, s, cd, target);
	return true;
}

static bool chart_input(ui_input_ctx* ic, const ui_def* d, void* state, const ui_input* in)
{
	ui_ctx* c = ui_input_base(ic);
	ui_chart_state* s = state;
	const chart_data cd = chart_data_of(&s->binding);
	if (ui_ctx_disabled(c) && in->kind != UI_IN_CAPTURE_LOST)
	{
		return false;
	}
	switch (in->kind)
	{
	case UI_IN_POINTER_MOVE: return chart_move(ic, c, d, s, &cd, in);
	case UI_IN_POINTER_DOWN: return chart_press(ic, c, d, s, &cd, in);
	case UI_IN_POINTER_UP: return chart_release(ic, c, d, s, &cd, in);
	case UI_IN_POINTER_LEAVE:
		if (s->dragging == (uint8_t)CHART_DRAG_NONE && s->hot != 0)
		{
			s->hot = 0;
			ui_ctx_dirty(c);
		}
		return false;
	case UI_IN_CAPTURE_LOST:
		s->dragging = (uint8_t)CHART_DRAG_NONE;
		ui_ctx_dirty(c);
		return true;
	case UI_IN_WHEEL: return chart_wheel(ic, c, d, s, &cd, in);
	case UI_IN_ZOOM:
	{
		const chart_layout l = chart_lay_out(c, d, s, &cd);
		if (!chart_zooms(l.style) || cd.count == 0 || !(in->delta.x > 0.0f))
		{
			return false;
		}
		chart_zoom(s, &l, (double)in->delta.x,
		           ld_rectf_contains(l.plot, in->at) ? chart_x_at(&l, in->at.x) : (l.x_lo + l.x_hi) * 0.5);
		chart_changed_view(ic);
		return true;
	}
	case UI_IN_KEY_DOWN: return chart_on_key(ic, c, d, s, &cd, in);
	default: return false;
	}
}

/* ---- The snapshot and the agent ------------------------------------------------------------------------------- */

/* Whether the record at pos shows: in the window of x, or a span over it; a pie's and a spectrum's all show. */
static bool chart_shows(const chart_data* cd, const chart_layout* l, uint32_t pos)
{
	double x;
	double half;
	if (!chart_zooms(l->style))
	{
		return true;
	}
	x = chart_x(cd, pos);
	if (l->style == (uint32_t)UI_CHART_TIMELINE)
	{
		return chart_end(cd, pos) >= l->x_lo && x <= l->x_hi;
	}
	half = chart_slotted(l->style) ? l->slot * 0.5 : 0.0;
	return x + half >= l->x_lo && x - half <= l->x_hi;
}

/* The records that show, as nodes below the chart's - to CHART_RECORDS of them, about the one under the cursor, else
   the newest - each with its name, its values and where it lies. */
static void chart_snapshot(ui_snapshot_ctx* sc, const ui_def* d, void* state, ui_snapshot_entry* node)
{
	ui_ctx* c = ui_snapshot_base(sc);
	const ui_chart_state* s = state;
	const chart_data cd = chart_data_of(&s->binding);
	const uint32_t style = chart_style(d);
	uint8_t name_storage[CHART_TEXT];
	uint8_t text_storage[CHART_READOUT];
	chart_layout l;
	uint32_t from;
	uint32_t to;
	uint32_t hot;
	uint32_t pos;
	node->text = chart_names[style];
	node->value = (double)cd.count;
	if (cd.count == 0)
	{
		return;
	}
	node->actions |= (uint64_t)(UI_CAN_SELECT | UI_CAN_OPEN);
	l = chart_lay_out(c, d, s, &cd);
	if (chart_zooms(style))
	{
		node->actions |= (uint64_t)UI_CAN_SCROLL;
	}
	if (l.zoomed)
	{
		node->state |= (uint64_t)UI_STATE_SCROLLABLE;
	}
	from = chart_zooms(style) && style != (uint32_t)UI_CHART_TIMELINE ? l.first : 0;
	to = chart_zooms(style) && style != (uint32_t)UI_CHART_TIMELINE ? l.last : cd.count;
	if (to - from > (uint32_t)CHART_RECORDS)
	{
		hot = chart_find(&cd, s->hot, s->hot_at);
		if (hot != UINT32_MAX && hot >= from && hot < to)
		{
			from = hot > from + (uint32_t)CHART_RECORDS / 2 ? hot - (uint32_t)CHART_RECORDS / 2 : from;
			to = from + (uint32_t)CHART_RECORDS < to ? from + (uint32_t)CHART_RECORDS : to;
		}
		else
		{
			from = to - (uint32_t)CHART_RECORDS;
		}
	}
	for (pos = from; pos < to; ++pos)
	{
		const uint8_t* bytes = chart_record(&cd, pos);
		ld_string_buf name = ld_string_buf_make(dd_slice_u8_make(name_storage, sizeof name_storage));
		ld_string_buf text = ld_string_buf_make(dd_slice_u8_make(text_storage, sizeof text_storage));
		ui_snapshot_entry entry;
		if (!chart_shows(&cd, &l, pos))
		{
			continue;
		}
		chart_record_label(c, &cd, pos, &name);
		chart_record_values(c, &cd, style, pos, 0, &text);
		memset(&entry, 0, sizeof entry);
		entry.key = ui_record_key(cd.b, bytes);
		entry.name = ld_string_buf_text(&name);
		entry.text = ld_string_buf_text(&text);
		entry.value = cd.series > 0 ? ui_field_f64(cd.values[0], bytes)
		                            : (cd.close != NULL ? ui_field_f64(cd.close, bytes) : 0.0);
		entry.bounds = chart_record_bounds(&cd, &l, pos);
		entry.role = (uint32_t)UI_ROLE_LIST_ITEM;
		entry.actions = (uint64_t)(UI_CAN_SELECT | UI_CAN_OPEN);
		if ((ui_record_state(cd.b, bytes) & UI_ITEM_SELECTED) != 0)
		{
			entry.state |= (uint64_t)UI_STATE_SELECTED;
		}
		if (!ui_snapshot_add(sc, &entry))
		{
			break;
		}
	}
}

static dd_status chart_act(ui_input_ctx* ic, const ui_def* d, void* state, const ui_action* action)
{
	ui_ctx* c = ui_input_base(ic);
	ui_chart_state* s = state;
	const chart_data cd = chart_data_of(&s->binding);
	const chart_layout l = chart_lay_out(c, d, s, &cd);
	uint32_t pos;
	switch (action->kind)
	{
	case UI_DO_SELECT:
	case UI_DO_OPEN:
		pos = chart_find(&cd, action->key, s->hot_at);
		if (pos == UINT32_MAX)
		{
			return DD_NOT_FOUND;
		}
		if (chart_reveal_pos(s, &cd, &l, pos))
		{
			chart_changed_view(ic);
		}
		if (action->kind == (uint32_t)UI_DO_SELECT)
		{
			chart_select(ic, s, &cd, pos);
		}
		else
		{
			(void)ui_emit(ic, (uint16_t)UI_EV_OPEN, action->key);
		}
		return DD_OK;
	case UI_DO_SCROLL:
		if (!chart_zooms(l.style))
		{
			return DD_UNSUPPORTED;
		}
		if (action->key != 0)
		{
			pos = chart_find(&cd, action->key, s->hot_at);
			if (pos == UINT32_MAX)
			{
				return DD_NOT_FOUND;
			}
			if (chart_reveal_pos(s, &cd, &l, pos))
			{
				chart_changed_view(ic);
			}
			return DD_OK;
		}
		if (l.plot.width > 0.0f)
		{
			chart_pan(s, &l, (double)(action->delta.x / l.plot.width) * (l.x_hi - l.x_lo));
		}
		chart_changed_view(ic);
		return DD_OK;
	default: return DD_UNSUPPORTED;
	}
}

/* ---- The rest of its life ------------------------------------------------------------------------------------- */

static const char* chart_check(const ui_check* k)
{
	const ui_def* d = &k->defs[k->row];
	if (d->style > (uint16_t)UI_CHART_SPECTRUM)
	{
		return "a chart's style is one of UI_CHART_*";
	}
	if (d->min > d->max || !isfinite(d->min) || !isfinite(d->max))
	{
		return "a chart's min may not lie above its max";
	}
	return NULL;
}

static void chart_init(ui_ctx* c, const ui_def* d, void* state)
{
	ui_chart_state* s = state;
	(void)c;
	(void)d;
	s->dragging = (uint8_t)CHART_DRAG_NONE;
}

/* The application wrote the state - its window, its ring's first record, follow - or the records themselves. */
static void chart_update(ui_ctx* c, const ui_def* d, void* state)
{
	chart_follow(d, (ui_chart_state*)state);
	ui_ctx_dirty(c);
}

static void chart_measure(ui_layout* l, const ui_def* d, void* state, ld_sizef avail, ld_sizef* out)
{
	(void)l;
	(void)d;
	(void)state;
	*out = ui_sizef(ui_minf(chart_natural_width, avail.width), ui_minf(chart_natural_height, avail.height));
}

static dd_status chart_bind(ui_ctx* c, const ui_def* d, void* state, const ui_bound* bound)
{
	ui_chart_state* s = state;
	switch (bound->kind)
	{
	case UI_BOUND_NONE:
		memset(&s->binding, 0, sizeof s->binding);
		s->hot = 0;
		s->hot_at = 0;
		s->dragging = (uint8_t)CHART_DRAG_NONE;
		ui_ctx_dirty(c);
		return DD_OK;
	case UI_BOUND_RECORDS:
	{
		const chart_data cd = chart_data_of(&bound->as.records);
		const uint32_t style = chart_style(d);
		bool fits = cd.series > 0;
		if (style == (uint32_t)UI_CHART_CANDLE)
		{
			fits = cd.open != NULL && cd.high != NULL && cd.low != NULL && cd.close != NULL;
		}
		else if (style == (uint32_t)UI_CHART_TIMELINE)
		{
			fits = cd.time != NULL && (cd.time_end != NULL || cd.series > 0);
		}
		if (!fits)
		{
			return DD_INVALID_ARGUMENT;
		}
		s->binding = bound->as.records;
		{
			/* The key under the cursor stays where it is still bound. */
			const chart_data now = chart_data_of(&s->binding);
			chart_set_hot(s, &now, chart_find(&now, s->hot, s->hot_at));
		}
		chart_follow(d, s);
		ui_ctx_dirty(c);
		return DD_OK;
	}
	case UI_BOUND_TEXT:
	case UI_BOUND_DOCUMENT:
	case UI_BOUND_DIFF:
	case UI_BOUND_BYTES:
	case UI_BOUND_CELLS:
	case UI_BOUND_PIXELS:
	case UI_BOUND_FORM: return DD_INVALID_ARGUMENT;
	}
	return DD_INVALID_ARGUMENT;
}

/* A record changed - a ring took a sample - or every one did. */
static void chart_changed(ui_ctx* c, const ui_def* d, void* state, uint64_t key)
{
	(void)key;
	chart_follow(d, (ui_chart_state*)state);
	ui_ctx_dirty(c);
}

static void chart_reveal(ui_ctx* c, const ui_def* d, void* state, uint64_t key)
{
	ui_chart_state* s = state;
	const chart_data cd = chart_data_of(&s->binding);
	const uint32_t pos = chart_find(&cd, key, s->hot_at);
	if (pos != UINT32_MAX)
	{
		const chart_layout l = chart_lay_out(c, d, s, &cd);
		if (chart_reveal_pos(s, &cd, &l, pos))
		{
			ui_ctx_dirty(c);
		}
	}
}

static void chart_close(ui_ctx* c, const ui_def* d, void* state)
{
	ui_chart_state* s = state;
	(void)c;
	(void)d;
	s->dragging = (uint8_t)CHART_DRAG_NONE;
}

static const ui_kind_ops chart_ops = {
	.kind = (uint32_t)UI_CHART,
	.state_size = (uint32_t)sizeof(ui_chart_state),
	.state_align = (uint32_t)_Alignof(ui_chart_state),
	.flags = (uint32_t)(UI_KIND_STATE | UI_KIND_BINDS | UI_KIND_WHEEL | UI_KIND_HOVER),
	.role = (uint32_t)UI_ROLE_CHART,
	.check = chart_check,
	.init = chart_init,
	.update = chart_update,
	.measure = chart_measure,
	.paint = chart_paint,
	.input = chart_input,
	.bind = chart_bind,
	.changed = chart_changed,
	.reveal = chart_reveal,
	.snapshot = chart_snapshot,
	.act = chart_act,
	.close = chart_close,
};

const ui_kind_ops* ui_ops_chart(void)
{
	return &chart_ops;
}
