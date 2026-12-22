// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: wildcard matching and the case-insensitive search over code points, each normalised for comparison, and the
// text part of a file selector: what is done with a pattern, a name and a selector's text.

#include "libdesktop/text/wildcard.h"
#include "libdesktop/text/case.h"
#include "libdesktop/text/compare.h"
#include "libdesktop/text/utf.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

// ---- Normalisation -------------------------------------------------------------------------------------------------

typedef struct txt_normal_entry
{
	uint32_t cp;
	uint32_t folded;
} txt_normal_entry;

// The code points at or above 0x80 that normalise to a plain ASCII character, sorted by code point for the binary
// search in txt_normal_find. The ASCII code points are answered first, by rule.
static const txt_normal_entry txt_normal_table[] = {
	{0x00AA, 'a'}, {0x00BA, 'o'}, {0x00C0, 'a'}, {0x00C1, 'a'}, {0x00C2, 'a'}, {0x00C3, 'a'}, {0x00C4, 'a'},
	{0x00C5, 'a'}, {0x00C7, 'c'}, {0x00C8, 'e'}, {0x00C9, 'e'}, {0x00CA, 'e'}, {0x00CB, 'e'}, {0x00CC, 'i'},
	{0x00CD, 'i'}, {0x00CE, 'i'}, {0x00CF, 'i'}, {0x00D0, 'd'}, {0x00D1, 'n'}, {0x00D2, 'o'}, {0x00D3, 'o'},
	{0x00D4, 'o'}, {0x00D5, 'o'}, {0x00D6, 'o'}, {0x00D8, 'o'}, {0x00D9, 'u'}, {0x00DA, 'u'}, {0x00DB, 'u'},
	{0x00DC, 'u'}, {0x00DD, 'y'}, {0x00DF, 's'}, {0x00E0, 'a'}, {0x00E1, 'a'}, {0x00E2, 'a'}, {0x00E3, 'a'},
	{0x00E4, 'a'}, {0x00E5, 'a'}, {0x00E7, 'c'}, {0x00E8, 'e'}, {0x00E9, 'e'}, {0x00EA, 'e'}, {0x00EB, 'e'},
	{0x00EC, 'i'}, {0x00ED, 'i'}, {0x00EE, 'i'}, {0x00EF, 'i'}, {0x00F0, 'd'}, {0x00F1, 'n'}, {0x00F2, 'o'},
	{0x00F3, 'o'}, {0x00F4, 'o'}, {0x00F5, 'o'}, {0x00F6, 'o'}, {0x00F8, 'o'}, {0x00F9, 'u'}, {0x00FA, 'u'},
	{0x00FB, 'u'}, {0x00FC, 'u'}, {0x00FD, 'y'}, {0x00FF, 'y'}, {0x0100, 'a'}, {0x0101, 'a'}, {0x0102, 'a'},
	{0x0103, 'a'}, {0x0104, 'a'}, {0x0105, 'a'}, {0x0106, 'c'}, {0x0107, 'c'}, {0x0108, 'c'}, {0x0109, 'c'},
	{0x010A, 'c'}, {0x010B, 'c'}, {0x010C, 'c'}, {0x010D, 'c'}, {0x010E, 'd'}, {0x010F, 'd'}, {0x0110, 'd'},
	{0x0111, 'd'}, {0x0112, 'e'}, {0x0113, 'e'}, {0x0114, 'e'}, {0x0115, 'e'}, {0x0116, 'e'}, {0x0117, 'e'},
	{0x0118, 'e'}, {0x0119, 'e'}, {0x011A, 'e'}, {0x011B, 'e'}, {0x011C, 'g'}, {0x011D, 'g'}, {0x011E, 'g'},
	{0x011F, 'g'}, {0x0120, 'g'}, {0x0121, 'g'}, {0x0122, 'g'}, {0x0123, 'g'}, {0x0124, 'h'}, {0x0125, 'h'},
	{0x0126, 'h'}, {0x0127, 'h'}, {0x0128, 'i'}, {0x0129, 'i'}, {0x012A, 'i'}, {0x012B, 'i'}, {0x012C, 'i'},
	{0x012D, 'i'}, {0x012E, 'i'}, {0x012F, 'i'}, {0x0130, 'i'}, {0x0131, 'i'}, {0x0132, 'i'}, {0x0133, 'i'},
	{0x0134, 'j'}, {0x0135, 'j'}, {0x0136, 'k'}, {0x0137, 'k'}, {0x0138, 'k'}, {0x0139, 'l'}, {0x013A, 'l'},
	{0x013B, 'l'}, {0x013C, 'l'}, {0x013D, 'l'}, {0x013E, 'l'}, {0x013F, 'l'}, {0x0140, 'l'}, {0x0141, 'l'},
	{0x0142, 'l'}, {0x0143, 'n'}, {0x0144, 'n'}, {0x0145, 'n'}, {0x0146, 'n'}, {0x0147, 'n'}, {0x0148, 'n'},
	{0x014C, 'o'}, {0x014D, 'o'}, {0x014E, 'o'}, {0x014F, 'o'}, {0x0150, 'o'}, {0x0151, 'o'}, {0x0154, 'r'},
	{0x0155, 'r'}, {0x0156, 'r'}, {0x0157, 'r'}, {0x0158, 'r'}, {0x0159, 'r'}, {0x015A, 's'}, {0x015B, 's'},
	{0x015C, 's'}, {0x015D, 's'}, {0x015E, 's'}, {0x015F, 's'}, {0x0160, 's'}, {0x0161, 's'}, {0x0162, 't'},
	{0x0163, 't'}, {0x0164, 't'}, {0x0165, 't'}, {0x0166, 't'}, {0x0167, 't'}, {0x0168, 'u'}, {0x0169, 'u'},
	{0x016A, 'u'}, {0x016B, 'u'}, {0x016C, 'u'}, {0x016D, 'u'}, {0x016E, 'u'}, {0x016F, 'u'}, {0x0170, 'u'},
	{0x0171, 'u'}, {0x0172, 'u'}, {0x0173, 'u'}, {0x0174, 'w'}, {0x0175, 'w'}, {0x0176, 'y'}, {0x0177, 'y'},
	{0x0178, 'y'}, {0x0179, 'z'}, {0x017A, 'z'}, {0x017B, 'z'}, {0x017C, 'z'}, {0x017D, 'z'}, {0x017E, 'z'},
	{0x017F, 's'}, {0x0180, 'b'}, {0x0181, 'b'}, {0x0182, 'b'}, {0x0183, 'b'}, {0x0184, '6'}, {0x0185, '6'},
	{0x0186, 'o'}, {0x0187, 'c'}, {0x0188, 'c'}, {0x0189, 'd'}, {0x018A, 'd'}, {0x018B, 'd'}, {0x018C, 'd'},
	{0x018D, 'd'}, {0x018E, 'e'}, {0x018F, 'e'}, {0x0190, 'e'}, {0x0191, 'f'}, {0x0192, 'f'}, {0x0193, 'g'},
	{0x0194, 'g'}, {0x0196, 'i'}, {0x0197, 'i'}, {0x0198, 'k'}, {0x0199, 'k'}, {0x019A, 'l'}, {0x019B, 'l'},
	{0x019C, 'm'}, {0x019D, 'n'}, {0x019E, 'n'}, {0x019F, 'o'}, {0x01A0, 'o'}, {0x01A1, 'o'}, {0x01A4, 'p'},
	{0x01A5, 'p'}, {0x01A7, '2'}, {0x01A8, '2'}, {0x01A9, 's'}, {0x01AA, 's'}, {0x01AB, 't'}, {0x01AC, 't'},
	{0x01AD, 't'}, {0x01AE, 't'}, {0x01AF, 'u'}, {0x01B0, 'u'}, {0x01B1, 'u'}, {0x01B2, 'v'}, {0x01B3, 'y'},
	{0x01B4, 'y'}, {0x01B5, 'z'}, {0x01B6, 'z'}, {0x01B7, 'z'}, {0x01B8, 'z'}, {0x01B9, 'z'}, {0x01BA, 'z'},
	{0x01BB, '2'}, {0x01BC, '5'}, {0x01BD, '5'}, {0x01BF, 'w'}, {0x01C6, 'd'}, {0x01CD, 'a'}, {0x01CE, 'a'},
	{0x01CF, 'i'}, {0x01D0, 'i'}, {0x01D1, 'o'}, {0x01D2, 'o'}, {0x01D3, 'u'}, {0x01D4, 'u'}, {0x01D5, 'u'},
	{0x01D6, 'u'}, {0x01D7, 'u'}, {0x01D8, 'u'}, {0x01D9, 'u'}, {0x01DA, 'u'}, {0x01DB, 'u'}, {0x01DC, 'u'},
	{0x01DD, 'e'}, {0x01DE, 'a'}, {0x01DF, 'a'}, {0x01E0, 'a'}, {0x01E1, 'a'}, {0x01E4, 'g'}, {0x01E5, 'g'},
	{0x01E6, 'g'}, {0x01E7, 'g'}, {0x01E8, 'k'}, {0x01E9, 'k'}, {0x01EA, 'o'}, {0x01EB, 'o'}, {0x01EC, 'o'},
	{0x01ED, 'o'}, {0x01EE, 'z'}, {0x01EF, 'z'}, {0x01F0, 'j'}, {0x01F4, 'g'}, {0x01F5, 'g'}, {0x01F7, 'w'},
	{0x01F8, 'n'}, {0x01F9, 'n'}, {0x01FA, 'a'}, {0x01FB, 'a'}, {0x01FE, 'o'}, {0x01FF, 'o'}, {0x0200, 'a'},
	{0x0201, 'a'}, {0x0202, 'a'}, {0x0203, 'a'}, {0x0204, 'e'}, {0x0205, 'e'}, {0x0206, 'e'}, {0x0207, 'e'},
	{0x0208, 'i'}, {0x0209, 'i'}, {0x020A, 'i'}, {0x020B, 'i'}, {0x020C, 'o'}, {0x020D, 'o'}, {0x020E, 'o'},
	{0x020F, 'o'}, {0x0210, 'r'}, {0x0211, 'r'}, {0x0212, 'r'}, {0x0213, 'r'}, {0x0214, 'u'}, {0x0215, 'u'},
	{0x0216, 'u'}, {0x0217, 'u'}, {0x0218, 's'}, {0x0219, 's'}, {0x021A, 't'}, {0x021B, 't'}, {0x021C, 'z'},
	{0x021D, 'z'}, {0x021E, 'h'}, {0x021F, 'h'}, {0x0220, 'n'}, {0x0221, 'd'}, {0x0224, 'z'}, {0x0225, 'z'},
	{0x0226, 'a'}, {0x0227, 'a'}, {0x0228, 'e'}, {0x0229, 'e'}, {0x022A, 'o'}, {0x022B, 'o'}, {0x022C, 'o'},
	{0x022D, 'o'}, {0x022E, 'o'}, {0x022F, 'o'}, {0x0230, 'o'}, {0x0231, 'o'}, {0x0232, 'y'}, {0x0233, 'y'},
	{0x0234, 'l'}, {0x0235, 'n'}, {0x0236, 't'}, {0x0250, 'a'}, {0x0251, 'a'}, {0x0252, 'a'}, {0x0253, 'b'},
	{0x0254, 'o'}, {0x0255, 'c'}, {0x0256, 'd'}, {0x0257, 'd'}, {0x0258, 'e'}, {0x0259, 'e'}, {0x025A, 'e'},
	{0x025B, 'e'}, {0x025C, 'e'}, {0x025D, 'e'}, {0x025E, 'e'}, {0x025F, 'j'}, {0x0260, 'g'}, {0x0261, 'g'},
	{0x0262, 'g'}, {0x0263, 'g'}, {0x0264, 'y'}, {0x0265, 'h'}, {0x0266, 'h'}, {0x0267, 'h'}, {0x0268, 'i'},
	{0x0269, 'i'}, {0x026A, 'i'}, {0x026B, 'l'}, {0x026C, 'l'}, {0x026D, 'l'}, {0x026F, 'm'}, {0x0270, 'm'},
	{0x0271, 'm'}, {0x0272, 'n'}, {0x0273, 'n'}, {0x0274, 'n'}, {0x0275, 'o'}, {0x0276, 'o'}, {0x0277, 'o'},
	{0x0279, 'r'}, {0x027A, 'r'}, {0x027B, 'r'}, {0x027C, 'r'}, {0x027D, 'r'}, {0x027E, 'r'}, {0x027F, 'r'},
	{0x0280, 'r'}, {0x0281, 'r'}, {0x0282, 's'}, {0x0283, 's'}, {0x0284, 'j'}, {0x0285, 's'}, {0x0286, 's'},
	{0x0287, 'y'}, {0x0288, 't'}, {0x0289, 'u'}, {0x028A, 'u'}, {0x028B, 'u'}, {0x028C, 'v'}, {0x028D, 'w'},
	{0x028E, 'y'}, {0x028F, 'y'}, {0x0290, 'z'}, {0x0291, 'z'}, {0x0292, 'z'}, {0x0293, 'z'}, {0x0297, 'c'},
	{0x0299, 'b'}, {0x029A, 'e'}, {0x029B, 'g'}, {0x029C, 'h'}, {0x029D, 'j'}, {0x029E, 'k'}, {0x029F, 'l'},
	{0x02A0, 'q'}, {0x02AC, 'w'}, {0x02AD, 't'}, {0x02AE, 'h'}, {0x02AF, 'h'}, {0x02B0, 'h'}, {0x02B1, 'h'},
	{0x02B2, 'j'}, {0x02B3, 'r'}, {0x02B4, 'r'}, {0x02B5, 'r'}, {0x02B6, 'r'}, {0x02B7, 'w'}, {0x02B8, 'y'},
	{0x02E1, 'l'}, {0x02E2, 's'}, {0x02E3, 'x'}, {0x1D00, 'a'}, {0x1D03, 'b'}, {0x1D04, 'c'}, {0x1D05, 'd'},
	{0x1D07, 'e'}, {0x1D08, 'e'}, {0x1D09, 'i'}, {0x1D0A, 'j'}, {0x1D0B, 'k'}, {0x1D0C, 'l'}, {0x1D0D, 'm'},
	{0x1D0E, 'n'}, {0x1D0F, 'o'}, {0x1D10, 'o'}, {0x1D11, 'o'}, {0x1D12, 'o'}, {0x1D13, 'o'}, {0x1D16, 'o'},
	{0x1D17, 'o'}, {0x1D18, 'p'}, {0x1D19, 'r'}, {0x1D1A, 'r'}, {0x1D1B, 't'}, {0x1D1C, 'u'}, {0x1D1D, 'u'},
	{0x1D1E, 'u'}, {0x1D1F, 'm'}, {0x1D20, 'v'}, {0x1D21, 'w'}, {0x1D22, 'z'}, {0x1D25, 'l'}, {0x1D2C, 'a'},
	{0x1D2E, 'b'}, {0x1D2F, 'b'}, {0x1D30, 'd'}, {0x1D31, 'e'}, {0x1D32, 'e'}, {0x1D33, 'g'}, {0x1D34, 'h'},
	{0x1D35, 'i'}, {0x1D36, 'j'}, {0x1D37, 'k'}, {0x1D38, 'l'}, {0x1D39, 'm'}, {0x1D3A, 'n'}, {0x1D3B, 'n'},
	{0x1D3C, 'o'}, {0x1D3D, 'o'}, {0x1D3E, 'p'}, {0x1D3F, 'r'}, {0x1D40, 't'}, {0x1D41, 'u'}, {0x1D42, 'w'},
	{0x1D43, 'a'}, {0x1D44, 'a'}, {0x1D46, 'a'}, {0x1D47, 'b'}, {0x1D48, 'd'}, {0x1D49, 'e'}, {0x1D4A, 'e'},
	{0x1D4B, 'e'}, {0x1D4C, 'e'}, {0x1D4D, 'g'}, {0x1D4E, 'i'}, {0x1D4F, 'k'}, {0x1D50, 'm'}, {0x1D51, 'g'},
	{0x1D52, 'o'}, {0x1D53, 'o'}, {0x1D54, 'o'}, {0x1D55, 'o'}, {0x1D56, 'p'}, {0x1D57, 't'}, {0x1D58, 'u'},
	{0x1D59, 'u'}, {0x1D5A, 'm'}, {0x1D5B, 'v'}, {0x1D62, 'i'}, {0x1D63, 'r'}, {0x1D64, 'u'}, {0x1D65, 'v'},
	{0x1E00, 'a'}, {0x1E01, 'a'}, {0x1E02, 'b'}, {0x1E03, 'b'}, {0x1E04, 'b'}, {0x1E05, 'b'}, {0x1E06, 'b'},
	{0x1E07, 'b'}, {0x1E08, 'c'}, {0x1E09, 'c'}, {0x1E0A, 'd'}, {0x1E0B, 'd'}, {0x1E0C, 'd'}, {0x1E0D, 'd'},
	{0x1E0E, 'd'}, {0x1E0F, 'd'}, {0x1E10, 'd'}, {0x1E11, 'd'}, {0x1E12, 'd'}, {0x1E13, 'd'}, {0x1E14, 'e'},
	{0x1E15, 'e'}, {0x1E16, 'e'}, {0x1E17, 'e'}, {0x1E18, 'e'}, {0x1E19, 'e'}, {0x1E1A, 'e'}, {0x1E1B, 'e'},
	{0x1E1C, 'e'}, {0x1E1D, 'e'}, {0x1E1E, 'f'}, {0x1E1F, 'f'}, {0x1E20, 'g'}, {0x1E21, 'g'}, {0x1E22, 'h'},
	{0x1E23, 'h'}, {0x1E24, 'h'}, {0x1E25, 'h'}, {0x1E26, 'h'}, {0x1E27, 'h'}, {0x1E28, 'h'}, {0x1E29, 'h'},
	{0x1E2A, 'h'}, {0x1E2B, 'h'}, {0x1E2C, 'i'}, {0x1E2D, 'i'}, {0x1E2E, 'i'}, {0x1E2F, 'i'}, {0x1E30, 'k'},
	{0x1E31, 'k'}, {0x1E32, 'k'}, {0x1E33, 'k'}, {0x1E34, 'k'}, {0x1E35, 'k'}, {0x1E36, 'l'}, {0x1E37, 'l'},
	{0x1E38, 'l'}, {0x1E39, 'l'}, {0x1E3A, 'l'}, {0x1E3B, 'l'}, {0x1E3C, 'l'}, {0x1E3D, 'l'}, {0x1E3E, 'm'},
	{0x1E3F, 'm'}, {0x1E40, 'm'}, {0x1E41, 'm'}, {0x1E42, 'm'}, {0x1E43, 'm'}, {0x1E44, 'n'}, {0x1E45, 'n'},
	{0x1E46, 'n'}, {0x1E47, 'n'}, {0x1E48, 'n'}, {0x1E49, 'n'}, {0x1E4A, 'n'}, {0x1E4B, 'n'}, {0x1E4C, 'o'},
	{0x1E4D, 'o'}, {0x1E4E, 'o'}, {0x1E4F, 'o'}, {0x1E50, 'o'}, {0x1E51, 'o'}, {0x1E52, 'o'}, {0x1E53, 'o'},
	{0x1E54, 'p'}, {0x1E55, 'p'}, {0x1E56, 'p'}, {0x1E57, 'p'}, {0x1E58, 'r'}, {0x1E59, 'r'}, {0x1E5A, 'r'},
	{0x1E5B, 'r'}, {0x1E5C, 'r'}, {0x1E5D, 'r'}, {0x1E5E, 'r'}, {0x1E5F, 'r'}, {0x1E60, 's'}, {0x1E61, 's'},
	{0x1E62, 's'}, {0x1E63, 's'}, {0x1E64, 's'}, {0x1E65, 's'}, {0x1E66, 's'}, {0x1E67, 's'}, {0x1E68, 's'},
	{0x1E69, 's'}, {0x1E6A, 't'}, {0x1E6B, 't'}, {0x1E6C, 't'}, {0x1E6D, 't'}, {0x1E6E, 't'}, {0x1E6F, 't'},
	{0x1E70, 't'}, {0x1E71, 't'}, {0x1E72, 'u'}, {0x1E73, 'u'}, {0x1E74, 'u'}, {0x1E75, 'u'}, {0x1E76, 'u'},
	{0x1E77, 'u'}, {0x1E78, 'u'}, {0x1E79, 'u'}, {0x1E7A, 'u'}, {0x1E7B, 'u'}, {0x1E7C, 'v'}, {0x1E7D, 'v'},
	{0x1E7E, 'v'}, {0x1E7F, 'v'}, {0x1E80, 'w'}, {0x1E81, 'w'}, {0x1E82, 'w'}, {0x1E83, 'w'}, {0x1E84, 'w'},
	{0x1E85, 'w'}, {0x1E86, 'w'}, {0x1E87, 'w'}, {0x1E88, 'w'}, {0x1E89, 'w'}, {0x1E8A, 'x'}, {0x1E8B, 'x'},
	{0x1E8C, 'x'}, {0x1E8D, 'x'}, {0x1E8E, 'y'}, {0x1E8F, 'y'}, {0x1E90, 'z'}, {0x1E91, 'z'}, {0x1E92, 'z'},
	{0x1E93, 'z'}, {0x1E94, 'z'}, {0x1E95, 'z'}, {0x1E96, 'h'}, {0x1E97, 't'}, {0x1E98, 'w'}, {0x1E99, 'y'},
	{0x1E9A, 'a'}, {0x1E9B, 's'}, {0x1EA0, 'a'}, {0x1EA1, 'a'}, {0x1EA2, 'a'}, {0x1EA3, 'a'}, {0x1EA4, 'a'},
	{0x1EA5, 'a'}, {0x1EA6, 'a'}, {0x1EA7, 'a'}, {0x1EA8, 'a'}, {0x1EA9, 'a'}, {0x1EAA, 'a'}, {0x1EAB, 'a'},
	{0x1EAC, 'a'}, {0x1EAD, 'a'}, {0x1EAE, 'a'}, {0x1EAF, 'a'}, {0x1EB0, 'a'}, {0x1EB1, 'a'}, {0x1EB2, 'a'},
	{0x1EB3, 'a'}, {0x1EB4, 'a'}, {0x1EB5, 'a'}, {0x1EB6, 'a'}, {0x1EB7, 'a'}, {0x1EB8, 'e'}, {0x1EB9, 'e'},
	{0x1EBA, 'e'}, {0x1EBB, 'e'}, {0x1EBC, 'e'}, {0x1EBD, 'e'}, {0x1EBE, 'e'}, {0x1EBF, 'e'}, {0x1EC0, 'e'},
	{0x1EC1, 'e'}, {0x1EC2, 'e'}, {0x1EC3, 'e'}, {0x1EC4, 'e'}, {0x1EC5, 'e'}, {0x1EC6, 'e'}, {0x1EC7, 'e'},
	{0x1EC8, 'i'}, {0x1EC9, 'i'}, {0x1ECA, 'i'}, {0x1ECB, 'i'}, {0x1ECC, 'o'}, {0x1ECD, 'o'}, {0x1ECE, 'o'},
	{0x1ECF, 'o'}, {0x1ED0, 'o'}, {0x1ED1, 'o'}, {0x1ED2, 'o'}, {0x1ED3, 'o'}, {0x1ED4, 'o'}, {0x1ED5, 'o'},
	{0x1ED6, 'o'}, {0x1ED7, 'o'}, {0x1ED8, 'o'}, {0x1ED9, 'o'}, {0x1EDA, 'o'}, {0x1EDB, 'o'}, {0x1EDC, 'o'},
	{0x1EDD, 'o'}, {0x1EDE, 'o'}, {0x1EDF, 'o'}, {0x1EE0, 'o'}, {0x1EE1, 'o'}, {0x1EE2, 'o'}, {0x1EE3, 'o'},
	{0x1EE4, 'u'}, {0x1EE5, 'u'}, {0x1EE6, 'u'}, {0x1EE7, 'u'}, {0x1EE8, 'u'}, {0x1EE9, 'u'}, {0x1EEA, 'u'},
	{0x1EEB, 'u'}, {0x1EEC, 'u'}, {0x1EED, 'u'}, {0x1EEE, 'u'}, {0x1EEF, 'u'}, {0x1EF0, 'u'}, {0x1EF1, 'u'},
	{0x1EF2, 'y'}, {0x1EF3, 'y'}, {0x1EF4, 'y'}, {0x1EF5, 'y'}, {0x1EF6, 'y'}, {0x1EF7, 'y'}, {0x1EF8, 'y'},
	{0x1EF9, 'y'}, {0x2071, 'i'}, {0x207F, 'n'}, {0x212A, 'k'}, {0x212B, 'a'}, {0x212C, 'b'}, {0x212D, 'c'},
	{0x212F, 'e'}, {0x2130, 'e'}, {0x2131, 'f'}, {0x2132, 'f'}, {0x2133, 'm'}, {0x2134, '0'}, {0x213A, '0'},
	{0x2141, 'g'}, {0x2142, 'l'}, {0x2143, 'l'}, {0x2144, 'y'}, {0x2145, 'd'}, {0x2146, 'd'}, {0x2147, 'e'},
	{0x2148, 'i'}, {0x2149, 'j'}, {0xFF21, 'a'}, {0xFF22, 'b'}, {0xFF23, 'c'}, {0xFF24, 'd'}, {0xFF25, 'e'},
	{0xFF26, 'f'}, {0xFF27, 'g'}, {0xFF28, 'h'}, {0xFF29, 'i'}, {0xFF2A, 'j'}, {0xFF2B, 'k'}, {0xFF2C, 'l'},
	{0xFF2D, 'm'}, {0xFF2E, 'n'}, {0xFF2F, 'o'}, {0xFF30, 'p'}, {0xFF31, 'q'}, {0xFF32, 'r'}, {0xFF33, 's'},
	{0xFF34, 't'}, {0xFF35, 'u'}, {0xFF36, 'v'}, {0xFF37, 'w'}, {0xFF38, 'x'}, {0xFF39, 'y'}, {0xFF3A, 'z'},
	{0xFF41, 'a'}, {0xFF42, 'b'}, {0xFF43, 'c'}, {0xFF44, 'd'}, {0xFF45, 'e'}, {0xFF46, 'f'}, {0xFF47, 'g'},
	{0xFF48, 'h'}, {0xFF49, 'i'}, {0xFF4A, 'j'}, {0xFF4B, 'k'}, {0xFF4C, 'l'}, {0xFF4D, 'm'}, {0xFF4E, 'n'},
	{0xFF4F, 'o'}, {0xFF50, 'p'}, {0xFF51, 'q'}, {0xFF52, 'r'}, {0xFF53, 's'}, {0xFF54, 't'}, {0xFF55, 'u'},
	{0xFF56, 'v'}, {0xFF57, 'w'}, {0xFF58, 'x'}, {0xFF59, 'y'}, {0xFF5A, 'z'},
};

