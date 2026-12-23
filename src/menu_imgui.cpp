/*
Copyright (C) 2026 unezQuake team

This program is free software; you can redistribute it and/or
modify it under the terms of the GNU General Public License
as published by the Free Software Foundation; either version 2
of the License, or (at your option) any later version.

This program is distributed in the hope that it will be useful,
but WITHOUT ANY WARRANTY; without even the implied warranty of
MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.

See the GNU General Public License for more details.
*/

// Main menu built with Dear ImGui.
//
// Layout: a top bar with Quick Play / Servers / Demos / Settings / Quit, and
// below it either nothing (the home screen, which shows the background map
// rendered by menu_scene.c) or the selected page. All engine access goes
// through menu_ui_bridge.h, engine headers are C only.
//
// The menu is drawn after the engine has finished its frame, straight to the
// window's framebuffer. ImGui's OpenGL backends save and restore the GL state
// they touch, so the engine's state caching isn't disturbed.

#include <SDL3/SDL.h>
#include <SDL3/SDL_opengl.h>

#include <algorithm>
#include <cctype>
#include <cstdarg>
#include <cstdint>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <set>
#include <string>
#include <vector>

#include "imgui.h"
#include "imgui_internal.h"
#include "imgui_impl_sdl3.h"
#include "fonts/oxanium.h"
#include "fonts/menu_fonts.h"
#include "fonts/hud_fonts.h"
#include "imgui_impl_opengl2.h"
#include "imgui_impl_opengl3.h"

#include "menu_ui_bridge.h"

ImGuiKey ImGui_ImplSDL3_KeyEventToImGuiKey(SDL_Keycode keycode, SDL_Scancode scancode);

#ifndef GL_FRAMEBUFFER_SRGB
#define GL_FRAMEBUFFER_SRGB 0x8DB9
#endif
#ifndef GL_DRAW_FRAMEBUFFER
#define GL_DRAW_FRAMEBUFFER 0x8CA9
#endif
#ifndef GL_DRAW_FRAMEBUFFER_BINDING
#define GL_DRAW_FRAMEBUFFER_BINDING 0x8CA6
#endif
#ifndef GL_ARRAY_BUFFER
#define GL_ARRAY_BUFFER 0x8892
#endif
#ifndef GL_ARRAY_BUFFER_BINDING
#define GL_ARRAY_BUFFER_BINDING 0x8894
#endif
#ifndef GL_ELEMENT_ARRAY_BUFFER
#define GL_ELEMENT_ARRAY_BUFFER 0x8893
#endif
#ifndef GL_ELEMENT_ARRAY_BUFFER_BINDING
#define GL_ELEMENT_ARRAY_BUFFER_BINDING 0x8895
#endif
#ifndef GL_CURRENT_PROGRAM
#define GL_CURRENT_PROGRAM 0x8B8D
#endif
#ifndef GL_VERTEX_ARRAY_BINDING
#define GL_VERTEX_ARRAY_BINDING 0x85B5
#endif
#ifndef GL_PIXEL_UNPACK_BUFFER
#define GL_PIXEL_UNPACK_BUFFER 0x88EC
#endif
#ifndef GL_PIXEL_UNPACK_BUFFER_BINDING
#define GL_PIXEL_UNPACK_BUFFER_BINDING 0x88EF
#endif
#ifndef GL_TEXTURE0
#define GL_TEXTURE0 0x84C0
#endif
#ifndef GL_MAX_TEXTURE_UNITS
#define GL_MAX_TEXTURE_UNITS 0x84E2
#endif
#ifndef GL_SAMPLER_BINDING
#define GL_SAMPLER_BINDING 0x8919
#endif

namespace {

//=============================================================================
// state
//=============================================================================

typedef void (APIENTRY *glBindFramebuffer_t)(GLenum target, GLuint framebuffer);
typedef void (APIENTRY *glBindBuffer_t)(GLenum target, GLuint buffer);
typedef void (APIENTRY *glUseProgram_t)(GLuint program);
typedef void (APIENTRY *glBindVertexArray_t)(GLuint array);
typedef void (APIENTRY *glActiveTexture_t)(GLenum texture);
typedef void (APIENTRY *glBindSampler_t)(GLuint unit, GLuint sampler);

struct Backend {
	bool forwarded_input = false;
	SDL_Window *window = nullptr;
	Uint64 input_time = 0;
	std::string clipboard;
	SDL_Rect ime_rect = { 0, 0, 1, 1 };
	unsigned int mouse_buttons_down = 0;
	int mouse_leave_frame = 0;
	bool initialised = false;
	bool modern = false;           // OpenGL3 backend (GL 3.0+), otherwise OpenGL2 fixed function
	bool was_open = false;
	glBindFramebuffer_t BindFramebuffer = nullptr;
	glBindBuffer_t BindBuffer = nullptr;
	glUseProgram_t UseProgram = nullptr;
	glBindVertexArray_t BindVertexArray = nullptr;
	glActiveTexture_t ActiveTexture = nullptr;
	glActiveTexture_t ClientActiveTexture = nullptr;
	glBindSampler_t BindSampler = nullptr;
	ImFont *font = nullptr;
	ImFont *font_bold = nullptr;
	ImFont *hud_bold = nullptr, *hud_black = nullptr;   // broadcast HUD: Saira Condensed 700 / 900
	// every selectable menu font, loaded once; font/font_bold point at the menu_font one
	ImFont *fonts[16] = {};
	ImFont *fonts_bold[16] = {};
	int font_count = 0;
	float scale = 1.0f;
};

Backend backend;

int current_page = MUI_PAGE_HOME;
mui_client_state_t client;
std::string copied_server_address;
double server_address_copied_until = 0;

// server browser cache
struct BrowserCache {
	std::vector<mui_server_t> servers;
	unsigned int revision = 0;
	double last_snapshot = -1000.0;
	bool have_snapshot = false;
	mui_browser_status_t status;
};
BrowserCache browser;
std::string selected_server;

// servers page filters
char server_search[128];
bool hide_empty = false;
bool hide_full = false;
bool show_proxies = false;
char add_server_address[128];

// demos
std::vector<mui_file_t> demo_files;
std::string demo_subdir;
std::string demo_path;   // absolute folder when browsing outside the Quake folder, empty = Quake demos
bool demo_dir_initialised = false;
bool demo_list_dirty = true;
char demo_search[128];

// settings
int settings_page = 0;
char settings_search[128];
ImGuiID string_edit_id = 0;
char string_edit_buffer[512];
const char *binding_label = "";

// config file popups
enum ConfigPopup { CONFIG_POPUP_NONE, CONFIG_POPUP_IMPORT, CONFIG_POPUP_EXPORT, CONFIG_POPUP_SCRIPT };
ConfigPopup config_popup = CONFIG_POPUP_NONE;
bool config_popup_opening = false;
std::vector<mui_file_t> config_files;
char export_name[128];

//=============================================================================
// look
//=============================================================================

const ImVec4 COLOR_ACCENT        = ImVec4(0.91f, 0.47f, 0.17f, 1.00f);
const ImVec4 COLOR_ACCENT_HOVER  = ImVec4(1.00f, 0.58f, 0.27f, 1.00f);
const ImVec4 COLOR_ACCENT_ACTIVE = ImVec4(0.78f, 0.38f, 0.11f, 1.00f);
const ImVec4 COLOR_TEXT          = ImVec4(0.94f, 0.93f, 0.91f, 1.00f);
const ImVec4 COLOR_TEXT_DIM      = ImVec4(0.60f, 0.61f, 0.64f, 1.00f);
const ImVec4 COLOR_PANEL         = ImVec4(0.06f, 0.065f, 0.075f, 0.90f);
const ImVec4 COLOR_DANGER        = ImVec4(0.86f, 0.25f, 0.22f, 1.00f);
const ImVec4 COLOR_GOOD          = ImVec4(0.40f, 0.80f, 0.42f, 1.00f);

// base font sizes (before menu scaling)
const float FONT_BODY  = 17.0f;
const float FONT_SMALL = 14.5f;
const float FONT_LARGE = 21.0f;
const float FONT_TITLE = 30.0f;
const float FONT_HUGE  = 56.0f;

ImU32 Col(const ImVec4 &c, float alpha_mul = 1.0f)
{
	return ImGui::GetColorU32(ImVec4(c.x, c.y, c.z, c.w * alpha_mul));
}

void ApplyStyle(float scale)
{
	ImGuiStyle &style = ImGui::GetStyle();

	style = ImGuiStyle();
	ImGui::StyleColorsDark(&style);

	style.WindowPadding = ImVec2(18, 16);
	style.FramePadding = ImVec2(10, 6);
	style.ItemSpacing = ImVec2(10, 8);
	style.ItemInnerSpacing = ImVec2(8, 6);
	style.CellPadding = ImVec2(8, 5);
	style.ScrollbarSize = 12;
	style.GrabMinSize = 12;
	style.WindowRounding = 10;
	style.ChildRounding = 8;
	style.FrameRounding = 6;
	style.PopupRounding = 8;
	style.ScrollbarRounding = 6;
	style.GrabRounding = 6;
	style.TabRounding = 6;
	style.WindowBorderSize = 0;
	style.ChildBorderSize = 1;
	style.PopupBorderSize = 1;
	style.FrameBorderSize = 0;
	style.SelectableTextAlign = ImVec2(0.0f, 0.5f);

	ImVec4 *c = style.Colors;
	c[ImGuiCol_Text]                 = COLOR_TEXT;
	c[ImGuiCol_TextDisabled]         = COLOR_TEXT_DIM;
	c[ImGuiCol_WindowBg]             = COLOR_PANEL;
	c[ImGuiCol_ChildBg]              = ImVec4(1, 1, 1, 0.025f);
	c[ImGuiCol_PopupBg]              = ImVec4(0.08f, 0.085f, 0.095f, 0.98f);
	c[ImGuiCol_Border]               = ImVec4(1, 1, 1, 0.08f);
	c[ImGuiCol_FrameBg]              = ImVec4(1, 1, 1, 0.06f);
	c[ImGuiCol_FrameBgHovered]       = ImVec4(1, 1, 1, 0.10f);
	c[ImGuiCol_FrameBgActive]        = ImVec4(1, 1, 1, 0.14f);
	c[ImGuiCol_TitleBg]              = ImVec4(0.08f, 0.085f, 0.095f, 1);
	c[ImGuiCol_TitleBgActive]        = ImVec4(0.10f, 0.105f, 0.12f, 1);
	c[ImGuiCol_ScrollbarBg]          = ImVec4(0, 0, 0, 0);
	c[ImGuiCol_ScrollbarGrab]        = ImVec4(1, 1, 1, 0.14f);
	c[ImGuiCol_ScrollbarGrabHovered] = ImVec4(1, 1, 1, 0.22f);
	c[ImGuiCol_ScrollbarGrabActive]  = ImVec4(1, 1, 1, 0.30f);
	c[ImGuiCol_CheckMark]            = COLOR_ACCENT;
	c[ImGuiCol_SliderGrab]           = COLOR_ACCENT;
	c[ImGuiCol_SliderGrabActive]     = COLOR_ACCENT_HOVER;
	c[ImGuiCol_Button]               = ImVec4(1, 1, 1, 0.07f);
	c[ImGuiCol_ButtonHovered]        = ImVec4(1, 1, 1, 0.13f);
	c[ImGuiCol_ButtonActive]         = ImVec4(1, 1, 1, 0.18f);
	c[ImGuiCol_Header]               = ImVec4(COLOR_ACCENT.x, COLOR_ACCENT.y, COLOR_ACCENT.z, 0.22f);
	c[ImGuiCol_HeaderHovered]        = ImVec4(1, 1, 1, 0.08f);
	c[ImGuiCol_HeaderActive]         = ImVec4(COLOR_ACCENT.x, COLOR_ACCENT.y, COLOR_ACCENT.z, 0.32f);
	c[ImGuiCol_Separator]            = ImVec4(1, 1, 1, 0.08f);
	c[ImGuiCol_TableHeaderBg]        = ImVec4(1, 1, 1, 0.04f);
	c[ImGuiCol_TableBorderStrong]    = ImVec4(1, 1, 1, 0.08f);
	c[ImGuiCol_TableBorderLight]     = ImVec4(1, 1, 1, 0.04f);
	c[ImGuiCol_TableRowBg]           = ImVec4(0, 0, 0, 0);
	c[ImGuiCol_TableRowBgAlt]        = ImVec4(1, 1, 1, 0.02f);
	c[ImGuiCol_PlotHistogram]        = COLOR_ACCENT;
	c[ImGuiCol_NavCursor]            = COLOR_ACCENT;
	c[ImGuiCol_ModalWindowDimBg]     = ImVec4(0, 0, 0, 0.60f);
	c[ImGuiCol_TextSelectedBg]       = ImVec4(COLOR_ACCENT.x, COLOR_ACCENT.y, COLOR_ACCENT.z, 0.35f);

	style.ScaleAllSizes(scale);
	style.FontSizeBase = FONT_BODY;
	style.FontScaleMain = scale;
}

float S(float v)
{
	return v * backend.scale;
}

struct FontSize {
	explicit FontSize(float size, ImFont *font = nullptr) { ImGui::PushFont(font, size); }
	~FontSize() { ImGui::PopFont(); }
};

void TextDim(const char *fmt, ...) IM_FMTARGS(1);
void TextDim(const char *fmt, ...)
{
	va_list args;

	va_start(args, fmt);
	ImGui::PushStyleColor(ImGuiCol_Text, COLOR_TEXT_DIM);
	ImGui::TextV(fmt, args);
	ImGui::PopStyleColor();
	va_end(args);
}

ImVec4 PingColor(int ping)
{
	if (ping < 0) {
		return COLOR_TEXT_DIM;
	}
	if (ping < 40) {
		return COLOR_GOOD;
	}
	if (ping < 80) {
		return ImVec4(0.75f, 0.82f, 0.35f, 1);
	}
	if (ping < 140) {
		return ImVec4(0.95f, 0.65f, 0.25f, 1);
	}
	return COLOR_DANGER;
}

bool AccentButton(const char *label, const ImVec2 &size = ImVec2(0, 0))
{
	ImGui::PushStyleColor(ImGuiCol_Button, COLOR_ACCENT);
	ImGui::PushStyleColor(ImGuiCol_ButtonHovered, COLOR_ACCENT_HOVER);
	ImGui::PushStyleColor(ImGuiCol_ButtonActive, COLOR_ACCENT_ACTIVE);
	ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.08f, 0.05f, 0.03f, 1));
	bool pressed = ImGui::Button(label, size);
	ImGui::PopStyleColor(4);
	return pressed;
}

bool DangerButton(const char *label, const ImVec2 &size = ImVec2(0, 0))
{
	ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(COLOR_DANGER.x, COLOR_DANGER.y, COLOR_DANGER.z, 0.85f));
	ImGui::PushStyleColor(ImGuiCol_ButtonHovered, COLOR_DANGER);
	ImGui::PushStyleColor(ImGuiCol_ButtonActive, ImVec4(0.7f, 0.18f, 0.16f, 1));
	bool pressed = ImGui::Button(label, size);
	ImGui::PopStyleColor(3);
	return pressed;
}

// small rounded label drawn on a draw list, returns its size
ImVec2 DrawBadge(ImDrawList *dl, ImVec2 pos, const char *text, ImU32 bg, ImU32 fg)
{
	FontSize fs(FONT_SMALL);
	ImVec2 ts = ImGui::CalcTextSize(text);
	ImVec2 pad(S(7), S(3));
	ImVec2 size(ts.x + pad.x * 2, ts.y + pad.y * 2);

	dl->AddRectFilled(pos, ImVec2(pos.x + size.x, pos.y + size.y), bg, S(5));
	dl->AddText(ImVec2(pos.x + pad.x, pos.y + pad.y), fg, text);
	return size;
}

// inline badge as an ImGui item
void Badge(const char *text, const ImVec4 &bg, const ImVec4 &fg)
{
	ImVec2 pos = ImGui::GetCursorScreenPos();
	ImVec2 size = DrawBadge(ImGui::GetWindowDrawList(), pos, text, Col(bg), Col(fg));
	ImGui::Dummy(size);
}

void SectionTitle(const char *title, const char *subtitle = nullptr)
{
	{
		FontSize fs(FONT_TITLE, backend.font_bold);
		ImGui::TextUnformatted(title);
	}
	if (subtitle) {
		TextDim("%s", subtitle);
	}
}

std::string ToUpper(const char *s)
{
	std::string out(s ? s : "");
	for (char &c : out) {
		c = (char)toupper((unsigned char)c);
	}
	return out;
}

int CompareNoCase(const char *a, const char *b)
{
	for ( ; *a && tolower((unsigned char)*a) == tolower((unsigned char)*b); a++, b++) {
	}
	return tolower((unsigned char)*a) - tolower((unsigned char)*b);
}

bool ContainsNoCase(const char *haystack, const char *needle)
{
	if (!needle || !needle[0]) {
		return true;
	}
	if (!haystack) {
		return false;
	}
	for (const char *h = haystack; *h; h++) {
		const char *a = h, *b = needle;
		while (*a && *b && tolower((unsigned char)*a) == tolower((unsigned char)*b)) {
			a++;
			b++;
		}
		if (!*b) {
			return true;
		}
	}
	return false;
}

unsigned int HashString(const char *s)
{
	unsigned int h = 2166136261u;
	for ( ; s && *s; s++) {
		h = (h ^ (unsigned char)*s) * 16777619u;
	}
	return h;
}

// Levelshot if there is one, otherwise a placeholder card in a colour derived from the map name.
void DrawMapPreview(ImDrawList *dl, const char *map, ImVec2 min, ImVec2 max, float rounding, ImDrawFlags corners, bool show_name)
{
	int width = 0, height = 0;
	unsigned int texture = MUI_MapPreviewTexture(map, &width, &height);
	ImVec2 size(max.x - min.x, max.y - min.y);

	if (texture && width > 0 && height > 0 && size.x > 0 && size.y > 0) {
		// crop to fill the box
		float box_aspect = size.x / size.y, tex_aspect = (float)width / height;
		ImVec2 uv0(0, 0), uv1(1, 1);

		if (tex_aspect > box_aspect) {
			float w = box_aspect / tex_aspect;
			uv0.x = (1 - w) * 0.5f;
			uv1.x = 1 - uv0.x;
		}
		else {
			float h = tex_aspect / box_aspect;
			uv0.y = (1 - h) * 0.5f;
			uv1.y = 1 - uv0.y;
		}
		dl->AddImageRounded(ImTextureRef((ImTextureID)(intptr_t)texture), min, max, uv0, uv1, IM_COL32_WHITE, rounding, corners);
	}
	else {
		unsigned int h = HashString(map);
		float hue = (h % 360) / 360.0f;
		ImVec4 top, bottom;

		ImGui::ColorConvertHSVtoRGB(hue, 0.45f, 0.30f, top.x, top.y, top.z);
		ImGui::ColorConvertHSVtoRGB(fmodf(hue + 0.08f, 1.0f), 0.55f, 0.12f, bottom.x, bottom.y, bottom.z);
		top.w = bottom.w = 1.0f;
		dl->AddRectFilled(min, max, Col(bottom), rounding, corners);
		dl->PushClipRect(min, max, true);
		// subtle diagonal stripes as placeholder art
		for (float x = min.x - size.y; x < max.x; x += S(18)) {
			dl->AddLine(ImVec2(x, max.y), ImVec2(x + size.y, min.y), Col(top, 0.35f), S(6));
		}
		dl->PopClipRect();

		if (show_name && map && map[0]) {
			std::string upper = ToUpper(map);
			float font_size = std::min(size.y * 0.30f, S(FONT_TITLE * 1.3f));
			ImVec2 ts = backend.font->CalcTextSizeA(font_size, FLT_MAX, 0, upper.c_str());
			if (ts.x > size.x * 0.9f) {
				font_size *= size.x * 0.9f / ts.x;
				ts = backend.font->CalcTextSizeA(font_size, FLT_MAX, 0, upper.c_str());
			}
			dl->AddText(backend.font, font_size, ImVec2(min.x + (size.x - ts.x) * 0.5f, min.y + (size.y - ts.y) * 0.5f),
				IM_COL32(255, 255, 255, 70), upper.c_str());
		}
	}
}

void ProgressLine(const char *label)
{
	const mui_browser_status_t &st = browser.status;
	char overlay[64];

	snprintf(overlay, sizeof(overlay), "%s %d%%", label, (int)(st.progress * 100));
	ImGui::PushStyleColor(ImGuiCol_FrameBg, ImVec4(1, 1, 1, 0.05f));
	ImGui::ProgressBar(st.updating_sources ? -1.0f * (float)ImGui::GetTime() : st.progress, ImVec2(S(220), S(22)), st.updating_sources ? "Updating sources" : overlay);
	ImGui::PopStyleColor();
}

//=============================================================================
// server browser data
//=============================================================================

void UpdateBrowser()
{
	MUI_Browser_Status(&browser.status);

	// while refreshing, keep showing what's known and pick up new pings every second
	double interval = browser.status.refreshing ? 1.0 : 3.0;

	if (!browser.have_snapshot || browser.status.revision != browser.revision || client.realtime - browser.last_snapshot > interval) {
		browser.servers.resize(std::max(0, browser.status.server_count));
		int count = MUI_Browser_Snapshot(browser.servers.data(), (int)browser.servers.size());
		browser.servers.resize(count);
		browser.revision = browser.status.revision;
		browser.last_snapshot = client.realtime;
		browser.have_snapshot = true;
	}
}

const mui_server_t *FindServer(const std::string &address)
{
	for (const mui_server_t &s : browser.servers) {
		if (address == s.address) {
			return &s;
		}
	}
	return nullptr;
}

bool ServerIsFull(const mui_server_t &s)
{
	return s.max_players > 0 && s.players >= s.max_players;
}

void FormatPlayers(char *buf, size_t size, const mui_server_t &s)
{
	if (s.max_players > 0) {
		snprintf(buf, size, "%d/%d", s.players, s.max_players);
	}
	else {
		snprintf(buf, size, "%d", s.players);
	}
}

void ServerActionButtons(const mui_server_t &s, bool show_qtv)
{
	if (AccentButton("Join")) {
		MUI_Browser_Join(s.address);
	}
	ImGui::SameLine();
	if (ImGui::Button("Spectate")) {
		MUI_Browser_Observe(s.address);
	}
	if (show_qtv) {
		ImGui::SameLine();
		ImGui::BeginDisabled(!s.has_qtv);
		if (ImGui::Button("Watch QTV")) {
			MUI_Browser_WatchQTV(s.address);
		}
		ImGui::EndDisabled();
		if (!s.has_qtv) {
			ImGui::SetItemTooltip("No QTV stream is listed for this server");
		}
	}
}

// player list with shirt/pants colour chips
void PlayerTable(const mui_server_t &s, const char *id)
{
	if (s.player_count == 0) {
		TextDim("Nobody is playing.");
		return;
	}

	std::vector<const mui_player_t *> players;
	for (int i = 0; i < s.player_count; i++) {
		players.push_back(&s.player[i]);
	}
	std::stable_sort(players.begin(), players.end(), [](const mui_player_t *a, const mui_player_t *b) {
		if (a->spectator != b->spectator) {
			return !a->spectator;
		}
		return a->frags > b->frags;
	});

	if (ImGui::BeginTable(id, 4, ImGuiTableFlags_RowBg | ImGuiTableFlags_SizingStretchProp | ImGuiTableFlags_PadOuterX)) {
		ImGui::TableSetupColumn("Name", ImGuiTableColumnFlags_WidthStretch, 3.0f);
		ImGui::TableSetupColumn("Team", ImGuiTableColumnFlags_WidthStretch, 1.2f);
		ImGui::TableSetupColumn("Frags", ImGuiTableColumnFlags_WidthFixed, S(46));
		ImGui::TableSetupColumn("Ping", ImGuiTableColumnFlags_WidthFixed, S(40));
		ImGui::TableHeadersRow();

		for (const mui_player_t *p : players) {
			ImGui::TableNextRow();
			ImGui::TableSetColumnIndex(0);
			if (!p->spectator) {
				ImDrawList *dl = ImGui::GetWindowDrawList();
				ImVec2 pos = ImGui::GetCursorScreenPos();
				float h = ImGui::GetTextLineHeight();
				unsigned int top = MUI_PaletteColor(p->top_color), bottom = MUI_PaletteColor(p->bottom_color);
				dl->AddRectFilled(pos, ImVec2(pos.x + S(10), pos.y + h * 0.5f), IM_COL32((top >> 16) & 255, (top >> 8) & 255, top & 255, 255), S(2), ImDrawFlags_RoundCornersTop);
				dl->AddRectFilled(ImVec2(pos.x, pos.y + h * 0.5f), ImVec2(pos.x + S(10), pos.y + h), IM_COL32((bottom >> 16) & 255, (bottom >> 8) & 255, bottom & 255, 255), S(2), ImDrawFlags_RoundCornersBottom);
				ImGui::Dummy(ImVec2(S(10), h));
				ImGui::SameLine();
				ImGui::TextUnformatted(p->name);
			}
			else {
				TextDim("%s", p->name);
				ImGui::SameLine();
				TextDim("(spec)");
			}
			ImGui::TableSetColumnIndex(1);
			TextDim("%s", p->team);
			ImGui::TableSetColumnIndex(2);
			if (!p->spectator) {
				ImGui::Text("%d", p->frags);
			}
			ImGui::TableSetColumnIndex(3);
			ImGui::TextColored(PingColor(p->ping), "%d", p->ping);
		}
		ImGui::EndTable();
	}
}

//=============================================================================
// top bar
//=============================================================================

const struct {
	int page;
	const char *label;
} nav_items[] = {
	{ MUI_PAGE_QUICKPLAY, "QUICK PLAY" },
	{ MUI_PAGE_SERVERS,   "SERVERS" },
	{ MUI_PAGE_DEMOS,     "DEMOS" },
	{ MUI_PAGE_SETTINGS,  "SETTINGS" },
	{ MUI_PAGE_QUIT,      "QUIT" },
};

float TopBarHeight()
{
	return S(68);
}

bool NavItem(const char *label, bool active, bool danger, float height)
{
	FontSize fs(FONT_LARGE);
	ImVec2 ts = ImGui::CalcTextSize(label);
	ImVec2 size(ts.x + S(36), height);
	ImVec2 pos = ImGui::GetCursorScreenPos();

	bool pressed = ImGui::InvisibleButton(label, size);
	bool hovered = ImGui::IsItemHovered();
	ImDrawList *dl = ImGui::GetWindowDrawList();

	if (hovered && !active) {
		dl->AddRectFilled(ImVec2(pos.x, pos.y + S(12)), ImVec2(pos.x + size.x, pos.y + size.y - S(12)), IM_COL32(255, 255, 255, 14), S(6));
	}

	ImVec4 color = active ? COLOR_TEXT : (hovered ? (danger ? COLOR_DANGER : COLOR_TEXT) : COLOR_TEXT_DIM);
	dl->AddText(ImVec2(pos.x + (size.x - ts.x) * 0.5f, pos.y + (size.y - ts.y) * 0.5f), Col(color), label);

	if (active) {
		float w = ts.x * 0.6f;
		float x = pos.x + (size.x - w) * 0.5f;
		dl->AddRectFilled(ImVec2(x, pos.y + size.y - S(5)), ImVec2(x + w, pos.y + size.y - S(2)), Col(COLOR_ACCENT), S(2));
	}

	if (pressed) {
		MUI_PlaySound("misc/menu1.wav");
	}
	return pressed;
}

void DrawLogo(ImDrawList *dl, ImVec2 pos, float height)
{
	int tex_w = 0, tex_h = 0;
	unsigned int texture = MUI_LogoTexture(&tex_w, &tex_h);

	// textures/menu/logo if there is one, fitted into the clickable logo area
	if (texture && tex_w > 0 && tex_h > 0) {
		float aspect = (float)tex_w / tex_h;
		float h = std::min(height * 0.74f, S(190) / aspect);
		float y = pos.y + (height - h) * 0.5f;
		dl->AddImage(ImTextureRef((ImTextureID)(intptr_t)texture), ImVec2(pos.x, y), ImVec2(pos.x + h * aspect, y + h));
		return;
	}

	// wordmark only
	float font_size = S(FONT_LARGE * 1.15f);
	float x = pos.x;
	ImVec2 unez = backend.font_bold->CalcTextSizeA(font_size, FLT_MAX, 0, "UNEZ");
	float y = pos.y + (height - unez.y) * 0.5f;
	dl->AddText(backend.font_bold, font_size, ImVec2(x, y), Col(COLOR_TEXT_DIM), "UNEZ");
	dl->AddText(backend.font_bold, font_size, ImVec2(x + unez.x, y), Col(COLOR_TEXT), "QUAKE");
}

void SetPage(int page);

