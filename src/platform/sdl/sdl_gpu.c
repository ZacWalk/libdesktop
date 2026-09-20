// This file is part of libdesktop, a platform layer for desktop applications
// Copyright 2026  Zac Walker
//
// This Source Code Form is subject to the terms of the Mozilla Public
// License, v. 2.0. If a copy of the MPL was not distributed with this
// file, You can obtain one at https://mozilla.org/MPL/2.0/.

// Purpose: presenting through SDL_GPU - Vulkan on Linux, Metal on macOS. The CPU rasteriser draws a frame's damage into
// a canvas the window keeps from frame to frame, only what changed is uploaded to a texture the window keeps, and the
// texture is blitted to the swapchain: no shader is compiled here, SDL's blit has its own. One device serves every
// window, made the first time a window may use it; a device that is software - llvmpipe, SwiftShader - is refused,
// since the rasteriser draws to the window's surface faster than a CPU pretending to be a GPU, and so is one that
// cannot sample BGRA8. The canvas and the texture grow, with slack, and are not made again for a frame that fits them;
// the transfer buffer is as large as the most damage uploaded at once. The swapchain is asked for an image without
// waiting: where none is free the frame waits for the next, so that windows do not wait for the display one after
// another. A call that fails hands the window to the CPU (sdl_present.c draws it there, whole, and offers it to the
// device again later), and a device that is lost ends the GPU path for the run. The loop's crash guard is kept as the Windows backend keeps it
// - armed before the device is made, cleared by the first frame it presents, released where the GPU is not used on
// purpose and failed where the device is lost, which the application is told once (PF_SYS_GRAPHICS_DEVICE_LOST) - and
// the application's log says what the graphics came up as, why the CPU draws instead, and that a device was lost. It is
// fenced: it calls the system.

#include "sdl_internal.h"

#include <stdio.h>
#include <string.h>

/* The window's side of the device: the canvas the rasteriser draws into, the texture it is uploaded to and the buffer
   it goes through. The canvas and texture are made for held, which the frame's size fits in their top left; the
   buffer for the most damage uploaded at once. */
struct sdl_gpu_window
{
	SDL_Window* window;
	bool claimed;
	SDL_GPUTexture* texture;
	SDL_GPUTransferBuffer* upload;
	uint32_t upload_bytes;
	uint8_t* canvas; /* held.width * 4 bytes a row */
	ld_size held;
	ld_size size;         /* the last frame's */
	ld_rect unsent;       /* what the canvas has that the texture has not: a frame with no image to show is not sent */
	uint32_t swap_misses; /* frames in a row the swapchain had no image free */
	/* What a test read back from the texture: kept until the next frame or the next read. */
	uint8_t* readback;
	size_t readback_bytes;
};

typedef struct gpu_state
{
	SDL_GPUDevice* device;
	bool probed;
	bool confirmed;      /* a frame has presented on the device: the crash guard's marker is clear */
	bool lost;           /* ended the GPU path for the run */
	bool allow_headless; /* a test lets a video driver with no screen use the device */
	bool allow_software; /* a test lets a software device draw */
	uint32_t attached;   /* the windows the device draws */
	char injected[96];   /* a test's: the error the next frame of any window fails with */
	char description[96];
} gpu_state;

static gpu_state gpu;

enum
{
	SWAP_MISS_LIMIT = 30 /* frames in a row offered again shortly while the swapchain has no image free */
};

/* ---- The device -------------------------------------------------------------------------------------------------- */

static bool contains_folded(const char* text, const char* needle)
{
	const size_t length = strlen(needle);
	for (; *text != 0; ++text)
	{
		size_t i = 0;
		for (; i < length; ++i)
		{
			char c = text[i];
			if (c == 0)
			{
				return false;
			}
			if (c >= 'A' && c <= 'Z')
			{
				c = (char)(c - 'A' + 'a');
			}
			if (c != needle[i])
			{
				break;
			}
		}
		if (i == length)
		{
			return true;
		}
	}
	return false;
}

