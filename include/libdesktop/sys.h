// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: the umbrella of sys, libdesktop's layer over the operating system without windows: files and folders,
// mapping, threads, locks, the pool and strands, time, processes and their streams, the environment, the CPU,
// settings, drives, locale, single instance, launching, the Trash, shell metadata and thumbnails, crash capture,
// encodings, resources, the log, and the heap an application may pass as its allocator. It stands on base and dd.h,
// and on what the operating system provides. See docs/sys.md.

#ifndef LIBDESKTOP_SYS_H
#define LIBDESKTOP_SYS_H

#include "libdesktop/base.h"
#include "libdesktop/sys/app.h"
#include "libdesktop/sys/atomic.h"
#include "libdesktop/sys/console.h"
#include "libdesktop/sys/cpu.h"
#include "libdesktop/sys/crash.h"
#include "libdesktop/sys/encoding.h"
#include "libdesktop/sys/file.h"
#include "libdesktop/sys/heap.h"
#include "libdesktop/sys/info.h"
#include "libdesktop/sys/instance.h"
#include "libdesktop/sys/known.h"
#include "libdesktop/sys/launch.h"
#include "libdesktop/sys/listing.h"
#include "libdesktop/sys/locale.h"
#include "libdesktop/sys/log.h"
#include "libdesktop/sys/loop.h"
#include "libdesktop/sys/mapping.h"
#include "libdesktop/sys/memory.h"
#include "libdesktop/sys/path.h"
#include "libdesktop/sys/pool.h"
#include "libdesktop/sys/process.h"
#include "libdesktop/sys/program.h"
#include "libdesktop/sys/resources.h"
#include "libdesktop/sys/settings.h"
#include "libdesktop/sys/shell.h"
#include "libdesktop/sys/sync.h"
#include "libdesktop/sys/system.h"
#include "libdesktop/sys/tasks.h"
#include "libdesktop/sys/thread.h"
#include "libdesktop/sys/thumbnail.h"
#include "libdesktop/sys/time.h"
#include "libdesktop/sys/transfer.h"
#include "libdesktop/sys/trash.h"
#include "libdesktop/sys/volume.h"
#include "libdesktop/sys/watch.h"

#endif