void DrawTopBar()
{
	ImGuiIO &io = ImGui::GetIO();
	float height = TopBarHeight();

	ImGui::SetNextWindowPos(ImVec2(0, 0));
	ImGui::SetNextWindowSize(ImVec2(io.DisplaySize.x, height));
	ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(S(24), 0));
	ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 0);
	ImGui::PushStyleColor(ImGuiCol_WindowBg, ImVec4(0.035f, 0.037f, 0.043f, 0.86f));
	ImGui::Begin("##topbar", nullptr, ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings
		| ImGuiWindowFlags_NoBringToFrontOnFocus | ImGuiWindowFlags_NoScrollWithMouse);

	ImDrawList *dl = ImGui::GetWindowDrawList();
	ImVec2 wpos = ImGui::GetWindowPos();
	dl->AddLine(ImVec2(wpos.x, wpos.y + height - 1), ImVec2(wpos.x + io.DisplaySize.x, wpos.y + height - 1), IM_COL32(255, 255, 255, 18));

	// logo (click: home)
	ImGui::SetCursorPos(ImVec2(S(24), 0));
	ImVec2 logo_pos = ImGui::GetCursorScreenPos();
	if (ImGui::InvisibleButton("##logo", ImVec2(S(190), height))) {
		SetPage(MUI_PAGE_HOME);
	}
	DrawLogo(dl, logo_pos, height);

	// navigation is right aligned, everything else has to fit left of it
	float nav_width = 0;
	{
		FontSize fs(FONT_LARGE);
		for (const auto &item : nav_items) {
			nav_width += ImGui::CalcTextSize(item.label).x + S(36);
		}
	}
	nav_width += ImGui::GetStyle().ItemSpacing.x * (IM_ARRAYSIZE(nav_items) - 1);
	float nav_x = io.DisplaySize.x - nav_width - S(24);

	// in game: resume / disconnect
	if (client.connected) {
		float button_y = (height - ImGui::GetFrameHeight()) * 0.5f;

		ImGui::SameLine(0, S(18));
		ImGui::SetCursorPosY(button_y);
		if (AccentButton(client.demoplayback ? "Resume demo" : "Resume")) {
			MUI_CloseMenu();
		}
		ImGui::SameLine();
		ImGui::SetCursorPosY(button_y);
		if (ImGui::Button(client.demoplayback ? "Stop demo" : "Disconnect")) {
			MUI_Disconnect();
		}
		if (client.can_join) {
			ImGui::SameLine();
			ImGui::SetCursorPosY(button_y);
			if (ImGui::Button(client.spectator ? "Join" : "Observe")) {
				MUI_Command(client.spectator ? "join" : "observe");
				MUI_CloseMenu();
			}
		}
		ImGui::SameLine(0, S(14));
		ImVec2 text_pos(ImGui::GetCursorScreenPos().x, wpos.y + (height - ImGui::GetTextLineHeight()) * 0.5f);
		ImVec4 clip(text_pos.x, wpos.y, wpos.x + nav_x - S(16), wpos.y + height);
		if (clip.z > clip.x) {
			ImVec2 address_size = ImGui::CalcTextSize(client.server);
			bool hovered = false;
			if (client.server[0] && strcmp(client.server, "local") != 0) {
				ImGui::SetCursorScreenPos(text_pos);
				if (ImGui::InvisibleButton("##server_address", ImVec2(std::min(address_size.x, clip.z - clip.x), address_size.y))) {
					ImGui::SetClipboardText(client.server);
					copied_server_address = client.server;
					server_address_copied_until = ImGui::GetTime() + 3.0;
				}
				hovered = ImGui::IsItemHovered();
				if (hovered) {
					bool copied = copied_server_address == client.server && ImGui::GetTime() < server_address_copied_until;
					ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
					FontSize fs(FONT_SMALL);
					ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(S(5), S(5)));
					ImGui::PushStyleColor(ImGuiCol_Text, copied ? COLOR_GOOD : COLOR_TEXT);
					if (ImGui::BeginTooltip()) {
						const char *text = copied ? "Copied!" : "Copy address";
						ImVec2 pos = ImGui::GetCursorScreenPos();
						// Reserve the normal text bounds, then draw two pixels higher.
						ImGui::Dummy(ImGui::CalcTextSize(text));
						pos.y -= 2.0f;
						ImGui::GetWindowDrawList()->AddText(pos, ImGui::GetColorU32(ImGuiCol_Text), text);
						ImGui::EndTooltip();
					}
					ImGui::PopStyleColor();
					ImGui::PopStyleVar();
				}
			}
			dl->AddText(backend.font, ImGui::GetFontSize(), text_pos, Col(hovered ? COLOR_ACCENT_HOVER : COLOR_TEXT_DIM), client.server, nullptr, 0, &clip);
			if (client.map[0]) {
				ImVec2 map_pos(text_pos.x + address_size.x + ImGui::CalcTextSize("  ").x, text_pos.y);
				dl->AddText(backend.font, ImGui::GetFontSize(), map_pos, Col(COLOR_TEXT_DIM), client.map, nullptr, 0, &clip);
			}
		}
	}

	// navigation
	ImGui::SameLine();
	ImGui::SetCursorPos(ImVec2(std::max(ImGui::GetCursorPosX(), nav_x), 0));
	for (size_t i = 0; i < IM_ARRAYSIZE(nav_items); i++) {
		if (i > 0) {
			ImGui::SameLine();
		}
		if (NavItem(nav_items[i].label, current_page == nav_items[i].page, nav_items[i].page == MUI_PAGE_QUIT, height)) {
			SetPage(current_page == nav_items[i].page ? MUI_PAGE_HOME : nav_items[i].page);
		}
	}

	ImGui::End();
	ImGui::PopStyleColor();
	ImGui::PopStyleVar(2);
}

// Begins the panel below the top bar used by every page.
bool BeginPage(const char *id, float max_width = 0)
{
	ImGuiIO &io = ImGui::GetIO();
	float top = TopBarHeight() + S(22);
	float margin = S(28);
	float width = io.DisplaySize.x - margin * 2;

	if (max_width > 0 && width > S(max_width)) {
		width = S(max_width);
	}

	ImGui::SetNextWindowPos(ImVec2((io.DisplaySize.x - width) * 0.5f, top));
	ImGui::SetNextWindowSize(ImVec2(width, io.DisplaySize.y - top - margin));
	ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(S(26), S(22)));
	bool open = ImGui::Begin(id, nullptr, ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings);
	ImGui::PopStyleVar();
	return open;
}

void EndPage()
{
	ImGui::End();
}

// Title on the left, refresh status/buttons on the right.
// Right edge of the content area, in window coordinates (call at the start of a line).
float ContentRight()
{
	return ImGui::GetCursorPosX() + ImGui::GetContentRegionAvail().x;
}

bool TableRowSelectable(const char *label, bool selected, ImGuiSelectableFlags flags = 0)
{
	// Selectable expands by half ItemSpacing. Match that expansion to the cell
	// padding so its hit box and highlight cover the entire row.
	const ImGuiStyle &style = ImGui::GetStyle();
	ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(style.ItemSpacing.x, style.CellPadding.y * 2));
	bool pressed = ImGui::Selectable(label, selected, flags | ImGuiSelectableFlags_SpanAllColumns,
		ImVec2(0, ImGui::GetFrameHeight()));
	ImGui::PopStyleVar();
	return pressed;
}

void BrowserHeader(const char *title, const char *subtitle)
{
	float start_y = ImGui::GetCursorPosY();
	float right = ContentRight();
	SectionTitle(title, subtitle);
	float end_y = ImGui::GetCursorPosY();

	float button_w = S(110);
	ImGui::SetCursorPos(ImVec2(right - button_w, start_y + S(6)));
	if (browser.status.refreshing) {
		ImGui::SetCursorPosX(right - S(220));
		ProgressLine("Pinging");
	}
	else if (ImGui::Button("Refresh", ImVec2(button_w, 0))) {
		MUI_Browser_Refresh(false);
	}
	ImGui::SetCursorPosY(std::max(end_y, ImGui::GetCursorPosY()) + S(6));
}

//=============================================================================
// quick play
//=============================================================================

// colour chip (shirt over pants) like in the player table
void DrawPlayerChip(ImDrawList *dl, const mui_player_t &p, ImVec2 pos, float w, float h)
{
	unsigned int top = MUI_PaletteColor(p.top_color), bottom = MUI_PaletteColor(p.bottom_color);
	dl->AddRectFilled(pos, ImVec2(pos.x + w, pos.y + h * 0.5f), IM_COL32((top >> 16) & 255, (top >> 8) & 255, top & 255, 255), S(2), ImDrawFlags_RoundCornersTop);
	dl->AddRectFilled(ImVec2(pos.x, pos.y + h * 0.5f), ImVec2(pos.x + w, pos.y + h), IM_COL32((bottom >> 16) & 255, (bottom >> 8) & 255, bottom & 255, 255), S(2), ImDrawFlags_RoundCornersBottom);
}

// Names of the players in game, on a dark panel over the middle of the preview. Two teams get a
// column each, otherwise the names flow into a second column when one isn't enough. Whatever
// doesn't fit ends in a "+N more" line.
void DrawCardPlayers(ImDrawList *dl, const std::vector<const mui_player_t *> &players, ImVec2 min, ImVec2 max)
{
	float fs = S(FONT_SMALL);
	float line_h = fs * 1.25f;
	ImVec2 pad(S(8), S(5));
	int rows = (int)((max.y - min.y - pad.y * 2) / line_h);

	if (players.empty() || rows < 1) {
		return;
	}

	// split by team when there are exactly two
	std::vector<std::vector<const mui_player_t *>> columns;
	for (const mui_player_t *p : players) {
		if (!p->team[0]) {
			columns.clear();
			break;
		}
		size_t i;
		for (i = 0; i < columns.size() && strcmp(columns[i][0]->team, p->team); i++)
			;
		if (i == columns.size()) {
			columns.emplace_back();
		}
		columns[i].push_back(p);
	}
	if (columns.size() != 2) {
		columns.clear();
		int ncols = (int)players.size() > rows ? 2 : 1;
		int per_col = ncols == 1 ? rows : std::max(rows, (int)(players.size() + 1) / 2);
		for (size_t i = 0; i < players.size(); i++) {
			if (i % per_col == 0) {
				columns.emplace_back();
			}
			columns.back().push_back(players[i]);
		}
		// a third column means it overflowed, fold the rest into "+N more" below
		while (columns.size() > 2) {
			columns[1].insert(columns[1].end(), columns.back().begin(), columns.back().end());
			columns.pop_back();
		}
	}

	int used_rows = 0;
	for (const auto &col : columns) {
		used_rows = std::max(used_rows, std::min((int)col.size(), rows));
	}

	float chip_w = S(8), gap = S(6), col_gap = S(14);
	float max_col_w = (max.x - min.x - pad.x * 2 - col_gap * (columns.size() - 1)) / columns.size();
	float col_w = 0;
	for (const auto &col : columns) {
		for (const mui_player_t *p : col) {
			col_w = std::max(col_w, chip_w + gap + backend.font->CalcTextSizeA(fs, FLT_MAX, 0, p->name).x);
		}
	}
	col_w = std::min(col_w, max_col_w);

	float panel_w = col_w * columns.size() + col_gap * (columns.size() - 1) + pad.x * 2;
	float panel_h = used_rows * line_h + pad.y * 2;
	ImVec2 panel_min(min.x + (max.x - min.x - panel_w) * 0.5f, min.y + (max.y - min.y - panel_h) * 0.5f);
	dl->AddRectFilled(panel_min, ImVec2(panel_min.x + panel_w, panel_min.y + panel_h), IM_COL32(0, 0, 0, 165), S(6));

	for (size_t c = 0; c < columns.size(); c++) {
		const auto &col = columns[c];
		float x = panel_min.x + pad.x + c * (col_w + col_gap);
		float y = panel_min.y + pad.y;
		int shown = (int)col.size() > rows ? rows - 1 : (int)col.size();

		for (int i = 0; i < shown; i++) {
			const mui_player_t *p = col[i];
			DrawPlayerChip(dl, *p, ImVec2(x, y + line_h * 0.15f), chip_w, line_h * 0.7f);
			ImVec4 clip(x, y, x + col_w, y + line_h);
			dl->AddText(backend.font, fs, ImVec2(x + chip_w + gap, y + (line_h - fs) * 0.5f), Col(COLOR_TEXT), p->name, nullptr, 0, &clip);
			y += line_h;
		}
		if (shown < (int)col.size()) {
			char more[32];
			snprintf(more, sizeof(more), "+%d more", (int)col.size() - shown);
			dl->AddText(backend.font, fs, ImVec2(x + chip_w + gap, y + (line_h - fs) * 0.5f), Col(COLOR_TEXT_DIM), more);
		}
	}
}

void QuickPlayCard(const mui_server_t &s, float width, float height)
{
	ImDrawList *dl = ImGui::GetWindowDrawList();
	ImVec2 pos = ImGui::GetCursorScreenPos();
	float preview_h = width * 9.0f / 16.0f;
	float rounding = S(10);
	ImVec2 max(pos.x + width, pos.y + height);

	// A group, so the buttons drawn over the card don't disturb the grid layout. The card
	// itself isn't an item that takes clicks, so presses always go to Play/Spectate.
	ImGui::PushID(s.address);
	ImGui::BeginGroup();
	ImGui::Dummy(ImVec2(width, height));
	// AllowWhenBlockedByActiveItem: while Play/Spectate is held down it is the active item, the
	// buttons must stay up until the click completes
	bool hovered = ImGui::IsWindowHovered(ImGuiHoveredFlags_AllowWhenBlockedByActiveItem) && ImGui::IsMouseHoveringRect(pos, max);

	// players in game, best first
	std::vector<const mui_player_t *> players;
	for (int i = 0; i < s.player_count; i++) {
		if (!s.player[i].spectator) {
			players.push_back(&s.player[i]);
		}
	}
	std::stable_sort(players.begin(), players.end(), [](const mui_player_t *a, const mui_player_t *b) {
		return a->frags > b->frags;
	});

	dl->AddRectFilled(pos, max, hovered ? IM_COL32(255, 255, 255, 20) : IM_COL32(255, 255, 255, 10), rounding);
	// the placeholder's big map name would sit under the player names, the card shows the map name anyway
	DrawMapPreview(dl, s.map, pos, ImVec2(max.x, pos.y + preview_h), rounding, ImDrawFlags_RoundCornersTop, players.empty());
	dl->AddRectFilledMultiColor(ImVec2(pos.x, pos.y + preview_h * 0.55f), ImVec2(max.x, pos.y + preview_h),
		IM_COL32(0, 0, 0, 0), IM_COL32(0, 0, 0, 0), IM_COL32(0, 0, 0, 190), IM_COL32(0, 0, 0, 190));
	if (hovered) {
		dl->AddRect(pos, max, Col(COLOR_ACCENT, 0.9f), rounding, S(2));
	}

	// badges on the preview
	ImVec2 badge_pos(pos.x + S(10), pos.y + S(10));
	std::string mode = ToUpper(s.mode);
	badge_pos.x += DrawBadge(dl, badge_pos, mode.c_str(), Col(COLOR_ACCENT), IM_COL32(20, 12, 6, 255)).x + S(6);
	if (s.in_progress) {
		DrawBadge(dl, badge_pos, "LIVE", IM_COL32(200, 40, 40, 230), IM_COL32_WHITE);
	}
	char ping[32];
	snprintf(ping, sizeof(ping), "%d ms", s.ping);
	{
		FontSize fs(FONT_SMALL);
		float pw = ImGui::CalcTextSize(ping).x + S(14);
		DrawBadge(dl, ImVec2(max.x - pw - S(10), pos.y + S(10)), ping, IM_COL32(0, 0, 0, 170), Col(PingColor(s.ping)));
	}

	// map name over the bottom of the preview, player names between it and the badges
	{
		std::string map = ToUpper(s.map);
		float fs = S(FONT_LARGE * 1.1f);
		float badges_bottom = pos.y + S(10) + S(FONT_SMALL) + S(3) * 2;
		DrawCardPlayers(dl, players, ImVec2(pos.x + S(10), badges_bottom + S(6)), ImVec2(max.x - S(10), pos.y + preview_h - fs - S(16)));
		dl->AddText(backend.font, fs, ImVec2(pos.x + S(12), pos.y + preview_h - fs - S(10)), IM_COL32_WHITE, map.c_str());
	}

	// info below the preview
	float y = pos.y + preview_h + S(10);
	{
		float fs = S(FONT_BODY);
		ImVec4 clip(pos.x + S(12), y, max.x - S(12), y + fs * 1.4f);
		dl->AddText(backend.font, fs, ImVec2(pos.x + S(12), y), Col(COLOR_TEXT), s.name, nullptr, 0, &clip);
		y += fs * 1.35f;
	}
	{
		char players[64], line[160];
		FormatPlayers(players, sizeof(players), s);
		snprintf(line, sizeof(line), "%s players%s%s", players, s.status[0] ? "  -  " : "", s.status);
		float fs = S(FONT_SMALL);
		ImVec4 clip(pos.x + S(12), y, max.x - S(12), y + fs * 1.4f);
		dl->AddText(backend.font, fs, ImVec2(pos.x + S(12), y), Col(ServerIsFull(s) ? COLOR_DANGER : COLOR_TEXT_DIM), line, nullptr, 0, &clip);
		y += fs * 1.5f;

		// fill bar
		if (s.max_players > 0) {
			float frac = std::min(1.0f, (float)s.players / s.max_players);
			ImVec2 a(pos.x + S(12), y), b(max.x - S(12), y + S(4));
			dl->AddRectFilled(a, b, IM_COL32(255, 255, 255, 25), S(2));
			dl->AddRectFilled(a, ImVec2(a.x + (b.x - a.x) * frac, b.y), Col(ServerIsFull(s) ? COLOR_DANGER : COLOR_ACCENT), S(2));
		}
	}

	// hover actions
	if (hovered) {
		float bw = S(96);
		ImGui::SetCursorScreenPos(ImVec2(max.x - bw * 2 - S(18), pos.y + preview_h - ImGui::GetFrameHeight() - S(10)));
		if (AccentButton("Play", ImVec2(bw, 0))) {
			MUI_Browser_Join(s.address);
		}
		ImGui::SameLine(0, S(6));
		if (ImGui::Button("Spectate", ImVec2(bw, 0))) {
			MUI_Browser_Observe(s.address);
		}
	}
	ImGui::EndGroup();

	// double-click on the card (not on its buttons) joins
	if (hovered && !ImGui::IsAnyItemHovered() && ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left)) {
		MUI_Browser_Join(s.address);
	}
	ImGui::PopID();
}

void DrawQuickPlay()
{
	if (!BeginPage("##quickplay"))
	{
		EndPage();
		return;
	}

	static char selected_mode[24] = "";

	std::vector<const mui_server_t*> list;
	std::set<std::string> modes;

	int players_online = 0;

	// build list from available modes
	for (const mui_server_t& s : browser.servers)
	{
		if (s.proxy || s.ping < 0)
		{
			continue;
		}

		if (s.players > 0)
		{
			if (s.mode[0] != '\0')
			{
				modes.insert(ToUpper(s.mode));
			}

			if (selected_mode[0] == '\0' ||
				std::string(ToUpper(s.mode)) == selected_mode)
			{
				list.push_back(&s);
				players_online += s.players;
			}
		}
	}

	std::stable_sort(list.begin(), list.end(),[](const mui_server_t* a, const mui_server_t* b) { return a->ping < b->ping; });

	char subtitle[128];
	snprintf(subtitle, sizeof(subtitle), "%d servers with players  -  %d players online  -  closest first", (int)list.size(), players_online);

	BrowserHeader("Quick Play", subtitle);

	const mui_server_t* best = nullptr;

	if (!list.empty())
	{
		best = list.front();

		for (const mui_server_t* s : list)
		{
			if (!ServerIsFull(*s))
			{
				best = s;
				break;
			}
		}
	}

	if (best)
	{
		char label[160];

		snprintf(label, sizeof(label), "Play now: %s  (%s, %d ms)", best->map, best->mode, best->ping);

		if (AccentButton(label, ImVec2(0, S(36))))
		{
			MUI_Browser_Join(best->address);
		}
	}

	if (!modes.empty())
	{
		if (best)
		{
			ImGui::SameLine(0, S(6));
		}

		ImDrawList* dl = ImGui::GetWindowDrawList();

		std::vector<std::string> badge_modes;
		badge_modes.push_back("ALL");

		for (const std::string& mode : modes)
		{
			badge_modes.push_back(mode);
		}

		for (size_t i = 0; i < badge_modes.size(); ++i)
		{
			if (i > 0)
			{
				ImGui::SameLine(0, S(6));
			}

			const std::string& mode = badge_modes[i];
			const bool is_all = (mode == "ALL");
			const bool selected = is_all ? selected_mode[0] == '\0' : std::string(selected_mode) == mode;

			ImVec2 badge_size;

			{
				FontSize fs(FONT_SMALL);
				badge_size = ImGui::CalcTextSize(mode.c_str());
			}

			badge_size.x += S(14);
			badge_size.y += S(6);
			ImVec2 pos = ImGui::GetCursorScreenPos();
			
			ImGui::PushID(mode.c_str());
			
			bool clicked = ImGui::InvisibleButton("##mode", ImVec2(badge_size.x, S(36)));
			bool hovered = ImGui::IsItemHovered();
			pos.y += (S(36) - badge_size.y) * 0.5f;
			
			ImU32 bg = selected ? Col(COLOR_ACCENT) : Col(COLOR_ACCENT, hovered ? 0.9f : 0.55f);
			
			DrawBadge(dl, pos, mode.c_str(), bg, IM_COL32(20, 12, 6, 255));

			if (clicked)
			{
				if (is_all || selected)
				{
					selected_mode[0] = '\0';
				} else {
					snprintf(selected_mode, sizeof(selected_mode), "%s", mode.c_str());
				}
			}

			ImGui::PopID();
		}
	}

	ImGui::Spacing();

	ImGui::BeginChild("##cards", ImVec2(0, 0), ImGuiChildFlags_None, ImGuiWindowFlags_NoBackground);

	if (list.empty())
	{
		ImGui::Dummy(ImVec2(0, S(40)));
		FontSize fs(FONT_LARGE);

		if (browser.status.refreshing || !browser.have_snapshot)
		{
			TextDim("Looking for servers...");
		}
		else
		{
			if (selected_mode[0] == '\0')
			{
				TextDim("No servers with players right now. Try refreshing, or browse all servers.");
			}
			else
			{
				TextDim("No servers with players for this mode. Select ALL to see other servers.");
			}

			if (ImGui::Button("Browse servers"))
			{
				SetPage(MUI_PAGE_SERVERS);
			}
		}
	}
	else
	{
		float spacing = S(16);
		float avail = ImGui::GetContentRegionAvail().x;
		int columns = std::max(1, (int)((avail + spacing) / (S(300) + spacing)));
		float card_w = (avail - spacing * (columns - 1)) / columns;
		float card_h = card_w * 9.0f / 16.0f + S(78);

		for (size_t i = 0; i < list.size(); ++i)
		{
			if (i % columns != 0)
			{
				ImGui::SameLine(0, spacing);
			}

			QuickPlayCard(*list[i], card_w, card_h);

			if (i % columns == (size_t)columns - 1)
			{
				ImGui::Dummy(
					ImVec2(0, spacing - ImGui::GetStyle().ItemSpacing.y));
			}
		}
	}

	ImGui::EndChild();
	EndPage();
}

//=============================================================================
// servers
//=============================================================================

enum ServerColumn { COL_PING, COL_NAME, COL_MAP, COL_MODE, COL_PLAYERS, COL_ADDRESS };

bool ServerPassesFilter(const mui_server_t &s)
{
	if (s.proxy && !show_proxies) {
		return false;
	}
	if (hide_empty && s.players == 0) {
		return false;
	}
	if (hide_full && ServerIsFull(s)) {
		return false;
	}
	if (server_search[0]) {
		if (ContainsNoCase(s.name, server_search) || ContainsNoCase(s.map, server_search) || ContainsNoCase(s.address, server_search)
			|| ContainsNoCase(s.mode, server_search)) {
			return true;
		}
		for (int i = 0; i < s.player_count; i++) {
			if (ContainsNoCase(s.player[i].name, server_search)) {
				return true;
			}
		}
		return false;
	}
	return true;
}

void ServerDetails(const mui_server_t &s)
{
	ImDrawList *dl = ImGui::GetWindowDrawList();
	ImVec2 pos = ImGui::GetCursorScreenPos();
	float w = ImGui::GetContentRegionAvail().x;
	float h = std::min(w * 9.0f / 16.0f, S(220));

	DrawMapPreview(dl, s.map, pos, ImVec2(pos.x + w, pos.y + h), S(8), ImDrawFlags_RoundCornersAll, true);
	ImGui::Dummy(ImVec2(w, h));

	{
		FontSize fs(FONT_LARGE);
		ImGui::TextWrapped("%s", s.name);
	}
	TextDim("%s", s.address);
	ImGui::SameLine();
	if (ImGui::SmallButton("Copy")) {
		MUI_SetClipboard(s.address);
	}

	std::string mode = ToUpper(s.mode);
	Badge(mode.c_str(), COLOR_ACCENT, ImVec4(0.08f, 0.05f, 0.03f, 1));
	ImGui::SameLine();
	ImGui::Text("%s", s.map);
	if (s.status[0]) {
		ImGui::SameLine();
		TextDim("- %s", s.status);
	}

	char players[32];
	FormatPlayers(players, sizeof(players), s);
	TextDim("Players %s   Spectators %d/%d   Ping ", players, s.spectators, s.max_spectators);
	ImGui::SameLine(0, 0);
	ImGui::TextColored(PingColor(s.ping), "%d", s.ping);
	if (s.timelimit || s.fraglimit) {
		TextDim("Timelimit %d   Fraglimit %d", s.timelimit, s.fraglimit);
	}

	ImGui::Spacing();
	ServerActionButtons(s, true);
	ImGui::Spacing();
	ImGui::Separator();
	ImGui::Spacing();
	PlayerTable(s, "##details_players");
}

void DrawServers()
{
	if (!BeginPage("##servers")) {
		EndPage();
		return;
	}

	std::vector<const mui_server_t *> list;
	for (const mui_server_t &s : browser.servers) {
		if (ServerPassesFilter(s)) {
			list.push_back(&s);
		}
	}

	char subtitle[96];
	snprintf(subtitle, sizeof(subtitle), "%d of %d servers", (int)list.size(), (int)browser.servers.size());
	BrowserHeader("Servers", subtitle);

	// toolbar
	ImGui::SetNextItemWidth(S(280));
	ImGui::InputTextWithHint("##search", "Search servers, maps, players...", server_search, sizeof(server_search));
	ImGui::SameLine(0, S(18));
	ImGui::Checkbox("Hide empty", &hide_empty);
	ImGui::SameLine();
	ImGui::Checkbox("Hide full", &hide_full);
	ImGui::SameLine();
	ImGui::Checkbox("Proxies", &show_proxies);
	ImGui::SameLine(0, S(18));
	if (ImGui::Button("Add server...")) {
		add_server_address[0] = '\0';
		ImGui::OpenPopup("##addserver");
	}
	if (ImGui::BeginPopup("##addserver")) {
		ImGui::Text("Server address");
		ImGui::SetNextItemWidth(S(260));
		if (ImGui::IsWindowAppearing()) {
			ImGui::SetKeyboardFocusHere();
		}
		bool enter = ImGui::InputTextWithHint("##address", "host:port", add_server_address, sizeof(add_server_address), ImGuiInputTextFlags_EnterReturnsTrue);
		if ((AccentButton("Add") || enter) && add_server_address[0]) {
			MUI_Browser_AddServer(add_server_address);
			ImGui::CloseCurrentPopup();
		}
		ImGui::SameLine();
		if (ImGui::Button("Connect") && add_server_address[0]) {
			MUI_Browser_Join(add_server_address);
			ImGui::CloseCurrentPopup();
		}
		ImGui::EndPopup();
	}
	ImGui::Spacing();

	const mui_server_t *selected = FindServer(selected_server);
	float avail_w = ImGui::GetContentRegionAvail().x;
	bool side_by_side = avail_w > S(900);
	float details_w = side_by_side && selected ? std::max(S(340), avail_w * 0.32f) : 0;
	float table_h = side_by_side ? 0 : (selected ? ImGui::GetContentRegionAvail().y * 0.55f : 0);

	ImGui::BeginChild("##serverlist", ImVec2(details_w > 0 ? avail_w - details_w - S(16) : 0, table_h), ImGuiChildFlags_None, ImGuiWindowFlags_NoBackground);
	ImGuiTableFlags flags = ImGuiTableFlags_Sortable | ImGuiTableFlags_RowBg | ImGuiTableFlags_ScrollY | ImGuiTableFlags_Resizable
		| ImGuiTableFlags_BordersInnerH | ImGuiTableFlags_SizingStretchProp | ImGuiTableFlags_Hideable | ImGuiTableFlags_PadOuterX;
	if (ImGui::BeginTable("##servertable", 6, flags)) {
		ImGui::TableSetupScrollFreeze(0, 1);
		ImGui::TableSetupColumn("Ping", ImGuiTableColumnFlags_WidthFixed | ImGuiTableColumnFlags_DefaultSort, S(56), COL_PING);
		ImGui::TableSetupColumn("Name", ImGuiTableColumnFlags_WidthStretch, 4.0f, COL_NAME);
		ImGui::TableSetupColumn("Map", ImGuiTableColumnFlags_WidthStretch, 1.3f, COL_MAP);
		ImGui::TableSetupColumn("Mode", ImGuiTableColumnFlags_WidthFixed, S(64), COL_MODE);
		ImGui::TableSetupColumn("Players", ImGuiTableColumnFlags_WidthFixed | ImGuiTableColumnFlags_PreferSortDescending, S(72), COL_PLAYERS);
		ImGui::TableSetupColumn("Address", ImGuiTableColumnFlags_WidthStretch | ImGuiTableColumnFlags_DefaultHide, 1.6f, COL_ADDRESS);
		ImGui::TableHeadersRow();

		if (ImGuiTableSortSpecs *specs = ImGui::TableGetSortSpecs()) {
			if (specs->SpecsCount > 0) {
				const ImGuiTableColumnSortSpecs spec = specs->Specs[0];
				bool asc = spec.SortDirection == ImGuiSortDirection_Ascending;
				std::stable_sort(list.begin(), list.end(), [&spec, asc](const mui_server_t *a, const mui_server_t *b) {
					int cmp = 0;
					switch (spec.ColumnUserID) {
						case COL_PING: {
							// unreachable servers always last
							int pa = a->ping < 0 ? 100000 : a->ping, pb = b->ping < 0 ? 100000 : b->ping;
							if ((a->ping < 0) != (b->ping < 0)) {
								return a->ping >= 0;
							}
							cmp = pa - pb;
							break;
						}
						case COL_NAME:    cmp = CompareNoCase(a->name, b->name); break;
						case COL_MAP:     cmp = CompareNoCase(a->map, b->map); break;
						case COL_MODE:    cmp = CompareNoCase(a->mode, b->mode); break;
						case COL_PLAYERS: cmp = a->players - b->players; break;
						case COL_ADDRESS: cmp = CompareNoCase(a->address, b->address); break;
					}
					return asc ? cmp < 0 : cmp > 0;
				});
			}
		}

		if (list.empty()) {
			ImGui::TableNextRow(ImGuiTableRowFlags_None, S(40));
			ImGui::TableSetColumnIndex(COL_NAME);
			ImGui::AlignTextToFramePadding();
			TextDim(browser.status.refreshing || !browser.have_snapshot ? "Looking for servers..." : "No servers match the filters.");
		}

		ImGuiListClipper clipper;
		clipper.Begin((int)list.size());
		while (clipper.Step()) {
			for (int row = clipper.DisplayStart; row < clipper.DisplayEnd; row++) {
				const mui_server_t &s = *list[row];
				bool is_selected = selected_server == s.address;
				char players[32];

				ImGui::TableNextRow(ImGuiTableRowFlags_None, S(28));
				ImGui::PushID(s.address);

				ImGui::TableSetColumnIndex(COL_PING);
				if (TableRowSelectable("##row", is_selected, ImGuiSelectableFlags_AllowDoubleClick)) {
					selected_server = s.address;
					if (ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left)) {
						MUI_Browser_Join(s.address);
					}
				}
				if (ImGui::BeginPopupContextItem("##ctx")) {
					selected_server = s.address;
					if (ImGui::MenuItem("Join")) MUI_Browser_Join(s.address);
					if (ImGui::MenuItem("Spectate")) MUI_Browser_Observe(s.address);
					if (ImGui::MenuItem("Watch QTV", nullptr, false, s.has_qtv)) MUI_Browser_WatchQTV(s.address);
					ImGui::Separator();
					if (ImGui::MenuItem("Copy address")) MUI_SetClipboard(s.address);
					ImGui::EndPopup();
				}
				ImGui::SameLine(0, 0);
				ImGui::AlignTextToFramePadding();
				if (s.ping < 0) {
					TextDim("--");
				}
				else {
					ImGui::TextColored(PingColor(s.ping), "%d", s.ping);
				}

				ImGui::TableSetColumnIndex(COL_NAME);
				ImGui::AlignTextToFramePadding();
				if (s.players > 0) {
					ImGui::TextUnformatted(s.name);
				}
				else {
					TextDim("%s", s.name);
				}
				ImGui::TableSetColumnIndex(COL_MAP);
				ImGui::AlignTextToFramePadding();
				ImGui::TextUnformatted(s.map);
				ImGui::TableSetColumnIndex(COL_MODE);
				ImGui::AlignTextToFramePadding();
				TextDim("%s", s.mode);
				ImGui::TableSetColumnIndex(COL_PLAYERS);
				ImGui::AlignTextToFramePadding();
				FormatPlayers(players, sizeof(players), s);
				if (ServerIsFull(s)) {
					ImGui::TextColored(COLOR_DANGER, "%s", players);
				}
				else if (s.players > 0) {
					ImGui::TextColored(COLOR_ACCENT_HOVER, "%s", players);
				}
				else {
					TextDim("%s", players);
				}
				ImGui::TableSetColumnIndex(COL_ADDRESS);
				ImGui::AlignTextToFramePadding();
				TextDim("%s", s.address);

				ImGui::PopID();
			}
		}
		ImGui::EndTable();
	}
	ImGui::EndChild();

	if (selected) {
		if (side_by_side) {
			ImGui::SameLine(0, S(16));
		}
		ImGui::BeginChild("##serverdetails", ImVec2(0, 0), ImGuiChildFlags_Borders | ImGuiChildFlags_AlwaysUseWindowPadding);
		ServerDetails(*selected);
		ImGui::EndChild();
	}

	EndPage();
}

