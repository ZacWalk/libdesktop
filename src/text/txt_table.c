// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: table cells and measured text fitting - pipe and CSV cell splitting and ellipsis truncation.

#include "libdesktop/text/table.h"
#include "libdesktop/text/utf.h"

#include <string.h>

// ---- Cells ----------------------------------------------------------------------------------------------------------

dd_string txt_trim_cell(const dd_string text)
{
	size_t start = 0;
	while (start < text.len && text.p[start] == ' ')
	{
		++start;
	}
	size_t end = text.len;
	while (end > start && text.p[end - 1] == ' ')
	{
		--end;
	}
	const dd_string trimmed = {text.p + start, end - start};
	return trimmed;
}

dd_status txt_split_pipe_cells(const dd_string line, const dd_slice_string cells, size_t* count)
{
	LD_CHECK(count != NULL);
	*count = 0;
	if (cells.len < line.len + 1)
	{
		*count = line.len + 1;
		return DD_TOO_SMALL;
	}

	size_t pos = 0;
	size_t n = 0;
	while (pos < line.len && line.p[pos] == ' ')
	{
		pos++;
	}
	if (pos < line.len && line.p[pos] == '|')
	{
		pos++;
	}

	while (pos < line.len)
	{
		size_t next = pos;
		while (next < line.len && line.p[next] != '|')
		{
			++next;
		}
		if (next == line.len)
		{
			const dd_string tail = txt_trim_cell((dd_string){line.p + pos, line.len - pos});
			if (tail.len != 0)
			{
				cells.p[n++] = (dd_string){line.p + pos, line.len - pos};
			}
			break;
		}
		cells.p[n++] = (dd_string){line.p + pos, next - pos};
		pos = next + 1;
	}
	*count = n;
	return DD_OK;
}

dd_status txt_split_csv_cells(const dd_string line, const dd_slice_string cells, const dd_slice_u8 storage,
                              const bool unescape, size_t* count)
{
	LD_CHECK(count != NULL);
	*count = 0;
	if (cells.len < line.len + 1)
	{
		*count = line.len + 1;
		return DD_TOO_SMALL;
	}
	if (unescape && storage.len < line.len)
	{
		return DD_TOO_SMALL;
	}

	size_t pos = 0;
	size_t n = 0;
	bool after_delimiter = false;
	size_t stored = 0;

	while (pos < line.len)
	{
		if (line.p[pos] == '"')
		{
			// A quoted field: up to the closing quote, a doubled quote inside it being one quote.
			const size_t quote_start = pos + 1;
			size_t end = quote_start;
			bool escaped = false;
			while (end < line.len)
			{
				if (line.p[end] == '"')
				{
					if (end + 1 < line.len && line.p[end + 1] == '"')
					{
						end += 2;
						escaped = true;
						continue;
					}
					break;
				}
				end++;
			}

			const dd_string field = {line.p + quote_start, end - quote_start};
			if (escaped && unescape)
			{
				const size_t start = stored;
				for (size_t i = 0; i < field.len; ++i)
				{
					storage.p[stored++] = field.p[i];
					if (field.p[i] == '"' && i + 1 < field.len && field.p[i + 1] == '"')
					{
						++i;
					}
				}
				cells.p[n++] = (dd_string){storage.p + start, stored - start};
			}
			else
			{
				cells.p[n++] = field;
			}

			pos = end < line.len ? end + 1 : end;
			while (pos < line.len && (line.p[pos] == ' ' || line.p[pos] == '\t'))
			{
				pos++;
			}
			after_delimiter = pos < line.len && line.p[pos] == ',';
			if (after_delimiter)
			{
				pos++;
			}
		}
		else
		{
			size_t next = pos;
			while (next < line.len && line.p[next] != ',')
			{
				++next;
			}
			if (next == line.len)
			{
				cells.p[n++] = (dd_string){line.p + pos, line.len - pos};
				after_delimiter = false;
				break;
			}
			cells.p[n++] = (dd_string){line.p + pos, next - pos};
			pos = next + 1;
			after_delimiter = true;
		}
	}

	if (after_delimiter)
	{
		cells.p[n++] = (dd_string){line.p + line.len, 0};
	}
	*count = n;
	return DD_OK;
}

// ---- Measured text --------------------------------------------------------------------------------------------------

static int32_t tbl_width(const txt_measure* m, const dd_string text)
{
	return m->width(m->ctx, text);
}

dd_status txt_fit_text(const txt_measure* m, const dd_string text, const int32_t width, const dd_slice_u8 storage,
                       dd_string* out)
{
	LD_CHECK(m != NULL && out != NULL);
	if (text.len == 0 || tbl_width(m, text) <= width)
	{
		*out = text;
		return DD_OK;
	}

	static const uint8_t ellipsis_bytes[] = {0xE2, 0x80, 0xA6};
	const dd_string ellipsis = {ellipsis_bytes, sizeof ellipsis_bytes};
	const int32_t available = width - tbl_width(m, ellipsis);
	size_t fits = 0;
	size_t unfit = txt_utf8_count(text);

	while (fits + 1 < unfit)
	{
		const size_t mid = fits + (unfit - fits) / 2;
		const size_t bytes = txt_utf8_truncate(text, mid);
		if (tbl_width(m, (dd_string){text.p, bytes}) <= available)
		{
			fits = mid;
		}
		else
		{
			unfit = mid;
		}
	}

	const size_t kept = txt_utf8_truncate(text, fits);
	if (storage.len < kept + ellipsis.len)
	{
		return DD_TOO_SMALL;
	}
	memcpy(storage.p, text.p, kept);
	memcpy(storage.p + kept, ellipsis.p, ellipsis.len);
	*out = (dd_string){storage.p, kept + ellipsis.len};
	return DD_OK;
}

// The next word of text from pos: the bytes between its spaces, after the spaces that come first. Returns false when
// none is left.