/* A device that is the CPU under another name: the rasteriser draws the window's surface faster than it can present. */
static bool is_software_device(const char* name)
{
	return contains_folded(name, "llvmpipe") || contains_folded(name, "lavapipe") ||
	       contains_folded(name, "swiftshader") || contains_folded(name, "software");
}

static void describe(SDL_GPUDevice* device)
{
	const char* driver = SDL_GetGPUDeviceDriver(device);
	const char* adapter = SDL_GetStringProperty(SDL_GetGPUDeviceProperties(device), SDL_PROP_GPU_DEVICE_NAME_STRING,
	                                            "");
	const char* api = "GPU";
	if (driver != NULL && strcmp(driver, "vulkan") == 0)
	{
		api = "Vulkan";
	}
	else if (driver != NULL && strcmp(driver, "metal") == 0)
	{
		api = "Metal";
	}
	if (adapter[0] != 0)
	{
		(void)snprintf(gpu.description, sizeof gpu.description, "%s (%s)", api, adapter);
	}
	else
	{
		(void)snprintf(gpu.description, sizeof gpu.description, "%s", api);
	}
}

/* A line of the application's log, as the Windows backend writes its own: what the graphics came up as or why the CPU
   draws, and a device that is lost - where a report of slow drawing begins. */
static void note(const char* text)
{
	sdl_log("sdl_gpu", text);
}

/* The device is gone, or cannot be used: the CPU draws from now on, the log says so, the crash guard is failed, so that
   the next start is a recovery session on the CPU, and the application is told, once, to drop what it holds on the
   device (PF_SYS_GRAPHICS_DEVICE_LOST) - the loop holds the report until the present that found the loss has
   returned. */
static void device_lost(const char* why)
{
	if (gpu.lost)
	{
		return;
	}
	gpu.lost = true;
	char text[256];
	(void)snprintf(text, sizeof text, "GPU device lost (%.150s): the CPU rasteriser draws from now on",
	               why != NULL ? why : "");
	note(text);
	pf_core_gpu_fail();
	sdl_report_system(PF_SYS_GRAPHICS_DEVICE_LOST);
}

static void probe(void)
{
	gpu.probed = true;
	/* The marker is set before the device is made and stays until a frame has presented: a driver that crashes the
	   process in either is not met again at the next start. */
	pf_core_gpu_arm();
	note("GPU rendering enabled - creating an SDL_GPU device");
	SDL_GPUDevice* device = SDL_CreateGPUDevice((SDL_GPUShaderFormat)(SDL_GPU_SHADERFORMAT_SPIRV |
	                                                                  SDL_GPU_SHADERFORMAT_MSL),
	                                            false, NULL);
	char why[192];
	why[0] = 0;
	if (device == NULL)
	{
		(void)snprintf(why, sizeof why, "no device: %.150s", SDL_GetError());
	}
	else
	{
		const char* adapter = SDL_GetStringProperty(SDL_GetGPUDeviceProperties(device), SDL_PROP_GPU_DEVICE_NAME_STRING,
		                                            "");
		if (!gpu.allow_software && is_software_device(adapter))
		{
			(void)snprintf(why, sizeof why, "%.150s is software", adapter);
		}
		else if (!SDL_GPUTextureSupportsFormat(device, SDL_GPU_TEXTUREFORMAT_B8G8R8A8_UNORM, SDL_GPU_TEXTURETYPE_2D,
		                                       SDL_GPU_TEXTUREUSAGE_SAMPLER))
		{
			(void)snprintf(why, sizeof why, "%.150s cannot sample BGRA8", adapter);
		}
	}
	char text[320];
	if (why[0] != 0)
	{
		if (device != NULL)
		{
			SDL_DestroyGPUDevice(device);
		}
		/* The CPU is chosen, not forced: a crash later is not the GPU's to answer for. */
		(void)snprintf(text, sizeof text, "no hardware GPU device (%s): the CPU rasteriser draws", why);
		note(text);
		pf_core_gpu_release();
		return;
	}
	describe(device);
	gpu.device = device;
	(void)snprintf(text, sizeof text, "GPU rendering: %s", gpu.description);
	note(text);
}