// ASCII folded: the controls from tab to carriage return, and the space, become a space; capitals become
// their small letters; everything else is itself.
static uint32_t txt_ascii_normal(const uint32_t cp)
{
	if (cp >= '\t' && cp <= '\r')
	{
		return ' ';
	}
	if (cp >= 'A' && cp <= 'Z')
	{
		return cp + ('a' - 'A');
	}
	return cp;
}

// Whether the table holds cp, and if so writes what it normalises to.
static bool txt_normal_find(const uint32_t cp, uint32_t* folded)
{
	const size_t count = sizeof txt_normal_table / sizeof txt_normal_table[0];
	size_t lo = 0;
	size_t hi = count;
	while (lo < hi)
	{
		const size_t mid = lo + (hi - lo) / 2;
		if (txt_normal_table[mid].cp < cp)
		{
			lo = mid + 1;
		}
		else
		{
			hi = mid;
		}
	}

	if (lo == count || txt_normal_table[lo].cp != cp)
	{
		return false;
	}
	*folded = txt_normal_table[lo].folded;
	return true;
}

uint32_t txt_normalize_for_compare(const uint32_t cp)
{
	if (cp < 0x80)
	{
		return txt_ascii_normal(cp);
	}

	uint32_t folded = 0;
	if (txt_normal_find(cp, &folded))
	{
		return folded;
	}
	return txt_to_lower(cp);
}

