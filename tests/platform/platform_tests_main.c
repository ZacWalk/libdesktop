// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: the program of platform's suites: the loop, the mailbox, the packed kinds, the windows, the ui's wiring, the
// presenting, the services, the mixer, the image service, the agent's transport and the GPU's crash guard, each over
// offscreen windows, and the backend's own suites. With a first argument naming a child, it is the application a suite
// runs as a process of its own.

#include "platform_tests.h"

#include <string.h>

int main(int argc, char** argv)
{
	if (argc > 1)
	{
		if (strcmp(argv[1], "--agent-child") == 0)
		{
			return pt_agent_child_main(argc, argv);
		}
		if (strcmp(argv[1], "--agent-tool-child") == 0)
		{
			return pt_agent_tool_child_main(argc, argv);
		}
		if (strcmp(argv[1], "--agent-session-child") == 0)
		{
			return pt_agent_session_child_main(argc, argv);
		}
		if (strcmp(argv[1], "--agent-log-child") == 0)
		{
			return pt_agent_log_child_main(argc, argv);
		}
		if (strcmp(argv[1], "--services-clipboard-child") == 0)
		{
			return pt_services_clipboard_child_main(argc, argv);
		}
	}
	static const dd_test_suite* const suites[] = {
		&pt_loop_suite,    &pt_post_suite,     &pt_data_suite,        &pt_window_suite,        &pt_ui_suite,
		&pt_present_suite, &pt_services_suite, &pt_audio_suite,       &pt_image_suite,         &pt_agent_suite,
		&pt_guard_suite,   &pt_backend_suite,  &pt_backend_gpu_suite, &pt_backend_image_suite, &pt_backend_access_suite,
	};
	return sys_test_temp_main(argc, argv, suites, sizeof suites / sizeof suites[0], "libdesktop-platform");
}