bool sdl_gpu_usable(void)
{
	if (!sdl.video || !sdl.gpu_allowed || gpu.lost)
	{
		return false;
	}
	if (sdl.headless && !gpu.allow_headless)
	{
		return false;
	}
	if (!gpu.probed)
	{
		probe();
	}
	return gpu.device != NULL;
}

const char* sdl_gpu_description(void)
{
	return gpu.device != NULL && gpu.attached != 0 ? gpu.description : "";
}

void sdl_gpu_end(void)
{
	if (gpu.device != NULL)
	{
		SDL_DestroyGPUDevice(gpu.device);
	}
	/* The test's allowances are kept for the next run; what the run learned of the device is not. */
	const bool headless = gpu.allow_headless;
	const bool software = gpu.allow_software;
	memset(&gpu, 0, sizeof gpu);
	gpu.allow_headless = headless;
	gpu.allow_software = software;
}

/* ---- A window's resources ---------------------------------------------------------------------------------------- */

/* What a window's GPU path keeps comes from the run's allocator, zeroed, and goes back with the size it was asked
   for. */
static void* gpu_alloc(size_t size)
{
	const dd_allocator* alloc = pf_core_alloc();
	void* p = alloc != NULL ? dd_alloc(alloc, size) : NULL;
	if (p != NULL)
	{
		memset(p, 0, size);
	}
	return p;
}

static void gpu_free(void* p, size_t size)
{
	const dd_allocator* alloc = pf_core_alloc();
	if (p != NULL && alloc != NULL)
	{
		dd_free(alloc, p, size);
	}
}

static void release_resources(sdl_gpu_window* g)
{
	if (gpu.device != NULL)
	{
		if (g->texture != NULL)
		{
			SDL_ReleaseGPUTexture(gpu.device, g->texture);
		}
		if (g->upload != NULL)
		{
			SDL_ReleaseGPUTransferBuffer(gpu.device, g->upload);
		}
	}
	g->texture = NULL;
	g->upload = NULL;
	g->upload_bytes = 0;
	gpu_free(g->canvas, (size_t)g->held.width * (size_t)g->held.height * 4);
	g->canvas = NULL;
	memset(&g->held, 0, sizeof g->held);
	memset(&g->size, 0, sizeof g->size);
	memset(&g->unsent, 0, sizeof g->unsent);
}

/* A canvas and texture the frame fits, kept from frame to frame and made again only to grow, or to shrink where a
   quarter of them would do; *fresh where the frame's size changed, so that the whole frame is drawn again. */
static bool ensure_resources(sdl_gpu_window* g, ld_size size, bool* fresh)
{
	*fresh = false;
	const bool fits = g->texture != NULL && size.width <= g->held.width && size.height <= g->held.height &&
	                  (int64_t)size.width * size.height * 4 >= (int64_t)g->held.width * g->held.height;
	if (fits)
	{
		*fresh = g->size.width != size.width || g->size.height != size.height;
		g->size = size;
		return true;
	}
	ld_size want;
	want.width = sdl_grown_side(size.width, g->texture != NULL ? g->held.width : 0);
	want.height = sdl_grown_side(size.height, g->texture != NULL ? g->held.height : 0);
	if ((int64_t)want.width * want.height > (int64_t)size.width * size.height * 4)
	{
		want = size;
	}
	release_resources(g);
	size_t bytes = 0;
	if (!dd_mul_size((size_t)want.width, (size_t)want.height, &bytes) || !dd_mul_size(bytes, 4, &bytes))
	{
		return false;
	}
	g->canvas = (uint8_t*)gpu_alloc(bytes);
	if (g->canvas == NULL)
	{
		return false;
	}
	/* What the canvas was made for is known from here, so that a failure below gives back what was taken. */
	g->held = want;
	SDL_GPUTextureCreateInfo texture;
	memset(&texture, 0, sizeof texture);
	texture.type = SDL_GPU_TEXTURETYPE_2D;
	texture.format = SDL_GPU_TEXTUREFORMAT_B8G8R8A8_UNORM;
	texture.usage = SDL_GPU_TEXTUREUSAGE_SAMPLER;
	texture.width = (Uint32)want.width;
	texture.height = (Uint32)want.height;
	texture.layer_count_or_depth = 1;
	texture.num_levels = 1;
	texture.sample_count = SDL_GPU_SAMPLECOUNT_1;
	g->texture = SDL_CreateGPUTexture(gpu.device, &texture);
	if (g->texture == NULL)
	{
		release_resources(g);
		return false;
	}
	g->size = size;
	*fresh = true;
	return true;
}