// ---- Wildcards and searching ---------------------------------------------------------------------------------------

bool txt_is_wildcard(const dd_string text)
{
	for (size_t i = 0; i < text.len; ++i)
	{
		if (text.p[i] == '*' || text.p[i] == '?')
		{
			return true;
		}
	}

	return false;
}

bool txt_wildcard_icmp(const dd_string text, const dd_string wildcard)
{
	size_t t = 0;
	size_t w = 0;

	// Where to retry after a '*' that has to absorb more text: just past the '*' in the pattern, and one code point
	// further on in the text than it was when the '*' was met.
	size_t star_wildcard = wildcard.len;
	size_t star_text = text.len;
	bool seen_star = false;

	while (t < text.len)
	{
		size_t next_text = t;
		const uint32_t tc = txt_normalize_for_compare(txt_utf8_pop(text, &next_text));

		if (w < wildcard.len)
		{
			size_t next_w = w;
			const uint32_t wc = txt_normalize_for_compare(txt_utf8_pop(wildcard, &next_w));

			if (wc == '*')
			{
				w = next_w;
				star_wildcard = next_w;
				star_text = t;
				seen_star = true;
				continue;
			}

			if (tc == wc || wc == '?')
			{
				t = next_text;
				w = next_w;
				continue;
			}
		}

		// The characters differ, or the pattern ran out while text remains: back to the last '*', which takes one more
		// code point. With no '*' to fall back on, the match fails.
		if (!seen_star)
		{
			return false;
		}

		w = star_wildcard;
		(void)txt_utf8_pop(text, &star_text);
		t = star_text;
	}

	// The text is used up, so what is left of the pattern must be nothing but '*'.
	while (w < wildcard.len)
	{
		if (txt_utf8_pop(wildcard, &w) != '*')
		{
			return false;
		}
	}

	return true;
}

