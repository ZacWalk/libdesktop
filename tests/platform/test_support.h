#pragma once

// The run's own temporary folder is libdesktop's public test owner, removed at the end of the run.
#include "test.h"
#include "libdesktop/platform.h"
#include "libdesktop/platform/test_support.h"

#include <bit>
#include <chrono>
#include <thread>

template <typename Operation, typename IsBusy> auto retry_clipboard(Operation operation, IsBusy is_busy)
{
	const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(200);
	auto result = operation();
	while (is_busy(result) && std::chrono::steady_clock::now() < deadline)
	{
		std::this_thread::sleep_for(std::chrono::milliseconds(5));
		result = operation();
	}
	return result;
}
#include <fstream>

inline platform::test::temp_files temps;

inline void write_test_file(const core::file_path path, const std::string_view text)
{
	std::ofstream fs(platform::to_stream_path(path), std::ios::binary | std::ios::trunc);
	fs << text;
}

inline std::string read_test_file(const core::file_path path)
{
	const auto data = platform::blob_from_file(path);
	return {std::bit_cast<const char*>(data.data()), data.size()};
}
