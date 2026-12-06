// system_tests.cpp - libdesktop-platform's Windows backend, checked without a window: time zone
// conversion, extended paths, the ANSI code page, the registry and INI settings stores, the shell's file
// operations and their results, number formats, file names, network locations and a pasted bitmap's
// staging. They came with the code from Diffractor's test_platform_win.cpp, whose window and rendering
// tests stay with it, and use the same assertions.

#include "libdesktop/platform.h"
#include "libdesktop/platform/win32.h"
#include "test.h"
#include "platform/test_support.h"
#include "platform/loopback_http.h"

#include <dwmapi.h>

#include <algorithm>

using namespace std::literals;

namespace
{
	constexpr uint64_t test_ticks_per_ms = 10'000;
	constexpr uint64_t test_ticks_per_minute = 60'000 * test_ticks_per_ms;

	struct tabulation_case
	{
		std::string_view name;
		TIME_ZONE_INFORMATION zone;
		// 2024's transitions as UTC instants, and as the local readings the rules name.
		std::vector<uint64_t> instants;
		std::vector<uint64_t> readings;
	};

	TIME_ZONE_INFORMATION make_zone(const LONG bias, const LONG daylight_bias, const SYSTEMTIME daylight,
	                                const SYSTEMTIME standard)
	{
		TIME_ZONE_INFORMATION zone{};
		zone.Bias = bias;
		zone.DaylightBias = daylight_bias;
		zone.DaylightDate = daylight;
		zone.StandardDate = standard;
		return zone;
	}

	uint64_t stamp(const int month, const int day, const int hour, const int minute, const int second = 0,
	               const int ms = 0)
	{
		return core::date_t(2024, month, day, hour, minute, second).to_int64() +
		       static_cast<uint64_t>(ms) * test_ticks_per_ms;
	}

	std::vector<uint64_t> samples_around(const std::vector<uint64_t>& changes, const bool include_gap_edges)
	{
		std::vector<uint64_t> result;
		const auto year_start = stamp(1, 1, 0, 0);

		for (auto hour = 0; hour < 366 * 24; hour += 6)
			result.push_back(year_start + static_cast<uint64_t>(hour) * 60 * test_ticks_per_minute + 1234567);

		for (const auto change : changes)
		{
			const auto at = [change](const int64_t minutes, const int64_t ms)
			{
				return static_cast<uint64_t>(static_cast<int64_t>(change) +
				                             minutes * static_cast<int64_t>(test_ticks_per_minute) +
				                             ms * static_cast<int64_t>(test_ticks_per_ms));
			};

			for (auto minute = -180; minute <= 180; ++minute) result.push_back(at(minute, 0));

			const auto edges = include_gap_edges ? std::vector<int>{-60, -30, 0, 30, 60} : std::vector<int>{0};
			for (const auto edge : edges)
			{
				for (auto ms = -3; ms <= 3; ++ms) result.push_back(at(edge, ms) + 4321);
			}
		}

		return result;
	}
}

static int WINAPI shell_success_w(SHFILEOPSTRUCTW*)
{
	return 0;
}

static int WINAPI shell_aborts_w(SHFILEOPSTRUCTW* op)
{
	op->fAnyOperationsAborted = TRUE;
	return 0;
}

static int WINAPI shell_fails_w(SHFILEOPSTRUCTW*)
{
	return ERROR_ACCESS_DENIED;
}

static int WINAPI shell_aborts_a(SHFILEOPSTRUCTA* op)
{
	op->fAnyOperationsAborted = TRUE;
	return 0;
}

static void should_convert_dates_with_their_own_dst_offset()
{
	TIME_ZONE_INFORMATION zone{};
	zone.Bias = 300;
	zone.DaylightBias = -60;
	zone.DaylightDate = {0, 3, 0, 2, 2, 0, 0, 0};
	zone.StandardDate = {0, 11, 0, 1, 2, 0, 0, 0};
	constexpr uint64_t fraction = 1234567;

	for (const auto month : {1, 7})
	{
		const auto utc = core::date_t(2024, month, 15, 12, 0, 0).to_int64() + fraction;
		const auto local = core::date_t(2024, month, 15, month == 1 ? 7 : 8, 0, 0).to_int64() + fraction;
		assert_equal(local, platform::utc_to_local(utc, &zone), "conversion uses the timestamp's season");
		assert_equal(utc, platform::local_to_utc(local, &zone), "reverse conversion preserves every tick");
	}

	const auto after_jump = core::date_t(2024, 3, 10, 3, 30, 0).to_int64();
	assert_equal(core::date_t(2024, 3, 10, 7, 30, 0).to_int64(), platform::local_to_utc(after_jump, &zone),
	             "an unambiguous time after the spring transition uses daylight bias");
	assert_equal(uint64_t{0}, platform::utc_to_local(0, &zone), "an absent timestamp remains absent");
}

// Dates are converted per item in search, grouping and summaries, and the system conversion costs
// microseconds, so each year's offsets are tabulated from the system once. The tables must agree
// with the system to the tick, including at the millisecond a transition takes effect, for zones
// whose rules span the new year, move by half an hour, or change just before midnight. Shifting a
// tabulated boundary by one millisecond fails this test.
static void should_tabulate_time_zone_offsets_like_the_system()
{
	const std::vector<tabulation_case> cases = {
		{"northern",
	     make_zone(300, -60, {0, 3, 0, 2, 2, 0, 0, 0}, {0, 11, 0, 1, 2, 0, 0, 0}),
	     {stamp(3, 10, 7, 0), stamp(11, 3, 6, 0)},
	     {stamp(3, 10, 2, 0), stamp(11, 3, 2, 0)}},
		{"southern",
	     make_zone(-600, -60, {0, 10, 0, 1, 2, 0, 0, 0}, {0, 4, 0, 1, 3, 0, 0, 0}),
	     {stamp(4, 6, 16, 0), stamp(10, 5, 16, 0)},
	     {stamp(4, 7, 3, 0), stamp(10, 6, 2, 0)}},
		{"half-hour daylight",
	     make_zone(-630, -30, {0, 10, 0, 1, 2, 0, 0, 0}, {0, 4, 0, 1, 2, 0, 0, 0}),
	     {stamp(4, 6, 15, 0), stamp(10, 5, 15, 30)},
	     {stamp(4, 7, 2, 0), stamp(10, 6, 2, 0)}},
		{"before midnight",
	     make_zone(-120, -60, {0, 3, 4, 5, 23, 59, 59, 999}, {0, 10, 5, 5, 1, 0, 0, 0}),
	     {stamp(3, 28, 21, 59, 59, 999), stamp(10, 24, 22, 0)},
	     {stamp(3, 28, 23, 59, 59, 999), stamp(10, 25, 1, 0)}},
		{"no daylight", make_zone(-330, 0, {}, {}), {}, {}},
	};

	for (const auto& c : cases)
	{
		for (const auto instant : c.instants)
		{
			const auto earlier = instant - test_ticks_per_ms;
			assert_equal(true,
			             platform::utc_to_local(earlier, &c.zone) - earlier !=
			                 platform::utc_to_local(instant, &c.zone) - instant,
			             std::format("{}: the system changes offset at the stated instant", c.name));
		}

		for (const auto to_local : {true, false})
		{
			const auto stamps = samples_around(to_local ? c.instants : c.readings, !to_local);
			const auto tabulated = platform::tabulated_time_zone_conversions(stamps, c.zone, to_local);
			auto mismatches = 0;
			std::string first;

			for (auto i = 0u; i < stamps.size(); ++i)
			{
				const auto expected = to_local ? platform::utc_to_local(stamps[i], &c.zone)
				                               : platform::local_to_utc(stamps[i], &c.zone);
				if (tabulated[i] != expected && mismatches++ == 0)
					first = std::format(" first at {}: {} != {}", stamps[i], tabulated[i], expected);
			}

			assert_equal(0, mismatches,
			             std::format("{} {} tabulation matches the system{}", c.name,
			                         to_local ? "UTC-to-local" : "local-to-UTC", first));
		}
	}
}

// The tables serve whatever zone this machine is in, through the same rule selection as the
// per-call conversion: the year's dynamic rules, or standard time when adjustment is turned off.
static void should_convert_the_current_zone_like_the_system()
{
	DYNAMIC_TIME_ZONE_INFORMATION current{};
	assert_equal(true, GetDynamicTimeZoneInformation(&current) != TIME_ZONE_ID_INVALID, "current zone is known");

	for (const auto year : {2006, 2007, 2019, 2024})
	{
		TIME_ZONE_INFORMATION rules{};
		assert_equal(true, GetTimeZoneInformationForYear(static_cast<USHORT>(year), &current, &rules) != FALSE,
		             "the year's rules are known");
		if (current.DynamicDaylightTimeDisabled)
		{
			rules.StandardDate.wMonth = 0;
			rules.DaylightDate.wMonth = 0;
		}

		auto mismatches = 0;
		const auto start = core::date_t(year, 1, 1, 0, 0, 0).to_int64() + 7654321;

		for (auto half_day = 0; half_day < 730; ++half_day)
		{
			const auto ts = start + static_cast<uint64_t>(half_day) * 720 * test_ticks_per_minute;
			if (platform::utc_to_local(ts) != platform::utc_to_local(ts, &rules)) ++mismatches;
			if (platform::local_to_utc(ts) != platform::local_to_utc(ts, &rules)) ++mismatches;
		}

		assert_equal(0, mismatches, std::format("{} converts as the system does", year));
	}
}