bool txt_ifind(const dd_string text, const dd_string sub, size_t* at)
{
	LD_CHECK(at != NULL);
	if (text.len == 0 || sub.len == 0)
	{
		return false;
	}

	size_t sub_p = 0;
	const uint32_t first = txt_normalize_for_compare(txt_utf8_pop(sub, &sub_p));

	size_t text_p = 0;
	while (text_p < text.len)
	{
		const size_t text_start = text_p;
		const uint32_t text_char = txt_normalize_for_compare(txt_utf8_pop(text, &text_p));
		if (text_char != first)
		{
			continue;
		}

		size_t text_match = text_p;
		size_t sub_match = sub_p;
		bool matching = true;
		while (matching && sub_match < sub.len && text_match < text.len)
		{
			const uint32_t text_match_char = txt_normalize_for_compare(txt_utf8_pop(text, &text_match));
			const uint32_t sub_match_char = txt_normalize_for_compare(txt_utf8_pop(sub, &sub_match));
			matching = text_match_char == sub_match_char;
		}

		if (matching && sub_match == sub.len)
		{
			*at = text_start;
			return true;
		}
	}

	return false;
}

bool txt_contains(const dd_string text, const dd_string pattern)
{
	size_t at = 0;
	return txt_ifind(text, pattern, &at);
}