//=============================================================================
// watch
//=============================================================================

void RefreshDemos()
{
	if (!demo_dir_initialised) {
		// most installs keep demos in <gamedir>/demos
		std::vector<mui_file_t> probe(1);
		demo_dir_initialised = true;
		if (MUI_Demos_List("demos", probe.data(), 1) > 0) {
			demo_subdir = "demos";
		}
	}

	demo_files.resize(4096);
	int count = demo_path.empty() ? MUI_Demos_List(demo_subdir.c_str(), demo_files.data(), (int)demo_files.size())
		: MUI_Demos_ListPath(demo_path.c_str(), demo_files.data(), (int)demo_files.size());
	demo_files.resize(std::max(0, count));
	std::stable_sort(demo_files.begin(), demo_files.end(), [](const mui_file_t &a, const mui_file_t &b) {
		if (a.is_dir != b.is_dir) {
			return a.is_dir != 0;
		}
		if (a.is_dir) {
			return CompareNoCase(a.name, b.name) < 0;
		}
		return a.time > b.time;
	});
	demo_list_dirty = false;
}

void FormatSize(char *buf, size_t size, int bytes)
{
	if (bytes >= 1024 * 1024) {
		snprintf(buf, size, "%.1f MB", bytes / (1024.0 * 1024.0));
	}
	else {
		snprintf(buf, size, "%d KB", std::max(1, bytes / 1024));
	}
}

void FormatTime(char *buf, size_t size, int unix_time)
{
	time_t t = (time_t)unix_time;
	struct tm tm;

	if (unix_time <= 0) {
		snprintf(buf, size, "-");
		return;
	}
#ifdef _WIN32
	if (localtime_s(&tm, &t) != 0) {
#else
	if (!localtime_r(&t, &tm)) {
#endif
		snprintf(buf, size, "-");
		return;
	}
	strftime(buf, size, "%Y-%m-%d %H:%M", &tm);
}

void DrawDemos()
{
	if (!BeginPage("##demos_page", 1300)) {
		EndPage();
		return;
	}

	if (demo_list_dirty) {
		RefreshDemos();
	}

	ImGui::BeginChild("##demos", ImVec2(0, 0), ImGuiChildFlags_None, ImGuiWindowFlags_NoBackground);
	{
		float start_y = ImGui::GetCursorPosY();
		float right = ContentRight();
		SectionTitle("Demos", "Select a demo to play it");
		float end_y = ImGui::GetCursorPosY();
		ImGui::SetCursorPos(ImVec2(right - S(110), start_y + S(6)));
		if (ImGui::Button("Refresh", ImVec2(S(110), 0))) {
			demo_list_dirty = true;
		}
		ImGui::SetCursorPosY(end_y + S(6));

		// places: the Quake demo folder, the home folders and the drives
		auto open_path = [](const std::string &p) {
			demo_path = p;
			while (demo_path.size() > 3 && (demo_path.back() == '/' || demo_path.back() == '\\')) {
				demo_path.pop_back();
			}
			demo_list_dirty = true;
		};
		if (demo_path.empty() ? AccentButton("Quake") : ImGui::Button("Quake")) {
			demo_path.clear();
			demo_list_dirty = true;
		}
		std::string home = MUI_Demos_Home();
		if (!home.empty()) {
			ImGui::SameLine();
			if (ImGui::Button("Downloads")) {
				open_path(home + "/Downloads");
			}
			ImGui::SameLine();
			if (ImGui::Button("Desktop")) {
				open_path(home + "/Desktop");
			}
			ImGui::SameLine();
			if (ImGui::Button("Home")) {
				open_path(home);
			}
		}
		for (const char *d = MUI_Demos_Drives(); *d; d++) {
			char drive[8];
			snprintf(drive, sizeof(drive), "%c:", *d);
			ImGui::SameLine();
			if (ImGui::Button(drive)) {
				open_path(std::string(drive) + "/");
			}
		}
		static char path_input[512];
		ImGui::SameLine();
		ImGui::SetNextItemWidth(-FLT_MIN);
		if (ImGui::InputTextWithHint("##demopath", "Paste a folder path and press Enter", path_input, sizeof(path_input), ImGuiInputTextFlags_EnterReturnsTrue) && path_input[0]) {
			std::string p = path_input;
			for (char &c : p) {
				if (c == '\\') {
					c = '/';
				}
			}
			open_path(p);
			path_input[0] = 0;
		}

		// breadcrumb
		bool can_up = demo_path.empty() ? !demo_subdir.empty() : demo_path.size() > 3;
		if (can_up) {
			if (ImGui::SmallButton("Up")) {
				std::string &cur = demo_path.empty() ? demo_subdir : demo_path;
				size_t slash = cur.find_last_of('/');
				cur = slash == std::string::npos ? "" : cur.substr(0, slash);
				if (!demo_path.empty() && demo_path.size() == 2 && demo_path[1] == ':') {
					demo_path += "/";   // "C:" -> "C:/"
				}
				demo_list_dirty = true;
			}
			ImGui::SameLine();
		}
		if (!demo_path.empty()) {
			TextDim("%s", demo_path.c_str());
		}
		else {
			// the root is usually a long absolute path, its last component is enough
			const char *root = MUI_Demos_Root();
			const char *slash = strrchr(root, '/');
			TextDim("%s%s%s", slash && slash[1] ? slash + 1 : root, demo_subdir.empty() ? "" : "/", demo_subdir.c_str());
			ImGui::SetItemTooltip("%s", root);
		}

		static bool demo_with_viewer = true;
		float viewer_w = ImGui::CalcTextSize("Open in demo viewer").x + ImGui::GetFrameHeight() + S(24);
		ImGui::SetNextItemWidth(-viewer_w);
		ImGui::InputTextWithHint("##demosearch", "Filter demos...", demo_search, sizeof(demo_search));
		ImGui::SameLine();
		ImGui::Checkbox("Open in demo viewer", &demo_with_viewer);
		ImGui::SetItemTooltip("Play the demo with the kill list, timeline and minimap");
		ImGui::Spacing();

		ImGuiTableFlags flags = ImGuiTableFlags_RowBg | ImGuiTableFlags_ScrollY | ImGuiTableFlags_BordersInnerH | ImGuiTableFlags_SizingStretchProp
			| ImGuiTableFlags_PadOuterX;
		if (ImGui::BeginTable("##demotable", 3, flags)) {
			ImGui::TableSetupScrollFreeze(0, 1);
			ImGui::TableSetupColumn("Name", ImGuiTableColumnFlags_WidthStretch, 4.0f);
			ImGui::TableSetupColumn("Date", ImGuiTableColumnFlags_WidthFixed, ImGui::CalcTextSize("0000-00-00 00:00").x);
			ImGui::TableSetupColumn("Size", ImGuiTableColumnFlags_WidthFixed, ImGui::CalcTextSize("000.0 MB").x);
			ImGui::TableHeadersRow();

			std::string enter_dir;
			for (const mui_file_t &f : demo_files) {
				if (!f.is_dir && !ContainsNoCase(f.name, demo_search)) {
					continue;
				}

				ImGui::TableNextRow(ImGuiTableRowFlags_None, S(26));
				ImGui::TableSetColumnIndex(0);
				ImGui::PushID(f.name);
				char label[256];
				snprintf(label, sizeof(label), f.is_dir ? "%s/" : "%s", f.name);
				if (f.is_dir) {
					ImGui::PushStyleColor(ImGuiCol_Text, COLOR_ACCENT_HOVER);
				}
				if (TableRowSelectable(label, false)) {
					if (f.is_dir) {
						enter_dir = f.name;
					}
					else {
						if (demo_path.empty()) {
							MUI_Demos_Play(demo_subdir.c_str(), f.name);
						}
						else {
							MUI_Demos_PlayPath((demo_path + (demo_path.back() == '/' ? "" : "/") + f.name).c_str());
						}
						if (demo_with_viewer) {
							MUI_Viewer_OpenOnStart();
						}
					}
				}
				if (f.is_dir) {
					ImGui::PopStyleColor();
				}
				ImGui::PopID();

				if (!f.is_dir) {
					char buf[64];
					ImGui::TableSetColumnIndex(1);
					ImGui::AlignTextToFramePadding();
					FormatTime(buf, sizeof(buf), f.time);
					TextDim("%s", buf);
					ImGui::TableSetColumnIndex(2);
					ImGui::AlignTextToFramePadding();
					FormatSize(buf, sizeof(buf), f.size);
					TextDim("%s", buf);
				}
			}
			ImGui::EndTable();

			if (!enter_dir.empty()) {
				if (demo_path.empty()) {
					demo_subdir = demo_subdir.empty() ? enter_dir : demo_subdir + "/" + enter_dir;
				}
				else {
					demo_path += (demo_path.back() == '/' ? "" : "/") + enter_dir;
				}
				demo_list_dirty = true;
			}
		}
		if (demo_files.empty()) {
			TextDim("No demos here. Demos you record (or download) into this folder show up here.");
		}
	}
	ImGui::EndChild();

	EndPage();
}

//=============================================================================
// settings
//=============================================================================

const char *NumberFormat(float step)
{
	if (step >= 1.0f || step <= 0.0f) {
		return "%.0f";
	}
	if (step >= 0.1f) {
		return "%.1f";
	}
	return "%.2f";
}

bool ToggleSwitch(const char *id, bool *value)
{
	ImVec2 pos = ImGui::GetCursorScreenPos();
	float h = ImGui::GetFrameHeight() * 0.8f;
	float w = h * 1.9f;
	ImDrawList *dl = ImGui::GetWindowDrawList();

	ImGui::SetCursorScreenPos(ImVec2(pos.x, pos.y + (ImGui::GetFrameHeight() - h) * 0.5f));
	bool pressed = ImGui::InvisibleButton(id, ImVec2(w, h));
	if (pressed) {
		*value = !*value;
	}
	bool hovered = ImGui::IsItemHovered();
	ImVec2 p = ImGui::GetItemRectMin();

	ImU32 bg = *value ? Col(hovered ? COLOR_ACCENT_HOVER : COLOR_ACCENT) : (hovered ? IM_COL32(255, 255, 255, 50) : IM_COL32(255, 255, 255, 32));
	dl->AddRectFilled(p, ImVec2(p.x + w, p.y + h), bg, h * 0.5f);
	float r = h * 0.5f - S(3);
	float cx = *value ? p.x + w - h * 0.5f : p.x + h * 0.5f;
	dl->AddCircleFilled(ImVec2(cx, p.y + h * 0.5f), r, IM_COL32(245, 245, 245, 255));
	return pressed;
}

void ResetButton(int page, int index)
{
	if (!MUI_Settings_CanReset(page, index) || MUI_Settings_IsDefault(page, index)) {
		ImGui::Dummy(ImVec2(ImGui::GetFrameHeight(), ImGui::GetFrameHeight()));
		return;
	}
	ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0, 0, 0, 0));
	ImGui::PushStyleColor(ImGuiCol_Text, COLOR_TEXT_DIM);
	if (ImGui::Button("R##reset", ImVec2(ImGui::GetFrameHeight(), ImGui::GetFrameHeight()))) {
		MUI_Settings_Reset(page, index);
	}
	ImGui::PopStyleColor(2);
	ImGui::SetItemTooltip("Reset to default");
}

void OpenConfigPopup(ConfigPopup popup)
{
	config_popup = popup;
	config_popup_opening = true;
	config_files.resize(1024);
	int count = 0;
	if (popup == CONFIG_POPUP_IMPORT) {
		count = MUI_ListFiles(MUI_ConfigsDir(), "\\.(cfg|txt)$", config_files.data(), (int)config_files.size());
	}
	else if (popup == CONFIG_POPUP_SCRIPT) {
		count = MUI_ListFiles(MUI_ScriptsDir(), "\\.(cfg|txt)$", config_files.data(), (int)config_files.size());
	}
	config_files.resize(std::max(0, count));
	export_name[0] = '\0';
}

bool SafeFileName(const char *name)
{
	if (!name[0]) {
		return false;
	}
	for (const char *c = name; *c; c++) {
		if (!isalnum((unsigned char)*c) && *c != '_' && *c != '-' && *c != '.') {
			return false;
		}
	}
	return strstr(name, "..") == nullptr;
}

void DrawConfigPopups()
{
	const char *titles[] = { "", "Import config", "Export config", "Load script" };

	if (config_popup == CONFIG_POPUP_NONE) {
		return;
	}
	if (config_popup_opening) {
		ImGui::OpenPopup("##configpopup");
		config_popup_opening = false;
	}

	ImGuiIO &io = ImGui::GetIO();
	ImGui::SetNextWindowPos(ImVec2(io.DisplaySize.x * 0.5f, io.DisplaySize.y * 0.5f), ImGuiCond_Always, ImVec2(0.5f, 0.5f));
	ImGui::SetNextWindowSize(ImVec2(S(460), 0));
	if (ImGui::BeginPopupModal("##configpopup", nullptr, ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_AlwaysAutoResize)) {
		SectionTitle(titles[config_popup]);
		ImGui::Spacing();

		if (config_popup == CONFIG_POPUP_EXPORT) {
			ImGui::Text("File name");
			ImGui::SetNextItemWidth(-FLT_MIN);
			if (ImGui::IsWindowAppearing()) {
				ImGui::SetKeyboardFocusHere();
			}
			bool enter = ImGui::InputTextWithHint("##exportname", "myconfig.cfg", export_name, sizeof(export_name), ImGuiInputTextFlags_EnterReturnsTrue);
			bool valid = SafeFileName(export_name);
			ImGui::Spacing();
			ImGui::BeginDisabled(!valid);
			if (AccentButton("Export") || (enter && valid)) {
				char cmd[192];
				snprintf(cmd, sizeof(cmd), "cfg_save \"%s\"", export_name);
				MUI_Command(cmd);
				ImGui::CloseCurrentPopup();
				config_popup = CONFIG_POPUP_NONE;
			}
			ImGui::EndDisabled();
			ImGui::SameLine();
		}
		else {
			TextDim("%s", config_popup == CONFIG_POPUP_IMPORT ? MUI_ConfigsDir() : MUI_ScriptsDir());
			ImGui::BeginChild("##files", ImVec2(0, S(260)), ImGuiChildFlags_Borders);
			if (config_files.empty()) {
				TextDim("No files found.");
			}
			for (const mui_file_t &f : config_files) {
				if (ImGui::Selectable(f.name)) {
					char cmd[256];
					if (config_popup == CONFIG_POPUP_IMPORT) {
						snprintf(cmd, sizeof(cmd), "cfg_load \"%s\"", f.name);
					}
					else {
						snprintf(cmd, sizeof(cmd), "exec \"cfg/%s\"", f.name);
					}
					MUI_Command(cmd);
					ImGui::CloseCurrentPopup();
					config_popup = CONFIG_POPUP_NONE;
				}
			}
			ImGui::EndChild();
			ImGui::Spacing();
		}

		if (ImGui::Button("Cancel") || ImGui::IsKeyPressed(ImGuiKey_Escape, false)) {
			ImGui::CloseCurrentPopup();
			config_popup = CONFIG_POPUP_NONE;
		}
		ImGui::EndPopup();
	}
	else {
		config_popup = CONFIG_POPUP_NONE;
	}
}

void SettingControl(int page, int index, const mui_setting_info_t &info)
{
	float control_w = ImGui::GetContentRegionAvail().x;

	switch (info.type) {
		case MUI_SETTING_BOOL: {
			bool v = MUI_Settings_GetValue(page, index) != 0;
			if (ToggleSwitch("##bool", &v)) {
				MUI_Settings_SetValue(page, index, v ? 1.0f : 0.0f);
			}
			break;
		}
		case MUI_SETTING_NUMBER:
		case MUI_SETTING_INTNUMBER: {
			float v = MUI_Settings_GetValue(page, index);
			float shown = std::max(info.min, std::min(info.max, v));
			ImGui::SetNextItemWidth(control_w);
			if (ImGui::SliderFloat("##num", &shown, info.min, info.max, NumberFormat(info.step), ImGuiSliderFlags_AlwaysClamp)) {
				if (info.step > 0) {
					shown = info.min + roundf((shown - info.min) / info.step) * info.step;
				}
				if (shown != v) {
					MUI_Settings_SetValue(page, index, shown);
				}
			}
			if (v < info.min || v > info.max) {
				ImGui::SetItemTooltip("Current value: %g (outside the slider's range)", v);
			}
			break;
		}
		case MUI_SETTING_NAMED:
		case MUI_SETTING_ENUM:
		case MUI_SETTING_COLOR: {
			int option = MUI_Settings_GetOption(page, index);
			char preview[96];
			if (option < 0 && info.type == MUI_SETTING_COLOR) {
				snprintf(preview, sizeof(preview), "off");
			}
			else {
				snprintf(preview, sizeof(preview), "%s", MUI_Settings_OptionName(page, index, option));
			}

			if (info.type == MUI_SETTING_COLOR && option >= 0) {
				unsigned int rgb = MUI_Settings_PlayerColor(option);
				ImVec2 p = ImGui::GetCursorScreenPos();
				float h = ImGui::GetFrameHeight();
				ImGui::GetWindowDrawList()->AddRectFilled(ImVec2(p.x, p.y + S(3)), ImVec2(p.x + h, p.y + h - S(3)),
					IM_COL32((rgb >> 16) & 255, (rgb >> 8) & 255, rgb & 255, 255), S(4));
				ImGui::Dummy(ImVec2(h, h));
				ImGui::SameLine();
				control_w -= h + ImGui::GetStyle().ItemSpacing.x;
			}

			ImGui::SetNextItemWidth(control_w);
			if (ImGui::BeginCombo("##combo", preview, ImGuiComboFlags_HeightLarge)) {
				for (int i = 0; i < info.option_count; i++) {
					ImGui::PushID(i);
					if (info.type == MUI_SETTING_COLOR) {
						unsigned int rgb = MUI_Settings_PlayerColor(i);
						ImGui::ColorButton("##swatch", ImVec4(((rgb >> 16) & 255) / 255.0f, ((rgb >> 8) & 255) / 255.0f, (rgb & 255) / 255.0f, 1),
							ImGuiColorEditFlags_NoTooltip | ImGuiColorEditFlags_NoBorder, ImVec2(ImGui::GetTextLineHeight(), ImGui::GetTextLineHeight()));
						ImGui::SameLine();
					}
					if (ImGui::Selectable(MUI_Settings_OptionName(page, index, i), i == option)) {
						MUI_Settings_SetOption(page, index, i);
					}
					if (i == option) {
						ImGui::SetItemDefaultFocus();
					}
					ImGui::PopID();
				}
				ImGui::EndCombo();
			}
			break;
		}
		case MUI_SETTING_CUSTOM: {
			float arrow = ImGui::GetFrameHeight();
			if (ImGui::Button("<", ImVec2(arrow, 0))) {
				MUI_Settings_CustomToggle(page, index, true);
			}
			ImGui::SameLine(0, S(4));
			if (ImGui::Button(MUI_Settings_CustomValue(page, index), ImVec2(control_w - arrow * 2 - S(8), 0))) {
				MUI_Settings_CustomToggle(page, index, false);
			}
			ImGui::SameLine(0, S(4));
			if (ImGui::Button(">", ImVec2(arrow, 0))) {
				MUI_Settings_CustomToggle(page, index, false);
			}
			break;
		}
		case MUI_SETTING_ACTION: {
			if (ImGui::Button(info.label, ImVec2(control_w, 0))) {
				switch (info.action) {
					case MUI_ACTION_IMPORT_CONFIG: OpenConfigPopup(CONFIG_POPUP_IMPORT); break;
					case MUI_ACTION_EXPORT_CONFIG: OpenConfigPopup(CONFIG_POPUP_EXPORT); break;
					case MUI_ACTION_LOAD_SCRIPT:   OpenConfigPopup(CONFIG_POPUP_SCRIPT); break;
					default:                       MUI_Settings_Action(page, index); break;
				}
			}
			break;
		}
		case MUI_SETTING_STRING:
		case MUI_SETTING_SKIN: {
			ImGuiID id = ImGui::GetID("##str");
			char temp[512];
			char *buffer = temp;
			if (id == string_edit_id) {
				buffer = string_edit_buffer;
			}
			else {
				snprintf(temp, sizeof(temp), "%s", MUI_Settings_GetString(page, index));
			}
			ImGui::SetNextItemWidth(control_w);
			ImGui::InputText("##str", buffer, sizeof(temp));
			if (ImGui::IsItemActivated()) {
				snprintf(string_edit_buffer, sizeof(string_edit_buffer), "%s", buffer);
				string_edit_id = id;
			}
			if (ImGui::IsItemDeactivated()) {
				if (ImGui::IsItemDeactivatedAfterEdit()) {
					MUI_Settings_SetString(page, index, string_edit_buffer);
				}
				string_edit_id = 0;
			}
			break;
		}
		case MUI_SETTING_BIND: {
			char key1[32], key2[32];
			MUI_Settings_BindKeys(page, index, key1, key2, sizeof(key1));
			char label[96];
			if (key1[0] && key2[0]) {
				snprintf(label, sizeof(label), "%s  or  %s", key1, key2);
			}
			else if (key1[0]) {
				snprintf(label, sizeof(label), "%s", key1);
			}
			else {
				snprintf(label, sizeof(label), "not bound");
			}
			float clear_w = ImGui::GetFrameHeight();
			if (!key1[0]) {
				ImGui::PushStyleColor(ImGuiCol_Text, COLOR_TEXT_DIM);
			}
			if (ImGui::Button(label, ImVec2(control_w - clear_w - S(4), 0))) {
				binding_label = info.label;
				MUI_Settings_StartBinding(page, index);
			}
			if (!key1[0]) {
				ImGui::PopStyleColor();
			}
			ImGui::SetItemTooltip("Click, then press the key to bind");
			ImGui::SameLine(0, S(4));
			ImGui::BeginDisabled(!key1[0]);
			if (ImGui::Button("X##unbind", ImVec2(clear_w, 0))) {
				MUI_Settings_Unbind(page, index);
			}
			ImGui::EndDisabled();
			ImGui::SetItemTooltip("Remove binding");
			break;
		}
		default:
			break;
	}
}

bool SettingVisible(const mui_setting_info_t &info, bool advanced, const char *filter)
{
	if (info.type == MUI_SETTING_IGNORED || !info.available) {
		return false;
	}
	// the menu has its own switch for this one
	if (info.variable && !strcmp(info.variable, "menu_advanced")) {
		return false;
	}
	if (filter && filter[0]) {
		return info.type != MUI_SETTING_SEPARATOR && (ContainsNoCase(info.label, filter) || (info.variable && ContainsNoCase(info.variable, filter)));
	}
	return advanced || !info.advanced;
}

// Draws the settings of a page, returns the number of settings shown.
int DrawSettingsList(int page, const char *filter, bool show_page_name)
{
	bool advanced = MUI_Settings_Advanced() != 0;
	int count = MUI_Settings_Count(page);
	int shown = 0;
	bool table_open = false;
	float label_w = std::max(S(200), ImGui::GetContentRegionAvail().x * 0.42f);

	ImGui::PushID(page);
	for (int i = 0; i < count; i++) {
		mui_setting_info_t info;
		MUI_Settings_Info(page, i, &info);
		if (!SettingVisible(info, advanced, filter)) {
			continue;
		}

		if (info.type == MUI_SETTING_SEPARATOR) {
			if (table_open) {
				ImGui::EndTable();
				table_open = false;
			}
			ImGui::Dummy(ImVec2(0, S(10)));
			{
				FontSize fs(FONT_LARGE);
				ImGui::TextUnformatted(info.label);
			}
			ImVec2 p = ImGui::GetCursorScreenPos();
			ImGui::GetWindowDrawList()->AddRectFilled(ImVec2(p.x, p.y - S(2)), ImVec2(p.x + S(36), p.y + S(1)), Col(COLOR_ACCENT), S(1));
			ImGui::Dummy(ImVec2(0, S(4)));
			continue;
		}

		if (shown == 0 && show_page_name) {
			FontSize fs(FONT_LARGE);
			ImGui::TextColored(COLOR_ACCENT_HOVER, "%s", MUI_Settings_PageName(page));
		}

		if (!table_open) {
			table_open = ImGui::BeginTable("##settings", 3, ImGuiTableFlags_SizingFixedFit | ImGuiTableFlags_RowBg | ImGuiTableFlags_PadOuterX);
			if (!table_open) {
				continue;
			}
			ImGui::TableSetupColumn("label", ImGuiTableColumnFlags_WidthFixed, label_w);
			ImGui::TableSetupColumn("control", ImGuiTableColumnFlags_WidthStretch);
			ImGui::TableSetupColumn("reset", ImGuiTableColumnFlags_WidthFixed, ImGui::GetFrameHeight());
		}

		ImGui::PushID(i);
		ImGui::TableNextRow(ImGuiTableRowFlags_None, ImGui::GetFrameHeight() + S(6));
		ImGui::TableSetColumnIndex(0);
		ImGui::AlignTextToFramePadding();
		if (info.type != MUI_SETTING_ACTION) {
			ImGui::TextUnformatted(info.label);
			if (info.description || info.variable) {
				if (ImGui::BeginItemTooltip()) {
					ImGui::PushTextWrapPos(S(360));
					if (info.description) {
						ImGui::TextUnformatted(info.description);
					}
					if (info.variable) {
						TextDim("%s", info.variable);
					}
					ImGui::PopTextWrapPos();
					ImGui::EndTooltip();
				}
			}
		}
		else if (info.description) {
			// actions: the button carries the label, the description goes on the left (may be cut)
			TextDim("%s", info.description);
			ImGui::SetItemTooltip("%s", info.description);
		}
		ImGui::TableSetColumnIndex(1);
		SettingControl(page, i, info);
		ImGui::TableSetColumnIndex(2);
		ResetButton(page, i);
		ImGui::PopID();
		shown++;
	}
	if (table_open) {
		ImGui::EndTable();
	}
	ImGui::PopID();

	return shown;
}

void DrawSettings()
{
	if (!BeginPage("##settings", 1500)) {
		EndPage();
		return;
	}

	int pages = MUI_Settings_PageCount();
	settings_page = std::max(0, std::min(settings_page, pages - 1));

	// navigation
	ImGui::BeginChild("##settingsnav", ImVec2(S(230), 0), ImGuiChildFlags_None, ImGuiWindowFlags_NoBackground);
	SectionTitle("Settings");
	ImGui::Spacing();
	ImGui::SetNextItemWidth(-FLT_MIN);
	ImGui::InputTextWithHint("##settingsearch", "Search settings...", settings_search, sizeof(settings_search));
	ImGui::Spacing();
	{
		FontSize fs(FONT_LARGE);
		for (int i = 0; i < pages; i++) {
			bool selected = i == settings_page && !settings_search[0];
			const char *label = MUI_Settings_PageName(i);
			ImVec2 text_pos = ImGui::GetCursorScreenPos();
			ImGui::PushID(i);
			if (ImGui::Selectable("##category", selected, 0, ImVec2(0, S(36)))) {
				settings_page = i;
				settings_search[0] = '\0';
			}
			// Inset the label while keeping the whole category row clickable.
			text_pos.x += ImGui::GetStyle().FramePadding.x;
			text_pos.y += (S(36) - ImGui::GetTextLineHeight()) * 0.5f;
			ImGui::GetWindowDrawList()->AddText(text_pos, ImGui::GetColorU32(ImGuiCol_Text), label);
			ImGui::PopID();
		}
	}

	ImGui::SetCursorPosY(std::max(ImGui::GetCursorPosY() + S(20), ImGui::GetWindowHeight() - ImGui::GetFrameHeight() * 2 - S(16)));
	ImGui::Separator();
	bool advanced = MUI_Settings_Advanced() != 0;
	if (ToggleSwitch("##advanced", &advanced)) {
		MUI_Settings_SetAdvanced(advanced);
	}
	ImGui::SameLine();
	ImGui::AlignTextToFramePadding();
	ImGui::TextUnformatted("Advanced options");
	ImGui::EndChild();

	ImGui::SameLine(0, S(24));

	// content
	ImGui::BeginChild("##settingscontent", ImVec2(0, 0), ImGuiChildFlags_None, ImGuiWindowFlags_NoBackground);
	if (settings_search[0]) {
		int total = 0;
		for (int p = 0; p < pages; p++) {
			total += DrawSettingsList(p, settings_search, true);
		}
		if (total == 0) {
			TextDim("No settings match \"%s\".", settings_search);
		}
	}
	else {
		DrawSettingsList(settings_page, nullptr, false);
	}
	ImGui::Dummy(ImVec2(0, S(20)));
	ImGui::EndChild();

	EndPage();

	DrawConfigPopups();
}