// Converting each date through the system took about five microseconds; a large collection paid
// that for every date in every search and grouping. Removing the year cache fails this test.
static void should_tabulate_local_time_once_per_year()
{
	const auto start = core::date_t(2023, 1, 1, 0, 0, 0).to_int64();
	constexpr uint64_t step = 31'536'000'000ull;
	const auto before = platform::time_zone_system_queries();
	uint64_t total = 0;

	for (auto i = 0u; i < 10000; ++i)
	{
		const auto ts = start + i * step;
		total += platform::utc_to_local(ts) / 10000000;
		total += platform::local_to_utc(ts) / 10000000;
	}

	const auto queries = platform::time_zone_system_queries() - before;
	assert_equal(true, queries <= 1000,
	             std::format("{} system conversions for 20000 dates (checksum {})", queries, total));
}

static void should_pass_bare_save_dialog_extensions()
{
	assert_equal(L"png", platform::dialog_default_extension(".png"), "the leading dot is not passed to the dialog");
	assert_equal(L"webp", platform::dialog_default_extension("webp"), "an already bare extension is unchanged");
	assert_equal(L"", platform::dialog_default_extension(""), "an absent extension remains absent");
}

// The save dialog opened on its first type whatever the suggested name, so a photo's PNG or a HEIC's AVIF copy was
// offered under JPEG, and choosing nothing else could still rename it.
static void should_open_the_save_dialog_on_the_suggested_type()
{
	const std::vector<platform::file_dialog_filter> filters = {{"JPEG", "*.jpg;*.jpe;*.jpeg"},
	                                                           {"PNG", "*.png"},
	                                                           {"WebP", "*.webp"},
	                                                           {"JPEG XL", "*.jxl"},
	                                                           {"AVIF", "*.avif"}};

	assert_equal(1u, platform::dialog_filter_index(filters, R"(C:\photos\a.jpg)"), "a JPEG is the first type");
	assert_equal(1u, platform::dialog_filter_index(filters, R"(C:\photos\a.JPEG)"), "by any of its extensions");
	assert_equal(2u, platform::dialog_filter_index(filters, R"(C:\photos\a.png)"), "a PNG opens on PNG");
	assert_equal(5u, platform::dialog_filter_index(filters, R"(C:\photos\a-edit.AVIF)"), "in any case");
	assert_equal(1u, platform::dialog_filter_index(filters, R"(C:\photos\a.heic)"), "an unlisted type, the first");
	assert_equal(1u, platform::dialog_filter_index(filters, R"(C:\photos.d\a)"), "a dot in a folder is no extension");
}

// A single relative segment is its own parent, as a server's name is. Creating one is refused, where it
// used to ask for its parent again until the stack ran out.
static void should_refuse_a_folder_that_is_its_own_parent()
{
	const core::folder_path relative("libdesktop-folder-without-parent");
	assert_equal(true, relative.parent() == relative, "the segment is its own parent");
	assert_equal(true, platform::create_folder(relative).failed(), "there is nowhere to create it");
}

static void should_convert_extended_file_system_paths()
{
	const auto long_unc = std::string("\\\\server\\share\\") + std::string(MAX_PATH, 'x');
	const auto converted = platform::to_file_system_path(core::folder_path(long_unc));
	assert_equal(std::wstring(L"\\\\?\\UNC\\server\\share\\") + std::wstring(MAX_PATH, L'x'), converted,
	             "long UNC path");

	const auto extended = std::wstring(L"\\\\?\\C:\\") + std::wstring(MAX_PATH, L'x');
	assert_equal(extended, platform::to_file_system_path(core::folder_path(core::utf16_to_utf8(extended))),
	             "extended path unchanged");
}

// The measured length excludes the terminator a string_view does not carry, so converting with -1
// both over-read the view and asked for one wchar more than the measurement allowed. The call then
// failed and left the buffer zeroed, which made every ordinary path convert to a run of NULs.
static void should_convert_utf8_to_ansi()
{
	assert_equal("photo.jpg", platform::utf8_to_a("photo.jpg"), "an ordinary name converts");
	assert_equal(9_z, platform::utf8_to_a("photo.jpg").size(), "and is not padded with terminators");
	assert_equal(true, platform::utf8_to_a("").empty(), "an empty name converts to an empty name");

	// The source has no terminator of its own: the conversion must respect the view's length rather
	// than read past it.
	const std::string backing("C:\\photos\\holiday.jpgTRAILING");
	assert_equal("C:\\photos\\holiday.jpg", platform::utf8_to_a(std::string_view(backing).substr(0, 21)),
	             "a view stops where it says it stops");

	// The console commands run with a UTF-8 C locale, where each of these characters takes three
	// bytes. An output sized at two bytes per UTF-16 unit truncated a name that is more CJK than
	// ASCII, and a truncated conversion answers empty - so the file could not be opened by name.
	const std::string cjk = "D:\\\xe5\x8b\x95\xe7\x94\xbb\\\xe6\x9d\xb1\xe4\xba\xac\xe6\x97\x85\xe8\xa1\x8c"
							"\xe3\x81\xae\xe6\x80\x9d\xe3\x81\x84\xe5\x87\xba.mp4";
	assert_equal(cjk, platform::utf8_to_a(cjk), "a name of three-byte characters converts whole");
}

// A registry key of the test's own under HKEY_CURRENT_USER, removed with everything under it - and its
// parent, once nothing else is left there.
class registry_test_root
{
	std::string _root;
	std::wstring _root_w;

public:
	explicit registry_test_root(const std::string_view name)
	{
		_root = std::format("Software\\LibDesktopTest\\{}-{}", name, core::now_us());
		_root_w = core::utf8_to_utf16(_root);
	}

	~registry_test_root()
	{
		RegDeleteTreeW(HKEY_CURRENT_USER, _root_w.c_str());
		// Fails while another root is still there, which is what it should do.
		RegDeleteKeyW(HKEY_CURRENT_USER, L"Software\\LibDesktopTest");
	}

	registry_test_root(const registry_test_root&) = delete;
	registry_test_root& operator=(const registry_test_root&) = delete;

	const std::string& path() const { return _root; }

	std::wstring subkey(const std::string_view section) const
	{
		return core::utf8_to_utf16(std::format("{}\\{}", _root, section));
	}
};

