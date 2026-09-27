// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: the highlighter of source code, which txt_highlight_line calls for every language that has a lexer.

#ifndef TXT_SYNTAX_INTERNAL_H
#define TXT_SYNTAX_INTERNAL_H

#include "libdesktop/text/syntax.h"

/* As txt_highlight_line, for a language with a lexer; the cookie is the lexer's state. */
uint64_t txt_highlight_code(txt_language language, uint64_t cookie, dd_string line, txt_block_slice room,
                            size_t* count);

#endif
