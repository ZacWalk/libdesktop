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

#include <inttypes.h>
#include <limits.h>
#include <stdio.h>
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
	if (app == NULL)
	{
		return web_fail(error, DD_INVALID_ARGUMENT, "no application to name the folder for");
	}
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
	if (put == DD_OK)
	{
		put = web_buf_finish(&b, folder);
	}
	if (put != DD_OK)
	{
		return web_fail(error, DD_NO_MEMORY, "no memory for the folder");
	}
	return DD_OK;
}

// A UTF-8 text as a NUL-terminated UTF-16 string, made in arena; null where it cannot be.
static wchar_t* wide_of(const dd_string text, dd_arena* arena)
{
	if (text.len >= (size_t)INT_MAX)
	{
		return NULL;
	}
	const int32_t chars = text.len == 0 ? 0
	                                    : MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, (LPCSTR)text.p,
	                                                          (int32_t)text.len, NULL, 0);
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

// The UTF-8 of count UTF-16 units, made in arena; DD_NO_MEMORY on arena refusal, DD_IO on conversion failure.
static dd_status utf8_of(const wchar_t* wide, const int32_t count, dd_arena* arena, dd_string* out)
{
	*out = ld_string_make(NULL, 0);
	const int32_t bytes = WideCharToMultiByte(CP_UTF8, 0, wide, count, NULL, 0, NULL, NULL);
	if (bytes <= 0)
	{
		return DD_IO;
	}
	uint8_t* const storage = (uint8_t*)dd_arena_alloc_uninit(arena, (size_t)bytes, 1);
	if (storage == NULL)
	{
		return DD_NO_MEMORY;
	}
	if (WideCharToMultiByte(CP_UTF8, 0, wide, count, (LPSTR)storage, bytes, NULL, NULL) != bytes)
	{
		return DD_IO;
	}
	*out = ld_string_make(storage, (size_t)bytes);
	return DD_OK;
}

// The Subject Common Name (or simple display name if no CN attribute exists) of the verified leaf signer certificate.
static dd_status cert_subject_name(const PCCERT_CONTEXT cert, dd_arena* arena, dd_string* out)
{
	*out = ld_string_make(NULL, 0);
	if (cert == NULL)
	{
		return DD_OK;
	}
	wchar_t text[1024];
	char oid[] = szOID_COMMON_NAME;
	DWORD chars = CertGetNameStringW(cert, CERT_NAME_ATTR_TYPE, 0, oid, text, (DWORD)(sizeof text / sizeof text[0]));
	if (chars <= 1)
	{
		chars = CertGetNameStringW(cert, CERT_NAME_SIMPLE_DISPLAY_TYPE, 0, NULL, text,
		                           (DWORD)(sizeof text / sizeof text[0]));
	}
	if (chars <= 1)
	{
		return DD_OK;
	}
	return utf8_of(text, (int32_t)(chars - 1), arena, out);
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

// Exact match against the expected publisher's subject/CN.
static bool signer_matches(const dd_string signer, const dd_string expected)
{
	return expected.len != 0 && signer.len == expected.len && memcmp(signer.p, expected.p, expected.len) == 0;
}

dd_status web_download_check_signature(const dd_string path, const sys_file* file, const dd_string expected_signer,
                                       dd_arena* arena, dd_error* error)
{
	const dd_string expected = trim_blanks(expected_signer);
	if (expected.len == 0)
	{
		return web_fail(error, DD_INVALID_ARGUMENT, "no publisher to check the signature against");
	}
	const wchar_t* const wide = wide_of(path, arena);
	if (wide == NULL)
	{
		return web_fail(error, path.len >= (size_t)INT_MAX ? DD_INVALID_ARGUMENT : DD_NO_MEMORY,
		                "no memory for the file's name");
	}

	// The file is read through the handle the caller holds, so what is verified is what that handle keeps from being
	// written.
	WINTRUST_FILE_INFO info;
	memset(&info, 0, sizeof info);
	info.cbStruct = sizeof info;
	info.pcwszFilePath = wide;
	info.hFile = file != NULL ? (HANDLE)file->native : NULL;

	WINTRUST_DATA data;
	memset(&data, 0, sizeof data);
	data.cbStruct = sizeof data;
	data.dwUIChoice = WTD_UI_NONE;
	data.fdwRevocationChecks = WTD_REVOKE_WHOLECHAIN;
	data.dwUnionChoice = WTD_CHOICE_FILE;
	data.dwStateAction = WTD_STATEACTION_VERIFY;
	data.dwProvFlags = WTD_REVOCATION_CHECK_CHAIN;
	data.pFile = &info;

	GUID policy = WINTRUST_ACTION_GENERIC_VERIFY_V2;
	const LONG verify = WinVerifyTrust((HWND)INVALID_HANDLE_VALUE, &policy, &data);

	dd_string raw_signer = ld_string_make(NULL, 0);
	dd_status name_status = DD_OK;
	// A signature whose revocation cannot be checked is accepted, and a revoked one is not.
	const bool trust_ok = verify == ERROR_SUCCESS || verify == CRYPT_E_REVOCATION_OFFLINE ||
	                      verify == CRYPT_E_NO_REVOCATION_CHECK;
	if (trust_ok && data.hWVTStateData != NULL)
	{
		CRYPT_PROVIDER_DATA* const prov_data = WTHelperProvDataFromStateData(data.hWVTStateData);
		CRYPT_PROVIDER_SGNR* const prov_signer = prov_data != NULL
		                                             ? WTHelperGetProvSignerFromChain(prov_data, 0, FALSE, 0)
		                                             : NULL;
		CRYPT_PROVIDER_CERT* const prov_cert = prov_signer != NULL ? WTHelperGetProvCertFromChain(prov_signer, 0)
		                                                           : NULL;
		if (prov_cert != NULL && prov_cert->pCert != NULL)
		{
			name_status = cert_subject_name(prov_cert->pCert, arena, &raw_signer);
		}
	}

	data.dwStateAction = WTD_STATEACTION_CLOSE;
	(void)WinVerifyTrust((HWND)INVALID_HANDLE_VALUE, &policy, &data);

	if (!trust_ok)
	{
		if (verify == TRUST_E_NOSIGNATURE)
		{
			return web_fail(error, DD_IO, "the file carries no Authenticode signature");
		}
		char text[96];
		snprintf(text, sizeof text, "the signature does not verify (%08" PRIx32 ")", (uint32_t)verify);
		return web_fail(error, DD_IO, text);
	}
	if (name_status == DD_NO_MEMORY)
	{
		return web_fail(error, DD_NO_MEMORY, "no memory for the signer's name");
	}

	const dd_string signer = trim_blanks(raw_signer);
	if (signer.len == 0)
	{
		return web_fail(error, DD_IO, "the verified signature names no signer");
	}
	if (!signer_matches(signer, expected))
	{
		char text[DOWNLOAD_SIGNER_CHARS + 32];
		const size_t shown = signer.len < DOWNLOAD_SIGNER_CHARS ? signer.len : DOWNLOAD_SIGNER_CHARS;
		snprintf(text, sizeof text, "the file is signed by %.*s", (int)shown, (const char*)signer.p);
		return web_fail(error, DD_IO, text);
	}
	return DD_OK;
}