void DrawBindingOverlay()
{
	if (!MUI_Settings_IsBinding()) {
		return;
	}

	ImGuiIO &io = ImGui::GetIO();
	ImDrawList *dl = ImGui::GetForegroundDrawList();
	dl->AddRectFilled(ImVec2(0, 0), io.DisplaySize, IM_COL32(0, 0, 0, 170));

	char text[160];
	snprintf(text, sizeof(text), "Press a key for \"%s\"", binding_label);
	float size = S(FONT_TITLE);
	ImVec2 ts = backend.font->CalcTextSizeA(size, FLT_MAX, 0, text);
	dl->AddText(backend.font, size, ImVec2((io.DisplaySize.x - ts.x) * 0.5f, io.DisplaySize.y * 0.5f - ts.y), Col(COLOR_TEXT), text);
	const char *hint = "Escape to cancel";
	float hint_size = S(FONT_BODY);
	ImVec2 hs = backend.font->CalcTextSizeA(hint_size, FLT_MAX, 0, hint);
	dl->AddText(backend.font, hint_size, ImVec2((io.DisplaySize.x - hs.x) * 0.5f, io.DisplaySize.y * 0.5f + S(12)), Col(COLOR_TEXT_DIM), hint);
}

//=============================================================================
// quit
//=============================================================================

void DrawQuit()
{
	ImGuiIO &io = ImGui::GetIO();
	ImGui::GetBackgroundDrawList()->AddRectFilled(ImVec2(0, TopBarHeight()), io.DisplaySize, IM_COL32(0, 0, 0, 120));

	ImGui::SetNextWindowPos(ImVec2(io.DisplaySize.x * 0.5f, io.DisplaySize.y * 0.5f), ImGuiCond_Always, ImVec2(0.5f, 0.5f));
	ImGui::SetNextWindowSize(ImVec2(S(440), 0));
	ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(S(30), S(26)));
	ImGui::Begin("##quit", nullptr, ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_AlwaysAutoResize);
	ImGui::PopStyleVar();

	SectionTitle("Quit unezQuake?");
	ImGui::Spacing();
	if (client.connected && !client.demoplayback) {
		TextDim("You will be disconnected from %s.", client.server);
	}
	else {
		TextDim("See you next time.");
	}
	ImGui::Dummy(ImVec2(0, S(14)));

	float bw = (ImGui::GetContentRegionAvail().x - ImGui::GetStyle().ItemSpacing.x) * 0.5f;
	if (DangerButton("Quit", ImVec2(bw, S(38))) || ImGui::IsKeyPressed(ImGuiKey_Enter, false) || ImGui::IsKeyPressed(ImGuiKey_Y, false)) {
		MUI_Quit();
	}
	ImGui::SameLine();
	if (ImGui::Button("Cancel", ImVec2(bw, S(38))) || ImGui::IsKeyPressed(ImGuiKey_N, false)) {
		if (!MUI_ReturnToExternalMenu()) {
			SetPage(MUI_PAGE_HOME);
		}
	}
	ImGui::End();
}

//=============================================================================
// home
//=============================================================================

// ponytail: hand-written from CHANGELOG.md/git log, update on release (CHANGELOG.md is not shipped with the client)
enum NewsTag { NEWS_NEW, NEWS_CHANGED, NEWS_FIX };

struct NewsItem {
	NewsTag tag;
	const char *text;
};

// the first NEWS_HIGHLIGHTS items are shown while the card is not expanded
const NewsItem NEWS_ITEMS[] = {
	{ NEWS_NEW,     "Sessions: stay connected to up to nine servers in one window (session 2, session 1, session_list)" },
	{ NEWS_NEW,     "Redesigned menu with Quick Play, server browser, demos and searchable settings (credit Bance)" },
	{ NEWS_NEW,     "cl_ping replaces cl_delay_packet and delays both incoming and outgoing packets" },
	{ NEWS_NEW,     "Chat emoticons (cl_emoticons) and extra player and team colors" },
	{ NEWS_NEW,     "Player names on Quick Play cards" },
	{ NEWS_NEW,     "menu_classic 1 brings back the classic menu" },
	{ NEWS_CHANGED, "Session hotkeys reworked, Ctrl+number shortcuts removed" },
	{ NEWS_CHANGED, "Cursor position is shared across sessions" },
	{ NEWS_FIX,     "Windows sessions no longer couple rendering to input, fullscreen Alt+Tab minimizes safely" },
	{ NEWS_FIX,     "HUD status-bar redraw, auto-HUD backups and finale visibility" },
	{ NEWS_FIX,     "Stale menu state no longer hides the HUD" },
	{ NEWS_FIX,     "AppImage session startup with bundled glibc" },
	{ NEWS_FIX,     "Shift+Esc opens the console when tilde does not work" },
	{ NEWS_FIX,     "1024-byte serverinfo support" },
	{ NEWS_FIX,     "LG animation at high pings" },
	{ NEWS_FIX,     "Various sound prediction issues" },
};
const int NEWS_HIGHLIGHTS = 4;

bool news_expanded = false;

void NewsBadge(NewsTag tag)
{
	static const ImVec4 colors[] = {
		COLOR_GOOD,                           // NEW
		COLOR_ACCENT,                         // CHANGED
		ImVec4(0.38f, 0.62f, 0.96f, 1.00f),   // FIX
	};
	static const char *labels[] = { "NEW", "CHANGED", "FIX" };
	const ImVec4 &c = colors[tag];

	FontSize fs(12.0f);
	Badge(labels[tag], ImVec4(c.x, c.y, c.z, 0.18f), c);
}

void DrawNewsCard()
{
	ImGuiIO &io = ImGui::GetIO();
	float width = S(news_expanded ? 460.0f : 320.0f), pad = S(18);
	float top = TopBarHeight() + S(22);
	int count = news_expanded ? IM_ARRAYSIZE(NEWS_ITEMS) : NEWS_HIGHLIGHTS;

	if (!MUI_ShowNews()) {
		return;
	}

	ImGui::SetNextWindowPos(ImVec2(io.DisplaySize.x - width - S(28), top));
	ImGui::SetNextWindowSizeConstraints(ImVec2(width, 0), ImVec2(width, io.DisplaySize.y - top - S(120)));
	ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(pad, S(18)));
	if (ImGui::Begin("##news", nullptr, ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoMove |
		ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_AlwaysAutoResize)) {
		float button = ImGui::GetFrameHeight();

		{
			FontSize fs(FONT_LARGE, backend.font_bold);
			ImGui::TextUnformatted("What's new");
		}
		{
			// bold product name and dim version on one baseline
			float size = S(FONT_SMALL);
			ImVec2 pos = ImGui::GetCursorScreenPos();
			ImVec2 name = backend.font_bold->CalcTextSizeA(size, FLT_MAX, 0, "unezQuake ");
			ImDrawList *dl = ImGui::GetWindowDrawList();
			dl->AddText(backend.font_bold, size, pos, Col(COLOR_TEXT), "unezQuake ");
			dl->AddText(backend.font, size, ImVec2(pos.x + name.x, pos.y), Col(COLOR_TEXT_DIM), MUI_Version());
			ImGui::Dummy(ImVec2(name.x, name.y));
		}
		// close, top right of the card; sets menu_news 0
		ImGui::SetCursorPos(ImVec2(width - pad - button, S(18)));
		if (ImGui::Button("x", ImVec2(button, button))) {
			MUI_SetShowNews(false);
		}
		ImGui::Spacing();

		if (ImGui::BeginTable("##newsitems", 2, ImGuiTableFlags_None)) {
			ImGui::TableSetupColumn("tag", ImGuiTableColumnFlags_WidthFixed, S(news_expanded ? 70.0f : 44.0f));
			ImGui::TableSetupColumn("text", ImGuiTableColumnFlags_WidthStretch);
			for (int i = 0; i < count; i++) {
				ImGui::TableNextRow(ImGuiTableRowFlags_None, S(24));
				ImGui::TableSetColumnIndex(0);
				NewsBadge(NEWS_ITEMS[i].tag);
				ImGui::TableSetColumnIndex(1);
				FontSize fs(FONT_SMALL);
				ImGui::TextWrapped("%s", NEWS_ITEMS[i].text);
			}
			ImGui::EndTable();
		}

		ImGui::Spacing();
		ImGui::PushStyleColor(ImGuiCol_Text, COLOR_ACCENT);
		{
			FontSize fs(FONT_SMALL);
			if (ImGui::Selectable(news_expanded ? "Show less" : "Show all changes", false, 0, ImGui::CalcTextSize("Show all changes"))) {
				news_expanded = !news_expanded;
			}
		}
		ImGui::PopStyleColor();
	}
	ImGui::End();
	ImGui::PopStyleVar();
}

void DrawHome()
{
	ImGuiIO &io = ImGui::GetIO();
	ImDrawList *dl = ImGui::GetBackgroundDrawList();

	DrawNewsCard();

	if (!client.background_scene) {
		return;
	}

	// cinematic caption: name of the background map
	std::string map = ToUpper(client.scene_map);
	float big = S(FONT_HUGE);
	ImVec2 ts = backend.font_bold->CalcTextSizeA(big, FLT_MAX, 0, map.c_str());
	float margin = S(40);
	dl->AddRectFilledMultiColor(ImVec2(0, io.DisplaySize.y * 0.70f), io.DisplaySize,
		IM_COL32(0, 0, 0, 0), IM_COL32(0, 0, 0, 0), IM_COL32(0, 0, 0, 150), IM_COL32(0, 0, 0, 150));
	dl->AddText(backend.font_bold, big, ImVec2(margin, io.DisplaySize.y - margin - ts.y - S(24)), IM_COL32(255, 255, 255, 150), map.c_str());

	const char *hint = "Pick Quick Play to jump into a game    ~  console";
	float small = S(FONT_SMALL);
	dl->AddText(backend.font, small, ImVec2(margin + S(2), io.DisplaySize.y - margin - small), Col(COLOR_TEXT_DIM), hint);
}

//=============================================================================
// demo viewer
//=============================================================================

struct ViewerCache {
	unsigned int map_revision = 0;
	std::vector<int> poly_order;       // floors sorted bottom to top
	std::vector<ImVec2> points;
	int filter_slot = -1;              // kill list: -1 everyone, otherwise a player slot
	bool collapsed = false;            // side panel shrunk to the minimap only
	bool hidden = false;               // everything hidden, one button brings it back
	bool bar_hidden = false;           // transport bar fully hidden, one small button brings it back
	bool bar_small = false;            // transport bar without the kill icons
	bool items_power = true;           // timeline shows quad / pent / ring
	// broadcast HUD (QHLAN look), each piece switched on by its button; single view only
	bool broadcast = false;
	int bc_panel = 1;                  // broadcast window: 0 never (binds only), 1 shows on mouse move, 2 always
            // broadcast mode: HUD + director instead of timeline and panel
	bool hud_score = false, hud_clock = false, hud_feed = false, hud_team = false;
	bool hud_heat = false;             // heatmap on the broadcast minimap
	bool hud_map = false;              // minimap in a corner (2D or 3D, as set)
	bool hud_stats = false, hud_weapons = false, hud_ammo = false, hud_powerup = false, hud_pov = false;
	// 3D minimap: tilted view, right-drag turns it, wheel tilts it
	bool map3d = false;
	float map_yaw = 35.0f, map_tilt = 55.0f;
	bool map_dragging = false, map_dragged = false;
	bool map_walls = true;             // 3D: translucent walls
	bool order3d_walls = false;
	std::vector<int> poly_order3d;
	float order3d_yaw = -1000, order3d_tilt = -1000;
	unsigned int order3d_rev = 0;
	std::vector<float> heat_z;         // average height per heat cell (3D)
	bool items_armor = false;          // timeline also shows RA / YA / mega (busier)
	// heatmap: 0 off, 1 everyone, 2 / 3 first / second team, 100 + slot one player
	int heat_mode = 0;
	bool heat_until_now = true;
	std::vector<float> heat;
	int heat_w = 0, heat_h = 0;
	float heat_max = 0;
	int heat_key_mode = -1, heat_key_samples = -1;
	unsigned int heat_key_map = 0;
	bool heat_key_until = false;
	double heat_key_time = -1;
	char filter_name[32] = "";
	bool dragging = false;
	double drag_time = 0;
};
ViewerCache viewer;

ImU32 PaletteU32(int index, float alpha = 1.0f)
{
	unsigned int c = MUI_PaletteColor(index);
	return IM_COL32((c >> 16) & 255, (c >> 8) & 255, c & 255, (int)(255 * alpha));
}

double viewer_clock_offset;   // match start in demo seconds: times show the match clock

void FormatDemoTime(char *buf, size_t size, double t)
{
	t -= viewer_clock_offset;
	int s = (int)fabs(t);
	snprintf(buf, size, "%s%d:%02d", t < -0.5 ? "-" : "", s / 60, s % 60);
}

const char *KillVerb(const mui_viewer_kill_t &k)
{
	switch (k.type) {
		case MUI_KILL_TEAMKILL: return "teamkilled";
		case MUI_KILL_SUICIDE:  return "suicide";
		case MUI_KILL_DEATH:    return "died";
		default:                return "killed";
	}
}

static const char *va_imgui(const char *fmt, ...)
{
	static char buf[128];
	va_list ap;
	va_start(ap, fmt);
	vsnprintf(buf, sizeof(buf), fmt, ap);
	va_end(ap);
	return buf;
}

void ViewerJumpToKill(const mui_viewer_kill_t &k)
{
	int follow = k.killer_slot >= 0 ? k.killer_slot : k.victim_slot;
	// lock the camera first: a rewind keeps the player being tracked
	MUI_Viewer_Track(follow);
	MUI_Viewer_Seek(k.time - 3.0);
}

bool ViewerKillMatches(const mui_viewer_kill_t &k)
{
	return viewer.filter_slot < 0 || !strcmp(k.killer, viewer.filter_name) || !strcmp(k.victim, viewer.filter_name);
}

// Top-down floors of the map, shaded by height, with the players on top.
ImU32 PowerupColor(int powerups, float alpha);

bool HeatSlotMatches(int mode, int slot, const mui_viewer_player_t *players, int player_count)
{
	if (mode == 1) {
		return true;
	}
	if (mode >= 100) {
		return slot == mode - 100;
	}
	char team_a[32], team_b[32], plain[32];
	if (!MUI_Viewer_Teams(team_a, team_b, sizeof(team_a))) {
		return false;
	}
	MUI_PlainText(plain, mode == 2 ? team_a : team_b, sizeof(plain));
	for (int i = 0; i < player_count; i++) {
		if (players[i].slot == slot) {
			return !strcmp(players[i].team, plain);
		}
	}
	return false;
}

// Density of alive player positions on a grid over the map, blurred, drawn
// blue (rare) to red (often) between the floors and the player dots.
template <typename Project>
void DrawViewerHeat(ImDrawList *dl, const mui_viewer_map_t *map, const mui_viewer_status_t &st,
	const mui_viewer_player_t *players, int player_count, Project project, float scale)
{
	if (viewer.heat_mode == 0) {
		return;
	}
	// a player picked in the kill list filter narrows the heatmap to that player too
	int mode = viewer.filter_slot >= 0 ? 100 + viewer.filter_slot : viewer.heat_mode;
	int count = 0;
	const mui_viewer_sample_t *samples = MUI_Viewer_Samples(&count);
	if (!samples || count == 0) {
		return;
	}

	float span_x = std::max(1.0f, map->maxs[0] - map->mins[0]);
	float span_y = std::max(1.0f, map->maxs[1] - map->mins[1]);
	float cell = std::max(span_x, span_y) / 96.0f;
	// new samples arrive every frame during playback: refresh for them at most once a second
	static double heat_built_at = 0;
	bool more_samples = viewer.heat_key_samples != count && ImGui::GetTime() - heat_built_at > 1.0;
	bool rebuild = viewer.heat_key_mode != mode || more_samples || (viewer.heat_key_samples > count)
		|| viewer.heat_key_map != map->revision || viewer.heat_key_until != viewer.heat_until_now
		|| (viewer.heat_until_now && fabs(st.time - viewer.heat_key_time) > 1.0);
	if (rebuild) {
		heat_built_at = ImGui::GetTime();
		viewer.heat_key_mode = mode;
		viewer.heat_key_samples = count;
		viewer.heat_key_map = map->revision;
		viewer.heat_key_until = viewer.heat_until_now;
		viewer.heat_key_time = st.time;
		viewer.heat_w = (int)(span_x / cell) + 1;
		viewer.heat_h = (int)(span_y / cell) + 1;
		std::vector<float> raw(viewer.heat_w * viewer.heat_h, 0.0f);
		std::vector<float> zsum(raw.size(), 0.0f);
		bool match[32];
		for (int s = 0; s < 32; s++) {
			match[s] = HeatSlotMatches(mode, s, players, player_count);
		}
		for (int i = 0; i < count; i++) {
			const mui_viewer_sample_t &p = samples[i];
			// countdown / prewar walking around is not part of the match
			if (p.slot >= 32 || !match[p.slot] || (viewer.heat_until_now && p.time > st.time) || (st.match_start > 0 && p.time < st.match_start)) {
				continue;
			}
			int cx = (int)((p.x - map->mins[0]) / cell), cy = (int)((p.y - map->mins[1]) / cell);
			if (cx >= 0 && cy >= 0 && cx < viewer.heat_w && cy < viewer.heat_h) {
				raw[cy * viewer.heat_w + cx] += 1.0f;
				zsum[cy * viewer.heat_w + cx] += p.z - 24.0f;   // origin is 24 above the feet
			}
		}
		// separable blur, radius 2, done twice: smooth blobs instead of single cells
		std::vector<float> tmp(raw.size());
		viewer.heat.assign(raw.size(), 0.0f);
		for (int pass = 0; pass < 2; pass++) {
			const std::vector<float> &src = pass ? viewer.heat : raw;
			for (int y = 0; y < viewer.heat_h; y++) {
				for (int x = 0; x < viewer.heat_w; x++) {
					float sum = 0;
					for (int k = -2; k <= 2; k++) {
						int xx = std::min(viewer.heat_w - 1, std::max(0, x + k));
						sum += src[y * viewer.heat_w + xx];
					}
					tmp[y * viewer.heat_w + x] = sum / 5;
				}
			}
			for (int y = 0; y < viewer.heat_h; y++) {
				for (int x = 0; x < viewer.heat_w; x++) {
					float sum = 0;
					for (int k = -2; k <= 2; k++) {
						int yy = std::min(viewer.heat_h - 1, std::max(0, y + k));
						sum += tmp[yy * viewer.heat_w + x];
					}
					viewer.heat[y * viewer.heat_w + x] = sum / 5;
				}
			}
		}
		viewer.heat_z.assign(raw.size(), map->mins[2]);
		for (size_t c = 0; c < raw.size(); c++) {
			if (raw[c] > 0) {
				viewer.heat_z[c] = zsum[c] / raw[c];
			}
		}
		// blurred cells with no sample of their own take a neighbour's height
		for (int y = 0; y < viewer.heat_h; y++) {
			for (int x = 0; x < viewer.heat_w; x++) {
				if (raw[y * viewer.heat_w + x] > 0) continue;
				for (int k = 1; k <= 4; k++) {
					int xs[4] = { x - k, x + k, x, x }, ys[4] = { y, y, y - k, y + k };
					bool found = false;
					for (int q = 0; q < 4 && !found; q++) {
						if (xs[q] >= 0 && ys[q] >= 0 && xs[q] < viewer.heat_w && ys[q] < viewer.heat_h && raw[ys[q] * viewer.heat_w + xs[q]] > 0) {
							viewer.heat_z[y * viewer.heat_w + x] = viewer.heat_z[ys[q] * viewer.heat_w + xs[q]];
							found = true;
						}
					}
					if (found) break;
				}
			}
		}
		viewer.heat_max = 0;
		for (float v : viewer.heat) {
			viewer.heat_max = std::max(viewer.heat_max, v);
		}
	}
	if (viewer.heat_max <= 0) {
		return;
	}

	float px = cell * scale;
	for (int y = 0; y < viewer.heat_h; y++) {
		for (int x = 0; x < viewer.heat_w; x++) {
			float t = viewer.heat[y * viewer.heat_w + x] / viewer.heat_max;
			if (t < 0.03f) {
				continue;
			}
			t = sqrtf(t);   // lift the rarely visited spots so they still show
			float r, g, b;
			if (t < 0.33f) { float k = t / 0.33f; r = 0; g = 80 + 175 * k; b = 255; }
			else if (t < 0.66f) { float k = (t - 0.33f) / 0.33f; r = 255 * k; g = 255; b = 255 * (1 - k); }
			else { float k = (t - 0.66f) / 0.34f; r = 255; g = 255 * (1 - k); b = 0; }
			float x0 = map->mins[0] + x * cell, y0 = map->mins[1] + y * cell, z = viewer.heat_z[y * viewer.heat_w + x];
			ImU32 col = IM_COL32((int)r, (int)g, (int)b, (int)(70 + 130 * t));
			if (viewer.map3d) {
				dl->AddQuadFilled(project(x0, y0, z), project(x0 + cell, y0, z), project(x0 + cell, y0 + cell, z), project(x0, y0 + cell, z), col);
			}
			else {
				ImVec2 a = project(x0, y0 + cell, z);
				dl->AddRectFilled(a, ImVec2(a.x + px + 0.5f, a.y + px + 0.5f), col);
			}
		}
	}
}

