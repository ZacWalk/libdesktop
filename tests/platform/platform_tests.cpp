// libdesktop-platform's one test runner.

#include "libdesktop/platform.h"
#include "platform/test_support.h"
#include "test.h"

#include <clocale>
#ifndef _WIN32
#include <SDL3/SDL.h>
#endif

void register_platform_machine_tests(test_registry& tests);
void register_platform_system_tests(test_registry& tests);
void register_platform_tasks_tests(test_registry& tests);
void register_platform_media_tests(test_registry& tests);
void register_platform_services_tests(test_registry& tests);
void register_platform_shell_tests(test_registry& tests);
void register_platform_web_tests(test_registry& tests);
void register_platform_picker_tests(test_registry& tests);
void register_crash_send_tests(test_registry& tests);
void register_instance_tests(test_registry& tests);
std::optional<int> run_instance_test_child(int argc, char* argv[]);
std::optional<int> run_argument_record_child(int argc, char* argv[]);
std::optional<int> run_line_printing_child(int argc, char* argv[]);
#ifdef _WIN32
void register_os_tests(test_registry& tests);
std::optional<int> run_inherited_pipe_child(int argc, char* argv[]);
#else
// The SDL backend's.
void register_window_icon_tests(test_registry& tests);
void register_audio_tests(test_registry& tests);
void register_sdl_image_tests(test_registry& tests);
void register_clipboard_tests(test_registry& tests);
void register_drop_tests(test_registry& tests);
void register_offscreen_window_tests(test_registry& tests);
// The POSIX backend's.
void register_posix_web_tests(test_registry& tests);
void register_posix_async_web_tests(test_registry& tests);
void register_posix_files_tests(test_registry& tests);
void register_launch_tests(test_registry& tests);
void register_crash_guard_tests(test_registry& tests);
#endif
#if defined(_WIN32) || defined(__linux__)
// Each backend's crash reporter, checked in child processes of this program.
std::optional<int> run_crash_test_child(int argc, char* argv[]);
void register_crash_tests(test_registry& tests);
#endif
#ifdef __linux__
void register_mount_table_tests(test_registry& tests);
void register_mounts_tests(test_registry& tests);
void register_trash_tests(test_registry& tests);
void register_clipboard_format_tests(test_registry& tests);
void register_runtime_folder_tests(test_registry& tests);
void register_linux_launch_tests(test_registry& tests);
void register_linux_web_tests(test_registry& tests);
#endif

static void register_tests(test_registry& tests)
{
	register_platform_machine_tests(tests);
	register_platform_tasks_tests(tests);
	register_platform_media_tests(tests);
	register_platform_services_tests(tests);
	register_platform_shell_tests(tests);
	register_platform_web_tests(tests);
	register_platform_picker_tests(tests);
	register_platform_system_tests(tests);
	register_crash_send_tests(tests);
	register_instance_tests(tests);
#ifdef _WIN32
	register_os_tests(tests);
#else
	register_window_icon_tests(tests);
	register_audio_tests(tests);
	register_sdl_image_tests(tests);
	register_clipboard_tests(tests);
	register_drop_tests(tests);
	register_offscreen_window_tests(tests);
	register_posix_web_tests(tests);
	register_posix_async_web_tests(tests);
	register_posix_files_tests(tests);
	register_launch_tests(tests);
	register_crash_guard_tests(tests);
#endif
#if defined(_WIN32) || defined(__linux__)
	register_crash_tests(tests);
#endif
#ifdef __linux__
	register_mount_table_tests(tests);
	register_mounts_tests(tests);
	register_trash_tests(tests);
	register_clipboard_format_tests(tests);
	register_runtime_folder_tests(tests);
	register_linux_launch_tests(tests);
	register_linux_web_tests(tests);
#endif
}

int main(const int argc, char* argv[])
{
	platform::set_ui_thread();
#ifndef _WIN32
	// Latch SDL's main-thread identity before any test initializes SDL audio from a worker thread.
	SDL_Init(0);
#endif
	if (const auto child = run_argument_record_child(argc, argv)) return *child;
	if (const auto child = run_line_printing_child(argc, argv)) return *child;
#ifdef _WIN32
	if (const auto child = run_inherited_pipe_child(argc, argv)) return *child;
#endif
	if (const auto child = run_instance_test_child(argc, argv)) return *child;
#if defined(_WIN32) || defined(__linux__)
	if (const auto child = run_crash_test_child(argc, argv)) return *child;
#endif
	core::set_app_name("LibDesktop-Tests");
#ifdef _WIN32
	std::setlocale(LC_ALL, "en_US.UTF-8");
#else
	std::setlocale(LC_CTYPE, "C.UTF-8");
#endif
	const platform::thread_init thread;
	platform::start_log();

	struct registry final : test_registry
	{
		std::vector<std::pair<std::string, std::function<void()>>> tests;
		void add(std::string name, std::function<void()> f) override
		{
			tests.emplace_back(std::move(name), std::move(f));
		}
	} all;

	register_tests(all);
	return run_registered_tests(all, argc, argv, [] { return temps.delete_temps(); });
}