/* A transfer buffer of at least bytes: it grows by half again, and is kept. */
static bool ensure_upload(sdl_gpu_window* g, size_t bytes)
{
	if (g->upload != NULL && bytes <= g->upload_bytes)
	{
		return true;
	}
	size_t want = (size_t)g->upload_bytes + g->upload_bytes / 2;
	if (want < bytes)
	{
		want = bytes;
	}
	uint32_t size = 0;
	if (!dd_size_to_u32(want, &size))
	{
		return false;
	}
	if (g->upload != NULL)
	{
		SDL_ReleaseGPUTransferBuffer(gpu.device, g->upload);
		g->upload = NULL;
		g->upload_bytes = 0;
	}
	SDL_GPUTransferBufferCreateInfo transfer;
	memset(&transfer, 0, sizeof transfer);
	transfer.usage = SDL_GPU_TRANSFERBUFFERUSAGE_UPLOAD;
	transfer.size = size;
	g->upload = SDL_CreateGPUTransferBuffer(gpu.device, &transfer);
	if (g->upload == NULL)
	{
		return false;
	}
	g->upload_bytes = size;
	return true;
}

bool sdl_gpu_attach(pf_native* n)
{
	if (!sdl_gpu_usable() || n->handle == NULL)
	{
		return false;
	}
	sdl_gpu_window* g = (sdl_gpu_window*)gpu_alloc(sizeof *g);
	if (g == NULL)
	{
		return false;
	}
	/* The first frames of a window are the device's too: the marker is set again where a window before this one had
	   cleared it by a swapchain that could not be made. */
	if (!gpu.confirmed)
	{
		pf_core_gpu_arm();
	}
	if (!SDL_ClaimWindowForGPUDevice(gpu.device, n->handle))
	{
		char text[256];
		(void)snprintf(text, sizeof text, "a window's swapchain cannot be made, the CPU rasteriser draws it: %.150s",
		               SDL_GetError());
		note(text);
		gpu_free(g, sizeof *g);
		/* Nothing faulted: a choice made on purpose is not the GPU's to answer for at the next start. */
		if (gpu.attached == 0)
		{
			pf_core_gpu_release();
		}
		return false;
	}
	g->window = n->handle;
	g->claimed = true;
	/* A window SDL has hidden has no swapchain texture: the windows of a driver with no screen are never shown by
	   anyone else. */
	if (sdl.headless)
	{
		(void)SDL_ShowWindow(n->handle);
	}
	/* A window the desktop never shows is not paced by the display, as Windows' offscreen windows are not. */
	SDL_GPUPresentMode mode = SDL_GPU_PRESENTMODE_VSYNC;
	if ((n->offscreen || sdl.headless) &&
	    SDL_WindowSupportsGPUPresentMode(gpu.device, n->handle, SDL_GPU_PRESENTMODE_IMMEDIATE))
	{
		mode = SDL_GPU_PRESENTMODE_IMMEDIATE;
	}
	(void)SDL_SetGPUSwapchainParameters(gpu.device, n->handle, SDL_GPU_SWAPCHAINCOMPOSITION_SDR, mode);
	n->gpu = g;
	++gpu.attached;
	return true;
}