void DrawViewerMap(ImDrawList *dl, ImVec2 min, ImVec2 max, const mui_viewer_status_t &st,
	const mui_viewer_player_t *players, int player_count, bool controls)
{
	const mui_viewer_map_t *map = MUI_Viewer_Map();

	dl->AddRectFilled(min, max, IM_COL32(8, 9, 11, 220), S(8));
	if (!map || map->poly_count == 0) {
		const char *text = "No map";
		ImVec2 size = ImGui::CalcTextSize(text);
		dl->AddText(ImVec2((min.x + max.x - size.x) * 0.5f, (min.y + max.y - size.y) * 0.5f), Col(COLOR_TEXT_DIM), text);
		return;
	}

	if (viewer.map_revision != map->revision) {
		viewer.map_revision = map->revision;
		viewer.poly_order.resize(map->poly_count);
		for (int i = 0; i < map->poly_count; i++) {
			viewer.poly_order[i] = i;
		}
		std::sort(viewer.poly_order.begin(), viewer.poly_order.end(), [map](int a, int b) { return map->poly_z[a] < map->poly_z[b]; });
	}

	float pad = S(10);
	float span_x = std::max(1.0f, map->maxs[0] - map->mins[0]);
	float span_y = std::max(1.0f, map->maxs[1] - map->mins[1]);
	float mid_x = (map->mins[0] + map->maxs[0]) * 0.5f, mid_y = (map->mins[1] + map->maxs[1]) * 0.5f;
	float mid_z = (map->mins[2] + map->maxs[2]) * 0.5f;
	float z_span = std::max(1.0f, map->maxs[2] - map->mins[2]);
	ImVec2 center((min.x + max.x) * 0.5f, (min.y + max.y) * 0.5f);

	// 3D: turn around z by yaw, look down at tilt degrees above the horizon
	bool m3 = viewer.map3d;
	float cy = cosf(viewer.map_yaw * 3.14159265f / 180), sy = sinf(viewer.map_yaw * 3.14159265f / 180);
	float ce = cosf(viewer.map_tilt * 3.14159265f / 180), se = sinf(viewer.map_tilt * 3.14159265f / 180);
	auto raw3 = [&](float x, float y, float z) {
		float dx = x - mid_x, dy = y - mid_y;
		float rx = dx * cy - dy * sy, ry = dx * sy + dy * cy;
		return ImVec2(rx, ry * se + (z - mid_z) * ce);
	};
	float scale, off_x = 0, off_y = 0;
	if (m3) {
		float lo_x = FLT_MAX, hi_x = -FLT_MAX, lo_y = FLT_MAX, hi_y = -FLT_MAX;
		for (int c = 0; c < 8; c++) {
			ImVec2 r = raw3((c & 1) ? map->maxs[0] : map->mins[0], (c & 2) ? map->maxs[1] : map->mins[1], (c & 4) ? map->maxs[2] : map->mins[2]);
			lo_x = std::min(lo_x, r.x); hi_x = std::max(hi_x, r.x); lo_y = std::min(lo_y, r.y); hi_y = std::max(hi_y, r.y);
		}
		scale = std::min((max.x - min.x - pad * 2) / std::max(1.0f, hi_x - lo_x), (max.y - min.y - pad * 2) / std::max(1.0f, hi_y - lo_y));
		off_x = -(lo_x + hi_x) * 0.5f;
		off_y = -(lo_y + hi_y) * 0.5f;
	}
	else {
		scale = std::min((max.x - min.x - pad * 2) / span_x, (max.y - min.y - pad * 2) / span_y);
	}
	auto project = [&](float x, float y, float z) {
		if (!m3) {
			return ImVec2(center.x + (x - mid_x) * scale, center.y - (y - mid_y) * scale);
		}
		ImVec2 r = raw3(x, y, z);
		return ImVec2(center.x + (r.x + off_x) * scale, center.y - (r.y + off_y) * scale);
	};

	// 3D draw order: far floors first, lower before higher at the same distance
	const std::vector<int> *order = &viewer.poly_order;
	if (m3) {
		if (viewer.order3d_rev != map->revision || viewer.order3d_yaw != viewer.map_yaw || viewer.order3d_tilt != viewer.map_tilt
			|| viewer.order3d_walls != viewer.map_walls) {
			viewer.order3d_rev = map->revision;
			viewer.order3d_yaw = viewer.map_yaw;
			viewer.order3d_tilt = viewer.map_tilt;
			viewer.order3d_walls = viewer.map_walls;
			int walls = viewer.map_walls ? map->wall_count : 0;
			// floors are 0..poly_count-1, walls are encoded as -(index + 1)
			std::vector<float> depth(map->poly_count + walls);
			for (int i = 0; i < map->poly_count; i++) {
				int first = map->poly_first[i], count = map->poly_verts[i];
				float ax = 0, ay = 0;
				for (int j = 0; j < count; j++) {
					ax += map->xy[(first + j) * 2];
					ay += map->xy[(first + j) * 2 + 1];
				}
				ax /= count; ay /= count;
				float ry = (ax - mid_x) * sy + (ay - mid_y) * cy;
				depth[i] = ry * ce - (map->poly_z[i] - mid_z) * se;
			}
			for (int w = 0; w < walls; w++) {
				int first = map->wall_first[w], count = map->wall_verts[w];
				float ax = 0, ay = 0, az = 0;
				for (int j = 0; j < count; j++) {
					ax += map->wall_xyz[(first + j) * 3];
					ay += map->wall_xyz[(first + j) * 3 + 1];
					az += map->wall_xyz[(first + j) * 3 + 2];
				}
				ax /= count; ay /= count; az /= count;
				float ry = (ax - mid_x) * sy + (ay - mid_y) * cy;
				depth[map->poly_count + w] = ry * ce - (az - mid_z) * se;
			}
			viewer.poly_order3d.resize(depth.size());
			for (int i = 0; i < map->poly_count; i++) viewer.poly_order3d[i] = i;
			for (int w = 0; w < walls; w++) viewer.poly_order3d[map->poly_count + w] = -(w + 1);
			auto key = [&](int code) { return code >= 0 ? depth[code] : depth[map->poly_count - code - 1]; };
			std::sort(viewer.poly_order3d.begin(), viewer.poly_order3d.end(), [&key](int a, int b) { return key(a) > key(b); });
		}
		order = &viewer.poly_order3d;
	}

	dl->PushClipRect(min, max, true);

	// floors (no anti-aliasing fringe: projected polygons don't all wind the same way)
	ImDrawListFlags flags = dl->Flags;
	dl->Flags &= ~ImDrawListFlags_AntiAliasedFill;
	// light from above, a bit from one side, so walls read as volumes
	const float light[3] = { 0.35f, 0.25f, 0.9f };
	for (int i : *order) {
		if (i < 0) {
			int w = -i - 1, first = map->wall_first[w], count = map->wall_verts[w];
			viewer.points.resize(count);
			for (int j = 0; j < count; j++) {
				const float *v = &map->wall_xyz[(first + j) * 3];
				viewer.points[j] = project(v[0], v[1], v[2]);
			}
			const float *n = &map->wall_normal[w * 3];
			float lit = 0.45f + 0.55f * std::max(0.0f, n[0] * light[0] + n[1] * light[1] + n[2] * light[2]);
			dl->AddConvexPolyFilled(viewer.points.data(), count, IM_COL32((int)(96 * lit), (int)(165 * lit), (int)(250 * lit), 70));
			continue;
		}
		int first = map->poly_first[i], count = map->poly_verts[i];
		viewer.points.resize(count);
		for (int j = 0; j < count; j++) {
			viewer.points[j] = project(map->xy[(first + j) * 2], map->xy[(first + j) * 2 + 1], map->poly_z[i]);
		}
		float t = (map->poly_z[i] - map->mins[2]) / z_span;
		int r = (int)(34 + t * 92), g = (int)(38 + t * 96), b = (int)(48 + t * 104);
		dl->AddConvexPolyFilled(viewer.points.data(), count, IM_COL32(r, g, b, 255));
	}
	dl->Flags = flags;

	DrawViewerHeat(dl, map, st, players, player_count, project, scale);

	// players
	float radius = S(5.5f);
	for (int i = 0; i < player_count; i++) {
		const mui_viewer_player_t &p = players[i];
		if (!p.visible && !st.mvd) {
			continue;
		}
		ImVec2 pos = project(p.x, p.y, p.z - 24.0f);
		bool tracked = p.slot == st.tracked;
		float alpha = p.alive ? 1.0f : 0.35f;
		float yaw = p.yaw * 3.14159265f / 180.0f;
		if (p.alive && (p.powerups & (MUI_POWERUP_QUAD | MUI_POWERUP_PENT))) {
			// pulsing glow: blue quad, red pent (both: alternating)
			float t = (float)ImGui::GetTime();
			float pulse = 0.5f + 0.5f * sinf(t * 6.0f);
			int pu = p.powerups;
			if ((pu & MUI_POWERUP_QUAD) && (pu & MUI_POWERUP_PENT)) {
				pu = fmodf(t, 1.0f) < 0.5f ? MUI_POWERUP_QUAD : MUI_POWERUP_PENT;
			}
			dl->AddCircleFilled(pos, radius + S(6) + pulse * S(3), PowerupColor(pu, 0.35f + 0.25f * pulse));
		}
		if (p.alive && (p.powerups & MUI_POWERUP_RING)) {
			alpha = 0.45f;   // ring of shadows: faded dot with a yellow halo
			dl->AddCircle(pos, radius + S(5), IM_COL32(255, 220, 60, 220), 0, S(1.5f));
		}
		ImVec2 dir(cosf(yaw), -sinf(yaw));

		if (p.alive) {
			dl->AddLine(pos, ImVec2(pos.x + dir.x * radius * 2.6f, pos.y + dir.y * radius * 2.6f), IM_COL32(255, 255, 255, 200), S(2));
		}
		dl->AddCircleFilled(pos, radius + S(2.5f), IM_COL32(0, 0, 0, (int)(200 * alpha)));
		dl->AddCircleFilled(pos, radius, PaletteU32(p.top_color, alpha));
		dl->AddCircle(pos, radius + S(1), IM_COL32(255, 255, 255, (int)(230 * alpha)), 0, S(1.5f));
		if (tracked) {
			dl->AddCircle(pos, radius + S(5), Col(COLOR_ACCENT), 0, S(2));
		}
		{
			// name tag on a dark pill, so it reads over any floor
			FontSize fs(FONT_SMALL);
			ImVec2 size = ImGui::CalcTextSize(p.name);
			ImVec2 tag(pos.x + radius + S(6), pos.y - size.y * 0.5f);
			dl->AddRectFilled(ImVec2(tag.x - S(4), tag.y - S(1)), ImVec2(tag.x + size.x + S(4), tag.y + size.y + S(1)), IM_COL32(0, 0, 0, (int)(160 * alpha)), S(4));
			dl->AddText(tag, tracked ? Col(COLOR_ACCENT, alpha) : Col(COLOR_TEXT, alpha), p.name);
			// powerup letters after the name
			float bx = tag.x + size.x + S(8);
			static const struct { int flag; const char *txt; ImU32 col; } badges[] = {
				{ MUI_POWERUP_QUAD, "Q", IM_COL32(70, 130, 255, 255) },
				{ MUI_POWERUP_PENT, "P", IM_COL32(235, 60, 60, 255) },
				{ MUI_POWERUP_RING, "R", IM_COL32(230, 200, 50, 255) },
			};
			for (const auto &b : badges) {
				if (!p.alive || !(p.powerups & b.flag)) {
					continue;
				}
				ImVec2 bs = ImGui::CalcTextSize(b.txt);
				dl->AddRectFilled(ImVec2(bx, tag.y - S(1)), ImVec2(bx + bs.x + S(6), tag.y + size.y + S(1)), b.col, S(3));
				dl->AddText(ImVec2(bx + S(3), tag.y), IM_COL32(255, 255, 255, 255), b.txt);
				bx += bs.x + S(9);
			}
		}
	}

	dl->PopClipRect();
	if (!controls) {
		return;   // broadcast HUD: picture only
	}

	// 2D / 3D switch in the map corner; in 3D right-drag turns and the wheel tilts
	{
		ImVec2 keep = ImGui::GetCursorScreenPos();
		ImGui::SetCursorScreenPos(ImVec2(min.x + S(6), min.y + S(6)));
		if (viewer.map3d ? AccentButton("3D##map3d") : ImGui::SmallButton("3D##map3d")) {
			viewer.map3d = !viewer.map3d;
		}
		ImGui::SetItemTooltip(viewer.map3d ? "Back to the flat map. Drag the map to turn and tilt it" : "Tilted 3D map");
		if (viewer.map3d) {
			// buttons too: turn left / right, tilt up / down, reset
			auto small = [](const char *label, const char *tip) {
				ImGui::SameLine(0, S(3));
				bool clicked = ImGui::SmallButton(label);
				ImGui::SetItemTooltip("%s", tip);
				return clicked || (ImGui::IsItemActive() && ImGui::GetIO().MouseDownDuration[0] > 0.3f);
			};
			if (small("<##map_l", "Turn left")) viewer.map_yaw = fmodf(viewer.map_yaw - 3.0f + 360.0f, 360.0f);
			if (small(">##map_r", "Turn right")) viewer.map_yaw = fmodf(viewer.map_yaw + 3.0f, 360.0f);
			if (small("^##map_u", "Look more from above")) viewer.map_tilt = std::min(85.0f, viewer.map_tilt + 3.0f);
			if (small("v##map_d", "Look more from the side")) viewer.map_tilt = std::max(15.0f, viewer.map_tilt - 3.0f);
			if (small("Reset##map_0", "Back to the default angle")) { viewer.map_yaw = 35.0f; viewer.map_tilt = 55.0f; }
			ImGui::SameLine(0, S(3));
			if (viewer.map_walls ? AccentButton("Walls##map_w") : ImGui::SmallButton("Walls##map_w")) viewer.map_walls = !viewer.map_walls;
			ImGui::SetItemTooltip("Translucent walls");
		}
		ImGui::SetCursorScreenPos(keep);
		ImGui::Dummy(ImVec2(0, 0));   // ImGui wants an item after moving the cursor back (else assert at End)
		bool map_hovered = ImGui::IsMouseHoveringRect(min, max) && !ImGui::IsAnyItemHovered();
		// left drag on the map turns it (a click without drag still picks a player)
		if (viewer.map3d && map_hovered && ImGui::IsMouseClicked(ImGuiMouseButton_Left)) {
			viewer.map_dragging = true;
		}
		if (!ImGui::IsMouseDown(ImGuiMouseButton_Left)) {
			viewer.map_dragging = false;
		}
		if (viewer.map3d && viewer.map_dragging && ImGui::IsMouseDragging(ImGuiMouseButton_Left, 3.0f)) {
			viewer.map_yaw = fmodf(viewer.map_yaw + ImGui::GetIO().MouseDelta.x * 0.4f + 360.0f, 360.0f);
			viewer.map_tilt = std::min(85.0f, std::max(15.0f, viewer.map_tilt + ImGui::GetIO().MouseDelta.y * 0.3f));
			viewer.map_dragged = true;
		}
		if (viewer.map3d && ImGui::IsMouseHoveringRect(min, max)) {
			if (ImGui::IsMouseDragging(ImGuiMouseButton_Right)) {
				viewer.map_yaw = fmodf(viewer.map_yaw + ImGui::GetIO().MouseDelta.x * 0.4f + 360.0f, 360.0f);
				viewer.map_tilt = std::min(85.0f, std::max(20.0f, viewer.map_tilt + ImGui::GetIO().MouseDelta.y * 0.3f));
			}
			if (ImGui::GetIO().MouseWheel != 0) {
				viewer.map_tilt = std::min(85.0f, std::max(20.0f, viewer.map_tilt + ImGui::GetIO().MouseWheel * 4.0f));
			}
		}
	}

	// click a player: follow him (on release, so a drag that turned the 3D map doesn't count)
	bool released = ImGui::IsMouseReleased(ImGuiMouseButton_Left);
	bool was_drag = viewer.map_dragged;
	if (released) {
		viewer.map_dragged = false;
	}
	if (ImGui::IsMouseHoveringRect(min, max) && released && !was_drag && !ImGui::IsAnyItemHovered()) {
		ImVec2 mouse = ImGui::GetMousePos();
		float best = radius * radius * 4;
		int slot = -1;
		for (int i = 0; i < player_count; i++) {
			ImVec2 pos = project(players[i].x, players[i].y, players[i].z - 24.0f);
			float d = (pos.x - mouse.x) * (pos.x - mouse.x) + (pos.y - mouse.y) * (pos.y - mouse.y);
			if (d < best) {
				best = d;
				slot = players[i].slot;
			}
		}
		if (slot >= 0) {
			MUI_Viewer_Track(slot);
		}
	}
}

// Quad blue, pent red: kills made with a powerup stand out.
ImU32 PowerupColor(int powerups, float alpha)
{
	if (powerups & MUI_POWERUP_PENT) {
		return IM_COL32(235, 60, 60, (int)(255 * alpha));
	}
	return IM_COL32(70, 130, 255, (int)(255 * alpha));
}

// Weapon without the fragfile's powerup suffix ("sg Q" -> "sg").
const char *WeaponWord(const char *weapon, char *buf, size_t size)
{
	size_t n = strcspn(weapon, " ");
	snprintf(buf, size, "%.*s", (int)std::min(n, size - 1), weapon);
	return buf;
}

void DrawViewerKillList(const mui_viewer_status_t &st, const mui_viewer_kill_t *kills, int kill_count,
	const mui_viewer_player_t *players, int player_count)
{
	// player filter
	ImGui::SetNextItemWidth(-FLT_MIN);
	const char *preview = viewer.filter_slot < 0 ? "Every player" : viewer.filter_name;
	if (ImGui::BeginCombo("##viewer_filter", preview)) {
		if (ImGui::Selectable("Every player", viewer.filter_slot < 0)) {
			viewer.filter_slot = -1;
		}
		for (int i = 0; i < player_count; i++) {
			if (ImGui::Selectable(players[i].name, viewer.filter_slot == players[i].slot)) {
				viewer.filter_slot = players[i].slot;
				snprintf(viewer.filter_name, sizeof(viewer.filter_name), "%s", players[i].name);
			}
		}
		ImGui::EndCombo();
	}
	ImGui::Spacing();

	if (!ImGui::BeginChild("##viewer_kills", ImVec2(0, 0), ImGuiChildFlags_None, ImGuiWindowFlags_None)) {
		ImGui::EndChild();
		return;
	}

	if (kill_count == 0) {
		TextDim(st.scanning ? "Reading the demo..." : "No kills yet.");
	}

	ImDrawList *dl = ImGui::GetWindowDrawList();
	char time_text[16];
	// only the rows on screen are drawn (a 4on4 demo has hundreds of kills)
	static std::vector<int> rows;
	rows.clear();
	for (int i = 0; i < kill_count; i++) {
		if (ViewerKillMatches(kills[i])) rows.push_back(i);
	}
	int shown = (int)rows.size();
	ImGuiListClipper clipper;
	clipper.Begin(shown, ImGui::GetFrameHeight() + ImGui::GetStyle().ItemSpacing.y);
	while (clipper.Step())
	for (int r = clipper.DisplayStart; r < clipper.DisplayEnd; r++) {
		int i = rows[r];
		const mui_viewer_kill_t &k = kills[i];

		ImGui::PushID(i);
		ImVec2 row = ImGui::GetCursorScreenPos();
		float row_h = ImGui::GetFrameHeight();
		bool past = k.time <= st.time;
		if (ImGui::Selectable("##kill", false, 0, ImVec2(0, row_h))) {
			ViewerJumpToKill(k);
		}
		bool hovered = ImGui::IsItemHovered();
		if (hovered) {
			ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
			ImGui::SetTooltip("Jump to 3 seconds before this kill");
		}

		float alpha = past ? 0.55f : 1.0f;
		float x = row.x + S(6), y = row.y + (row_h - ImGui::GetTextLineHeight()) * 0.5f;
		FormatDemoTime(time_text, sizeof(time_text), k.time);
		dl->AddText(ImVec2(x, y), Col(COLOR_TEXT_DIM, alpha), time_text);
		x += S(52);

		float dot = S(4);
		auto name = [&](const char *text, int color, bool highlight) {
			dl->AddCircleFilled(ImVec2(x + dot, row.y + row_h * 0.5f), dot, PaletteU32(color, alpha));
			x += dot * 2 + S(6);
			dl->AddText(ImVec2(x, y), Col(highlight ? COLOR_ACCENT : COLOR_TEXT, alpha), text);
			x += ImGui::CalcTextSize(text).x + S(8);
		};

		if (k.killer[0]) {
			name(k.killer, k.killer_color, k.killer_slot == st.tracked);
			char wbuf[32];
			const char *verb = k.weapon[0] ? WeaponWord(k.weapon, wbuf, sizeof(wbuf)) : KillVerb(k);
			dl->AddText(ImVec2(x, y), Col(k.type == MUI_KILL_TEAMKILL ? COLOR_DANGER : COLOR_TEXT_DIM, alpha), verb);
			x += ImGui::CalcTextSize(verb).x + S(8);
			if (k.powerups) {
				const char *tag = (k.powerups & MUI_POWERUP_QUAD) && (k.powerups & MUI_POWERUP_PENT) ? "QUAD+PENT" : (k.powerups & MUI_POWERUP_PENT) ? "PENT" : "QUAD";
				ImVec2 ts = ImGui::CalcTextSize(tag);
				float ph = ts.y + S(2);
				dl->AddRectFilled(ImVec2(x, y - S(1)), ImVec2(x + ts.x + S(10), y - S(1) + ph), PowerupColor(k.powerups, alpha), ph * 0.5f);
				dl->AddText(ImVec2(x + S(5), y), IM_COL32(255, 255, 255, (int)(255 * alpha)), tag);
				x += ts.x + S(18);
			}
			name(k.victim, k.victim_color, k.victim_slot == st.tracked);
		}
		else {
			name(k.victim, k.victim_color, k.victim_slot == st.tracked);
			dl->AddText(ImVec2(x, y), Col(COLOR_TEXT_DIM, alpha), KillVerb(k));
		}
		ImGui::PopID();
	}
	if (kill_count > 0 && shown == 0) {
		TextDim("No kills for this player.");
	}
	ImGui::EndChild();
}


// live scoreboard, QHLAN look (qw-webhud by Xerialen, MIT): glass panel per team,
// team square + tag + big score, rows with QW colour semantics
// QW item bits (common.h is C only)
enum { IT_SHOTGUN_ = 1, IT_SUPER_SHOTGUN_ = 2, IT_NAILGUN_ = 4, IT_SUPER_NAILGUN_ = 8, IT_GRENADE_LAUNCHER_ = 16, IT_ROCKET_LAUNCHER_ = 32, IT_LIGHTNING_ = 64 };

namespace qhlan {
	const ImU32 panel = IM_COL32(13, 19, 13, 160), border = IM_COL32(150, 190, 130, 51), line = IM_COL32(42, 56, 38, 255);
	const ImU32 t1 = IM_COL32(233, 239, 226, 255), t2 = IM_COL32(163, 181, 154, 255), t4 = IM_COL32(76, 90, 69, 255);
	const ImU32 green = IM_COL32(108, 194, 74, 255), gold = IM_COL32(232, 195, 58, 255), red = IM_COL32(224, 83, 58, 255), blue = IM_COL32(63, 160, 214, 255);
	const ImU32 orange = IM_COL32(236, 125, 36, 255), purple = IM_COL32(145, 71, 255, 255);
	inline ImU32 t3c() { return IM_COL32(111, 130, 101, 255); }
	inline ImU32 alpha(ImU32 c, float a) { return (c & 0x00ffffff) | ((ImU32)(((c >> 24) & 255) * a) << 24); }
}

static void QhlanShield(ImDrawList *dl, ImVec2 p, float h, ImU32 col)
{
	// the QHLAN armor glyph: a shield, 24x28 viewbox
	float k = h / 28.0f;
	ImVec2 v[] = { ImVec2(12, 1), ImVec2(22, 5), ImVec2(22, 14), ImVec2(18, 22), ImVec2(12, 27), ImVec2(6, 22), ImVec2(2, 14), ImVec2(2, 5) };
	for (ImVec2 &q : v) q = ImVec2(p.x + q.x * k, p.y + q.y * k);
	dl->AddConvexPolyFilled(v, IM_ARRAYSIZE(v), col);
}

// media-player style icons, drawn instead of text
enum ViewerIcon { ICON_PREV_KILL, ICON_BACK, ICON_PLAY, ICON_PAUSE, ICON_FORWARD, ICON_NEXT_KILL, ICON_DOWN, ICON_UP, ICON_HIDE };

static bool ViewerIconButton(const char *id, ViewerIcon icon, float w, bool accent = false)
{
	float h = ImGui::GetFrameHeight();
	bool pressed = accent ? AccentButton(id, ImVec2(w, h)) : ImGui::Button(id, ImVec2(w, h));
	ImVec2 a = ImGui::GetItemRectMin(), b = ImGui::GetItemRectMax();
	ImVec2 c((a.x + b.x) * 0.5f, (a.y + b.y) * 0.5f);
	float r = h * 0.24f;
	ImU32 col = accent ? IM_COL32(20, 13, 8, 255) : ImGui::GetColorU32(ImGuiCol_Text);
	ImDrawList *dl = ImGui::GetWindowDrawList();
	auto tri = [&](float x, float dir) {   // dir 1 points right, -1 left
		dl->AddTriangleFilled(ImVec2(x - r * 0.8f * dir, c.y - r), ImVec2(x - r * 0.8f * dir, c.y + r), ImVec2(x + r * 0.8f * dir, c.y), col);
	};
	auto bar = [&](float x) { dl->AddRectFilled(ImVec2(x - r * 0.18f, c.y - r), ImVec2(x + r * 0.18f, c.y + r), col, 1.0f); };
	auto chevron = [&](float dir) {        // dir 1 points down, -1 up
		ImVec2 m(c.x, c.y + r * 0.45f * dir);
		dl->AddLine(ImVec2(c.x - r, c.y - r * 0.45f * dir), m, col, r * 0.35f);
		dl->AddLine(m, ImVec2(c.x + r, c.y - r * 0.45f * dir), col, r * 0.35f);
	};
	switch (icon) {
	case ICON_PREV_KILL: bar(c.x - r * 1.1f); tri(c.x + r * 0.2f, -1); break;
	case ICON_NEXT_KILL: tri(c.x - r * 0.2f, 1); bar(c.x + r * 1.1f); break;
	case ICON_BACK:      tri(c.x - r * 0.75f, -1); tri(c.x + r * 0.75f, -1); break;
	case ICON_FORWARD:   tri(c.x - r * 0.75f, 1); tri(c.x + r * 0.75f, 1); break;
	case ICON_PLAY:      tri(c.x + r * 0.15f, 1); break;
	case ICON_PAUSE:     bar(c.x - r * 0.45f); bar(c.x + r * 0.45f); break;
	case ICON_DOWN:      chevron(1); break;
	case ICON_UP:        chevron(-1); break;
	case ICON_HIDE:      dl->AddLine(ImVec2(c.x - r, c.y + r * 0.6f), ImVec2(c.x + r, c.y + r * 0.6f), col, r * 0.35f); break;
	}
	return pressed;
}

void DrawViewerMap(ImDrawList *dl, ImVec2 min, ImVec2 max, const mui_viewer_status_t &st,
	const mui_viewer_player_t *players, int player_count, bool controls);

// ---- broadcast HUD -------------------------------------------------------
// Drawn over the game in the QHLAN look (qw-webhud by Xerialen, MIT). Positions are
// in a 1920x1080 stage scaled to the screen, like the original. Single view only.
// QHLAN type: Saira Condensed, 900 for numbers, 700 for names and labels.
// Sizes and spacing follow qhlan.css (px on a 1920x1080 stage).
struct HudStage {
	ImDrawList *dl;
	float k, ox;
	ImFont *bold, *black;
	ImVec2 P(float x, float y) const { return ImVec2(ox + x * k, y * k); }
	float F(float px) const { return px * k; }
	// CSS font-size is the em; ImGui sizes a font by ascent - descent, which for
	// Saira Condensed is 1.574 em. So scale up, and lift the text so the baseline
	// lands where CSS puts it (y = top of a 1em line box).
	static constexpr float EM = 1.574f, LIFT = 0.287f;
	static int Glyphs(const char *t) { int n = 0; while (*t) { unsigned int c; t += ImTextCharFromUtf8(&c, t, nullptr); n++; } return n; }
	// text width in stage px, with letter spacing in em
	float W(ImFont *f, float px, const char *t, float track = 0) const {
		float w = f->CalcTextSizeA(px * EM * k, FLT_MAX, 0, t).x / k;
		int n = Glyphs(t);
		return w + track * px * (float)(n > 0 ? n - 1 : 0);
	}
	// text with the QHLAN glow (0 2px 7px black): a soft dark copy under it
	void Text(ImFont *f, float x, float y, float px, ImU32 c, const char *t, float track = 0, bool glow = true) const {
		ImU32 a = (c >> 24) & 255;
		float size = px * EM * k;
		y -= LIFT * px;
		for (int pass = glow ? 0 : 2; pass < 3; pass++) {
			ImU32 col = pass == 2 ? c : IM_COL32(0, 0, 0, (int)(a * (pass ? 0.75f : 0.35f)));
			float dy = pass == 2 ? 0 : (pass ? 2 : 3), spread = pass ? 0 : 1.5f;
			if (track == 0) {
				for (float sx = -spread; sx <= spread; sx += spread ? spread : 1) {
					dl->AddText(f, size, P(x + sx, y + dy), col, t);
					if (!spread) break;
				}
				continue;
			}
			// letter spacing: one glyph at a time (whole UTF-8 sequences, so "·" stays one glyph)
			float cx = x;
			for (const char *q = t; *q; ) {
				unsigned int code;
				int len = ImTextCharFromUtf8(&code, q, nullptr);
				dl->AddText(f, size, P(cx, y + dy), col, q, q + len);
				cx += f->CalcTextSizeA(size, FLT_MAX, 0, q, q + len).x / k + track * px;
				q += len;
			}
		}
	}
	// .hp glass panel: rgba(13,19,13,.6), 1px rgba(150,190,130,.2), radius 14, drop shadow
	void Panel(float x0, float y0, float x1, float y1, float r = 14, float a = 0.6f) const {
		for (int i = 3; i >= 1; i--)
			dl->AddRectFilled(P(x0 - i, y0 + 6 - i + 2), P(x1 + i, y1 + 6 + i), IM_COL32(0, 0, 0, 22), F(r + i));
		dl->AddRectFilled(P(x0, y0), P(x1, y1), IM_COL32(13, 19, 13, (int)(255 * a)), F(r));
		dl->AddLine(P(x0 + r, y0 + 1), P(x1 - r, y0 + 1), IM_COL32(255, 255, 255, 13), 1.0f);
		dl->AddRect(P(x0, y0), P(x1, y1), IM_COL32(150, 190, 130, 51), F(r), 1.0f);
	}
	void Glow(float x0, float y0, float x1, float y1, float r, ImU32 c, float a) const {
		for (int i = 1; i <= 4; i++)
			dl->AddRectFilled(P(x0 - i * 2, y0 - i * 2), P(x1 + i * 2, y1 + i * 2), qhlan::alpha(c, a / (i + 1)), F(r + i * 2));
	}
};

static std::string HudUpper(const char *s)
{
	std::string u = s;
	for (char &c : u) c = (char)toupper((unsigned char)c);
	return u;
}

static const mui_viewer_player_t *HudFind(const mui_viewer_player_t *players, int n, int slot)
{
	for (int i = 0; i < n; i++) if (players[i].slot == slot) return &players[i];
	return nullptr;
}

