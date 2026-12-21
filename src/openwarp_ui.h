// OpenWarp UI, Telemetry, Independent Frame Generation Controller & Unified HUD Card
// Copyright (c) 2026 Davi Emerick Colli (MIT License)
// Built atop chasmlol/reflex2-framewarp-reshade (MIT License)
#pragma once

namespace ow
{

static constexpr int HISTORY_COUNT = 180;
static constexpr UINT HUD_CARD_W = 316;
static constexpr UINT HUD_CARD_H_GRAPH = 158;
static constexpr UINT HUD_CARD_H_COMPACT = 86;

// Persistent user settings (stored under [OpenWarp] in ReShade.ini)
static std::atomic<bool> g_show_hud{true};
static std::atomic<bool> g_show_graph{true};
static std::atomic<int>  g_hud_pos_x{16};
static std::atomic<int>  g_hud_pos_y{16};
static std::atomic<bool> g_snap_hud_top_left{false};
static std::atomic<bool> g_hud_label_dirty{true};

// Independent Frame Generation (2x / 3x / 4x) — works with Reflex 2 ON or OFF
static std::atomic<bool> g_mfg_enabled{false};
static std::atomic<int>  g_mfg_mult{2}; // 2 = 2x, 3 = 3x, 4 = 4x

// Streamline DLSS-FG HUD-less Unlocker for RTX 20/30 (ON by default so Cyberpunk unlocks HUD-free scene tagging!)
static std::atomic<bool> g_rtx_unlock_hudless{true};
static std::atomic<bool> g_native_dlssg_supported{false};
static std::atomic<bool> g_virtual_dlssg_active{false};
static std::atomic<bool> g_virtual_dlssg_loaded{true};
static std::atomic<bool> g_gun_editing{false};

// Rolling frametime telemetry (thread-safe via lightweight mutex)
struct TelemetryRing
{
	std::mutex lock;
	float samples_ms[HISTORY_COUNT] = {};
	int cursor = 0;
	bool init = false;
	uint64_t last_frame_us = 0;
	uint64_t last_stats_us = 0;
	float current_ms = 16.67f;
	float avg_ms = 16.67f;
	float p99_ms = 16.67f;
	float min_ms = 16.67f;
	float graph_ceil_ms = 33.33f;
};
static TelemetryRing g_telem;

// Async Overlay Turn-Latency estimator (counts each raw mouse report once)
struct OverlayLatencyState
{
	std::mutex lock;
	pc_latency::Window window;
	uint64_t last_sample_us = 0;
	uint32_t latest_us = 0;
	uint64_t latest_stamp_us = 0;
};
static OverlayLatencyState g_over_lat;

inline void reset_overlay_latency(uint64_t newest_report, uint64_t now)
{
	std::lock_guard<std::mutex> hold(g_over_lat.lock);
	g_over_lat.window = {};
	g_over_lat.window.consumed = newest_report;
	g_over_lat.last_sample_us = now;
	g_over_lat.latest_us = 0;
	g_over_lat.latest_stamp_us = 0;
}

template <class MotionFn>
inline void observe_overlay_latency(uint64_t used_report, uint64_t done_us, MotionFn &&motion)
{
	std::lock_guard<std::mutex> hold(g_over_lat.lock);
	if (used_report != 0)
		g_over_lat.window.add(used_report, done_us, motion);
	if (done_us - g_over_lat.last_sample_us >= 400000)
	{
		g_over_lat.last_sample_us = done_us;
		const uint32_t us = g_over_lat.window.take(done_us);
		if (us != 0)
		{
			g_over_lat.latest_us = us;
			g_over_lat.latest_stamp_us = done_us;
		}
	}
}

inline pc_latency::Reading effective_latency(uint64_t now, pc_latency::Reading base_reading, bool overlay_active)
{
	if (!overlay_active)
		return base_reading;
	std::lock_guard<std::mutex> hold(g_over_lat.lock);
	if (g_over_lat.latest_stamp_us != 0 && now - g_over_lat.latest_stamp_us < 1500000 && g_over_lat.latest_us != 0)
		return {g_over_lat.latest_us, true};
	return {};
}

inline void record_presented_frame(uint64_t now)
{
	std::lock_guard<std::mutex> hold(g_telem.lock);
	if (!g_telem.init)
	{
		for (float &v : g_telem.samples_ms)
			v = 16.67f;
		g_telem.last_frame_us = now;
		g_telem.last_stats_us = now;
		g_telem.init = true;
		return;
	}
	if (now <= g_telem.last_frame_us)
		return;
	const float dt_ms = std::clamp(static_cast<float>(now - g_telem.last_frame_us) / 1000.0f, 0.5f, 200.0f);
	g_telem.last_frame_us = now;
	g_telem.current_ms = dt_ms;
	g_telem.samples_ms[g_telem.cursor] = dt_ms;
	g_telem.cursor = (g_telem.cursor + 1) % HISTORY_COUNT;

	if (now - g_telem.last_stats_us >= 200000)
	{
		g_telem.last_stats_us = now;
		float sorted[HISTORY_COUNT];
		float sum = 0.0f;
		for (int i = 0; i < HISTORY_COUNT; ++i)
		{
			sorted[i] = g_telem.samples_ms[i];
			sum += sorted[i];
		}
		std::sort(sorted, sorted + HISTORY_COUNT);
		g_telem.avg_ms = sum / static_cast<float>(HISTORY_COUNT);
		g_telem.min_ms = sorted[2];
		g_telem.p99_ms = sorted[HISTORY_COUNT - 3];

		float target_ceil = 22.0f;
		if (g_telem.p99_ms > 42.0f)
			target_ceil = 80.0f;
		else if (g_telem.p99_ms > 28.0f)
			target_ceil = 50.0f;
		else if (g_telem.p99_ms > 18.0f)
			target_ceil = 33.33f;
		else
			target_ceil = 22.0f;
		g_telem.graph_ceil_ms = g_telem.graph_ceil_ms * 0.75f + target_ceil * 0.25f;
	}
}

struct TelemetrySnapshot
{
	float samples_ms[HISTORY_COUNT];
	int cursor;
	float avg_ms;
	float p99_ms;
	float min_ms;
	float graph_ceil_ms;
};

inline TelemetrySnapshot snapshot_telemetry()
{
	std::lock_guard<std::mutex> hold(g_telem.lock);
	TelemetrySnapshot out{};
	memcpy(out.samples_ms, g_telem.samples_ms, sizeof(out.samples_ms));
	out.cursor = g_telem.cursor;
	out.avg_ms = g_telem.avg_ms;
	out.p99_ms = g_telem.p99_ms;
	out.min_ms = g_telem.min_ms;
	out.graph_ceil_ms = std::clamp(g_telem.graph_ceil_ms, 16.67f, 100.0f);
	return out;
}

inline bool using_streamline_fg_backend(bool native_supported, uint32_t game_asked)
{
	// Use native Streamline FG automatically on RTX 40/50 (or dlssg-to-fsr3) when game FG is active;
	// on RTX 20/30 (where virtual unlock is used solely for HUD-less tagging), always use OpenWarp Async FG.
	return native_supported && !g_virtual_dlssg_active.load(std::memory_order_relaxed) && game_asked != 0;
}

inline void sync_mfg_targets(float base_fps, bool native_supported, uint32_t game_asked,
	std::atomic<int> &out_fg_test, std::atomic<int> &out_fg_mult, std::atomic<int> &out_extra_fps, int extra_most)
{
	if (!g_mfg_enabled.load(std::memory_order_relaxed))
	{
		out_fg_test.store(0, std::memory_order_relaxed);
		out_extra_fps.store(0, std::memory_order_relaxed);
		return;
	}

	const int mult = std::clamp(g_mfg_mult.load(std::memory_order_relaxed), 2, 4);
	if (using_streamline_fg_backend(native_supported, game_asked))
	{
		out_extra_fps.store(0, std::memory_order_relaxed);
		out_fg_mult.store(mult, std::memory_order_relaxed);
		out_fg_test.store(3, std::memory_order_relaxed);
		return;
	}

	// OpenWarp Async Multi-Frame Generation (2x / 3x / 4x on RTX 20 / 30 / 40 / 50 — works with Reflex 2 ON or OFF)
	out_fg_test.store(0, std::memory_order_relaxed);
	const float clamped_base = std::clamp(base_fps > 5.0f ? base_fps : 60.0f, 20.0f, 250.0f);
	const int target_fps = std::clamp(static_cast<int>(clamped_base * static_cast<float>(mult) + 0.5f), 45, extra_most);
	out_extra_fps.store(target_fps, std::memory_order_relaxed);
}

inline void save_config()
{
	reshade::set_config_value(nullptr, "OpenWarp", "ShowHud", g_show_hud.load());
	reshade::set_config_value(nullptr, "OpenWarp", "ShowGraph", g_show_graph.load());
	reshade::set_config_value(nullptr, "OpenWarp", "HudPosX", g_hud_pos_x.load());
	reshade::set_config_value(nullptr, "OpenWarp", "HudPosY", g_hud_pos_y.load());
	reshade::set_config_value(nullptr, "OpenWarp", "MfgEnabled", g_mfg_enabled.load());
	reshade::set_config_value(nullptr, "OpenWarp", "MfgMultiplier", g_mfg_mult.load());
	reshade::set_config_value(nullptr, "OpenWarp", "RtxUnlockHudless", g_rtx_unlock_hudless.load());
	g_hud_label_dirty.store(true, std::memory_order_relaxed);
}

inline void load_config()
{
	bool b = true;
	if (reshade::get_config_value(nullptr, "OpenWarp", "ShowHud", b))
		g_show_hud.store(b);
	if (reshade::get_config_value(nullptr, "OpenWarp", "ShowGraph", b))
		g_show_graph.store(b);
	int pos = 16;
	if (reshade::get_config_value(nullptr, "OpenWarp", "HudPosX", pos))
		g_hud_pos_x.store(std::clamp(pos, 0, 7680));
	if (reshade::get_config_value(nullptr, "OpenWarp", "HudPosY", pos))
		g_hud_pos_y.store(std::clamp(pos, 0, 4320));
	b = false;
	if (reshade::get_config_value(nullptr, "OpenWarp", "MfgEnabled", b))
		g_mfg_enabled.store(b);
	int v = 2;
	if (reshade::get_config_value(nullptr, "OpenWarp", "MfgMultiplier", v))
		g_mfg_mult.store(std::clamp(v, 2, 4));
	b = true;
	if (reshade::get_config_value(nullptr, "OpenWarp", "RtxUnlockHudless", b))
		g_rtx_unlock_hudless.store(b);
	else
		g_rtx_unlock_hudless.store(true);
}

// Immutable Segoe UI Semibold 16px ASCII glyph atlas for ReShade ImDrawList (matches GDI overlay HUD pixel-for-pixel)
struct HudGlyph
{
	int u0 = 0, v0 = 0, w = 0, h = 0;
	int bearing_x = 0;
	int advance = 0;
};

struct HudFontAtlas
{
	static constexpr UINT TEX_W = 512;
	static constexpr UINT TEX_H = 96;
	bool ready = false;
	int line_h = 18;
	std::vector<uint32_t> pixels;
	HudGlyph glyphs[96] = {}; // ASCII 32..127
};

static HudFontAtlas g_hud_font;
static std::once_flag g_hud_font_once;
static reshade::api::device *g_hud_font_device = nullptr;
static reshade::api::resource g_hud_font_tex = {};
static reshade::api::resource_view g_hud_font_srv = {};

inline void destroy_hud_font_device(reshade::api::device *device)
{
	if (device == g_hud_font_device)
	{
		g_hud_font_device = nullptr;
		g_hud_font_tex = {};
		g_hud_font_srv = {};
	}
}

inline bool ensure_hud_font(reshade::api::effect_runtime *runtime)
{
	std::call_once(g_hud_font_once, [] {
		const HDC dc = CreateCompatibleDC(nullptr);
		BITMAPINFO bmi = {};
		bmi.bmiHeader.biSize = sizeof(bmi.bmiHeader);
		bmi.bmiHeader.biWidth = static_cast<LONG>(HudFontAtlas::TEX_W);
		bmi.bmiHeader.biHeight = -static_cast<LONG>(HudFontAtlas::TEX_H);
		bmi.bmiHeader.biPlanes = 1;
		bmi.bmiHeader.biBitCount = 32;
		bmi.bmiHeader.biCompression = BI_RGB;
		void *mem = nullptr;
		const HBITMAP bmp = dc != nullptr ? CreateDIBSection(dc, &bmi, DIB_RGB_COLORS, &mem, nullptr, 0) : nullptr;
		const HFONT font = CreateFontW(-16, 0, 0, 0, FW_SEMIBOLD, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
			OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, ANTIALIASED_QUALITY, DEFAULT_PITCH | FF_SWISS, L"Segoe UI");
		if (bmp != nullptr && mem != nullptr && font != nullptr)
		{
			const HGDIOBJ old_bmp = SelectObject(dc, bmp);
			const HGDIOBJ old_font = SelectObject(dc, font);
			memset(mem, 0, HudFontAtlas::TEX_W * HudFontAtlas::TEX_H * 4);
			SetBkMode(dc, TRANSPARENT);
			SetTextColor(dc, RGB(255, 255, 255));

			TEXTMETRICW tm = {};
			GetTextMetricsW(dc, &tm);
			const int gh = std::max<int>(tm.tmHeight, 16);
			g_hud_font.line_h = gh;

			int pen_x = 2, pen_y = 2;
			for (int c = 32; c <= 126; ++c)
			{
				const wchar_t wc = static_cast<wchar_t>(c);
				ABC abc = {};
				SIZE sz = {};
				GetTextExtentPoint32W(dc, &wc, 1, &sz);
				const bool has_abc = GetCharABCWidthsW(dc, wc, wc, &abc) != FALSE;
				const int left_pad = has_abc ? std::max(0, -abc.abcA) + 1 : 1;
				const int right_pad = has_abc ? std::max(0, -abc.abcC) + 1 : 1;
				const int adv = has_abc ? (abc.abcA + static_cast<int>(abc.abcB) + abc.abcC) : static_cast<int>(sz.cx);
				const int cell_w = std::max<int>(has_abc ? static_cast<int>(abc.abcB) : static_cast<int>(sz.cx), 1) + left_pad + right_pad;

				if (pen_x + cell_w + 2 >= static_cast<int>(HudFontAtlas::TEX_W))
				{
					pen_x = 2;
					pen_y += gh + 3;
				}
				if (pen_y + gh >= static_cast<int>(HudFontAtlas::TEX_H))
					break;

				const int draw_x = pen_x + (has_abc ? -std::min(0, abc.abcA) + 1 : 1);
				TextOutW(dc, draw_x, pen_y, &wc, 1);

				HudGlyph &g = g_hud_font.glyphs[c - 32];
				g.u0 = pen_x;
				g.v0 = pen_y;
				g.w = cell_w;
				g.h = gh;
				g.bearing_x = has_abc ? (std::min(0, abc.abcA) - 1) : -1;
				g.advance = adv;
				pen_x += cell_w + 2;
			}
			GdiFlush();

			const uint32_t *src = static_cast<const uint32_t *>(mem);
			g_hud_font.pixels.resize(HudFontAtlas::TEX_W * HudFontAtlas::TEX_H);
			for (UINT i = 0; i < HudFontAtlas::TEX_W * HudFontAtlas::TEX_H; ++i)
			{
				const uint32_t p = src[i];
				const uint32_t r = (p >> 16) & 255u, gg = (p >> 8) & 255u, b = p & 255u;
				const uint32_t a = std::max({r, gg, b});
				g_hud_font.pixels[i] = 0x00FFFFFFu | (a << 24);
			}
			g_hud_font.ready = true;
			SelectObject(dc, old_font);
			SelectObject(dc, old_bmp);
		}
		if (font != nullptr)
			DeleteObject(font);
		if (bmp != nullptr)
			DeleteObject(bmp);
		if (dc != nullptr)
			DeleteDC(dc);
	});

	if (!g_hud_font.ready || runtime == nullptr)
		return false;

	reshade::api::device *const device = runtime->get_device();
	if (device != g_hud_font_device)
	{
		g_hud_font_device = device;
		g_hud_font_tex = {};
		g_hud_font_srv = {};
		reshade::api::subresource_data data = {};
		data.data = g_hud_font.pixels.data();
		data.row_pitch = HudFontAtlas::TEX_W * 4;
		data.slice_pitch = HudFontAtlas::TEX_W * HudFontAtlas::TEX_H * 4;
		if (!device->create_resource(
				reshade::api::resource_desc(HudFontAtlas::TEX_W, HudFontAtlas::TEX_H, 1, 1,
					reshade::api::format::r8g8b8a8_unorm, 1, reshade::api::memory_heap::default_,
					reshade::api::resource_usage::shader_resource),
				&data, reshade::api::resource_usage::shader_resource, &g_hud_font_tex) ||
			!device->create_resource_view(g_hud_font_tex, reshade::api::resource_usage::shader_resource,
				reshade::api::resource_view_desc(reshade::api::format::r8g8b8a8_unorm, 0, 1, 0, 1), &g_hud_font_srv))
		{
			g_hud_font_srv = {};
		}
	}
	return g_hud_font_srv.handle != 0;
}

inline float draw_hud_text(ImDrawList *dl, float x, float y, ImU32 color, const char *text)
{
	if (g_hud_font_srv.handle == 0 || text == nullptr)
		return x;
	const ImTextureRef tex(static_cast<ImTextureID>(g_hud_font_srv.handle));
	const float inv_w = 1.0f / static_cast<float>(HudFontAtlas::TEX_W);
	const float inv_h = 1.0f / static_cast<float>(HudFontAtlas::TEX_H);
	float pen_x = std::floor(x);
	const float pen_y = std::floor(y);
	for (const unsigned char *p = reinterpret_cast<const unsigned char *>(text); *p != 0; ++p)
	{
		const int c = (*p >= 32 && *p <= 126) ? static_cast<int>(*p) : 32;
		const HudGlyph &g = g_hud_font.glyphs[c - 32];
		if (c != 32 && g.w > 0 && g.h > 0)
		{
			const float x0 = pen_x + static_cast<float>(g.bearing_x);
			const float y0 = pen_y;
			dl->AddImage(tex, ImVec2(x0, y0), ImVec2(x0 + static_cast<float>(g.w), y0 + static_cast<float>(g.h)),
				ImVec2(static_cast<float>(g.u0) * inv_w, static_cast<float>(g.v0) * inv_h),
				ImVec2(static_cast<float>(g.u0 + g.w) * inv_w, static_cast<float>(g.v0 + g.h) * inv_h),
				color);
		}
		pen_x += static_cast<float>(g.advance);
	}
	return pen_x;
}

// Fast pixel HUD + Frametime Graph painter for the Async Frame Gen Overlay Swapchain
inline void paint_overlay_hud(uint32_t *label_map, UINT pitch_px, UINT max_h, bool ten_bit,
	UINT (&out_size)[2], bool warp_on, bool mfg_active, int mfg_mult, int base_fps, int shown_fps,
	pc_latency::Reading latency)
{
	if (label_map == nullptr)
		return;
	if (!g_show_hud.load(std::memory_order_relaxed))
	{
		out_size[0] = 0;
		out_size[1] = 0;
		return;
	}

	const bool with_graph = g_show_graph.load(std::memory_order_relaxed);
	const UINT card_w = HUD_CARD_W;
	const UINT card_h = with_graph ? HUD_CARD_H_GRAPH : HUD_CARD_H_COMPACT;
	if (card_w > pitch_px || card_h > max_h)
		return;

	static HDC dc = nullptr;
	static uint32_t *dib_bits = nullptr;
	static bool gdi_init = false;
	if (!gdi_init)
	{
		gdi_init = true;
		dc = CreateCompatibleDC(nullptr);
		BITMAPINFO bmi = {};
		bmi.bmiHeader.biSize = sizeof(bmi.bmiHeader);
		bmi.bmiHeader.biWidth = static_cast<LONG>(card_w);
		bmi.bmiHeader.biHeight = -static_cast<LONG>(HUD_CARD_H_GRAPH + 4);
		bmi.bmiHeader.biPlanes = 1;
		bmi.bmiHeader.biBitCount = 32;
		bmi.bmiHeader.biCompression = BI_RGB;
		void *mem = nullptr;
		if (dc != nullptr)
		{
			if (const HBITMAP bmp = CreateDIBSection(dc, &bmi, DIB_RGB_COLORS, &mem, nullptr, 0))
			{
				dib_bits = static_cast<uint32_t *>(mem);
				SelectObject(dc, bmp);
				if (const HFONT font = CreateFontW(-16, 0, 0, 0, FW_SEMIBOLD, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
						OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_SWISS, L"Segoe UI"))
					SelectObject(dc, font);
				SetBkMode(dc, TRANSPARENT);
			}
		}
	}
	if (dib_bits == nullptr)
		return;

	// 1. Dark slate card + 1px border + 2px top gold accent stripe (0x00RRGGBB)
	for (UINT y = 0; y < card_h; ++y)
	{
		uint32_t *row = dib_bits + y * card_w;
		const bool border = (y == 0 || y == card_h - 1);
		for (UINT x = 0; x < card_w; ++x)
		{
			const bool edge = border || x == 0 || x == card_w - 1;
			const bool top_accent = ((y == 1 || y == 2) && x > 0 && x < card_w - 1);
			row[x] = top_accent ? 0x00D8AF55u : (edge ? 0x003A465Au : 0x000D1118u);
		}
	}

	const TelemetrySnapshot snap = snapshot_telemetry();

	// 2. Crisp Segoe UI Semibold rows
	wchar_t line[96];
	SetTextColor(dc, RGB(235, 192, 92));
	int len = swprintf_s(line, L"OPENWARP");
	TextOutW(dc, 12, 8, line, len);

	SetTextColor(dc, warp_on ? RGB(52, 228, 122) : RGB(245, 155, 66));
	len = swprintf_s(line, warp_on ? L"REFLEX 2 ON" : L"REFLEX 2 OFF");
	SIZE r2_sz = {};
	GetTextExtentPoint32W(dc, line, len, &r2_sz);
	TextOutW(dc, 106, 8, line, len);

	SetTextColor(dc, mfg_active ? RGB(72, 220, 250) : RGB(140, 152, 173));
	if (mfg_active)
		len = swprintf_s(line, L"  |  FG %dx", mfg_mult);
	else
		len = swprintf_s(line, L"  |  FG OFF");
	TextOutW(dc, 106 + r2_sz.cx, 8, line, len);

	SetTextColor(dc, RGB(236, 240, 246));
	if (mfg_active)
		len = swprintf_s(line, L"Base: %d FPS  |  Out: %d FPS (%.1f ms)", base_fps, shown_fps, snap.avg_ms);
	else
		len = swprintf_s(line, L"%d FPS  |  Frame: %.1f ms  (1%%: %.1f ms)", shown_fps, snap.avg_ms, snap.p99_ms);
	TextOutW(dc, 12, 30, line, len);

	if (latency.us != 0)
	{
		SetTextColor(dc, warp_on ? RGB(92, 232, 165) : RGB(245, 185, 95));
		len = swprintf_s(line, L"Turn Latency: %.1f ms  |  1%% Low: %.1f ms", latency.us / 1000.0, snap.p99_ms);
	}
	else
	{
		SetTextColor(dc, RGB(165, 176, 194));
		len = swprintf_s(line, L"Turn Latency: -- (move mouse) | 1%%: %.1f ms", snap.p99_ms);
	}
	TextOutW(dc, 12, 52, line, len);
	GdiFlush();

	// 3. Clipped Frametime (ms) Graph
	if (with_graph)
	{
		const UINT gx0 = 12, gy0 = 80, gw = card_w - 24, gh = 66;
		for (UINT y = gy0; y < gy0 + gh; ++y)
		{
			uint32_t *row = dib_bits + y * card_w;
			for (UINT x = gx0; x < gx0 + gw; ++x)
			{
				const bool gedge = (y == gy0 || y == gy0 + gh - 1 || x == gx0 || x == gx0 + gw - 1);
				row[x] = gedge ? 0x002D3748u : 0x00070A0Fu;
			}
		}

		const float max_ms = snap.graph_ceil_ms;
		const auto y_for_ms = [&](float ms) -> int {
			const float norm = std::clamp(ms / max_ms, 0.0f, 1.0f);
			return static_cast<int>(gy0 + gh - 3) - static_cast<int>(norm * static_cast<float>(gh - 6) + 0.5f);
		};

		const int y120 = y_for_ms(8.33f);
		const int y60 = y_for_ms(16.67f);
		for (UINT x = gx0 + 2; x < gx0 + gw - 2; x += 3)
		{
			if (y120 > static_cast<int>(gy0 + 1) && y120 < static_cast<int>(gy0 + gh - 1))
				dib_bits[y120 * card_w + x] = 0x00184D30u;
			if (y60 > static_cast<int>(gy0 + 1) && y60 < static_cast<int>(gy0 + gh - 1))
				dib_bits[y60 * card_w + x] = 0x0052421Eu;
		}

		int prev_y = -1;
		for (UINT px = 0; px < gw - 4; ++px)
		{
			const int sample_i = static_cast<int>((px * (HISTORY_COUNT - 1)) / std::max<UINT>(gw - 5, 1));
			const float ms = snap.samples_ms[(snap.cursor + sample_i) % HISTORY_COUNT];
			const int cy = std::clamp(y_for_ms(ms), static_cast<int>(gy0 + 2), static_cast<int>(gy0 + gh - 3));
			const uint32_t col = (ms <= 11.0f) ? 0x002EE076u : (ms <= 20.0f ? 0x00EBBE4Bu : 0x00F04E4Eu);
			const uint32_t fill = (ms <= 11.0f) ? 0x000E2E1Du : (ms <= 20.0f ? 0x002B2412u : 0x002E1215u);

			const UINT x = gx0 + 2 + px;
			for (int fy = cy + 1; fy < static_cast<int>(gy0 + gh - 2); ++fy)
				dib_bits[fy * card_w + x] = fill;

			const int y_min = prev_y < 0 ? cy : std::min(prev_y, cy);
			const int y_max = prev_y < 0 ? cy : std::max(prev_y, cy);
			for (int ly = y_min; ly <= y_max; ++ly)
				dib_bits[ly * card_w + x] = col;
			prev_y = cy;
		}
	}

	// 4. Pack into DXGI upload buffer format (RGBA8 or RGB10A2)
	const auto pack = [ten_bit](uint32_t r, uint32_t g, uint32_t b) -> uint32_t {
		return ten_bit
			? ((r * 1023u / 255u) | ((g * 1023u / 255u) << 10) | ((b * 1023u / 255u) << 20) | 0xC0000000u)
			: (r | (g << 8) | (b << 16) | 0xFF000000u);
	};
	for (UINT y = 0; y < card_h; ++y)
	{
		const uint32_t *src = dib_bits + y * card_w;
		uint32_t *dst = label_map + y * pitch_px;
		for (UINT x = 0; x < card_w; ++x)
		{
			const uint32_t p = src[x];
			dst[x] = pack((p >> 16) & 255u, (p >> 8) & 255u, p & 255u);
		}
	}
	out_size[0] = card_w;
	out_size[1] = card_h;
}

// Unified Default In-Game HUD Card (100% identical visual design to paint_overlay_hud, movable in Home)
inline void draw_ingame_hud(reshade::api::effect_runtime *runtime, bool warp_on, bool warp_failed, bool mfg_active, int mfg_mult,
	float base_fps, float shown_fps, float zoom_deg, bool frozen, bool black_holes, pc_latency::Reading latency)
{
	if (!g_show_hud.load(std::memory_order_relaxed))
		return;

	const bool with_graph = g_show_graph.load(std::memory_order_relaxed);
	const float card_w = static_cast<float>(HUD_CARD_W);
	const float card_h = static_cast<float>(with_graph ? HUD_CARD_H_GRAPH : HUD_CARD_H_COMPACT);

	if (g_snap_hud_top_left.exchange(false))
	{
		g_hud_pos_x.store(16);
		g_hud_pos_y.store(16);
		save_config();
		ImGui::SetNextWindowPos(ImVec2(16.0f, 16.0f), ImGuiCond_Always);
	}
	else
	{
		ImGui::SetNextWindowPos(
			ImVec2(static_cast<float>(g_hud_pos_x.load()), static_cast<float>(g_hud_pos_y.load())),
			ImGuiCond_FirstUseEver);
	}
	ImGui::SetNextWindowSize(ImVec2(card_w, card_h), ImGuiCond_Always);

	ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 0.0f);
	ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0.0f);
	ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0.0f, 0.0f));
	ImGui::PushStyleColor(ImGuiCol_WindowBg, ImVec4(0.0f, 0.0f, 0.0f, 0.0f));

	const ImGuiWindowFlags flags = ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize |
		ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse |
		ImGuiWindowFlags_NoFocusOnAppearing | ImGuiWindowFlags_NoNav;

	if (ImGui::Begin("OpenWarp HUD##DefaultCard", nullptr, flags))
	{
		// Sync dragged window position so Async Frame Gen overlay draws at the exact same spot
		const ImVec2 win_pos = ImGui::GetWindowPos();
		const int nx = std::max(0, static_cast<int>(win_pos.x + 0.5f));
		const int ny = std::max(0, static_cast<int>(win_pos.y + 0.5f));
		if (nx != g_hud_pos_x.load(std::memory_order_relaxed) || ny != g_hud_pos_y.load(std::memory_order_relaxed))
		{
			g_hud_pos_x.store(nx, std::memory_order_relaxed);
			g_hud_pos_y.store(ny, std::memory_order_relaxed);
			if (ImGui::IsMouseReleased(0))
				save_config();
		}

		ImDrawList *dl = ImGui::GetWindowDrawList();
		const ImVec2 c0( std::floor(win_pos.x), std::floor(win_pos.y) );
		const ImVec2 c1( c0.x + card_w, c0.y + card_h );

		// 1. Exact #0D1118 dark slate card + 1px #3A465A border + 2px #D8AF55 top gold accent bar
		dl->AddRectFilled(c0, c1, IM_COL32(13, 17, 24, 255), 0.0f);
		dl->AddRect(c0, c1, IM_COL32(58, 70, 90, 255), 0.0f, 0, 1.0f);
		dl->AddRectFilled(ImVec2(c0.x + 1.0f, c0.y + 1.0f), ImVec2(c1.x - 1.0f, c0.y + 3.0f), IM_COL32(216, 175, 85, 255), 0.0f);

		const TelemetrySnapshot snap = snapshot_telemetry();
		const bool has_font = ensure_hud_font(runtime);

		const auto text_out = [&](float rx, float ry, ImU32 col, const char *str) -> float {
			if (has_font)
				return draw_hud_text(dl, c0.x + rx, c0.y + ry, col, str);
			dl->AddText(ImVec2(c0.x + rx, c0.y + ry + 1.0f), col, str);
			return c0.x + rx + ImGui::CalcTextSize(str).x;
		};

		// 2. Row 1: OPENWARP  |  REFLEX 2 ON/OFF  |  FG 2x/3x/4x/OFF
		text_out(12.0f, 8.0f, IM_COL32(235, 192, 92, 255), "OPENWARP");
		const char *r2_txt = warp_failed ? "RUNTIME ERR" : (warp_on ? "REFLEX 2 ON" : "REFLEX 2 OFF");
		const ImU32 r2_col = warp_failed ? IM_COL32(242, 82, 82, 255)
			: (warp_on ? IM_COL32(52, 228, 122, 255) : IM_COL32(245, 155, 66, 255));
		const float after_r2 = text_out(106.0f, 8.0f, r2_col, r2_txt);

		char fg_buf[32];
		if (mfg_active)
			snprintf(fg_buf, sizeof(fg_buf), "  |  FG %dx", mfg_mult);
		else
			snprintf(fg_buf, sizeof(fg_buf), "  |  FG OFF");
		text_out(after_r2 - c0.x, 8.0f, mfg_active ? IM_COL32(72, 220, 250, 255) : IM_COL32(140, 152, 173, 255), fg_buf);

		// Row 2: FPS & Frametime
		char row2[96];
		const int b_fps = static_cast<int>(base_fps + 0.5f);
		const int s_fps = static_cast<int>(shown_fps + 0.5f);
		if (mfg_active)
			snprintf(row2, sizeof(row2), "Base: %d FPS  |  Out: %d FPS (%.1f ms)", b_fps, s_fps, snap.avg_ms);
		else
			snprintf(row2, sizeof(row2), "%d FPS  |  Frame: %.1f ms  (1%%: %.1f ms)", s_fps, snap.avg_ms, snap.p99_ms);
		text_out(12.0f, 30.0f, IM_COL32(236, 240, 246, 255), row2);

		// Row 3: Turn Latency or Inspector state
		char row3[96];
		if (zoom_deg > 0.5f || frozen || black_holes)
		{
			snprintf(row3, sizeof(row3), "INSPECTOR:%s%s%s",
				zoom_deg > 0.5f ? " Zoomed" : "",
				frozen ? " | FROZEN" : "",
				black_holes ? " | Black Mask" : "");
			text_out(12.0f, 52.0f, IM_COL32(72, 220, 250, 255), row3);
		}
		else if (latency.us != 0)
		{
			snprintf(row3, sizeof(row3), "Turn Latency: %.1f ms  |  1%% Low: %.1f ms", latency.us / 1000.0, snap.p99_ms);
			text_out(12.0f, 52.0f, warp_on ? IM_COL32(92, 232, 165, 255) : IM_COL32(245, 185, 95, 255), row3);
		}
		else
		{
			snprintf(row3, sizeof(row3), "Turn Latency: -- (move mouse) | 1%%: %.1f ms", snap.p99_ms);
			text_out(12.0f, 52.0f, IM_COL32(165, 176, 194, 255), row3);
		}

		// 3. Exact per-pixel vertical-column Frametime (ms) Graph matching paint_overlay_hud
		if (with_graph)
		{
			const float gx0 = c0.x + 12.0f;
			const float gy0 = c0.y + 80.0f;
			const float gw = card_w - 24.0f;
			const float gh = 66.0f;
			const ImVec2 gp0(gx0, gy0);
			const ImVec2 gp1(gx0 + gw, gy0 + gh);

			dl->AddRectFilled(gp0, gp1, IM_COL32(7, 10, 15, 255), 0.0f);
			dl->AddRect(gp0, gp1, IM_COL32(45, 55, 72, 255), 0.0f, 0, 1.0f);

			dl->PushClipRect(ImVec2(gx0 + 1.0f, gy0 + 1.0f), ImVec2(gx0 + gw - 1.0f, gy0 + gh - 1.0f), true);

			const float max_ms = snap.graph_ceil_ms;
			const auto y_for_ms = [&](float ms) -> int {
				const float norm = std::clamp(ms / max_ms, 0.0f, 1.0f);
				return static_cast<int>(gy0 + gh - 3.0f) - static_cast<int>(norm * (gh - 6.0f) + 0.5f);
			};

			const int y120 = y_for_ms(8.33f);
			const int y60 = y_for_ms(16.67f);
			const int igw = static_cast<int>(gw);
			for (int px = 2; px < igw - 2; px += 3)
			{
				const float x = gx0 + static_cast<float>(px);
				if (y120 > static_cast<int>(gy0 + 1.0f) && y120 < static_cast<int>(gy0 + gh - 1.0f))
					dl->AddRectFilled(ImVec2(x, static_cast<float>(y120)), ImVec2(x + 1.0f, static_cast<float>(y120 + 1)), IM_COL32(24, 77, 48, 255));
				if (y60 > static_cast<int>(gy0 + 1.0f) && y60 < static_cast<int>(gy0 + gh - 1.0f))
					dl->AddRectFilled(ImVec2(x, static_cast<float>(y60)), ImVec2(x + 1.0f, static_cast<float>(y60 + 1)), IM_COL32(82, 66, 30, 255));
			}

			const int plot_cols = std::max(1, igw - 4);
			const int bottom_y = static_cast<int>(gy0 + gh - 2.0f);
			int prev_y = -1;
			for (int px = 0; px < plot_cols; ++px)
			{
				const int sample_i = (px * (HISTORY_COUNT - 1)) / std::max(plot_cols - 1, 1);
				const float ms = snap.samples_ms[(snap.cursor + sample_i) % HISTORY_COUNT];
				const int cy = std::clamp(y_for_ms(ms), static_cast<int>(gy0 + 2.0f), static_cast<int>(gy0 + gh - 3.0f));
				const ImU32 col = (ms <= 11.0f) ? IM_COL32(46, 224, 118, 255)
					: (ms <= 20.0f ? IM_COL32(235, 190, 75, 255) : IM_COL32(240, 78, 78, 255));
				const ImU32 fill = (ms <= 11.0f) ? IM_COL32(14, 46, 29, 255)
					: (ms <= 20.0f ? IM_COL32(43, 36, 18, 255) : IM_COL32(46, 18, 21, 255));

				const float x = gx0 + 2.0f + static_cast<float>(px);
				if (cy + 1 < bottom_y)
					dl->AddRectFilled(ImVec2(x, static_cast<float>(cy + 1)), ImVec2(x + 1.0f, static_cast<float>(bottom_y)), fill);

				const int y_min = prev_y < 0 ? cy : std::min(prev_y, cy);
				const int y_max = prev_y < 0 ? cy : std::max(prev_y, cy);
				dl->AddRectFilled(ImVec2(x, static_cast<float>(y_min)), ImVec2(x + 1.0f, static_cast<float>(y_max + 1)), col);
				prev_y = cy;
			}
			dl->PopClipRect();
		}
	}
	ImGui::End();
	ImGui::PopStyleColor(1);
	ImGui::PopStyleVar(3);
}

} // namespace ow
