# This file is part of libdesktop, a platform layer for desktop applications
# Copyright 2026  Zac Walker
#
# This Source Code Form is subject to the terms of the Mozilla Public
# License, v. 2.0. If a copy of the MPL was not distributed with this
# file, You can obtain one at https://mozilla.org/MPL/2.0/.

"""Answer golden records of tests/data/golden by a reference written apart from src/text.

Usage: python tools/text/ref_text.py [--check | --write]

Each record names texts, in hex ("-" for the empty text), and an answer. The records answered here:
  text_compare.txt  icmp <a> <b> <value>, natural <a> <b> <value>, fnv <text> <hash>, lower <text> <lowered>,
                    upper <text> <uppered>; every record.
  text_strings.txt  starts <text> <prefix> <0|1>; the records whose texts decode to ASCII and U+FFFD alone.
  text_table.txt    codepoints <text> <count>; every record.
  text_wildcard.txt matched <text> <offset> <query> <length> and wildcard <text> <pattern> <0|1>, the records whose
                    texts decode to ASCII and U+FFFD alone; is_wildcard <text> <0|1>, every record.

The reference decodes UTF-8 by the Unicode standard's table of well-formed sequences, each byte that starts none being
U+FFFD, and folds case by tests/data/golden/text_case.txt, the mappings an earlier implementation answered. It follows
compare.h's, case.h's, strings.h's, table.h's and wildcard.h's documented rules; the search fold of ASCII (whitespace
as a space, letters lowered) is the one it knows, so records with other text are left to the implementation they
were recorded from. --check reports the records whose answer differs from the reference's; --write rewrites the
answers, keeping the texts, and was run when the decoder became strict and the natural order gained its tie-break,
and again when '?' became a wildcard everywhere and the backslash escape was dropped.
"""

import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
GOLDEN = ROOT / "tests" / "data" / "golden"


def load_case():
    lower, upper = {}, {}
    for line in (GOLDEN / "text_case.txt").read_text().splitlines():
        tag, cp, mapped = line.split()
        (lower if tag == "lower" else upper)[int(cp, 16)] = int(mapped, 16)
    return lower, upper


LOWER, UPPER = load_case()


def decode(b):
    """The code points of b and where each starts."""
    cps, starts = [], []
    i = 0
    while i < len(b):
        starts.append(i)
        n = 0
        lead = b[i]
        if lead < 0x80:
            n = 1
        elif 0xC2 <= lead <= 0xDF:
            n = 2
        elif 0xE0 <= lead <= 0xEF:
            n = 3
        elif 0xF0 <= lead <= 0xF4:
            n = 4
        ok = n > 0 and i + n <= len(b)
        if ok and n > 1:
            second = b[i + 1]
            low, high = 0x80, 0xBF
            if lead == 0xE0:
                low = 0xA0
            elif lead == 0xED:
                high = 0x9F
            elif lead == 0xF0:
                low = 0x90
            elif lead == 0xF4:
                high = 0x8F
            ok = low <= second <= high and all(0x80 <= c <= 0xBF for c in b[i + 2 : i + n])
        if ok:
            cps.append(ord(b[i : i + n].decode("utf-8")))
            i += n
        else:
            cps.append(0xFFFD)
            i += 1
    return cps


def lower(cp):
    return LOWER.get(cp, cp) if cp <= 0xFFFF else cp


def upper(cp):
    return UPPER.get(cp, cp) if cp <= 0xFFFF else cp


def icmp(a, b):
    if not a and not b:
        return 0
    if not a:
        return 1
    if not b:
        return -1
    ca, cb = decode(a), decode(b)
    cl = cr = 0
    for x, y in zip(ca, cb):
        cl, cr = lower(x), lower(y)
        if cl != cr:
            return -1 if cl < cr else 1
    if len(ca) == len(cb):
        return 0
    if len(ca) < len(cb):
        return -cr if cr != 0 else -1
    return cl if cl != 0 else 1


def elements(b):
    """The natural order's elements: ('d', digits without leading zeros, zeros) for a run of digits, else ('c', cp)."""
    out = []
    cps = decode(b)
    i = 0
    while i < len(cps):
        if 0x30 <= cps[i] <= 0x39:
            j = i
            while j < len(cps) and 0x30 <= cps[j] <= 0x39:
                j += 1
            run = "".join(chr(c) for c in cps[i:j])
            significant = run.lstrip("0")
            out.append(("d", significant, len(run) - len(significant)))
            i = j
        else:
            out.append(("c", lower(cps[i])))
            i += 1
    return out


def element_order(x, y):
    if x[0] == "d" and y[0] == "d":
        if len(x[1]) != len(y[1]):
            return -1 if len(x[1]) < len(y[1]) else 1
        if x[1] != y[1]:
            return -1 if x[1] < y[1] else 1
        if x[2] != y[2]:
            return -1 if x[2] < y[2] else 1
        return 0
    # A run against a code point answers as the run's first digit, the leading zero counted.
    fx = ord("0") if x[0] == "d" and x[2] else (ord(x[1][0]) if x[0] == "d" else x[1])
    fy = ord("0") if y[0] == "d" and y[2] else (ord(y[1][0]) if y[0] == "d" else y[1])
    return -1 if fx < fy else 1 if fx > fy else 0