static void DrawBroadcastHud(const mui_viewer_status_t &st, const mui_viewer_player_t *players, int player_count,
	const mui_viewer_kill_t *kills, int kill_count)
{
	using namespace qhlan;
	const ImU32 t3 = t3c(), line2 = IM_COL32(57, 73, 47, 255), white = IM_COL32(255, 255, 255, 255);
	ImGuiIO &io = ImGui::GetIO();
	bool split = MUI_Viewer_CvarValue("cl_multiview") >= 2;
	HudStage h;
	h.dl = ImGui::GetForegroundDrawList();
	h.k = std::min(io.DisplaySize.y / 1080.0f, io.DisplaySize.x / 1920.0f);
	h.ox = (io.DisplaySize.x - 1920 * h.k) * 0.5f;
	ImFont *fallback = backend.font_bold ? backend.font_bold : ImGui::GetFont();
	h.bold = backend.hud_bold ? backend.hud_bold : fallback;
	h.black = backend.hud_black ? backend.hud_black : fallback;
	ImFont *B = h.bold, *K = h.black;
	const mui_viewer_player_t *me = HudFind(players, player_count, st.tracked);
	const ImU32 tiers[4] = { t4, green, gold, red };
	auto hp_col = [&](int v) { return v <= 25 ? red : v <= 50 ? gold : t1; };
	char buf[64];

	// team totals (static buffers: no allocation per frame once warmed up)
	static std::vector<std::string> teams;
	static std::vector<int> totals, colors;
	teams.clear(); totals.clear(); colors.clear();
	for (int i = 0; i < player_count; i++) {
		size_t t = 0;
		while (t < teams.size() && teams[t] != players[i].team) t++;
		if (t == teams.size()) { teams.push_back(players[i].team); totals.push_back(0); colors.push_back(players[i].top_color); }
		totals[t] += players[i].frags;
	}

	// TEAM SCORE: .score{padding:10px 18px; gap:16px} sq 18 r5 glow, tag 24/800 .03em, frags 50/900
	if (viewer.hud_score && teams.size() >= 2) {
		std::string ta = HudUpper(teams[0].c_str()), tb = HudUpper(teams[1].c_str());
		char fa[16], fb[16];
		snprintf(fa, sizeof(fa), "%d", totals[0]); snprintf(fb, sizeof(fb), "%d", totals[1]);
		float wa = h.W(K, 24, ta.c_str(), 0.03f), wb = h.W(K, 24, tb.c_str(), 0.03f);
		float wfa = h.W(K, 50, fa), wfb = h.W(K, 50, fb), wsep = h.W(B, 30, ":");
		float w = 18 + 18 + 9 + wa + 16 + wfa + 16 + wsep + 16 + wfb + 16 + wb + 9 + 18 + 18;
		float x = 960 - w * 0.5f, y = 38, hh = 66, cy = y + hh * 0.5f;
		h.Panel(x, y, x + w, y + hh);
		ImU32 ca = PaletteU32(colors[0]), cb = PaletteU32(colors[1]);
		auto square = [&](float sx, ImU32 c) {
			h.Glow(sx, cy - 9, sx + 18, cy + 9, 5, c, 0.55f);
			h.dl->AddRectFilled(h.P(sx, cy - 9), h.P(sx + 18, cy + 9), c, h.F(5));
		};
		x += 18; square(x, ca); x += 27;
		h.Text(K, x, cy - 17, 24, ca, ta.c_str(), 0.03f); x += wa + 16;
		h.Text(K, x, cy - 33, 50, totals[0] > totals[1] ? white : t1, fa); x += wfa + 16;
		h.Text(B, x, cy - 21, 30, t4, ":", 0, false); x += wsep + 16;
		h.Text(K, x, cy - 33, 50, totals[1] > totals[0] ? white : t1, fb); x += wfb + 16;
		h.Text(K, x, cy - 17, 24, cb, tb.c_str(), 0.03f); x += wb + 9;
		square(x, cb);
	}

	// weapon in hand: abbreviation and its ammo pool colour
	auto weapon_tag = [&](const mui_viewer_player_t *p, ImU32 *col) -> const char * {
		int w = p->active_weapon;
		*col = (w & (IT_SHOTGUN_ | IT_SUPER_SHOTGUN_)) ? gold : (w & (IT_NAILGUN_ | IT_SUPER_NAILGUN_)) ? blue :
			(w & (IT_GRENADE_LAUNCHER_ | IT_ROCKET_LAUNCHER_)) ? orange : (w & IT_LIGHTNING_) ? purple : t2;
		return (w & IT_SHOTGUN_) ? "SG" : (w & IT_SUPER_SHOTGUN_) ? "SSG" : (w & IT_NAILGUN_) ? "NG" : (w & IT_SUPER_NAILGUN_) ? "SNG" :
			(w & IT_GRENADE_LAUNCHER_) ? "GL" : (w & IT_ROCKET_LAUNCHER_) ? "RL" : (w & IT_LIGHTNING_) ? "LG" : "AXE";
	};
	if (split) {
		// split variant: score stays, each view gets a name tag with health / armor / weapon,
		// and powerup pills above it
		float rects[4][4];
		int slots[4], n = viewer.hud_pov ? MUI_Viewer_Views(rects, slots) : 0;   // POV button = name tags
		for (int v = 0; v < n; v++) {
			const mui_viewer_player_t *p = HudFind(players, player_count, slots[v]);
			if (!p) continue;
			std::string nm = HudUpper(p->name);
			char hp[16] = "", ar[16] = "";
			if (st.mvd) { snprintf(hp, sizeof(hp), "%d", std::max(0, p->health)); snprintf(ar, sizeof(ar), "%d", p->armor); }
			float wn = h.W(K, 26, nm.c_str(), 0.05f);
			ImU32 wcol = t2;
			const char *wab = weapon_tag(p, &wcol);
			char am[16] = "";
			if (st.mvd && strcmp(wab, "AXE")) snprintf(am, sizeof(am), "%d", p->ammo);
			float wwep = st.mvd ? 14 + 1 + 14 + h.W(K, 22, wab, 0.03f) + (am[0] ? 6 + h.W(K, 18, am) : 0) : 0;
			float ws = st.mvd ? 16 + h.W(K, 22, hp) + 12 + 18 + h.W(K, 22, ar) + wwep : 0;
			float w = 17 + 14 + 11 + wn + ws + 17, hh = 44;
			float cx = ((rects[v][0] + rects[v][2] * 0.5f) * io.DisplaySize.x - h.ox) / h.k;
			float by = (rects[v][1] + rects[v][3]) * io.DisplaySize.y / h.k - 18;
			float x = cx - w * 0.5f, y = by - hh;
			h.Panel(x, y, x + w, by);
			ImU32 tc = PaletteU32(p->top_color);
			h.Glow(x + 17, y + 15, x + 31, y + 29, 4, tc, 0.5f);
			h.dl->AddRectFilled(h.P(x + 17, y + 15), h.P(x + 31, y + 29), tc, h.F(4));
			float tx = x + 42;
			h.Text(K, tx, y + 5, 26, p->alive ? t1 : alpha(t1, 0.42f), nm.c_str(), 0.05f);
			if (st.mvd) {
				tx += wn + 16;
				h.Text(K, tx, y + 8, 22, hp_col(std::max(0, p->health)), hp); tx += h.W(K, 22, hp) + 12;
				ImU32 ac = p->armor > 0 ? tiers[p->armor_type & 3] : t4;
				if (p->armor > 0) QhlanShield(h.dl, h.P(tx, y + 14), h.F(15), ac);
				h.Text(K, tx + 18, y + 8, 22, ac, ar);
				tx += 18 + h.W(K, 22, ar) + 14;
				h.dl->AddLine(h.P(tx, y + 12), h.P(tx, y + hh - 12), line2, 1.0f);
				tx += 15;
				h.Text(K, tx, y + 8, 22, wcol, wab, 0.03f);
				if (am[0]) h.Text(B, tx + h.W(K, 22, wab, 0.03f) + 6, y + 12, 18, t3, am, 0, false);
			}
			// powerups held: small pills above the tag
			{
				const char *pn[3] = { "QUAD", "PENT", "RING" };
				const ImU32 pc[3] = { blue, red, gold };
				float pwsum = 0;
				for (int q = 0; q < 3; q++) if (p->powerups & (1 << q)) pwsum += 20 + h.W(K, 16, pn[q], 0.08f) + 6;
				float px = cx - (pwsum - 6) * 0.5f, py = y - 34;
				for (int q = 0; q < 3; q++) {
					if (!(p->powerups & (1 << q))) continue;
					float pw = 20 + h.W(K, 16, pn[q], 0.08f);
					h.Glow(px, py, px + pw, py + 28, 14, pc[q], 0.3f);
					h.dl->AddRectFilled(h.P(px, py), h.P(px + pw, py + 28), IM_COL32(8, 12, 8, 168), h.F(14));
					h.dl->AddRectFilled(h.P(px, py), h.P(px + pw, py + 28), alpha(pc[q], 0.2f), h.F(14));
					h.dl->AddRect(h.P(px, py), h.P(px + pw, py + 28), alpha(pc[q], 0.7f), h.F(14), 1.0f);
					h.Text(K, px + 10, py + 4, 16, pc[q], pn[q], 0.08f, false);
					px += pw + 6;
				}
			}
		}
		return;
	}

	if (viewer.hud_map) {
		h.Panel(36, 620, 404, 1028);
		ImVec2 m0 = h.P(48, 632), m1 = h.P(392, 1016);
		// heatmap of the player on screen (the demo mode's own choice is left alone)
		int keep_heat = viewer.heat_mode, keep_filter = viewer.filter_slot;
		viewer.heat_mode = viewer.hud_heat && st.tracked >= 0 ? 100 + st.tracked : 0;
		viewer.filter_slot = -1;
		DrawViewerMap(h.dl, m0, m1, st, players, player_count, false);
		viewer.heat_mode = keep_heat;
		viewer.filter_slot = keep_filter;
		// 3D: drag on the map turns and tilts it, the wheel tilts, like in demo mode
		static bool turning = false;
		bool over = ImGui::IsMouseHoveringRect(m0, m1, false) && !ImGui::IsWindowHovered(ImGuiHoveredFlags_AnyWindow);
		if (over && ImGui::IsMouseClicked(ImGuiMouseButton_Left)) turning = true;
		if (!ImGui::IsMouseDown(ImGuiMouseButton_Left)) turning = false;
		if (viewer.map3d && turning) {
			viewer.map_yaw = fmodf(viewer.map_yaw + io.MouseDelta.x * 0.4f + 360.0f, 360.0f);
			viewer.map_tilt = std::min(85.0f, std::max(15.0f, viewer.map_tilt + io.MouseDelta.y * 0.3f));
		}
		if (viewer.map3d && over && io.MouseWheel != 0) {
			viewer.map_tilt = std::min(85.0f, std::max(15.0f, viewer.map_tilt + io.MouseWheel * 4.0f));
		}
	}

	// GAME CLOCK: .clock{padding:7px 20px 6px} t 40/800 .02em, k 12/700 .14em t3 with the map in green
	if (viewer.hud_clock) {
		FormatDemoTime(buf, sizeof(buf), st.time);
		std::string map = HudUpper(st.map);
		const char *k2 = " \xC2\xB7 TIME";
		float wt = h.W(K, 40, buf, 0.02f), wm = h.W(B, 12, map.c_str(), 0.14f), wk = h.W(B, 12, k2, 0.14f);
		float w = std::max(wt, wm + wk) + 40, y = 116;
		h.Panel(960 - w * 0.5f, y, 960 + w * 0.5f, y + 64);
		h.Text(K, 960 - wt * 0.5f, y + 2, 40, t1, buf, 0.02f);
		float kx = 960 - (wm + wk) * 0.5f;
		h.Text(B, kx, y + 45, 12, green, map.c_str(), 0.14f, false);
		h.Text(B, kx + wm, y + 45, 12, t3, k2, 0.14f, false);
	}

	// KILL FEED: .kf{padding:5px 11px; gap:8px; r6} names 21/800, weapon tag mono 12 t3, sep » t4
	if (viewer.hud_feed) {
		float y = 40;
		int shown = 0;
		for (int i = kill_count - 1; i >= 0 && shown < 5; i--) {
			const mui_viewer_kill_t &kl = kills[i];
			if (kl.time > st.time) continue;
			if (kl.time < st.time - 8) break;
			const mui_viewer_player_t *kp = HudFind(players, player_count, kl.killer_slot), *vp = HudFind(players, player_count, kl.victim_slot);
			auto side = [&](const mui_viewer_player_t *p) { return (me && p && !strcmp(p->team, me->team)) ? green : red; };
			char wtag[16];
			std::string wt = HudUpper(WeaponWord(kl.weapon, wtag, sizeof(wtag)));
			bool two = kl.killer[0] != 0;
			const char *kn = two ? kl.killer : kl.victim;
			float wk = h.W(K, 21, kn, 0.01f), wv = two ? h.W(K, 21, kl.victim, 0.01f) : 0;
			float ww = wt.empty() ? 0 : h.W(B, 12, wt.c_str(), 0.06f) + 12, wsep = h.W(B, 21, "\xC2\xBB");
			float w = 11 + wk + (two ? 8 + (ww ? ww + 8 : 0) + wsep + 8 + wv : 0) + 11;
			float x1 = 1880, x = x1 - w;
			h.Panel(x, y, x1, y + 33, 6, 0.49f);
			float tx = x + 11;
			h.Text(K, tx, y + 4, 21, side(two ? kp : vp), kn, 0.01f); tx += wk + 8;
			if (two) {
				if (ww) {
					h.dl->AddRectFilled(h.P(tx, y + 8), h.P(tx + ww, y + 25), IM_COL32(255, 255, 255, 13), h.F(4));
					h.Text(B, tx + 6, y + 8, 12, t3, wt.c_str(), 0.06f, false);
					tx += ww + 8;
				}
				h.Text(B, tx, y + 4, 21, t4, "\xC2\xBB", 0, false); tx += wsep + 8;
				h.Text(K, tx, y + 4, 21, side(vp), kl.victim, 0.01f);
			}
			y += 38; shown++;
		}
	}
	if (!me) {
		return;
	}

	// TEAM INFO: .tinfo{padding:11px 14px 12px; min-width:330px} rows 5px, hd 13/700 .12em.
	// One panel per team (1-4 on top, 5-8 below), the followed player in green.
	if (viewer.hud_team) {
		char ta[32] = "", tb[32] = "";
		MUI_Viewer_Teams(ta, tb, sizeof(ta));
		const char *team_names[2] = { ta[0] ? ta : me->team, tb };
		float x0 = 1530, x1 = 1880, row = 40, y0 = 300;
		for (int t = 0; t < 2; t++) {
			if (!team_names[t][0]) continue;
			int rows = 0;
			for (int i = 0; i < player_count; i++) if (!strcmp(players[i].team, team_names[t])) rows++;
			if (!rows) continue;
			float ph = 11 + 22 + row * rows + 8;
			h.Panel(x0, y0, x1, y0 + ph);
			ImU32 tc = t1;
			for (int i = 0; i < player_count; i++) if (!strcmp(players[i].team, team_names[t])) { tc = PaletteU32(players[i].top_color); break; }
			std::string tm = HudUpper(team_names[t]);
			h.Text(B, x0 + 14, y0 + 11, 13, t3, "TEAM \xC2\xB7 ", 0.12f, false);
			h.Text(B, x0 + 14 + h.W(B, 13, "TEAM \xC2\xB7 ", 0.12f) + 2, y0 + 11, 13, tc, tm.c_str(), 0.12f, false);
			float y = y0 + 11 + 22;
			bool first = true;
			int number = t * 4;
			for (int i = 0; i < player_count; i++) {
				const mui_viewer_player_t *p = &players[i];
				if (strcmp(p->team, team_names[t])) continue;
				number++;
				if (!first) h.dl->AddLine(h.P(x0 + 14, y), h.P(x1 - 14, y), line, 1.0f);
				first = false;
				float fade = p->alive ? 1.0f : 0.42f, ty = y + 8;
				// loc column: camera number, or the powerup held, in green like the QHLAN location
				const char *loc = (p->powerups & MUI_POWERUP_QUAD) ? "QUAD" : (p->powerups & MUI_POWERUP_PENT) ? "PENT" : number <= 8 ? va_imgui("%d", number) : "";
				h.Text(B, x0 + 14, ty + 4, 13, alpha(green, fade), loc, 0.04f, false);
				h.Text(B, x0 + 14 + 42 + 11, ty, 20, alpha(p->slot == me->slot ? green : t1, fade), p->name);
				int hp = std::max(0, p->health);
				snprintf(buf, sizeof(buf), "%d", hp);
				float ax = x1 - 14 - 44 - 11;
				ImU32 ac = p->armor > 0 ? tiers[p->armor_type & 3] : t4;
				char ar[16]; snprintf(ar, sizeof(ar), "%d", p->armor);
				float war = h.W(K, 22, ar);
				h.Text(K, ax - war, ty - 1, 22, alpha(ac, fade), ar);
				if (p->armor > 0) QhlanShield(h.dl, h.P(ax - war - 18, ty + 5), h.F(15), alpha(ac, fade));
				float hx = ax - war - 18 - 11;
				h.Text(K, hx - h.W(K, 22, buf), ty - 1, 22, alpha(hp_col(hp), fade), buf);
				const char *wl = p->has_lg ? "LG" : p->has_rl ? "RL" : "";
				h.Text(K, x1 - 14 - h.W(K, 17, wl, 0.02f), ty + 2, 17, alpha(t2, fade), wl, 0.02f);
				y += row;
			}
			y0 += ph + 12;
		}
	}

	// POWERUPS: pill, padding 7px 14px 6px, k 20/800 .08em in colour, t 28/900 white
	if (viewer.hud_powerup && (me->powerups & (MUI_POWERUP_QUAD | MUI_POWERUP_PENT | MUI_POWERUP_RING))) {
		int count = 0;
		const mui_viewer_item_t *items = MUI_Viewer_Items(&count);
		const char *names[3] = { "QUAD", "PENT", "RING" };
		const int types[3] = { MUI_ITEM_QUAD, MUI_ITEM_PENT, MUI_ITEM_RING };
		const ImU32 cols[3] = { blue, red, gold };
		std::vector<int> on;
		for (int q = 0; q < 3; q++) if (me->powerups & (1 << q)) on.push_back(q);
		std::vector<float> widths;
		std::vector<std::string> secs;
		float total = 0;
		for (int q : on) {
			double left = 0;
			for (int i = count - 1; i >= 0; i--) {
				if (items[i].slot == me->slot && items[i].type == types[q] && items[i].time <= st.time) { left = 30 - (st.time - items[i].time); break; }
			}
			snprintf(buf, sizeof(buf), "%d", (int)ceil(std::max(0.0, left)));
			secs.push_back(left > 0 ? buf : "");
			float w = 14 + h.W(K, 20, names[q], 0.08f) + (left > 0 ? 11 + std::max(h.W(K, 28, buf), h.W(K, 28, "00")) : 0) + 14;
			widths.push_back(w); total += w + 10;
		}
		float x = 960 - (total - 10) * 0.5f, y = 756, hh = 42;
		for (size_t i = 0; i < on.size(); i++) {
			int q = on[i];
			float w = widths[i];
			h.Glow(x, y, x + w, y + hh, hh * 0.5f, cols[q], 0.3f);
			h.dl->AddRectFilled(h.P(x, y), h.P(x + w, y + hh), IM_COL32(8, 12, 8, 168), h.F(hh * 0.5f));
			h.dl->AddRectFilled(h.P(x, y), h.P(x + w, y + hh), alpha(cols[q], 0.2f), h.F(hh * 0.5f));
			h.dl->AddRect(h.P(x, y), h.P(x + w, y + hh), alpha(cols[q], 0.7f), h.F(hh * 0.5f), 1.0f);
			h.Text(K, x + 14, y + 8, 20, cols[q], names[q], 0.08f, false);
			if (!secs[i].empty()) {
				float sx = x + 14 + h.W(K, 20, names[q], 0.08f) + 11, sw = std::max(h.W(K, 28, secs[i].c_str()), h.W(K, 28, "00"));
				h.Text(K, sx + (sw - h.W(K, 28, secs[i].c_str())) * 0.5f, y + 2, 28, white, secs[i].c_str());
			}
			x += w + 10;
		}
	}

	// TRACKING: .track{padding:7px 17px 6px; gap:11px} ▶ green, name 26/800 .05em, | POV 12/700 .16em
	if (viewer.hud_pov) {
		std::string nm = HudUpper(me->name);
		float wn = h.W(K, 26, nm.c_str(), 0.05f), wp = h.W(B, 12, "POV", 0.16f);
		float w = 17 + 14 + 11 + wn + 11 + 1 + 11 + wp + 17, x = 960 - w * 0.5f, y = 838, hh = 46;
		h.Panel(x, y, x + w, y + hh);
		ImVec2 c = h.P(x + 17 + 7, y + hh * 0.5f);
		for (int g = 3; g >= 1; g--)
			h.dl->AddCircleFilled(c, h.F(6 + g * 2), alpha(green, 0.06f));
		h.dl->AddTriangleFilled(ImVec2(c.x - h.F(6), c.y - h.F(8)), ImVec2(c.x - h.F(6), c.y + h.F(8)), ImVec2(c.x + h.F(8), c.y), green);
		float tx = x + 17 + 14 + 11;
		h.Text(K, tx, y + 6, 26, t1, nm.c_str(), 0.05f);
		tx += wn + 11;
		h.dl->AddLine(h.P(tx, y + 12), h.P(tx, y + hh - 12), line2, 1.0f);
		h.Text(B, tx + 11, y + 16, 12, t3, "POV", 0.16f, false);
	}

	// BIG STATS: .bigstat{padding:14px 26px 12px; min-width:150px} num 88/900, lbl 15/700 .16em t3
	if (viewer.hud_stats) {
		const char *pool = (me->active_weapon & (IT_SHOTGUN_ | IT_SUPER_SHOTGUN_)) ? "SHELLS" : (me->active_weapon & (IT_NAILGUN_ | IT_SUPER_NAILGUN_)) ? "NAILS" :
			(me->active_weapon & (IT_GRENADE_LAUNCHER_ | IT_ROCKET_LAUNCHER_)) ? "ROCKETS" : (me->active_weapon & IT_LIGHTNING_) ? "CELLS" : "";
		ImU32 pool_col = !strcmp(pool, "SHELLS") ? gold : !strcmp(pool, "NAILS") ? blue : !strcmp(pool, "ROCKETS") ? orange : purple;
		const char *wab = (me->active_weapon & IT_SHOTGUN_) ? "SG" : (me->active_weapon & IT_SUPER_SHOTGUN_) ? "SSG" : (me->active_weapon & IT_NAILGUN_) ? "NG" :
			(me->active_weapon & IT_SUPER_NAILGUN_) ? "SNG" : (me->active_weapon & IT_GRENADE_LAUNCHER_) ? "GL" : (me->active_weapon & IT_ROCKET_LAUNCHER_) ? "RL" :
			(me->active_weapon & IT_LIGHTNING_) ? "LG" : "AXE";
		int hp = std::max(0, me->health);
		ImU32 ac = me->armor > 0 ? tiers[me->armor_type & 3] : t4;
		float y0 = 892, y1 = 1020;
		for (int i = 0; i < 3; i++) {
			float cx = 960 + (i - 1) * 236, x0 = cx - 104, x1 = cx + 104;
			h.Panel(x0, y0, x1, y1);
			if (i == 0) snprintf(buf, sizeof(buf), "%d", me->armor);
			else if (i == 1) snprintf(buf, sizeof(buf), "%d", hp);
			else snprintf(buf, sizeof(buf), "%s", pool[0] ? va_imgui("%d", me->ammo) : "\xE2\x80\x93");
			ImU32 nc = i == 0 ? ac : i == 1 ? hp_col(hp) : t1;
			float wnum = h.W(K, 88, buf, -0.01f);
			h.Text(K, cx - wnum * 0.5f, y0 + 2, 88, nc, buf, -0.01f);
			float ly = y1 - 12 - 18;
			if (i == 0) {
				float wl = h.W(B, 15, "ARMOR", 0.16f) + (me->armor > 0 ? 22 : 0), lx = cx - wl * 0.5f;
				if (me->armor > 0) { QhlanShield(h.dl, h.P(lx, ly + 1), h.F(18), ac); lx += 22; }
				h.Text(B, lx, ly, 15, t3, "ARMOR", 0.16f, false);
			}
			else if (i == 1) {
				h.Text(B, cx - h.W(B, 15, "HEALTH", 0.16f) * 0.5f, ly, 15, t3, "HEALTH", 0.16f, false);
			}
			else {
				const char *dot = " \xC2\xB7 ";
				float w1 = h.W(B, 15, wab, 0.16f), w2 = pool[0] ? h.W(B, 15, dot) : 0, w3 = pool[0] ? h.W(B, 15, pool, 0.16f) : 0;
				float lx = cx - (w1 + w2 + w3) * 0.5f;
				h.Text(B, lx, ly, 15, t2, wab, 0.16f, false);
				if (pool[0]) {
					h.Text(B, lx + w1, ly, 15, t4, dot, 0, false);
					h.Text(B, lx + w1 + w2, ly, 15, pool_col, pool, 0.16f, false);
				}
			}
		}
	}

	// WEAPONS: .weps{padding:8px; gap:6px} .wep{23/800 .03em; padding:9px 12px 7px; min-width:46px; r6}
	if (viewer.hud_weapons) {
		static const struct { const char *l; int bit; } weps[] = {
			{ "SG", IT_SHOTGUN_ }, { "SSG", IT_SUPER_SHOTGUN_ }, { "NG", IT_NAILGUN_ }, { "SNG", IT_SUPER_NAILGUN_ },
			{ "GL", IT_GRENADE_LAUNCHER_ }, { "RL", IT_ROCKET_LAUNCHER_ }, { "LG", IT_LIGHTNING_ },
		};
		float cw[7], total = 16;
		for (int i = 0; i < 7; i++) { cw[i] = std::max(46.0f, h.W(K, 23, weps[i].l, 0.03f) + 24); total += cw[i] + (i ? 6 : 0); }
		float x = 960 - total * 0.5f, y = 1028, hh = 8 + 40 + 8;
		h.dl->AddRectFilled(h.P(x, y), h.P(x + total, y + hh), IM_COL32(10, 15, 10, 138), h.F(14));
		h.dl->AddRect(h.P(x, y), h.P(x + total, y + hh), IM_COL32(150, 190, 130, 41), h.F(14), 1.0f);
		x += 8;
		for (int i = 0; i < 7; i++) {
			bool own = (me->items & weps[i].bit) != 0, act = (me->active_weapon & weps[i].bit) != 0;
			ImVec2 a = h.P(x, y + 8), b = h.P(x + cw[i], y + 8 + 40);
			if (act) {
				h.Glow(x, y + 8, x + cw[i], y + 48, 6, green, 0.35f);
				h.dl->AddRectFilled(a, b, green, h.F(6));
				h.dl->AddRect(a, b, IM_COL32(143, 224, 95, 255), h.F(6), 1.0f);
			}
			else if (own) {
				h.dl->AddRectFilled(a, b, IM_COL32(255, 255, 255, 13), h.F(6));
				h.dl->AddRect(a, b, IM_COL32(180, 210, 160, 41), h.F(6), 1.0f);
			}
			else {
				// dashed 1px line-2 border
				for (float dx = 0; dx < cw[i]; dx += 6) {
					h.dl->AddLine(h.P(x + dx, y + 8), h.P(x + std::min(dx + 3, cw[i]), y + 8), line2, 1.0f);
					h.dl->AddLine(h.P(x + dx, y + 48), h.P(x + std::min(dx + 3, cw[i]), y + 48), line2, 1.0f);
				}
				for (float dy = 0; dy < 40; dy += 6) {
					h.dl->AddLine(h.P(x, y + 8 + dy), h.P(x, y + 8 + std::min(dy + 3, 40.0f)), line2, 1.0f);
					h.dl->AddLine(h.P(x + cw[i], y + 8 + dy), h.P(x + cw[i], y + 8 + std::min(dy + 3, 40.0f)), line2, 1.0f);
				}
			}
			float tw = h.W(K, 23, weps[i].l, 0.03f);
			h.Text(K, x + (cw[i] - tw) * 0.5f, y + 14, 23, act ? IM_COL32(6, 33, 10, 255) : own ? t1 : t4, weps[i].l, 0.03f, own && !act);
			x += cw[i] + 6;
		}
	}

	// AMMO POOLS: .pool{padding:6px 11px 6px 8px; gap:8px} pip 5px glow, v 27/800, k mono 10 .1em t4
	if (viewer.hud_ammo) {
		struct Pool { int v; ImU32 c; const char *k; int bits; } pools[4] = {
			{ me->shells, gold, "SH", IT_SHOTGUN_ | IT_SUPER_SHOTGUN_ }, { me->nails, blue, "NA", IT_NAILGUN_ | IT_SUPER_NAILGUN_ },
			{ me->rockets, orange, "RO", IT_GRENADE_LAUNCHER_ | IT_ROCKET_LAUNCHER_ }, { me->cells, purple, "CE", IT_LIGHTNING_ } };
		float pw[4], total = 16;
		for (int i = 0; i < 4; i++) {
			snprintf(buf, sizeof(buf), "%d", pools[i].v);
			pw[i] = 8 + 5 + 8 + h.W(K, 27, buf) + 8 + h.W(B, 10, pools[i].k, 0.1f) + 11;
			total += pw[i] + (i ? 8 : 0);
		}
		float x = 1884 - total, y = 1024, hh = 8 + 40 + 8;
		h.dl->AddRectFilled(h.P(x, y), h.P(x + total, y + hh), IM_COL32(10, 15, 10, 126), h.F(14));
		h.dl->AddRect(h.P(x, y), h.P(x + total, y + hh), IM_COL32(150, 190, 130, 36), h.F(14), 1.0f);
		x += 8;
		for (int i = 0; i < 4; i++) {
			bool act = (me->active_weapon & pools[i].bits) != 0;
			ImVec2 a = h.P(x, y + 8), b = h.P(x + pw[i], y + 48);
			h.dl->AddRectFilled(a, b, act ? alpha(pools[i].c, 0.16f) : IM_COL32(255, 255, 255, 9), h.F(6));
			if (act) h.dl->AddRect(a, b, alpha(pools[i].c, 0.55f), h.F(6), 1.0f);
			h.Glow(x + 8, y + 16, x + 13, y + 40, 3, pools[i].c, 0.3f);
			h.dl->AddRectFilled(h.P(x + 8, y + 16), h.P(x + 13, y + 40), pools[i].c, h.F(3));
			snprintf(buf, sizeof(buf), "%d", pools[i].v);
			h.Text(K, x + 21, y + 9, 27, pools[i].c, buf);
			h.Text(B, x + 21 + h.W(K, 27, buf) + 8, y + 24, 10, act ? alpha(pools[i].c, 0.8f) : t4, pools[i].k, 0.1f, false);
			x += pw[i] + 8;
		}
	}
}

// Broadcast controls on screen? Out of the stream: binds only = never; on mouse move =
// after 3 s without moving the mouse they go away, moving it brings them back.
static bool BroadcastControlsVisible()
{
	static double last_move = 0;
	ImGuiIO &io = ImGui::GetIO();
	if (io.MouseDelta.x != 0 || io.MouseDelta.y != 0 || ImGui::IsAnyMouseDown() || last_move == 0) {
		last_move = ImGui::GetTime();
	}
	return viewer.bc_panel == 2 || (viewer.bc_panel == 1 && ImGui::GetTime() - last_move <= 3.0);
}

// broadcast mode window: HUD pieces, every player as a camera, split layouts
static void DrawBroadcastWindow(const mui_viewer_status_t &st, const mui_viewer_player_t *players, int player_count)
{
	if (!BroadcastControlsVisible()) {
		ImGui::SetMouseCursor(ImGuiMouseCursor_None);
		return;
	}
	if (ImGui::IsMouseClicked(ImGuiMouseButton_Left)) {
		MUI_Viewer_AutoTouch();   // a click in the controls takes the cameras back
	}
	ImGui::SetNextWindowPos(ImVec2(S(18), S(18)), ImGuiCond_FirstUseEver);
	ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(S(14), S(12)));
	ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, S(10));
	ImGui::Begin("##broadcast", nullptr, ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_AlwaysAutoResize);
	ImGui::PopStyleVar(2);
	if (ImGui::IsWindowHovered() && !ImGui::IsAnyItemHovered()) {
		ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeAll);
	}
	bool split = MUI_Viewer_CvarValue("cl_multiview") >= 2;
	{
		FontSize fs(FONT_BODY, backend.font_bold);
		ImGui::TextUnformatted("Broadcast");
	}
	ImGui::SameLine(0, S(20));
	if (!st.live) {   // a live stream has no pause and no demo mode
		if (ViewerIconButton("##bc_play", st.paused ? ICON_PLAY : ICON_PAUSE, S(40), true)) MUI_Viewer_TogglePause();
		ImGui::SameLine();
		if (ImGui::Button("Demo mode")) viewer.broadcast = false;
		ImGui::SetItemTooltip("Back to the timeline, map and kills");
		ImGui::SameLine();
	}
	else {
		TextDim("LIVE");
		ImGui::SameLine();
	}
	if (ViewerIconButton("##bc_hide", ICON_HIDE, S(30))) viewer.hidden = true;
	ImGui::SetItemTooltip("Hide this window, keep the HUD");
	ImGui::SameLine();
	static const char *panel_names[] = { "Panel: binds only", "Panel: on mouse move", "Panel: always" };
	ImGui::SetNextItemWidth(S(190));
	ImGui::Combo("##bc_panel", &viewer.bc_panel, panel_names, IM_ARRAYSIZE(panel_names));
	ImGui::SetItemTooltip("binds only: this window never shows, drive it with viewer_* binds\n(viewer_panel 1 brings it back)");

	// HUD pieces
	ImGui::Spacing();
	TextDim(split ? "HUD (split: score and a name tag per view)" : "HUD");
	struct Piece { const char *label; bool *on; } pieces[] = {
		{ "Score", &viewer.hud_score }, { "Clock", &viewer.hud_clock }, { "Kill feed", &viewer.hud_feed },
		{ "Team", &viewer.hud_team }, { "Health/Armor", &viewer.hud_stats }, { "Weapons", &viewer.hud_weapons },
		{ "Ammo", &viewer.hud_ammo }, { "Powerup", &viewer.hud_powerup }, { "POV", &viewer.hud_pov },
		{ "Map", &viewer.hud_map }, { "Map 3D", &viewer.map3d }, { "Heatmap", &viewer.hud_heat },
	};
	for (int i = 0; i < IM_ARRAYSIZE(pieces); i++) {
		if (i % 3) ImGui::SameLine();
		if (*pieces[i].on ? AccentButton(pieces[i].label, ImVec2(S(104), 0)) : ImGui::Button(pieces[i].label, ImVec2(S(104), 0))) *pieces[i].on = !*pieces[i].on;
	}
	if (ImGui::Button("All on", ImVec2(S(104), 0))) for (auto &p : pieces) if (p.on != &viewer.map3d) *p.on = true;
	ImGui::SameLine();
	if (ImGui::Button("All off", ImVec2(S(104), 0))) for (auto &p : pieces) if (p.on != &viewer.map3d) *p.on = false;

	// cameras: one column per team, click = that player full screen
	ImGui::Spacing();
	TextDim("Camera");
	{
		int auto_state = MUI_Viewer_AutoState();
		ImGui::SameLine();
		const char *auto_label = auto_state == 2 ? "Auto: directing##bc_auto" : auto_state == 1 ? "Auto: waiting##bc_auto" : "Auto: off##bc_auto";
		if (auto_state ? AccentButton(auto_label) : ImGui::Button(auto_label)) MUI_Viewer_AutoSet(-1);
		ImGui::SetItemTooltip("viewer_auto: picks the cameras after 10 s without camera clicks");
	}
	char team_a[32] = "", team_b[32] = "";
	bool two = MUI_Viewer_Teams(team_a, team_b, sizeof(team_a)) != 0;
	float col_w = S(160);
	for (int c = 0; c < (two ? 2 : 1); c++) {
		if (c) ImGui::SameLine();
		ImGui::BeginGroup();
		int number = c * 4;   // viewer_cam numbers: 1-4 team A, 5-8 team B
		if (two) {
			const char *tn = c ? team_b : team_a;
			const mui_viewer_player_t *any = nullptr;
			for (int i = 0; i < player_count; i++) if (!strcmp(players[i].team, tn)) { any = &players[i]; break; }
			ImGui::PushStyleColor(ImGuiCol_Text, ImGui::ColorConvertU32ToFloat4(PaletteU32(any ? any->top_color : 0)));
			ImGui::TextUnformatted(tn);
			ImGui::PopStyleColor();
		}
		for (int i = 0; i < player_count; i++) {
			const mui_viewer_player_t &p = players[i];
			if (two && strcmp(p.team, c ? team_b : team_a)) continue;
			ImGui::PushID(p.slot);
			number++;
			bool live = !split && st.tracked == p.slot;
			const char *label = two && number <= 8 ? va_imgui("%d  %s", number, p.name) : p.name;
			if (live ? AccentButton(label, ImVec2(col_w, 0)) : ImGui::Button(label, ImVec2(col_w, 0))) {
				MUI_Viewer_TrackSingle(p.slot);
			}
			if (two && number <= 8) ImGui::SetItemTooltip("viewer_cam %d", number);
			ImGui::PopID();
		}
		ImGui::EndGroup();
	}

	// split layouts (the client splits only demos and QTV)
	if (st.observe) {
		ImGui::End();
		return;
	}
	ImGui::Spacing();
	TextDim("Split");
	if (two) {
		if (ImGui::Button(va_imgui("%s##bc_a", team_a))) MUI_Viewer_SplitTeams(1);
		ImGui::SameLine();
		if (ImGui::Button(va_imgui("%s##bc_b", team_b))) MUI_Viewer_SplitTeams(2);
		ImGui::SameLine();
		if (ImGui::Button("2 + 2##bc")) MUI_Viewer_SplitTeams(3);
		ImGui::SameLine();
	}
	if (!split ? AccentButton("Single##bc") : ImGui::Button("Single##bc")) MUI_Command("cl_multiview 0");
	ImGui::End();
}