static void should_persist_to_registry()
{
	const registry_test_root root("strings");
	const auto archive = platform::create_registry_settings(root.path());

	const std::vector<std::string> vals = {
		"Hello World"s,    "\r\n\t hello"s,      "Доброго ранку!"s, "Japanese こんにちは世界"s,
		"Доброго ранку!"s, std::string(64, 'x'),
	};

	for (const auto& expected : vals)
	{
		std::string actual;
		archive->write({}, "test", expected);
		archive->read({}, "test", actual);

		assert_equal_strict(expected, actual, "Persist To Registry");
	}

	// The registry keeps a number as a DWORD or a QWORD and bytes as binary, so each reads back as it was written.
	const std::vector<uint8_t> bytes = {0, 1, 2, 0xfe, 0xff};
	const std::vector<std::string> list = {"", "a'b \"c\"", "\r\n\t"};
	assert_equal(true, archive->write({}, "negative", -42), "a negative number is written");
	assert_equal(true, archive->write({}, "wide", int64_t{-5'000'000'000}), "and a wide one");
	assert_equal(true, archive->write({}, "blob", bytes), "and bytes");
	assert_equal(true, archive->write({}, "list", list), "and text list");
	assert_equal(-42, archive->get({}, "negative", 0), "the negative number reads back");
	assert_equal(true, archive->get({}, "wide", int64_t{0}) == -5'000'000'000, "the wide one");
	assert_equal(true, archive->get<std::vector<uint8_t>>({}, "blob") == bytes, "the bytes");
	assert_equal(true, archive->get<std::vector<std::string>>({}, "list") == list, "the entire list");
}

static void should_validate_registry_value_types_and_sizes()
{
	const registry_test_root root("malformed");
	const auto section = std::format("test-malformed-{}", core::now_us());
	const auto sectionW = root.subkey(section);
	HKEY key = nullptr;
	assert_equal(static_cast<int>(ERROR_SUCCESS),
	             static_cast<int>(RegCreateKeyExW(HKEY_CURRENT_USER, sectionW.c_str(), 0, nullptr,
	                                              REG_OPTION_NON_VOLATILE, KEY_ALL_ACCESS, nullptr, &key, nullptr)),
	             "create registry test section");
	const core::scope_exit close_key([&key]
	{
		if (key) RegCloseKey(key);
	});

	constexpr wchar_t text[] = L"text";
	constexpr uint16_t short_number = 42;
	constexpr wchar_t unterminated[] = {L'r', L'a', L'w'};
	assert_equal(static_cast<int>(ERROR_SUCCESS),
	             static_cast<int>(RegSetValueExW(key, L"wrong-number-type", 0, REG_SZ,
	                                             reinterpret_cast<const BYTE*>(text), sizeof(text))),
	             "write wrong-number-type");
	assert_equal(static_cast<int>(ERROR_SUCCESS),
	             static_cast<int>(RegSetValueExW(key, L"short-number", 0, REG_DWORD,
	                                             reinterpret_cast<const BYTE*>(&short_number), sizeof(short_number))),
	             "write short-number");
	assert_equal(static_cast<int>(ERROR_SUCCESS),
	             static_cast<int>(RegSetValueExW(key, L"unterminated-string", 0, REG_SZ,
	                                             reinterpret_cast<const BYTE*>(unterminated), sizeof(unterminated))),
	             "write unterminated-string");
	assert_equal(static_cast<int>(ERROR_SUCCESS),
	             static_cast<int>(RegSetValueExW(key, L"wrong-binary-type", 0, REG_SZ,
	                                             reinterpret_cast<const BYTE*>(text), sizeof(text))),
	             "write wrong-binary-type");
	RegCloseKey(key);
	key = nullptr;

	{
		const auto archive = platform::create_registry_settings(root.path());
		uint32_t number = 99;
		assert_equal(false, archive->read(section, "wrong-number-type", number), "reject numeric type");
		assert_equal(99u, number, "preserve numeric output after wrong type");
		assert_equal(false, archive->read(section, "short-number", number), "reject short numeric value");
		assert_equal(99u, number, "preserve numeric output after short value");

		std::string string_value;
		assert_equal(true, archive->read(section, "unterminated-string", string_value),
		             "read unterminated registry string");
		assert_equal("raw"s, string_value, "unterminated registry string value");

		std::vector<uint8_t> binary;
		assert_equal(false, archive->read(section, "wrong-binary-type", binary), "reject binary type");
	}
}

static void should_preserve_writability_probe_collisions()
{
	const auto folder = temps.next_folder("write-probe");
	const auto name = std::format("df-write-probe-{:08x}.tmp", static_cast<uint32_t>(GetCurrentProcessId()));
	const auto collision = folder.combine_file(name);
	write_test_file(collision, "existing file");

	assert_equal(true, platform::is_writable(folder), "a probe collision does not make a writable folder read-only");
	assert_equal("existing file", read_test_file(collision), "the probe must not truncate or delete an existing file");
	assert_equal(1_z, platform::iterate_file_items(folder, true).files.size(), "the probe cleans up only its own file");
}

static void should_initialize_unicode_ini_settings()
{
	const auto folder = temps.next_folder("unicode-ini");
	const auto ini = folder.combine_file(std::format("{}.ini", core::app_file_stem()));
	const auto settings = platform::create_ini_file_settings(folder);
	const std::string value = "C:\\\xe6\x9d\xb1\xe4\xba\xac\\\xf0\x9f\x8e\xac.mp4";
	assert_equal(true, settings->write("paths", "movie", value), "Unicode setting is written");
	const auto bytes = platform::blob_from_file(ini);
	assert_equal(true, bytes.size() >= 2 && bytes[0] == 0xff && bytes[1] == 0xfe,
	             "new INI files explicitly select Unicode independent of the ANSI code page");

	const auto reopened = platform::create_ini_file_settings(folder);
	std::string read;
	assert_equal(true, reopened->read("paths", "movie", read), "setting remains readable after reopening");
	assert_equal(value, read, "the complete Unicode path survives");
	assert_equal(false, reopened->root_created(), "existing configuration is not replaced");
}

// Earlier builds wrote each value as it was, unquoted and unescaped, into a file with no BOM. Those
// values read back unchanged, which is why the escape for a line break cannot be a backslash.
static void should_read_ini_values_earlier_builds_wrote()
{
	const auto folder = temps.next_folder("earlier-ini");
	const auto ini = core::utf8_to_utf16(folder.combine_file(std::format("{}.ini", core::app_file_stem())).str());
	assert_equal(true, WritePrivateProfileStringW(L"index", L"folder", LR"(C:\new\raw)", ini.c_str()) != 0,
	             "an earlier build's folder is written");
	assert_equal(true, WritePrivateProfileStringW(L"index", L"share", LR"(\\server\share)", ini.c_str()) != 0,
	             "and its network share");

	const auto settings = platform::create_ini_file_settings(folder);
	std::string read;
	assert_equal(true, settings->read("index", "folder", read), "the folder is read");
	assert_equal(std::string(R"(C:\new\raw)"), read, "with its backslashes as written");
	assert_equal(true, settings->read("index", "share", read), "the share is read");
	assert_equal(std::string(R"(\\server\share)"), read, "with its leading backslashes");
}

static void should_double_terminate_shell_destination_buffers()
{
	const auto target = core::folder_path("C:\\photos");
	const auto wide_destination = platform::probe_shell_destination_w(target);
	const auto narrow_destination = platform::probe_shell_destination_a(target);

	assert_equal(L'\0', wide_destination[wide_destination.size() - 1], "wide destination final terminator");
	assert_equal(L'\0', wide_destination[wide_destination.size() - 2], "wide destination penultimate terminator");
	assert_equal('\0', narrow_destination[narrow_destination.size() - 1], "narrow destination final terminator");
	assert_equal('\0', narrow_destination[narrow_destination.size() - 2], "narrow destination penultimate terminator");
}

static void should_classify_an_aborted_shell_operation_as_cancelled()
{
	assert_equal(static_cast<int>(platform::file_op_result_code::cancelled),
	             static_cast<int>(platform::probe_shell_file_operation_w(shell_aborts_w).result.code),
	             "wide shell abort is cancellation");
	assert_equal(static_cast<int>(platform::file_op_result_code::cancelled),
	             static_cast<int>(platform::probe_shell_file_operation_a(shell_aborts_a).result.code),
	             "narrow shell abort is cancellation");
	assert_equal(static_cast<int>(platform::file_op_result_code::ok),
	             static_cast<int>(platform::probe_shell_delete_operation(shell_success_w, true).result.code),
	             "zero and no abort is success");
	assert_equal(static_cast<int>(platform::file_op_result_code::failed),
	             static_cast<int>(platform::probe_shell_delete_operation(shell_fails_w, true).result.code),
	             "nonzero shell result is failure");
}

static void should_let_windows_confirm_recycle_that_would_destroy()
{
	const auto recycle_flags = platform::probe_shell_delete_flags(true);
	assert_equal(true, (recycle_flags & FOF_ALLOWUNDO) != 0, "requested recycle allows undo");
	assert_equal(true, (recycle_flags & FOF_WANTNUKEWARNING) != 0,
	             "requested recycle keeps Windows permanent-delete warning");
	assert_equal(true, (recycle_flags & FOF_SILENT) != 0, "requested recycle suppresses progress UI");
	assert_equal(false, (recycle_flags & FOF_NOCONFIRMATION) != 0,
	             "requested recycle lets Windows ask before permanent fallback");

	const auto permanent_flags = platform::probe_shell_delete_flags(false);
	assert_equal(true, (permanent_flags & FOF_NOCONFIRMATION) != 0,
	             "explicit permanent delete suppresses duplicate shell confirmation");
	assert_equal(false, (permanent_flags & FOF_ALLOWUNDO) != 0, "explicit permanent delete does not allow undo");
	assert_equal(false, (permanent_flags & FOF_WANTNUKEWARNING) != 0,
	             "explicit permanent delete was already confirmed by the application");
}

// A delete the application has already confirmed as permanent - a network share Windows cannot recycle - is one
// question, not two: Windows still recycles what it can, and destroys the rest without asking again.
static void should_not_ask_again_for_a_delete_confirmed_as_permanent()
{
	const auto flags = platform::probe_shell_delete_flags(platform::delete_mode::recycle_where_possible);
	assert_equal(true, (flags & FOF_ALLOWUNDO) != 0, "what Windows can recycle still goes to the Recycle Bin");
	assert_equal(true, (flags & FOF_NOCONFIRMATION) != 0, "the rest was confirmed as permanent by the application");
	assert_equal(false, (flags & FOF_WANTNUKEWARNING) != 0, "so Windows does not ask a second time");
	assert_equal(true, (flags & FOF_SILENT) != 0, "and shows no progress of its own");
}

// Recycling only is all or nothing and never deletes: a selection with an item that cannot go to the Recycle Bin -
// one that is not there, or one another handle holds - fails before anything is moved, and the files are left.
static void should_leave_everything_where_it_cannot_all_be_recycled()
{
	const auto folder = temps.next_folder("recycle-only");
	const auto original = folder.combine_file("original.txt");
	write_test_file(original, "O");

	const auto missing = platform::delete_items({original, folder.combine_file("missing.txt")}, {},
	                                            platform::delete_mode::recycle_only);
	assert_equal(true, missing.failed(), "a selection with a missing item fails");
	assert_equal_strict("O", read_test_file(original), "and the item that is there stays");

	const auto lock = CreateFileW(platform::to_file_system_path(original).c_str(), GENERIC_READ, FILE_SHARE_READ,
	                              nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
	assert_equal(true, lock != INVALID_HANDLE_VALUE, "the file is held");
	if (lock == INVALID_HANDLE_VALUE) return;
	const auto held = platform::delete_items({original}, {}, platform::delete_mode::recycle_only);
	CloseHandle(lock);
	assert_equal(true, held.failed(), "an item held open is not recycled");
	assert_equal_strict("O", read_test_file(original), "nor deleted");
}

static void should_read_coherent_number_format_snapshots()
{
	platform::set_number_format_probe_snapshots(
		{
			{L".", L",", 1, 1},
			{L",", L".", 1, 1},
		},
		true);
	const core::scope_exit restore([] { platform::clear_number_format_probe_snapshots(); });

	assert_equal("1,234", platform::format_number("1234"), "the first format uses one complete snapshot");
	assert_equal(",", platform::number_dec_sep(), "invalidation during refresh remains pending for the next read");
	assert_equal("1.234", platform::format_number("1234"), "the second format uses the next complete snapshot");
	assert_equal(",", platform::number_dec_sep(), "the separator belongs to the same refreshed snapshot");
}

static void should_reject_unusable_file_names()
{
	assert_equal(true, platform::is_valid_file_name("holiday 2024.jpg"), "an ordinary name is usable");
	assert_equal(true, platform::is_valid_file_name("caf\xc3\xa9 \xe6\x97\xa5.jpg"), "non-ascii is usable");
	assert_equal(true, platform::is_valid_file_name("console.txt"), "a reserved name as a prefix is usable");

	assert_equal(false, platform::is_valid_file_name(""), "an empty name is not usable");
	assert_equal(false, platform::is_valid_file_name("a?b.jpg"), "a reserved character is not usable");
	assert_equal(false, platform::is_valid_file_name("a\tb.jpg"), "a control character is not usable");
	assert_equal(false, platform::is_valid_file_name("trailing."), "a trailing dot is not usable");
	assert_equal(false, platform::is_valid_file_name("trailing "), "a trailing space is not usable");
	assert_equal(false, platform::is_valid_file_name("CON"), "a device name is not usable");
	assert_equal(false, platform::is_valid_file_name("con.txt"), "a device name with an extension is not usable");
	assert_equal(false, platform::is_valid_file_name("Lpt9.jpeg"), "device names are case insensitive");
}

static void should_publish_pasted_bitmap_after_closing_stage()
{
	const auto folder = temps.folder().combine(std::format("pasted-bitmap-{}", core::now_us()));
	assert_equal(true, platform::create_folder(folder).success(), "create bitmap paste temp folder");

	const uint32_t pixels[] = {0xffff0000, 0xff00ff00, 0xff0000ff, 0xffffffff};
	const auto bitmap = CreateBitmap(2, 2, 1, 32, pixels);
	assert_equal(true, bitmap != nullptr, "create test bitmap");
	const core::scope_exit delete_bitmap([bitmap] { DeleteObject(bitmap); });

	const auto result = save_bitmap_info(folder, "pasted", true, bitmap);

	assert_equal(true, result.success(), "bitmap save succeeds");
	assert_equal(1, static_cast<int>(result.created_files.files.size()), "one published file");
	const auto final_path = result.created_files.files.front();
	assert_equal(true, platform::exists(final_path), "published file exists");

	const auto attributes = GetFileAttributesW(platform::to_file_system_path(final_path).c_str());
	assert_equal(false, attributes == INVALID_FILE_ATTRIBUTES, "published file attributes read");
	assert_equal(false, (attributes & FILE_ATTRIBUTE_TEMPORARY) != 0, "published file is not temporary");

	auto stage_count = 0;
	for (const auto& entry : std::filesystem::directory_iterator(platform::to_file_system_path(folder)))
	{
		const auto name = entry.path().filename().wstring();
		if (name.starts_with(core::utf8_to_utf16(core::app_file_stem()) + L"_")) ++stage_count;
	}
	assert_equal(0, stage_count, "owned stage file was removed or published");
}

namespace
{
	// A 2 x 1 PNG: an opaque red pixel and a half-transparent blue one.
	constexpr uint8_t two_pixel_png[] = {0x89, 0x50, 0x4e, 0x47, 0x0d, 0x0a, 0x1a, 0x0a, 0x00, 0x00, 0x00, 0x0d,
	                                     0x49, 0x48, 0x44, 0x52, 0x00, 0x00, 0x00, 0x02, 0x00, 0x00, 0x00, 0x01,
	                                     0x08, 0x06, 0x00, 0x00, 0x00, 0xf4, 0x22, 0x7f, 0x8a, 0x00, 0x00, 0x00,
	                                     0x0e, 0x49, 0x44, 0x41, 0x54, 0x78, 0xda, 0x63, 0xf8, 0xcf, 0xc0, 0x00,
	                                     0x42, 0x0d, 0x00, 0x0f, 0x7a, 0x03, 0x7e, 0x6a, 0x81, 0x31, 0xe1, 0x00,
	                                     0x00, 0x00, 0x00, 0x49, 0x45, 0x4e, 0x44, 0xae, 0x42, 0x60, 0x82};

	class png_clipboard_image final : public platform::clipboard_image
	{
	public:
		std::vector<uint8_t> bytes;

		explicit png_clipboard_image(std::vector<uint8_t> png) : bytes(std::move(png)) {}

		core::sizei dimensions() const override { return {2, 1}; }

		void write_pixels(const std::span<uint8_t> pixels) const override
		{
			constexpr uint8_t bgra[] = {0, 0, 255, 255, 255, 0, 0, 128};
			std::ranges::copy(bgra, pixels.begin());
		}

		bool offers_png() const override { return true; }
		std::vector<uint8_t> png() const override { return bytes; }
	};
}

// A copied picture offers PNG beside its bitmaps, and Paste saves the PNG it finds as it came - the alpha a bitmap
// drops included - and the clipboard's memory, which can run past the file, no further than its IEND.
static void should_paste_the_png_a_copy_offers()
{
	const auto folder = temps.folder().combine(std::format("pasted-png-{}", core::now_us()));
	assert_equal(true, platform::create_folder(folder).success(), "create PNG paste temp folder");

	const auto image = std::make_shared<png_clipboard_image>(
		std::vector<uint8_t>(std::begin(two_pixel_png), std::end(two_pixel_png)));
	const auto probe = platform::probe_drag_data_object(image);
	assert_equal(true, probe.advertises_png, "the PNG is advertised");
	assert_equal(3, static_cast<int>(probe.image_formats.size()), "a bitmap, a DIB and a PNG are offered");
	assert_equal(static_cast<uint32_t>(RegisterClipboardFormatW(L"PNG")), probe.image_formats[2],
	             "the PNG follows the bitmap formats");
	assert_equal(true,
	             probe.png.size() >= sizeof(two_pixel_png) &&
	                 std::equal(std::begin(two_pixel_png), std::end(two_pixel_png), probe.png.begin()),
	             "the PNG offered is the picture's");

	const auto pasted = platform::probe_paste_image(image, folder, "pasted", true);
	assert_equal(true, pasted.success(), "the PNG pastes");
	assert_equal(1, static_cast<int>(pasted.created_files.files.size()), "into one file");
	const auto saved = platform::blob_from_file(pasted.created_files.files.front());
	assert_equal(true, std::ranges::equal(saved, two_pixel_png), "byte for byte");

	// Bytes that are not a PNG file are left, and the bitmap beside them pastes instead.
	const auto mislabelled = std::make_shared<png_clipboard_image>(std::vector<uint8_t>(64, 0x42));
	const auto fallback = platform::probe_paste_image(mislabelled, folder, "fallback", true);
	assert_equal(true, fallback.success(), "the bitmap pastes");
	const auto fallback_bytes = platform::blob_from_file(fallback.created_files.files.front());
	assert_equal(true, fallback_bytes.size() > 8 && fallback_bytes[1] == 'P' && fallback_bytes[2] == 'N',
	             "as a PNG WIC encoded from the bitmap");
	assert_equal(false, std::ranges::equal(fallback_bytes, std::vector<uint8_t>(64, 0x42)),
	             "not the mislabelled bytes");
}

namespace
{
	std::vector<uint8_t> bgra_of(const core::surface_ptr& surface)
	{
		std::vector<uint8_t> bytes;
		if (!surface) return bytes;
		const auto extent = surface->dimensions();
		for (int y = 0; y < extent.cy; ++y)
		{
			const auto* const line = surface->pixels_line(y);
			bytes.insert(bytes.end(), line, line + static_cast<size_t>(extent.cx) * 4);
		}
		return bytes;
	}
}

// A paste reads the pixels of the PNG a copy offers, alpha included, and - where the bytes are not a PNG file - the
// bitmap's beside them, which are opaque as a bitmap keeps no alpha.
static void should_read_the_pixels_a_copy_offers()
{
	const auto png = platform::probe_paste_bitmap(std::make_shared<png_clipboard_image>(
		std::vector<uint8_t>(std::begin(two_pixel_png), std::end(two_pixel_png))));
	assert_equal(true, png != nullptr, "the picture is found");
	const auto from_png = png ? png->image() : nullptr;
	assert_equal(true, from_png && from_png->dimensions() == core::sizei{2, 1}, "the PNG is decoded");
	assert_equal(true, bgra_of(from_png) == std::vector<uint8_t>{0, 0, 255, 255, 255, 0, 0, 128},
	             "into its pixels, alpha included");

	const auto bitmap = platform::probe_paste_bitmap(
		std::make_shared<png_clipboard_image>(std::vector<uint8_t>(64, 0x42)));
	const auto from_bitmap = bitmap ? bitmap->image() : nullptr;
	assert_equal(true, from_bitmap && from_bitmap->dimensions() == core::sizei{2, 1}, "the bitmap is read instead");
	assert_equal(true, bgra_of(from_bitmap) == std::vector<uint8_t>{0, 0, 255, 255, 255, 0, 0, 255},
	             "into its pixels, opaque");
}

// The recent-folder list must not wait on a share that has dropped, so a network location is
// recognised from its spelling and volume type without being reached.
static void should_recognise_network_locations()
{
	assert_equal(true, platform::is_network_location(core::folder_path(R"(\\server\share\photos)")),
	             "a UNC share is a network location");
	assert_equal(false, platform::is_network_location(temps.folder()), "the local temporary folder is not");
}

// Copied text keeps the tabs that line up its columns and the breaks between its lines - Diffractor's
// keyboard reference pastes into a spreadsheet by them - and any other control character is shown as
// '.', so the application it is pasted into cannot act on it.
static void should_keep_tabs_and_line_breaks_on_the_clipboard()
{
	assert_equal_strict("\tCtrl+C\tCopy\r\nnext\n", clipboard_safe_text("\tCtrl+C\tCopy\r\nnext\n"),
	                    "tabs and line breaks pass through");
	assert_equal_strict("a.b.c",
	                    clipboard_safe_text(std::string_view("a\0b\x1b"
	                                                         "c",
	                                                         5)),
	                    "other control characters are escaped");
	assert_equal_strict("\xC3\xA9\xE2\x82\xAC", clipboard_safe_text("\xC3\xA9\xE2\x82\xAC"),
	                    "other text passes through");
}

// create_folder makes each missing folder on the way down and reports one already there as made, past
// MAX_PATH as well as short of it. It fails where nothing can be made - under a file, or with a name the
// file system refuses - with the system's reason.
static void should_create_folders_on_the_way_down()
{
	const auto root = temps.next_folder("create");
	const auto nested = root.combine("a").combine("b").combine("c");
	assert_equal(true, platform::create_folder(nested).success(), "nested folders are made");
	assert_equal(true, platform::exists(nested), "and exist");
	assert_equal(true, platform::create_folder(nested).success(), "a folder already there counts as made");

	write_test_file(root.combine_file("file.txt"), "x");
	auto result = platform::create_folder(root.combine("file.txt").combine("sub"));
	assert_equal(true, result.failed(), "nothing is made under a file");
	assert_equal(false, result.error_message.empty(), "and the failure says why");

	result = platform::create_folder(root.combine("bad|name"));
	assert_equal(true, result.failed(), "a name the file system refuses is not made");
	assert_equal(false, result.error_message.empty(), "nor is that silent");

	// The temporary files' own clean-up stops at MAX_PATH, so the long folder is removed here. The shell
	// call create_folder made before could not make it at all.
	const auto long_root = root.combine("long");
	const core::scope_exit remove_long_root([long_root]
	{
		std::error_code removed;
		std::filesystem::remove_all(std::filesystem::path(L"\\\\?\\" + platform::to_shell_path(long_root)), removed);
	});

	// Without the \\?\ form a folder is refused from 248 characters, 12 short of MAX_PATH, so the chain ends
	// a level at each edge of that band - whatever the temporary folder's length - and goes on past 300.
	auto deep = long_root;
	std::vector<core::folder_path> levels;
	for (const size_t edge : {size_t{248}, size_t{259}})
	{
		const size_t length = deep.text().size();
		if (length + 1 < edge) deep = deep.combine(std::string(edge - length - 1, 'b'));
		levels.push_back(deep);
	}
	assert_equal(true, levels[0].text().size() == 248 && levels[1].text().size() == 259,
	             "the chain has a level at each edge of the band");

	while (deep.text().size() < 300) deep = deep.combine(std::string(40, 'd'));
	result = platform::create_folder(deep);
	assert_equal(true, result.success(), "a folder past MAX_PATH is made");
	assert_equal(true, platform::exists(deep), "and exists");
	assert_equal(true, platform::exists(levels[0]) && platform::exists(levels[1]),
	             "with the levels at the band's edges");

	const auto inside = deep.combine_file("inside.txt");
	write_test_file(inside, "deep");
	assert_equal_strict("deep", read_test_file(inside), "and holds a file");
}

static void should_remove_an_empty_directory_by_its_handle()
{
	const auto path = temps.next_folder("locked-directory");
	assert_equal(true, platform::create_folder(path).success(), "the directory is created");
	const auto lock = platform::open_file_lock(core::file_path(path.text()));
	assert_equal(true, lock != nullptr, "the directory can be opened as an identity token");
	if (lock)
	{
		const auto child = path.combine_file("retained.txt");
		write_test_file(child, "retained");
		const auto refused = platform::delete_file(lock);
		assert_equal(true, refused.failed() && refused.error == std::errc::directory_not_empty,
		             "an occupied directory retains its portable refusal reason");
		assert_equal_strict("retained", read_test_file(child), "the refusal retains unrelated contents");
		assert_equal(true, platform::delete_file(child).success(), "the test's child can be removed");
		assert_equal(true, platform::delete_file(lock).success(), "the empty directory is removed by its token");
	}
	assert_equal(false, platform::exists(path), "the removed directory is gone");
}

static void should_rename_a_directory_by_its_handle()
{
	const auto suffix = std::format("{}", core::now_us());
	const auto source = temps.next_folder("locked-rename-source-" + suffix);
	const auto destination = source.parent().combine("locked-rename-destination-" + suffix);
	assert_equal(true, platform::create_folder(source).success(), "the source directory is created");
	const auto lock = platform::open_file_lock(core::file_path(source.text()));
	assert_equal(true, lock != nullptr, "the source directory is locked");
	if (lock)
	{
		const auto refused = platform::move_file(core::file_path(source.text()), core::file_path(destination.text()),
		                                         true, false);
		assert_equal(true, refused.failed() && refused.error.value() == ERROR_SHARING_VIOLATION,
		             "another handle cannot rename the pinned directory");
		assert_equal(true, platform::exists(source) && !platform::exists(destination),
		             "a refused rename publishes nothing");
		const auto moved = platform::move_file(lock, core::file_path(destination.text()), true);
		assert_equal(true, moved.success(), "the source directory is renamed by its token");
	}
	assert_equal(false, platform::exists(source), "the source name is gone");
	assert_equal(true, platform::exists(destination), "the destination name is present");
}

static void should_exclude_mutations_while_verifying_a_locked_file()
{
	const auto root = temps.next_folder("locked-file");
	const auto source = root.combine_file("source.txt");
	const auto destination = root.combine_file("renamed.txt");
	write_test_file(source, "verified");
	const auto expected = platform::file_sha256(source);
	const auto mutation = platform::open_file_lock(source);
	assert_equal(true, mutation != nullptr, "a rename/delete token opens");
	const auto reader = platform::open_file_lock(source, platform::file_lock_mode::read);
	assert_equal(true, reader != nullptr, "a content reader coexists with the mutation token");
	if (!mutation || !reader) return;
	assert_equal(true, expected.has_value() && platform::file_sha256(reader) == expected,
	             "the held content is hashed without reopening a mutation handle");
	assert_equal(true, platform::open_file_lock(source) == nullptr, "a second mutation token is refused");
	const auto held = platform::open_file_lock_result(source);
	assert_equal(true,
	             !held.success() &&
	                 held.result.error == std::error_code(ERROR_SHARING_VIOLATION, std::system_category()),
	             "saying another holds the file", held.result.error_message);
	const auto source_w = platform::to_file_system_path(source);
	const auto writer = CreateFileW(source_w.c_str(), GENERIC_WRITE,
	                                FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, 0,
	                                nullptr);
	const auto error = GetLastError();
	if (writer != INVALID_HANDLE_VALUE) CloseHandle(writer);
	assert_equal(true, writer == INVALID_HANDLE_VALUE && error == ERROR_SHARING_VIOLATION,
	             "even a fully sharing writer cannot edit the verified content");
	const auto refused = platform::move_file(source, destination, true, false);
	assert_equal(true, refused.failed() && refused.error.value() == ERROR_SHARING_VIOLATION,
	             "another handle cannot replace the verified pathname");
	assert_equal(true, platform::move_file(mutation, destination, true).success(),
	             "the held mutation token can rename while its content reader remains open");
	assert_equal(true, platform::file_sha256(reader) == expected, "the reader retains the renamed identity");
	assert_equal(false, platform::exists(source), "the old pathname is absent after the token rename");
	assert_equal(true, platform::exists(destination), "the verified destination is present");
}

// A commit held to the file at its destination keeps it from writers and renames while it validates, so what it
// compared is what it moves aside.
static void should_hold_the_destination_while_a_commit_validates()
{
	const auto root = temps.next_folder("held-destination");
	const auto destination = root.combine_file("photo.jpg");
	write_test_file(destination, "original");
	platform::atomic_file_writer_options options;
	options.commit = platform::atomic_commit::keep_original;
	options.expected_destination = platform::file_attributes(destination);
	DWORD written = ERROR_SUCCESS;
	auto renamed = true;
	options.validate = [&]
	{
		const auto path = platform::to_file_system_path(destination);
		const auto writer = CreateFileW(path.c_str(), GENERIC_WRITE,
		                                FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
		                                0, nullptr);
		written = GetLastError();
		if (writer != INVALID_HANDLE_VALUE) CloseHandle(writer);
		renamed = platform::move_file(destination, root.combine_file("moved.jpg"), true, false).success();
		return true;
	};

	const auto opened = platform::create_atomic_file_writer_result(destination, options);
	assert_equal(true, opened.success(), "the writer opens");
	if (!opened.writer) return;
	const std::string_view text = "edited";
	assert_equal(true, opened.writer->write({reinterpret_cast<const uint8_t*>(text.data()), text.size()}).success(),
	             "and writes");
	assert_equal(true, opened.writer->commit().success(), "the commit publishes");
	assert_equal(true, written == ERROR_SHARING_VIOLATION, "no writer could open the destination as it validated");
	assert_equal(false, renamed, "nor could another handle rename it");
	assert_equal_strict("edited", read_test_file(destination), "the stage is published");
	assert_equal_strict("original", read_test_file(root.combine_file("photo-original.jpg")), "the original kept");
}

static void should_keep_move_failures_and_rename_nonempty_trees()
{
	const auto root = temps.next_folder("rename-policy");
	const auto source = root.combine_file("source.txt");
	const auto destination = root.combine_file("destination.txt");
	write_test_file(source, "original");
	auto reader = platform::open_file(source, platform::file_open_mode::read);
	assert_equal(true, reader != nullptr, "a read handle is held without delete sharing");
	const auto blocked = platform::move_file(source, destination, true, false);
	assert_equal(true, blocked.failed(), "rename-only reports a sharing failure");
	assert_equal(true, blocked.error.value() == ERROR_SHARING_VIOLATION, "the native reason survives the wrapper");
	assert_equal(true, !blocked.error_message.empty(), "the reason is also readable");
	assert_equal(true, platform::exists(source) && !platform::exists(destination),
	             "no copy is published after a denied rename");
	reader.reset();
	assert_equal(true, platform::move_file(source, destination, true, false).success(),
	             "the rename works after closing");
	write_test_file(source, "second");
	const auto collision = platform::move_file(source, destination, true, false);
	assert_equal(true, collision.failed() && static_cast<bool>(collision.error),
	             "collisions retain their native error");
	const auto shared_source = root.combine_file("shared-source.txt");
	const auto shared_destination = root.combine_file("shared-renamed.txt");
	write_test_file(shared_source, "shared");
	const auto shared_reader = platform::open_file(shared_source, platform::file_open_mode::read_shared);
	assert_equal(true, shared_reader != nullptr, "a source can explicitly allow writes and renames");
	const auto native_name = platform::to_file_system_path(shared_source);
	auto* const writer = CreateFileW(native_name.c_str(), GENERIC_WRITE,
	                                 FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, 0,
	                                 nullptr);
	assert_equal(true, writer != INVALID_HANDLE_VALUE, "a concurrent writer is not denied by the shared reader");
	if (writer != INVALID_HANDLE_VALUE) CloseHandle(writer);
	assert_equal(true, platform::move_file(shared_source, shared_destination, true, false).success(),
	             "the source can be renamed while the shared reader lives");
	if (shared_reader)
	{
		std::array<uint8_t, 6> bytes{};
		assert_equal(true, shared_reader->read_at(0, bytes.data(), bytes.size()) == bytes.size(),
		             "the same object is still readable after its rename");
		assert_equal_strict("shared", std::string_view(reinterpret_cast<const char*>(bytes.data()), bytes.size()),
		                    "the old token still supplies the original bytes");
		assert_equal_strict("shared-renamed.txt", shared_reader->path().name().sv(),
		                    "its path follows the live object rather than the old cached filename");
	}
	for (int i = 0; i < 10; ++i)
	{
		const auto tree = root.combine(std::format("tree-{}", i));
		const auto renamed = root.combine(std::format("renamed-{}", i));
		assert_equal(true, platform::create_folder(tree.combine("nested")).success(), "the nested source is created");
		write_test_file(tree.combine("nested").combine_file("child.txt"), "descendant");
		const auto moved = platform::move_file(core::file_path(tree.text()), core::file_path(renamed.text()), true,
		                                       false);
		if (moved.failed()) std::printf("tree rename error %d: %s\n", moved.error.value(), moved.error_message.c_str());
		assert_equal(true, moved.success(), "a nonempty directory is renamed without a file-copy fallback");
		assert_equal(true, !platform::exists(tree) && platform::exists(renamed),
		             "the tree is present under only the new name");
		assert_equal_strict("descendant", read_test_file(renamed.combine("nested").combine_file("child.txt")),
		                    "its descendants move intact");
	}
}

// What the synchronous web client sends and how it answers is checked on both backends in platform_web_tests.cpp;
// this is what only Windows has to answer for: files whose paths are longer than MAX_PATH.
static void should_send_web_requests_to_and_from_long_paths()
{
	loopback::server server;
	assert_equal(true, server.listening(), "the loopback server listens");

	constexpr std::string_view boundary = "54B8723DE6044695A68C838E8BF0CB00";
	server.respond("/file", {loopback::http_response(200, "OK", "file body")});

	const auto host = platform::connect_to_host("127.0.0.1", false, server.port());
	assert_equal(true, host != nullptr, "connected");

	// Downloads and attachments reach files whose paths are longer than MAX_PATH.
	const auto long_root = temps.next_folder("long");
	auto deep = long_root;
	while (deep.text().size() < MAX_PATH + 20) deep = deep.combine(std::string(40, 'd'));

	// The temporary files' own clean-up stops at MAX_PATH, so this folder is removed here.
	const core::scope_exit remove_long_root([long_root]
	{
		std::error_code removed;
		std::filesystem::remove_all(std::filesystem::path(L"\\\\?\\" + platform::to_shell_path(long_root)), removed);
	});

	assert_equal(true, platform::create_folder(deep).success(), "the long folder is made");
	assert_equal(true, platform::exists(deep), "and exists");

	const auto long_download = deep.combine_file("download.txt");
	platform::web_request fetch;
	fetch.path = "/file";
	fetch.download_file_path = long_download;
	auto r = platform::send_request(host, fetch);
	assert_equal(200, r.status_code, "a download to a long path");
	assert_equal_strict("file body", read_test_file(long_download), "the long path holds the download");

	const auto long_zip = deep.combine_file("logs.zip");
	write_test_file(long_zip, std::string_view("PK\x03\x04zip", 7));
	platform::web_request upload;
	upload.verb = platform::web_request_verb::post;
	upload.path = "/upload";
	upload.form_data = {{"k", "v"}};
	upload.file_form_data_name = "ff";
	upload.file_name = "logs.zip";
	upload.file_path = long_zip;
	r = platform::send_request(host, upload);
	assert_equal(404, r.status_code, "an attachment from a long path");
	assert_equal_strict(
		std::format("--{0}\r\nContent-Disposition: form-data; name=\"k\"\r\nContent-Type: text/plain; "
	                "charset=\"utf-8\"\r\n\r\nv\r\n--{0}\r\nContent-Disposition: form-data; name=\"ff\"; "
	                "filename=\"logs.zip\"\r\nContent-Type: application/x-zip-compressed\r\n\r\n{1}\r\n--{0}--",
	                boundary, std::string_view("PK\x03\x04zip", 7)),
		server.last().body, "is sent whole");
}

static void should_keep_offscreen_windows_out_of_the_shell()
{
	assert_equal(true, platform::is_ui_thread(), "native windows use the registered UI thread");
	const auto foreground = GetForegroundWindow();
	platform::window_options options;
	options.spec = platform::app_window_spec{};
	options.offscreen = true;
	options.client_size = {240, 160};
	platform::window_events events;
	const auto window = platform::create_window(options, events);
	assert_equal(true, window != nullptr, "a real offscreen application window is created");
	if (!window) return;
	const core::scope_exit destroy([&] { window->destroy(); });
	const auto native = window->native_handle().as<HWND>(platform::native_window_kind::win32);
	const auto style = GetWindowLongPtrW(native, GWL_EXSTYLE);
	assert_equal(false, (style & WS_EX_APPWINDOW) != 0, "an offscreen window has no taskbar button");
	assert_equal(true, (style & WS_EX_TOOLWINDOW) != 0, "nor an Alt+Tab entry");
	assert_equal(true, (style & WS_EX_NOACTIVATE) != 0, "the native window cannot activate");
	window->show(true);
	window->focus();
	assert_equal(true, GetForegroundWindow() == foreground, "show and focus leave the foreground alone");
	DWORD cloaked = 0;
	assert_equal(true,
	             SUCCEEDED(DwmGetWindowAttribute(native, DWMWA_CLOAKED, &cloaked, sizeof(cloaked))) &&
	                 (cloaked & DWM_CLOAKED_APP) != 0,
	             "the shell never shows it: the application has cloaked it");
	RECT bounds{};
	assert_equal(true, GetWindowRect(native, &bounds) != FALSE, "offscreen bounds are available");
	const POINT middle{(bounds.left + bounds.right) / 2, (bounds.top + bounds.bottom) / 2};
	assert_equal(false, GetAncestor(WindowFromPoint(middle), GA_ROOT) == native, "nor does the pointer find it");
	assert_equal(false, window->is_occluded(), "while it paints, as a window on the desktop does");
}

// What an application shows on another screen is a window of its own over the bounds it is given, owned by the
// application's window, with no taskbar button, that never activates.
static void should_present_without_a_taskbar_button_or_the_keyboard()
{
	platform::window_options app_options;
	app_options.spec = platform::app_window_spec{};
	app_options.offscreen = true;
	app_options.client_size = {240, 160};
	platform::window_events events;
	const auto app = platform::create_window(app_options, events);
	assert_equal(true, app != nullptr, "an application window is created");
	if (!app) return;
	const core::scope_exit destroy_app([&] { app->destroy(); });

	platform::window_options options;
	options.spec = platform::presentation_window_spec{};
	options.parent = app.get();
	const auto presentation = platform::create_window(options, events);
	assert_equal(true, presentation != nullptr, "a presentation is created");
	if (!presentation) return;
	const core::scope_exit destroy([&] { presentation->destroy(); });

	const auto native = presentation->native_handle().as<HWND>(platform::native_window_kind::win32);
	const auto style = GetWindowLongPtrW(native, GWL_STYLE);
	const auto ex_style = GetWindowLongPtrW(native, GWL_EXSTYLE);
	assert_equal(true, (style & WS_POPUP) != 0 && (style & WS_CAPTION) != WS_CAPTION,
	             "it is a window of its own without a caption");
	assert_equal(true, (ex_style & WS_EX_TOOLWINDOW) != 0, "with no taskbar button");
	assert_equal(true, (ex_style & WS_EX_NOACTIVATE) != 0, "that never activates");
	assert_equal(true,
	             GetWindow(native, GW_OWNER) == app->native_handle().as<HWND>(platform::native_window_kind::win32),
	             "owned by the application's window");

	// Placed without being shown, so the test puts nothing on a screen.
	const core::recti bounds{-3000, -2000, -2000, -1400};
	presentation->set_bounds(bounds, false);
	assert_equal(true, presentation->bounds() == bounds, "it covers the bounds it is given");
	assert_equal(false, presentation->is_visible(), "and shows only when asked");
}

std::optional<int> run_inherited_pipe_child(const int argc, char* argv[])
{
	if (argc < 2) return {};
	const std::string_view mode(argv[1]);
	if (mode == "--hold-line-pipes")
	{
		(void)std::getchar();
		return 0;
	}
	if (mode != "--inherit-line-pipes") return {};

	const auto exe = platform::to_file_system_path(platform::running_app_path());
	auto args = L"\"" + exe + L"\" --hold-line-pipes";
	STARTUPINFOW startup{sizeof(startup)};
	startup.dwFlags = STARTF_USESTDHANDLES;
	startup.hStdInput = GetStdHandle(STD_INPUT_HANDLE);
	startup.hStdOutput = GetStdHandle(STD_OUTPUT_HANDLE);
	startup.hStdError = GetStdHandle(STD_ERROR_HANDLE);
	PROCESS_INFORMATION process{};
	if (!CreateProcessW(exe.c_str(), args.data(), nullptr, nullptr, TRUE, CREATE_NO_WINDOW, nullptr, nullptr, &startup,
	                    &process))
		return 1;
	CloseHandle(process.hThread);
	CloseHandle(process.hProcess);
	std::fputs("last stdout", stdout);
	std::fputs("last stderr", stderr);
	return 7;
}

static void should_keep_resize_edges_separate_from_scroll_controls()
{
	class drawn_content final : public platform::window_events
	{
		platform::hit_region hit_test(core::pointi) override { return platform::hit_region::control; }
	};
	platform::window_options options;
	options.spec = platform::app_window_spec{.drawn_caption = true};
	options.offscreen = true;
	options.client_size = {640, 320};
	drawn_content events;
	const auto window = platform::create_window(options, events);
	assert_equal(true, window != nullptr, "a real custom-caption window is created");
	if (!window) return;
	const core::scope_exit destroy([&] { window->destroy(); });
	const auto native = window->native_handle().as<HWND>(platform::native_window_kind::win32);
	const auto hit = [&](const core::pointi pt)
	{
		const auto screen = window->client_to_screen(pt);
		return static_cast<int>(SendMessageW(native, WM_NCHITTEST, 0, MAKELPARAM(screen.x, screen.y)));
	};
	const auto extent = window->client_extent();
	const auto side = core::round(9 * window->scale());
	const auto y = extent.cy / 2;
	assert_equal(HTLEFT, hit({side - 1, y}), "a full-sized control cannot take the left resize hit band");
	assert_equal(HTRIGHT, hit({extent.cx - side, y}), "the resize band starts inside the drawn client");
	assert_equal(HTCLIENT, hit({extent.cx - side - 1, y}), "the inner part of a scrollbar remains interactive");
	assert_equal(HTBOTTOM, hit({extent.cx / 2, extent.cy - 1}), "the bottom is still resizable");
	assert_equal(HTBOTTOMRIGHT, hit({extent.cx - 1, extent.cy - 1}), "the corner resizes diagonally");
	window->set_resize_scale(2);
	const auto larger_side = core::round(18 * window->scale());
	assert_equal(HTRIGHT, hit({extent.cx - larger_side, y}), "large text enlarges the invisible resize band");
	assert_equal(HTCLIENT, hit({extent.cx - larger_side - 1, y}), "the wider scrollbar still responds inside it");
	assert_equal(true, window->client_extent() == extent, "a resize band never insets the drawn content");

	window->full_screen(true);
	assert_equal(HTCLIENT, hit({window->client_extent().cx - 1, window->client_extent().cy / 2}),
	             "fullscreen has no resize hit band");
}

// Input posted to a window arrives through its message queue, as the keyboard's and the mouse's do: nothing reaches the
// window until the queue is read, and then each in the order it was posted.
static void should_take_posted_input_through_the_message_queue()
{
	class recorded_events final : public platform::window_events
	{
	public:
		std::vector<std::string> heard;

		bool on_event(const platform::window_event& event) override
		{
			return platform::dispatch_window_event(event,
			                                       [this](const platform::window_key_down_event& e) -> bool
			{
				heard.push_back(std::format("down {}{}{}", static_cast<uint32_t>(e.key), e.keys.repeat ? " repeat" : "",
				                            e.system ? " system" : ""));
				return true;
			}, [this](const platform::window_key_up_event& e) -> bool
			{
				heard.push_back(std::format("up {}{}", static_cast<uint32_t>(e.key), e.system ? " system" : ""));
				return true;
			}, [this](const platform::window_pointer_event& e) {
				if (e.action == platform::pointer_action::move)
					heard.push_back(std::format("move {} {}", e.loc.x, e.loc.y));
				else if (e.action == platform::pointer_action::down)
					heard.push_back(std::format("press {} {}", e.loc.x, e.loc.y));
				else if (e.action == platform::pointer_action::up)
					heard.push_back(std::format("release {} {}", e.loc.x, e.loc.y));
			}, [this](const platform::window_focus_event& e) { heard.push_back(e.has_focus ? "focus" : "blur"); });
		}
	};

	const auto deliver = []
	{
		MSG message{};
		while (PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE)) DispatchMessageW(&message);
	};

	platform::window_options options;
	options.spec = platform::app_window_spec{};
	options.offscreen = true;
	options.client_size = {240, 160};
	recorded_events events;
	const auto window = platform::create_window(options, events);
	assert_equal(true, window != nullptr, "a real offscreen application window is created");
	if (!window) return;
	const core::scope_exit destroy([&] { window->destroy(); });
	window->show(true);
	deliver();
	events.heard.clear();

	assert_equal(true, window->is_hidden_from_desktop(), "an offscreen window is kept from the desktop");
	const auto placement = window->placement();
	assert_equal(true, placement.bounds == window->bounds() && !placement.maximized,
	             "and returns, when restored, to where it is");

	assert_equal(true, window->post_focus(true), "the keyboard arriving is queued");
	assert_equal(true,
	             window->post_key(platform::key::a, true, false) && window->post_key(platform::key::a, true, true),
	             "a key and its repeat");
	assert_equal(true, window->post_key(platform::key::a, false, false), "and its release");
	assert_equal(true,
	             window->post_key(platform::key::alt, true, false) && window->post_key(platform::key::x, true, false),
	             "a key with Alt held");
	window->post_key(platform::key::x, false, false);
	window->post_key(platform::key::alt, false, false);
	assert_equal(true, window->post_pointer(platform::pointer_action::move, platform::pointer_button::left, {20, 30}),
	             "the pointer moving");
	window->post_pointer(platform::pointer_action::down, platform::pointer_button::left, {20, 30});
	window->post_pointer(platform::pointer_action::up, platform::pointer_button::left, {21, 31});
	assert_equal(true, events.heard.empty(), "nothing arrives until the queue is read");

	deliver();
	const auto alt = static_cast<uint32_t>(platform::key::alt);
	// Windows reports Alt's own release as a system key, as it does the keyboard's.
	const std::vector<std::string> expected{"focus",
	                                        "down 65",
	                                        "down 65 repeat",
	                                        "up 65",
	                                        std::format("down {} system", alt),
	                                        "down 88 system",
	                                        "up 88 system",
	                                        std::format("up {} system", alt),
	                                        "move 20 30",
	                                        "press 20 30",
	                                        "release 21 31"};
	assert_equal(true, events.heard == expected,
	             "each arrives through the queue, in order, as the keyboard and mouse send it");
	if (events.heard != expected)
		for (const auto& heard : events.heard) std::printf("  heard: %s\n", heard.c_str());
}

// Windows reports AltGr as Ctrl+Alt. A key-down is AltGr typing where the layout types a character for it with
// them held, and a Ctrl+Alt shortcut where it types none. The key state a window reads is its thread's, which a
// test sets.
static void should_tell_alt_graph_typing_from_a_ctrl_alt_shortcut()
{
	struct key_events final : platform::window_events
	{
		std::vector<platform::key_state> downs;

		bool on_event(const platform::window_event& event) override
		{
			return platform::dispatch_window_event(event, [this](const platform::window_key_down_event& e) -> bool
			{
				downs.push_back(e.keys);
				return true;
			});
		}
	};

	platform::window_options options;
	options.spec = platform::app_window_spec{};
	options.offscreen = true;
	options.client_size = {120, 80};
	key_events events;
	const auto window = platform::create_window(options, events);
	assert_equal(true, window != nullptr, "a window takes the keys");
	if (!window) return;
	const core::scope_exit destroy([&] { window->destroy(); });
	const auto native = window->native_handle().as<HWND>(platform::native_window_kind::win32);

	BYTE saved[256]{};
	assert_equal(true, GetKeyboardState(saved) != FALSE, "the thread's key state is read");
	const core::scope_exit restore([&saved] { SetKeyboardState(saved); });

	auto held = std::to_array(saved);
	held[VK_CONTROL] = held[VK_LCONTROL] = 0x80;
	held[VK_MENU] = held[VK_RMENU] = 0x80;
	SetKeyboardState(held.data());

	const auto layout = GetKeyboardLayout(0);
	const auto press = [native, layout, &events](const UINT key)
	{
		const auto scan = MapVirtualKeyExW(key, MAPVK_VK_TO_VSC, layout);
		SendMessageW(native, WM_KEYDOWN, key, MAKELPARAM(1, scan));
		return !events.downs.empty() && events.downs.back().alt_graph;
	};

	assert_equal(false, press(VK_F5), "Ctrl+Alt+F5 types nothing on any layout, so it is a shortcut");
	assert_equal(false, press(VK_LEFT), "as is Ctrl+Alt+Left");

	// Whether a letter types with AltGr is the layout's to say: where this one types any, that key is typing.
	for (UINT key = 'A'; key <= 'Z'; ++key)
	{
		wchar_t typed[8]{};
		const auto count = ToUnicodeEx(key, MapVirtualKeyExW(key, MAPVK_VK_TO_VSC, layout), held.data(), typed,
		                               static_cast<int>(std::size(typed)), 4, layout);
		if (count <= 0 || typed[0] < L' ') continue;
		assert_equal(true, press(key), "a letter the layout types a character for with AltGr is typing");
		break;
	}

	held[VK_MENU] = held[VK_RMENU] = 0;
	SetKeyboardState(held.data());
	assert_equal(false, press('A'), "and Ctrl without Alt is a shortcut whatever the layout");
}

static void should_delete_the_crash_dump_once_crash_returns()
{
	struct crashing_application final : platform::process_events
	{
		core::file_path given;
		bool dump_there = false;
		core::file_path keep_at;

		void crash(const core::file_path dump_file_path) override
		{
			given = dump_file_path;
			dump_there = platform::exists(dump_file_path);
			if (!keep_at.is_empty()) platform::move_file(dump_file_path, keep_at, true);
		}

		void save_recovery_state() override {}
	};

	const auto written_dump = []
	{
		const auto path = temps.next_path(".dmp");
		write_test_file(path, "MDMP");
		return path;
	};

	crashing_application dropping;
	const auto dropped = written_dump();
	report_crash(dropping, dropped, true);
	assert_equal(true, dropping.given == dropped && dropping.dump_there, "the application is given the dump");
	assert_equal(false, platform::exists(dropped), "which is deleted when crash returns");

	crashing_application keeping;
	keeping.keep_at = temps.next_path(".dmp");
	const auto kept = written_dump();
	report_crash(keeping, kept, true);
	assert_equal(true, platform::exists(keeping.keep_at), "a dump the application moved is kept");

	crashing_application unwritten;
	const auto failed = written_dump();
	report_crash(unwritten, failed, false);
	assert_equal(true, unwritten.given.is_empty(), "a crash with no dump is reported without one");
	assert_equal(false, platform::exists(failed), "and the file the write left is deleted first");
}

static void should_offer_each_drag_format_once()
{
	const auto dir = temps.next_folder("drag-formats");
	assert_equal(true, platform::create_folder(dir).success(), "drag folder is created");
	const auto file1 = dir.combine_file("first.jpg");
	const auto file2 = dir.combine_file("second.jpg");
	write_test_file(file1, "a");
	write_test_file(file2, "b");

	const std::vector<core::file_path> files{file1, file2};
	const std::vector<core::folder_path> folders;
	const auto probe = platform::probe_drag_data_object(files, folders);

	assert_equal(true, probe.advertises_hdrop, "advertises CF_HDROP");
	assert_equal(true, probe.advertises_shell_id_list, "advertises CFSTR_SHELLIDLIST");
	assert_equal(true, probe.hdrop_enum_index >= 0, "CF_HDROP is enumerated");
	assert_equal(true, probe.shell_id_list_enum_index >= 0, "CFSTR_SHELLIDLIST is enumerated");
	assert_equal(true, probe.hdrop_enum_index < probe.shell_id_list_enum_index,
	             "CF_HDROP enumerated before CFSTR_SHELLIDLIST");
	assert_equal(2, probe.hdrop_count, "CF_HDROP yields 2 files");
	assert_equal(2, probe.shell_id_list_count, "CFSTR_SHELLIDLIST yields 2 items");
	assert_equal(2, static_cast<int>(probe.hdrop_paths.size()), "CF_HDROP resolved path count");
	assert_equal(2, static_cast<int>(probe.shell_id_list_paths.size()), "CFSTR_SHELLIDLIST resolved path count");

	const auto contains_name = [](const std::vector<std::wstring>& paths, const wchar_t* name)
	{
		return std::ranges::any_of(paths, [name](const std::wstring& p)
		{
			auto lower = p;
			std::ranges::transform(lower, lower.begin(), towlower);
			return lower.contains(name);
		});
	};

	assert_equal(true, contains_name(probe.hdrop_paths, L"first.jpg"), "CF_HDROP resolves first.jpg");
	assert_equal(true, contains_name(probe.hdrop_paths, L"second.jpg"), "CF_HDROP resolves second.jpg");
	assert_equal(true, contains_name(probe.shell_id_list_paths, L"first.jpg"), "SHELLIDLIST resolves first.jpg");
	assert_equal(true, contains_name(probe.shell_id_list_paths, L"second.jpg"), "SHELLIDLIST resolves second.jpg");
}

static void should_classify_mapi_results()
{
	assert_equal(true, platform::classify_mapi_result(0) == platform::mail_result::sent, "MAPI success");
	assert_equal(true, platform::classify_mapi_result(1) == platform::mail_result::canceled, "MAPI user abort");
	assert_equal(true, platform::classify_mapi_result(3) == platform::mail_result::failed, "MAPI login failure");
}

void register_platform_system_win_tests(test_registry& tests)
{
	tests.add("Should keep offscreen windows out of the shell"s, should_keep_offscreen_windows_out_of_the_shell);
	tests.add("Should present without a taskbar button or the keyboard"s,
	          should_present_without_a_taskbar_button_or_the_keyboard);
	tests.add("Should keep resize edges separate from scroll controls"s,
	          should_keep_resize_edges_separate_from_scroll_controls);
	tests.add("Should take posted input through the message queue"s,
	          should_take_posted_input_through_the_message_queue);
	tests.add("Should tell AltGr typing from a Ctrl+Alt shortcut"s,
	          should_tell_alt_graph_typing_from_a_ctrl_alt_shortcut);
	tests.add("Should convert dates with their own DST offset"s, should_convert_dates_with_their_own_dst_offset);
	tests.add("Should tabulate time zone offsets like the system"s, should_tabulate_time_zone_offsets_like_the_system);
	tests.add("Should convert the current zone like the system"s, should_convert_the_current_zone_like_the_system);
	tests.add("Should tabulate local time once per year"s, should_tabulate_local_time_once_per_year);
	tests.add("Should pass bare save dialog extensions"s, should_pass_bare_save_dialog_extensions);
	tests.add("Should open the save dialog on the suggested type"s, should_open_the_save_dialog_on_the_suggested_type);
	tests.add("Should refuse a folder that is its own parent"s, should_refuse_a_folder_that_is_its_own_parent);
	tests.add("Should convert extended file system paths"s, should_convert_extended_file_system_paths);
	tests.add("Should convert utf8 to ansi"s, should_convert_utf8_to_ansi);
	tests.add("Should persist strings in registry"s, should_persist_to_registry);
	tests.add("Should validate registry value types and sizes"s, should_validate_registry_value_types_and_sizes);
	tests.add("Should preserve writability probe collisions"s, should_preserve_writability_probe_collisions);
	tests.add("Should initialize Unicode INI settings"s, should_initialize_unicode_ini_settings);
	tests.add("Should read INI values earlier builds wrote"s, should_read_ini_values_earlier_builds_wrote);
	tests.add("Should double-terminate shell destination buffers"s, should_double_terminate_shell_destination_buffers);
	tests.add("Should classify an aborted shell operation as cancelled"s,
	          should_classify_an_aborted_shell_operation_as_cancelled);
	tests.add("Should let Windows confirm recycle that would destroy"s,
	          should_let_windows_confirm_recycle_that_would_destroy);
	tests.add("Should not ask again for a delete confirmed as permanent"s,
	          should_not_ask_again_for_a_delete_confirmed_as_permanent);
	tests.add("Should leave everything where it cannot all be recycled"s,
	          should_leave_everything_where_it_cannot_all_be_recycled);
	tests.add("Should read coherent number format snapshots"s, should_read_coherent_number_format_snapshots);
	tests.add("Should reject unusable file names"s, should_reject_unusable_file_names);
	tests.add("Should publish pasted bitmap after closing stage"s, should_publish_pasted_bitmap_after_closing_stage);
	tests.add("Should paste the PNG a copy offers"s, should_paste_the_png_a_copy_offers);
	tests.add("Should read the pixels a copy offers"s, should_read_the_pixels_a_copy_offers);
	tests.add("Should recognise network locations"s, should_recognise_network_locations);
	tests.add("Should keep tabs and line breaks on the clipboard"s, should_keep_tabs_and_line_breaks_on_the_clipboard);
	tests.add("Should create folders on the way down"s, should_create_folders_on_the_way_down);
	tests.add("Should remove an empty directory by its handle"s, should_remove_an_empty_directory_by_its_handle);
	tests.add("Should rename a directory by its handle"s, should_rename_a_directory_by_its_handle);
	tests.add("Should exclude mutations while verifying a locked file"s,
	          should_exclude_mutations_while_verifying_a_locked_file);
	tests.add("Should hold the destination while a commit validates"s,
	          should_hold_the_destination_while_a_commit_validates);
	tests.add("Should keep move failures and rename nonempty trees"s,
	          should_keep_move_failures_and_rename_nonempty_trees);
	tests.add("Should send web requests to and from long paths"s, should_send_web_requests_to_and_from_long_paths);
	tests.add("Should delete the crash dump once crash returns"s, should_delete_the_crash_dump_once_crash_returns);
	tests.add("Should offer each drag format once"s, should_offer_each_drag_format_once);
	tests.add("Should classify MAPI results"s, should_classify_mapi_results);
}
