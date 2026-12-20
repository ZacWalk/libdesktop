// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: the Windows part of a verified download. A file is held to its Authenticode signature, which must name the
// publisher, and the updates folder lies under the application's data folder. Fenced: WinVerifyTrust and the crypto
// message API are Windows' own.

#include "web_internal.h"

#include <windows.h>
#include <softpub.h>
#include <wincrypt.h>
#include <wintrust.h>

#include <stdio.h>
#include <inttypes.h>
#include <string.h>

// The longest signer name an error shows.
enum
{
	DOWNLOAD_SIGNER_CHARS = 128,
};
// The room the application's data folder is written into.
enum
{
	DOWNLOAD_STORAGE_BYTES = 4096,
};

bool web_download_needs_digest(void)
{
	return false;
}

char web_path_separator(void)
{
	return '\\';
}

dd_status web_platform_updates_folder(const sys_app* app, dd_arena* arena, dd_string* folder, dd_error* error)
{
	uint8_t* const storage = (uint8_t*)dd_arena_alloc_uninit(arena, DOWNLOAD_STORAGE_BYTES, 1);
	if (storage == NULL)
	{
		return web_fail(error, DD_NO_MEMORY, "no memory for the folder");
	}
	dd_string data = ld_string_make(NULL, 0);
	const dd_status status = sys_app_data_folder(app, ld_slice_u8_make(storage, DOWNLOAD_STORAGE_BYTES), &data, error);
	if (status != DD_OK)
	{
		return status;
	}

	web_buf b;
	web_buf_init(&b, arena);
	dd_status put = web_buf_put_string(&b, data);
	if (put == DD_OK)
	{
		put = web_buf_put_string(&b, dd_string_cstr("\\updates"));
	}
	if (put != DD_OK)
	{
		return web_fail(error, DD_NO_MEMORY, "no memory for the folder");
	}
	*folder = web_buf_string(&b);
	return DD_OK;
}

// A UTF-8 text as a NUL-terminated UTF-16 string, made in arena; null where it cannot be.
static wchar_t* wide_of(const dd_string text, dd_arena* arena)
{
	const int32_t chars = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, (LPCSTR)text.p, (int32_t)text.len, NULL,
	                                          0);
	if (chars < 0 || (chars == 0 && text.len != 0))
	{
		return NULL;
	}
	wchar_t* const wide = (wchar_t*)dd_arena_alloc_uninit(arena, ((size_t)chars + 1) * sizeof(wchar_t),
	                                                      sizeof(wchar_t));
	if (wide == NULL)
	{
		return NULL;
	}
	if (chars != 0 &&
	    MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, (LPCSTR)text.p, (int32_t)text.len, wide, chars) != chars)
	{
		return NULL;
	}
	wide[chars] = 0;
	return wide;
}

// The UTF-8 of count UTF-16 units, made in arena; empty where it cannot be.
static dd_string utf8_of(const wchar_t* wide, const int32_t count, dd_arena* arena)
{
	const int32_t bytes = WideCharToMultiByte(CP_UTF8, 0, wide, count, NULL, 0, NULL, NULL);
	if (bytes <= 0)
	{
		return ld_string_make(NULL, 0);
	}
	uint8_t* const out = (uint8_t*)dd_arena_alloc_uninit(arena, (size_t)bytes, 1);
	if (out == NULL)
	{
		return ld_string_make(NULL, 0);
	}
	if (WideCharToMultiByte(CP_UTF8, 0, wide, count, (LPSTR)out, bytes, NULL, NULL) != bytes)
	{
		return ld_string_make(NULL, 0);
	}
	return ld_string_make(out, (size_t)bytes);
}

// The simple display name of the certificate that signed the file at wide, which the file embeds; empty where there is
// none.
static dd_string signer_of(const wchar_t* wide, dd_arena* arena)
{
	dd_string name = ld_string_make(NULL, 0);
	HCERTSTORE store = NULL;
	HCRYPTMSG message = NULL;
	if (CryptQueryObject(CERT_QUERY_OBJECT_FILE, wide, CERT_QUERY_CONTENT_FLAG_PKCS7_SIGNED_EMBED,
	                     CERT_QUERY_FORMAT_FLAG_BINARY, 0, NULL, NULL, NULL, &store, &message, NULL))
	{
		DWORD info_size = 0;
		if (CryptMsgGetParam(message, CMSG_SIGNER_CERT_INFO_PARAM, 0, NULL, &info_size) && info_size != 0)
		{
			void* const info = dd_arena_alloc_uninit(arena, info_size, 8);
			if (info != NULL && CryptMsgGetParam(message, CMSG_SIGNER_CERT_INFO_PARAM, 0, info, &info_size))
			{
				const PCCERT_CONTEXT cert = CertFindCertificateInStore(store, X509_ASN_ENCODING, 0,
				                                                       CERT_FIND_SUBJECT_CERT, info, NULL);
				if (cert != NULL)
				{
					wchar_t simple[1024];
					const DWORD chars = CertGetNameStringW(cert, CERT_NAME_SIMPLE_DISPLAY_TYPE, 0, NULL, simple,
					                                       (DWORD)(sizeof simple / sizeof simple[0]));
					if (chars > 1)
					{
						name = utf8_of(simple, (int32_t)(chars - 1), arena);
					}
					CertFreeCertificateContext(cert);
				}
			}
		}
	}
	if (store != NULL)
	{
		CertCloseStore(store, 0);
	}
	if (message != NULL)
	{
		CryptMsgClose(message);
	}
	return name;
}