bool txt_same(const dd_string text, const dd_string pattern)
{
	return txt_icmp(text, pattern) == 0;
}

size_t txt_matched_text_byte_length(const dd_string text, const size_t offset, const dd_string query)
{
	size_t text_pos = offset < text.len ? offset : text.len;
	size_t query_pos = 0;
	const size_t text_begin = text_pos;

	while (text_pos < text.len && query_pos < query.len)
	{
		size_t next_text = text_pos;
		size_t next_query = query_pos;
		const uint32_t text_char = txt_normalize_for_compare(txt_utf8_pop(text, &next_text));
		const uint32_t query_char = txt_normalize_for_compare(txt_utf8_pop(query, &next_query));
		if (text_char != query_char)
		{
			break;
		}
		text_pos = next_text;
		query_pos = next_query;
	}

	return text_pos - text_begin;
}

// Counts the parts of a match, and writes each one to parts when that is not null: the first pass counts them, the
// second writes them into the caller's slice once they are known to fit.
static void txt_find_emit(txt_find_part* parts, size_t* count, const size_t offset, const size_t length)
{
	if (parts != NULL)
	{
		parts[*count].offset = (uint32_t)offset;
		parts[*count].length = (uint32_t)length;
	}
	*count += 1;
}

// Whether the remainder of sub from pos onward holds only characters that normalise to space.
static bool txt_find_only_spaces(const dd_string sub, size_t pos)
{
	while (pos < sub.len)
	{
		if (txt_normalize_for_compare(txt_utf8_pop(sub, &pos)) != 0x20)
		{
			return false;
		}
	}
	return true;
}