void sdl_gpu_detach(pf_native* n)
{
	sdl_gpu_window* g = n->gpu;
	if (g == NULL)
	{
		return;
	}
	release_resources(g);
	gpu_free(g->readback, g->readback_bytes);
	if (g->claimed && gpu.device != NULL && g->window != NULL)
	{
		SDL_ReleaseWindowFromGPUDevice(gpu.device, g->window);
	}
	gpu_free(g, sizeof *g);
	n->gpu = NULL;
	n->gpu_ready = false;
	if (gpu.attached != 0)
	{
		--gpu.attached;
	}
}

/* ---- A frame ----------------------------------------------------------------------------------------------------- */

static ld_rect whole_of(ld_size size)
{
	ld_rect r;
	r.left = 0;
	r.top = 0;
	r.right = size.width;
	r.bottom = size.height;
	return r;
}

/* The damage's rows of the canvas into the transfer buffer, tightly packed, and into the texture by a copy pass of the
   frame's command buffer. False where the buffer could not be made or mapped. */
static bool upload(sdl_gpu_window* g, SDL_GPUCommandBuffer* command, ld_rect damage)
{
	const uint32_t width = (uint32_t)(damage.right - damage.left);
	const uint32_t height = (uint32_t)(damage.bottom - damage.top);
	const size_t row_bytes = (size_t)width * 4;
	if (!ensure_upload(g, row_bytes * height))
	{
		return false;
	}
	uint8_t* mapped = (uint8_t*)SDL_MapGPUTransferBuffer(gpu.device, g->upload, true);
	if (mapped == NULL)
	{
		return false;
	}
	const size_t stride = (size_t)g->held.width * 4;
	for (uint32_t y = 0; y < height; ++y)
	{
		memcpy(mapped + (size_t)y * row_bytes, g->canvas + ((size_t)damage.top + y) * stride + (size_t)damage.left * 4,
		       row_bytes);
	}
	SDL_UnmapGPUTransferBuffer(gpu.device, g->upload);
	SDL_GPUCopyPass* copy = SDL_BeginGPUCopyPass(command);
	if (copy == NULL)
	{
		return false;
	}
	SDL_GPUTextureTransferInfo from;
	memset(&from, 0, sizeof from);
	from.transfer_buffer = g->upload;
	from.pixels_per_row = width;
	from.rows_per_layer = height;
	SDL_GPUTextureRegion to;
	memset(&to, 0, sizeof to);
	to.texture = g->texture;
	to.x = (Uint32)damage.left;
	to.y = (Uint32)damage.top;
	to.w = width;
	to.h = height;
	to.d = 1;
	SDL_UploadToGPUTexture(copy, &from, &to, false);
	SDL_EndGPUCopyPass(copy);
	return true;
}

/* A call of the frame failed: sdl_present.c draws the window on the CPU from the status, and the whole device goes
   where SDL says it is lost - its Vulkan names VK_ERROR_DEVICE_LOST in the error of the call that met it. */
static dd_status frame_failed(const char* call)
{
	const char* error = SDL_GetError();
	char text[320];
	if (contains_folded(error, "device_lost") || contains_folded(error, "device lost"))
	{
		(void)snprintf(text, sizeof text, "%s: %.200s", call, error);
		device_lost(text);
	}
	else
	{
		(void)snprintf(text, sizeof text, "%s failed, the CPU rasteriser draws the window: %.200s", call, error);
		note(text);
	}
	return DD_UNSUPPORTED;
}