def natural(a, b):
    if not a or not b:
        return 0 if len(a) == len(b) else 1 if not a else -1
    ea, eb = elements(a), elements(b)
    for x, y in zip(ea, eb):
        order = element_order(x, y)
        if order:
            return order
    if len(ea) != len(eb):
        return -1 if len(ea) < len(eb) else 1
    return -1 if a < b else 1 if a > b else 0


def fnv(b):
    h = 2166136261
    for cp in decode(b):
        h = ((h ^ lower(cp)) * 16777619) & 0xFFFFFFFF
    return h


def mapped(b, fn):
    return "".join(chr(fn(cp)) for cp in decode(b)).encode("utf-8", "surrogatepass")


def unhex(text):
    return b"" if text == "-" else bytes.fromhex(text)


def tohex(b):
    return b.hex() if b else "-"


def search_fold(cp):
    """The search fold of an ASCII code point, or None for one the reference does not know."""
    if 0x09 <= cp <= 0x0D:
        return 0x20
    if 0x41 <= cp <= 0x5A:
        return cp + 0x20
    if cp < 0x80 or cp == 0xFFFD:
        return cp
    return None


def known(*texts):
    return all(search_fold(cp) is not None for t in texts for cp in decode(t))


def spans(b):
    """Each code point of b with the byte offset just past it."""
    out, i = [], 0
    for cp in decode(b):
        i += 1 if cp == 0xFFFD and not b[i : i + 3] == b"\xef\xbf\xbd" else len(chr(cp).encode("utf-8", "surrogatepass"))
        out.append((cp, i))
    return out


def starts(text, prefix):
    if text == prefix:
        return True
    if len(text) < len(prefix):
        return False
    a, b = decode(text), decode(prefix)
    return len(a) >= len(b) and all(search_fold(x) == search_fold(y) for x, y in zip(a, b))


def matched(text, offset, query):
    offset = min(offset, len(text))
    at = 0
    for (x, end), (y, _) in zip(spans(text[offset:]), spans(query)):
        if search_fold(x) != search_fold(y):
            break
        at = end
    return at


def compare_answer(fields):
    tag = fields[0]
    a = unhex(fields[1])
    if tag in ("icmp", "natural"):
        b = unhex(fields[2])
        return fields[:3] + [str(icmp(a, b) if tag == "icmp" else natural(a, b))]
    if tag == "fnv":
        return fields[:2] + [str(fnv(a))]
    return fields[:2] + [tohex(mapped(a, lower if tag == "lower" else upper))]


def strings_answer(fields):
    if fields[0] != "starts":
        return fields
    text, prefix = unhex(fields[1]), unhex(fields[2])
    if not known(text, prefix):
        return fields
    return fields[:3] + ["1" if starts(text, prefix) else "0"]


def table_answer(fields):
    if fields[0] != "codepoints":
        return fields
    return fields[:2] + [str(len(decode(unhex(fields[1]))))]


def wildcard_match(text, pattern):
    """wildcard.h's grammar: '*' any run of code points, '?' one code point, anything else itself once folded."""
    t, p = [search_fold(cp) for cp in decode(text)], [search_fold(cp) for cp in decode(pattern)]
    can = [True] + [False] * len(t)
    for w in p:
        if w == ord("*"):
            for i in range(1, len(t) + 1):
                can[i] = can[i] or can[i - 1]
        else:
            can = [False] + [can[i] and (w == ord("?") or w == t[i]) for i in range(len(t))]
    return can[len(t)]


def wildcard_answer(fields):
    tag = fields[0]
    if tag == "is_wildcard":
        return fields[:2] + ["1" if any(c in b"*?" for c in unhex(fields[1])) else "0"]
    if tag == "wildcard":
        text, pattern = unhex(fields[1]), unhex(fields[2])
        if not known(text, pattern):
            return fields
        return fields[:3] + ["1" if wildcard_match(text, pattern) else "0"]
    if tag != "matched":
        return fields
    text, query = unhex(fields[1]), unhex(fields[3])
    if not known(text, query):
        return fields
    return fields[:4] + [str(matched(text, int(fields[2]), query))]


FILES = {
    "text_compare.txt": compare_answer,
    "text_strings.txt": strings_answer,
    "text_table.txt": table_answer,
    "text_wildcard.txt": wildcard_answer,
}


def main():
    for name, answer in FILES.items():
        path = GOLDEN / name
        lines = path.read_text().splitlines()
        out, differ = [], 0
        for line in lines:
            fields = line.split()
            new = fields if not fields or line.startswith("#") else answer(fields)
            if new != fields:
                differ += 1
                if "--check" in sys.argv and differ <= 20:
                    print(name, line[:100], "->", new[-1])
            out.append(" ".join(new) if new != fields else line)
        print(f"{name}: {differ} of {len(lines)} records differ from the reference")
        if "--write" in sys.argv:
            path.write_bytes(("\n".join(out) + "\n").encode())


if __name__ == "__main__":
    main()