// The scan of a word-by-word find. Reports whether the text holds sub, and emits each part of the match as it goes.
static bool txt_find_scan(const dd_string text, const dd_string sub, const size_t parts_offset, txt_find_part* parts,
                          size_t* count)
{
	if (text.len == 0 || sub.len == 0)
	{
		return false;
	}

	size_t sub_p = 0;
	uint32_t first = txt_normalize_for_compare(txt_utf8_pop(sub, &sub_p));
	while (first == 0x20 && sub_p < sub.len)
	{
		first = txt_normalize_for_compare(txt_utf8_pop(sub, &sub_p));
	}
	if (first == 0x20)
	{
		return false;
	}

	size_t text_p = 0;
	while (text_p < text.len)
	{
		const size_t text_start = text_p;
		const uint32_t text_char = txt_normalize_for_compare(txt_utf8_pop(text, &text_p));
		if (text_char != first)
		{
			continue;
		}

		size_t text_match = text_p;
		size_t sub_match = sub_p;
		bool matching = true;
		uint32_t sub_match_char = first;

		while (matching && sub_match < sub.len && text_match < text.len)
		{
			const size_t text_before = text_match;
			const size_t sub_before = sub_match;
			const uint32_t text_match_char = txt_normalize_for_compare(txt_utf8_pop(text, &text_match));
			sub_match_char = txt_normalize_for_compare(txt_utf8_pop(sub, &sub_match));

			matching = text_match_char == sub_match_char && sub_match_char != 0x20;
			if (!matching)
			{
				text_match = text_before;
				if (sub_match_char != 0x20)
				{
					sub_match = sub_before;
				}
			}
		}

		if (matching && txt_find_only_spaces(sub, sub_match))
		{
			txt_find_emit(parts, count, text_start + parts_offset, text_match - text_start);
			return true;
		}

		// A match that stopped at a space of sub has found one word of it: skip any further spaces, finishing if only
		// trailing spaces remain, or continuing from the text after the match for the next word.
		if (!matching && sub_match_char == 0x20 && text_match > text_start)
		{
			while (sub_match_char == 0x20 && sub_match < sub.len)
			{
				sub_match_char = txt_normalize_for_compare(txt_utf8_pop(sub, &sub_match));
			}

			if (sub_match_char == 0x20)
			{
				txt_find_emit(parts, count, text_start + parts_offset, text_match - text_start);
				return true;
			}

			if (text_match < text.len)
			{
				txt_find_emit(parts, count, text_start + parts_offset, text_match - text_start);
				first = sub_match_char;
				text_p = text_match;
				sub_p = sub_match;
			}
		}
	}

	return false;
}

