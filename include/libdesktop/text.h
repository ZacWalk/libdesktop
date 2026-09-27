// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: text, the umbrella of the text and data no window needs: UTF-8 and UTF-16, case, comparison, wildcards,
// fuzzy matching, dates, base64, JSON read and written, numbers and strings, the text buffer, the lexers and
// highlighters of source code, Markdown and table layout. It sits on base alone and makes no system call. Each header
// compiles alone as C and as C++.

#ifndef LIBDESKTOP_TEXT_H
#define LIBDESKTOP_TEXT_H

#include "libdesktop/text/utf.h"
#include "libdesktop/text/case.h"
#include "libdesktop/text/compare.h"
#include "libdesktop/text/wildcard.h"
#include "libdesktop/text/fuzzy.h"
#include "libdesktop/text/date.h"
#include "libdesktop/text/base64.h"
#include "libdesktop/text/json.h"
#include "libdesktop/text/json_write.h"
#include "libdesktop/text/number.h"
#include "libdesktop/text/strings.h"
#include "libdesktop/text/lex.h"
#include "libdesktop/text/syntax.h"
#include "libdesktop/text/markdown.h"
#include "libdesktop/text/buffer.h"
#include "libdesktop/text/measure.h"
#include "libdesktop/text/table.h"

#endif