void DrawViewerTransport(const mui_viewer_status_t &st, const mui_viewer_kill_t *kills, int kill_count, ImVec2 pos, ImVec2 size)
{
	if (viewer.bar_hidden) {
		// only a small button at the bottom to bring the bar back
		ImGuiIO &io = ImGui::GetIO();
		ImGui::SetNextWindowPos(ImVec2(io.DisplaySize.x * 0.5f, io.DisplaySize.y - S(10)), ImGuiCond_Always, ImVec2(0.5f, 1));
		ImGui::SetNextWindowBgAlpha(0.6f);
		ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, S(8));
		ImGui::Begin("##viewer_bar_show", nullptr, ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_AlwaysAutoResize);
		ImGui::PopStyleVar();
		if (ViewerIconButton("##bar_show", ICON_UP, S(56))) {
			viewer.bar_hidden = false;
		}
		ImGui::SetItemTooltip("Show the timeline");
		ImGui::End();
		return;
	}
	ImGui::SetNextWindowPos(pos);
	ImGui::SetNextWindowSize(size);
	ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(S(18), S(14)));
	ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, S(10));
	ImGui::Begin("##viewer_transport", nullptr, ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings);
	ImGui::PopStyleVar(2);

	ImDrawList *dl = ImGui::GetWindowDrawList();
	char now[16], total[16];
	float right = ContentRight();

	// prev kill, -10s, play / pause, +10s, next kill
	float icon_w = S(40);
	if (ViewerIconButton("##prev_kill", ICON_PREV_KILL, icon_w)) {
		MUI_Viewer_StepKill(-1, viewer.filter_slot < 0 ? nullptr : viewer.filter_name);
	}
	ImGui::SetItemTooltip("Previous kill");
	ImGui::SameLine();
	if (ViewerIconButton("##back10", ICON_BACK, icon_w)) {
		MUI_Viewer_Seek(std::max(0.0, st.time - 10.0));
	}
	ImGui::SetItemTooltip("Back 10 seconds");
	ImGui::SameLine();
	if (ViewerIconButton("##play", st.paused ? ICON_PLAY : ICON_PAUSE, S(56), true)) {
		MUI_Viewer_TogglePause();
	}
	ImGui::SetItemTooltip(st.paused ? "Play" : "Pause");
	ImGui::SameLine();
	if (ViewerIconButton("##fwd10", ICON_FORWARD, icon_w)) {
		MUI_Viewer_Seek(st.time + 10.0);
	}
	ImGui::SetItemTooltip("Forward 10 seconds");
	ImGui::SameLine();
	if (ViewerIconButton("##next_kill", ICON_NEXT_KILL, icon_w)) {
		MUI_Viewer_StepKill(1, viewer.filter_slot < 0 ? nullptr : viewer.filter_name);
	}
	ImGui::SetItemTooltip("Next kill");
	ImGui::SameLine(0, S(14));
	FormatDemoTime(now, sizeof(now), viewer.dragging ? viewer.drag_time : st.time);
	FormatDemoTime(total, sizeof(total), st.length);
	ImGui::AlignTextToFramePadding();
	ImGui::Text("%s", now);
	ImGui::SameLine(0, S(4));
	TextDim("/ %s", total);

	static const float speeds[] = { 0.25f, 0.5f, 1.0f, 2.0f, 4.0f };
	static const char *speed_names[] = { "0.25x", "0.5x", "1x", "2x", "4x" };
	float speeds_w = 0;
	for (const char *n : speed_names) {
		speeds_w += ImGui::CalcTextSize(n).x + ImGui::GetStyle().FramePadding.x * 2 + ImGui::GetStyle().ItemSpacing.x;
	}
	float items_w = ImGui::CalcTextSize("Powerups").x + ImGui::CalcTextSize("Armor/Mega").x + ImGui::GetStyle().FramePadding.x * 4 + ImGui::GetStyle().ItemSpacing.x * 2 + S(12);
	float small_w = (S(30) + ImGui::GetStyle().ItemSpacing.x) * 2 + items_w;
	ImGui::SameLine(std::max(ImGui::GetCursorPosX() + S(20), right - speeds_w - small_w));
	for (int i = 0; i < IM_ARRAYSIZE(speeds); i++) {
		if (i > 0) {
			ImGui::SameLine();
		}
		bool current = !st.paused && fabsf(st.speed - speeds[i]) < 0.01f;
		if (current ? AccentButton(speed_names[i]) : ImGui::Button(speed_names[i])) {
			MUI_Viewer_SetSpeed(speeds[i]);
		}
	}
	// item lane toggles: lit = shown
	ImGui::SameLine(0, S(12));
	if (viewer.items_power ? AccentButton("Powerups") : ImGui::Button("Powerups")) {
		viewer.items_power = !viewer.items_power;
	}
	ImGui::SetItemTooltip("Quad, pent and ring pickups under the timeline");
	ImGui::SameLine();
	if (viewer.items_armor ? AccentButton("Armor/Mega") : ImGui::Button("Armor/Mega")) {
		viewer.items_armor = !viewer.items_armor;
	}
	ImGui::SetItemTooltip("Red armor, yellow armor and mega pickups under the timeline");
	ImGui::SameLine();
	if (ViewerIconButton("##bar_small", viewer.bar_small ? ICON_UP : ICON_DOWN, S(30))) {
		viewer.bar_small = !viewer.bar_small;
	}
	ImGui::SetItemTooltip(viewer.bar_small ? "Show kill icons" : "Shrink the bar");
	ImGui::SameLine();
	if (ViewerIconButton("##bar_hide", ICON_HIDE, S(30))) {
		viewer.bar_hidden = true;
	}
	ImGui::SetItemTooltip("Hide the timeline");

	// timeline
	ImGui::Spacing();
	float bar_h = viewer.bar_small ? S(20) : S(62);
	ImVec2 bar_min = ImGui::GetCursorScreenPos();
	ImVec2 bar_max(bar_min.x + ImGui::GetContentRegionAvail().x, bar_min.y + bar_h);
	ImGui::InvisibleButton("##timeline", ImVec2(bar_max.x - bar_min.x, bar_h));
	bool hovered = ImGui::IsItemHovered(), active = ImGui::IsItemActive();
	double length = std::max(1.0, st.length);
	auto time_at = [&](float x) { return length * std::min(1.0f, std::max(0.0f, (x - bar_min.x) / (bar_max.x - bar_min.x))); };
	auto x_at = [&](double t) { return bar_min.x + (float)(std::min(1.0, std::max(0.0, t / length))) * (bar_max.x - bar_min.x); };

	if (active) {
		viewer.dragging = true;
		viewer.drag_time = time_at(ImGui::GetMousePos().x);
	}
	else if (viewer.dragging) {
		// seek once, on release
		viewer.dragging = false;
		MUI_Viewer_Seek(viewer.drag_time);
	}

	float track_y = bar_max.y - S(17);   // room below for the item lane
	float track_h = S(10);
	float track_r = track_h * 0.5f;
	dl->AddRectFilled(ImVec2(bar_min.x - track_r, track_y - track_r), ImVec2(bar_max.x + track_r, track_y + track_r), IM_COL32(255, 255, 255, 28), track_r);
	double head = viewer.dragging ? viewer.drag_time : st.time;
	dl->AddRectFilled(ImVec2(bar_min.x - track_r, track_y - track_r), ImVec2(x_at(head) + track_r, track_y + track_r), Col(COLOR_ACCENT, 0.85f), track_r);
	if (st.scanning) {
		dl->AddRectFilled(ImVec2(bar_min.x, bar_max.y - S(2)), ImVec2(bar_min.x + (bar_max.x - bar_min.x) * st.scan_progress, bar_max.y), Col(COLOR_GOOD, 0.8f));
	}

	// kill markers: taller for the player being watched
	enum { VIEWER_LANES = 2 };
	float lane_right[VIEWER_LANES] = { -FLT_MAX, -FLT_MAX };
	int hovered_kill = -1;
	float best = S(5);
	for (int i = 0; i < kill_count; i++) {
		const mui_viewer_kill_t &k = kills[i];
		float x = x_at(k.time);
		bool mine = k.killer_slot == st.tracked && k.killer_slot >= 0;
		int color = k.killer_slot >= 0 ? k.killer_color : k.victim_color;
		ImU32 ring = PaletteU32(color, mine ? 1.0f : 0.8f);
		// tick on the track always marks the exact time
		dl->AddCircleFilled(ImVec2(x, track_y), mine ? S(3) : S(2.2f), ring);

		// weapon icon from the player's own HUD (sb_weapons), text tag as fallback
		float uv[4];
		int iw = 0, ih = 0;
		unsigned int icon = MUI_WeaponIcon(k.weapon, k.weapon_index, uv, &iw, &ih);
		char wtag[16];
		ImVec2 ts(0, 0);
		float fs = ImGui::GetFontSize() * 0.6f;
		float ih_px = S(12), iw_px = 0, cw;
		if (icon && iw > 0 && ih > 0) {
			iw_px = ih_px * iw / ih;
			cw = iw_px + S(6);
		}
		else {
			const char *wsrc = k.weapon[0] ? k.weapon : (k.type == MUI_KILL_SUICIDE ? "x" : "?");
			int wi = 0;
			for (; wsrc[wi] && wi < (int)sizeof(wtag) - 1; wi++) wtag[wi] = (char)toupper((unsigned char)wsrc[wi]);
			wtag[wi] = 0;
			ts = ImGui::GetFont()->CalcTextSizeA(fs, FLT_MAX, 0.0f, wtag);
			cw = ts.x + S(8);
		}

		// stack cards in lanes so they never overlap; no free lane = tick only
		float ch = ih_px + S(4);
		float left = x - cw * 0.5f;
		int lane = -1;
		for (int l = 0; l < VIEWER_LANES; l++) {
			if (left >= lane_right[l] + S(2)) {
				lane = l;
				break;
			}
		}
		if (lane >= 0 && !viewer.bar_small) {
			lane_right[lane] = left + cw;
			float bottom = track_y - track_r - S(4) - lane * (ch + S(3));
			ImVec2 pmin(left, bottom - ch), pmax(left + cw, bottom);
			dl->AddLine(ImVec2(x, pmax.y), ImVec2(x, track_y - track_r), PaletteU32(color, 0.35f), S(1));
			dl->AddRectFilled(ImVec2(pmin.x, pmin.y + S(1)), ImVec2(pmax.x, pmax.y + S(1)), IM_COL32(0, 0, 0, 150), S(4));
			if (k.powerups) {
				dl->AddRectFilled(ImVec2(pmin.x - S(2), pmin.y - S(2)), ImVec2(pmax.x + S(2), pmax.y + S(2)), PowerupColor(k.powerups, 0.45f), S(6));
			}
			dl->AddRectFilled(pmin, pmax, k.powerups ? PowerupColor(k.powerups, 0.55f) : IM_COL32(12, 13, 16, 230), S(4));
			dl->AddRect(pmin, pmax, ring, S(4), mine ? S(2) : S(1.2f));
			if (iw_px > 0) {
				dl->AddImage(ImTextureRef((ImTextureID)(intptr_t)icon), ImVec2(x - iw_px * 0.5f, pmin.y + S(2)), ImVec2(x + iw_px * 0.5f, pmin.y + S(2) + ih_px),
					ImVec2(uv[0], uv[1]), ImVec2(uv[2], uv[3]), IM_COL32(255, 255, 255, mine ? 255 : 210));
			}
			else {
				dl->AddText(ImGui::GetFont(), fs, ImVec2(x - ts.x * 0.5f, pmin.y + (ch - ts.y) * 0.5f), ring, wtag);
			}
		}
		if (hovered && fabsf(ImGui::GetMousePos().x - x) < best) {
			best = fabsf(ImGui::GetMousePos().x - x);
			hovered_kill = i;
		}
	}
	// item lane under the track: powerups as 30 s bars, armor / mega as dots (optional)
	int item_count = 0;
	const mui_viewer_item_t *items = MUI_Viewer_Items(&item_count);
	int hovered_item = -1;
	float lane_y = track_y + track_r + S(6);
	float mouse_x = ImGui::GetMousePos().x, mouse_y = ImGui::GetMousePos().y;
	bool mouse_in_lane = hovered && mouse_y > lane_y - S(6);
	float best_item = S(6);
	for (int i = 0; i < item_count; i++) {
		const mui_viewer_item_t &it = items[i];
		if (st.match_start > 0 && it.time < st.match_start) {
			continue;   // prewar pickups
		}
		bool power = it.type <= MUI_ITEM_RING;
		if (power ? !viewer.items_power : !viewer.items_armor) {
			continue;
		}
		static const ImU32 item_cols[MUI_ITEM_COUNT] = {
			IM_COL32(70, 130, 255, 255), IM_COL32(235, 60, 60, 255), IM_COL32(230, 200, 50, 255),
			IM_COL32(210, 50, 50, 255), IM_COL32(240, 200, 40, 255), IM_COL32(120, 220, 120, 255),
		};
		float x = x_at(it.time);
		if (power) {
			float x2 = x_at(it.time + 30.0);
			dl->AddRectFilled(ImVec2(x, lane_y - S(2.5f)), ImVec2(std::max(x2, x + S(3)), lane_y + S(2.5f)), item_cols[it.type], S(2.5f));
			dl->AddCircleFilled(ImVec2(x, lane_y), S(3.5f), item_cols[it.type]);
		}
		else {
			dl->AddCircleFilled(ImVec2(x, lane_y), S(2.5f), item_cols[it.type]);
		}
		if (mouse_in_lane && fabsf(mouse_x - x) < best_item) {
			best_item = fabsf(mouse_x - x);
			hovered_item = i;
		}
	}

	dl->AddCircleFilled(ImVec2(x_at(head), track_y), S(7), Col(COLOR_TEXT));

	if (hovered && hovered_item >= 0) {
		static const char *item_names[MUI_ITEM_COUNT] = { "quad", "pent", "ring", "red armor", "yellow armor", "mega" };
		const mui_viewer_item_t &it = items[hovered_item];
		char t[16];
		FormatDemoTime(t, sizeof(t), it.time);
		ImGui::SetTooltip("%s  %s took %s", t, it.player, item_names[it.type]);
		if (ImGui::IsMouseClicked(ImGuiMouseButton_Right)) {
			MUI_Viewer_Track(it.slot);
			MUI_Viewer_Seek(it.time - 3.0);
		}
	}
	else if (hovered) {
		char t[16];
		if (hovered_kill >= 0) {
			const mui_viewer_kill_t &k = kills[hovered_kill];
			FormatDemoTime(t, sizeof(t), k.time);
			if (k.killer[0]) {
				char wbuf[32];
				ImGui::SetTooltip("%s  %s %s %s%s", t, k.killer, k.weapon[0] ? WeaponWord(k.weapon, wbuf, sizeof(wbuf)) : KillVerb(k), k.victim,
					(k.powerups & MUI_POWERUP_PENT) ? "  [pent]" : (k.powerups & MUI_POWERUP_QUAD) ? "  [quad]" : "");
			}
			else {
				ImGui::SetTooltip("%s  %s %s", t, k.victim, KillVerb(k));
			}
			if (ImGui::IsMouseClicked(ImGuiMouseButton_Right)) {
				ViewerJumpToKill(k);
			}
		}
		else {
			FormatDemoTime(t, sizeof(t), time_at(ImGui::GetMousePos().x));
			ImGui::SetTooltip("%s", t);
		}
	}

	ImGui::End();
}

void DrawViewer()
{
	mui_viewer_status_t st;
	MUI_Viewer_Status(&st);
	viewer_clock_offset = st.match_start > 0 ? st.match_start : 0;
	if (!st.active) {
		// the demo ended or was stopped
		SetPage(MUI_PAGE_HOME);
		return;
	}
	if (st.live) {
		viewer.broadcast = true;   // the demo mode needs a whole demo file
	}

	static mui_viewer_player_t players[32];
	int player_count = MUI_Viewer_Players(players, IM_ARRAYSIZE(players));
	int kill_count = 0;
	const mui_viewer_kill_t *kills = MUI_Viewer_Kills(&kill_count);

	if (viewer.broadcast) {
		DrawBroadcastHud(st, players, player_count, kills, kill_count);
	}

	ImGuiIO &io = ImGui::GetIO();
	float margin = S(18);
	float transport_h = viewer.bar_hidden ? S(30) : viewer.bar_small ? S(106) : S(148);
	if (viewer.hidden && viewer.broadcast && !BroadcastControlsVisible()) {
		return;   // nothing but the HUD on the stream
	}
	if (viewer.hidden) {
		// only a small button to bring the viewer back
		ImGui::SetNextWindowPos(ImVec2(io.DisplaySize.x - margin, margin), ImGuiCond_Always, ImVec2(1, 0));
		ImGui::SetNextWindowBgAlpha(0.6f);
		ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, S(8));
		ImGui::Begin("##viewer_show", nullptr, ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_AlwaysAutoResize);
		ImGui::PopStyleVar();
		if (AccentButton("Show viewer")) {
			viewer.hidden = false;
		}
		ImGui::SetItemTooltip("Show the demo viewer");
		ImGui::End();
		return;
	}
	if (viewer.broadcast) {
		DrawBroadcastWindow(st, players, player_count);
		return;
	}
	float side_w = viewer.collapsed ? std::min(S(260), io.DisplaySize.x * 0.3f) : std::min(S(420), io.DisplaySize.x * 0.4f);
	float side_h = io.DisplaySize.y - transport_h - margin * 3;
	if (viewer.collapsed) {
		side_h = std::min(side_h, side_w + S(64));
	}

	// side panel: map and kills
	// collapsed: a small minimap window the user can drag anywhere
	ImGui::SetNextWindowPos(ImVec2(io.DisplaySize.x - side_w - margin, margin), viewer.collapsed ? ImGuiCond_FirstUseEver : ImGuiCond_Always);
	ImGui::SetNextWindowSize(ImVec2(side_w, side_h));
	ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(S(16), S(14)));
	ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, S(10));
	ImGui::Begin(viewer.collapsed ? "##viewer_minimap" : "##viewer_side", nullptr,
		ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoSavedSettings | (viewer.collapsed ? 0 : ImGuiWindowFlags_NoMove));
	if (viewer.collapsed && ImGui::IsWindowHovered() && !ImGui::IsAnyItemHovered()) {
		ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeAll);
	}
	ImGui::PopStyleVar(2);

	float right = ContentRight();
	{
		FontSize fs(FONT_LARGE, backend.font_bold);
		ImGui::TextUnformatted(st.map[0] ? st.map : "Demo");
	}
	// collapsed minimap is narrow: no room for the Broadcast button there
	float close_w = S(64), hide_w = S(30), bc_w = viewer.collapsed ? 0 : ImGui::CalcTextSize("Broadcast").x + ImGui::GetStyle().FramePadding.x * 2 + ImGui::GetStyle().ItemSpacing.x;
	ImGui::SameLine(right - close_w - hide_w * 2 - bc_w - ImGui::GetStyle().ItemSpacing.x * 2);
	if (!viewer.collapsed) {
		if (ImGui::Button("Broadcast")) {
			viewer.broadcast = true;
		}
		ImGui::SetItemTooltip("Broadcast mode: HUD for viewers and camera director");
		ImGui::SameLine();
	}
	if (ImGui::Button("_", ImVec2(hide_w, 0))) {
		viewer.hidden = true;
	}
	ImGui::SetItemTooltip("Hide everything, leave a button to come back");
	ImGui::SameLine();
	if (ImGui::Button(viewer.collapsed ? "<" : ">", ImVec2(hide_w, 0))) {
		viewer.collapsed = !viewer.collapsed;
	}
	ImGui::SetItemTooltip(viewer.collapsed ? "Show panel" : "Hide panel, keep the minimap");
	ImGui::SameLine();
	if (ImGui::Button("Close", ImVec2(close_w, 0))) {
		MUI_CloseMenu();
	}
	if (!viewer.collapsed) {
		TextDim("%s", st.demo);
	}
	ImGui::Spacing();

	float map_size = ImGui::GetContentRegionAvail().x;
	map_size = viewer.collapsed ? std::min(map_size, ImGui::GetContentRegionAvail().y) : std::min(map_size, side_h * 0.5f);
	ImVec2 map_min = ImGui::GetCursorScreenPos();
	ImGui::Dummy(ImVec2(ImGui::GetContentRegionAvail().x, map_size));
	DrawViewerMap(ImGui::GetWindowDrawList(), map_min, ImVec2(map_min.x + ImGui::GetContentRegionAvail().x, map_min.y + map_size), st, players, player_count, true);

	if (viewer.collapsed) {
		ImGui::End();
		DrawViewerTransport(st, kills, kill_count, ImVec2(margin, io.DisplaySize.y - transport_h - margin),
			ImVec2(io.DisplaySize.x - margin * 2, transport_h));
		return;
	}
	// heatmap picker: off, each player, then each team
	{
		char team_a[32], team_b[32], plain_a[32] = "", plain_b[32] = "";
		bool teams = MUI_Viewer_Teams(team_a, team_b, sizeof(team_a)) != 0;
		if (teams) {
			MUI_PlainText(plain_a, team_a, sizeof(plain_a));
			MUI_PlainText(plain_b, team_b, sizeof(plain_b));
		}
		const char *preview = "Heatmap: off";
		char buf[64];
		if (viewer.heat_mode == 1 || (!teams && viewer.heat_mode < 100)) {
			viewer.heat_mode = 0; // no "everyone" heatmap: a player, or at most a team
		}
		if (viewer.heat_mode == 2 || viewer.heat_mode == 3) {
			snprintf(buf, sizeof(buf), "Heatmap: team %s", viewer.heat_mode == 2 ? plain_a : plain_b);
			preview = buf;
		}
		else if (viewer.heat_mode >= 100) {
			snprintf(buf, sizeof(buf), "Heatmap: player");
			for (int i = 0; i < player_count; i++) {
				if (players[i].slot == viewer.heat_mode - 100) {
					snprintf(buf, sizeof(buf), "Heatmap: %s", players[i].name);
				}
			}
			preview = buf;
		}
		float until_w = ImGui::CalcTextSize("Until now").x + ImGui::GetFrameHeight() + S(16);
		ImGui::SetNextItemWidth(-until_w);
		if (ImGui::BeginCombo("##viewer_heat", preview)) {
			if (ImGui::Selectable("Off", viewer.heat_mode == 0)) viewer.heat_mode = 0;
			ImGui::Separator();
			for (int i = 0; i < player_count; i++) {
				ImGui::PushID(players[i].slot);
				if (ImGui::Selectable(players[i].name, viewer.heat_mode == 100 + players[i].slot)) {
					viewer.heat_mode = 100 + players[i].slot;
				}
				ImGui::PopID();
			}
			if (teams) {
				ImGui::Separator();
				if (ImGui::Selectable(va_imgui("Team %s##heat_a", plain_a), viewer.heat_mode == 2)) viewer.heat_mode = 2;
				if (ImGui::Selectable(va_imgui("Team %s##heat_b", plain_b), viewer.heat_mode == 3)) viewer.heat_mode = 3;
			}
			ImGui::EndCombo();
		}
		ImGui::SetItemTooltip("Where players spent their time (needs the whole demo read for the full picture)");
		ImGui::SameLine();
		ImGui::Checkbox("Until now", &viewer.heat_until_now);
		ImGui::SetItemTooltip("Only up to the current time; off = the whole demo");
	}

	ImGui::Spacing();
	if (st.scanning) {
		TextDim("reading demo %d%%", (int)(st.scan_progress * 100));
	}
	else {
		if (!st.scanned && st.mvd) {
			ImGui::SameLine();
			if (ImGui::SmallButton("Read whole demo")) {
				MUI_Viewer_Scan();
			}
		}
	}
	// view toggles: existing client cvars, flipped from here
	struct ViewToggle { const char *label, *cvar, *tip; bool inverted; };
	static const ViewToggle toggles[] = {
		{ "Through walls", "gl_spec_xray", "gl_spec_xray: draw players through walls", false },
		{ "Outlines", "gl_outline", "gl_outline: outline players and models", false },
		{ "Auto camera", "mvd_autotrack", "mvd_autotrack: follow the most interesting player", false },
		{ "Third person", "cl_camera_tpp", "cl_camera_tpp: camera behind the tracked player (works in every split view)", false },
	};
	// split screen picks its own players per view: auto camera would put every
	// view on the same player, so it is off while splitting
	bool splitting = MUI_Viewer_CvarValue("cl_multiview") >= 2;
	for (int i = 0; i < IM_ARRAYSIZE(toggles); i++) {
		bool camera_toggle = !strcmp(toggles[i].cvar, "mvd_autotrack");
		bool on = (MUI_Viewer_CvarValue(toggles[i].cvar) != 0) != toggles[i].inverted;
		if (i % 2) {
			ImGui::SameLine(ImGui::GetContentRegionAvail().x * 0.5f + ImGui::GetCursorStartPos().x);
		}
		// cvars like gl_outline are bit flags (1 models, 2 world): switching off keeps the
		// old value so switching on brings back exactly what the user had
		static float restore[IM_ARRAYSIZE(toggles)];
		ImGui::BeginDisabled(splitting && camera_toggle);
		bool changed = ImGui::Checkbox(toggles[i].label, &on);
		ImGui::EndDisabled();
		if (changed) {
			float cur = MUI_Viewer_CvarValue(toggles[i].cvar);
			bool want_nonzero = on != toggles[i].inverted;
			if (!want_nonzero && cur != 0) {
				restore[i] = cur;
			}
			MUI_Command(va_imgui("%s %g", toggles[i].cvar, want_nonzero ? (restore[i] != 0 ? restore[i] : 1.0f) : 0.0f));
		}
		ImGui::SetItemTooltip("%s", toggles[i].tip);
	}
	static const char *mv_names[] = { "Single view", "Split 2", "Split 3", "Split 4" };
	int views = (int)MUI_Viewer_CvarValue("cl_multiview");   // 0 off, else 2..4 views
	int mv = views >= 2 ? std::min(views, 4) - 1 : 0;
	ImGui::SetNextItemWidth(-FLT_MIN);
	if (ImGui::Combo("##viewer_multiview", &mv, mv_names, IM_ARRAYSIZE(mv_names))) {
		if (mv) {
			MUI_Command("mvd_autotrack 0; cl_chasecam 1");
		}
		MUI_Command(va_imgui("cl_multiview %d", mv ? mv + 1 : 0));
	}
	ImGui::SetItemTooltip("cl_multiview: watch several players at once");
	char team_a[32], team_b[32];
	if (MUI_Viewer_Teams(team_a, team_b, sizeof(team_a))) {
		char plain_a[32], plain_b[32];
		MUI_PlainText(plain_a, team_a, sizeof(plain_a));
		MUI_PlainText(plain_b, team_b, sizeof(plain_b));
		float bw = (ImGui::GetContentRegionAvail().x - ImGui::GetStyle().ItemSpacing.x * 2) / 3;
		if (ImGui::Button(va_imgui("%s##split_a", plain_a), ImVec2(bw, 0))) {
			MUI_Viewer_SplitTeams(1);
		}
		ImGui::SetItemTooltip("Split screen with every player of %s", plain_a);
		ImGui::SameLine();
		if (ImGui::Button(va_imgui("%s##split_b", plain_b), ImVec2(bw, 0))) {
			MUI_Viewer_SplitTeams(2);
		}
		ImGui::SetItemTooltip("Split screen with every player of %s", plain_b);
		ImGui::SameLine();
		if (ImGui::Button("2 + 2##split_mix", ImVec2(bw, 0))) {
			MUI_Viewer_SplitTeams(3);
		}
		ImGui::SetItemTooltip("Split screen with two players of each team");
	}
	DrawViewerKillList(st, kills, kill_count, players, player_count);
	ImGui::End();

	DrawViewerTransport(st, kills, kill_count, ImVec2(margin, io.DisplaySize.y - transport_h - margin),
		ImVec2(io.DisplaySize.x - margin * 2, transport_h));
}

//=============================================================================
// frame
//=============================================================================

void SetPage(int page)
{
	if (page == MUI_PAGE_QUIT && !MUI_ConfirmQuit()) {
		MUI_Quit();
		return;
	}

	if (page != current_page) {
		MUI_PlaySound("misc/menu2.wav");
	}
	current_page = page;
	MUI_Settings_CancelBinding();

	if (page == MUI_PAGE_SETTINGS) {
		MUI_Settings_OnShow();
	}
	if (page == MUI_PAGE_QUICKPLAY || page == MUI_PAGE_SERVERS) {
		MUI_Browser_Refresh(-1);
	}
	if (page == MUI_PAGE_DEMOS) {
		demo_list_dirty = true;
	}
	if (page == MUI_PAGE_VIEWER) {
		// read the whole demo once, so the timeline and the kill list are complete
		MUI_Viewer_Scan();
	}
}