dd_status sdl_gpu_present(pf_native* n, const pf_frame* frame, bool* presented)
{
	sdl_gpu_window* g = n->gpu;
	*presented = false;
	if (g == NULL || gpu.device == NULL || gpu.lost)
	{
		return DD_UNSUPPORTED;
	}
	SDL_ClearError();
	if (gpu.injected[0] != 0)
	{
		(void)SDL_SetError("%s", gpu.injected);
		gpu.injected[0] = 0;
		return frame_failed("the frame");
	}
	const ld_size extent = frame->size;
	bool fresh = false;
	if (!ensure_resources(g, extent, &fresh))
	{
		return frame_failed("making the window's texture");
	}

	/* What a new canvas lacks is all of it. */
	const ld_rect whole = whole_of(extent);
	const ld_rect damage = fresh ? whole : ld_rect_intersect(frame->damage, whole);
	if (ld_rect_is_empty(damage))
	{
		*presented = true;
		return DD_OK;
	}
	dd_image_slice canvas;
	memset(&canvas, 0, sizeof canvas);
	canvas.pixels = g->canvas;
	canvas.stride = (ptrdiff_t)g->held.width * 4;
	canvas.width = extent.width;
	canvas.height = extent.height;
	canvas.format = DD_PIXEL_BGRX8;
	dd_status status = pf_frame_raster(frame, canvas, damage);
	if (status != DD_OK)
	{
		return status;
	}
	g->unsent = ld_rect_intersect(ld_rect_union(g->unsent, damage), whole);

	SDL_GPUCommandBuffer* command = SDL_AcquireGPUCommandBuffer(gpu.device);
	if (command == NULL)
	{
		return frame_failed("SDL_AcquireGPUCommandBuffer");
	}
	/* The swapchain's image is asked for without waiting for the display: where none is free yet the frame is offered
	   again shortly, its damage still owed, so that one window's wait for the display is not every window's. A
	   swapchain that stays full - a compositor that never takes the window's frames - is left to the loop's slower
	   poll. */
	SDL_GPUTexture* swapchain = NULL;
	Uint32 swap_width = 0;
	Uint32 swap_height = 0;
	if (!SDL_AcquireGPUSwapchainTexture(command, g->window, &swapchain, &swap_width, &swap_height))
	{
		/* The swapchain is gone, or the device with it: the window cannot go on with the device. */
		const dd_status failed = frame_failed("SDL_AcquireGPUSwapchainTexture");
		(void)SDL_CancelGPUCommandBuffer(command);
		return failed;
	}
	if (swapchain == NULL)
	{
		(void)SDL_CancelGPUCommandBuffer(command);
		++g->swap_misses;
		return g->swap_misses <= SWAP_MISS_LIMIT ? DD_TIMEOUT : DD_OK;
	}
	g->swap_misses = 0;
	if (!upload(g, command, g->unsent))
	{
		/* A command buffer that holds a swapchain image is submitted, not cancelled. */
		const dd_status failed = frame_failed("the upload to the window's texture");
		(void)SDL_SubmitGPUCommandBuffer(command);
		return failed;
	}
	memset(&g->unsent, 0, sizeof g->unsent);
	bool shown = false;
	if (swap_width != 0 && swap_height != 0)
	{
		/* The frame's pixels where they overlap the swapchain's, one for one, and the rest cleared: the window is the
		   size of the frame but for the moment of a resize, when what is shown is the last frame, clipped. */
		const Uint32 shown_width = swap_width < (Uint32)extent.width ? swap_width : (Uint32)extent.width;
		const Uint32 shown_height = swap_height < (Uint32)extent.height ? swap_height : (Uint32)extent.height;
		SDL_GPUBlitInfo blit;
		memset(&blit, 0, sizeof blit);
		blit.source.texture = g->texture;
		blit.source.w = shown_width;
		blit.source.h = shown_height;
		blit.destination.texture = swapchain;
		blit.destination.w = shown_width;
		blit.destination.h = shown_height;
		blit.filter = SDL_GPU_FILTER_NEAREST;
		const bool covers = shown_width == swap_width && shown_height == swap_height;
		blit.load_op = covers ? SDL_GPU_LOADOP_DONT_CARE : SDL_GPU_LOADOP_CLEAR;
		blit.clear_color.a = 1.0f;
		blit.flip_mode = SDL_FLIP_NONE;
		SDL_BlitGPUTexture(command, &blit);
		shown = true;
	}
	if (!SDL_SubmitGPUCommandBuffer(command))
	{
		return frame_failed("SDL_SubmitGPUCommandBuffer");
	}
	*presented = shown;
	/* A frame has gone through the device: the first of them clears the crash guard's marker. */
	if (shown && !gpu.confirmed)
	{
		gpu.confirmed = true;
		pf_core_gpu_confirm();
	}
	return DD_OK;
}

