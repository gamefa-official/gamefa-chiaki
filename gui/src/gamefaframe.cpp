// SPDX-License-Identifier: LicenseRef-AGPL-3.0-only-OpenSSL

#include "gamefaframe.h"

#include <windows.h>
#include <atomic>
#include <cstdint>
#include <cstring>

extern "C" {
#include <libavutil/frame.h>
#include <libavutil/hwcontext.h>
#include <libavutil/pixdesc.h>
}

// The memory's head (little endian 32-bit words), then the picture as NV12: w*h of luma, w*(h/2) of chroma.
// The app writes want_ms and asked (GetTickCount, while it reads); this window the rest. seq is odd while a picture
// is being written.
struct Head
{
	uint32_t magic; // "GFF1"
	uint32_t pid;
	std::atomic<uint32_t> want_ms;
	std::atomic<uint32_t> asked;
	std::atomic<uint32_t> seq;
	uint32_t w;
	uint32_t h;
	uint32_t mode;
	uint32_t colour; // bit 0: full range, bit 1: BT.601, bit 2: BT.2020, bit 3: HDR
	std::atomic<uint32_t> cant; // this picture can't be given (its format): the app reads the window instead
	uint32_t spare[6];
};
static_assert(sizeof(Head) == 64, "the app reads it at these places");

static const uint32_t MAGIC = 0x31464647;
static const size_t ROOM = 3840u * 2160u * 3u / 2u;
static Head *head = nullptr;

void gamefa_frame_open()
{
	if(head)
		return;
	const uint64_t size = sizeof(Head) + ROOM;
	HANDLE map = CreateFileMappingW(INVALID_HANDLE_VALUE, nullptr, PAGE_READWRITE, (DWORD)(size >> 32), (DWORD)size, L"Local\\GamefaRemoteFrame");
	if(!map)
		return;
	Head *p = static_cast<Head *>(MapViewOfFile(map, FILE_MAP_ALL_ACCESS, 0, 0, size));
	if(!p)
	{
		CloseHandle(map);
		return;
	}
	p->seq.store((p->seq.load() + 2) & ~1u);
	p->w = p->h = 0;
	p->cant.store(0);
	p->pid = GetCurrentProcessId();
	p->magic = MAGIC;
	head = p;
	// (kept open until this program ends)
}

static void plane8(uint8_t *to, const uint8_t *from, int stride, int bytes, int rows)
{
	for(int y = 0; y < rows; y++)
		memcpy(to + (size_t)y * bytes, from + (ptrdiff_t)y * stride, bytes);
}

// 16-bit samples: down to 8 bits
static void plane16(uint8_t *to, const uint8_t *from, int stride, int n, int rows, int shift)
{
	for(int y = 0; y < rows; y++)
	{
		const uint16_t *s = reinterpret_cast<const uint16_t *>(from + (ptrdiff_t)y * stride);
		uint8_t *d = to + (size_t)y * n;
		for(int x = 0; x < n; x++)
			d[x] = (uint8_t)(s[x] >> shift);
	}
}

void gamefa_frame_share(const AVFrame *frame, int mode)
{
	static DWORD last = 0;
	if(!head || !frame)
		return;
	const DWORD now = GetTickCount();
	// (a little early rather than a whole frame late)
	if(now - head->asked.load() > 2000 || now - last + 8 < head->want_ms.load())
		return;
	last = now;

	AVFrame *copy = nullptr;
	const AVFrame *f = frame;
	if(frame->hw_frames_ctx)
	{
		copy = av_frame_alloc();
		if(!copy || av_hwframe_transfer_data(copy, frame, 0) < 0)
		{
			av_frame_free(&copy);
			head->cant.store(1);
			return;
		}
		f = copy;
	}
	const int w = frame->width & ~1, h = frame->height & ~1;
	const AVPixelFormat fmt = static_cast<AVPixelFormat>(f->format);
	const bool known = fmt == AV_PIX_FMT_NV12 || fmt == AV_PIX_FMT_P010LE || fmt == AV_PIX_FMT_YUV420P || fmt == AV_PIX_FMT_YUVJ420P || fmt == AV_PIX_FMT_YUV420P10LE;
	const bool hdr = frame->color_trc == AVCOL_TRC_SMPTE2084 || frame->color_trc == AVCOL_TRC_ARIB_STD_B67;
	if(!known || hdr || mode > 2 || w < 64 || h < 64 || (size_t)w * h * 3 / 2 > ROOM)
	{
		head->cant.store(1);
		av_frame_free(&copy);
		return;
	}
	uint8_t *y = reinterpret_cast<uint8_t *>(head) + sizeof(Head);
	uint8_t *uv = y + (size_t)w * h;
	head->seq.fetch_add(1);
	switch(fmt)
	{
		case AV_PIX_FMT_NV12:
			plane8(y, f->data[0], f->linesize[0], w, h);
			plane8(uv, f->data[1], f->linesize[1], w, h / 2);
			break;
		case AV_PIX_FMT_P010LE:
			plane16(y, f->data[0], f->linesize[0], w, h, 8);
			plane16(uv, f->data[1], f->linesize[1], w, h / 2, 8);
			break;
		default:
		{
			const bool ten = fmt == AV_PIX_FMT_YUV420P10LE;
			if(ten)
				plane16(y, f->data[0], f->linesize[0], w, h, 2);
			else
				plane8(y, f->data[0], f->linesize[0], w, h);
			for(int r = 0; r < h / 2; r++)
			{
				const uint8_t *u = f->data[1] + (ptrdiff_t)r * f->linesize[1];
				const uint8_t *v = f->data[2] + (ptrdiff_t)r * f->linesize[2];
				uint8_t *d = uv + (size_t)r * w;
				for(int x = 0; x < w / 2; x++)
				{
					d[2 * x] = ten ? (uint8_t)(reinterpret_cast<const uint16_t *>(u)[x] >> 2) : u[x];
					d[2 * x + 1] = ten ? (uint8_t)(reinterpret_cast<const uint16_t *>(v)[x] >> 2) : v[x];
				}
			}
		}
	}
	head->w = w;
	head->h = h;
	head->mode = mode;
	head->colour = (frame->color_range == AVCOL_RANGE_JPEG || fmt == AV_PIX_FMT_YUVJ420P ? 1 : 0)
		| (frame->colorspace == AVCOL_SPC_SMPTE170M || frame->colorspace == AVCOL_SPC_BT470BG ? 2 : 0)
		| (frame->colorspace == AVCOL_SPC_BT2020_NCL ? 4 : 0);
	head->cant.store(0);
	head->seq.fetch_add(1);
	av_frame_free(&copy);
}