// The text without the blanks at either end.
static dd_string trim_blanks(dd_string text)
{
	while (text.len != 0 && (text.p[0] == ' ' || text.p[0] == '\t' || text.p[0] == '\r' || text.p[0] == '\n'))
	{
		text.p += 1;
		text.len -= 1;
	}
	while (text.len != 0)
	{
		const uint8_t last = text.p[text.len - 1];
		if (last != ' ' && last != '\t' && last != '\r' && last != '\n')
		{
			break;
		}
		text.len -= 1;
	}
	return text;
}

// Whether the signer is the publisher: the same name, or one that ends with a space and the name, as a renewed
// certificate's subject does when it carries a prefix. A name that merely contains the publisher's does not match.
static bool signer_matches(const dd_string signer, const dd_string expected)
{
	if (expected.len == 0)
	{
		return false;
	}
	if (signer.len == expected.len && memcmp(signer.p, expected.p, expected.len) == 0)
	{
		return true;
	}
	if (signer.len <= expected.len || signer.p[signer.len - expected.len - 1] != ' ')
	{
		return false;
	}
	return memcmp(signer.p + signer.len - expected.len, expected.p, expected.len) == 0;
}

// WinVerifyTrust's answer on the file: no window, and the whole chain's revocation checked.
static LONG verify_trust(const wchar_t* wide)
{
	WINTRUST_FILE_INFO file;
	memset(&file, 0, sizeof file);
	file.cbStruct = sizeof file;
	file.pcwszFilePath = wide;

	WINTRUST_DATA data;
	memset(&data, 0, sizeof data);
	data.cbStruct = sizeof data;
	data.dwUIChoice = WTD_UI_NONE;
	data.fdwRevocationChecks = WTD_REVOKE_WHOLECHAIN;
	data.dwUnionChoice = WTD_CHOICE_FILE;
	data.dwProvFlags = WTD_SAFER_FLAG | WTD_REVOCATION_CHECK_CHAIN;
	data.pFile = &file;

	GUID policy = WINTRUST_ACTION_GENERIC_VERIFY_V2;
	return WinVerifyTrust((HWND)INVALID_HANDLE_VALUE, &policy, &data);
}

dd_status web_download_check_signature(const dd_string path, const dd_string expected_signer, dd_arena* arena,
                                       dd_error* error)
{
	if (expected_signer.len == 0)
	{
		return web_fail(error, DD_INVALID_ARGUMENT, "no publisher to check the signature against");
	}
	const wchar_t* const wide = wide_of(path, arena);
	if (wide == NULL)
	{
		return web_fail(error, DD_NO_MEMORY, "no memory for the file's name");
	}

	const dd_string signer = trim_blanks(signer_of(wide, arena));
	if (signer.len == 0)
	{
		return web_fail(error, DD_IO, "the file carries no Authenticode signature");
	}
	if (!signer_matches(signer, expected_signer))
	{
		char text[DOWNLOAD_SIGNER_CHARS + 32];
		const size_t shown = signer.len < DOWNLOAD_SIGNER_CHARS ? signer.len : DOWNLOAD_SIGNER_CHARS;
		snprintf(text, sizeof text, "the file is signed by %.*s", (int)shown, (const char*)signer.p);
		return web_fail(error, DD_IO, text);
	}

	// A signature whose revocation cannot be checked is accepted, and a revoked one is not.
	const LONG status = verify_trust(wide);
	if (status != ERROR_SUCCESS && status != CRYPT_E_REVOCATION_OFFLINE && status != CRYPT_E_NO_REVOCATION_CHECK)
	{
		char text[96];
		snprintf(text, sizeof text, "the signature does not verify (%08" PRIx32 ")", (uint32_t)status);
		return web_fail(error, DD_IO, text);
	}
	return DD_OK;
}