/* ---- Test seams -------------------------------------------------------------------------------------------------- */

void sdl_test_gpu_allow(bool headless, bool software)
{
	gpu.allow_headless = headless;
	gpu.allow_software = software;
}

/* The texture's pixels, downloaded after the frame's work is done: the whole of it, as the window's GPU copy holds
   it. */
bool sdl_test_gpu_read(pf_native* n, dd_image_view* out)
{
	sdl_gpu_window* g = n != NULL ? n->gpu : NULL;
	if (g == NULL || g->texture == NULL || gpu.device == NULL || gpu.lost)
	{
		return false;
	}
	const size_t bytes = (size_t)g->size.width * (size_t)g->size.height * 4;
	SDL_GPUTransferBufferCreateInfo info;
	memset(&info, 0, sizeof info);
	info.usage = SDL_GPU_TRANSFERBUFFERUSAGE_DOWNLOAD;
	info.size = (Uint32)bytes;
	SDL_GPUTransferBuffer* download = SDL_CreateGPUTransferBuffer(gpu.device, &info);
	if (download == NULL)
	{
		return false;
	}
	bool read = false;
	SDL_GPUCommandBuffer* command = SDL_AcquireGPUCommandBuffer(gpu.device);
	SDL_GPUCopyPass* copy = command != NULL ? SDL_BeginGPUCopyPass(command) : NULL;
	if (copy != NULL)
	{
		SDL_GPUTextureRegion from;
		memset(&from, 0, sizeof from);
		from.texture = g->texture;
		from.w = (Uint32)g->size.width;
		from.h = (Uint32)g->size.height;
		from.d = 1;
		SDL_GPUTextureTransferInfo to;
		memset(&to, 0, sizeof to);
		to.transfer_buffer = download;
		to.pixels_per_row = (Uint32)g->size.width;
		to.rows_per_layer = (Uint32)g->size.height;
		SDL_DownloadFromGPUTexture(copy, &from, &to);
		SDL_EndGPUCopyPass(copy);
		SDL_GPUFence* fence = SDL_SubmitGPUCommandBufferAndAcquireFence(command);
		command = NULL;
		if (fence != NULL)
		{
			(void)SDL_WaitForGPUFences(gpu.device, true, &fence, 1);
			SDL_ReleaseGPUFence(gpu.device, fence);
			const uint8_t* mapped = (const uint8_t*)SDL_MapGPUTransferBuffer(gpu.device, download, false);
			if (mapped != NULL)
			{
				if (g->readback_bytes != bytes)
				{
					gpu_free(g->readback, g->readback_bytes);
					g->readback = (uint8_t*)gpu_alloc(bytes);
					g->readback_bytes = g->readback != NULL ? bytes : 0;
				}
				if (g->readback != NULL)
				{
					memcpy(g->readback, mapped, bytes);
					read = true;
				}
				SDL_UnmapGPUTransferBuffer(gpu.device, download);
			}
		}
	}
	if (command != NULL)
	{
		(void)SDL_CancelGPUCommandBuffer(command);
	}
	SDL_ReleaseGPUTransferBuffer(gpu.device, download);
	if (!read)
	{
		return false;
	}
	memset(out, 0, sizeof *out);
	out->pixels = g->readback;
	out->stride = (ptrdiff_t)g->size.width * 4;
	out->width = g->size.width;
	out->height = g->size.height;
	out->format = DD_PIXEL_BGRA8;
	return true;
}

/* The device is treated as lost, as the first call that answers a lost device does: every window goes on drawn by the
   CPU. */
void sdl_test_gpu_lose(void)
{
	device_lost("lost by a test");
}

/* The next frame of any window fails with this error, as a call of the device failed with it: how a failure is told - a
   device lost, which ends the GPU path for the run, from a window's own - is tested without a device that breaks. */
void sdl_test_gpu_fail_next(const char* error)
{
	(void)snprintf(gpu.injected, sizeof gpu.injected, "%s", error);
}