void HandleBack()
{
	if (!ImGui::IsKeyPressed(ImGuiKey_Escape, false) || ImGui::IsAnyItemActive()
		|| ImGui::IsPopupOpen("", ImGuiPopupFlags_AnyPopupId) || config_popup != CONFIG_POPUP_NONE) {
		return;
	}

	if (MUI_ReturnToExternalMenu()) {
		return;
	}
	if (current_page == MUI_PAGE_VIEWER) {
		MUI_CloseMenu();
	}
	else if (current_page != MUI_PAGE_HOME) {
		SetPage(MUI_PAGE_HOME);
	}
	else if (client.connected) {
		MUI_CloseMenu();
	}
}

void BuildFrame()
{
	ImGuiIO &io = ImGui::GetIO();

	HandleBack();

	// the viewer is drawn over the demo: no dimming, no top bar
	if (current_page == MUI_PAGE_VIEWER) {
		DrawViewer();
		DrawBindingOverlay();
		return;
	}

	// in game, dim the view behind the menu
	if (client.connected) {
		ImGui::GetBackgroundDrawList()->AddRectFilled(ImVec2(0, 0), io.DisplaySize, IM_COL32(0, 0, 0, current_page == MUI_PAGE_HOME ? 110 : 150));
	}
	else if (current_page != MUI_PAGE_HOME) {
		ImGui::GetBackgroundDrawList()->AddRectFilled(ImVec2(0, 0), io.DisplaySize, IM_COL32(0, 0, 0, 70));
	}

	if (current_page == MUI_PAGE_QUICKPLAY || current_page == MUI_PAGE_SERVERS) {
		UpdateBrowser();
	}

	DrawTopBar();

	switch (current_page) {
		case MUI_PAGE_QUICKPLAY: DrawQuickPlay(); break;
		case MUI_PAGE_SERVERS:   DrawServers(); break;
		case MUI_PAGE_DEMOS:     DrawDemos(); break;
		case MUI_PAGE_SETTINGS:  DrawSettings(); break;
		case MUI_PAGE_QUIT:      DrawQuit(); break;
		default:                 DrawHome(); break;
	}

	DrawBindingOverlay();
}

void UpdateScale()
{
	ImGuiIO &io = ImGui::GetIO();
	float scale = std::max(0.75f, std::min(io.DisplaySize.y / 1000.0f, 2.5f)) * MUI_MenuScale();

	if (fabsf(scale - backend.scale) > 0.001f) {
		backend.scale = scale;
		ApplyStyle(scale);
	}
}

void RenderDrawData()
{
	ImDrawData *draw_data = ImGui::GetDrawData();
	GLint framebuffer = 0;
	GLboolean srgb = GL_FALSE;

	// draw straight to the window, without sRGB conversion (colours are already in display space)
	if (backend.BindFramebuffer) {
		glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &framebuffer);
		if (framebuffer) {
			backend.BindFramebuffer(GL_DRAW_FRAMEBUFFER, 0);
		}
	}
	srgb = glIsEnabled(GL_FRAMEBUFFER_SRGB);
	glGetError(); // GL_FRAMEBUFFER_SRGB isn't known by every legacy context
	if (srgb) {
		glDisable(GL_FRAMEBUFFER_SRGB);
	}

	if (backend.modern) {
		ImGui_ImplOpenGL3_RenderDrawData(draw_data);
	}
	else {
		// The fixed function backend uses client side arrays and texture unit 0, while the
		// classic renderer may leave buffers, programs, multitexturing, fog... set up.
		GLint array_buffer = 0, element_buffer = 0, unpack_buffer = 0, program = 0, vertex_array = 0, units = 1, sampler = 0;

		glPushAttrib(GL_ALL_ATTRIB_BITS);
		glPushClientAttrib(GL_CLIENT_ALL_ATTRIB_BITS);
		// the element buffer binding belongs to the vertex array object: switch VAO first
		if (backend.BindVertexArray) {
			glGetIntegerv(GL_VERTEX_ARRAY_BINDING, &vertex_array);
			backend.BindVertexArray(0);
		}
		if (backend.BindBuffer) {
			glGetIntegerv(GL_ARRAY_BUFFER_BINDING, &array_buffer);
			glGetIntegerv(GL_ELEMENT_ARRAY_BUFFER_BINDING, &element_buffer);
			glGetIntegerv(GL_PIXEL_UNPACK_BUFFER_BINDING, &unpack_buffer);
			backend.BindBuffer(GL_ARRAY_BUFFER, 0);
			backend.BindBuffer(GL_ELEMENT_ARRAY_BUFFER, 0);
			backend.BindBuffer(GL_PIXEL_UNPACK_BUFFER, 0);
		}
		if (backend.UseProgram) {
			glGetIntegerv(GL_CURRENT_PROGRAM, &program);
			backend.UseProgram(0);
		}
		if (backend.ActiveTexture) {
			glGetIntegerv(GL_MAX_TEXTURE_UNITS, &units);
			for (GLint unit = std::min(units, 8) - 1; unit >= 0; unit--) {
				backend.ActiveTexture(GL_TEXTURE0 + unit);
				glDisable(GL_TEXTURE_2D);
				glMatrixMode(GL_TEXTURE);
				glPushMatrix();
				glLoadIdentity();
			}
			if (backend.ClientActiveTexture) {
				backend.ClientActiveTexture(GL_TEXTURE0);
			}
		}
		// a sampler object would override the font texture's filtering (no mipmaps: incomplete)
		if (backend.BindSampler) {
			glGetIntegerv(GL_SAMPLER_BINDING, &sampler);
			backend.BindSampler(0, 0);
		}
		glDisable(GL_FOG);
		glDisable(GL_ALPHA_TEST);
		glGetError();

		ImGui_ImplOpenGL2_RenderDrawData(draw_data);

		if (backend.BindSampler) {
			backend.BindSampler(0, sampler);
		}
		if (backend.ActiveTexture) {
			for (GLint unit = std::min(units, 8) - 1; unit >= 0; unit--) {
				backend.ActiveTexture(GL_TEXTURE0 + unit);
				glMatrixMode(GL_TEXTURE);
				glPopMatrix();
			}
		}
		if (backend.UseProgram) {
			backend.UseProgram(program);
		}
		if (backend.BindBuffer) {
			backend.BindBuffer(GL_ARRAY_BUFFER, array_buffer);
			backend.BindBuffer(GL_ELEMENT_ARRAY_BUFFER, element_buffer);
			backend.BindBuffer(GL_PIXEL_UNPACK_BUFFER, unpack_buffer);
		}
		if (backend.BindVertexArray) {
			backend.BindVertexArray(vertex_array);
		}
		glPopClientAttrib();
		glPopAttrib();
	}

	if (srgb) {
		glEnable(GL_FRAMEBUFFER_SRGB);
	}
	if (framebuffer && backend.BindFramebuffer) {
		backend.BindFramebuffer(GL_DRAW_FRAMEBUFFER, framebuffer);
	}
}

// Session workers use ImGui as an event consumer, never as an SDL input owner.
// Keep rendering and read-only window sizing local; publish native UI requests
// through MenuUI_InputPolicy for the coordinator to apply.
void ForwardedModifiers(unsigned int modifiers)
{
	ImGuiIO &io = ImGui::GetIO();
	io.AddKeyEvent(ImGuiMod_Ctrl, (modifiers & SDL_KMOD_CTRL) != 0);
	io.AddKeyEvent(ImGuiMod_Shift, (modifiers & SDL_KMOD_SHIFT) != 0);
	io.AddKeyEvent(ImGuiMod_Alt, (modifiers & SDL_KMOD_ALT) != 0);
	io.AddKeyEvent(ImGuiMod_Super, (modifiers & SDL_KMOD_GUI) != 0);
}

const char *ForwardedClipboardGet(ImGuiContext *)
{
	char *text = SDL_GetClipboardText();
	backend.clipboard = text ? text : "";
	SDL_free(text);
	return backend.clipboard.c_str();
}

void ForwardedClipboardSet(ImGuiContext *, const char *text)
{
	SDL_SetClipboardText(text);
}

void ForwardedIme(ImGuiContext *, ImGuiViewport *, ImGuiPlatformImeData *data)
{
	backend.ime_rect = { (int)data->InputPos.x, (int)data->InputPos.y, 1, (int)data->InputLineHeight };
}

void ForwardedEvent(const SDL_Event *event)
{
	ImGuiIO &io = ImGui::GetIO();
	switch (event->type) {
	case SDL_EVENT_KEY_DOWN:
	case SDL_EVENT_KEY_UP: {
		ForwardedModifiers(event->key.mod);
		ImGuiKey key = ImGui_ImplSDL3_KeyEventToImGuiKey(event->key.key, event->key.scancode);
		if (key != ImGuiKey_None) {
			io.AddKeyEvent(key, event->type == SDL_EVENT_KEY_DOWN);
			io.SetKeyEventNativeData(key, event->key.key, event->key.scancode, event->key.scancode);
		}
		break;
	}
	case SDL_EVENT_TEXT_INPUT:
		io.AddInputCharactersUTF8(event->text.text);
		break;
	case SDL_EVENT_MOUSE_MOTION:
		io.AddMouseSourceEvent(event->motion.which == SDL_TOUCH_MOUSEID ? ImGuiMouseSource_TouchScreen : ImGuiMouseSource_Mouse);
		io.AddMousePosEvent((float)event->motion.x, (float)event->motion.y);
		break;
	case SDL_EVENT_MOUSE_BUTTON_DOWN:
	case SDL_EVENT_MOUSE_BUTTON_UP: {
		int button = -1;
		switch (event->button.button) {
		case SDL_BUTTON_LEFT: button = 0; break;
		case SDL_BUTTON_RIGHT: button = 1; break;
		case SDL_BUTTON_MIDDLE: button = 2; break;
		case SDL_BUTTON_X1: button = 3; break;
		case SDL_BUTTON_X2: button = 4; break;
		}
		io.AddMouseSourceEvent(event->button.which == SDL_TOUCH_MOUSEID ? ImGuiMouseSource_TouchScreen : ImGuiMouseSource_Mouse);
		io.AddMousePosEvent((float)event->button.x, (float)event->button.y);
		if (button >= 0)
			io.AddMouseButtonEvent(button, event->type == SDL_EVENT_MOUSE_BUTTON_DOWN);
		break;
	}
	case SDL_EVENT_MOUSE_WHEEL:
		io.AddMouseWheelEvent(-event->wheel.x, event->wheel.y);
		break;
	case SDL_EVENT_WINDOW_FOCUS_GAINED:
		io.AddFocusEvent(true);
		break;
	case SDL_EVENT_WINDOW_FOCUS_LOST:
		io.AddFocusEvent(false);
		break;
	case SDL_EVENT_WINDOW_MOUSE_ENTER:
		backend.mouse_leave_frame = 0;
		break;
	case SDL_EVENT_WINDOW_MOUSE_LEAVE:
		// Button events may still be queued in ImGui. Retain the position
		// throughout a drag, even when press and leave arrive in one batch.
		backend.mouse_leave_frame = ImGui::GetFrameCount() + 1;
		break;
	}
}

void ProcessMenuEvent(const SDL_Event *event)
{
	if ((event->type == SDL_EVENT_MOUSE_BUTTON_DOWN || event->type == SDL_EVENT_MOUSE_BUTTON_UP) &&
		event->button.windowID == SDL_GetWindowID(backend.window) &&
		event->button.button >= SDL_BUTTON_LEFT && event->button.button <= SDL_BUTTON_X2) {
		unsigned int button = SDL_BUTTON_MASK(event->button.button);
		if (event->type == SDL_EVENT_MOUSE_BUTTON_DOWN)
			backend.mouse_buttons_down |= button;
		else
			backend.mouse_buttons_down &= ~button;
	}
	if (backend.forwarded_input)
		ForwardedEvent(event);
	else {
		// A click can be the first event after releasing relative mode or
		// reopening the menu, before SDL sends any absolute mouse motion.
		if ((event->type == SDL_EVENT_MOUSE_BUTTON_DOWN || event->type == SDL_EVENT_MOUSE_BUTTON_UP) &&
			event->button.windowID == SDL_GetWindowID(backend.window)) {
			ImGuiIO &io = ImGui::GetIO();
			io.AddMouseSourceEvent(event->button.which == SDL_TOUCH_MOUSEID ? ImGuiMouseSource_TouchScreen : ImGuiMouseSource_Mouse);
			io.AddMousePosEvent(event->button.x, event->button.y);
		}
		ImGui_ImplSDL3_ProcessEvent(event);
	}
}

void ResetPlatformMouseInput()
{
	backend.mouse_buttons_down = 0;
	backend.mouse_leave_frame = 0;
	if (!backend.forwarded_input) {
		// Clearing ImGuiIO alone leaves SDL's backend button mask held. Send
		// releases before the caller clears the queue, and relinquish capture.
		SDL_Event release = {};
		release.type = SDL_EVENT_MOUSE_BUTTON_UP;
		release.button.windowID = SDL_GetWindowID(backend.window);
		for (int button = SDL_BUTTON_LEFT; button <= SDL_BUTTON_X2; ++button) {
			release.button.button = (Uint8)button;
			ImGui_ImplSDL3_ProcessEvent(&release);
		}
		SDL_CaptureMouse(false);
	}
}

void ResetMenuInput()
{
	ResetPlatformMouseInput();
	ImGuiIO &io = ImGui::GetIO();
	io.ClearEventsQueue();
	io.ClearInputKeys();
	io.ClearInputMouse();
	ImGui::ClearActiveID();
}

void ForwardedNewFrame()
{
	ImGuiIO &io = ImGui::GetIO();
	if (backend.mouse_leave_frame && ImGui::GetFrameCount() >= backend.mouse_leave_frame && !backend.mouse_buttons_down) {
		io.AddMousePosEvent(-FLT_MAX, -FLT_MAX);
		backend.mouse_leave_frame = 0;
	}
	int width, height, drawable_width, drawable_height;
	SDL_GetWindowSize(backend.window, &width, &height);
	SDL_GetWindowSizeInPixels(backend.window, &drawable_width, &drawable_height);
	io.DisplaySize = ImVec2((float)width, (float)height);
	if (width > 0 && height > 0)
		io.DisplayFramebufferScale = ImVec2((float)drawable_width / width, (float)drawable_height / height);
	Uint64 now = SDL_GetPerformanceCounter();
	io.DeltaTime = backend.input_time && now > backend.input_time ?
		(float)((double)(now - backend.input_time) / SDL_GetPerformanceFrequency()) : 1.0f / 60.0f;
	backend.input_time = now;
}

} // namespace

//=============================================================================
// interface
//=============================================================================

// a TTF with ImGui's default font merged in for glyphs it lacks
static ImFont *AddMenuFont(const unsigned char *data, int size)
{
	ImGuiIO &io = ImGui::GetIO();
	ImFontConfig cfg, fallback;

	cfg.FontDataOwnedByAtlas = false;
	ImFont *font = io.Fonts->AddFontFromMemoryTTF((void *)data, size, 0.0f, &cfg);
	fallback.MergeMode = true;
	io.Fonts->AddFontDefaultVector(&fallback);
	return font;
}

// Fonts selectable with menu_font, in cvar value order (keep in sync with menu_font_enum in menu_options.c).
// A font without a bold weight uses its regular one for titles.
struct MenuFontDef {
	const unsigned char *regular;
	int regular_size;
	const unsigned char *bold;
	int bold_size;
};

#define MENU_FONT(r, b) { r, (int)sizeof(r), b, (int)sizeof(b) }
#define MENU_FONT_SINGLE(r) { r, (int)sizeof(r), nullptr, 0 }
static const MenuFontDef menu_fonts[] = {
	{ nullptr, 0, nullptr, 0 },  // unezQuake: ImGui's default font
	MENU_FONT(oxanium_medium_ttf, oxanium_bold_ttf),
	MENU_FONT(orbitron_regular_ttf, orbitron_bold_ttf),
	MENU_FONT(rajdhani_regular_ttf, rajdhani_bold_ttf),
	MENU_FONT(chakra_petch_regular_ttf, chakra_petch_bold_ttf),
	MENU_FONT(exo2_regular_ttf, exo2_bold_ttf),
	MENU_FONT(saira_regular_ttf, saira_bold_ttf),
	MENU_FONT(titillium_regular_ttf, titillium_bold_ttf),
	MENU_FONT_SINGLE(russo_one_regular_ttf),
	MENU_FONT_SINGLE(share_tech_mono_regular_ttf),
};
#undef MENU_FONT
#undef MENU_FONT_SINGLE

static void LoadMenuFonts(void)
{
	ImGuiIO &io = ImGui::GetIO();
	int i;

	backend.hud_bold = AddMenuFont(saira_condensed_bold_ttf, (int)sizeof(saira_condensed_bold_ttf));
	backend.hud_black = AddMenuFont(saira_condensed_black_ttf, (int)sizeof(saira_condensed_black_ttf));
	backend.font_count = IM_ARRAYSIZE(menu_fonts);
	IM_STATIC_ASSERT(IM_ARRAYSIZE(menu_fonts) <= IM_ARRAYSIZE(backend.fonts));
	for (i = 0; i < backend.font_count; i++) {
		const MenuFontDef &def = menu_fonts[i];

		if (!def.regular) {
			backend.fonts[i] = backend.fonts_bold[i] = io.Fonts->AddFontDefaultVector();
			continue;
		}
		backend.fonts[i] = AddMenuFont(def.regular, def.regular_size);
		backend.fonts_bold[i] = def.bold ? AddMenuFont(def.bold, def.bold_size) : backend.fonts[i];
	}
}

// pick the menu_font font, called before every ImGui frame so changes apply immediately
static void SelectMenuFont(void)
{
	int index = MUI_MenuFont();

	if (index < 0 || index >= backend.font_count) {
		index = 0;
	}
	backend.font = backend.fonts[index];
	backend.font_bold = backend.fonts_bold[index];
	ImGui::GetIO().FontDefault = backend.font;
}

void MenuUI_VidInit(void *sdl_window, void *gl_context, int gl_major_version, mui_bool forwarded_input)
{
	if (backend.initialised) {
		MenuUI_VidShutdown();
	}

	IMGUI_CHECKVERSION();
	ImGui::CreateContext();

	ImGuiIO &io = ImGui::GetIO();
	io.IniFilename = nullptr;
	io.LogFilename = nullptr;
	io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard;

	LoadMenuFonts();
	SelectMenuFont();

	if (gl_major_version <= 0) {
		const char *version = (const char *)glGetString(GL_VERSION);
		gl_major_version = version ? atoi(version) : 2;
	}
	backend.modern = gl_major_version >= 3;
	backend.BindFramebuffer = (glBindFramebuffer_t)SDL_GL_GetProcAddress("glBindFramebuffer");
	backend.BindBuffer = (glBindBuffer_t)SDL_GL_GetProcAddress("glBindBuffer");
	backend.UseProgram = (glUseProgram_t)SDL_GL_GetProcAddress("glUseProgram");
	backend.BindVertexArray = (glBindVertexArray_t)SDL_GL_GetProcAddress("glBindVertexArray");
	backend.ActiveTexture = (glActiveTexture_t)SDL_GL_GetProcAddress("glActiveTexture");
	backend.ClientActiveTexture = (glActiveTexture_t)SDL_GL_GetProcAddress("glClientActiveTexture");
	// sampler objects are GL 3.3, a legacy context may hand out a stub
	backend.BindSampler = gl_major_version >= 3 ? (glBindSampler_t)SDL_GL_GetProcAddress("glBindSampler") : nullptr;

	backend.forwarded_input = forwarded_input != 0;
	backend.window = (SDL_Window *)sdl_window;
	backend.input_time = 0;
	backend.mouse_buttons_down = 0;
	backend.mouse_leave_frame = 0;
	if (backend.forwarded_input) {
		io.BackendPlatformName = "unezquake_session";
		io.BackendFlags |= ImGuiBackendFlags_HasMouseCursors;
		ImGuiPlatformIO &platform = ImGui::GetPlatformIO();
		platform.Platform_GetClipboardTextFn = ForwardedClipboardGet;
		platform.Platform_SetClipboardTextFn = ForwardedClipboardSet;
		platform.Platform_SetImeDataFn = ForwardedIme;
	}
	else
		ImGui_ImplSDL3_InitForOpenGL((SDL_Window *)sdl_window, gl_context);
	if (!backend.modern || !ImGui_ImplOpenGL3_Init(nullptr)) {
		backend.modern = false;
		ImGui_ImplOpenGL2_Init();
	}

	backend.scale = 0;
	backend.was_open = false;
	backend.initialised = true;
}

void MenuUI_VidShutdown(void)
{
	if (!backend.initialised) {
		return;
	}

	MUI_FlushTextures();
	if (backend.modern) {
		ImGui_ImplOpenGL3_Shutdown();
	}
	else {
		ImGui_ImplOpenGL2_Shutdown();
	}
	if (!backend.forwarded_input)
		ImGui_ImplSDL3_Shutdown();
	ImGui::DestroyContext();
	backend.initialised = false;
	backend.font = nullptr;
	backend.font_bold = nullptr;
	backend.font_count = 0;
}

mui_bool MenuUI_ProcessEvent(const void *sdl_event)
{
	const SDL_Event *event = (const SDL_Event *)sdl_event;

	if (!backend.initialised)
		return false;
	if (event->type == SDL_EVENT_WINDOW_FOCUS_LOST) {
		MenuUI_ResetInput(false, 0);
		return false;
	}
	if (event->type >= SDL_EVENT_WINDOW_FIRST && event->type <= SDL_EVENT_WINDOW_LAST) {
		ProcessMenuEvent(event);
		return false;
	}
	if (!MUI_MenuIsOpen() || MUI_Settings_IsBinding()) {
		// Releases must also clear the menu/backend state when binding or
		// after closing with a button held. Keep binding presses out of ImGui.
		if ((event->type == SDL_EVENT_MOUSE_BUTTON_UP && backend.mouse_buttons_down) ||
			(event->type == SDL_EVENT_KEY_UP && MUI_Settings_IsBinding()))
			ProcessMenuEvent(event);
		return false;
	}

	ProcessMenuEvent(event);
	ImGuiIO &io = ImGui::GetIO();

	// Releases always reach the game too, otherwise its key state would think the
	// key is still held (and ignore the next press as an auto-repeat).
	switch (event->type) {
		case SDL_EVENT_KEY_DOWN:
			// escape is handled by the menu (back), typing goes to text fields only
			if (event->key.key == SDLK_ESCAPE && !(event->key.mod & SDL_KMOD_SHIFT)) {
				return true;
			}
			return io.WantTextInput;
		case SDL_EVENT_TEXT_INPUT:
		case SDL_EVENT_TEXT_EDITING:
		case SDL_EVENT_MOUSE_MOTION:
		case SDL_EVENT_MOUSE_BUTTON_DOWN:
		case SDL_EVENT_MOUSE_WHEEL:
			return true;
		default:
			return false;
	}
}

void MenuUI_ResetInput(mui_bool focused, unsigned int modifiers)
{
	if (!backend.initialised)
		return;
	ImGuiIO &io = ImGui::GetIO();
	ResetMenuInput();
	io.AddFocusEvent(focused != 0);
	ForwardedModifiers(modifiers);
	MUI_Settings_CancelBinding();
}

void MenuUI_InputPolicy(menu_ui_input_policy_t *policy)
{
	memset(policy, 0, sizeof(*policy));
	policy->show_cursor = true;
	policy->cursor_shape = SDL_SYSTEM_CURSOR_DEFAULT;
	policy->ime_w = policy->ime_h = 1;
	if (!backend.initialised || !MUI_MenuIsOpen())
		return;
	ImGuiIO &io = ImGui::GetIO();
	ImGuiMouseCursor cursor = ImGui::GetMouseCursor();
	policy->show_cursor = !io.MouseDrawCursor && cursor != ImGuiMouseCursor_None;
	switch (cursor) {
	case ImGuiMouseCursor_TextInput: policy->cursor_shape = SDL_SYSTEM_CURSOR_TEXT; break;
	case ImGuiMouseCursor_ResizeAll: policy->cursor_shape = SDL_SYSTEM_CURSOR_MOVE; break;
	case ImGuiMouseCursor_ResizeNS: policy->cursor_shape = SDL_SYSTEM_CURSOR_NS_RESIZE; break;
	case ImGuiMouseCursor_ResizeEW: policy->cursor_shape = SDL_SYSTEM_CURSOR_EW_RESIZE; break;
	case ImGuiMouseCursor_ResizeNESW: policy->cursor_shape = SDL_SYSTEM_CURSOR_NESW_RESIZE; break;
	case ImGuiMouseCursor_ResizeNWSE: policy->cursor_shape = SDL_SYSTEM_CURSOR_NWSE_RESIZE; break;
	case ImGuiMouseCursor_Hand: policy->cursor_shape = SDL_SYSTEM_CURSOR_POINTER; break;
	case ImGuiMouseCursor_NotAllowed: policy->cursor_shape = SDL_SYSTEM_CURSOR_NOT_ALLOWED; break;
	default: break;
	}
	// ImGui processes its queue at NewFrame, after the worker publishes this
	// policy. Use the event state so the owner captures the initial press.
	policy->capture_mouse = backend.mouse_buttons_down != 0;
	policy->text_input = io.WantTextInput;
	policy->ime_x = backend.ime_rect.x; policy->ime_y = backend.ime_rect.y;
	policy->ime_w = backend.ime_rect.w; policy->ime_h = backend.ime_rect.h;
}

void MenuUI_SetPage(int page)
{
	SetPage(page);
}

int MenuUI_CurrentPage(void)
{
	return current_page;
}

// Demo viewer open and no text field focused: keyboard keys run the game binds.
extern "C" int MUI_MenuOpen(void);
extern "C" int DemoViewer_Supported(void);
extern "C" int MUI_ViewerLive(void);

// viewer page shown over a demo it can handle
extern "C" int MenuUI_ViewerActive(void)
{
	return current_page == MUI_PAGE_VIEWER && MUI_MenuOpen() && DemoViewer_Supported();
}

// console side of the broadcast buttons, so they can be bound to keys
extern "C" int MenuUI_BroadcastCommand(const char *what, const char *arg)
{
	if (!strcmp(what, "panel")) {
		viewer.bc_panel = std::min(2, std::max(0, atoi(arg)));
		return 1;
	}
	if (!strcmp(what, "broadcast")) {
		viewer.broadcast = arg[0] ? atoi(arg) != 0 : !viewer.broadcast;
		if (viewer.broadcast && !(MUI_MenuOpen() && current_page == MUI_PAGE_VIEWER)) {
			MUI_Command(MUI_ViewerLive() ? "broadcast_viewer" : "demo_viewer");
		}
		return 1;
	}
	if (!strcmp(what, "map")) {
		// 3D map camera: turn and tilt by 15 degrees, or back to the default view
		if (!strcmp(arg, "left")) viewer.map_yaw = fmodf(viewer.map_yaw - 15.0f + 360.0f, 360.0f);
		else if (!strcmp(arg, "right")) viewer.map_yaw = fmodf(viewer.map_yaw + 15.0f, 360.0f);
		else if (!strcmp(arg, "up")) viewer.map_tilt = std::min(85.0f, viewer.map_tilt + 10.0f);
		else if (!strcmp(arg, "down")) viewer.map_tilt = std::max(15.0f, viewer.map_tilt - 10.0f);
		else if (!strcmp(arg, "reset")) { viewer.map_yaw = 35.0f; viewer.map_tilt = 55.0f; }
		else return 0;
		return 1;
	}
	// "piece" toggles it, "piece 1" / "piece 0" sets it (for binds that must not flip)
	char name[32];
	int set = -1;
	if (sscanf(arg, "%31s %d", name, &set) < 1) return 0;
	arg = name;
	struct { const char *name; bool *on; } pieces[] = {
		{ "score", &viewer.hud_score }, { "clock", &viewer.hud_clock }, { "feed", &viewer.hud_feed },
		{ "team", &viewer.hud_team }, { "stats", &viewer.hud_stats }, { "weapons", &viewer.hud_weapons },
		{ "ammo", &viewer.hud_ammo }, { "powerup", &viewer.hud_powerup }, { "pov", &viewer.hud_pov },
		{ "map", &viewer.hud_map }, { "map3d", &viewer.map3d }, { "heat", &viewer.hud_heat },
	};
	bool all = !strcmp(arg, "all"), none = !strcmp(arg, "none");
	for (auto &p : pieces) {
		if (all || none) { if (p.on != &viewer.map3d) *p.on = all; }
		else if (!strcmp(arg, p.name)) { *p.on = set < 0 ? !*p.on : set != 0; return 1; }
	}
	return all || none;
}
// broadcast mode on screen: the client's own HUD steps aside for the ImGui one
int MenuUI_BroadcastActive(void)
{
	return viewer.broadcast && MenuUI_ViewerActive();
}

int MenuUI_ViewerPassesKeys(void)
{
	return MenuUI_ViewerActive() && ImGui::GetCurrentContext() && !ImGui::GetIO().WantTextInput;
}

void MenuUI_Render(void)
{
	if (!backend.initialised) {
		return;
	}

	if (!MUI_MenuIsOpen()) {
		if (backend.was_open) {
			ResetMenuInput();
			backend.was_open = false;
			string_edit_id = 0;
		}
		return;
	}

	ImGuiIO &io = ImGui::GetIO();
	if (!backend.was_open) {
		// events that happened while closed never reached ImGui
		io.ClearInputKeys();
		io.ClearInputMouse();
		backend.was_open = true;
	}

	MUI_GetClientState(&client);

	if (backend.modern) {
		ImGui_ImplOpenGL3_NewFrame();
	}
	else {
		ImGui_ImplOpenGL2_NewFrame();
	}
	if (backend.forwarded_input)
		ForwardedNewFrame();
	else
		ImGui_ImplSDL3_NewFrame();
	UpdateScale();
	SelectMenuFont();
	ImGui::NewFrame();

	BuildFrame();

	ImGui::Render();
	RenderDrawData();
}