dd_status txt_ifind2(const dd_string text, const dd_string sub, const size_t parts_offset,
                     const txt_find_part_slice parts, txt_find_result* out)
{
	LD_CHECK(out != NULL);

	size_t reach = 0;
	if (!dd_add_size(text.len, parts_offset, &reach) || reach > UINT32_MAX)
	{
		return DD_INVALID_ARGUMENT;
	}

	size_t count = 0;
	if (!txt_find_scan(text, sub, parts_offset, NULL, &count))
	{
		out->found = false;
		out->count = 0;
		return DD_OK;
	}
	if (count > parts.len)
	{
		out->found = true;
		out->count = count;
		return DD_TOO_SMALL;
	}

	size_t written = 0;
	const bool again = txt_find_scan(text, sub, parts_offset, parts.p, &written);
	LD_CHECK(again && written == count);
	out->found = true;
	out->count = count;
	return DD_OK;
}

// ---- File selectors ------------------------------------------------------------------------------------------------

static bool txt_selector_is_slash(const uint8_t c)
{
	return c == '\\' || c == '/';
}

// Whether text holds a wildcard character, which makes its last part a file pattern rather than a folder.
static bool txt_selector_has_pattern(const dd_string text)
{
	return txt_is_wildcard(text);
}

// The index of the last separator of text, a backslash or a slash, if it has one.
static bool txt_selector_last_slash(const dd_string text, size_t* at)
{
	for (size_t i = text.len; i > 0; --i)
	{
		if (txt_selector_is_slash(text.p[i - 1]))
		{
			*at = i - 1;
			return true;
		}
	}

	return false;
}

size_t txt_selector_count_ending_stars(const dd_string text, size_t* star_start)
{
	LD_CHECK(star_start != NULL);
	if (text.len == 0)
	{
		return 0;
	}

	size_t stars = 0;
	size_t n = text.len - 1;
	while (n > 0)
	{
		const uint8_t c = text.p[n];

		if (c == '*')
		{
			stars += 1;
			*star_start = n;
		}
		else if (!txt_selector_is_slash(c))
		{
			break;
		}

		n -= 1;
	}

	return stars;
}

void txt_selector_parse(const dd_string text, const bool windows_path_semantics, txt_selector* out)
{
	LD_CHECK(out != NULL);
	static const dd_string all_files = DD_STR("*.*");

	txt_selector sel;
	sel.root = ld_string_sub(text, 0, 0);
	sel.wildcard = all_files;
	sel.recursive = false;

	// The shortest selector is the shortest root: a drive letter and colon, or one separator.
	const size_t shortest = windows_path_semantics ? (size_t)2 : (size_t)1;
	if (text.len >= shortest)
	{
		size_t star_start = 0;
		size_t stars = txt_selector_count_ending_stars(text, &star_start);

		if (stars >= 2)
		{
			sel.root = ld_string_sub(text, 0, star_start);
			sel.recursive = true;
		}
		else
		{
			size_t last_slash = 0;
			if (txt_selector_last_slash(text, &last_slash))
			{
				const dd_string tail = ld_string_sub(text, last_slash + 1, text.len - last_slash - 1);
				dd_string root = text;

				if (txt_selector_has_pattern(tail))
				{
					sel.wildcard = tail;

					// A separator in first position is the root itself, so it stays: "/*.jpg" has the root "/".
					const size_t root_end = last_slash == 0 && !windows_path_semantics ? (size_t)1 : last_slash;
					root = ld_string_sub(text, 0, root_end);
					stars = txt_selector_count_ending_stars(root, &star_start);
				}

				if (stars >= 2)
				{
					sel.root = ld_string_sub(root, 0, star_start);
					sel.recursive = true;
				}
				else
				{
					sel.root = root;
				}
			}
			else
			{
				sel.root = text;
			}
		}
	}

	*out = sel;
}

int32_t txt_selector_compare(const int32_t folder_order, const txt_selector* a, const txt_selector* b)
{
	LD_CHECK(a != NULL && b != NULL);
	if (folder_order != 0)
	{
		return folder_order;
	}
	if (a->recursive != b->recursive)
	{
		return !a->recursive ? -1 : 1;
	}
	return txt_icmp(a->wildcard, b->wildcard);
}
