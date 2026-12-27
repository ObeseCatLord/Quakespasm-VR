/*
Copyright (C) 1996-2001 Id Software, Inc.
Copyright (C) 2002-2009 John Fitzgibbons and others
Copyright (C) 2010-2014 QuakeSpasm developers

This program is free software; you can redistribute it and/or
modify it under the terms of the GNU General Public License
as published by the Free Software Foundation; either version 2
of the License, or (at your option) any later version.

This program is distributed in the hope that it will be useful,
but WITHOUT ANY WARRANTY; without even the implied warranty of
MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.

See the GNU General Public License for more details.

You should have received a copy of the GNU General Public License
along with this program; if not, write to the Free Software
Foundation, Inc., 59 Temple Place - Suite 330, Boston, MA  02111-1307, USA.

*/

#include "quakedef.h"
#include "mod_transfer.h"
#include "game_update.h"
#include "bgmusic.h"
#include "in_sdl.h"
#include "r_ssao.h"
#include "vr_input.h"
#include "vr_foveation_policy.h"
#include "vr_fbt_storage.h"
#include "vr_weapon_calibration.h"
#include "view.h"
#include "addon_catalog.h"
#include "menu_layout.h"
#include "custom_avatar.h"
#include "voice.h"
#include "mod_browser_keyboard.h"
#include "text_keyboard.h"

void (*vid_menucmdfn) (void); // johnfitz
void (*vid_menukeyfn) (int key);

enum m_state_e m_state;

static void M_Menu_SinglePlayer_f (void);
static void M_Menu_Load_f (void);
static void M_Menu_Save_f (void);
static void M_Menu_MultiPlayer_f (void);
static void M_Menu_Setup_f (void);
static void M_Menu_Net_f (void);
static void M_Menu_LanConfig_f (void);
static void M_Menu_MPGameOptions_f (void);
static void M_Menu_Search_f (enum slistScope_e scope);
static void M_Menu_ServerList_f (void);
static void M_Menu_Keys_f (void);
static void M_Keys_SelectCommand (const char *command);
static void M_Menu_Help_f (void);
static void M_Menu_Mods_f (void);
static void M_Menu_Maps_f (void);
static void M_Menu_Skill_f (void);
static void M_ServerModDownload_Draw (cb_context_t *cbx);
static void M_Update_Draw (cb_context_t *cbx);
static void M_Update_Key (int key);
static void M_Menu_Update_f (void);
static void M_ServerModDownload_Key (int key);

static void M_Main_Draw (cb_context_t *cbx);
static void M_SinglePlayer_Draw (cb_context_t *cbx);
static void M_Load_Draw (cb_context_t *cbx);
static void M_Save_Draw (cb_context_t *cbx);
static void M_MultiPlayer_Draw (cb_context_t *cbx);
static void M_Setup_Draw (cb_context_t *cbx);
static void M_Net_Draw (cb_context_t *cbx);
static void M_LanConfig_Draw (cb_context_t *cbx);
static void M_MPGameOptions_Draw (cb_context_t *cbx);
static void M_Search_Draw (cb_context_t *cbx);
static void M_ServerList_Draw (cb_context_t *cbx);
static void M_Options_Draw (cb_context_t *cbx);
static void M_VROptions_Draw (cb_context_t *cbx);
static void M_Mods_Draw (cb_context_t *cbx);
static void M_Maps_Draw (cb_context_t *cbx);
static void M_Skill_Draw (cb_context_t *cbx);
static void M_Keys_Draw (cb_context_t *cbx);
static void M_Help_Draw (cb_context_t *cbx);
static void M_Quit_Draw (cb_context_t *cbx);

static void M_Main_Key (int key);
static void M_SinglePlayer_Key (int key);
static void M_Load_Key (int key);
static void M_Save_Key (int key);
static void M_MultiPlayer_Key (int key);
static void M_Setup_Key (int key);
static void M_Setup_Char (int k);
static void M_Net_Key (int key);
static void M_LanConfig_Key (int key);
static void M_MPGameOptions_Key (int key);
static void M_Search_Key (int key);
static void M_ServerList_Key (int key);
static void M_Options_Key (int key);
static void M_VROptions_Key (int key);
static void M_Keys_Key (int key);
static void M_Help_Key (int key);
static void M_Mods_Key (int key);
static void M_Mods_Char (int key);
static void M_Maps_Key (int key);
static void M_Skill_Key (int key);
static void M_Quit_Key (int key);

qboolean		m_entersound; // play after drawing a frame, so caching
							  // won't disrupt the sound
static qboolean m_recursiveDraw;

qboolean m_is_quitting = false; // prevents SDL_StartTextInput during quit

enum m_state_e m_return_state;
qboolean	   m_return_onerror;
char		   m_return_reason[32];

#define StartingGame (m_multiplayer_cursor == 1)
#define JoiningGame	 (m_multiplayer_cursor == 0)
#define IPXConfig	 (m_net_cursor == 0)
#define TCPIPConfig	 (m_net_cursor == 1)

static int			  m_main_cursor;
static enum m_state_e m_keys_parent = m_options;
static qboolean		  m_mouse_moved;
static enum m_state_e m_mouse_hover_state = m_none;
static int			 *m_mouse_hover_cursor;
static int			  m_mouse_hover_value;
static qboolean		  menu_changed;
static int			  m_mouse_x = -1;
static int			  m_mouse_y = -1;
static int			  m_mouse_x_pixels = -1;
static int			  m_mouse_y_pixels = -1;
static qboolean		  m_vr_pointer_override;
static qboolean		  m_vr_pointer_valid;
static qboolean		  m_vr_pointer_moved;
static qboolean		  m_vr_pointer_update_pending;
static int			  m_vr_pointer_x = -1;
static int			  m_vr_pointer_y = -1;
static enum m_state_e m_vr_pointer_state = m_none;

/* Button prompts follow the input in use: the VR controller's own button
 * names (by interaction profile), a connected gamepad, or keyboard and mouse.
 * In VR every on-screen control is also a laser target. */
typedef enum
{
	M_PROMPT_SELECT,
	M_PROMPT_BACK,
} m_prompt_action_t;

static const char *M_PromptKey (m_prompt_action_t action)
{
	if (V_TrackedSessionActive ())
	{
		if (action == M_PROMPT_SELECT)
			return "Trigger";
		switch (VR_InputControllerProfile ())
		{
		case VRXR_PROFILE_TOUCH:
		case VRXR_PROFILE_INDEX:
		case VRXR_PROFILE_FRAME:
			return "B";
		default:
			return "Menu";
		}
	}
	if (joy_active_controller)
		return action == M_PROMPT_SELECT ? "Enter/A" : "Esc/B";
	return action == M_PROMPT_SELECT ? "Enter/click" : "Esc";
}

/* "<select key>: <select>  <back key>: <back>", either half optional. */
static const char *M_PromptLine (const char *select, const char *back)
{
	static char line[64];
	if (select && back)
		q_snprintf (line, sizeof (line), "%s: %s  %s: %s", M_PromptKey (M_PROMPT_SELECT), select, M_PromptKey (M_PROMPT_BACK), back);
	else if (select)
		q_snprintf (line, sizeof (line), "%s: %s", M_PromptKey (M_PROMPT_SELECT), select);
	else
		q_snprintf (line, sizeof (line), "%s: %s", M_PromptKey (M_PROMPT_BACK), back ? back : "back");
	return line;
}

static int scrollbar_x;
static int scrollbar_y;
static int scrollbar_size;

cvar_t ui_live_preview = {"ui_live_preview", "1", CVAR_ARCHIVE};

typedef enum
{
	PREVIEW_WORLD,
	PREVIEW_CENTERPRINT,
	PREVIEW_UNDERWATER
} preview_kind_t;

static struct
{
	enum m_state_e menu;
	int			   row;
	preview_kind_t kind;
	float		   fraction, target, hold;
} menu_preview;

static void M_UpdatePreview (void);

float M_MenuPreviewFraction (void)
{
	if (!ui_live_preview.value || key_dest != key_menu || m_state != menu_preview.menu)
		return 0.0f;
	return menu_preview.fraction;
}

qboolean M_ForcedUnderwater (void)
{
	return M_MenuPreviewFraction () > 0.0f && menu_preview.kind == PREVIEW_UNDERWATER;
}

static void M_PreviewRow (cb_context_t *cbx, int row, int y)
{
	float fraction = M_MenuPreviewFraction ();
	if (row == menu_preview.row)
	{
		Draw_SetOpacity (1.0f);
		if (fraction > 0.0f)
			Draw_Fill (cbx, MENU_CURSOR_X - 4, y - 4, 320 - MENU_CURSOR_X, CHARACTER_SIZE + 8, 0, 0.5f * fraction);
	}
	else
		Draw_SetOpacity (1.0f - fraction);
}

static void M_BeginPreview (int row, preview_kind_t kind)
{
	if (!ui_live_preview.value || cls.state != ca_connected || cls.signon != SIGNONS || (kind == PREVIEW_CENTERPRINT && cl.intermission))
		return;
	menu_preview.menu = m_state;
	menu_preview.row = row;
	menu_preview.kind = kind;
	menu_preview.target = 1.0f;
	menu_preview.hold = kind == PREVIEW_UNDERWATER ? 2.25f : 1.25f;
}

cvar_t ui_mouse = {"ui_mouse", "1", CVAR_ARCHIVE};

void		M_ConfigureNetSubsystem (void);
static void M_SetSkillMenuMap (const char *name);

extern qboolean keydown[MAX_KEYS];

extern cvar_t scr_fov;
extern cvar_t scr_showfps;
extern cvar_t scr_showspeed;
extern cvar_t scr_saveicon;
extern cvar_t cl_confirmquit;
extern cvar_t steam_integration;
extern cvar_t scr_style;
extern cvar_t autoload;
extern cvar_t autofastload;
extern cvar_t r_rtshadows;
extern cvar_t r_gpulightmapupdate;
extern cvar_t r_clustered_lights;
extern cvar_t r_particles;
extern cvar_t r_surface_dither;
extern cvar_t r_softparticles;
extern cvar_t r_oit;
extern cvar_t r_enhancedmodels;
extern cvar_t r_lerpmodels;
extern cvar_t r_lerpmove;
extern cvar_t r_lerpturn;
extern cvar_t vid_filter;
extern cvar_t scr_guifilter;
extern cvar_t vid_palettize;
extern cvar_t vid_anisotropic;
extern cvar_t vid_fsaa;
extern cvar_t vid_fsaamode;
extern cvar_t host_maxfps;
extern cvar_t snd_waterfx;
extern cvar_t cl_bob;
extern cvar_t cl_rollangle;
extern cvar_t v_gunkick;
extern cvar_t crosshair;
extern cvar_t crosshair_def;
extern cvar_t crosshair_size;
extern cvar_t crosshair_color;
extern cvar_t crosshair_alpha;

extern cvar_t sv_autosave;
extern cvar_t sv_autosave_interval;

static qboolean slider_grab;
static qboolean scrollbar_grab;

/* Graphics cvars already own their renderer state. This only reveals that
 * state briefly, without moving the view or staging a second renderer. */
static void M_LivePreview_Kick (void);

float M_MenuLivePreviewFadeAlpha (void)
{
	return 1.0f - 0.60f * M_MenuPreviewFraction ();
}

// clang-format off
// crosshair_definitions
static const crosshair_t crosshair_defs[] = 
{
	{"Modern 020", 0, 0, 0, 0, 0, "gfx/crosshair-020.png"},
	{"Modern 000", 0, 0, 0, 0, 0, "gfx/crosshair-000.png"},
	{"Modern 001", 0, 0, 0, 0, 0, "gfx/crosshair-001.png"},
	{"Modern 021", 0, 0, 0, 0, 0, "gfx/crosshair-021.png"},
	{"Modern 148", 0, 0, 0, 0, 0, "gfx/crosshair-148.png"},
	{"Classic +", '+', - CHARACTER_SIZE * 0.5f, - CHARACTER_SIZE * 0.5f, 0, 0, NULL},
	{"Classic dot", '.', - CHARACTER_SIZE * 0.5f + 1.75f, - CHARACTER_SIZE * 0.5f - 1.5f, 2, -1, NULL},
	{"Classic x", 'x', - CHARACTER_SIZE * 0.5f, - CHARACTER_SIZE * 0.5f, 0, 0, NULL},
	{"Classic ring", 'o', - CHARACTER_SIZE * 0.5f, - CHARACTER_SIZE * 0.5f, 0, 0, NULL},
	{"Classic up", '^', - CHARACTER_SIZE * 0.5f, - CHARACTER_SIZE * 0.5f + 5.0f, 0, 2, NULL},
	{"Classic down", 'v', - CHARACTER_SIZE * 0.5f - .65f, - CHARACTER_SIZE * 0.5f + .75f, 0, 0, NULL}
};

static const size_t num_crosshair_defs = countof (crosshair_defs);
// clang-format on

// Autosave
static struct
{
	const char *title;
	float		autosave_duration;
} autosave_presets[] = {
	{"Off", 30.0f}, // Use default
	{"every 10 s", 10.0f},
	{"every 20 s", 20.0f},
	{"every 30 s", 30.0f}, // default value
	{"every 1 mn", 1 * 60.0f},
	{"every 2 mn", 2 * 60.0f},
	{"every 5 mn", 5 * 60.0f},
	{"every 10 mn", 10 * 60.0f},
};

const int num_autosave_presets = countof (autosave_presets);

/*
================
M_GetCrosshairDef
================
*/
crosshair_t M_GetCrosshairDef (float crosshair_def_value)
{
	return crosshair_defs[CLAMP (0, (int)crosshair_def_value, (int)num_crosshair_defs - 1)];
}

static const char *const crosshair_color_names[] = {"White", "Gray", "Green", "Cyan", "Yellow", "Red", "Magenta"};
static const float		 crosshair_colors[][3] = {{1.0f, 1.0f, 1.0f}, {0.5f, 0.5f, 0.5f}, {0.25f, 0.7f, 0.25f}, {0.2f, 0.7f, 0.7f},
												  {0.7f, 0.7f, 0.2f}, {0.7f, 0.2f, 0.2f}, {0.7f, 0.2f, 0.7f}};

const char *M_GetCrosshairColorName (float crosshair_color_value)
{
	return crosshair_color_names[CLAMP (0, (int)crosshair_color_value, (int)countof (crosshair_color_names) - 1)];
}

void M_GetCrosshairColor (float crosshair_color_value, float *rgb)
{
	memcpy (rgb, crosshair_colors[CLAMP (0, (int)crosshair_color_value, (int)countof (crosshair_colors) - 1)], sizeof (crosshair_colors[0]));
}

void M_DrawCrosshair (cb_context_t *cbx, float x, float y, float size)
{
	crosshair_t current = M_GetCrosshairDef (crosshair_def.value);
	const float alpha = CLAMP (0.0f, crosshair_alpha.value, 1.0f);
	float		rgb[3];
	M_GetCrosshairColor (crosshair_color.value, rgb);

	if (current.pic_path)
	{
		qpic_t *pic = Draw_TryCachePic (current.pic_path, TEXPREF_ALPHA | TEXPREF_PAD | TEXPREF_MIPMAP, PICFLAG_AUTO);
		if (!pic)
			Sys_Error ("M_DrawCrosshair: failed to load %s", current.pic_path);
		const float draw_size = size * pic->width / 128.0f;
		Draw_SubPicLinearBlend (cbx, x - draw_size * 0.5f, y - draw_size * 0.5f, draw_size, draw_size, pic, 0, 0, 1, 1, rgb, alpha);
	}
	else
	{
		GL_SetCanvasColor (rgb[0], rgb[1], rgb[2], alpha);
		Draw_Character (cbx, x + current.viewport_x_offset, y + current.viewport_y_offset, current.crosshair_char);
		GL_SetCanvasColor (1.0f, 1.0f, 1.0f, 1.0f);
	}
}

/*
================
M_GetScale
================
*/
float M_GetScale ()
{
	static float latched_menuscale;
	if (!slider_grab)
		latched_menuscale = scr_menuscale.value;
	return latched_menuscale;
}

float M_MenuCanvasScale (void)
{
	const float max_scale = q_min ((float)glwidth / 320.0f, (float)glheight / M_MenuCanvasHeight ());
	return CLAMP (1.0f, M_GetScale (), max_scale);
}

int M_MenuCanvasHeight (void)
{
	return m_state == m_mods ? MOD_BROWSER_CANVAS_HEIGHT : 200;
}

/* Right edge of the displayed CANVAS_MENU area, in menu units. */
static float M_MenuCanvasVisibleRight (void)
{
	const float s = M_MenuCanvasScale ();
	return 320.0f + (glwidth - 320.0f * s) / (2.0f * s);
}

/*
================
M_PixelToMenuCanvasCoord
================
*/
static qboolean M_PixelToMenuCanvasCoord (int *x, int *y)
{
	const float s = M_MenuCanvasScale ();
	float local_x, local_y;
	/* CANVAS_MENU may deliberately use its letterboxed margins. Its source
	 * ortho spans the whole displayed eye, not just the central menu source. */
	const qboolean within_display = *x >= 0 && *x < glwidth && *y >= 0 && *y < glheight;
	local_x = (*x - (glwidth - 320 * s) / 2) / s;
	local_y = (*y - (glheight - M_MenuCanvasHeight () * s) / 2) / s;
	*x = local_x;
	*y = local_y;
	return within_display;
}

typedef struct
{
	int x, top, cols, rows, namecols;
} menulistlayout_t;

static qboolean M_ListLayout (menulistlayout_t *layout)
{
	float	 scale = CLAMP (1.0f, M_GetScale (), q_min ((float)glwidth / 320, (float)glheight / 200));
	// Leave 10% on each side, including the cursor, scrollbar, header and footer.
	int		 cols = q_max (24, (int)(0.8f * glwidth / scale / CHARACTER_SIZE) - 2);
	int		 rows = q_max (3, (int)(0.8f * glheight / scale / CHARACTER_SIZE) - 8);
	qboolean changed = cols != layout->cols || rows != layout->rows;
	layout->x = 160 - cols * CHARACTER_SIZE / 2;
	layout->top = 100 - rows * CHARACTER_SIZE / 2;
	layout->cols = cols;
	layout->rows = rows;
	layout->namecols = CLAMP (8, cols * 2 / 5, 32);
	return changed;
}

#define MENU_OPTION_STRING (str)

/*
================
M_Print
================
*/
void M_Print (cb_context_t *cbx, int cx, int cy, const char *str)
{
	while (*str)
	{
		Draw_Character (cbx, cx, cy, (*str) + 128);
		str++;
		cx += CHARACTER_SIZE;
	}
}

/*
================
M_PrintElided
================
*/
void M_PrintElided (cb_context_t *cbx, int cx, int cy, const char *str, const int max_length)
{
	int i = 0;
	while (str[i] && i < max_length)
	{
		Draw_Character (cbx, cx, cy, str[i] + 128);
		++i;
		cx += CHARACTER_SIZE;
	}
	if (str[i] != 0)
	{
		for (int j = 0; j < 3; ++j)
		{
			Draw_Character (cbx, cx, cy, '.' + 128);
			cx += CHARACTER_SIZE / 2;
		}
	}
}

/*
================
M_PrintWhite
================
*/
static void M_PrintWhite (cb_context_t *cbx, int cx, int cy, const char *str)
{
	while (*str)
	{
		Draw_Character (cbx, cx, cy, *str);
		str++;
		cx += CHARACTER_SIZE;
	}
}

/*
================
M_DrawTransPic
================
*/
void M_DrawTransPic (cb_context_t *cbx, int x, int y, qpic_t *pic)
{
	Draw_Pic (cbx, x, y, pic, 1.0f, false);
}

/*
================
M_DrawPic
================
*/
void M_DrawPic (cb_context_t *cbx, int x, int y, qpic_t *pic)
{
	Draw_Pic (cbx, x, y, pic, 1.0f, false);
}

/*
================
M_DrawTransPicTranslate
================
*/
static void M_DrawTransPicTranslate (cb_context_t *cbx, int x, int y, qpic_t *pic, int top, int bottom) // johnfitz -- more parameters
{
	Draw_TransPicTranslate (cbx, x, y, pic, top, bottom); // johnfitz -- simplified becuase centering is handled elsewhere
}

/*
================
M_DrawTextBox
================
*/
void M_DrawTextBoxAlpha (cb_context_t *cbx, int x, int y, int width, int lines, float alpha)
{
	qpic_t *p;
	int		cx, cy;
	int		n;

	// draw left side
	cx = x;
	cy = y;
	p = Draw_CachePic ("gfx/box_tl.lmp");
	Draw_Pic (cbx, cx, cy, p, alpha, true);
	p = Draw_CachePic ("gfx/box_ml.lmp");
	for (n = 0; n < lines; n++)
	{
		cy += 8;
		Draw_Pic (cbx, cx, cy, p, alpha, true);
	}
	p = Draw_CachePic ("gfx/box_bl.lmp");
	Draw_Pic (cbx, cx, cy + 8, p, alpha, true);

	// draw middle
	cx += 8;
	while (width > 0)
	{
		cy = y;
		p = Draw_CachePic ("gfx/box_tm.lmp");
		Draw_Pic (cbx, cx, cy, p, alpha, true);
		p = Draw_CachePic ("gfx/box_mm.lmp");
		for (n = 0; n < lines; n++)
		{
			cy += 8;
			if (n == 1)
				p = Draw_CachePic ("gfx/box_mm2.lmp");
			Draw_Pic (cbx, cx, cy, p, alpha, true);
		}
		p = Draw_CachePic ("gfx/box_bm.lmp");
		Draw_Pic (cbx, cx, cy + 8, p, alpha, true);
		width -= 2;
		cx += 16;
	}

	// draw right side
	cy = y;
	p = Draw_CachePic ("gfx/box_tr.lmp");
	Draw_Pic (cbx, cx, cy, p, alpha, true);
	p = Draw_CachePic ("gfx/box_mr.lmp");
	for (n = 0; n < lines; n++)
	{
		cy += 8;
		Draw_Pic (cbx, cx, cy, p, alpha, true);
	}
	p = Draw_CachePic ("gfx/box_br.lmp");
	Draw_Pic (cbx, cx, cy + 8, p, alpha, true);
}

static void M_DrawTextBox (cb_context_t *cbx, int x, int y, int width, int lines)
{
	M_DrawTextBoxAlpha (cbx, x, y, width, lines, 1.0f);
}

/*
================
M_MenuChanged
================
*/
void M_MenuChanged ()
{
	m_entersound = true;
	m_mouse_hover_state = m_none;
	menu_changed = true;
}

/*
================
M_DrawSlider
================
*/
static void M_DrawSliderSized (cb_context_t *cbx, int x, int y, float value,
	const char *label, int size)
{
	value = CLAMP (0.0f, value, 1.0f);
	Draw_Character (cbx, x - CHARACTER_SIZE, y, 128);

	for (int i = 0; i < size; i++)
		Draw_Character (cbx, x + i * CHARACTER_SIZE, y, 129);

	Draw_Character (cbx, x + size * CHARACTER_SIZE, y, 130);
	Draw_Character (cbx, x + (size - 1) * CHARACTER_SIZE * value, y, 131);

	M_Print (cbx, x + (size + 1) * CHARACTER_SIZE, y, label);
}

static void M_DrawSlider (cb_context_t *cbx, int x, int y, float value, const char *label)
{
	M_DrawSliderSized (cbx, x, y, value, label, MENU_SLIDER_SIZE);
}

/*
================
M_GetSliderPos
================
*/
static float
M_GetSliderPos (float low, float high, float current, qboolean backward, qboolean mouse, float clamped_mouse, int dir, float step, float snap_start)
{
	float f;

	if (mouse)
	{
		if (backward)
			f = high + (low - high) * (clamped_mouse - MENU_SLIDER_START) / MENU_SLIDER_EXTENT;
		else
			f = low + (high - low) * (clamped_mouse - MENU_SLIDER_START) / MENU_SLIDER_EXTENT;
	}
	else
	{
		if (backward)
			f = current - dir * step;
		else
			f = current + dir * step;
	}
	if (!mouse || f > snap_start)
		f = (int)(f / step + 0.5f) * step;
	if (f < low)
		f = low;
	else if (f > high)
		f = high;

	return f;
}

/*
================
M_DrawScrollbar
================
*/
static void M_DrawScrollbar (cb_context_t *cbx, int x, int y, float value, float size)
{
	scrollbar_x = x;
	scrollbar_y = y - 8;
	scrollbar_size = (size + 2) * CHARACTER_SIZE;
	value = CLAMP (0.0f, value, 1.0f);
	Draw_Character (cbx, x, y - CHARACTER_SIZE, 128 + 256);
	for (int i = 0; i < size; i++)
		Draw_Character (cbx, x, y + i * CHARACTER_SIZE, 129 + 256);
	Draw_Character (cbx, x, y + size * CHARACTER_SIZE, 130 + 256);
	Draw_Character (cbx, x, y + (size - 1) * CHARACTER_SIZE * value, 131 + 256);
}

/*
================
M_DrawCheckbox
================
*/
static void M_DrawCheckbox (cb_context_t *cbx, int x, int y, int on)
{
	if (on)
		M_Print (cbx, x, y, "on");
	else
		M_Print (cbx, x, y, "off");
}

//=============================================================================

int m_save_demonum;

/* Single-player starts that do not go through New Game: a co-op or deathmatch
 * game hosted earlier leaves maxplayers/coop/deathmatch set, which would make
 * the loaded game a multiplayer server (no pause, co-op respawn delay, co-op
 * autosaves). maxplayers cannot change while a server runs, so disconnect. */
static void M_QueueSinglePlayerSettings (void)
{
	if (svs.maxclients > 1 || coop.value || deathmatch.value)
		Cbuf_AddText ("disconnect\nmaxplayers 1\ndeathmatch 0\ncoop 0\n");
}

static qboolean M_CancelPendingConnection (void)
{
	m_return_onerror = false;
	if (!CL_ConnectionPending ())
		return false;
	CL_Disconnect_f ();
	IN_Activate ();
	key_dest = key_game;
	m_state = m_none;
	return true;
}

/* A mod's quake.rc may end with menu_main. A local map closes it, but a
 * remote connect or a server-driven game switch did not, so the main menu kept
 * every controller and key press after joining. Close only that menu. */
void M_CloseMainMenuForGame (void)
{
	if (key_dest != key_menu || m_state != m_main || cls.demoplayback)
		return;
	M_MenuChanged ();
	IN_Activate ();
	key_dest = key_game;
	m_state = m_none;
}

/*
================
M_ToggleMenu_f
================
*/
void M_ToggleMenu_f (void)
{
	M_MenuChanged ();
	if (M_CancelPendingConnection ())
		return;

	if (key_dest == key_menu)
	{
		if (m_state != m_main)
		{
			M_Menu_Main_f ();
			return;
		}

		IN_Activate ();
		key_dest = key_game;
		m_state = m_none;
		return;
	}
	if (key_dest == key_console)
	{
		Con_ToggleConsole_f ();
	}
	else
	{
		M_Menu_Main_f ();
	}
}

/*
================
M_InScrollbar
================
*/
static qboolean M_InScrollbar ()
{
	return scrollbar_grab || (scrollbar_size && (m_mouse_x >= scrollbar_x) && (m_mouse_x <= (scrollbar_x + 8)) && (m_mouse_y >= scrollbar_y) &&
							  (m_mouse_y <= (scrollbar_y + scrollbar_size)) && (m_mouse_y <= (scrollbar_y + scrollbar_size)));
}

/*
================
M_HandleScrollBarKeys
================
*/
qboolean M_HandleScrollBarKeys (const int key, int *cursor, int *first_drawn, const int num_total, const int max_on_screen)
{
	const int prev_cursor = *cursor;
	qboolean  handled_mouse = false;

	if (num_total == 0)
	{
		*cursor = 0;
		*first_drawn = 0;
		return false;
	}

	switch (key)
	{
	case K_MOUSE1:
		if (M_InScrollbar () && ((num_total - max_on_screen) > 0) && !slider_grab)
		{
			handled_mouse = true;
			scrollbar_grab = true;
			int clamped_mouse = CLAMP (scrollbar_y + 8, m_mouse_y, scrollbar_y + scrollbar_size - 8);
			*first_drawn = ((float)clamped_mouse - scrollbar_y - 8) / (scrollbar_size - 16) * (num_total - max_on_screen) + 0.5f;
			if (*cursor < *first_drawn)
				*cursor = *first_drawn;
			else if (*cursor >= *first_drawn + max_on_screen)
				*cursor = *first_drawn + max_on_screen - 1;
		}
		break;

	case K_HOME:
		*cursor = 0;
		*first_drawn = 0;
		break;

	case K_END:
		*cursor = num_total - 1;
		*first_drawn = num_total - max_on_screen;
		break;

	case K_PGUP:
		*cursor = q_max (0, *cursor - max_on_screen);
		*first_drawn = q_max (0, *first_drawn - max_on_screen);
		break;

	case K_PGDN:
		*cursor = q_min (num_total - 1, *cursor + max_on_screen);
		*first_drawn = q_min (*first_drawn + max_on_screen, num_total - max_on_screen);
		break;

	case K_UPARROW:
		if (*cursor == 0)
			*cursor = num_total - 1;
		else
			--*cursor;
		break;

	case K_DOWNARROW:
		if (*cursor == num_total - 1)
			*cursor = 0;
		else
			++*cursor;
		break;

	case K_MWHEELUP:
		*first_drawn = q_max (0, *first_drawn - 1);
		*cursor = q_min (*cursor, *first_drawn + max_on_screen - 1);
		break;

	case K_MWHEELDOWN:
		*first_drawn = q_min (*first_drawn + 1, num_total - max_on_screen);
		*cursor = q_max (*cursor, *first_drawn);
		break;
	}

	if (*cursor != prev_cursor)
		S_LocalSound ("misc/menu1.wav");

	if (num_total <= max_on_screen)
		*first_drawn = 0;
	else
		*first_drawn = CLAMP (*cursor - max_on_screen + 1, *first_drawn, *cursor);

	return handled_mouse;
}

/*
================
M_Mouse_InRect
================
*/
static qboolean M_Mouse_InRect (int left, int right, int top, int bottom)
{
	return m_mouse_x >= left && m_mouse_x <= right && m_mouse_y >= top && m_mouse_y <= bottom;
}

/*
================
M_Mouse_UpdateListCursor
================
*/
static void M_Mouse_UpdateListCursor (int *cursor, int left, int right, int top, int item_height, int num_items, int scroll_offset)
{
	if (!scrollbar_grab && !slider_grab && num_items > 0 && M_Mouse_InRect (left, right, top, top + item_height * num_items))
	{
		m_mouse_hover_state = m_state;
		m_mouse_hover_cursor = cursor;
		m_mouse_hover_value = scroll_offset + CLAMP (0, (m_mouse_y - top) / item_height, num_items - 1);
		if (m_mouse_moved)
			*cursor = m_mouse_hover_value;
	}
}

/*
================
M_Mouse_UpdateCursor
================
*/
void M_Mouse_UpdateCursor (int *cursor, int left, int right, int top, int item_height, int index)
{
	if (M_Mouse_InRect (left, right, top, top + item_height))
	{
		m_mouse_hover_state = m_state;
		m_mouse_hover_cursor = cursor;
		m_mouse_hover_value = index;
		if (m_mouse_moved)
			*cursor = index;
	}
}

//=============================================================================
/* MAIN MENU */

enum
{
	MAIN_SINGLEPLAYER,
	MAIN_MULTIPLAYER,
	MAIN_OPTIONS,
	MAIN_MODS,
	MAIN_HELP,
	MAIN_QUIT,
	MAIN_ITEMS
};

void M_Menu_Main_f (void)
{
	/* Returning to the main menu dismisses and cancels a server add-on request. */
	if (m_state == m_servermod)
		CL_ServerModDownload_Cancel ();
	M_MenuChanged ();
	if (key_dest != key_menu)
	{
		m_save_demonum = cls.demonum;
		cls.demonum = -1;
	}
	IN_DeactivateForMenu ();
	key_dest = key_menu;
	m_state = m_main;
}

static qpic_t *Get_Menu2 ()
{
	qboolean base_game = COM_GetGameNames (false)[0] == 0;
	// Check if user has actually installed vkquake.pak, otherwise fall back to old menu
	return (base_game && registered.value) ? Draw_TryCachePic ("gfx/mainmenu2.lmp", TEXPREF_ALPHA | TEXPREF_PAD | TEXPREF_NOPICMIP, PICFLAG_AUTO) : NULL;
}

/* Like Ironwail's main-menu split, keep the loaded art instead of replacing
 * custom mod menus. Draw_SubPic takes normalized offsets and extents. */
static void M_Main_DrawSlice (cb_context_t *cbx, qpic_t *pic, int y, int top, int height)
{
	if (height > 0)
		Draw_SubPic (cbx, 72, y, pic->width, height, pic, 0, top / (float)pic->height,
			1, height / (float)pic->height, NULL, 1.0f);
}

void M_Main_Draw (cb_context_t *cbx)
{
	int		f;
	qpic_t *p;
	qpic_t *menu2 = Get_Menu2 ();

	M_DrawTransPic (cbx, 16, 4, Draw_CachePic ("gfx/qplaque.lmp"));
	p = Draw_CachePic ("gfx/ttl_main.lmp");
	M_DrawPic (cbx, (320 - p->width) / 2, 4, p);

	if (menu2 && menu2->height >= 100)
	{
		/* Bundled menu2 has Help before Mods. Exchange those rows without
		 * changing its styled lettering (including Help / Ordering). */
		M_Main_DrawSlice (cbx, menu2, 32, 0, 60);
		M_Main_DrawSlice (cbx, menu2, 92, 80, 20);
		M_Main_DrawSlice (cbx, menu2, 112, 60, 20);
		M_Main_DrawSlice (cbx, menu2, 132, 100, menu2->height - 100);
	}
	else
	{
		qpic_t *mods = Draw_TryCachePic ("gfx/menumods.lmp", TEXPREF_ALPHA | TEXPREF_PAD | TEXPREF_NOPICMIP, PICFLAG_AUTO);
		p = Draw_CachePic ("gfx/mainmenu.lmp");
		const int split = q_min (60, p->height);
		M_Main_DrawSlice (cbx, p, 32, 0, split);
		if (mods)
			M_DrawTransPic (cbx, 72, 92, mods);
		else
		{
			/* Ironwail's 16-pixel colored text fallback uses the active font. */
			const char label[] = {'M' + 128, 'O' + 128, 'D' + 128, 'S' + 128, 0};
			Draw_String_Scaled (cbx, 74, 93, label, 2.0f);
		}
		M_Main_DrawSlice (cbx, p, 112, split, p->height - split);
	}

	f = (int)(realtime * 10) % 6;

	M_Mouse_UpdateListCursor (&m_main_cursor, 70, 320, 32, 20, MAIN_ITEMS, 0);
	M_DrawTransPic (cbx, 54, 32 + m_main_cursor * 20, Draw_CachePic (va ("gfx/menudot%i.lmp", f + 1)));
}

void M_Main_Key (int key)
{
	switch (key)
	{
	case K_MOUSE2:
	case K_ESCAPE:
	case K_BBUTTON:
		IN_Activate ();
		key_dest = key_game;
		m_state = m_none;
		cls.demonum = m_save_demonum;
		if (!cl_startdemos.value) /* QuakeSpasm customization: */
			break;
		if (cls.demonum != -1 && !cls.demoplayback && cls.state != ca_connected)
			CL_NextDemo ();
		break;

	case K_DOWNARROW:
		S_LocalSound ("misc/menu1.wav");
		if (++m_main_cursor >= MAIN_ITEMS)
			m_main_cursor = 0;
		break;

	case K_UPARROW:
		S_LocalSound ("misc/menu1.wav");
		if (--m_main_cursor < 0)
			m_main_cursor = MAIN_ITEMS - 1;
		break;

	case K_ENTER:
	case K_KP_ENTER:
	case K_ABUTTON:
	case K_MOUSE1:
		switch (m_main_cursor)
		{
		case MAIN_SINGLEPLAYER:
			M_Menu_SinglePlayer_f ();
			break;

		case MAIN_MULTIPLAYER:
			M_Menu_MultiPlayer_f ();
			break;

		case MAIN_OPTIONS:
			M_Menu_Options_f ();
			break;

		case MAIN_MODS:
			M_Menu_Mods_f ();
			break;

		case MAIN_HELP:
			M_Menu_Help_f ();
			break;

		case MAIN_QUIT:
			M_Menu_Quit_f ();
			break;
		}
	}
}

typedef struct
{
	double scroll_time;
	double scroll_wait_time;
} menuticker_t;

static void M_Ticker_Init (menuticker_t *ticker)
{
	ticker->scroll_time = 0.0;
	ticker->scroll_wait_time = 1.0;
}

static void M_Ticker_Update (menuticker_t *ticker)
{
	if (ticker->scroll_wait_time <= 0.0)
		ticker->scroll_time += host_rawframetime;
	else
		ticker->scroll_wait_time = q_max (0.0, ticker->scroll_wait_time - host_rawframetime);
}

static qboolean M_Ticker_Key (menuticker_t *ticker, int key)
{
	switch (key)
	{
	case K_RIGHTARROW:
		ticker->scroll_time += 0.25;
		ticker->scroll_wait_time = 1.5;
		return true;

	case K_LEFTARROW:
		ticker->scroll_time -= 0.25;
		ticker->scroll_wait_time = 1.5;
		return true;

	default:
		return false;
	}
}

/*
================
M_PrintScroll
================
*/
static void M_PrintScroll (cb_context_t *cbx, int x, int y, int maxwidth, const char *str, double time, qboolean color)
{
	int	 maxchars = maxwidth / CHARACTER_SIZE;
	int	 len = strlen (str);
	int	 i, ofs;
	char mask = color ? 0x80 : 0;

	if (len <= maxchars)
	{
		if (color)
			M_Print (cbx, x, y, str);
		else
			M_PrintWhite (cbx, x, y, str);
		return;
	}

	ofs = (int)floor (time * 4.0);
	ofs %= len + 5;
	if (ofs < 0)
		ofs += len + 5;

	for (i = 0; i < maxchars; i++)
	{
		char c = (ofs < len) ? str[ofs] : " /// "[ofs - len];
		Draw_Character (cbx, x, y, c ^ mask);
		x += CHARACTER_SIZE;
		if (++ofs >= len + 5)
			ofs = 0;
	}
}

//=============================================================================
/* SINGLE PLAYER MENU */

int				m_singleplayer_cursor;
static qboolean m_singleplayer_showlevels;
#define SINGLEPLAYER_ITEMS (3 + (m_singleplayer_showlevels ? 1 : 0))

static void M_Menu_SinglePlayer_f (void)
{
	M_MenuChanged ();
	IN_DeactivateForMenu ();
	key_dest = key_menu;
	m_state = m_singleplayer;
	if (m_singleplayer_cursor >= SINGLEPLAYER_ITEMS)
		m_singleplayer_cursor = 0;
}

static void M_SinglePlayer_Draw (cb_context_t *cbx)
{
	int		f;
	qpic_t *p;

	M_DrawTransPic (cbx, 16, 4, Draw_CachePic ("gfx/qplaque.lmp"));
	p = Draw_CachePic ("gfx/ttl_sgl.lmp");
	M_DrawPic (cbx, (320 - p->width) / 2, 4, p);
	M_DrawTransPic (cbx, 72, 32, Draw_CachePic ("gfx/sp_menu.lmp"));
	if (m_singleplayer_showlevels)
		M_DrawTransPic (cbx, 72, 92, Draw_CachePic ("gfx/sp_maps.lmp"));

	f = (int)(realtime * 10) % 6;

	M_Mouse_UpdateListCursor (&m_singleplayer_cursor, 70, 320, 32, 20, SINGLEPLAYER_ITEMS, 0);
	M_DrawTransPic (cbx, 54, 32 + m_singleplayer_cursor * 20, Draw_CachePic (va ("gfx/menudot%i.lmp", f + 1)));
}

static void M_SinglePlayer_Key (int key)
{
	switch (key)
	{
	case K_MOUSE2:
	case K_ESCAPE:
	case K_BBUTTON:
		M_Menu_Main_f ();
		break;

	case K_DOWNARROW:
		S_LocalSound ("misc/menu1.wav");
		if (++m_singleplayer_cursor >= SINGLEPLAYER_ITEMS)
			m_singleplayer_cursor = 0;
		break;

	case K_UPARROW:
		S_LocalSound ("misc/menu1.wav");
		if (--m_singleplayer_cursor < 0)
			m_singleplayer_cursor = SINGLEPLAYER_ITEMS - 1;
		break;

	case K_MOUSE1:
	case K_ENTER:
	case K_KP_ENTER:
	case K_ABUTTON:
		m_entersound = true;

		switch (m_singleplayer_cursor)
		{
		case 0:
			if (sv.active)
				if (!SCR_ModalMessage ("Are you sure you want to\nstart a new game? (y/n)\n", 0.0f))
					break;
			SCR_BeginLoadingPlaque ();
			IN_Activate ();
			key_dest = key_game;
			m_state = m_none;
			if (sv.active)
				Cbuf_AddText ("disconnect\n");
			Cbuf_AddText ("maxplayers 1\n");
			Cbuf_AddText ("deathmatch 0\n"); // johnfitz
			Cbuf_AddText ("coop 0\n");		 // johnfitz
			Cbuf_AddText ("map start\n");
			break;

		case 1:
			M_Menu_Load_f ();
			break;

		case 2:
			M_Menu_Save_f ();
			break;

		case 3:
			M_Menu_Maps_f ();
			break;
		}
	}
}

//=============================================================================
/* LOAD/SAVE MENU */

int load_cursor; // 0 < load_cursor < MAX_SAVEGAMES

#define MAX_SAVEGAMES 20 /* johnfitz -- increased from 12 */
char			m_filenames[MAX_SAVEGAMES][SAVEGAME_COMMENT_LENGTH + 1];
int				loadable[MAX_SAVEGAMES];
static char		quicksave_filename[SAVEGAME_COMMENT_LENGTH + 1];
static qboolean quicksave_available;
static char		autosave_filename[SAVEGAME_COMMENT_LENGTH + 1];
static qboolean autosave_available;

static qboolean M_ScanSave (const char *save_name, char *comment, size_t comment_size, const char *legacy_dir, qboolean have_legacy_saves)
{
	int	   j, version;
	size_t k;
	char   path[MAX_OSPATH];
	char   save_comment[SAVEGAME_COMMENT_LENGTH + 1];
	FILE  *f;

	for (j = 0; j < (have_legacy_saves ? 2 : 1); j++)
	{
		q_snprintf (path, sizeof (path), "%s/%s.sav", j ? legacy_dir : com_gamedir, save_name);
		f = Sys_fopen (path, "r");
		if (!f)
			continue;
		if (fscanf (f, "%i\n", &version) != 1 || (version != 5 && version != 6) || (version == 6 && fscanf (f, "%*1023s\n") == EOF) ||
			fscanf (f, "%" QS_STRINGIFY (SAVEGAME_COMMENT_LENGTH) "s\n", save_comment) != 1)
		{
			fclose (f);
			continue;
		}
		fclose (f);

		if (comment && comment_size)
		{
			q_strlcpy (comment, save_comment, comment_size);
			for (k = 0; comment[k]; k++)
			{
				if (comment[k] == '_')
					comment[k] = ' ';
			}
		}
		return true;
	}

	return false;
}

static void M_ScanSaves (void)
{
	int		 i;
	char	 save_name[16];
	char	 legacy_dir[MAX_OSPATH];
	qboolean have_legacy_saves = COM_GetLegacySaveDir (legacy_dir, sizeof (legacy_dir));

	quicksave_available = M_ScanSave ("quick", quicksave_filename, sizeof (quicksave_filename), legacy_dir, have_legacy_saves);
	autosave_available = M_ScanSave ("autosave", autosave_filename, sizeof (autosave_filename), legacy_dir, have_legacy_saves);

	for (i = 0; i < MAX_SAVEGAMES; i++)
	{
		q_strlcpy (m_filenames[i], "--- UNUSED SLOT ---", sizeof (m_filenames[i]));
		q_snprintf (save_name, sizeof (save_name), "s%i", i);
		loadable[i] = M_ScanSave (save_name, m_filenames[i], sizeof (m_filenames[i]), legacy_dir, have_legacy_saves);
	}
}

static void M_PrintSavegame (cb_context_t *cbx, int x, int y, const char *comment, const char *title)
{
	char   level_name[SAVEGAME_LEVEL_LENGTH + 1];
	size_t comment_length = strlen (comment);
	size_t level_length = q_min (comment_length, SAVEGAME_LEVEL_LENGTH);

	if (!title)
	{
		memcpy (level_name, comment, level_length);
		while (level_length && level_name[level_length - 1] == ' ')
			level_length--;
		level_name[level_length] = '\0';
		title = level_name;
	}

	M_PrintElided (cbx, x, y, title, SAVEGAME_LEVEL_LENGTH - 2);
	if (comment_length > SAVEGAME_LEVEL_LENGTH)
		M_Print (cbx, x + SAVEGAME_LEVEL_LENGTH * CHARACTER_SIZE, y, comment + SAVEGAME_LEVEL_LENGTH);
}

static void M_Menu_Load_f (void)
{
	M_MenuChanged ();
	m_state = m_load;

	IN_DeactivateForMenu ();
	key_dest = key_menu;
	M_ScanSaves ();
	if (load_cursor >= MAX_SAVEGAMES + quicksave_available + autosave_available)
		load_cursor = MAX_SAVEGAMES + quicksave_available + autosave_available - 1;
}

static void M_Menu_Save_f (void)
{
	if (!sv.active)
		return;
	if (cl.intermission)
		return;
	if (svs.maxclients != 1)
		return;
	M_MenuChanged ();
	m_state = m_save;

	IN_DeactivateForMenu ();
	key_dest = key_menu;
	M_ScanSaves ();
	if (load_cursor >= MAX_SAVEGAMES)
		load_cursor = MAX_SAVEGAMES - 1;
}

static void M_Load_Draw (cb_context_t *cbx)
{
	int		i, row;
	qpic_t *p;

	p = Draw_CachePic ("gfx/p_load.lmp");
	M_DrawPic (cbx, (320 - p->width) / 2, 4, p);

	row = 0;
	if (quicksave_available)
		M_PrintSavegame (cbx, 16, 32 + 8 * row++, quicksave_filename, "Quicksave");
	if (autosave_available)
		M_PrintSavegame (cbx, 16, 32 + 8 * row++, autosave_filename, "Autosave");
	for (i = 0; i < MAX_SAVEGAMES; i++, row++)
		M_PrintSavegame (cbx, 16, 32 + 8 * row, m_filenames[i], NULL);

	// line cursor
	M_Mouse_UpdateListCursor (&load_cursor, 16, 320, 32, 8, MAX_SAVEGAMES + quicksave_available + autosave_available, 0);
	Draw_Character (cbx, 8, 32 + load_cursor * 8, 12 + ((int)(realtime * 4) & 1));
}

static void M_Save_Draw (cb_context_t *cbx)
{
	int		i;
	qpic_t *p;

	p = Draw_CachePic ("gfx/p_save.lmp");
	M_DrawPic (cbx, (320 - p->width) / 2, 4, p);

	for (i = 0; i < MAX_SAVEGAMES; i++)
		M_PrintSavegame (cbx, 16, 32 + 8 * i, m_filenames[i], NULL);

	// line cursor
	M_Mouse_UpdateListCursor (&load_cursor, 16, 320, 32, 8, MAX_SAVEGAMES, 0);
	Draw_Character (cbx, 8, 32 + load_cursor * 8, 12 + ((int)(realtime * 4) & 1));
}

static void M_Load_Key (int k)
{
	int		 num_items = MAX_SAVEGAMES + quicksave_available + autosave_available;
	int		 save_slot = load_cursor - quicksave_available - autosave_available;
	qboolean quicksave_selected = quicksave_available && load_cursor == 0;
	qboolean autosave_selected = autosave_available && load_cursor == quicksave_available;

	switch (k)
	{
	case K_MOUSE2:
	case K_ESCAPE:
	case K_BBUTTON:
		M_Menu_SinglePlayer_f ();
		break;

	case K_MOUSE1:
	case K_ENTER:
	case K_KP_ENTER:
	case K_ABUTTON:
		S_LocalSound ("misc/menu2.wav");
		if (!quicksave_selected && !autosave_selected && (save_slot < 0 || save_slot >= MAX_SAVEGAMES || !loadable[save_slot]))
			return;

		// Draw before leaving the menu so disconnected loads don't expose the console.
		SCR_BeginLoadingPlaque ();

		m_state = m_none;
		IN_Activate ();
		key_dest = key_game;

		// issue the load command
		M_QueueSinglePlayerSettings ();
		if (quicksave_selected)
			Cbuf_AddText ("load quick\n");
		else if (autosave_selected)
			Cbuf_AddText ("load autosave\n");
		else
			Cbuf_AddText (va ("load s%i\n", save_slot));
		return;

	case K_UPARROW:
	case K_LEFTARROW:
		S_LocalSound ("misc/menu1.wav");
		load_cursor--;
		if (load_cursor < 0)
			load_cursor = num_items - 1;
		break;

	case K_DOWNARROW:
	case K_RIGHTARROW:
		S_LocalSound ("misc/menu1.wav");
		load_cursor++;
		if (load_cursor >= num_items)
			load_cursor = 0;
		break;
	}
}

static void M_Save_Key (int k)
{
	switch (k)
	{
	case K_MOUSE2:
	case K_ESCAPE:
	case K_BBUTTON:
		M_Menu_SinglePlayer_f ();
		break;

	case K_MOUSE1:
	case K_ENTER:
	case K_KP_ENTER:
	case K_ABUTTON:
		m_state = m_none;
		IN_Activate ();
		key_dest = key_game;
		Cbuf_AddText (va ("save s%i\n", load_cursor));
		return;

	case K_UPARROW:
	case K_LEFTARROW:
		S_LocalSound ("misc/menu1.wav");
		load_cursor--;
		if (load_cursor < 0)
			load_cursor = MAX_SAVEGAMES - 1;
		break;

	case K_DOWNARROW:
	case K_RIGHTARROW:
		S_LocalSound ("misc/menu1.wav");
		load_cursor++;
		if (load_cursor >= MAX_SAVEGAMES)
			load_cursor = 0;
		break;
	}
}

//=============================================================================
/* MULTIPLAYER MENU */

int m_multiplayer_cursor;
#define MULTIPLAYER_ITEMS 3

static void M_Menu_MultiPlayer_f (void)
{
	IN_DeactivateForMenu ();
	key_dest = key_menu;
	m_state = m_multiplayer;
	m_entersound = true;
}

static void M_MultiPlayer_Draw (cb_context_t *cbx)
{
	int		f;
	qpic_t *p;

	M_DrawTransPic (cbx, 16, 4, Draw_CachePic ("gfx/qplaque.lmp"));
	p = Draw_CachePic ("gfx/p_multi.lmp");
	M_DrawPic (cbx, (320 - p->width) / 2, 4, p);
	M_DrawTransPic (cbx, 72, 32, Draw_CachePic ("gfx/mp_menu.lmp"));

	f = (int)(realtime * 10) % 6;

	M_Mouse_UpdateListCursor (&m_multiplayer_cursor, 70, 320, 32, 20, MULTIPLAYER_ITEMS, 0);
	M_DrawTransPic (cbx, 54, 32 + m_multiplayer_cursor * 20, Draw_CachePic (va ("gfx/menudot%i.lmp", f + 1)));

	if (ipxAvailable || ipv4Available || ipv6Available)
		return;
	M_PrintWhite (cbx, (320 / 2) - ((27 * 8) / 2), 148, "No Communications Available");
}

static void M_MultiPlayer_Key (int key)
{
	switch (key)
	{
	case K_MOUSE2:
	case K_ESCAPE:
	case K_BBUTTON:
		M_Menu_Main_f ();
		break;

	case K_DOWNARROW:
		S_LocalSound ("misc/menu1.wav");
		if (++m_multiplayer_cursor >= MULTIPLAYER_ITEMS)
			m_multiplayer_cursor = 0;
		break;

	case K_UPARROW:
		S_LocalSound ("misc/menu1.wav");
		if (--m_multiplayer_cursor < 0)
			m_multiplayer_cursor = MULTIPLAYER_ITEMS - 1;
		break;

	case K_MOUSE1:
	case K_ENTER:
	case K_KP_ENTER:
	case K_ABUTTON:
		m_entersound = true;
		switch (m_multiplayer_cursor)
		{
		case 0:
			if (ipxAvailable || ipv4Available || ipv6Available)
				M_Menu_Net_f ();
			break;

		case 1:
			if (ipxAvailable || ipv4Available || ipv6Available)
				M_Menu_Net_f ();
			break;

		case 2:
			M_Menu_Setup_f ();
			break;
		}
	}
}

//=============================================================================
/* ON-SCREEN KEYBOARD
 *
 * A modal keyboard over a menu's text field, for VR (laser + trigger) and
 * gamepads. Characters go through the owning menu's own Char handler and
 * Backspace through its Key handler, so each field keeps its length limit and
 * validation. A physical keyboard still types while it is open. */

typedef struct
{
	qboolean		active;
	enum m_state_e	owner;
	const char	   *title;
	const char	   *text; /* the field's live buffer */
	const char	   *done_label;
	int				cursor;
	qboolean		shift;
	void (*on_char) (int key);
	void (*on_key) (int key);
	void (*on_done) (void);
} m_keyboard_t;

static m_keyboard_t m_keyboard;

static qboolean M_Keyboard_Active (void)
{
	if (m_keyboard.active && (key_dest != key_menu || m_state != m_keyboard.owner))
		m_keyboard.active = false;
	return m_keyboard.active;
}

/* Open on a field activation from VR (laser or trigger) or a gamepad's A;
 * keyboard and mouse users type into the field directly. */
static qboolean M_Keyboard_Wanted (int key)
{
	return V_TrackedSessionActive () || key == K_ABUTTON;
}

static void M_Keyboard_Open (const char *title, const char *text, void (*on_char) (int), void (*on_key) (int),
	const char *done_label, void (*on_done) (void))
{
	memset (&m_keyboard, 0, sizeof (m_keyboard));
	m_keyboard.active = true;
	m_keyboard.owner = m_state;
	m_keyboard.title = title;
	m_keyboard.text = text;
	m_keyboard.on_char = on_char;
	m_keyboard.on_key = on_key;
	m_keyboard.done_label = done_label ? done_label : "Done";
	m_keyboard.on_done = on_done;
	m_keyboard.cursor = text && text[0] ? TEXT_KEYBOARD_DONE : 0;
	scrollbar_grab = slider_grab = false;
	M_MenuChanged ();
	S_LocalSound ("misc/menu1.wav");
}

static void M_Keyboard_Close (void)
{
	m_keyboard.active = false;
	M_MenuChanged ();
}

static void M_Keyboard_Backspace (void)
{
	if (m_keyboard.on_key && m_keyboard.text && m_keyboard.text[0])
		m_keyboard.on_key (K_BACKSPACE);
}

static void M_Keyboard_ActivateKey (int key)
{
	switch (key)
	{
	case TEXT_KEYBOARD_SHIFT:
		m_keyboard.shift = !m_keyboard.shift;
		break;
	case TEXT_KEYBOARD_BACKSPACE:
		M_Keyboard_Backspace ();
		break;
	case TEXT_KEYBOARD_CLEAR:
		for (int guard = 0; guard < 256 && m_keyboard.text && m_keyboard.text[0]; ++guard)
			M_Keyboard_Backspace ();
		break;
	case TEXT_KEYBOARD_DONE:
	{
		void (*on_done) (void) = m_keyboard.on_done;
		M_Keyboard_Close ();
		if (on_done)
			on_done ();
		return;
	}
	default:
	{
		const char c = TextKeyboard_Char (key, m_keyboard.shift);
		if (!c || !m_keyboard.on_char)
			return;
		m_keyboard.on_char (c);
		/* Shift applies to one character, like a phone keyboard. */
		if (key < TEXT_KEYBOARD_CHAR_KEYS)
			m_keyboard.shift = false;
		break;
	}
	}
	S_LocalSound ("misc/menu1.wav");
}

static void M_Keyboard_Key (int key)
{
	switch (key)
	{
	case K_MOUSE2:
	case K_ESCAPE:
	case K_BBUTTON:
	case K_YBUTTON:
		M_Keyboard_Close ();
		S_LocalSound ("misc/menu1.wav");
		return;
	case K_LEFTARROW:
	case K_RIGHTARROW:
		m_keyboard.cursor = TextKeyboard_KeyHorizontal (m_keyboard.cursor, key == K_LEFTARROW ? -1 : 1);
		return;
	case K_UPARROW:
	case K_VR_RIGHT_STICK_UP:
	case K_DOWNARROW:
	case K_VR_RIGHT_STICK_DOWN:
		m_keyboard.cursor = TextKeyboard_KeyVertical (m_keyboard.cursor, key == K_UPARROW || key == K_VR_RIGHT_STICK_UP ? -1 : 1);
		return;
	case K_BACKSPACE:
	case K_XBUTTON:
		M_Keyboard_ActivateKey (TEXT_KEYBOARD_BACKSPACE);
		return;
	case K_DEL:
		M_Keyboard_ActivateKey (TEXT_KEYBOARD_CLEAR);
		return;
	case K_LSHOULDER:
	case K_RSHOULDER:
		M_Keyboard_ActivateKey (TEXT_KEYBOARD_SHIFT);
		return;
	case K_ENTER:
	case K_KP_ENTER:
		/* A physical Enter finishes the field. */
		M_Keyboard_ActivateKey (TEXT_KEYBOARD_DONE);
		return;
	case K_MOUSE1:
		if (TextKeyboard_KeyAt (m_mouse_x, m_mouse_y) != m_keyboard.cursor)
			return;
		/* fall through */
	case K_ABUTTON:
		M_Keyboard_ActivateKey (m_keyboard.cursor);
		return;
	default:
		return;
	}
}

static void M_Keyboard_Char (int key)
{
	if (m_keyboard.on_char && key >= ' ' && key <= '~')
		m_keyboard.on_char (key);
}

static void M_Keyboard_Draw (cb_context_t *cbx)
{
	char field[64];
	const int length = m_keyboard.text ? (int)strlen (m_keyboard.text) : 0;
	const int shown = 36;

	Draw_Fill (cbx, 0, 0, 320, 200, 0, 0.6f);
	M_PrintWhite (cbx, 8, 6, m_keyboard.title ? m_keyboard.title : "");
	Draw_Fill (cbx, 8, 22, 304, 22, 4, 0.95f);
	q_snprintf (field, sizeof (field), "%s%c", m_keyboard.text ? m_keyboard.text + q_max (0, length + 1 - shown) : "",
		((int)(realtime * 4) & 1) ? '_' : ' ');
	M_PrintWhite (cbx, 16, 29, field);
	for (int key = 0; key < TEXT_KEYBOARD_KEY_COUNT; ++key)
	{
		const text_keyboard_rect_t r = TextKeyboard_KeyRect (key);
		char glyph[2] = {TextKeyboard_Char (key, m_keyboard.shift), 0};
		const char *label = key < TEXT_KEYBOARD_CHAR_KEYS ? glyph :
			key == TEXT_KEYBOARD_SHIFT ? "Shift" : key == TEXT_KEYBOARD_SPACE ? "Space" :
			key == TEXT_KEYBOARD_BACKSPACE ? "Back" : key == TEXT_KEYBOARD_CLEAR ? "Clear" : m_keyboard.done_label;
		const qboolean lit = key == m_keyboard.cursor || (key == TEXT_KEYBOARD_SHIFT && m_keyboard.shift);
		M_Mouse_UpdateCursor (&m_keyboard.cursor, r.x, r.x + r.w - 1, r.y, r.h - 1, key);
		Draw_Fill (cbx, r.x, r.y, r.w, r.h, lit ? 14 : 4, 0.9f);
		if (key == m_keyboard.cursor)
			M_Print (cbx, r.x + (r.w - (int)strlen (label) * 8) / 2, r.y + 7, label);
		else
			M_PrintWhite (cbx, r.x + (r.w - (int)strlen (label) * 8) / 2, r.y + 7, label);
	}
	if (V_TrackedSessionActive ())
	{
		char line[64];
		M_PrintWhite (cbx, 8, 180, "Aim at a key and pull the trigger");
		q_snprintf (line, sizeof (line), "%s: close", M_PromptKey (M_PROMPT_BACK));
		M_PrintWhite (cbx, 8, 190, line);
	}
	else if (joy_active_controller)
	{
		M_PrintWhite (cbx, 8, 180, "D-pad: choose  A: type  X: backspace");
		M_PrintWhite (cbx, 8, 190, "LB/RB: shift  B: close");
	}
	else
	{
		M_PrintWhite (cbx, 8, 180, "Type or click keys  Enter: done");
		M_PrintWhite (cbx, 8, 190, "Esc: close");
	}
}

//=============================================================================
/* SETUP MENU */

int setup_cursor = 5;
int setup_cursor_table[] = {40, 56, 80, 104, 136, 164};

char setup_hostname[16];
char setup_myname[16];
int	 setup_oldtop;
int	 setup_oldbottom;
int	 setup_top;
int	 setup_bottom;
int	 setup_avatar;
int	 setup_oldavatar;

#define NUM_SETUP_CMDS 6

static void M_Menu_Setup_f (void)
{
	IN_DeactivateForMenu ();
	key_dest = key_menu;
	m_state = m_setup;
	m_entersound = true;
	q_strlcpy (setup_myname, cl_name.string, sizeof (setup_myname));
	q_strlcpy (setup_hostname, hostname.string, sizeof (setup_hostname));
	setup_top = setup_oldtop = ((int)cl_topcolor.value);
	setup_bottom = setup_oldbottom = ((int)cl_bottomcolor.value);
	setup_avatar = CustomAvatar_IdForKey (cl_avatar.string);
	if (setup_avatar < PLAYER_AVATAR_RANGER)
		setup_avatar = PLAYER_AVATAR_RANGER;
	setup_oldavatar = setup_avatar;
}

static void M_Setup_Draw (cb_context_t *cbx)
{
	qpic_t *p;

	M_DrawTransPic (cbx, 16, 4, Draw_CachePic ("gfx/qplaque.lmp"));
	p = Draw_CachePic ("gfx/p_multi.lmp");
	M_DrawPic (cbx, (320 - p->width) / 2, 4, p);

	M_Print (cbx, 64, 40, "Hostname");
	M_DrawTextBox (cbx, 160, 32, 16, 1);
	M_Print (cbx, 168, 40, setup_hostname);

	M_Print (cbx, 64, 56, "Your name");
	M_DrawTextBox (cbx, 160, 48, 16, 1);
	M_Print (cbx, 168, 56, setup_myname);

	M_Print (cbx, 64, 80, "Shirt color");
	M_Print (cbx, 64, 104, "Pants color");
	M_Print (cbx, 64, 120, "Player model");
	M_Print (cbx, 64, 136, CustomAvatar_DisplayNameForId (setup_avatar));

	M_DrawTextBox (cbx, 64, 164 - 8, 14, 1);
	M_Print (cbx, 72, 164, "Accept Changes");

	p = Draw_CachePic ("gfx/bigbox.lmp");
	M_DrawTransPic (cbx, 160, 64, p);
	p = Draw_CachePic ("gfx/menuplyr.lmp");
	M_DrawTransPicTranslate (cbx, 172, 72, p, setup_top, setup_bottom);

	for (int i = 0; i < NUM_SETUP_CMDS; ++i)
		M_Mouse_UpdateCursor (&setup_cursor, 0, 400, setup_cursor_table[i], 8, i);
	Draw_Character (cbx, 56, setup_cursor_table[setup_cursor], 12 + ((int)(realtime * 4) & 1));

	if (setup_cursor == 0)
		Draw_Character (cbx, 168 + 8 * strlen (setup_hostname), setup_cursor_table[setup_cursor], 10 + ((int)(realtime * 4) & 1));

	if (setup_cursor == 1)
		Draw_Character (cbx, 168 + 8 * strlen (setup_myname), setup_cursor_table[setup_cursor], 10 + ((int)(realtime * 4) & 1));
}

static void M_Setup_Key (int k)
{
	switch (k)
	{
	case K_MOUSE2:
	case K_ESCAPE:
	case K_BBUTTON:
		M_Menu_MultiPlayer_f ();
		break;

	case K_UPARROW:
		S_LocalSound ("misc/menu1.wav");
		setup_cursor--;
		if (setup_cursor < 0)
			setup_cursor = NUM_SETUP_CMDS - 1;
		break;

	case K_DOWNARROW:
		S_LocalSound ("misc/menu1.wav");
		setup_cursor++;
		if (setup_cursor >= NUM_SETUP_CMDS)
			setup_cursor = 0;
		break;

	case K_LEFTARROW:
		if (setup_cursor < 2 || setup_cursor == 5)
			return;
		S_LocalSound ("misc/menu3.wav");
		if (setup_cursor == 2)
			setup_top = setup_top - 1;
		if (setup_cursor == 3)
			setup_bottom = setup_bottom - 1;
		if (setup_cursor == 4)
			setup_avatar = setup_avatar - 1;
		break;
	case K_RIGHTARROW:
		if (setup_cursor < 2 || setup_cursor == 5)
			return;
	forward:
		S_LocalSound ("misc/menu3.wav");
		if (setup_cursor == 2)
			setup_top = setup_top + 1;
		if (setup_cursor == 3)
			setup_bottom = setup_bottom + 1;
		if (setup_cursor == 4)
			setup_avatar = setup_avatar + 1;
		break;

	case K_MOUSE1:
	case K_ENTER:
	case K_KP_ENTER:
	case K_ABUTTON:
		if (setup_cursor == 0 || setup_cursor == 1)
		{
			if (M_Keyboard_Wanted (k))
				M_Keyboard_Open (setup_cursor == 0 ? "Hostname" : "Your name", setup_cursor == 0 ? setup_hostname : setup_myname,
					M_Setup_Char, M_Setup_Key, NULL, NULL);
			return;
		}

		if (setup_cursor == 2 || setup_cursor == 3 || setup_cursor == 4)
			goto forward;

		// setup_cursor == 5 (OK)
		if (strcmp (cl_name.string, setup_myname) != 0)
			Cbuf_AddText (va ("name \"%s\"\n", setup_myname));
		if (strcmp (hostname.string, setup_hostname) != 0)
			Cvar_Set ("hostname", setup_hostname);
		if (setup_top != setup_oldtop || setup_bottom != setup_oldbottom)
			Cbuf_AddText (va ("color %i %i\n", setup_top, setup_bottom));
		if (setup_avatar != setup_oldavatar)
			Cvar_Set ("cl_avatar", CustomAvatar_KeyForId (setup_avatar));
		m_entersound = true;
		M_Menu_MultiPlayer_f ();
		break;

	case K_BACKSPACE:
		if (setup_cursor == 0)
		{
			if (strlen (setup_hostname))
				setup_hostname[strlen (setup_hostname) - 1] = 0;
		}

		if (setup_cursor == 1)
		{
			if (strlen (setup_myname))
				setup_myname[strlen (setup_myname) - 1] = 0;
		}
		break;
	}

	if (setup_top > 13)
		setup_top = 0;
	if (setup_top < 0)
		setup_top = 13;
	if (setup_bottom > 13)
		setup_bottom = 0;
	if (setup_bottom < 0)
		setup_bottom = 13;
	if (setup_avatar >= CustomAvatar_TotalCount ())
		setup_avatar = PLAYER_AVATAR_RANGER;
	if (setup_avatar < PLAYER_AVATAR_RANGER)
		setup_avatar = CustomAvatar_TotalCount () - 1;
}

static void M_Setup_Char (int k)
{
	int l;

	switch (setup_cursor)
	{
	case 0:
		l = strlen (setup_hostname);
		if (l < 15)
		{
			setup_hostname[l + 1] = 0;
			setup_hostname[l] = k;
		}
		break;
	case 1:
		l = strlen (setup_myname);
		if (l < 15)
		{
			setup_myname[l + 1] = 0;
			setup_myname[l] = k;
		}
		break;
	}
}

qboolean M_Setup_TextEntry (void)
{
	return (setup_cursor == 0 || setup_cursor == 1);
}

//=============================================================================
/* NET MENU */

int m_net_cursor;
int m_first_net_item;
int m_net_items;

static const char *net_helpMessage[] = {
	/* .........1.........2.... */
	" Novell network LANs    ", " or Windows 95 DOS-box. ", "                        ", "(LAN=Local Area Network)",

	" Commonly used to play  ", " over the Internet, but ", " also used on a Local   ", " Area Network.          "};

static void M_Menu_Net_f (void)
{
	M_MenuChanged ();
	IN_DeactivateForMenu ();
	key_dest = key_menu;
	m_state = m_net;

	m_net_items = 2;
	m_first_net_item = 0;
	if (!ipxAvailable)
	{
		m_net_items -= 1;
		m_first_net_item += 1;
	}
	if (!ipv4Available && !ipv6Available)
		m_net_items -= 1;

	m_net_cursor = CLAMP (m_first_net_item, m_net_cursor, m_first_net_item + m_net_items - 1);
}

static void M_Net_Draw (cb_context_t *cbx)
{
	int		f;
	qpic_t *p;

	M_DrawTransPic (cbx, 16, 4, Draw_CachePic ("gfx/qplaque.lmp"));
	p = Draw_CachePic ("gfx/p_multi.lmp");
	M_DrawPic (cbx, (320 - p->width) / 2, 4, p);

	f = 32;

	if (ipxAvailable)
		p = Draw_CachePic ("gfx/netmen3.lmp");
	else
		p = Draw_CachePic ("gfx/dim_ipx.lmp");
	M_DrawTransPic (cbx, 72, f, p);

	f += 19;
	if (ipv4Available || ipv6Available)
		p = Draw_CachePic ("gfx/netmen4.lmp");
	else
		p = Draw_CachePic ("gfx/dim_tcp.lmp");
	M_DrawTransPic (cbx, 72, f, p);

	f = (320 - 26 * 8) / 2;
	M_DrawTextBox (cbx, f, 96, 24, 4);
	f += 8;
	M_Print (cbx, f, 104, net_helpMessage[m_net_cursor * 4 + 0]);
	M_Print (cbx, f, 112, net_helpMessage[m_net_cursor * 4 + 1]);
	M_Print (cbx, f, 120, net_helpMessage[m_net_cursor * 4 + 2]);
	M_Print (cbx, f, 128, net_helpMessage[m_net_cursor * 4 + 3]);

	f = (int)(realtime * 10) % 6;
	M_Mouse_UpdateListCursor (&m_net_cursor, 70, 320, 32 + m_first_net_item * 20, 20, m_net_items, m_first_net_item);
	M_DrawTransPic (cbx, 54, 32 + m_net_cursor * 20, Draw_CachePic (va ("gfx/menudot%i.lmp", f + 1)));
}

static void M_Net_Key (int k)
{
	switch (k)
	{
	case K_MOUSE2:
	case K_ESCAPE:
	case K_BBUTTON:
		M_Menu_MultiPlayer_f ();
		break;

	case K_DOWNARROW:
		S_LocalSound ("misc/menu1.wav");
		if (++m_net_cursor >= m_first_net_item + m_net_items)
			m_net_cursor = m_first_net_item;
		break;

	case K_UPARROW:
		S_LocalSound ("misc/menu1.wav");
		if (--m_net_cursor < m_first_net_item)
			m_net_cursor = m_first_net_item + m_net_items - 1;
		break;

	case K_MOUSE1:
	case K_ENTER:
	case K_KP_ENTER:
	case K_ABUTTON:
		m_entersound = true;
		M_Menu_LanConfig_f ();
		break;
	}
}

//=============================================================================
/* GAME OPTIONS MENU */

enum
{
	GAME_OPT_SCALE,
	GAME_OPT_SBALPHA,
	GAME_OPT_MOUSESPEED,
	GAME_OPT_VIEWBOB,
	GAME_OPT_VIEWROLL,
	GAME_OPT_GUNKICK,
	GAME_OPT_SHOWGUN,
	GAME_OPT_ALWAYRUN,
	GAME_OPT_INVMOUSE,
	GAME_OPT_HUD_DETAIL,
	GAME_OPT_HUD_STYLE,
	GAME_OPT_CROSSHAIR,
	GAME_OPT_CROSSHAIR_SIZE,
	GAME_OPT_CROSSHAIR_COLOR,
	GAME_OPT_CROSSHAIR_OPACITY,
	GAME_OPT_FAST_LOADING,
	GAME_OPT_AUTOLOAD,
	GAME_OPT_AUTOSAVE,
	GAME_OPT_SAVEICON,
	GAME_OPT_STARTUP_DEMOS,
	GAME_OPT_SHOWFPS,
	GAME_OPT_SHOWSPEED,
	GAME_OPT_CENTERPRINTBG,
	GAME_OPT_LIVE_PREVIEW,
	GAME_OPT_CONFIRMQUIT,
	GAME_OPT_LANGUAGE,
	GAME_OPT_STEAM,
	GAME_OPT_MOD_DOWNLOADS,
	GAME_OPT_MOD_SHARING,
	GAME_OPTIONS_ITEMS
};

#define GAME_OPTIONS_PER_PAGE MAX_MENU_LINES
static int game_options_cursor = 0;
static int first_game_option = 0;

static void M_Menu_GameOptions_f (void)
{
	memset (&menu_preview, 0, sizeof (menu_preview));
	IN_DeactivateForMenu ();
	key_dest = key_menu;
	m_state = m_game;
	m_entersound = true;
}

static void M_GameOptions_AdjustSliders (int dir, qboolean mouse)
{
	if (scrollbar_grab)
		return;

	float f, clamped_mouse = CLAMP (MENU_SLIDER_START, (float)m_mouse_x, MENU_SLIDER_END);

	if (fabsf (clamped_mouse - (float)m_mouse_x) > 12.0f)
		mouse = false;

	if (dir)
		S_LocalSound ("misc/menu3.wav");

	if (mouse)
		slider_grab = true;

	switch (game_options_cursor)
	{
	case GAME_OPT_SCALE: // console and menu scale
		if (scr_relativescale.value)
		{
			f = M_GetSliderPos (1, 3.0f, scr_relativescale.value, false, mouse, clamped_mouse, dir, 0.05, 999);
			Cvar_SetValue ("scr_relativescale", f);
		}
		else
		{
			f = M_GetSliderPos (1, ((vid.width + 31) / 32) / 10.0, scr_conscale.value, false, mouse, clamped_mouse, dir, 0.1, 999);
			Cvar_SetValue ("scr_conscale", f);
			Cvar_SetValue ("scr_menuscale", f);
			Cvar_SetValue ("scr_sbarscale", f);
		}
		break;
	case GAME_OPT_MOUSESPEED: // mouse speed
		f = M_GetSliderPos (1, 11, sensitivity.value, false, mouse, clamped_mouse, dir, 0.05, 999);
		Cvar_SetValue ("sensitivity", f);
		break;
	case GAME_OPT_SBALPHA: // statusbar alpha
		f = M_GetSliderPos (0, 1, 1.0f - scr_sbaralpha.value, true, mouse, clamped_mouse, dir, 0.05, 999);
		Cvar_SetValue ("scr_sbaralpha", 1.0f - f);
		break;
	case GAME_OPT_VIEWBOB: // statusbar alpha
		f = (1.0f - M_GetSliderPos (0, 1, 1.0f - (cl_bob.value * 20.0f), true, mouse, clamped_mouse, dir, 0.05, 999)) / 20.0f;
		Cvar_SetValue ("cl_bob", f);
		break;
	case GAME_OPT_VIEWROLL: // statusbar alpha
		f = (1.0f - M_GetSliderPos (0, 1, 1.0f - (cl_rollangle.value * 0.2f), true, mouse, clamped_mouse, dir, 0.05, 999)) / 0.2f;
		Cvar_SetValue ("cl_rollangle", f);
		break;
	case GAME_OPT_GUNKICK: // gun kick
		Cvar_SetValue ("v_gunkick", ((int)v_gunkick.value + 3 + dir) % 3);
		break;
	case GAME_OPT_SHOWGUN: // gun kick
		Cvar_SetValue ("r_drawviewmodel", ((int)r_drawviewmodel.value + 2 + dir) % 2);
		break;
	case GAME_OPT_ALWAYRUN: // always run
		Cvar_SetValue ("cl_alwaysrun", !(cl_alwaysrun.value || cl_forwardspeed.value > 200));

		// The past vanilla "always run" option set these two CVARs, so reset them too when
		// changing in case the user previously used that option.
		Cvar_SetValue ("cl_forwardspeed", 200);
		Cvar_SetValue ("cl_backspeed", 200);
		break;
	case GAME_OPT_INVMOUSE:
		Cvar_SetValue ("m_pitch", -m_pitch.value);
		break;
	case GAME_OPT_CROSSHAIR:
		if (crosshair.value)
		{
			if ((crosshair_def.value == num_crosshair_defs - 1) && (dir == 1))
			{
				// fold to off
				Cvar_SetValue ("crosshair", 0.0f);
				Cvar_SetValue ("crosshair_def", 0.0f);
			}
			else if ((crosshair_def.value == 0) && (dir == -1))
			{
				// fold to off
				Cvar_SetValue ("crosshair", 0.0f);
			}
			else
			{
				Cvar_SetValue ("crosshair_def", ((int)crosshair_def.value + num_crosshair_defs + dir) % num_crosshair_defs);
			}
		}
		else // off => on
		{
			if (dir == -1)
			{
				// fold to max
				Cvar_SetValue ("crosshair", 1.0f);
				Cvar_SetValue ("crosshair_def", (float)(num_crosshair_defs - 1));
			}
			else if (dir == 1)
			{
				Cvar_SetValue ("crosshair", 1.0f);
				Cvar_SetValue ("crosshair_def", 0.0f);
			}
		}
		break;
	case GAME_OPT_CROSSHAIR_COLOR:
		Cvar_SetValue ("crosshair_color", ((int)crosshair_color.value + (int)countof (crosshair_color_names) + dir) % (int)countof (crosshair_color_names));
		break;
	case GAME_OPT_CROSSHAIR_SIZE:
		f = M_GetSliderPos (6, 64, crosshair_size.value, false, mouse, clamped_mouse, dir, 1, 999);
		Cvar_SetValue ("crosshair_size", f);
		break;
	case GAME_OPT_CROSSHAIR_OPACITY:
		f = M_GetSliderPos (0, 1, crosshair_alpha.value, false, mouse, clamped_mouse, dir, 0.05, 999);
		Cvar_SetValue ("crosshair_alpha", f);
		break;
	case GAME_OPT_HUD_DETAIL: // interface detail
		// cycles through 120 (none), 110 (standard), 100 (full)
		if (scr_viewsize.value <= 100.0f)
			Cvar_SetValue ("viewsize", dir < 0 ? 110.0f : 120.0f);
		else if (scr_viewsize.value <= 110.0f)
			Cvar_SetValue ("viewsize", dir < 0 ? 120.0f : 100.0f);
		else
			Cvar_SetValue ("viewsize", dir < 0 ? 100.0f : 110.0f);
		break;
	case GAME_OPT_HUD_STYLE:
		Cvar_SetValue ("scr_style", ((int)scr_style.value + 3 + dir) % 3);
		break;
	case GAME_OPT_FAST_LOADING: // use fast loading when possible
		Cvar_SetValue ("autofastload", ((int)autofastload.value + 2 + dir) % 2);
		break;
	case GAME_OPT_AUTOLOAD: // load last save on death
		Cvar_SetValue ("autoload", ((int)autoload.value + 2 + dir) % 2);
		break;
	case GAME_OPT_AUTOSAVE: // Loop between presets
	{
		int	  current_autosave_preset_index = 0;
		int	  new_autosave_preset_index = 0;
		float min_delta_time = FLT_MAX;

		if (sv_autosave.value <= 0.0f || sv_autosave_interval.value <= 0.0f)
		{
			new_autosave_preset_index = ((dir == 1) ? 1 : num_autosave_presets - 1);
		}
		else
		{
			// Autosave activated, find the current preset closest to sv_autosave_interval
			// skip "off" setting
			for (int j = 1; j < num_autosave_presets; j++)
			{
				if (fabs (sv_autosave_interval.value - autosave_presets[j].autosave_duration) < min_delta_time)
				{
					min_delta_time = fabs (sv_autosave_interval.value - autosave_presets[j].autosave_duration);
					current_autosave_preset_index = j;
				}
			}
			// Jump to the next or previous according to current_autosave_preset_index and the direction,
			// with looping
			new_autosave_preset_index =
				(dir == 1) ? (current_autosave_preset_index + 1) % num_autosave_presets : (current_autosave_preset_index - 1) % num_autosave_presets;
		}

		// Force new cvar values
		Cvar_SetValue ("sv_autosave", (new_autosave_preset_index > 0) ? 1.0f : 0.0f);
		Cvar_SetValue ("sv_autosave_interval", autosave_presets[new_autosave_preset_index].autosave_duration);
	}
	break;
	case GAME_OPT_SAVEICON: // Show an icon when save is in progress
		Cvar_SetValue ("scr_saveicon", ((int)scr_saveicon.value + 2 + dir) % 2);
		break;
	case GAME_OPT_STARTUP_DEMOS:
		Cvar_SetValue ("cl_startdemos", ((int)cl_startdemos.value + 2 + dir) % 2);
		break;
	case GAME_OPT_SHOWFPS:
		Cvar_SetValue ("scr_showfps", ((int)scr_showfps.value + 2 + dir) % 2);
		break;
	case GAME_OPT_SHOWSPEED:
		Cvar_SetValueQuick (&scr_showspeed, !scr_showspeed.value);
		break;
	case GAME_OPT_LIVE_PREVIEW:
		Cvar_SetValueQuick (&ui_live_preview, !ui_live_preview.value);
		break;
	case GAME_OPT_CENTERPRINTBG:
		Cvar_SetValueQuick (&scr_centerprintbg, ((int)scr_centerprintbg.value + 4 + dir) % 4);
		break;
	case GAME_OPT_LANGUAGE:
		LOC_CycleLanguage (dir);
		break;
	case GAME_OPT_CONFIRMQUIT:
		Cvar_SetValue ("cl_confirmquit", ((int)cl_confirmquit.value + 2 + dir) % 2);
		break;
	case GAME_OPT_STEAM:
		if (Cvar_FindVar (steam_integration.name))
			Cvar_SetValueQuick (&steam_integration, !steam_integration.value);
		break;
	case GAME_OPT_MOD_DOWNLOADS:
		Cvar_SetValueQuick (&cl_allowdownload, !cl_allowdownload.value);
		break;
	case GAME_OPT_MOD_SHARING:
		Cvar_SetValueQuick (&sv_allowdownload, !sv_allowdownload.value);
		break;
	}
	switch (game_options_cursor)
	{
	case GAME_OPT_SCALE:
	case GAME_OPT_SBALPHA:
	case GAME_OPT_HUD_DETAIL:
	case GAME_OPT_HUD_STYLE:
	case GAME_OPT_CROSSHAIR:
	case GAME_OPT_CROSSHAIR_SIZE:
	case GAME_OPT_CROSSHAIR_COLOR:
	case GAME_OPT_CROSSHAIR_OPACITY:
	case GAME_OPT_SHOWGUN:
	case GAME_OPT_SHOWFPS:
	case GAME_OPT_SHOWSPEED:
		M_BeginPreview (game_options_cursor, PREVIEW_WORLD);
		break;
	case GAME_OPT_CENTERPRINTBG:
		M_BeginPreview (game_options_cursor, PREVIEW_CENTERPRINT);
		break;
	default:
		menu_preview.target = menu_preview.hold = 0.0f;
		break;
	}
}

static void M_GameOptions_Key (int k)
{
	if (M_HandleScrollBarKeys (k, &game_options_cursor, &first_game_option, GAME_OPTIONS_ITEMS, GAME_OPTIONS_PER_PAGE))
		return;

	switch (k)
	{
	case K_MOUSE2:
	case K_ESCAPE:
	case K_BBUTTON:
		M_Menu_Options_f ();
		break;

	case K_MOUSE1:
	case K_ENTER:
	case K_KP_ENTER:
	case K_ABUTTON:
		m_entersound = true;
		M_GameOptions_AdjustSliders (1, k == K_MOUSE1);
		return;

	case K_LEFTARROW:
		M_GameOptions_AdjustSliders (-1, false);
		break;

	case K_RIGHTARROW:
		M_GameOptions_AdjustSliders (1, false);
		break;
	}
}
static void M_GameOptions_Draw (cb_context_t *cbx)
{
	float	  l, r;
	qpic_t	 *p;
	const int top = MENU_TOP;

	M_DrawTransPic (cbx, 16, 4, Draw_CachePic ("gfx/qplaque.lmp"));
	p = Draw_CachePic ("gfx/p_option.lmp");
	M_DrawPic (cbx, (320 - p->width) / 2, 4, p);

	// Draw the items in the order of the enum defined above:

	for (int i = 0; i < GAME_OPTIONS_PER_PAGE && i < (int)GAME_OPTIONS_ITEMS; i++)
	{
		const int y = top + i * CHARACTER_SIZE;
		M_PreviewRow (cbx, i + first_game_option, y);
		switch (i + first_game_option)
		{
		case GAME_OPT_SCALE:
			M_Print (cbx, MENU_LABEL_X, y, "Interface Scale");
			l = scr_relativescale.value ? 2.0f : ((vid.width / 320.0) - 1);
			r = l > 0 ? ((scr_relativescale.value ? scr_relativescale.value : scr_conscale.value) - 1) / l : 0;
			M_DrawSlider (cbx, MENU_SLIDER_X, y, r, va ("%.2f", r));
			break;

		case GAME_OPT_SBALPHA:
			M_Print (cbx, MENU_LABEL_X, y, "HUD Opacity");
			r = scr_sbaralpha.value; // scr_sbaralpha range is 1.0 to 0.0
			M_DrawSlider (cbx, MENU_SLIDER_X, y, r, va ("%.2f", r));
			break;

		case GAME_OPT_MOUSESPEED:
			M_Print (cbx, MENU_LABEL_X, y, "Mouse Speed");
			r = (sensitivity.value - 1) / 10;
			M_DrawSlider (cbx, MENU_SLIDER_X, y, r, va ("%.2f", r));
			break;

		case GAME_OPT_VIEWBOB:
			M_Print (cbx, MENU_LABEL_X, y, "View Bob");
			r = cl_bob.value * 20.0f;
			M_DrawSlider (cbx, MENU_SLIDER_X, y, r, va ("%.2f", r));
			break;

		case GAME_OPT_VIEWROLL:
			M_Print (cbx, MENU_LABEL_X, y, "View Roll");
			r = cl_rollangle.value * 0.2f;
			M_DrawSlider (cbx, MENU_SLIDER_X, y, r, va ("%.2f", r));
			break;

		case GAME_OPT_GUNKICK:
			M_Print (cbx, MENU_LABEL_X, y, "Gun Kick");
			M_Print (cbx, MENU_VALUE_X, y, (v_gunkick.value == 2) ? "smooth" : (v_gunkick.value == 1) ? "classic" : "off");
			break;

		case GAME_OPT_SHOWGUN:
			M_Print (cbx, MENU_LABEL_X, y, "Show Gun");
			M_DrawCheckbox (cbx, MENU_VALUE_X, y, r_drawviewmodel.value);
			break;

		case GAME_OPT_ALWAYRUN:
			M_Print (cbx, MENU_LABEL_X, y, "Always Run");
			M_DrawCheckbox (cbx, MENU_VALUE_X, y, cl_alwaysrun.value || cl_forwardspeed.value > 200.0);
			break;

		case GAME_OPT_INVMOUSE:
			M_Print (cbx, MENU_LABEL_X, y, "Invert Mouse");
			M_DrawCheckbox (cbx, MENU_VALUE_X, y, m_pitch.value < 0);
			break;

		case GAME_OPT_HUD_DETAIL:
			M_Print (cbx, MENU_LABEL_X, y, "HUD Detail");
			if (scr_viewsize.value >= 120.0f)
				M_Print (cbx, MENU_VALUE_X, y, "None");
			else if (scr_viewsize.value >= 110.0f)
				M_Print (cbx, MENU_VALUE_X, y, "Minimal");
			else
				M_Print (cbx, MENU_VALUE_X, y, "Full");
			break;

		case GAME_OPT_HUD_STYLE:
			M_Print (cbx, MENU_LABEL_X, y, "HUD Style");
			if (scr_style.value < 1.0f)
				M_Print (cbx, MENU_VALUE_X, y, "Mod");
			else if (scr_style.value < 2.0f)
				M_Print (cbx, MENU_VALUE_X, y, "Classic");
			else
				M_Print (cbx, MENU_VALUE_X, y, "Modern");
			break;

		case GAME_OPT_CROSSHAIR:
			M_Print (cbx, MENU_LABEL_X, y, "Crosshair");
			if (!crosshair.value)
			{
				M_Print (cbx, MENU_VALUE_X, y, "off");
			}
			else
			{
				M_DrawCrosshair (cbx, MENU_VALUE_X + CHARACTER_SIZE * 0.5f, y + CHARACTER_SIZE * 0.5f, CHARACTER_SIZE);
			}
			break;

		case GAME_OPT_CROSSHAIR_SIZE:
			M_Print (cbx, MENU_LABEL_X, y, "Crosshair Size");
			r = (crosshair_size.value - 6.0f) / 58.0f;
			M_DrawSlider (cbx, MENU_SLIDER_X, y, r, va ("%.0f", crosshair_size.value));
			break;

		case GAME_OPT_CROSSHAIR_COLOR:
			M_Print (cbx, MENU_LABEL_X, y, "Crosshair Color");
			M_Print (cbx, MENU_VALUE_X, y, M_GetCrosshairColorName (crosshair_color.value));
			break;

		case GAME_OPT_CROSSHAIR_OPACITY:
			M_Print (cbx, MENU_LABEL_X, y, "Crosshair Opacity");
			M_DrawSlider (cbx, MENU_SLIDER_X, y, crosshair_alpha.value, va ("%.2f", crosshair_alpha.value));
			break;

		case GAME_OPT_FAST_LOADING:
			M_Print (cbx, MENU_LABEL_X, y, "Fast loading");
			M_DrawCheckbox (cbx, MENU_VALUE_X, y, autofastload.value);
			break;

		case GAME_OPT_AUTOLOAD:
			M_Print (cbx, MENU_LABEL_X, y, "Load last save");
			M_DrawCheckbox (cbx, MENU_VALUE_X, y, autoload.value);
			break;

		case GAME_OPT_AUTOSAVE:
		{
			// Atosave :
			M_Print (cbx, MENU_LABEL_X, y, "Autosave");

			// Display the effective value set in sv_autosave_interval,
			// overriding the preset value, even if the next applied setting using the menu will use the autosave_presets again.
			if (sv_autosave.value <= 0.0f || sv_autosave_interval.value <= 0.0f)
			{
				M_Print (cbx, MENU_VALUE_X, y, "Off");
			}
			else
			{
				if (sv_autosave_interval.value < 60.0f)
				{
					M_Print (cbx, MENU_VALUE_X, y, va ("Every %i s", (int)sv_autosave_interval.value));
				}
				else
				{
					int nb_minutes = (int)(sv_autosave_interval.value / 60.0f);
					int nb_seconds = (int)(sv_autosave_interval.value - nb_minutes * 60.0f);

					if (nb_seconds > 0)
					{
						M_Print (cbx, MENU_VALUE_X, y, va ("Every %i mn %i s", nb_minutes, nb_seconds));
					}
					else
					{
						M_Print (cbx, MENU_VALUE_X, y, va ("Every %i mn", nb_minutes));
					}
				}
			}
		}
		break;

		case GAME_OPT_SAVEICON:
			M_Print (cbx, MENU_LABEL_X, y, "Saving indicator");
			M_DrawCheckbox (cbx, MENU_VALUE_X, y, scr_saveicon.value);
			break;

		case GAME_OPT_STARTUP_DEMOS:
			M_Print (cbx, MENU_LABEL_X, y, "Startup Demos");
			M_DrawCheckbox (cbx, MENU_VALUE_X, y, cl_startdemos.value);
			break;

		case GAME_OPT_SHOWFPS:
			M_Print (cbx, MENU_LABEL_X, y, "Show FPS");
			M_DrawCheckbox (cbx, MENU_VALUE_X, y, scr_showfps.value);
			break;

		case GAME_OPT_SHOWSPEED:
			M_Print (cbx, MENU_LABEL_X, y, "Show Speed");
			M_DrawCheckbox (cbx, MENU_VALUE_X, y, scr_showspeed.value);
			break;
		case GAME_OPT_LIVE_PREVIEW:
			M_Print (cbx, MENU_LABEL_X, y, "Live Preview");
			M_DrawCheckbox (cbx, MENU_VALUE_X, y, ui_live_preview.value);
			break;
		case GAME_OPT_CENTERPRINTBG:
		{
			static const char *names[] = {"Off", "Text box", "Menu box", "Menu strip"};
			M_Print (cbx, MENU_LABEL_X, y, "Message Background");
			M_Print (cbx, MENU_VALUE_X, y, names[(int)CLAMP (0, scr_centerprintbg.value, 3)]);
			break;
		}
		case GAME_OPT_LANGUAGE:
			M_Print (cbx, MENU_LABEL_X, y, "Language");
			M_Print (cbx, MENU_VALUE_X, y, language.string);
			break;
		case GAME_OPT_CONFIRMQUIT:
			M_Print (cbx, MENU_LABEL_X, y, "Quit Prompt");
			M_DrawCheckbox (cbx, MENU_VALUE_X, y, cl_confirmquit.value);
			break;
		case GAME_OPT_STEAM:
			M_Print (cbx, MENU_LABEL_X, y, "Steam Integration");
			M_DrawCheckbox (cbx, MENU_VALUE_X, y, steam_integration.value);
			break;
		case GAME_OPT_MOD_DOWNLOADS:
			M_Print (cbx, MENU_LABEL_X, y, "Get Server Mods");
			M_DrawCheckbox (cbx, MENU_VALUE_X, y, cl_allowdownload.value);
			break;
		case GAME_OPT_MOD_SHARING:
			M_Print (cbx, MENU_LABEL_X, y, "Share Hosted Mod");
			M_DrawCheckbox (cbx, MENU_VALUE_X, y, sv_allowdownload.value);
			break;
		}
	}

	Draw_SetOpacity (1.0f - M_MenuPreviewFraction ());
	if (GAME_OPTIONS_ITEMS > GAME_OPTIONS_PER_PAGE)
		M_DrawScrollbar (
			cbx, MENU_SCROLLBAR_X, MENU_TOP + CHARACTER_SIZE, (float)(first_game_option) / (GAME_OPTIONS_ITEMS - GAME_OPTIONS_PER_PAGE),
			GAME_OPTIONS_PER_PAGE - 2);

	// cursor
	M_Mouse_UpdateListCursor (&game_options_cursor, MENU_CURSOR_X, 320, top, CHARACTER_SIZE, GAME_OPTIONS_PER_PAGE, first_game_option);
	Draw_SetOpacity (1.0f);
	Draw_Character (cbx, MENU_CURSOR_X, top + (game_options_cursor - first_game_option) * CHARACTER_SIZE, 12 + ((int)(realtime * 4) & 1));
}

//=============================================================================
/* GRAPHICS OPTIONS MENU */

typedef enum
{
	GRAPHICS_CATEGORY_DISPLAY,
	GRAPHICS_CATEGORY_LIGHTING,
	GRAPHICS_CATEGORY_EFFECTS,
	GRAPHICS_CATEGORY_PARTICLES,
	GRAPHICS_CATEGORY_ADVANCED,
	GRAPHICS_CATEGORY_COUNT
} graphics_category_t;

typedef enum
{
	GFX_GAMMA, GFX_CONTRAST, GFX_FOV, GFX_PALETTE, GFX_FILTER, GFX_UI_FILTER,
	GFX_MAX_FPS, GFX_AA_SAMPLES, GFX_AA_MODE, GFX_ANISOTROPY, GFX_VIDEO, GFX_LIVE_PREVIEW,
	GFX_DYNAMIC_LIGHTS, GFX_LIGHT_MODE, GFX_SHADOWS, GFX_AO, GFX_AO_RADIUS, GFX_AO_STRENGTH,
	GFX_AO_VR, GFX_LIGHTSTYLES, GFX_FULLBRIGHTS, GFX_DITHER,
	GFX_WATER_FX, GFX_TRANSPARENCY, GFX_PARTICLES, GFX_SOFT_PARTICLES, GFX_MODELS,
	GFX_MODEL_ANIMATION, GFX_MODEL_MOVE, GFX_MODEL_TURN, GFX_PARTICLE_DETAILS,
	GFX_FTE_PARTICLES, GFX_SOFT_DISTANCE, GFX_PARTICLE_DENSITY, GFX_RAIN, GFX_RAIN_QUANTITY,
	GFX_SPARKS, GFX_BEAMS, GFX_PARTICLE_SCRIPT,
	GFX_FAST_SKY, GFX_SKY_ALPHA, GFX_SKY_FOG, GFX_SKY_WIND, GFX_WATER_ALPHA,
	GFX_LAVA_ALPHA, GFX_SLIME_ALPHA, GFX_TELE_ALPHA, GFX_AUTO_LOD, GFX_LOD_BIAS,
	GFX_FAR_CLIP, GFX_ZFIX
} graphics_option_t;

#define GFX_COUNT_DISPLAY 12
#define GFX_COUNT_LIGHTING 10
#define GFX_COUNT_EFFECTS 9
#define GFX_COUNT_PARTICLES 8
#define GFX_COUNT_ADVANCED 12

static const graphics_option_t graphics_options[GRAPHICS_CATEGORY_COUNT][GRAPHICS_MENU_ROWS] = {
	{GFX_GAMMA, GFX_CONTRAST, GFX_FOV, GFX_PALETTE, GFX_FILTER, GFX_UI_FILTER, GFX_MAX_FPS, GFX_AA_SAMPLES, GFX_AA_MODE, GFX_ANISOTROPY, GFX_VIDEO, GFX_LIVE_PREVIEW},
	{GFX_DYNAMIC_LIGHTS, GFX_LIGHT_MODE, GFX_SHADOWS, GFX_AO, GFX_AO_RADIUS, GFX_AO_STRENGTH, GFX_AO_VR, GFX_LIGHTSTYLES, GFX_FULLBRIGHTS, GFX_DITHER},
	{GFX_WATER_FX, GFX_TRANSPARENCY, GFX_PARTICLES, GFX_SOFT_PARTICLES, GFX_MODELS, GFX_MODEL_ANIMATION, GFX_MODEL_MOVE, GFX_MODEL_TURN, GFX_PARTICLE_DETAILS},
	{GFX_FTE_PARTICLES, GFX_SOFT_DISTANCE, GFX_PARTICLE_DENSITY, GFX_RAIN, GFX_RAIN_QUANTITY, GFX_SPARKS, GFX_BEAMS, GFX_PARTICLE_SCRIPT},
	{GFX_FAST_SKY, GFX_SKY_ALPHA, GFX_SKY_FOG, GFX_SKY_WIND, GFX_WATER_ALPHA, GFX_LAVA_ALPHA, GFX_SLIME_ALPHA, GFX_TELE_ALPHA, GFX_AUTO_LOD, GFX_LOD_BIAS, GFX_FAR_CLIP, GFX_ZFIX},
};
static const int graphics_option_counts[GRAPHICS_CATEGORY_COUNT] = {
	GFX_COUNT_DISPLAY, GFX_COUNT_LIGHTING, GFX_COUNT_EFFECTS, GFX_COUNT_PARTICLES, GFX_COUNT_ADVANCED
};
static int graphics_category = GRAPHICS_CATEGORY_DISPLAY;
static int graphics_cursor[GRAPHICS_CATEGORY_COUNT];
static int graphics_first[GRAPHICS_CATEGORY_COUNT];
static int graphics_category_hover = -1;

#define GRAPHICS_PARTICLE_PRESETS_MAX 32
static char graphics_particle_presets[GRAPHICS_PARTICLE_PRESETS_MAX][MAX_QPATH];
static int graphics_particle_preset_count;

extern cvar_t r_lerplightstyles, gl_fullbrights, gl_farclip, gl_zfix;
extern cvar_t r_lerpmodels, r_lerpmove, r_lerpturn, r_lodbias, gl_lodbias;
extern VkSampleCountFlags VID_GraphicsAASampleMask (void);
extern const char *R_ClusteredLightingStatus (void);

static void M_GraphicsRefreshParticlePresets (void);

static graphics_option_t M_GraphicsOption (void)
{
	return graphics_options[graphics_category][graphics_cursor[graphics_category]];
}

static qboolean M_GraphicsOptionIsSlider (graphics_option_t option)
{
	switch (option)
	{
	case GFX_FOV:
		return !vulkan_globals.stereo_active;
	case GFX_GAMMA: case GFX_CONTRAST: case GFX_MAX_FPS:
	case GFX_AO_RADIUS: case GFX_AO_STRENGTH: case GFX_DITHER: case GFX_SOFT_DISTANCE:
	case GFX_PARTICLE_DENSITY: case GFX_RAIN_QUANTITY: case GFX_SKY_ALPHA: case GFX_SKY_FOG:
	case GFX_SKY_WIND: case GFX_WATER_ALPHA: case GFX_LAVA_ALPHA: case GFX_SLIME_ALPHA:
	case GFX_TELE_ALPHA: case GFX_LOD_BIAS: case GFX_FAR_CLIP:
		return true;
	default:
		return false;
	}
}

static void M_GraphicsSetCategory (graphics_category_t category)
{
	if (graphics_category == category)
		return;
	graphics_category = category;
	if (category == GRAPHICS_CATEGORY_PARTICLES)
		M_GraphicsRefreshParticlePresets ();
	M_MenuChanged ();
	memset (&menu_preview, 0, sizeof (menu_preview));
	graphics_category_hover = -1;
	slider_grab = false;
	scrollbar_grab = false;
}

static void M_Menu_GraphicsOptions_f (void)
{
	M_MenuChanged ();
	graphics_category_hover = -1;
	slider_grab = false;
	scrollbar_grab = false;
	IN_DeactivateForMenu ();
	key_dest = key_menu;
	m_state = m_graphics;
	m_entersound = true;
	M_GraphicsSetCategory (GRAPHICS_CATEGORY_DISPLAY);
}

static int M_GraphicsSampleCount (VkSampleCountFlags samples)
{
	if (samples & VK_SAMPLE_COUNT_16_BIT) return 16;
	if (samples & VK_SAMPLE_COUNT_8_BIT) return 8;
	if (samples & VK_SAMPLE_COUNT_4_BIT) return 4;
	if (samples & VK_SAMPLE_COUNT_2_BIT) return 2;
	return 1;
}

static qboolean M_GraphicsChooseAASamples (int dir)
{
	const int value = GraphicsMenu_NextAASample ((int)vid_fsaa.value, dir, (unsigned)VID_GraphicsAASampleMask ());

	if ((int)vid_fsaa.value == value)
		return false;
	Cvar_SetValueQuick (&vid_fsaa, (float)value);
	return true;
}

static qboolean M_GraphicsChooseAnisotropy (int dir)
{
	static const float values[] = {0, 1, 2, 4, 8, 16};
	const float maximum = vulkan_globals.device_properties.limits.maxSamplerAnisotropy;
	int index = 0;

	if (!vulkan_globals.device_features.samplerAnisotropy || maximum <= 1.0f)
		return false;
	for (int i = 1; i < (int)countof (values); ++i)
		if (vid_anisotropic.value >= values[i]) index = i;
	for (int i = 0; i < (int)countof (values); ++i)
	{
		index = (index + (int)countof (values) + dir) % (int)countof (values);
		if (values[index] <= 1.0f || values[index] <= maximum)
		{
			if (vid_anisotropic.value == values[index]) return false;
			Cvar_SetValueQuick (&vid_anisotropic, values[index]);
			return true;
		}
	}
	return false;
}

static int M_GraphicsDitherIndex (void)
{
	static const float values[] = {0, .5f, 1, 2};
	int result = 0;
	for (int i = 1; i < (int)countof (values); ++i)
		if (r_surface_dither.value >= (values[i - 1] + values[i]) * .5f) result = i;
	return result;
}

static qboolean M_GraphicsParticlePresetNameIsSafe (const char *name)
{
	if (!name[0] || strlen (name) >= MAX_QPATH || strstr (name, ".."))
		return false;
	for (const char *p = name; *p; ++p)
		if ((unsigned char)*p <= ' ' || *p == '/' || *p == '\\')
			return false;
	return true;
}

static void M_GraphicsAddParticlePreset (const char *name)
{
	int insert;

	if (!M_GraphicsParticlePresetNameIsSafe (name))
		return;
	for (insert = 0; insert < graphics_particle_preset_count; ++insert)
	{
		const int order = q_strcasecmp (name, graphics_particle_presets[insert]);
		if (!order)
			return;
		if (order < 0)
			break;
	}
	if (graphics_particle_preset_count == GRAPHICS_PARTICLE_PRESETS_MAX)
		return;
	for (int i = graphics_particle_preset_count; i > insert; --i)
		q_strlcpy (graphics_particle_presets[i], graphics_particle_presets[i - 1],
			sizeof (graphics_particle_presets[i]));
	q_strlcpy (graphics_particle_presets[insert], name,
		sizeof (graphics_particle_presets[insert]));
	++graphics_particle_preset_count;
}

static void M_GraphicsAddParticleConfigPath (const char *path)
{
	static const char prefix[] = "particles/";
	const size_t prefix_length = sizeof (prefix) - 1;
	const size_t length = strlen (path);
	char name[MAX_QPATH];

	if (length <= prefix_length + 4 || strncmp (path, prefix, prefix_length) ||
		q_strcasecmp (path + length - 4, ".cfg") ||
		length - prefix_length - 4 >= sizeof (name))
		return;
	memcpy (name, path + prefix_length, length - prefix_length - 4);
	name[length - prefix_length - 4] = '\0';
	M_GraphicsAddParticlePreset (name);
}

static void M_GraphicsRefreshParticlePresets (void)
{
	searchpath_t *search;

	graphics_particle_preset_count = 0;
	M_GraphicsAddParticlePreset ("classic");
	if (COM_FileExists ("particles/scriptdefs.cfg", NULL) ||
		COM_FileExists ("scriptdefs.cfg", NULL))
		M_GraphicsAddParticlePreset ("scriptdefs");
	if (COM_FileExists ("effectinfo.txt", NULL))
		M_GraphicsAddParticlePreset ("effectinfo");
	for (search = com_searchpaths; search; search = search->next)
	{
		if (search->pack)
		{
			for (int i = 0; i < search->pack->numfiles; ++i)
				M_GraphicsAddParticleConfigPath (search->pack->files[i].name);
		}
		else if (search->filename[0])
		{
			char directory[MAX_OSPATH];
			findfile_t *find;
			const int directory_length = q_snprintf (directory, sizeof (directory),
				"%s/particles", search->filename);
			if (directory_length < 0 || (size_t)directory_length >= sizeof (directory))
				continue;
			find = Sys_FindFirst (directory, "cfg");
			while (find)
			{
				if (!(find->attribs & FA_DIRECTORY))
				{
					char path[MAX_QPATH];
					const int path_length = q_snprintf (path, sizeof (path),
						"particles/%s", find->name);
					if (path_length >= 0 && (size_t)path_length < sizeof (path))
						M_GraphicsAddParticleConfigPath (path);
				}
				find = Sys_FindNext (find);
			}
		}
	}
}

static qboolean M_GraphicsChooseParticlePreset (int dir)
{
	const char *current = Cvar_VariableString ("r_particledesc");
	int index = -1;

	M_GraphicsRefreshParticlePresets ();
	for (int i = 0; i < graphics_particle_preset_count; ++i)
		if (!strcmp (current, graphics_particle_presets[i]))
		{
			index = i;
			break;
		}
	if (!graphics_particle_preset_count)
		return false;
	index = (index + graphics_particle_preset_count + dir) % graphics_particle_preset_count;
	Cvar_Set ("r_particledesc", graphics_particle_presets[index]);
	return true;
}

static int M_GraphicsSliderStart (void)
{
	return GraphicsMenu_Layout ().slider_x + 4;
}

static int M_GraphicsSliderEnd (void)
{
	const graphics_menu_layout_t layout = GraphicsMenu_Layout ();

	return M_GraphicsSliderStart () + (layout.slider_size - 1) * CHARACTER_SIZE;
}

static float M_GraphicsSliderMousePos (float mouse)
{
	return MENU_SLIDER_START + (mouse - M_GraphicsSliderStart ()) * MENU_SLIDER_EXTENT /
		(M_GraphicsSliderEnd () - M_GraphicsSliderStart ());
}

static qboolean M_GraphicsSetSlider (const char *name, float low, float high,
	float step, qboolean backward, qboolean mouse, float clamped_mouse, int dir)
{
	const float old = Cvar_VariableValue (name);
	/* The native slider rounds nonnegative coordinates. Offset signed ranges
	 * so texture LOD can reach negative steps without changing other menus. */
	const float offset = q_min (0.0f, low);
	const float value = M_GetSliderPos (low - offset, high - offset, old - offset,
		backward, mouse, M_GraphicsSliderMousePos (clamped_mouse), dir, step, 999) + offset;
	if (value == old) return false;
	Cvar_SetValue (name, value);
	return true;
}

static qboolean M_GraphicsAdjustMaxFPS (int dir, qboolean mouse, float clamped_mouse)
{
	const float current = host_maxfps.value <= 0.0f ? MAX_FPS_MENU_VALUE + FPS_MENU_VALUE_STEP :
		CLAMP (MIN_FPS_MENU_VALUE, host_maxfps.value, MAX_FPS_MENU_VALUE);
	const float selected = roundf (M_GetSliderPos (MIN_FPS_MENU_VALUE, MAX_FPS_MENU_VALUE + FPS_MENU_VALUE_STEP,
		current, false, mouse, M_GraphicsSliderMousePos (clamped_mouse), dir,
		FPS_MENU_VALUE_STEP, 2.0f * MAX_FPS_MENU_VALUE));
	const float value = selected >= MAX_FPS_MENU_VALUE + FPS_MENU_VALUE_STEP ? 0.0f : selected;

	if (value == host_maxfps.value)
		return false;
	Cvar_SetValueQuick (&host_maxfps, value);
	return true;
}

static qboolean M_GraphicsAdjust (int dir, qboolean mouse)
{
	const graphics_option_t option = M_GraphicsOption ();
	const float clamped_mouse = CLAMP (M_GraphicsSliderStart (), (float)m_mouse_x, M_GraphicsSliderEnd ());
	const qboolean near_slider = fabsf (clamped_mouse - (float)m_mouse_x) <= 12.0f;
	qboolean changed = false;

	if (mouse && M_GraphicsOptionIsSlider (option) && near_slider)
		slider_grab = true;
	else if (mouse)
		mouse = false;

	switch (option)
	{
	case GFX_GAMMA: changed = M_GraphicsSetSlider ("gamma", .5f, 1, .05f, true, mouse, clamped_mouse, dir); break;
	case GFX_CONTRAST: changed = M_GraphicsSetSlider ("contrast", 1, 2, .05f, false, mouse, clamped_mouse, dir); break;
	case GFX_FOV:
		if (!vulkan_globals.stereo_active)
			changed = M_GraphicsSetSlider ("fov", 80, 130, 5, false, mouse, clamped_mouse, dir);
		break;
	case GFX_PALETTE: Cvar_SetValueQuick (&vid_palettize, !vid_palettize.value); changed = true; break;
	case GFX_FILTER: Cvar_SetValueQuick (&vid_filter, !vid_filter.value); changed = true; break;
	case GFX_UI_FILTER: Cvar_SetValueQuick (&scr_guifilter, ((int)scr_guifilter.value + 3 + dir) % 3); changed = true; break;
	case GFX_MAX_FPS: changed = M_GraphicsAdjustMaxFPS (dir, mouse, clamped_mouse); break;
	case GFX_AA_SAMPLES: changed = M_GraphicsChooseAASamples (dir); break;
	case GFX_AA_MODE:
		if (vulkan_globals.device_features.sampleRateShading && vid_fsaa.value >= 2) { Cvar_SetValueQuick (&vid_fsaamode, !vid_fsaamode.value); changed = true; }
		break;
	case GFX_ANISOTROPY: changed = M_GraphicsChooseAnisotropy (dir); break;
	case GFX_VIDEO: M_Menu_Video_f (); return false;
	case GFX_LIVE_PREVIEW: Cvar_SetValueQuick (&ui_live_preview, !ui_live_preview.value); return false;
	case GFX_DYNAMIC_LIGHTS: Cvar_SetValueQuick (&r_dynamic, !r_dynamic.value); changed = true; break;
	case GFX_LIGHT_MODE: Cvar_SetValueQuick (&r_clustered_lights, !r_clustered_lights.value); changed = true; break;
	case GFX_SHADOWS:
		if (vulkan_globals.ray_query) { Cvar_SetValueQuick (&r_rtshadows, ((int)r_rtshadows.value + 4 + dir) % 4); changed = true; }
		else if (r_rtshadows.value != 0) { Cvar_SetValueQuick (&r_rtshadows, 0); changed = true; }
		break;
	case GFX_AO:
		if (R_SSAOSupported ()) { Cvar_SetValueQuick (&r_ssao, ((int)CLAMP (0, r_ssao.value, 3) + 4 + dir) % 4); changed = true; }
		break;
	case GFX_AO_RADIUS: if (R_SSAOSupported ()) changed = M_GraphicsSetSlider ("r_ssao_radius", 1, 128, 1, false, mouse, clamped_mouse, dir); break;
	case GFX_AO_STRENGTH: if (R_SSAOSupported ()) changed = M_GraphicsSetSlider ("r_ssao_strength", 0, 1, .05f, false, mouse, clamped_mouse, dir); break;
	case GFX_AO_VR: if (vulkan_globals.stereo_active && R_SSAOSupported ()) { Cvar_SetValue ("r_ssao_vr_half", !Cvar_VariableValue ("r_ssao_vr_half")); changed = true; } break;
	case GFX_LIGHTSTYLES: Cvar_SetValueQuick (&r_lerplightstyles, ((int)r_lerplightstyles.value + 3 + dir) % 3); changed = true; break;
	case GFX_FULLBRIGHTS: Cvar_SetValueQuick (&gl_fullbrights, !gl_fullbrights.value); changed = true; break;
	case GFX_DITHER:
	{
		static const float values[] = {0, .5f, 1, 2}; int index = M_GraphicsDitherIndex ();
		if (mouse) index = CLAMP (0, (int)roundf ((clamped_mouse - M_GraphicsSliderStart ()) * 3 /
			(M_GraphicsSliderEnd () - M_GraphicsSliderStart ())), 3);
		else index = (index + 4 + dir) % 4;
		if (r_surface_dither.value != values[index]) { Cvar_SetValueQuick (&r_surface_dither, values[index]); changed = true; }
		break;
	}
	case GFX_WATER_FX: Cvar_SetValueQuick (&r_waterwarp, ((int)r_waterwarp.value + 3 + dir) % 3); changed = true; break;
	case GFX_TRANSPARENCY: Cvar_SetValueQuick (&r_oit, ((int)CLAMP (0, r_oit.value, 2) + 3 + dir) % 3); changed = true; break;
	case GFX_PARTICLES: Cvar_SetValueQuick (&r_particles, ((int)r_particles.value + 3 + dir) % 3); changed = true; break;
	case GFX_SOFT_PARTICLES: Cvar_SetValueQuick (&r_softparticles, !r_softparticles.value); changed = true; break;
	case GFX_MODELS: Cvar_SetValueQuick (&r_enhancedmodels, !r_enhancedmodels.value); changed = true; break;
	case GFX_MODEL_ANIMATION: Cvar_SetValueQuick (&r_lerpmodels, ((int)r_lerpmodels.value + 3 + dir) % 3); changed = true; break;
	case GFX_MODEL_MOVE: Cvar_SetValueQuick (&r_lerpmove, !r_lerpmove.value); changed = true; break;
	case GFX_MODEL_TURN: Cvar_SetValueQuick (&r_lerpturn, !r_lerpturn.value); changed = true; break;
	case GFX_PARTICLE_DETAILS: M_GraphicsSetCategory (GRAPHICS_CATEGORY_PARTICLES); return false;
	case GFX_FTE_PARTICLES: Cvar_SetValue ("r_fteparticles", !Cvar_VariableValue ("r_fteparticles")); changed = true; break;
	case GFX_SOFT_DISTANCE: changed = M_GraphicsSetSlider ("r_softparticledistance", .5f, 16, .5f, false, mouse, clamped_mouse, dir); break;
	case GFX_PARTICLE_DENSITY: changed = M_GraphicsSetSlider ("r_part_density", 0, 2, .1f, false, mouse, clamped_mouse, dir); break;
	case GFX_RAIN: Cvar_SetValue ("r_part_rain", !Cvar_VariableValue ("r_part_rain")); changed = true; break;
	case GFX_RAIN_QUANTITY: changed = M_GraphicsSetSlider ("r_part_rain_quantity", 0, 2, .1f, false, mouse, clamped_mouse, dir); break;
	case GFX_SPARKS: Cvar_SetValue ("r_part_sparks", !Cvar_VariableValue ("r_part_sparks")); changed = true; break;
	case GFX_BEAMS: Cvar_SetValue ("r_part_beams", !Cvar_VariableValue ("r_part_beams")); changed = true; break;
	case GFX_PARTICLE_SCRIPT: changed = M_GraphicsChooseParticlePreset (dir); break;
	case GFX_FAST_SKY: Cvar_SetValue ("r_fastsky", !Cvar_VariableValue ("r_fastsky")); changed = true; break;
	case GFX_SKY_ALPHA: changed = M_GraphicsSetSlider ("r_skyalpha", 0, 1, .05f, false, mouse, clamped_mouse, dir); break;
	case GFX_SKY_FOG: changed = M_GraphicsSetSlider ("r_skyfog", 0, 1, .05f, false, mouse, clamped_mouse, dir); break;
	case GFX_SKY_WIND: changed = M_GraphicsSetSlider ("r_skywind", 0, 2, .1f, false, mouse, clamped_mouse, dir); break;
	case GFX_WATER_ALPHA: changed = M_GraphicsSetSlider ("r_wateralpha", 0, 1, .05f, false, mouse, clamped_mouse, dir); break;
	case GFX_LAVA_ALPHA: changed = M_GraphicsSetSlider ("r_lavaalpha", 0, 1, .05f, false, mouse, clamped_mouse, dir); break;
	case GFX_SLIME_ALPHA: changed = M_GraphicsSetSlider ("r_slimealpha", 0, 1, .05f, false, mouse, clamped_mouse, dir); break;
	case GFX_TELE_ALPHA: changed = M_GraphicsSetSlider ("r_telealpha", 0, 1, .05f, false, mouse, clamped_mouse, dir); break;
	case GFX_AUTO_LOD: Cvar_SetValueQuick (&r_lodbias, !r_lodbias.value); changed = true; break;
	case GFX_LOD_BIAS: changed = M_GraphicsSetSlider ("gl_lodbias", -2, 2, .25f, false, mouse, clamped_mouse, dir); break;
	case GFX_FAR_CLIP: changed = M_GraphicsSetSlider ("gl_farclip", 1024, 32768, 1024, false, mouse, clamped_mouse, dir); break;
	case GFX_ZFIX: Cvar_SetValueQuick (&gl_zfix, !gl_zfix.value); changed = true; break;
	}
	if (changed) M_LivePreview_Kick ();
	return changed;
}

static void M_LivePreview_Kick (void)
{
	M_BeginPreview (graphics_cursor[graphics_category], M_GraphicsOption () == GFX_WATER_FX ? PREVIEW_UNDERWATER : PREVIEW_WORLD);
}

// Ironwail timing, with frame hitches capped so renderer restarts do not skip the fade.
static void M_UpdatePreview (void)
{
	float dt = q_min (host_rawframetime, 1.0 / 30.0);
	int	  row = m_state == m_game ? game_options_cursor : graphics_cursor[graphics_category];
	if (!ui_live_preview.value || key_dest != key_menu || m_state != menu_preview.menu || cls.state != ca_connected || cls.signon != SIGNONS)
	{
		memset (&menu_preview, 0, sizeof (menu_preview));
		return;
	}
	if (row != menu_preview.row)
		menu_preview.target = menu_preview.hold = 0.0f;
	if (menu_preview.fraction < menu_preview.target)
		menu_preview.fraction = q_min (menu_preview.target, menu_preview.fraction + dt / 0.125f);
	else if (menu_preview.fraction > menu_preview.target)
		menu_preview.fraction = q_max (menu_preview.target, menu_preview.fraction - dt / 0.125f);
	else if (menu_preview.hold > 0.0f && !slider_grab)
	{
		menu_preview.hold -= dt;
		if (menu_preview.hold <= 0.0f)
			menu_preview.target = 0.0f;
	}
}

static void M_GraphicsHelp (graphics_option_t option, char *text, size_t text_size)
{
	const char *cluster_reason;
	const char *reason;
	const float requested = vid_anisotropic.value;
	const float actual = R_AnisotropyLevel ();

	switch (option)
	{
	case GFX_FOV:
		q_strlcpy (text, vulkan_globals.stereo_active ?
			"Desktop-only preference; OpenXR owns headset FOV" : "Desktop field of view", text_size);
		break;
	case GFX_VIDEO:
		q_strlcpy (text, vulkan_globals.stereo_active ?
			"OpenXR resolution is runtime-controlled" : "Video owns display and resolution", text_size);
		break;
	case GFX_AA_SAMPLES:
		q_snprintf (text, text_size, "Requested %dx; active %dx",
			(int)vid_fsaa.value, M_GraphicsSampleCount (vulkan_globals.sample_count));
		break;
	case GFX_AA_MODE:
		q_strlcpy (text, vulkan_globals.supersampling ?
			"Active: samples shade individually" : (vid_fsaamode.value ?
			"Requested supersampling; active multisample" : "Active: multisample"), text_size);
		break;
	case GFX_ANISOTROPY:
		if (!vulkan_globals.device_features.samplerAnisotropy ||
			vulkan_globals.device_properties.limits.maxSamplerAnisotropy <= 1.0f)
			q_snprintf (text, text_size, "Requested %gx; hardware uses %gx", requested, actual);
		else if (requested <= 0.0f)
			q_snprintf (text, text_size, "Off; active %gx", actual);
		else if (requested <= 1.0f)
			q_snprintf (text, text_size, "Auto uses hardware maximum: %gx", actual);
		else if (actual < requested)
			q_snprintf (text, text_size, "Requested %gx; clamped to %gx", requested, actual);
		else
			q_snprintf (text, text_size, "Requested %gx; active %gx", requested, actual);
		break;
	case GFX_DYNAMIC_LIGHTS:
		q_strlcpy (text, "Lights from active effects; baked map lighting stays visible", text_size);
		break;
	case GFX_LIGHT_MODE:
		if (!r_clustered_lights.value)
			q_strlcpy (text, "Requested Native: standard lighting", text_size);
		else if (!(cluster_reason = R_ClusteredLightingStatus ()))
			q_strlcpy (text, "Clustered: shade visible surfaces", text_size);
		else
		{
			reason = cluster_reason;
			if (!q_strncasecmp (reason, "Using Native:", 13))
				reason += 13;
			else if (!q_strncasecmp (reason, "Native:", 7))
				reason += 7;
			while (*reason == ' ')
				++reason;
			q_snprintf (text, text_size, "Using Native: %s", *reason ? reason : "renderer fallback");
		}
		break;
	case GFX_SHADOWS:
		if (!vulkan_globals.ray_query)
			q_strlcpy (text, r_rtshadows.value ? "Unavailable; activate to clear request" : "Ray-traced shadows unavailable", text_size);
		else if (!r_rtshadows.value)
			q_strlcpy (text, "Ray-traced shadows requested off", text_size);
		else if (!r_gpulightmapupdate.value)
			q_strlcpy (text, "Requested shadows inactive: CPU lightmaps; Off is editable", text_size);
		else if (!r_dynamic.value)
			q_strlcpy (text, "Requested shadows inactive: Dynamic Lights off; Off is editable", text_size);
		else if (r_rtshadows.value < 2)
			q_strlcpy (text, "Low: transient light shadows; persistent lights need Medium/High", text_size);
		else
			q_strlcpy (text, "Medium/High: transient and persistent light shadows", text_size);
		break;
	case GFX_AO:
		q_strlcpy (text, R_SSAOSupported () ? "Contact occlusion near entity models; baked wall lighting stays visible" : "Ambient occlusion unsupported", text_size);
		break;
	case GFX_AO_RADIUS: case GFX_AO_STRENGTH:
		q_strlcpy (text, R_SSAOSupported () ? "Ambient occlusion quality" : "Ambient occlusion unsupported", text_size);
		break;
	case GFX_AO_VR:
		q_strlcpy (text, vulkan_globals.stereo_active ? "VR-only full/half AO evaluation; shared AO quality unchanged" : "Only applies in VR", text_size);
		break;
	case GFX_MODEL_MOVE:
		q_strlcpy (text, "Applies to eligible moving entities", text_size);
		break;
	case GFX_MODEL_TURN:
		q_strlcpy (text, "Requires movement interpolation", text_size);
		break;
	case GFX_PARTICLE_DETAILS:
		q_strlcpy (text, "Open particle detail controls", text_size);
		break;
	case GFX_PARTICLE_SCRIPT:
		q_snprintf (text, text_size, "Choose classic or %d mounted presets",
			q_max (0, graphics_particle_preset_count - 1));
		break;
	case GFX_SPARKS:
		q_strlcpy (text, "Scripted line sparks; reloads current particle definitions", text_size);
		break;
	case GFX_BEAMS:
		q_strlcpy (text, "Scripted beams; reloads current particle definitions", text_size);
		break;
	case GFX_WATER_ALPHA:
		q_snprintf (text, text_size, "Req %.2f, now %.2f. Saved per-game; map may override.",
			r_wateralpha.value, GL_WaterAlphaForTextureType (TEXTYPE_WATER));
		break;
	case GFX_LAVA_ALPHA: case GFX_SLIME_ALPHA: case GFX_TELE_ALPHA:
	{
		const char *name = option == GFX_LAVA_ALPHA ? "r_lavaalpha" :
			(option == GFX_SLIME_ALPHA ? "r_slimealpha" : "r_telealpha");
		const textype_t type = option == GFX_LAVA_ALPHA ? TEXTYPE_LAVA :
			(option == GFX_SLIME_ALPHA ? TEXTYPE_SLIME : TEXTYPE_TELE);
		const float value = Cvar_VariableValue (name);
		if (value == 0.0f)
			q_snprintf (text, text_size, "Req inherit, now %.2f. Saved per-game; zero inherits water/map.",
				GL_WaterAlphaForTextureType (type));
		else
			q_snprintf (text, text_size, "Req %.2f, now %.2f. Saved per-game; map may override.", value,
				GL_WaterAlphaForTextureType (type));
		break;
	}
	case GFX_FAST_SKY:
		q_strlcpy (text, "Saved globally; uses map sky's flat color", text_size);
		break;
	case GFX_SKY_ALPHA:
		q_strlcpy (text, "Saved per-game; classic sky cloud opacity", text_size);
		break;
	case GFX_SKY_FOG:
		q_strlcpy (text, "Saved per-game; sky reset/map may override", text_size);
		break;
	case GFX_SKY_WIND:
		q_strlcpy (text, "Archived; requires wind-enabled sky", text_size);
		break;
	case GFX_AUTO_LOD: case GFX_LOD_BIAS:
		q_strlcpy (text, "Sampler change applies immediately", text_size);
		break;
	case GFX_FAR_CLIP:
		q_strlcpy (text, "Skybox distance and clustered depth range; no world far plane", text_size);
		break;
	default:
		q_strlcpy (text, "Left/right, click, or drag sliders", text_size);
		break;
	}
}

static void M_GraphicsClipText (char *output, size_t output_size,
	const char *text, int max_characters)
{
	const size_t length = strlen (text);
	const size_t max_length = q_min ((size_t)q_max (0, max_characters), output_size - 1);

	if (length <= max_length)
		q_strlcpy (output, text, output_size);
	else if (max_length < 4)
	{
		memset (output, '.', max_length);
		output[max_length] = '\0';
	}
	else
	{
		memcpy (output, text, max_length - 3);
		memcpy (output + max_length - 3, "...", 4);
	}
}

static void M_GraphicsPrintValue (cb_context_t *cbx, int x, int y,
	const char *value, int right)
{
	char clipped[64];

	M_GraphicsClipText (clipped, sizeof (clipped), value,
		(right - x) / CHARACTER_SIZE);
	M_Print (cbx, x, y, clipped);
}

static void M_GraphicsDrawSlider (cb_context_t *cbx, int y, float value,
	const char *label)
{
	const graphics_menu_layout_t layout = GraphicsMenu_Layout ();
	const int label_x = layout.slider_x + (layout.slider_size + 1) * CHARACTER_SIZE;
	char clipped[64];

	M_GraphicsClipText (clipped, sizeof (clipped), label,
		(layout.list_right - label_x) / CHARACTER_SIZE);
	M_DrawSliderSized (cbx, layout.slider_x, y, value, clipped, layout.slider_size);
}

static const char *M_GraphicsNextHelpLine (const char *text, char *line,
	size_t line_size)
{
	size_t used = 0;
	const size_t max_length = line_size - 1;

	while (*text == ' ')
		++text;
	while (*text)
	{
		const char *word = text;
		size_t word_length;
		while (*text && *text != ' ')
			++text;
		word_length = (size_t)(text - word);
		if (used && used + 1 + word_length > max_length)
		{
			text = word;
			break;
		}
		if (!used && word_length > max_length)
		{
			M_GraphicsClipText (line, line_size, word, (int)max_length);
			while (*text == ' ')
				++text;
			return text;
		}
		if (used)
			line[used++] = ' ';
		memcpy (line + used, word, word_length);
		used += word_length;
		while (*text == ' ')
			++text;
	}
	line[used] = '\0';
	return text;
}

static void M_GraphicsPrintHelp (cb_context_t *cbx,
	const graphics_menu_layout_t *layout, const char *text)
{
	char first[38] = "";
	char second[38] = "";
	const char *remaining = M_GraphicsNextHelpLine (text, first, sizeof (first));

	remaining = M_GraphicsNextHelpLine (remaining, second, sizeof (second));
	if (*remaining)
	{
		const size_t length = strlen (second);
		const size_t cut = q_min (length, sizeof (second) - 4);
		memcpy (second + cut, "...", 4);
	}
	M_PrintWhite (cbx, 16, layout->help_y, first);
	M_PrintWhite (cbx, 16, layout->detail_help_y, second);
}

static void M_GraphicsDrawRow (cb_context_t *cbx, graphics_option_t option, int y)
{
	const char *name = "";
	const char *value = NULL;
	float slider = 0;
	qboolean is_slider = false;
	switch (option)
	{
	case GFX_GAMMA: name="Gamma"; slider=(1-vid_gamma.value)/.5f; value=va("%.2f",vid_gamma.value); is_slider=true; break;
	case GFX_CONTRAST: name="Contrast"; slider=vid_contrast.value-1; value=va("%.2f",vid_contrast.value); is_slider=true; break;
	case GFX_FOV:
		name="Field of View";
		if (vulkan_globals.stereo_active)
			value="Runtime";
		else
		{
			slider=(scr_fov.value-80)/50;
			value=va("%.0f",scr_fov.value);
			is_slider=true;
		}
		break;
	case GFX_PALETTE: name="8-bit Color"; value=vid_palettize.value?"on":"off"; break;
	case GFX_FILTER: name="World Textures"; value=vid_filter.value?"classic":"smooth"; break;
	case GFX_UI_FILTER: name="UI Textures"; value=((int)scr_guifilter.value==0)?"classic":((int)scr_guifilter.value==1)?"smooth":"xBR"; break;
	case GFX_MAX_FPS:
		name="Max FPS"; slider=host_maxfps.value<=0?1:((CLAMP(MIN_FPS_MENU_VALUE,host_maxfps.value,MAX_FPS_MENU_VALUE)-MIN_FPS_MENU_VALUE)/(MAX_FPS_MENU_VALUE+FPS_MENU_VALUE_STEP-MIN_FPS_MENU_VALUE));
		value=host_maxfps.value<=0?"none":va("%.0f",host_maxfps.value); is_slider=true; break;
	case GFX_AA_SAMPLES: name="Antialiasing"; value=vid_fsaa.value >= 2 ? va("%dx -> %dx",(int)vid_fsaa.value,M_GraphicsSampleCount(vulkan_globals.sample_count)) : va("off -> %dx",M_GraphicsSampleCount(vulkan_globals.sample_count)); break;
	case GFX_AA_MODE: name="AA Mode"; value=vulkan_globals.supersampling?"supersample":"multisample"; break;
	case GFX_ANISOTROPY:
		name="Anisotropic";
		value=vid_anisotropic.value<=0?va("off -> %gx",R_AnisotropyLevel ()):vid_anisotropic.value<=1?va("auto -> %gx",R_AnisotropyLevel ()):va("%gx -> %gx",vid_anisotropic.value,R_AnisotropyLevel ());
		break;
	case GFX_VIDEO: name="Video Settings"; value="open"; break;
	case GFX_LIVE_PREVIEW: name="Live Preview"; value=ui_live_preview.value?"on":"off"; break;
	case GFX_DYNAMIC_LIGHTS: name="Dynamic Lights"; value=r_dynamic.value?"on":"off"; break;
	case GFX_LIGHT_MODE: name="Lighting Mode"; value=r_clustered_lights.value?"Clustered":"Native"; break;
	case GFX_SHADOWS:
		name="Dynamic Shadows";
		value=((const char *[]){"off","low","medium","high"})[(int)CLAMP(0,r_rtshadows.value,3)];
		if (r_rtshadows.value && (!vulkan_globals.ray_query || !r_gpulightmapupdate.value || !r_dynamic.value))
			value=va("%s -> off", value);
		break;
	case GFX_AO: name="Ambient Occlusion"; value=R_SSAOSupported()?((const char *[]){"off","low","medium","high"})[(int)CLAMP(0,r_ssao.value,3)]:"N/A"; break;
	case GFX_AO_RADIUS: name="AO Radius"; slider=(Cvar_VariableValue("r_ssao_radius")-1)/127; value=va("%.0f",Cvar_VariableValue("r_ssao_radius")); is_slider=true; break;
	case GFX_AO_STRENGTH: name="AO Strength"; slider=Cvar_VariableValue("r_ssao_strength"); value=va("%.2f",slider); is_slider=true; break;
	case GFX_AO_VR: name="VR AO Evaluation"; value=Cvar_VariableValue("r_ssao_vr_half")?"half":"full"; break;
	case GFX_LIGHTSTYLES: name="Lightstyle Interp"; value=((const char *[]){"off","selective","always"})[(int)CLAMP(0,r_lerplightstyles.value,2)]; break;
	case GFX_FULLBRIGHTS: name="Fullbrights"; value=gl_fullbrights.value?"on":"off"; break;
	case GFX_DITHER: name="Surface Dither"; slider=M_GraphicsDitherIndex()/3.0f; value=((const char *[]){"off","low","med","high"})[M_GraphicsDitherIndex()]; is_slider=true; break;
	case GFX_WATER_FX: name="Underwater FX"; value=((const char *[]){"off","Classic","glQuake"})[(int)CLAMP(0,r_waterwarp.value,2)]; break;
	case GFX_TRANSPARENCY: name="Transparency"; value=((const char *[]){"Classic","Low","High"})[(int)CLAMP(0,r_oit.value,2)]; break;
	case GFX_PARTICLES: name="Particles"; value=((const char *[]){"off","glQuake","Classic"})[(int)CLAMP(0,r_particles.value,2)]; break;
	case GFX_SOFT_PARTICLES: name="Soft Particles"; value=r_softparticles.value?"on":"off"; break;
	case GFX_MODELS: name="Models"; value=r_enhancedmodels.value?"enhanced":"classic"; break;
	case GFX_MODEL_ANIMATION: name="Model Animation"; value=((const char *[]){"off","respect","force"})[(int)CLAMP(0,r_lerpmodels.value,2)]; break;
	case GFX_MODEL_MOVE: name="Model Movement"; value=r_lerpmove.value?"on":"off"; break;
	case GFX_MODEL_TURN: name="Model Turning"; value=r_lerpturn.value?"on":"off"; break;
	case GFX_PARTICLE_DETAILS: name="Particle Details"; value="open"; break;
	case GFX_FTE_PARTICLES: name="Particle Scripts"; value=Cvar_VariableValue("r_fteparticles")?"on":"off"; break;
	case GFX_SOFT_DISTANCE: name="Soft Fade Range"; slider=(Cvar_VariableValue("r_softparticledistance")-.5f)/15.5f; value=va("%.1f",Cvar_VariableValue("r_softparticledistance")); is_slider=true; break;
	case GFX_PARTICLE_DENSITY: name="Particle Density"; slider=Cvar_VariableValue("r_part_density")/2; value=va("%.1f",Cvar_VariableValue("r_part_density")); is_slider=true; break;
	case GFX_RAIN: name="Rain"; value=Cvar_VariableValue("r_part_rain")?"on":"off"; break;
	case GFX_RAIN_QUANTITY: name="Rain Quantity"; slider=Cvar_VariableValue("r_part_rain_quantity")/2; value=va("%.1f",Cvar_VariableValue("r_part_rain_quantity")); is_slider=true; break;
	case GFX_SPARKS: name="Sparks"; value=Cvar_VariableValue("r_part_sparks")?"on":"off"; break;
	case GFX_BEAMS: name="Beams"; value=Cvar_VariableValue("r_part_beams")?"on":"off"; break;
	case GFX_PARTICLE_SCRIPT: name="Particle Script"; value=Cvar_VariableString("r_particledesc"); if (!*value) value="classic"; break;
	case GFX_FAST_SKY: name="Fast Sky"; value=Cvar_VariableValue("r_fastsky")?"on":"off"; break;
	case GFX_SKY_ALPHA: name="Sky Opacity"; slider=Cvar_VariableValue("r_skyalpha"); value=va("%.2f",slider); is_slider=true; break;
	case GFX_SKY_FOG: name="Sky Fog"; slider=Cvar_VariableValue("r_skyfog"); value=va("%.2f",slider); is_slider=true; break;
	case GFX_SKY_WIND: name="Sky Wind"; slider=Cvar_VariableValue("r_skywind")/2; value=va("%.1f",Cvar_VariableValue("r_skywind")); is_slider=true; break;
	case GFX_WATER_ALPHA: name="Water Opacity"; slider=r_wateralpha.value; value=va("%.2f",slider); is_slider=true; break;
	case GFX_LAVA_ALPHA: name="Lava Opacity"; slider=Cvar_VariableValue("r_lavaalpha"); value=slider?va("%.2f",slider):"auto"; is_slider=true; break;
	case GFX_SLIME_ALPHA: name="Slime Opacity"; slider=Cvar_VariableValue("r_slimealpha"); value=slider?va("%.2f",slider):"auto"; is_slider=true; break;
	case GFX_TELE_ALPHA: name="Tele Opacity"; slider=Cvar_VariableValue("r_telealpha"); value=slider?va("%.2f",slider):"auto"; is_slider=true; break;
	case GFX_AUTO_LOD: name="Auto Texture LOD"; value=r_lodbias.value?"on":"off"; break;
	case GFX_LOD_BIAS: name="Texture LOD Bias"; slider=(gl_lodbias.value+2)/4; value=va("%.2f",gl_lodbias.value); is_slider=true; break;
	case GFX_FAR_CLIP: name="Sky Distance"; slider=(gl_farclip.value-1024)/31744; value=va("%.0f",gl_farclip.value); is_slider=true; break;
	case GFX_ZFIX: name="Depth Fix"; value=gl_zfix.value?"on":"off"; break;
	}
	M_GraphicsPrintValue (cbx, MENU_LABEL_X, y, name,
		(is_slider ? GraphicsMenu_Layout ().slider_x - CHARACTER_SIZE : MENU_VALUE_X) - CHARACTER_SIZE);
	if (is_slider) M_GraphicsDrawSlider (cbx, y, CLAMP(0,slider,1), value);
	else M_GraphicsPrintValue (cbx, MENU_VALUE_X, y, value, GraphicsMenu_Layout ().list_right);
}

static void M_GraphicsOptions_Key (int key)
{
	const graphics_menu_layout_t layout = GraphicsMenu_Layout ();
	static const graphics_category_t root_categories[] = {
		GRAPHICS_CATEGORY_DISPLAY, GRAPHICS_CATEGORY_LIGHTING, GRAPHICS_CATEGORY_EFFECTS, GRAPHICS_CATEGORY_ADVANCED};
	int *cursor = &graphics_cursor[graphics_category];
	int *first = &graphics_first[graphics_category];
	const int count = graphics_option_counts[graphics_category];
	int root_index = 0;

	for (int i = 0; i < (int)countof (root_categories); ++i)
		if (root_categories[i] == graphics_category) root_index = i;
	if (graphics_category == GRAPHICS_CATEGORY_PARTICLES) root_index = 2;

	if (key == K_MOUSE1 && graphics_category_hover >= 0)
	{
		M_GraphicsSetCategory ((graphics_category_t)graphics_category_hover);
		return;
	}
	if (M_HandleScrollBarKeys (key, cursor, first, count, layout.rows)) return;
	switch (key)
	{
	case K_MOUSE2: case K_ESCAPE: case K_BBUTTON:
		if (graphics_category == GRAPHICS_CATEGORY_PARTICLES) M_GraphicsSetCategory (GRAPHICS_CATEGORY_EFFECTS);
		else M_Menu_Options_f ();
		break;
	case K_MOUSE1: case K_ENTER: case K_KP_ENTER: case K_ABUTTON:
		m_entersound = true; M_GraphicsAdjust (1, key == K_MOUSE1); break;
	case K_LEFTARROW: M_GraphicsAdjust (-1, false); break;
	case K_RIGHTARROW: M_GraphicsAdjust (1, false); break;
	case K_TAB:
		M_GraphicsSetCategory (root_categories[(root_index + (keydown[K_SHIFT] ?
			(int)countof (root_categories) - 1 : 1)) % (int)countof (root_categories)]);
		break;
	case K_RTHUMB:
		M_GraphicsSetCategory (root_categories[(root_index + 1) % (int)countof (root_categories)]); break;
	case K_LTHUMB:
		M_GraphicsSetCategory (root_categories[(root_index + (int)countof (root_categories) - 1) % (int)countof (root_categories)]); break;
	}
}

static void M_GraphicsOptions_Draw (cb_context_t *cbx)
{
	const graphics_menu_layout_t layout = GraphicsMenu_Layout ();
	static const char *const names[] = {"Display", "Lighting", "Effects", "Particles", "Advanced"};
	qpic_t *p;
	int *cursor = &graphics_cursor[graphics_category];
	int *first = &graphics_first[graphics_category];
	const int count = graphics_option_counts[graphics_category];
	int visible;
	const int tab_category = graphics_category == GRAPHICS_CATEGORY_PARTICLES ? GRAPHICS_CATEGORY_EFFECTS : graphics_category;
	static const graphics_category_t root_categories[] = {
		GRAPHICS_CATEGORY_DISPLAY, GRAPHICS_CATEGORY_LIGHTING, GRAPHICS_CATEGORY_EFFECTS, GRAPHICS_CATEGORY_ADVANCED};

	*cursor = CLAMP (0, *cursor, count - 1);
	*first = CLAMP (0, *first, q_max (0, count - layout.rows));
	visible = GraphicsMenu_VisibleRows (count, *first);
	M_DrawTransPic (cbx, 16, 4, Draw_CachePic ("gfx/qplaque.lmp"));
	p = Draw_CachePic ("gfx/p_option.lmp");
	M_DrawPic (cbx, (320 - p->width) / 2, 4, p);
	graphics_category_hover = -1;
	for (int index = 0; index < (int)countof (root_categories); ++index)
	{
		const graphics_category_t category = root_categories[index];
		const int x = 16 + index * 72;
		if (category == tab_category) M_PrintWhite (cbx, x, layout.category_y, names[category]);
		else M_Print (cbx, x, layout.category_y, names[category]);
		M_Mouse_UpdateCursor (&graphics_category_hover, x - 2, x + 62, layout.category_y, CHARACTER_SIZE, category);
	}
	for (int row = 0; row < visible; ++row)
	{
		M_PreviewRow (cbx, GraphicsMenu_RowIndex (*first, row), GraphicsMenu_RowY (row));
		M_GraphicsDrawRow (cbx, graphics_options[graphics_category][GraphicsMenu_RowIndex (*first, row)], GraphicsMenu_RowY (row));
	}
	Draw_SetOpacity (1.0f);
	M_Mouse_UpdateListCursor (cursor, MENU_CURSOR_X + 8, layout.list_right, layout.list_top, layout.row_height, visible, *first);
	Draw_Character (cbx, MENU_CURSOR_X, GraphicsMenu_RowY (*cursor - *first), 12 + ((int)(realtime * 4) & 1));
	if (count > layout.rows)
		M_DrawScrollbar (cbx, MENU_SCROLLBAR_X, layout.list_top + CHARACTER_SIZE, (float)*first / (count - layout.rows), layout.rows - 2);
	{
		char help[160];
		M_GraphicsHelp (M_GraphicsOption (), help, sizeof (help));
		M_GraphicsPrintHelp (cbx, &layout, help);
	}
}

/* SOUND OPTIONS MENU */

enum
{
	SOUND_OPT_SNDVOL,
	SOUND_OPT_MUSICVOL,
	SOUND_OPT_MUSICEXT,
	SOUND_OPT_WATERFX,
	SOUND_OPT_VOICE,
	SOUND_OPTIONS_ITEMS
};

static int sound_options_cursor = 0;
static void M_Menu_VoiceOptions_f (void);

static void M_Menu_SoundOptions_f (void)
{
	IN_DeactivateForMenu ();
	key_dest = key_menu;
	m_state = m_sound;
	m_entersound = true;
}

static void M_SoundOptions_AdjustSliders (int dir, qboolean mouse)
{
	float f, clamped_mouse = CLAMP (MENU_SLIDER_START, (float)m_mouse_x, MENU_SLIDER_END);

	if (fabsf (clamped_mouse - (float)m_mouse_x) > 12.0f)
		mouse = false;

	if (dir)
		S_LocalSound ("misc/menu3.wav");

	if (mouse && sound_options_cursor >= SOUND_OPT_SNDVOL &&
		sound_options_cursor <= SOUND_OPT_MUSICVOL)
		slider_grab = true;

	switch (sound_options_cursor)
	{
	case SOUND_OPT_SNDVOL:
		f = M_GetSliderPos (0, 1, sfxvolume.value, false, mouse, clamped_mouse, dir, 0.01, 999);
		Cvar_SetValue ("volume", f);
		break;
	case SOUND_OPT_MUSICVOL:
		f = M_GetSliderPos (0, 1, bgmvolume.value, false, mouse, clamped_mouse, dir, 0.01, 999);
		Cvar_SetValue ("bgmvolume", f);
		break;
	case SOUND_OPT_MUSICEXT:
		Cvar_SetValueQuick (&bgm_extmusic, (float)(((int)bgm_extmusic.value + 2 + dir) % 2));
		break;
	case SOUND_OPT_WATERFX:
		Cvar_SetValueQuick (&snd_waterfx, (float)(((int)snd_waterfx.value + 2 + dir) % 2));
		break;
	case SOUND_OPT_VOICE:
		if (dir > 0)
			M_Menu_VoiceOptions_f ();
		break;
	}
}

static void M_SoundOptions_Key (int k)
{
	switch (k)
	{
	case K_MOUSE2:
	case K_ESCAPE:
	case K_BBUTTON:
		M_Menu_Options_f ();
		break;

	case K_MOUSE1:
	case K_ENTER:
	case K_KP_ENTER:
	case K_ABUTTON:
		m_entersound = true;
		M_SoundOptions_AdjustSliders (1, k == K_MOUSE1);
		return;

	case K_UPARROW:
		S_LocalSound ("misc/menu1.wav");
		sound_options_cursor--;
		if (sound_options_cursor < 0)
			sound_options_cursor = SOUND_OPTIONS_ITEMS - 1;
		break;

	case K_DOWNARROW:
		S_LocalSound ("misc/menu1.wav");
		sound_options_cursor++;
		if (sound_options_cursor >= SOUND_OPTIONS_ITEMS)
			sound_options_cursor = 0;
		break;

	case K_LEFTARROW:
		M_SoundOptions_AdjustSliders (-1, false);
		break;

	case K_RIGHTARROW:
		M_SoundOptions_AdjustSliders (1, false);
		break;
	}
}
static void M_SoundOptions_Draw (cb_context_t *cbx)
{
	qpic_t	 *p;
	const int top = MENU_TOP;

	M_DrawTransPic (cbx, 16, 4, Draw_CachePic ("gfx/qplaque.lmp"));
	p = Draw_CachePic ("gfx/p_option.lmp");
	M_DrawPic (cbx, (320 - p->width) / 2, 4, p);

	// Draw the items in the order of the enum defined above:
	float label_value;

	M_Print (cbx, MENU_LABEL_X, top + CHARACTER_SIZE * SOUND_OPT_SNDVOL, "Sound Volume");
	label_value = sfxvolume.value * 100.f;
	M_DrawSlider (cbx, MENU_SLIDER_X, top + CHARACTER_SIZE * SOUND_OPT_SNDVOL, sfxvolume.value, va ("%.0f%%", label_value));

	M_Print (cbx, MENU_LABEL_X, top + CHARACTER_SIZE * SOUND_OPT_MUSICVOL, "Music Volume");
	label_value = bgmvolume.value * 100.f;
	M_DrawSlider (cbx, MENU_SLIDER_X, top + CHARACTER_SIZE * SOUND_OPT_MUSICVOL, bgmvolume.value, va ("%.0f%%", label_value));

	M_Print (cbx, MENU_LABEL_X, top + CHARACTER_SIZE * SOUND_OPT_MUSICEXT, "External Music");
	M_DrawCheckbox (cbx, MENU_VALUE_X, top + CHARACTER_SIZE * SOUND_OPT_MUSICEXT, bgm_extmusic.value);

	M_Print (cbx, MENU_LABEL_X, top + CHARACTER_SIZE * SOUND_OPT_WATERFX, "Underwater FX");
	M_DrawCheckbox (cbx, MENU_VALUE_X, top + CHARACTER_SIZE * SOUND_OPT_WATERFX, snd_waterfx.value);

	M_Print (cbx, MENU_LABEL_X, top + CHARACTER_SIZE * SOUND_OPT_VOICE, "Voice Chat");
	M_Print (cbx, MENU_VALUE_X, top + CHARACTER_SIZE * SOUND_OPT_VOICE, "Open");

	// cursor
	M_Mouse_UpdateListCursor (&sound_options_cursor, MENU_CURSOR_X, 320, top, CHARACTER_SIZE, SOUND_OPTIONS_ITEMS, 0);
	Draw_Character (cbx, MENU_CURSOR_X, top + sound_options_cursor * CHARACTER_SIZE, 12 + ((int)(realtime * 4) & 1));
}

//=============================================================================
/* VOICE CHAT OPTIONS MENU */

enum
{
	VOICE_OPT_RECEIVE,
	VOICE_OPT_TRANSMIT,
	VOICE_OPT_MODE,
	VOICE_OPT_DEVICE,
	VOICE_OPT_INPUT_GAIN,
	VOICE_OPT_VAD,
	VOICE_OPT_VOLUME,
	VOICE_OPT_RADIO_VOLUME,
	VOICE_OPT_DISTANCE,
	VOICE_OPT_HUD,
	VOICE_OPT_SELF_REVERB,
	VOICE_OPT_SELF_LEVEL,
	VOICE_OPT_CONTROLS,
	VOICE_OPTIONS_ITEMS
};

#define VOICE_OPTIONS_LABEL_X 16
#define VOICE_OPTIONS_VALUE_X 184

static int voice_options_cursor;
static enum m_state_e voice_options_parent = m_options;

static qboolean M_VoiceOptions_CursorHasSlider (void)
{
	return (voice_options_cursor >= VOICE_OPT_INPUT_GAIN &&
		voice_options_cursor <= VOICE_OPT_DISTANCE) ||
		voice_options_cursor == VOICE_OPT_SELF_LEVEL;
}

static void M_Menu_VoiceOptions_f (void)
{
	if (m_state == m_sound || m_state == m_vroptions)
		voice_options_parent = m_state;
	else if (m_state != m_voice)
		voice_options_parent = m_options;
	slider_grab = scrollbar_grab = false;
	scrollbar_x = scrollbar_y = scrollbar_size = 0;
	M_MenuChanged ();
	IN_DeactivateForMenu ();
	key_dest = key_menu;
	m_state = m_voice;
	m_entersound = true;
}

static void M_VoiceOptions_Back (void)
{
	M_MenuChanged ();
	IN_DeactivateForMenu ();
	key_dest = key_menu;
	m_state = voice_options_parent;
}

static void M_VoiceOptions_Adjust (int dir, qboolean mouse)
{
	voice_menu_state_t state;
	float f;
	float clamped_mouse = CLAMP (MENU_SLIDER_START, (float)m_mouse_x, MENU_SLIDER_END);

	Voice_GetMenuState (&state);
	if (voice_options_cursor == VOICE_OPT_CONTROLS)
	{
		if (dir > 0)
		{
			M_Menu_Keys_f ();
			m_keys_parent = m_voice;
			M_Keys_SelectCommand ("+voicerecord");
		}
		return;
	}
	if (!state.available)
		return;
	if (mouse && fabsf (clamped_mouse - (float)m_mouse_x) > 12.0f)
		mouse = false;
	if (dir)
		S_LocalSound ("misc/menu3.wav");
	if (mouse && M_VoiceOptions_CursorHasSlider ())
		slider_grab = true;

	switch (voice_options_cursor)
	{
	case VOICE_OPT_RECEIVE:
		Cvar_SetValue ("voice_receive", !Cvar_VariableValue ("voice_receive"));
		break;
	case VOICE_OPT_TRANSMIT:
		Voice_SetTransmitEnabled (!state.transmit);
		break;
	case VOICE_OPT_MODE:
		Voice_SetMode (!state.mode);
		break;
	case VOICE_OPT_DEVICE:
		Voice_CycleInputDevice (dir);
		break;
	case VOICE_OPT_INPUT_GAIN:
		f = M_GetSliderPos (0, 4, Cvar_VariableValue ("voice_input_gain"),
			false, mouse, clamped_mouse, dir, 0.25f, 999);
		Cvar_SetValue ("voice_input_gain", f);
		break;
	case VOICE_OPT_VAD:
		f = M_GetSliderPos (0, 100, Cvar_VariableValue ("voice_vad_sensitivity"),
			false, mouse, clamped_mouse, dir, 5, 999);
		Cvar_SetValue ("voice_vad_sensitivity", f);
		break;
	case VOICE_OPT_VOLUME:
		f = M_GetSliderPos (0, 2, Cvar_VariableValue ("voice_volume"),
			false, mouse, clamped_mouse, dir, 0.1f, 999);
		Cvar_SetValue ("voice_volume", f);
		break;
	case VOICE_OPT_RADIO_VOLUME:
		f = M_GetSliderPos (0, 2, Cvar_VariableValue ("voice_radio_volume"),
			false, mouse, clamped_mouse, dir, 0.1f, 999);
		Cvar_SetValue ("voice_radio_volume", f);
		break;
	case VOICE_OPT_DISTANCE:
		f = M_GetSliderPos (128, 4096, Cvar_VariableValue ("voice_spatial_distance"),
			false, mouse, clamped_mouse, dir, 128, 99999);
		Cvar_SetValue ("voice_spatial_distance", f);
		break;
	case VOICE_OPT_HUD:
		Cvar_SetValue ("voice_hud", !Cvar_VariableValue ("voice_hud"));
		break;
	case VOICE_OPT_SELF_REVERB:
		Voice_SetSelfReverb (!state.self_reverb);
		break;
	case VOICE_OPT_SELF_LEVEL:
		f = M_GetSliderPos (0, 2, Cvar_VariableValue ("voice_self_reverb_volume"),
			false, mouse, clamped_mouse, dir, 0.1f, 999);
		Cvar_SetValue ("voice_self_reverb_volume", f);
		break;
	}
}

static void M_VoiceOptions_Key (int key)
{
	switch (key)
	{
	case K_MOUSE2:
	case K_ESCAPE:
	case K_BBUTTON:
		M_VoiceOptions_Back ();
		break;
	case K_MOUSE1:
	case K_ENTER:
	case K_KP_ENTER:
	case K_ABUTTON:
		m_entersound = true;
		M_VoiceOptions_Adjust (1, key == K_MOUSE1);
		break;
	case K_UPARROW:
		S_LocalSound ("misc/menu1.wav");
		voice_options_cursor = (voice_options_cursor + VOICE_OPTIONS_ITEMS - 1) % VOICE_OPTIONS_ITEMS;
		break;
	case K_DOWNARROW:
		S_LocalSound ("misc/menu1.wav");
		voice_options_cursor = (voice_options_cursor + 1) % VOICE_OPTIONS_ITEMS;
		break;
	case K_LEFTARROW:
		M_VoiceOptions_Adjust (-1, false);
		break;
	case K_RIGHTARROW:
		M_VoiceOptions_Adjust (1, false);
		break;
	}
}

static void M_VoiceOptions_Draw (cb_context_t *cbx)
{
	voice_menu_state_t state;
	qpic_t *p;
	const int top = MENU_TOP;
	float value;
	const char *device;

	Voice_GetMenuState (&state);
	M_DrawTransPic (cbx, 16, 4, Draw_CachePic ("gfx/qplaque.lmp"));
	p = Draw_CachePic ("gfx/p_option.lmp");
	M_DrawPic (cbx, (320 - p->width) / 2, 4, p);

	M_Print (cbx, VOICE_OPTIONS_LABEL_X, top + CHARACTER_SIZE * VOICE_OPT_RECEIVE, "Receive voice");
	M_Print (cbx, VOICE_OPTIONS_LABEL_X, top + CHARACTER_SIZE * VOICE_OPT_TRANSMIT, "Transmit microphone");
	M_Print (cbx, VOICE_OPTIONS_LABEL_X, top + CHARACTER_SIZE * VOICE_OPT_MODE, "Push-to-talk");
	M_Print (cbx, VOICE_OPTIONS_LABEL_X, top + CHARACTER_SIZE * VOICE_OPT_DEVICE, "Input device");
	M_Print (cbx, VOICE_OPTIONS_LABEL_X, top + CHARACTER_SIZE * VOICE_OPT_INPUT_GAIN, "Microphone gain");
	M_Print (cbx, VOICE_OPTIONS_LABEL_X, top + CHARACTER_SIZE * VOICE_OPT_VAD, "VAD sensitivity");
	M_Print (cbx, VOICE_OPTIONS_LABEL_X, top + CHARACTER_SIZE * VOICE_OPT_VOLUME, "Voice volume");
	M_Print (cbx, VOICE_OPTIONS_LABEL_X, top + CHARACTER_SIZE * VOICE_OPT_RADIO_VOLUME, "Distant voice volume");
	M_Print (cbx, VOICE_OPTIONS_LABEL_X, top + CHARACTER_SIZE * VOICE_OPT_DISTANCE, "Spatial distance");
	M_Print (cbx, VOICE_OPTIONS_LABEL_X, top + CHARACTER_SIZE * VOICE_OPT_HUD, "Voice HUD");
	M_Print (cbx, VOICE_OPTIONS_LABEL_X, top + CHARACTER_SIZE * VOICE_OPT_SELF_REVERB, "Local mic reverb");
	M_Print (cbx, VOICE_OPTIONS_LABEL_X, top + CHARACTER_SIZE * VOICE_OPT_SELF_LEVEL, "Local reverb level");
	M_Print (cbx, VOICE_OPTIONS_LABEL_X, top + CHARACTER_SIZE * VOICE_OPT_CONTROLS, "Bind push-to-talk");

	if (state.available)
	{
		M_DrawCheckbox (cbx, VOICE_OPTIONS_VALUE_X, top + CHARACTER_SIZE * VOICE_OPT_RECEIVE,
			Cvar_VariableValue ("voice_receive"));
		M_DrawCheckbox (cbx, VOICE_OPTIONS_VALUE_X, top + CHARACTER_SIZE * VOICE_OPT_TRANSMIT, state.transmit);
		M_DrawCheckbox (cbx, VOICE_OPTIONS_VALUE_X, top + CHARACTER_SIZE * VOICE_OPT_MODE, state.mode);
		device = state.device[0] ? state.device : "system default";
		M_PrintElided (cbx, VOICE_OPTIONS_VALUE_X, top + CHARACTER_SIZE * VOICE_OPT_DEVICE, device, 17);

		value = Cvar_VariableValue ("voice_input_gain");
		M_DrawSlider (cbx, MENU_SLIDER_X, top + CHARACTER_SIZE * VOICE_OPT_INPUT_GAIN,
			value / 4.0f, va ("%.2f", value));
		value = Cvar_VariableValue ("voice_vad_sensitivity");
		M_DrawSlider (cbx, MENU_SLIDER_X, top + CHARACTER_SIZE * VOICE_OPT_VAD,
			value / 100.0f, va ("%.0f", value));
		value = Cvar_VariableValue ("voice_volume");
		M_DrawSlider (cbx, MENU_SLIDER_X, top + CHARACTER_SIZE * VOICE_OPT_VOLUME,
			value / 2.0f, va ("%.1f", value));
		value = Cvar_VariableValue ("voice_radio_volume");
		M_DrawSlider (cbx, MENU_SLIDER_X, top + CHARACTER_SIZE * VOICE_OPT_RADIO_VOLUME,
			value / 2.0f, va ("%.1f", value));
		value = Cvar_VariableValue ("voice_spatial_distance");
		M_DrawSlider (cbx, MENU_SLIDER_X, top + CHARACTER_SIZE * VOICE_OPT_DISTANCE,
			(value - 128.0f) / (4096.0f - 128.0f), va ("%.0f", value));
		M_DrawCheckbox (cbx, VOICE_OPTIONS_VALUE_X, top + CHARACTER_SIZE * VOICE_OPT_HUD,
			Cvar_VariableValue ("voice_hud"));
		M_DrawCheckbox (cbx, VOICE_OPTIONS_VALUE_X, top + CHARACTER_SIZE * VOICE_OPT_SELF_REVERB, state.self_reverb);
		value = Cvar_VariableValue ("voice_self_reverb_volume");
		M_DrawSlider (cbx, MENU_SLIDER_X, top + CHARACTER_SIZE * VOICE_OPT_SELF_LEVEL,
			value / 2.0f, va ("%.1f", value));
	}
	else
	{
		for (int row = VOICE_OPT_RECEIVE; row <= VOICE_OPT_SELF_LEVEL; ++row)
			M_Print (cbx, VOICE_OPTIONS_VALUE_X, top + CHARACTER_SIZE * row, "N/A");
	}
	M_Print (cbx, VOICE_OPTIONS_VALUE_X, top + CHARACTER_SIZE * VOICE_OPT_CONTROLS, "Open");

	if (!state.available)
		M_PrintWhite (cbx, VOICE_OPTIONS_LABEL_X, 152, "Voice is unavailable in this build");
	else if (!state.device_available)
		M_PrintWhite (cbx, VOICE_OPTIONS_LABEL_X, 152, "Mic missing or ambiguous");
	else if (state.capture_failed)
		M_PrintWhite (cbx, VOICE_OPTIONS_LABEL_X, 152, "Mic capture failed");
	else
		M_PrintWhite (cbx, VOICE_OPTIONS_LABEL_X, 152,
			state.vr_profile ? "Using saved VR voice profile" : "Using saved desktop voice profile");

	M_Mouse_UpdateListCursor (&voice_options_cursor, 8, 320, top,
		CHARACTER_SIZE, VOICE_OPTIONS_ITEMS, 0);
	Draw_Character (cbx, 8, top + voice_options_cursor * CHARACTER_SIZE,
		12 + ((int)(realtime * 4) & 1));
}

//=============================================================================
/* VR OPTIONS MENU */

extern cvar_t vr_hud_scale, vr_hud_hand, vr_menu_scale, vr_menu_follow;
extern cvar_t vr_weaponmenu_mode;
extern cvar_t vr_crosshair, vr_crosshair_depth, vr_crosshair_size, vr_crosshair_alpha, vr_crosshairy;
extern cvar_t vr_haptic;
extern cvar_t vr_gorilla;

enum
{
	VR_OPT_FOVEATION,
	VR_OPT_MIRROR,
	VR_OPT_HIDDEN_AREA,
	VR_OPT_HAPTICS,
	VR_OPT_MICROPHONE,
	VR_OPT_VOICE_CHAT,
	VR_OPT_GORILLA,
	VR_OPT_MENU_SCALE,
	VR_OPT_HUD_SCALE,
	VR_OPT_HUD_HAND,
	VR_OPT_MENU_FOLLOW,
	VR_OPT_WEAPON_MENU_MODE,
	VR_OPT_CROSSHAIR_MODE,
	VR_OPT_CROSSHAIR_DEPTH,
	VR_OPT_CROSSHAIR_SIZE,
	VR_OPT_CROSSHAIR_OPACITY,
	VR_OPT_CROSSHAIR_OFFSET,
	VR_OPT_WEAPON_SETUP,
	VR_OPT_GAMEPLAY_SETUP,
	VR_OPT_FBT_SETUP,
	VR_OPTIONS_ITEMS
};

static int vr_options_cursor;
static qboolean vr_options_weapon_page;
static int vr_options_weapon_cursor;
static qboolean vr_options_gameplay_page;
static int vr_options_gameplay_cursor;
static qboolean vr_options_gameplay_actions_page;
static int vr_options_gameplay_actions_cursor;
static qboolean vr_options_joystick_page;
static int vr_options_joystick_cursor;
static qboolean vr_options_fbt_page;
static int vr_options_fbt_cursor;

typedef struct
{
	const char *name;
	const char *label;
	float fallback;
	float step;
	float low;
	float high;
} vr_weapon_option_t;

static const vr_weapon_option_t vr_weapon_options[] = {
	{"vr_gunmodeloffsets", "Weapon Preset", 0.0f, 1.0f, 0.0f, 5.0f},
	{"vr_gunangle", "Gun Angle", 32.0f, 2.5f, -180.0f, 180.0f},
	{"vr_gunmodelpitch", "Gun Model Pitch", 0.0f, 0.5f, -90.0f, 90.0f},
	{"vr_gunmodelscale", "Gun Model Scale", 1.0f, 0.05f, 0.1f, 2.0f},
	{"vr_gunmodely", "Gun Model Y", 0.0f, 0.1f, -5.0f, 5.0f}
};

#define VR_WEAPON_OPTIONS_ITEMS ((int)countof (vr_weapon_options))

enum
{
	VR_GAMEPLAY_LEFT_HANDED,
	VR_GAMEPLAY_AIM_MODE,
	VR_GAMEPLAY_AIM_DEADZONE,
	VR_GAMEPLAY_WORLD_SCALE,
	VR_GAMEPLAY_FLOOR_OFFSET,
	VR_GAMEPLAY_MOVEMENT_MODE,
	VR_GAMEPLAY_SNAP_TURN,
	VR_GAMEPLAY_TURN_SPEED,
	VR_GAMEPLAY_180_TURN,
	VR_GAMEPLAY_IMMERSIVE_MELEE,
	VR_GAMEPLAY_WEAPON_COLLISION,
	VR_GAMEPLAY_VRIK,
	VR_GAMEPLAY_INSTANT_STOP,
	VR_GAMEPLAY_JOYSTICK_SETUP,
	VR_GAMEPLAY_ACTIONS_SETUP,
	VR_GAMEPLAY_ITEMS
};

static const char *const vr_gameplay_cvars[VR_GAMEPLAY_JOYSTICK_SETUP] = {
	"vr_lefthanded", "vr_aimmode", "vr_deadzone", "vr_world_scale",
	"vr_floor_offset", "vr_movement_mode", "vr_snap_turn", "vr_turn_speed",
	"vr_180_snap_turn", "vr_immersive_melee", "vr_weapon_collision", "vr_vrik",
	"vr_movement_instant_stop"
};

enum
{
	VR_GAMEPLAY_ACTION_IMPULSE9,
	VR_GAMEPLAY_ACTION_GOD,
	VR_GAMEPLAY_ACTION_NOCLIP,
	VR_GAMEPLAY_ACTION_FLY,
	VR_GAMEPLAY_ACTION_ITEMS
};

static const char *const vr_gameplay_action_commands[VR_GAMEPLAY_ACTION_ITEMS] = {
	"impulse 9\n", "god\n", "noclip\n", "fly\n"
};

enum
{
	VR_JOYSTICK_DEADZONE,
	VR_JOYSTICK_EXPONENT,
	VR_JOYSTICK_TRUNCATE,
	VR_JOYSTICK_MOVE_SPEED,
	VR_JOYSTICK_YAW_MULTIPLIER,
	VR_JOYSTICK_MENU_DEADZONE,
	VR_JOYSTICK_ITEMS
};

static const char *const vr_joystick_cvars[VR_JOYSTICK_ITEMS] = {
	"vr_joystick_axis_deadzone", "vr_joystick_axis_exponent",
	"vr_joystick_deadzone_trunc", "vr_movement_speed",
	"vr_joystick_yaw_multi", "vr_joystick_axis_menu_deadzone_extra"
};

enum
{
	VR_FBT_OPT_ENABLED,
	VR_FBT_OPT_HIP,
	VR_FBT_OPT_LEFT_FOOT,
	VR_FBT_OPT_RIGHT_FOOT,
	VR_FBT_OPT_PROFILE,
	VR_FBT_OPT_CALIBRATE_BEGIN,
	VR_FBT_OPT_CALIBRATE_CAPTURE,
	VR_FBT_OPT_CALIBRATE_ACCEPT,
	VR_FBT_OPT_CALIBRATE_CANCEL,
	VR_FBT_OPT_PROFILE_SAVE,
	VR_FBT_OPT_PROFILE_RESET,
	VR_FBT_OPTIONS_ITEMS
};

enum
{
	VR_FBT_MENU_PROFILE_LIMIT = 128,
	VR_FBT_MENU_PROFILE_ENTRY_LIMIT = 4096
};

static char vr_options_fbt_profiles[VR_FBT_MENU_PROFILE_LIMIT][VR_FBT_PROFILE_NAME_MAX];
static int vr_options_fbt_profile_count;
static int vr_options_fbt_profile_cursor;
static int vr_options_fbt_profiles_skipped;
static qboolean vr_options_fbt_profiles_truncated;

static float M_VROptions_ClampFinite (float value, float fallback, float low, float high)
{
	return CLAMP (low, isfinite (value) ? value : fallback, high);
}

static int M_VROptions_CrosshairMode (void)
{
	if (!isfinite (vr_crosshair.value))
		return 0;
	if (vr_crosshair.value == 1.0f)
		return 1;
	if (vr_crosshair.value == 2.0f)
		return 2;
	return 0;
}

static void M_Menu_VROptions_f (void)
{
	M_MenuChanged ();
	IN_DeactivateForMenu ();
	key_dest = key_menu;
	m_state = m_vroptions;
	vr_options_weapon_page = false;
	vr_options_gameplay_page = false;
	vr_options_gameplay_actions_page = false;
	vr_options_joystick_page = false;
	vr_options_fbt_page = false;
	m_entersound = true;
}

static unsigned int M_VROptions_FBTSerialHash (const char *serial)
{
	unsigned int hash = 2166136261u;
	const unsigned char *cursor = (const unsigned char *)serial;
	while (cursor && *cursor)
	{
		hash ^= *cursor++;
		hash *= 16777619u;
	}
	return hash;
}

static void M_VROptions_FormatFBTRole (vr_fbt_role_t role,
	char *value, size_t value_size)
{
	vr_fbt_role_status_t status;
	const char *state;
	if (!value || !value_size)
		return;
	value[0] = '\0';
	if (!VR_InputFBTGetRoleStatus (role, &status))
	{
		q_snprintf (value, value_size, "unavailable");
		return;
	}
	if (status.identity_kind == VR_FBT_IDENTITY_NONE)
	{
		q_snprintf (value, value_size, "unassigned");
		return;
	}
	switch (status.state)
	{
	case VR_FBT_STATE_TRACKING: state = "track"; break;
	case VR_FBT_STATE_PREDICTING: state = "predict"; break;
	case VR_FBT_STATE_CONNECTED_INVALID: state = "invalid"; break;
	case VR_FBT_STATE_LOST: state = "lost"; break;
	default: state = "unknown"; break;
	}
	if (status.identity_kind == VR_FBT_IDENTITY_SERIAL &&
		VR_FBT_SerialIsSafe (status.serial))
		q_snprintf (value, value_size, "%s #%08x", state,
			M_VROptions_FBTSerialHash (status.serial));
	else if (status.identity_kind == VR_FBT_IDENTITY_EPHEMERAL && status.connected)
		q_snprintf (value, value_size, "%s dev %u", state, status.device_index);
	else
		q_snprintf (value, value_size, "%s", state);
}

static qboolean M_VROptions_FBTProfileCompatible (const vr_fbt_profile_t *profile)
{
	return profile && VR_FBT_StorageNameIsSafe (profile->name) &&
		profile->schema_version == VR_FBT_PROFILE_SCHEMA_VERSION &&
		profile->calibration_algorithm == VR_FBT_PROFILE_CALIBRATION_ALGORITHM &&
		!strcmp (profile->avatar_fingerprint,
			VR_FBT_PROFILE_AVATAR_FINGERPRINT);
}

static void M_VROptions_RefreshFBTProfiles (void)
{
	const char *write_root = COM_GetWriteRoot ();
	char directory[MAX_OSPATH];
	char preferred[VR_FBT_PROFILE_NAME_MAX] = "";
	findfile_t *find;
	int path_length;
	int examined = 0;

	if (vr_options_fbt_profile_count > 0)
		q_strlcpy (preferred,
			vr_options_fbt_profiles[vr_options_fbt_profile_cursor], sizeof (preferred));
	else
	{
		vr_input_fbt_calibration_status_t calibration;
		if (VR_InputFBTGetCalibrationStatus (&calibration) &&
			calibration.state == VR_INPUT_FBT_CALIBRATION_IDLE &&
			calibration.profile_valid)
			q_strlcpy (preferred, calibration.profile_name, sizeof (preferred));
		else
			VR_FBT_StorageLoadSelected (preferred, sizeof (preferred), NULL);
	}

	vr_options_fbt_profile_count = 0;
	vr_options_fbt_profile_cursor = 0;
	vr_options_fbt_profiles_skipped = 0;
	vr_options_fbt_profiles_truncated = false;
	if (!write_root || !write_root[0])
		return;
	path_length = q_snprintf (directory, sizeof (directory), "%s/vrik/profiles",
		write_root);
	if (path_length < 0 || (size_t)path_length >= sizeof (directory))
		return;

	find = Sys_FindFirst (directory, NULL);
	while (find && examined < VR_FBT_MENU_PROFILE_ENTRY_LIMIT)
	{
		const size_t length = strlen (find->name);
		if (!(find->attribs & FA_DIRECTORY) && length > 4 &&
			!q_strcasecmp (find->name + length - 4, ".cfg"))
		{
			char name[VR_FBT_PROFILE_NAME_MAX];
			vr_fbt_profile_t profile;
			vr_fbt_storage_error_t storage_error;
			if (length - 4 >= sizeof (name))
				++vr_options_fbt_profiles_skipped;
			else
			{
				memcpy (name, find->name, length - 4);
				name[length - 4] = '\0';
				if (!VR_FBT_StorageNameIsSafe (name) ||
					!VR_FBT_StorageLoadProfile (name, &profile, NULL, &storage_error) ||
					!M_VROptions_FBTProfileCompatible (&profile))
					++vr_options_fbt_profiles_skipped;
				else if (vr_options_fbt_profile_count < VR_FBT_MENU_PROFILE_LIMIT)
				{
					int insert = vr_options_fbt_profile_count;
					while (insert > 0)
					{
						const int order = q_strcasecmp (
							vr_options_fbt_profiles[insert - 1], name);
						if (order < 0 || (order == 0 &&
							strcmp (vr_options_fbt_profiles[insert - 1], name) <= 0))
							break;
						q_strlcpy (vr_options_fbt_profiles[insert],
							vr_options_fbt_profiles[insert - 1],
							sizeof (vr_options_fbt_profiles[insert]));
						--insert;
					}
					q_strlcpy (vr_options_fbt_profiles[insert], name,
						sizeof (vr_options_fbt_profiles[insert]));
					++vr_options_fbt_profile_count;
				}
				else
					vr_options_fbt_profiles_truncated = true;
			}
		}
		++examined;
		find = Sys_FindNext (find);
	}
	if (find)
	{
		Sys_FindClose (find);
		vr_options_fbt_profiles_truncated = true;
	}

	for (int i = 0; i < vr_options_fbt_profile_count; ++i)
		if (!strcmp (vr_options_fbt_profiles[i], preferred))
		{
			vr_options_fbt_profile_cursor = i;
			break;
		}
}

static void M_VROptions_FBTSelectProfile (void)
{
	vr_input_fbt_calibration_status_t calibration;
	vr_fbt_profile_t profile;
	vr_fbt_profile_error_t profile_error;
	vr_fbt_storage_error_t storage_error;
	char command[VR_FBT_PROFILE_NAME_MAX + 32];
	int command_length;
	const char *name;

	if (vr_options_fbt_profile_count <= 0)
		return;
	name = vr_options_fbt_profiles[vr_options_fbt_profile_cursor];
	if (!VR_InputFBTGetCalibrationStatus (&calibration))
	{
		Con_Printf ("FBT: profile selection is unavailable until VR input is initialized\n");
		return;
	}
	if (!VR_FBT_StorageLoadProfile (name, &profile, &profile_error,
		&storage_error) || !M_VROptions_FBTProfileCompatible (&profile))
	{
		Con_Printf ("FBT: profile %s is unavailable or incompatible; current profile kept\n",
			name);
		M_VROptions_RefreshFBTProfiles ();
		return;
	}
	/* The storage API accepts only [A-Za-z0-9_-] names. Reuse the input
	 * subsystem's transactional selector so role bindings remain serial-based. */
	command_length = q_snprintf (command, sizeof (command),
		"vr_fbt_profile_select %s\n", name);
	if (command_length < 0 || (size_t)command_length >= sizeof (command))
		return;
	Cbuf_AddText (command);
}

static void M_VROptions_FBTAdjust (int direction)
{
	static const vr_fbt_role_t roles[] = {
		VR_FBT_ROLE_HIP, VR_FBT_ROLE_LEFT_FOOT, VR_FBT_ROLE_RIGHT_FOOT
	};
	qboolean play_sound = true;
	if (!direction)
		return;
	switch (vr_options_fbt_cursor)
	{
	case VR_FBT_OPT_ENABLED:
		Cvar_SetValueQuick (&vr_fbt_enabled, vr_fbt_enabled.value == 0.0f ? 1.0f : 0.0f);
		break;
	case VR_FBT_OPT_HIP:
	case VR_FBT_OPT_LEFT_FOOT:
	case VR_FBT_OPT_RIGHT_FOOT:
		VR_InputFBTCycleRole (roles[vr_options_fbt_cursor - VR_FBT_OPT_HIP], direction);
		break;
	case VR_FBT_OPT_PROFILE:
		if (vr_options_fbt_profile_count > 0)
			vr_options_fbt_profile_cursor = (vr_options_fbt_profile_cursor +
				(direction > 0 ? 1 : vr_options_fbt_profile_count - 1)) %
				vr_options_fbt_profile_count;
		else
			play_sound = false;
		break;
	default:
		return;
	}
	if (play_sound)
		S_LocalSound ("misc/menu3.wav");
}

static void M_VROptions_FBTActivate (void)
{
	m_entersound = true;
	switch (vr_options_fbt_cursor)
	{
	case VR_FBT_OPT_ENABLED:
	case VR_FBT_OPT_HIP:
	case VR_FBT_OPT_LEFT_FOOT:
	case VR_FBT_OPT_RIGHT_FOOT:
		M_VROptions_FBTAdjust (1);
		break;
	case VR_FBT_OPT_PROFILE:
		M_VROptions_FBTSelectProfile ();
		break;
	case VR_FBT_OPT_CALIBRATE_BEGIN:
		VR_InputFBTBeginMenuCalibration ();
		break;
	case VR_FBT_OPT_CALIBRATE_CAPTURE:
		Cbuf_AddText ("vr_fbt_calibrate_capture\n");
		break;
	case VR_FBT_OPT_CALIBRATE_ACCEPT:
		Cbuf_AddText ("vr_fbt_calibrate_accept\n");
		break;
	case VR_FBT_OPT_CALIBRATE_CANCEL:
		Cbuf_AddText ("vr_fbt_calibrate_cancel\n");
		break;
	case VR_FBT_OPT_PROFILE_SAVE:
		Cbuf_AddText ("vr_fbt_profile_save\n");
		break;
	case VR_FBT_OPT_PROFILE_RESET:
		Cbuf_AddText ("vr_fbt_profile_reset\n");
		break;
	}
}

static void M_VROptions_FBTKey (int key)
{
	switch (key)
	{
	case K_MOUSE2:
	case K_ESCAPE:
	case K_BBUTTON:
		vr_options_fbt_page = false;
		break;
	case K_MOUSE1:
	case K_ENTER:
	case K_KP_ENTER:
	case K_ABUTTON:
		M_VROptions_FBTActivate ();
		break;
	case K_UPARROW:
		S_LocalSound ("misc/menu1.wav");
		vr_options_fbt_cursor = (vr_options_fbt_cursor +
			VR_FBT_OPTIONS_ITEMS - 1) % VR_FBT_OPTIONS_ITEMS;
		if (vr_options_fbt_cursor == VR_FBT_OPT_PROFILE)
			M_VROptions_RefreshFBTProfiles ();
		break;
	case K_DOWNARROW:
		S_LocalSound ("misc/menu1.wav");
		vr_options_fbt_cursor = (vr_options_fbt_cursor + 1) %
			VR_FBT_OPTIONS_ITEMS;
		if (vr_options_fbt_cursor == VR_FBT_OPT_PROFILE)
			M_VROptions_RefreshFBTProfiles ();
		break;
	case K_LEFTARROW:
		M_VROptions_FBTAdjust (-1);
		break;
	case K_RIGHTARROW:
		M_VROptions_FBTAdjust (1);
		break;
	}
}

static void M_VROptions_FBTDraw (cb_context_t *cbx, int top)
{
	static const char *const labels[VR_FBT_OPTIONS_ITEMS] = {
		"Full Body Tracking", "Hip", "Left Foot", "Right Foot", "Saved Profile",
		"Begin Calibration", "Capture Neutral Poses", "Accept Calibration",
		"Cancel Calibration", "Save Selected Profile", "Reset Runtime Profile"
	};
	vr_input_fbt_calibration_status_t calibration;
	char value[64];
	const int previous_cursor = vr_options_fbt_cursor;
	for (int item = 0; item < VR_FBT_OPTIONS_ITEMS; ++item)
		M_Print (cbx, MENU_LABEL_X, top + item * CHARACTER_SIZE, labels[item]);
	M_Mouse_UpdateListCursor (&vr_options_fbt_cursor, MENU_CURSOR_X, 320,
		top, CHARACTER_SIZE, VR_FBT_OPTIONS_ITEMS, 0);
	if (previous_cursor != vr_options_fbt_cursor &&
		vr_options_fbt_cursor == VR_FBT_OPT_PROFILE)
		M_VROptions_RefreshFBTProfiles ();
	M_DrawCheckbox (cbx, MENU_VALUE_X, top +
		CHARACTER_SIZE * VR_FBT_OPT_ENABLED, vr_fbt_enabled.value != 0.0f);
	M_VROptions_FormatFBTRole (VR_FBT_ROLE_HIP, value, sizeof (value));
	M_Print (cbx, 144, top + CHARACTER_SIZE * VR_FBT_OPT_HIP, value);
	M_VROptions_FormatFBTRole (VR_FBT_ROLE_LEFT_FOOT, value, sizeof (value));
	M_Print (cbx, 144, top + CHARACTER_SIZE * VR_FBT_OPT_LEFT_FOOT, value);
	M_VROptions_FormatFBTRole (VR_FBT_ROLE_RIGHT_FOOT, value, sizeof (value));
	M_Print (cbx, 144, top + CHARACTER_SIZE * VR_FBT_OPT_RIGHT_FOOT, value);
	if (vr_options_fbt_profile_count > 0)
	{
		const qboolean active = VR_InputFBTGetCalibrationStatus (&calibration) &&
			calibration.state == VR_INPUT_FBT_CALIBRATION_IDLE &&
			calibration.profile_valid &&
			!strcmp (calibration.profile_name,
				vr_options_fbt_profiles[vr_options_fbt_profile_cursor]);
		q_snprintf (value, sizeof (value), "%.20s%s",
			vr_options_fbt_profiles[vr_options_fbt_profile_cursor], active ? " *" : "");
	}
	else
		q_strlcpy (value, "No valid profiles", sizeof (value));
	M_Print (cbx, 144, top + CHARACTER_SIZE * VR_FBT_OPT_PROFILE, value);
	Draw_Character (cbx, MENU_CURSOR_X,
		top + vr_options_fbt_cursor * CHARACTER_SIZE,
		12 + ((int)(realtime * 4) & 1));

	if (VR_InputFBTGetCalibrationStatus (&calibration))
	{
		static const char *const stages[] = {
			"idle", "ready", "capturing", "preview"
		};
		const int state = CLAMP (0, (int)calibration.state,
			VR_INPUT_FBT_CALIBRATION_PREVIEW);
		q_snprintf (value, sizeof (value), "Calibration: %s", stages[state]);
		M_Print (cbx, MENU_LABEL_X, top + VR_FBT_OPTIONS_ITEMS * CHARACTER_SIZE, value);
		if (calibration.profile_name[0])
		{
			q_snprintf (value, sizeof (value), "Name: %.24s", calibration.profile_name);
			M_Print (cbx, MENU_LABEL_X, top +
				(VR_FBT_OPTIONS_ITEMS + 1) * CHARACTER_SIZE, value);
		}
		if (calibration.state == VR_INPUT_FBT_CALIBRATION_CAPTURING)
		{
			static const char *const role_labels[VR_FBT_ROLE_COUNT] = {"H", "L", "R"};
			q_snprintf (value, sizeof (value), "Samples");
			for (int role = 0; role < VR_FBT_ROLE_COUNT; ++role)
			{
				if (calibration.required_role_mask & VR_FBT_PROFILE_ROLE_BIT (role))
				{
					size_t used = strlen (value);
					q_snprintf (value + used, sizeof (value) - used, " %s:%u/30",
						role_labels[role], calibration.accepted[role]);
				}
			}
			M_Print (cbx, 16, top +
				(VR_FBT_OPTIONS_ITEMS + 2) * CHARACTER_SIZE, value);
		}
		else if (calibration.state == VR_INPUT_FBT_CALIBRATION_IDLE &&
			!calibration.profile_valid)
			M_Print (cbx, MENU_LABEL_X, top +
				(VR_FBT_OPTIONS_ITEMS + 1) * CHARACTER_SIZE, "No selected profile");
	}
	M_Print (cbx, 16, top + (VR_FBT_OPTIONS_ITEMS + 3) * CHARACTER_SIZE,
		"Enter loads; arrows choose; roles cycle");
	if (vr_options_fbt_profiles_skipped || vr_options_fbt_profiles_truncated)
	{
		if (vr_options_fbt_profiles_skipped && vr_options_fbt_profiles_truncated)
			q_snprintf (value, sizeof (value), "Skipped %d; list truncated",
				vr_options_fbt_profiles_skipped);
		else if (vr_options_fbt_profiles_skipped)
			q_snprintf (value, sizeof (value), "Skipped %d invalid/unavailable",
				vr_options_fbt_profiles_skipped);
		else
			q_strlcpy (value, "Profile list truncated", sizeof (value));
		M_Print (cbx, 16, top + (VR_FBT_OPTIONS_ITEMS + 4) * CHARACTER_SIZE, value);
	}
	if (vr_options_fbt_profile_count > 0)
	{
		const qboolean active = VR_InputFBTGetCalibrationStatus (&calibration) &&
			calibration.state == VR_INPUT_FBT_CALIBRATION_IDLE &&
			calibration.profile_valid &&
			!strcmp (calibration.profile_name,
				vr_options_fbt_profiles[vr_options_fbt_profile_cursor]);
		q_snprintf (value, sizeof (value), "%s%s",
			vr_options_fbt_profiles[vr_options_fbt_profile_cursor], active ? " *" : "");
		M_Print (cbx, 16, top + (VR_FBT_OPTIONS_ITEMS + 5) * CHARACTER_SIZE, value);
	}
}

static void M_VROptions_GameplayAdjust (int dir)
{
	cvar_t *var;
	float current, next;

	if (vr_options_gameplay_cursor == VR_GAMEPLAY_JOYSTICK_SETUP)
	{
		if (dir > 0)
		{
			S_LocalSound ("misc/menu3.wav");
			vr_options_joystick_page = true;
		}
		return;
	}
	if (vr_options_gameplay_cursor == VR_GAMEPLAY_ACTIONS_SETUP)
	{
		if (dir > 0)
		{
			S_LocalSound ("misc/menu3.wav");
			vr_options_gameplay_actions_page = true;
		}
		return;
	}
	var = Cvar_FindVar (vr_gameplay_cvars[vr_options_gameplay_cursor]);
	if (!var)
		return;
	/* A remote server owns this movement rule; changing a local archive cvar
	 * while connected there would leave the player's actual motion unchanged. */
	if (vr_options_gameplay_cursor == VR_GAMEPLAY_INSTANT_STOP &&
		cls.state == ca_connected && !sv.active)
		return;
	S_LocalSound ("misc/menu3.wav");
	current = var->value;
	switch (vr_options_gameplay_cursor)
	{
	case VR_GAMEPLAY_LEFT_HANDED:
	case VR_GAMEPLAY_180_TURN:
	case VR_GAMEPLAY_IMMERSIVE_MELEE:
	case VR_GAMEPLAY_WEAPON_COLLISION:
	case VR_GAMEPLAY_VRIK:
	case VR_GAMEPLAY_INSTANT_STOP:
		next = !isfinite (current) || current == 0.0f ? 1.0f : 0.0f;
		break;
	case VR_GAMEPLAY_AIM_MODE:
		next = CLAMP (1, (int)M_VROptions_ClampFinite (current, 7.0f, 1.0f, 7.0f) + dir, 7);
		break;
	case VR_GAMEPLAY_AIM_DEADZONE:
		next = CLAMP (0.0f, M_VROptions_ClampFinite (current, 30.0f, 0.0f, 180.0f) + dir * 5.0f, 180.0f);
		break;
	case VR_GAMEPLAY_WORLD_SCALE:
		/* A zero scale is not usable by the tracked-view conversion. */
		next = CLAMP (0.05f, roundf ((M_VROptions_ClampFinite (current, 1.0f, 0.05f, 2.0f) + dir * 0.05f) * 20.0f) / 20.0f, 2.0f);
		break;
	case VR_GAMEPLAY_FLOOR_OFFSET:
		next = CLAMP (-200.0f, M_VROptions_ClampFinite (current, -16.0f, -200.0f, 200.0f) + dir * 2.5f, 200.0f);
		break;
	case VR_GAMEPLAY_MOVEMENT_MODE:
		next = CLAMP (0, (int)M_VROptions_ClampFinite (current, 0.0f, 0.0f, 2.0f) + dir, 2);
		break;
	case VR_GAMEPLAY_SNAP_TURN:
		next = CLAMP (0, (int)M_VROptions_ClampFinite (current, 0.0f, 0.0f, 90.0f) + dir * 45, 90);
		break;
	case VR_GAMEPLAY_TURN_SPEED:
		next = CLAMP (0.0f, M_VROptions_ClampFinite (current, 2.0f, 0.0f, 10.0f) + dir * 0.25f, 10.0f);
		break;
	default:
		return;
	}
	Cvar_SetValueQuick (var, next);
}

static void M_VROptions_GameplayActionsActivate (void)
{
	S_LocalSound ("misc/menu3.wav");
	Cbuf_AddText (vr_gameplay_action_commands[vr_options_gameplay_actions_cursor]);
}

static void M_VROptions_GameplayActionsKey (int key)
{
	switch (key)
	{
	case K_MOUSE2:
	case K_ESCAPE:
	case K_BBUTTON:
		vr_options_gameplay_actions_page = false;
		break;
	case K_MOUSE1:
	case K_ENTER:
	case K_KP_ENTER:
	case K_ABUTTON:
	case K_LEFTARROW:
	case K_RIGHTARROW:
		M_VROptions_GameplayActionsActivate ();
		break;
	case K_UPARROW:
		S_LocalSound ("misc/menu1.wav");
		vr_options_gameplay_actions_cursor = (vr_options_gameplay_actions_cursor +
			VR_GAMEPLAY_ACTION_ITEMS - 1) % VR_GAMEPLAY_ACTION_ITEMS;
		break;
	case K_DOWNARROW:
		S_LocalSound ("misc/menu1.wav");
		vr_options_gameplay_actions_cursor = (vr_options_gameplay_actions_cursor + 1) %
			VR_GAMEPLAY_ACTION_ITEMS;
		break;
	}
}

static void M_VROptions_GameplayActionsDraw (cb_context_t *cbx, int top)
{
	static const char *const labels[VR_GAMEPLAY_ACTION_ITEMS] = {
		"Give all weapons", "God Mode", "No Clip Mode", "Fly Mode"
	};
	for (int item = 0; item < VR_GAMEPLAY_ACTION_ITEMS; ++item)
	{
		const int y = top + item * CHARACTER_SIZE;
		M_Print (cbx, MENU_LABEL_X, y, labels[item]);
		M_Print (cbx, MENU_VALUE_X, y,
			item == VR_GAMEPLAY_ACTION_IMPULSE9 ? "Run" : "Toggle");
	}
	M_Mouse_UpdateListCursor (&vr_options_gameplay_actions_cursor, MENU_CURSOR_X, 320,
		top, CHARACTER_SIZE, VR_GAMEPLAY_ACTION_ITEMS, 0);
	Draw_Character (cbx, MENU_CURSOR_X,
		top + vr_options_gameplay_actions_cursor * CHARACTER_SIZE,
		12 + ((int)(realtime * 4) & 1));
}

static void M_VROptions_WeaponAdjust (int dir)
{
	const vr_weapon_option_t *option = &vr_weapon_options[vr_options_weapon_cursor];
	cvar_t *var = Cvar_FindVar (option->name);
	float current, next;

	if (!var)
		return;
	current = M_VROptions_ClampFinite (var->value, option->fallback,
		option->low, option->high);
	next = CLAMP (option->low, current + dir * option->step, option->high);
	S_LocalSound ("misc/menu3.wav");
	Cvar_SetValueQuick (var, next);
}

static void M_VROptions_WeaponKey (int key)
{
	switch (key)
	{
	case K_MOUSE2:
	case K_ESCAPE:
	case K_BBUTTON:
		vr_options_weapon_page = false;
		break;
	case K_MOUSE1:
	case K_ENTER:
	case K_KP_ENTER:
	case K_ABUTTON:
		M_VROptions_WeaponAdjust (1);
		break;
	case K_UPARROW:
		S_LocalSound ("misc/menu1.wav");
		vr_options_weapon_cursor = (vr_options_weapon_cursor +
			VR_WEAPON_OPTIONS_ITEMS - 1) % VR_WEAPON_OPTIONS_ITEMS;
		break;
	case K_DOWNARROW:
		S_LocalSound ("misc/menu1.wav");
		vr_options_weapon_cursor = (vr_options_weapon_cursor + 1) %
			VR_WEAPON_OPTIONS_ITEMS;
		break;
	case K_LEFTARROW:
		M_VROptions_WeaponAdjust (-1);
		break;
	case K_RIGHTARROW:
		M_VROptions_WeaponAdjust (1);
		break;
	}
}

static void M_VROptions_WeaponDraw (cb_context_t *cbx, int top)
{
	for (int item = 0; item < VR_WEAPON_OPTIONS_ITEMS; ++item)
	{
		const vr_weapon_option_t *option = &vr_weapon_options[item];
		const cvar_t *var = Cvar_FindVar (option->name);
		const float value = var && isfinite (var->value) ? var->value : option->fallback;
		const int y = top + item * CHARACTER_SIZE;

		M_Print (cbx, MENU_LABEL_X, y, option->label);
		M_Print (cbx, MENU_VALUE_X, y, item == 0 ?
			VR_WeaponCalibrationPresetName () : va ("%.4f", value));
	}
	M_Mouse_UpdateListCursor (&vr_options_weapon_cursor, MENU_CURSOR_X, 320,
		top, CHARACTER_SIZE, VR_WEAPON_OPTIONS_ITEMS, 0);
	Draw_Character (cbx, MENU_CURSOR_X, top + vr_options_weapon_cursor * CHARACTER_SIZE,
		12 + ((int)(realtime * 4) & 1));
}

static void M_VROptions_GameplayKey (int key)
{
	switch (key)
	{
	case K_MOUSE2:
	case K_ESCAPE:
	case K_BBUTTON:
		vr_options_gameplay_page = false;
		break;
	case K_MOUSE1:
	case K_ENTER:
	case K_KP_ENTER:
	case K_ABUTTON:
		M_VROptions_GameplayAdjust (1);
		break;
	case K_UPARROW:
		S_LocalSound ("misc/menu1.wav");
		vr_options_gameplay_cursor = (vr_options_gameplay_cursor + VR_GAMEPLAY_ITEMS - 1) % VR_GAMEPLAY_ITEMS;
		break;
	case K_DOWNARROW:
		S_LocalSound ("misc/menu1.wav");
		vr_options_gameplay_cursor = (vr_options_gameplay_cursor + 1) % VR_GAMEPLAY_ITEMS;
		break;
	case K_LEFTARROW:
		M_VROptions_GameplayAdjust (-1);
		break;
	case K_RIGHTARROW:
		M_VROptions_GameplayAdjust (1);
		break;
	}
}

static void M_VROptions_GameplayDraw (cb_context_t *cbx, int top)
{
	static const char *const labels[VR_GAMEPLAY_ITEMS] = {
		"Left Handed", "Aim Mode", "Aim Deadzone", "World Scale",
		"Floor Offset", "Move Direction", "Turn Mode", "Turn Speed",
		"180 Snap Turn", "Immersive Melee", "Weapon Collision", "Player VRIK",
		"Instant Stop",
		"Joystick Tuning", "Gameplay Actions"
	};
	static const char *const aim_modes[] = {
		"Head yaw", "Head yaw+P", "Mouse yaw", "Mouse yaw+P",
		"Blended", "Blend/no P", "Controller"
	};
	static const char *const movement_modes[] = {"Follow head", "Follow hand", "Raw input"};
	for (int item = 0; item < VR_GAMEPLAY_ITEMS; ++item)
	{
		const cvar_t *var = item >= VR_GAMEPLAY_JOYSTICK_SETUP ? NULL :
			Cvar_FindVar (vr_gameplay_cvars[item]);
		const float value = var && isfinite (var->value) ? var->value : 0.0f;
		const int y = top + item * CHARACTER_SIZE;
		M_Print (cbx, MENU_LABEL_X, y, labels[item]);
		switch (item)
		{
		case VR_GAMEPLAY_LEFT_HANDED:
		case VR_GAMEPLAY_180_TURN:
		case VR_GAMEPLAY_IMMERSIVE_MELEE:
		case VR_GAMEPLAY_WEAPON_COLLISION:
		case VR_GAMEPLAY_VRIK:
			M_DrawCheckbox (cbx, MENU_VALUE_X, y, value != 0.0f);
			break;
		case VR_GAMEPLAY_INSTANT_STOP:
			if (cls.state == ca_connected && !sv.active)
				M_Print (cbx, MENU_VALUE_X, y, "server only");
			else
				M_DrawCheckbox (cbx, MENU_VALUE_X, y, value != 0.0f);
			break;
		case VR_GAMEPLAY_AIM_MODE:
			M_Print (cbx, MENU_VALUE_X, y, aim_modes[(int)CLAMP (1.0f, value, 7.0f) - 1]);
			break;
		case VR_GAMEPLAY_AIM_DEADZONE:
			M_Print (cbx, MENU_VALUE_X, y, value <= 0.0f ? "off" : va ("%.0f deg", value));
			break;
		case VR_GAMEPLAY_WORLD_SCALE:
			M_Print (cbx, MENU_VALUE_X, y, va ("%.2f", value));
			break;
		case VR_GAMEPLAY_FLOOR_OFFSET:
			M_Print (cbx, MENU_VALUE_X, y, va ("%.1f units", value));
			break;
		case VR_GAMEPLAY_MOVEMENT_MODE:
			M_Print (cbx, MENU_VALUE_X, y, movement_modes[(int)CLAMP (0.0f, value, 2.0f)]);
			break;
		case VR_GAMEPLAY_SNAP_TURN:
			M_Print (cbx, MENU_VALUE_X, y, value <= 0.0f ? "Smooth" : va ("%.0f deg", value));
			break;
		case VR_GAMEPLAY_TURN_SPEED:
			M_Print (cbx, MENU_VALUE_X, y, va ("%.2f", value));
			break;
		case VR_GAMEPLAY_JOYSTICK_SETUP:
		case VR_GAMEPLAY_ACTIONS_SETUP:
			M_Print (cbx, MENU_VALUE_X, y, "Open");
			break;
		}
	}
	M_Mouse_UpdateListCursor (&vr_options_gameplay_cursor, MENU_CURSOR_X, 320,
		top, CHARACTER_SIZE, VR_GAMEPLAY_ITEMS, 0);
	Draw_Character (cbx, MENU_CURSOR_X, top + vr_options_gameplay_cursor * CHARACTER_SIZE,
		12 + ((int)(realtime * 4) & 1));
}

static void M_VROptions_JoystickAdjust (int dir)
{
	cvar_t *var = Cvar_FindVar (vr_joystick_cvars[vr_options_joystick_cursor]);
	float current, next;

	if (!var)
		return;
	current = var->value;
	switch (vr_options_joystick_cursor)
	{
	case VR_JOYSTICK_DEADZONE:
		next = CLAMP (0.0f, M_VROptions_ClampFinite (current, 0.25f, 0.0f, 0.5f) + dir * 0.05f, 0.5f);
		break;
	case VR_JOYSTICK_EXPONENT:
		next = CLAMP (0.25f, M_VROptions_ClampFinite (current, 1.0f, 0.25f, 4.0f) + dir * 0.1f, 4.0f);
		break;
	case VR_JOYSTICK_TRUNCATE:
		next = !isfinite (current) || current == 0.0f ? 1.0f : 0.0f;
		break;
	case VR_JOYSTICK_MOVE_SPEED:
	case VR_JOYSTICK_YAW_MULTIPLIER:
		next = CLAMP (0.0f, M_VROptions_ClampFinite (current, 1.0f, 0.0f, 4.0f) + dir * 0.1f, 4.0f);
		break;
	case VR_JOYSTICK_MENU_DEADZONE:
		next = CLAMP (0.0f, M_VROptions_ClampFinite (current, 0.25f, 0.0f, 0.45f) + dir * 0.05f, 0.45f);
		break;
	default:
		return;
	}
	S_LocalSound ("misc/menu3.wav");
	Cvar_SetValueQuick (var, next);
}

static void M_VROptions_JoystickKey (int key)
{
	switch (key)
	{
	case K_MOUSE2:
	case K_ESCAPE:
	case K_BBUTTON:
		vr_options_joystick_page = false;
		break;
	case K_MOUSE1:
	case K_ENTER:
	case K_KP_ENTER:
	case K_ABUTTON:
		M_VROptions_JoystickAdjust (1);
		break;
	case K_UPARROW:
		S_LocalSound ("misc/menu1.wav");
		vr_options_joystick_cursor = (vr_options_joystick_cursor + VR_JOYSTICK_ITEMS - 1) % VR_JOYSTICK_ITEMS;
		break;
	case K_DOWNARROW:
		S_LocalSound ("misc/menu1.wav");
		vr_options_joystick_cursor = (vr_options_joystick_cursor + 1) % VR_JOYSTICK_ITEMS;
		break;
	case K_LEFTARROW:
		M_VROptions_JoystickAdjust (-1);
		break;
	case K_RIGHTARROW:
		M_VROptions_JoystickAdjust (1);
		break;
	}
}

static void M_VROptions_JoystickDraw (cb_context_t *cbx, int top)
{
	static const char *const labels[VR_JOYSTICK_ITEMS] = {
		"Stick Deadzone", "Stick Exponent", "Truncate Deadzone",
		"Move Speed", "Turn Multiplier", "Menu Deadzone Add"
	};
	static const float fallbacks[VR_JOYSTICK_ITEMS] = {0.25f, 1.0f, 1.0f, 1.0f, 1.0f, 0.25f};

	for (int item = 0; item < VR_JOYSTICK_ITEMS; ++item)
	{
		const cvar_t *var = Cvar_FindVar (vr_joystick_cvars[item]);
		const float value = var && isfinite (var->value) ? var->value : fallbacks[item];
		const int y = top + item * CHARACTER_SIZE;
		M_Print (cbx, MENU_LABEL_X, y, labels[item]);
		switch (item)
		{
		case VR_JOYSTICK_DEADZONE:
		case VR_JOYSTICK_MENU_DEADZONE:
			M_Print (cbx, MENU_VALUE_X, y, va ("%.0f%%", value * 100.0f));
			break;
		case VR_JOYSTICK_EXPONENT:
			M_Print (cbx, MENU_VALUE_X, y, va ("%.2f", value));
			break;
		case VR_JOYSTICK_TRUNCATE:
			M_DrawCheckbox (cbx, MENU_VALUE_X, y, value != 0.0f);
			break;
		case VR_JOYSTICK_MOVE_SPEED:
		case VR_JOYSTICK_YAW_MULTIPLIER:
			M_Print (cbx, MENU_VALUE_X, y, va ("%.1fx", value));
			break;
		}
	}
	M_Mouse_UpdateListCursor (&vr_options_joystick_cursor, MENU_CURSOR_X, 320,
		top, CHARACTER_SIZE, VR_JOYSTICK_ITEMS, 0);
	Draw_Character (cbx, MENU_CURSOR_X, top + vr_options_joystick_cursor * CHARACTER_SIZE,
		12 + ((int)(realtime * 4) & 1));
}

static void M_VROptions_Adjust (int dir)
{
	if (dir)
		S_LocalSound ("misc/menu3.wav");

	switch (vr_options_cursor)
	{
	case VR_OPT_FOVEATION:
	{
		int mode = VRF_RequestedMode (vr_foveation.value);
		mode = (mode + (dir > 0 ? 1 : 2)) % 3;
		Cvar_SetValueQuick (&vr_foveation, (float)mode);
		break;
	}
	case VR_OPT_MIRROR:
	{
		const int mode = isfinite (vr_mirror.value) && vr_mirror.value >= 0.0f &&
			vr_mirror.value <= 2.0f ? (int)vr_mirror.value : 1;
		Cvar_SetValueQuick (&vr_mirror, (float)((mode + (dir > 0 ? 1 : 2)) % 3));
		break;
	}
	case VR_OPT_HIDDEN_AREA:
		Cvar_SetValueQuick (&vr_hidden_area, vr_hidden_area.value == 0 ? 1 : 0);
		break;
	case VR_OPT_HAPTICS:
		Cvar_SetValueQuick (&vr_haptic, vr_haptic.value == 0 ? 1 : 0);
		break;
	case VR_OPT_MICROPHONE:
		Voice_SetVRTransmitEnabled (!Voice_VRTransmitEnabled ());
		break;
	case VR_OPT_VOICE_CHAT:
		if (dir > 0)
			M_Menu_VoiceOptions_f ();
		break;
	case VR_OPT_GORILLA:
		Cvar_SetValueQuick (&vr_gorilla, vr_gorilla.value == 0 ? 1 : 0);
		break;
	case VR_OPT_MENU_SCALE:
	{
		const float current = isfinite (vr_menu_scale.value) ? vr_menu_scale.value : 0.13f;
		Cvar_SetValueQuick (&vr_menu_scale, CLAMP (0.05f, roundf ((current + dir * 0.01f) * 100.0f) / 100.0f, 0.60f));
		break;
	}
	case VR_OPT_HUD_SCALE:
	{
		const float current = isfinite (vr_hud_scale.value) ? vr_hud_scale.value : 0.025f;
		Cvar_SetValueQuick (&vr_hud_scale, CLAMP (0.01f, roundf ((current + dir * 0.005f) * 200.0f) / 200.0f, 0.1f));
		break;
	}
	case VR_OPT_HUD_HAND:
		Cvar_SetValueQuick (&vr_hud_hand, vr_hud_hand.value == 1.0f ? 0.0f : 1.0f);
		break;
	case VR_OPT_MENU_FOLLOW:
	{
		const int mode = isfinite (vr_menu_follow.value) && vr_menu_follow.value >= 0 &&
			vr_menu_follow.value <= 2 ? (int)vr_menu_follow.value : 1;
		Cvar_SetValueQuick (&vr_menu_follow, (float)((mode + (dir > 0 ? 1 : 2)) % 3));
		break;
	}
	case VR_OPT_WEAPON_MENU_MODE:
	{
		const int mode = isfinite (vr_weaponmenu_mode.value) &&
			vr_weaponmenu_mode.value >= 0.0f && vr_weaponmenu_mode.value < 2.0f ?
			(int)vr_weaponmenu_mode.value : 0;
		Cvar_SetValueQuick (&vr_weaponmenu_mode, (float)(mode == 0 ? 1 : 0));
		break;
	}
	case VR_OPT_CROSSHAIR_MODE:
	{
		const int mode = M_VROptions_CrosshairMode ();
		Cvar_SetValueQuick (&vr_crosshair, (float)((mode + (dir > 0 ? 1 : 2)) % 3));
		break;
	}
	case VR_OPT_CROSSHAIR_DEPTH:
	{
		const float current = M_VROptions_ClampFinite (vr_crosshair_depth.value, 0.0f, 0.0f, 4096.0f);
		Cvar_SetValueQuick (&vr_crosshair_depth, CLAMP (0.0f, roundf ((current + dir * 0.5f) * 2.0f) / 2.0f, 4096.0f));
		break;
	}
	case VR_OPT_CROSSHAIR_SIZE:
	{
		const float current = M_VROptions_ClampFinite (vr_crosshair_size.value, 3.0f, 0.0f, 32.0f);
		Cvar_SetValueQuick (&vr_crosshair_size, CLAMP (0.0f, current + dir, 32.0f));
		break;
	}
	case VR_OPT_CROSSHAIR_OPACITY:
	{
		const float current = M_VROptions_ClampFinite (vr_crosshair_alpha.value, 0.25f, 0.0f, 1.0f);
		Cvar_SetValueQuick (&vr_crosshair_alpha, CLAMP (0.0f, roundf ((current + dir * 0.05f) * 20.0f) / 20.0f, 1.0f));
		break;
	}
	case VR_OPT_CROSSHAIR_OFFSET:
	{
		const float current = M_VROptions_ClampFinite (vr_crosshairy.value, 0.0f, -10.0f, 10.0f);
		Cvar_SetValueQuick (&vr_crosshairy, CLAMP (-10.0f, roundf ((current + dir * 0.05f) * 20.0f) / 20.0f, 10.0f));
		break;
	}
	case VR_OPT_WEAPON_SETUP:
		if (dir > 0)
			vr_options_weapon_page = true;
		break;
	case VR_OPT_GAMEPLAY_SETUP:
		if (dir > 0)
			vr_options_gameplay_page = true;
		break;
	case VR_OPT_FBT_SETUP:
		if (dir > 0)
		{
			M_VROptions_RefreshFBTProfiles ();
			vr_options_fbt_page = true;
		}
		break;
	}
}

static void M_VROptions_Key (int key)
{
	if (vr_options_weapon_page)
	{
		M_VROptions_WeaponKey (key);
		return;
	}
	if (vr_options_joystick_page)
	{
		M_VROptions_JoystickKey (key);
		return;
	}
	if (vr_options_gameplay_actions_page)
	{
		M_VROptions_GameplayActionsKey (key);
		return;
	}
	if (vr_options_gameplay_page)
	{
		M_VROptions_GameplayKey (key);
		return;
	}
	if (vr_options_fbt_page)
	{
		M_VROptions_FBTKey (key);
		return;
	}
	switch (key)
	{
	case K_MOUSE2:
	case K_ESCAPE:
	case K_BBUTTON:
		M_Menu_Options_f ();
		break;

	case K_MOUSE1:
	case K_ENTER:
	case K_KP_ENTER:
	case K_ABUTTON:
		m_entersound = true;
		M_VROptions_Adjust (1);
		break;

	case K_UPARROW:
		S_LocalSound ("misc/menu1.wav");
		vr_options_cursor = (vr_options_cursor + VR_OPTIONS_ITEMS - 1) % VR_OPTIONS_ITEMS;
		break;

	case K_DOWNARROW:
		S_LocalSound ("misc/menu1.wav");
		vr_options_cursor = (vr_options_cursor + 1) % VR_OPTIONS_ITEMS;
		break;

	case K_LEFTARROW:
		M_VROptions_Adjust (-1);
		break;

	case K_RIGHTARROW:
		M_VROptions_Adjust (1);
		break;
	}
}

static void M_VROptions_FoveationValue (char *text, size_t text_size)
{
	static const char *const requests[] = {"off", "fixed", "eye"};
	const int requested = VRF_RequestedMode (vr_foveation.value);
	const qboolean configured = vulkan_globals.stereo_active &&
		(vulkan_globals.openxr_fragment_shading_rate_active || vulkan_globals.openxr_fragment_density_map_active);
	/* Menus render at full rate; report the last gameplay frame instead. */
	const char *status = GL_OpenXRFoveationStatus ();
	const char *now = !configured ? "unsupported" :
		!strcmp (status, "active") ? "on" : !strcmp (status, "off") ? "off" : "no gaze";
	if (requested == VRF_MODE_OFF)
		q_strlcpy (text, "off", text_size);
	else
		q_snprintf (text, text_size, "%s (%s)", requests[requested], now);
}

static void M_VROptions_Draw (cb_context_t *cbx)
{
	static const char *const mirror_modes[] = {"off", "left eye", "right eye"};
	static const char *const follow_modes[] = {"fixed", "follow", "head locked"};
	static const char *const crosshair_modes[] = {"off", "point", "line"};
	qpic_t *p;
	const int top = MENU_TOP;
	const int mirror = isfinite (vr_mirror.value) && vr_mirror.value >= 0.0f &&
		vr_mirror.value <= 2.0f ? (int)vr_mirror.value : 1;
	const int follow = isfinite (vr_menu_follow.value) && vr_menu_follow.value >= 0 &&
		vr_menu_follow.value <= 2 ? (int)vr_menu_follow.value : 1;
	const int weapon_menu_mode = isfinite (vr_weaponmenu_mode.value) &&
		vr_weaponmenu_mode.value >= 0.0f && vr_weaponmenu_mode.value < 2.0f ?
		(int)vr_weaponmenu_mode.value : 0;
	const float crosshair_depth = M_VROptions_ClampFinite (vr_crosshair_depth.value, 0.0f, 0.0f, 4096.0f);
	const float crosshair_pixel_size = M_VROptions_ClampFinite (vr_crosshair_size.value, 3.0f, 0.0f, 32.0f);
	const float crosshair_opacity = M_VROptions_ClampFinite (vr_crosshair_alpha.value, 0.25f, 0.0f, 1.0f);
	const float crosshair_offset = M_VROptions_ClampFinite (vr_crosshairy.value, 0.0f, -10.0f, 10.0f);

	M_DrawTransPic (cbx, 16, 4, Draw_CachePic ("gfx/qplaque.lmp"));
	p = Draw_CachePic ("gfx/p_option.lmp");
	M_DrawPic (cbx, (320 - p->width) / 2, 4, p);
	if (vr_options_weapon_page)
	{
		M_VROptions_WeaponDraw (cbx, top);
		return;
	}
	if (vr_options_joystick_page)
	{
		M_VROptions_JoystickDraw (cbx, top);
		return;
	}
	if (vr_options_gameplay_actions_page)
	{
		M_VROptions_GameplayActionsDraw (cbx, top);
		return;
	}
	if (vr_options_gameplay_page)
	{
		M_VROptions_GameplayDraw (cbx, top);
		return;
	}
	if (vr_options_fbt_page)
	{
		M_VROptions_FBTDraw (cbx, top);
		return;
	}

	char foveation_value[32];
	M_VROptions_FoveationValue (foveation_value, sizeof (foveation_value));
	M_Print (cbx, MENU_LABEL_X, top + CHARACTER_SIZE * VR_OPT_FOVEATION, "Foveation");
	M_Print (cbx, MENU_VALUE_X - 2 * CHARACTER_SIZE, top + CHARACTER_SIZE * VR_OPT_FOVEATION, foveation_value);
	M_Print (cbx, MENU_LABEL_X, top + CHARACTER_SIZE * VR_OPT_MIRROR, "Desktop Mirror");
	M_Print (cbx, MENU_VALUE_X, top + CHARACTER_SIZE * VR_OPT_MIRROR, mirror_modes[mirror]);

	M_Print (cbx, MENU_LABEL_X, top + CHARACTER_SIZE * VR_OPT_HIDDEN_AREA, "Hidden Area Mask");
	M_DrawCheckbox (cbx, MENU_VALUE_X, top + CHARACTER_SIZE * VR_OPT_HIDDEN_AREA, vr_hidden_area.value != 0);

	M_Print (cbx, MENU_LABEL_X, top + CHARACTER_SIZE * VR_OPT_HAPTICS, "Haptics");
	M_DrawCheckbox (cbx, MENU_VALUE_X, top + CHARACTER_SIZE * VR_OPT_HAPTICS, vr_haptic.value != 0);

	M_Print (cbx, MENU_LABEL_X, top + CHARACTER_SIZE * VR_OPT_MICROPHONE, "Microphone");
#ifdef USE_VOICECHAT
	M_DrawCheckbox (cbx, MENU_VALUE_X, top + CHARACTER_SIZE * VR_OPT_MICROPHONE,
		Voice_VRTransmitEnabled ());
#else
	M_Print (cbx, MENU_VALUE_X, top + CHARACTER_SIZE * VR_OPT_MICROPHONE, "unavailable");
#endif

	M_Print (cbx, MENU_LABEL_X, top + CHARACTER_SIZE * VR_OPT_VOICE_CHAT, "Voice Chat");
	M_Print (cbx, MENU_VALUE_X, top + CHARACTER_SIZE * VR_OPT_VOICE_CHAT, "Open");

	M_Print (cbx, MENU_LABEL_X, top + CHARACTER_SIZE * VR_OPT_GORILLA, "Gorilla Movement");
	/* Opted in, but this server keeps players on ordinary movement. */
	if (vr_gorilla.value != 0 && cls.state == ca_connected && cls.signon == SIGNONS &&
		(!cl.vr_gorilla_supported || !cl.vr_gorilla_allowed))
		M_Print (cbx, MENU_VALUE_X, top + CHARACTER_SIZE * VR_OPT_GORILLA, "server off");
	else
		M_DrawCheckbox (cbx, MENU_VALUE_X, top + CHARACTER_SIZE * VR_OPT_GORILLA, vr_gorilla.value != 0);

	M_Print (cbx, MENU_LABEL_X, top + CHARACTER_SIZE * VR_OPT_MENU_SCALE, "Menu Scale");
	M_Print (cbx, MENU_VALUE_X, top + CHARACTER_SIZE * VR_OPT_MENU_SCALE, va ("%.2f", vr_menu_scale.value));

	M_Print (cbx, MENU_LABEL_X, top + CHARACTER_SIZE * VR_OPT_HUD_SCALE, "HUD Scale");
	M_Print (cbx, MENU_VALUE_X, top + CHARACTER_SIZE * VR_OPT_HUD_SCALE, va ("%.3f", vr_hud_scale.value));

	M_Print (cbx, MENU_LABEL_X, top + CHARACTER_SIZE * VR_OPT_HUD_HAND, "HUD Hand");
	M_Print (cbx, MENU_VALUE_X, top + CHARACTER_SIZE * VR_OPT_HUD_HAND,
		vr_hud_hand.value == 1.0f ? "Other Hand" : "Weapon Hand");

	M_Print (cbx, MENU_LABEL_X, top + CHARACTER_SIZE * VR_OPT_MENU_FOLLOW, "Menu Follow");
	M_Print (cbx, MENU_VALUE_X, top + CHARACTER_SIZE * VR_OPT_MENU_FOLLOW, follow_modes[follow]);

	M_Print (cbx, MENU_LABEL_X, top + CHARACTER_SIZE * VR_OPT_WEAPON_MENU_MODE, "Weapon Wheel Mode");
	M_Print (cbx, MENU_VALUE_X, top + CHARACTER_SIZE * VR_OPT_WEAPON_MENU_MODE,
		weapon_menu_mode == 0 ? "Playspace" : "View");

	M_Print (cbx, MENU_LABEL_X, top + CHARACTER_SIZE * VR_OPT_CROSSHAIR_MODE, "Crosshair Mode");
	M_Print (cbx, MENU_VALUE_X, top + CHARACTER_SIZE * VR_OPT_CROSSHAIR_MODE, crosshair_modes[M_VROptions_CrosshairMode ()]);

	M_Print (cbx, MENU_LABEL_X, top + CHARACTER_SIZE * VR_OPT_CROSSHAIR_DEPTH, "Dot Range");
	M_Print (cbx, MENU_VALUE_X, top + CHARACTER_SIZE * VR_OPT_CROSSHAIR_DEPTH,
		crosshair_depth == 0.0f ? "auto" : va ("max %.1f m", crosshair_depth));
	if (vr_options_cursor == VR_OPT_CROSSHAIR_DEPTH)
		M_PrintWhite (cbx, 16, top + CHARACTER_SIZE * VR_OPTIONS_ITEMS,
			"0 auto; >0 max metres; misses hide");

	M_Print (cbx, MENU_LABEL_X, top + CHARACTER_SIZE * VR_OPT_CROSSHAIR_SIZE, "Crosshair Size");
	M_Print (cbx, MENU_VALUE_X, top + CHARACTER_SIZE * VR_OPT_CROSSHAIR_SIZE, va ("%.1f px", crosshair_pixel_size));

	M_Print (cbx, MENU_LABEL_X, top + CHARACTER_SIZE * VR_OPT_CROSSHAIR_OPACITY, "Crosshair Opacity");
	M_Print (cbx, MENU_VALUE_X, top + CHARACTER_SIZE * VR_OPT_CROSSHAIR_OPACITY, va ("%.2f", crosshair_opacity));

	M_Print (cbx, MENU_LABEL_X, top + CHARACTER_SIZE * VR_OPT_CROSSHAIR_OFFSET, "Crosshair Offset");
	M_Print (cbx, MENU_VALUE_X, top + CHARACTER_SIZE * VR_OPT_CROSSHAIR_OFFSET, va ("%.2f", crosshair_offset));

	M_Print (cbx, MENU_LABEL_X, top + CHARACTER_SIZE * VR_OPT_WEAPON_SETUP, "Weapon Setup");
	M_Print (cbx, MENU_VALUE_X, top + CHARACTER_SIZE * VR_OPT_WEAPON_SETUP, "Open");

	M_Print (cbx, MENU_LABEL_X, top + CHARACTER_SIZE * VR_OPT_GAMEPLAY_SETUP, "Gameplay Setup");
	M_Print (cbx, MENU_VALUE_X, top + CHARACTER_SIZE * VR_OPT_GAMEPLAY_SETUP, "Open");

	M_Print (cbx, MENU_LABEL_X, top + CHARACTER_SIZE * VR_OPT_FBT_SETUP, "FBT Setup");
	M_Print (cbx, MENU_VALUE_X, top + CHARACTER_SIZE * VR_OPT_FBT_SETUP, "Open");

	M_Mouse_UpdateListCursor (&vr_options_cursor, MENU_CURSOR_X, 320, top, CHARACTER_SIZE, VR_OPTIONS_ITEMS, 0);
	Draw_Character (cbx, MENU_CURSOR_X, top + vr_options_cursor * CHARACTER_SIZE, 12 + ((int)(realtime * 4) & 1));
}

//=============================================================================
/* OPTIONS MENU */

enum
{
	CONTROLLER_YAW,
	CONTROLLER_PITCH,
	CONTROLLER_INVERT,
	CONTROLLER_SWAP,
	CONTROLLER_WHEEL_AXIS,
	CONTROLLER_ALWAYS_ACTIVE,
	CONTROLLER_LOOK_DEADZONE,
	CONTROLLER_MOVE_DEADZONE,
	CONTROLLER_TRIGGER_DEADZONE,
	CONTROLLER_RUMBLE,
	CONTROLLER_GYRO,
	CONTROLLER_FLICK,
	CONTROLLER_GYRO_MODE,
	CONTROLLER_GYRO_AXIS,
	CONTROLLER_GYRO_YAW,
	CONTROLLER_GYRO_PITCH,
	CONTROLLER_GYRO_NOISE,
	CONTROLLER_CALIBRATE,
	CONTROLLER_RESTORE,
	CONTROLLER_ITEMS
};

static int controller_options_cursor;

static cvar_t *M_ControllerCvar (const char *name)
{
	cvar_t *var = Cvar_FindVar (name);
	if (!var)
		Sys_Error ("M_ControllerCvar: %s not registered", name);
	return var;
}

static void M_Menu_ControllerOptions_f (void)
{
	M_MenuChanged ();
	IN_DeactivateForMenu ();
	key_dest = key_menu;
	m_state = m_controller;
}

static void M_ControllerOptions_Adjust (int dir)
{
	cvar_t *var = NULL;
	float	value = 0.f;
	switch (controller_options_cursor)
	{
	case CONTROLLER_YAW:
		var = M_ControllerCvar ("joy_sensitivity_yaw");
		value = CLAMP (10.f, var->value + dir * 10.f, 500.f);
		break;
	case CONTROLLER_PITCH:
		var = M_ControllerCvar ("joy_sensitivity_pitch");
		value = CLAMP (10.f, var->value + dir * 10.f, 500.f);
		break;
	case CONTROLLER_INVERT:
		var = M_ControllerCvar ("joy_invert");
		value = !var->value;
		break;
	case CONTROLLER_SWAP:
		var = M_ControllerCvar ("joy_swapmovelook");
		value = !var->value;
		break;
	case CONTROLLER_WHEEL_AXIS:
		var = M_ControllerCvar ("joy_wheel_axis");
		value = !var->value;
		break;
	case CONTROLLER_ALWAYS_ACTIVE:
		var = M_ControllerCvar ("joy_always_active");
		value = !var->value;
		break;
	case CONTROLLER_LOOK_DEADZONE:
		var = M_ControllerCvar ("joy_deadzone_look");
		value = CLAMP (0.f, var->value + dir * 0.025f, 0.5f);
		break;
	case CONTROLLER_MOVE_DEADZONE:
		var = M_ControllerCvar ("joy_deadzone_move");
		value = CLAMP (0.f, var->value + dir * 0.025f, 0.5f);
		break;
	case CONTROLLER_TRIGGER_DEADZONE:
		var = M_ControllerCvar ("joy_deadzone_trigger");
		value = CLAMP (0.f, var->value + dir * 0.025f, 0.5f);
		break;
	case CONTROLLER_RUMBLE:
		if (!IN_HasRumble ())
			return;
		var = M_ControllerCvar ("joy_rumble");
		value = CLAMP (0.f, var->value + dir * 0.1f, 1.f);
		break;
	case CONTROLLER_GYRO:
		if (!IN_HasGyro ())
			return;
		var = M_ControllerCvar ("gyro_enable");
		value = !var->value;
		break;
	case CONTROLLER_FLICK:
		if (!IN_HasGyro ())
			return;
		var = M_ControllerCvar ("joy_flick");
		value = !var->value;
		break;
	case CONTROLLER_GYRO_MODE:
		var = M_ControllerCvar ("gyro_mode");
		value = ((int)var->value + dir + 4) % 4;
		break;
	case CONTROLLER_GYRO_AXIS:
		var = M_ControllerCvar ("gyro_turning_axis");
		value = !var->value;
		break;
	case CONTROLLER_GYRO_YAW:
		var = M_ControllerCvar ("gyro_yawsensitivity");
		value = CLAMP (0.1f, var->value + dir * 0.1f, 20.f);
		break;
	case CONTROLLER_GYRO_PITCH:
		var = M_ControllerCvar ("gyro_pitchsensitivity");
		value = CLAMP (0.1f, var->value + dir * 0.1f, 20.f);
		break;
	case CONTROLLER_GYRO_NOISE:
		var = M_ControllerCvar ("gyro_noise_thresh");
		value = CLAMP (0.f, var->value + dir * 0.1f, 10.f);
		break;
	case CONTROLLER_CALIBRATE:
		if (IN_HasGyro ())
			Cbuf_AddText ("gyro_calibrate\n");
		return;
	case CONTROLLER_RESTORE:
		Cbuf_AddText ("joy_defaultbindings\n");
		return;
	}
	Cvar_SetValueQuick (var, value);
}

static void M_ControllerOptions_Key (int key)
{
	switch (key)
	{
	case K_ESCAPE:
	case K_MOUSE2:
	case K_BBUTTON:
		M_Menu_Options_f ();
		break;
	case K_UPARROW:
		controller_options_cursor = (controller_options_cursor + CONTROLLER_ITEMS - 1) % CONTROLLER_ITEMS;
		S_LocalSound ("misc/menu1.wav");
		break;
	case K_DOWNARROW:
		controller_options_cursor = (controller_options_cursor + 1) % CONTROLLER_ITEMS;
		S_LocalSound ("misc/menu1.wav");
		break;
	case K_LEFTARROW:
		M_ControllerOptions_Adjust (-1);
		break;
	case K_RIGHTARROW:
	case K_ENTER:
	case K_KP_ENTER:
	case K_ABUTTON:
	case K_MOUSE1:
		M_ControllerOptions_Adjust (1);
		break;
	}
}

static void M_ControllerOptions_Draw (cb_context_t *cbx)
{
	static const char *const labels[CONTROLLER_ITEMS] = {"Look yaw",	  "Look pitch",		  "Invert pitch", "Swap sticks", "Wheel stick", "Always active", "Look deadzone",
														 "Move deadzone", "Trigger deadzone", "Vibration",	  "Gyro",		 "Flick stick",	  "Gyro button",
														 "Turning axis",  "Gyro yaw",		  "Gyro pitch",	  "Gyro noise",	 "Calibrate gyro", "Restore controls"};
	qpic_t					*p;
	const int				 top = 32;

	M_DrawTransPic (cbx, 16, 4, Draw_CachePic ("gfx/qplaque.lmp"));
	p = Draw_CachePic ("gfx/p_option.lmp");
	M_DrawPic (cbx, (320 - p->width) / 2, 4, p);

	for (int i = 0; i < CONTROLLER_ITEMS; i++)
	{
		const int y = top + i * CHARACTER_SIZE;
		M_Print (cbx, MENU_LABEL_X, y, labels[i]);
		M_Mouse_UpdateCursor (&controller_options_cursor, 56, 320, y, CHARACTER_SIZE, i);
	}

#define VALUE(name) (M_ControllerCvar (name)->value)
	M_Print (cbx, MENU_VALUE_X, top + CONTROLLER_YAW * CHARACTER_SIZE, va ("%.0f", VALUE ("joy_sensitivity_yaw")));
	M_Print (cbx, MENU_VALUE_X, top + CONTROLLER_PITCH * CHARACTER_SIZE, va ("%.0f", VALUE ("joy_sensitivity_pitch")));
	M_DrawCheckbox (cbx, MENU_VALUE_X, top + CONTROLLER_INVERT * CHARACTER_SIZE, VALUE ("joy_invert"));
	M_Print (cbx, MENU_VALUE_X, top + CONTROLLER_SWAP * CHARACTER_SIZE, VALUE ("joy_swapmovelook") ? "Left" : "Right");
	M_Print (cbx, MENU_VALUE_X, top + CONTROLLER_WHEEL_AXIS * CHARACTER_SIZE, VALUE ("joy_wheel_axis") ? "Move" : "Look");
	M_DrawCheckbox (cbx, MENU_VALUE_X, top + CONTROLLER_ALWAYS_ACTIVE * CHARACTER_SIZE, VALUE ("joy_always_active"));
	M_Print (cbx, MENU_VALUE_X, top + CONTROLLER_LOOK_DEADZONE * CHARACTER_SIZE, va ("%.0f%%", VALUE ("joy_deadzone_look") * 100.f));
	M_Print (cbx, MENU_VALUE_X, top + CONTROLLER_MOVE_DEADZONE * CHARACTER_SIZE, va ("%.0f%%", VALUE ("joy_deadzone_move") * 100.f));
	M_Print (cbx, MENU_VALUE_X, top + CONTROLLER_TRIGGER_DEADZONE * CHARACTER_SIZE, va ("%.0f%%", VALUE ("joy_deadzone_trigger") * 100.f));
	if (IN_HasRumble ())
		M_Print (cbx, MENU_VALUE_X, top + CONTROLLER_RUMBLE * CHARACTER_SIZE, va ("%.0f%%", VALUE ("joy_rumble") * 100.f));
	else
		M_Print (cbx, MENU_VALUE_X, top + CONTROLLER_RUMBLE * CHARACTER_SIZE, "N/A");
	if (IN_HasGyro ())
	{
		M_DrawCheckbox (cbx, MENU_VALUE_X, top + CONTROLLER_GYRO * CHARACTER_SIZE, VALUE ("gyro_enable"));
		M_DrawCheckbox (cbx, MENU_VALUE_X, top + CONTROLLER_FLICK * CHARACTER_SIZE, VALUE ("joy_flick"));
	}
	else
	{
		M_Print (cbx, MENU_VALUE_X, top + CONTROLLER_GYRO * CHARACTER_SIZE, "N/A");
		M_Print (cbx, MENU_VALUE_X, top + CONTROLLER_FLICK * CHARACTER_SIZE, "N/A");
	}
	static const char *const modes[] = {"Always", "Hold enable", "Hold disable", "Hold invert"};
	M_Print (cbx, MENU_VALUE_X, top + CONTROLLER_GYRO_MODE * CHARACTER_SIZE, modes[CLAMP (0, (int)VALUE ("gyro_mode"), 3)]);
	M_Print (cbx, MENU_VALUE_X, top + CONTROLLER_GYRO_AXIS * CHARACTER_SIZE, VALUE ("gyro_turning_axis") ? "Roll" : "Yaw");
	M_Print (cbx, MENU_VALUE_X, top + CONTROLLER_GYRO_YAW * CHARACTER_SIZE, va ("%.1f", VALUE ("gyro_yawsensitivity")));
	M_Print (cbx, MENU_VALUE_X, top + CONTROLLER_GYRO_PITCH * CHARACTER_SIZE, va ("%.1f", VALUE ("gyro_pitchsensitivity")));
	M_Print (cbx, MENU_VALUE_X, top + CONTROLLER_GYRO_NOISE * CHARACTER_SIZE, va ("%.1f", VALUE ("gyro_noise_thresh")));
	M_Print (cbx, MENU_VALUE_X, top + CONTROLLER_CALIBRATE * CHARACTER_SIZE, IN_HasGyro () ? "Start" : "N/A");
	M_Print (cbx, MENU_VALUE_X, top + CONTROLLER_RESTORE * CHARACTER_SIZE, "Defaults");
#undef VALUE

	Draw_Character (cbx, MENU_CURSOR_X, top + controller_options_cursor * CHARACTER_SIZE, 12 + ((int)(realtime * 4) & 1));
}

enum
{
	OPT_GAME = 0,
	OPT_CONTROLS,
	OPT_CONTROLLER,
	OPT_VR,
	OPT_VIDEO,
	OPT_GRAPHICS,
	OPT_SOUND,
	OPT_UPDATE,
	OPT_PADDING,
	OPT_DEFAULTS,
	OPTIONS_ITEMS
};

static int options_cursor;

void M_Menu_Options_f (void)
{
	M_MenuChanged ();
	IN_DeactivateForMenu ();
	key_dest = key_menu;
	m_state = m_options;
	if (cl_updatecheck.value)
		GameUpdate_Check (false);
}

static void M_Options_Draw (cb_context_t *cbx)
{
	qpic_t	 *p;
	const int top = 40;
	game_update_info_t update;

	M_DrawTransPic (cbx, 16, 4, Draw_CachePic ("gfx/qplaque.lmp"));
	p = Draw_CachePic ("gfx/p_option.lmp");
	M_DrawPic (cbx, (320 - p->width) / 2, 4, p);

	GameUpdate_GetInfo (&update);
	M_Print (cbx, MENU_LABEL_X, top + CHARACTER_SIZE * OPT_UPDATE, "Game Update");
	if (update.state == GAME_UPDATE_AVAILABLE)
		M_PrintWhite (cbx, MENU_VALUE_X, top + CHARACTER_SIZE * OPT_UPDATE, va ("%s available", update.latest));
	else if (update.state == GAME_UPDATE_DOWNLOADING && update.bytes_total)
		M_Print (cbx, MENU_VALUE_X, top + CHARACTER_SIZE * OPT_UPDATE, va ("%d%%", (int)(update.bytes_done * 100 / update.bytes_total)));
	else if (update.state == GAME_UPDATE_READY)
		M_PrintWhite (cbx, MENU_VALUE_X, top + CHARACTER_SIZE * OPT_UPDATE, "Restart needed");
	else if (update.state == GAME_UPDATE_CURRENT)
		M_Print (cbx, MENU_VALUE_X, top + CHARACTER_SIZE * OPT_UPDATE, "Up to date");

	// Draw the items in the order of the enum defined above:
	M_Print (cbx, MENU_LABEL_X, top + CHARACTER_SIZE * OPT_GAME, "Game");
	M_Print (cbx, MENU_LABEL_X, top + CHARACTER_SIZE * OPT_CONTROLS, "Key Bindings");
	M_Print (cbx, MENU_LABEL_X, top + CHARACTER_SIZE * OPT_CONTROLLER, "Controller");
	M_Print (cbx, MENU_LABEL_X, top + CHARACTER_SIZE * OPT_VR, "VR Options");
	M_Print (cbx, MENU_LABEL_X, top + CHARACTER_SIZE * OPT_VIDEO, "Video");
	M_Print (cbx, MENU_LABEL_X, top + CHARACTER_SIZE * OPT_GRAPHICS, "Graphics");
	M_Print (cbx, MENU_LABEL_X, top + CHARACTER_SIZE * OPT_SOUND, "Sound");
	M_Print (cbx, MENU_LABEL_X, top + CHARACTER_SIZE * OPT_DEFAULTS, "Reset config");

	// cursor
	M_Mouse_UpdateListCursor (&options_cursor, MENU_LABEL_X, 320, top, CHARACTER_SIZE, OPT_PADDING, 0);
	M_Mouse_UpdateCursor (&options_cursor, MENU_LABEL_X, 320, top + OPT_DEFAULTS * CHARACTER_SIZE, CHARACTER_SIZE, OPT_DEFAULTS);
	if (options_cursor == OPT_PADDING)
		options_cursor = OPT_UPDATE;
	Draw_Character (cbx, MENU_CURSOR_X, top + options_cursor * CHARACTER_SIZE, 12 + ((int)(realtime * 4) & 1));
}

void M_Options_Key (int k)
{
	switch (k)
	{
	case K_MOUSE2:
	case K_ESCAPE:
	case K_BBUTTON:
		M_Menu_Main_f ();
		break;

	case K_MOUSE1:
	case K_ENTER:
	case K_KP_ENTER:
	case K_ABUTTON:
		m_entersound = true;
		m_mouse_x_pixels = -1;
		switch (options_cursor)
		{
		case OPT_GAME:
			M_Menu_GameOptions_f ();
			break;
		case OPT_CONTROLS:
			M_Menu_Keys_f ();
			break;
		case OPT_CONTROLLER:
			M_Menu_ControllerOptions_f ();
			break;
		case OPT_VR:
			M_Menu_VROptions_f ();
			break;
		case OPT_DEFAULTS:
			if (SCR_ModalMessage (
					"This will reset all controls\n"
					"and stored cvars. Continue? (y/n)\n",
					15.0f))
			{
				Cbuf_AddText ("resetcfg\n");
				Cbuf_AddText ("exec default.cfg\n");
				Cbuf_AddText ("vr_defaultbindings\n");
			}
			break;
		case OPT_VIDEO:
			M_Menu_Video_f ();
			break;
		case OPT_GRAPHICS:
			M_Menu_GraphicsOptions_f ();
			break;
		case OPT_SOUND:
			M_Menu_SoundOptions_f ();
			break;
		case OPT_UPDATE:
			M_Menu_Update_f ();
			break;
		}
		return;

	case K_UPARROW:
		S_LocalSound ("misc/menu1.wav");
		--options_cursor;
		if (options_cursor == OPT_PADDING)
			--options_cursor;
		if (options_cursor < 0)
			options_cursor = OPTIONS_ITEMS - 1;
		break;

	case K_DOWNARROW:
		S_LocalSound ("misc/menu1.wav");
		++options_cursor;
		if (options_cursor == OPT_PADDING)
			++options_cursor;
		if (options_cursor >= OPTIONS_ITEMS)
			options_cursor = 0;
		break;
	}
}

//=============================================================================
/* KEYS MENU */

#define QUICKSAVE "echo Quicksaving...; wait; save quick"
#define QUICKLOAD "echo Quickloading...; wait; load quick"

typedef struct
{
	const char *command;
	const char *description;
} menukeybind_t;

static const menukeybind_t default_keybinds[] = {
	{"+forward", "Move Forward"},
	{"+back", "Move Backward"},
	{"+moveleft", "Strafe Left"},
	{"+moveright", "Strafe Right"},
	{"+jump", "Jump / Swim up"},
	{"+speed", "Run"},
	{"+zoom", "Quick zoom"},
	{"+gyroaction", "Gyro switch"},
	{"+altmodifier", "Alt modifier"},
	{"+vr_weaponmenu", "Weapon Wheel"},
	{"+moveup", "Swim up"},
	{"+movedown", "Swim down"},
#ifdef USE_VOICECHAT
	{"+voicerecord", "Push-to-talk voice"},
#endif
	{"", ""},
	{"*", ""}, // insertion point for bindlist.lst entries
	{"", ""},
	{"+attack", "Attack"},
	{"impulse 10", "Next weapon"},
	{"impulse 12", "Previous weapon"},
	{"impulse 1", "Axe"},
	{"impulse 2", "Shotgun"},
	{"impulse 3", "Super Shotgun"},
	{"impulse 4", "Nailgun"},
	{"impulse 5", "Super Nailgun"},
	{"impulse 6", "Grenade Launcher"},
	{"impulse 7", "Rocket Launcher"},
	{"impulse 8", "Thunderbolt"},
	{"impulse 225", "Laser Cannon"},
	{"impulse 226", "Mjolnir"},
	{"", ""},
	{"*", ""}, // end of gameplay bindings
	{"", ""},
	{QUICKSAVE, "Quick save"},
	{QUICKLOAD, "Quick load"},
	{"menu_save", "Save menu"},
	{"menu_load", "Load menu"},
	{"menu_options", "Options menu"},
	{"menu_multiplayer", "Multiplayer menu"},
	{"quit", "Quit"},
	{"help", "Help"},
	{"screenshot", "Screenshot"},
	{"+showscores", "Show score"},
	{"messagemode", "Text chat"},
	{"toggleconsole", "Toggle console"},
};

// current bind names for the current game
menukeybind_t		 *bindnames;
static menukeybind_t *custom_bindnames;

static int		keys_cursor;
static int		first_key;
static qboolean bind_grab;

/* A NULL command is the pinned editor action, never a binding or separator. */
static const menukeybind_t keys_command_action = {NULL, "Custom command..."};
static char *keys_pending_command;
static qboolean keys_command_editor;
static qboolean keys_command_overflow;
static char keys_command_draft[256];
static char keys_command_error[40];
static int keys_command_keyboard_cursor;

static void M_Keys_ResetCommand (void)
{
	bind_grab = false;
	keys_command_editor = false;
	keys_command_overflow = false;
	keys_command_draft[0] = keys_command_error[0] = '\0';
	SAFE_FREE (keys_pending_command);
}

static void M_Keys_AddCustomEntry (const char *command, const char *description)
{
	static const char *const deprecated_commands[] = {
		"+klook",
		"+mlook",
	};
	qboolean filter_default = true;

	// bindlist.lst uses "-" for separators.
	if (command[0] == '-' && command[1] == '\0')
		command++;

	if (command[0])
	{
		COM_Parse (command);
		if (!Cmd_Exists (com_token) && !Cmd_AliasExists (com_token))
		{
			Con_DPrintf ("Skipping unsupported key binding: \"%s\" = \"%s\"\n", description, command);
			return;
		}

		for (int i = 0; i < countof (deprecated_commands); i++)
		{
			if (!strcmp (deprecated_commands[i], command))
			{
				Con_DPrintf ("Skipping deprecated key binding: \"%s\" = \"%s\"\n", description, command);
				return;
			}
		}

		// Custom gameplay entries may replace built-in weapon labels, but not
		// standard movement or menu bindings outside the marked section.
		for (int i = 0; i < countof (default_keybinds); i++)
		{
			if (!default_keybinds[i].command[0])
				continue;
			if (!strcmp (default_keybinds[i].command, "*"))
			{
				filter_default = !filter_default;
				continue;
			}
			if (filter_default && !strcmp (default_keybinds[i].command, command))
				return;
		}
	}

	menukeybind_t item = {.command = q_strdup (command), .description = q_strdup (description)};
	VEC_PUSH (custom_bindnames, item);
}

static const char *M_KeyBindingCommand (const char *binding);

static void M_Keys_AddItem (const menukeybind_t *item)
{
	if (item->command && item->command[0])
	{
		for (int i = 0; i < VEC_SIZE (bindnames); i++)
			if (bindnames[i].command && !strcmp (bindnames[i].command, item->command))
				return;
	}

	// Collapse adjacent separators.
	if (VEC_SIZE (bindnames) && bindnames[VEC_SIZE (bindnames) - 1].command && item->command &&
		!bindnames[VEC_SIZE (bindnames) - 1].command[0] && !item->command[0])
		return;

	menukeybind_t copy = {.command = item->command ? q_strdup (item->command) : NULL, .description = q_strdup (item->description)};
	VEC_PUSH (bindnames, copy);
}

static void M_Keys_Populate (void)
{
	// free current binds
	for (int i = 0; i < VEC_SIZE (bindnames); i++)
	{
		SAFE_FREE (bindnames[i].command);
		SAFE_FREE (bindnames[i].description);
	}
	VEC_CLEAR (bindnames);

	qboolean added_custom_entries = false;

	// Add applicable binds to the current game.
	for (int i = 0; i < countof (default_keybinds); i++)
	{
		const menukeybind_t *item = &default_keybinds[i];

		// Filter-out items not applicable for the current game:
		if (!hipnotic && !mg3 && strcmp (item->command, "impulse 225") == 0)
			continue;
		if (!hipnotic && strcmp (item->command, "impulse 226") == 0)
			continue;

		if (!strcmp (item->command, "*"))
		{
			if (!added_custom_entries)
			{
				added_custom_entries = true;
				for (int j = 0; j < VEC_SIZE (custom_bindnames); j++)
					M_Keys_AddItem (&custom_bindnames[j]);
			}
			continue;
		}

		M_Keys_AddItem (item);
	}

	/* Saved assignments are authoritative, including unknown commands and macros.
	 * Exact dedup leaves authored/native descriptions in charge of their rows. */
	for (int key = 0; key < MAX_KEYS; ++key)
	{
		if (!keybindings[key] || !keybindings[key][0])
			continue;
		const char *command = M_KeyBindingCommand (keybindings[key]);
		const menukeybind_t item = {command, command};
		M_Keys_AddItem (&item);
	}
	M_Keys_AddItem (&keys_command_action);
}

void M_Menu_Keys_f (void)
{
	M_Keys_ResetCommand ();
	m_keys_parent = m_options;
	for (int i = 0; i < VEC_SIZE (custom_bindnames); i++)
	{
		SAFE_FREE (custom_bindnames[i].command);
		SAFE_FREE (custom_bindnames[i].description);
	}
	VEC_CLEAR (custom_bindnames);

	char *file = (char *)COM_LoadFile ("bindlist.lst", NULL);
	if (file)
	{
		char *text = file;
		char *line;
		while (COM_ParseMutableLine (&text, &line))
		{
			Cmd_TokenizeString (line);
			// Ignore blank/comment-only lines; separators must use "-".
			if (!Cmd_Argv (0)[0])
				continue;
			M_Keys_AddCustomEntry (Cmd_Argv (0), Cmd_Argv (1));
		}
		Mem_Free (file);
	}

	M_MenuChanged ();
	IN_DeactivateForMenu ();
	key_dest = key_menu;
	m_state = m_keys;

	M_Keys_Populate ();
	keys_cursor = 0;
	first_key = 0;
}

/* "+vr_mod <slot> <command>" runs <command> outside mods that remap that
 * control, so the controls menu lists such a key under <command>. */
static const char *M_KeyBindingCommand (const char *binding)
{
	const char *p;
	if (!binding || strncmp (binding, "+vr_mod ", 8))
		return binding;
	p = binding + 8;
	while (*p == ' ')
		++p;
	while (*p && *p != ' ')
		++p; /* slot */
	while (*p == ' ')
		++p;
	return *p ? p : binding;
}

void M_FindKeysForCommand (const char *command, int *twokeys)
{
	int	  count;
	int	  j;
	char *b;

	twokeys[0] = twokeys[1] = -1;
	count = 0;

	for (j = 0; j < MAX_KEYS; j++)
	{
		b = keybindings[j];
		if (!b)
			continue;
		if (!strcmp (M_KeyBindingCommand (b), command))
		{
			twokeys[count] = j;
			count++;
			if (count == 2)
				break;
		}
	}
}

void M_UnbindCommand (const char *command)
{
	int	  j;
	char *b;

	for (j = 0; j < MAX_KEYS; j++)
	{
		b = keybindings[j];
		if (!b)
			continue;
		if (!strcmp (M_KeyBindingCommand (b), command))
			Key_SetBinding (j, NULL);
	}
	VR_InputDefaultCommandCleared (command);
}

static int M_Keys_CountBindings (const char *command)
{
	int count = 0;
	for (int key = 0; key < MAX_KEYS; ++key)
		if (keybindings[key] && !strcmp (M_KeyBindingCommand (keybindings[key]), command))
			++count;
	return count;
}

static void M_Keys_DrawBindingDetails (cb_context_t *cbx, const char *command)
{
	/* Display every source without changing the native binding payload. */
	char details[MAX_KEYS * 32 + MAXCMDLINE];
	q_strlcpy (details, command, sizeof (details));
	q_strlcat (details, ": ", sizeof (details));
	qboolean first = true;
	for (int key = 0; key < MAX_KEYS; ++key)
	{
		if (!keybindings[key] || strcmp (M_KeyBindingCommand (keybindings[key]), command))
			continue;
		q_strlcat (details, first ? "" : ", ", sizeof (details));
		q_strlcat (details, Key_KeynumToString (key), sizeof (details));
		first = false;
	}
	M_PrintScroll (cbx, 10, 184, 288, details, realtime * 0.25, false);
}

extern qpic_t *pic_up, *pic_down;

#define BINDS_PER_PAGE 17 // leave space for the full command and pinned action

static void M_Keys_SelectCommand (const char *command)
{
	const int count = (int)VEC_SIZE (bindnames);

	for (int i = 0; i < count; i++)
	{
		if (!bindnames[i].command || strcmp (bindnames[i].command, command))
			continue;

		keys_cursor = i;
		first_key = CLAMP (0, keys_cursor - BINDS_PER_PAGE + 1,
			q_max (0, count - BINDS_PER_PAGE));
		return;
	}
}

static void M_Keys_StartCapture (const char *command)
{
	if (!command || !command[0])
		return;
	/* Rows and keybindings can be rebuilt/freed before capture completes. */
	char *pending = q_strdup (command);
	SAFE_FREE (keys_pending_command);
	keys_pending_command = pending;
	keys_command_editor = false;
	bind_grab = true;
	slider_grab = scrollbar_grab = false;
	scrollbar_size = 0;
	M_MenuChanged ();
	IN_Activate ();
}

static void M_Keys_BeginCommand (void)
{
	M_Keys_ResetCommand ();
	keys_command_editor = true;
	keys_command_keyboard_cursor = 0;
	slider_grab = scrollbar_grab = false;
	scrollbar_size = 0;
	M_MenuChanged ();
}

static void M_Keys_CommandChar (int key)
{
	if (!keys_command_editor)
		return;
	if (key < 32 || key > 126)
	{
		q_strlcpy (keys_command_error, "Use printable ASCII; no controls.", sizeof (keys_command_error));
		return;
	}
	const size_t length = strlen (keys_command_draft);
	if (length == sizeof (keys_command_draft) - 1)
	{
		keys_command_overflow = true;
		q_strlcpy (keys_command_error, "255 byte limit: shorten or clear.", sizeof (keys_command_error));
		return;
	}
	keys_command_draft[length] = key;
	keys_command_draft[length + 1] = '\0';
	keys_command_error[0] = '\0';
}

static qboolean M_Keys_CommandKnown (const char *name, qboolean button)
{
	const cmd_function_t *command = Cmd_FindCommand (name);
	return (command && command->srctype == src_command) || Cmd_AliasExists (name) || (!button && Cvar_FindVar (name));
}

static qboolean M_Keys_SubmitCommand (void)
{
	char command[sizeof (keys_command_draft)];
	char name[sizeof (keys_command_draft)];
	const char *start = keys_command_draft;
	size_t length, token_length;
	const char *error = NULL;

	if (!keys_command_editor)
		return false;
	if (keys_command_overflow)
	{
		q_strlcpy (keys_command_error, "255 byte limit: shorten or clear.", sizeof (keys_command_error));
		return false;
	}
	while (*start == ' ')
		++start;
	length = strlen (start);
	while (length && start[length - 1] == ' ')
		--length;
	memcpy (command, start, length);
	command[length] = '\0';
	if (!length)
		error = "Enter a command first.";
	for (size_t i = 0; i < length && !error; ++i)
	{
		const unsigned char c = command[i];
		if (c < 32 || c == 127 || c == '"' || c == '\'' || c == ';')
			error = "No controls, quotes or semicolons.";
	}
	if (!error && (strstr (command, "//") || strstr (command, "/*")))
		error = "Comment delimiters are not allowed.";

	/* Only new drafts use this grammar; imported/authored macros stay verbatim. */
	token_length = strcspn (command, " ");
	memcpy (name, command, token_length);
	name[token_length] = '\0';
	if (!error && command[0] == '+')
	{
		if (token_length != length)
			error = "Use a bare +command, no arguments.";
		else if (!M_Keys_CommandKnown (name, true))
			error = "Unknown +command or alias.";
		else
		{
			name[0] = '-';
			if (!M_Keys_CommandKnown (name, true))
				error = "The matching -command is missing.";
		}
	}
	else if (!error && !M_Keys_CommandKnown (name, false))
		error = "Unknown command, alias or cvar.";
	if (error)
	{
		q_strlcpy (keys_command_error, error, sizeof (keys_command_error));
		return false;
	}

	M_Keys_StartCapture (command);
	return true;
}

static void M_Keys_CommandErase (qboolean clear)
{
	const size_t length = strlen (keys_command_draft);
	if (length)
		keys_command_draft[clear ? 0 : length - 1] = '\0';
	keys_command_overflow = false;
	keys_command_error[0] = '\0';
}

static void M_Keys_CommandActivate (void)
{
	const int key = keys_command_keyboard_cursor;
	if (key < 26)
		M_Keys_CommandChar ('a' + key);
	else if (key < 36)
		M_Keys_CommandChar ('0' + key - 26);
	else if (key < 40)
		M_Keys_CommandChar (" -_+"[key - 36]);
	else if (key < 42)
		M_Keys_CommandErase (key == 41);
	else
		M_Keys_SubmitCommand ();
}

static void M_Keys_CommandKey (int key)
{
	switch (key)
	{
	case K_MOUSE2:
	case K_ESCAPE:
	case K_BBUTTON:
		M_Keys_ResetCommand ();
		M_MenuChanged ();
		break;
	case K_LEFTARROW:
	case K_RIGHTARROW:
		keys_command_keyboard_cursor = (keys_command_keyboard_cursor + MOD_BROWSER_KEY_COUNT +
			(key == K_LEFTARROW ? -1 : 1)) % MOD_BROWSER_KEY_COUNT;
		break;
	case K_UPARROW:
	case K_VR_RIGHT_STICK_UP:
	case K_DOWNARROW:
	case K_VR_RIGHT_STICK_DOWN:
		keys_command_keyboard_cursor = ModBrowser_KeyVertical (keys_command_keyboard_cursor,
			key == K_UPARROW || key == K_VR_RIGHT_STICK_UP ? -1 : 1);
		break;
	case K_BACKSPACE:
	case K_DEL:
	case K_XBUTTON:
		M_Keys_CommandErase (key != K_BACKSPACE);
		break;
	case K_ENTER:
	case K_KP_ENTER:
		M_Keys_SubmitCommand ();
		break;
	case K_MOUSE1:
		if (!ModBrowser_Contains (ModBrowser_KeyRect (keys_command_keyboard_cursor), m_mouse_x, m_mouse_y))
			return;
		/* fall through */
	case K_ABUTTON:
		M_Keys_CommandActivate ();
		break;
	default:
		return;
	}
	S_LocalSound ("misc/menu1.wav");
}

static void M_Keys_CommandDraw (cb_context_t *cbx)
{
	char field[sizeof (keys_command_draft) + 1];
	M_PrintWhite (cbx, 8, 4, "CUSTOM COMMAND");
	M_PrintWhite (cbx, 8, 14, "Enter: bind   Esc/B: cancel");
	Draw_Fill (cbx, 8, 24, 304, 22, 4, 0.95f);
	q_snprintf (field, sizeof (field), "%s_", keys_command_draft);
	M_PrintScroll (cbx, 16, 31, 288, field, realtime * 0.5, false);
	for (int key = 0; key < MOD_BROWSER_KEY_COUNT; ++key)
	{
		const mod_browser_rect_t r = ModBrowser_KeyRect (key);
		char glyph[2] = {key < 26 ? 'a' + key : '0' + key - 26, 0};
		const char *label = key < 36 ? glyph :
			key == 36 ? "SP" : key == 37 ? "-" : key == 38 ? "_" :
			key == 39 ? "+" : key == 40 ? "Backspace" : key == 41 ? "Clear" : "Bind";
		M_Mouse_UpdateCursor (&keys_command_keyboard_cursor, r.x, r.x + r.w - 1, r.y, r.h - 1, key);
		Draw_Fill (cbx, r.x, r.y, r.w, r.h, key == keys_command_keyboard_cursor ? 14 : 4, 0.9f);
		M_PrintWhite (cbx, r.x + (r.w - (int)strlen (label) * CHARACTER_SIZE) / 2, r.y + 7, label);
	}
	M_PrintWhite (cbx, 8, 180, keys_command_error[0] ? keys_command_error : "Arrows: choose   A/trigger: type");
	M_PrintWhite (cbx, 8, 190, "255 bytes max   X/Del: clear");
}

/* Truncation belongs only to drawing; row/pending commands remain complete. */
static void M_Keys_DrawLabel (cb_context_t *cbx, int x, int y, const char *text, size_t columns)
{
	char label[40];
	const size_t length = strlen (text);
	const size_t count = q_min (length, columns);
	memcpy (label, text, count);
	label[count] = '\0';
	if (length > count)
		memcpy (label + count - 3, "...", 3);
	M_Print (cbx, x, y, label);
}

static void M_Keys_Draw (cb_context_t *cbx)
{
	int i, y;
	int keys[2];
	qpic_t *p;
	const int action = (int)VEC_SIZE (bindnames) - 1;

	if (keys_command_editor)
	{
		M_Keys_CommandDraw (cbx);
		return;
	}

	p = Draw_CachePic ("gfx/ttl_cstm.lmp");
	M_DrawPic (cbx, (320 - p->width) / 2, 4, p);

	if (bind_grab)
		M_Print (cbx, 12, 32, "Press a key or button for this action");
	else
		M_Print (cbx, 18, 32, "Enter: add, Backspace: clear all");

	// search for known bindings
	for (i = 0; i < BINDS_PER_PAGE && i + first_key < action; i++)
	{
#define KEY_STRING_DRAW_POS (160)
		const menukeybind_t *item = &bindnames[i + first_key];
		char key_label[256];
		y = 48 + 8 * i;

		M_Keys_DrawLabel (cbx, 10, y, item->description, 18);
		/* Keep the selected action fixed while its next key is being captured. */
		if (!bind_grab && item->command[0])
			M_Mouse_UpdateCursor (&keys_cursor, 12, 304, y, 7, i + first_key);
		if (!item->command[0])
			continue;
		M_FindKeysForCommand (item->command, keys);

		if (keys[0] == -1)
		{
			M_Print (cbx, KEY_STRING_DRAW_POS, y, "???");
		}
		else
		{
			q_strlcpy (key_label, Key_KeynumToString (keys[0]), sizeof (key_label));
			if (keys[1] != -1)
			{
				q_strlcat (key_label, ", ", sizeof (key_label));
				q_strlcat (key_label, Key_KeynumToString (keys[1]), sizeof (key_label));
			}
			const int extra = M_Keys_CountBindings (item->command) - 2;
			if (extra > 0)
			{
				char suffix[32];
				q_snprintf (suffix, sizeof (suffix), " (+%d)", extra);
				q_strlcat (key_label, suffix, sizeof (key_label));
			}
			M_Keys_DrawLabel (cbx, KEY_STRING_DRAW_POS, y, key_label, 18);
		}
	}

	M_Print (cbx, 10, 192, keys_command_action.description);
	if (!bind_grab)
		M_Mouse_UpdateCursor (&keys_cursor, 12, 304, 192, 7, action);
	const char *selected = bind_grab ? keys_pending_command : bindnames[keys_cursor].command;
	if (selected && selected[0])
		M_Keys_DrawBindingDetails (cbx, selected);

	if (VEC_SIZE (bindnames) > BINDS_PER_PAGE)
		M_DrawScrollbar (cbx, MENU_SCROLLBAR_X, 56, (float)(first_key) / (VEC_SIZE (bindnames) - BINDS_PER_PAGE), BINDS_PER_PAGE - 2);

	y = keys_cursor == action ? 192 : 48 + (keys_cursor - first_key) * 8;
	if (bind_grab)
		Draw_Character (cbx, (KEY_STRING_DRAW_POS - 10), y, '=');
	else
	{
		Draw_Character (cbx, 0, y, 12 + ((int)(realtime * 4) & 1));
	}
}

void M_Keys_Key (int k)
{
	if (keys_command_editor)
	{
		M_Keys_CommandKey (k);
		/* Submitting (including a held trigger) only enters capture. The next
		 * deliberate press belongs to the inherited binding-capture owner. */
		return;
	}

	if (bind_grab)
	{ // defining a key
		S_LocalSound ("misc/menu1.wav");
		if ((k != K_ESCAPE) && (k != '`') && k >= 0 && k < MAX_KEYS && keys_pending_command)
		{
			/* Retire capture-down using the OLD binding before any unbinding or
			 * installation. The normal stray-keyup guard consumes physical up. */
			Key_ReleaseBindingCaptureKey (k);
			/* Adding XR, SDL or keyboard input must preserve the other sources. */
			Key_SetBinding (k, keys_pending_command);
			M_Keys_Populate ();
			M_Keys_SelectCommand (keys_pending_command);
		}

		M_Keys_ResetCommand ();
		M_MenuChanged ();
		IN_DeactivateForMenu (); // deactivate because we're returning to the menu
		return;
	}

	if (M_HandleScrollBarKeys (k, &keys_cursor, &first_key, (int)VEC_SIZE (bindnames), BINDS_PER_PAGE))
		return;

	switch (k)
	{
	case K_MOUSE2:
	case K_ESCAPE:
	case K_BBUTTON:
		if (m_keys_parent == m_voice)
		{
			slider_grab = scrollbar_grab = false;
			scrollbar_x = scrollbar_y = scrollbar_size = 0;
			M_MenuChanged ();
			IN_DeactivateForMenu ();
			key_dest = key_menu;
			m_state = m_voice;
		}
		else
			M_Menu_Options_f ();
		break;

	case K_MOUSE1:
	case K_ENTER: // go into bind mode
	case K_KP_ENTER:
	case K_ABUTTON:
		if (!bindnames[keys_cursor].command)
		{
			M_Keys_BeginCommand ();
			return;
		}
		// if bindnames is empty, it means as a placeholder separator
		if (!strlen (bindnames[keys_cursor].command))
			return;
		S_LocalSound ("misc/menu2.wav");
		M_Keys_StartCapture (bindnames[keys_cursor].command);
		break;

	case K_BACKSPACE: // delete bindings
	case K_DEL:
		if (!bindnames[keys_cursor].command || !bindnames[keys_cursor].command[0])
			return;
		S_LocalSound ("misc/menu2.wav");
		M_UnbindCommand (bindnames[keys_cursor].command);
		M_Keys_Populate ();
		keys_cursor = q_min (keys_cursor, (int)VEC_SIZE (bindnames) - 1);
		first_key = CLAMP (0, first_key, q_max (0, (int)VEC_SIZE (bindnames) - BINDS_PER_PAGE));
		M_MenuChanged ();
		break;
	}
}

//=============================================================================
/* HELP MENU */

int help_page;
#define NUM_HELP_PAGES 6

static void M_Menu_Help_f (void)
{
	M_MenuChanged ();
	IN_DeactivateForMenu ();
	key_dest = key_menu;
	m_state = m_help;
	m_entersound = true;
	help_page = 0;
}

static void M_Help_Draw (cb_context_t *cbx)
{
	M_DrawPic (cbx, 0, 0, Draw_CachePic (va ("gfx/help%i.lmp", help_page)));
}

static void M_Help_Key (int key)
{
	switch (key)
	{
	case K_MOUSE2:
	case K_ESCAPE:
	case K_BBUTTON:
		M_Menu_Main_f ();
		break;

	case K_MOUSE1:
	case K_MWHEELDOWN:
	case K_UPARROW:
	case K_RIGHTARROW:
		m_entersound = true;
		if (++help_page >= NUM_HELP_PAGES)
			help_page = 0;
		break;

	case K_MWHEELUP:
	case K_DOWNARROW:
	case K_LEFTARROW:
		m_entersound = true;
		if (--help_page < 0)
			help_page = NUM_HELP_PAGES - 1;
		break;
	}
}

//=============================================================================
/* MODS MENU */

#define MAX_MODS_ON_SCREEN MOD_BROWSER_ROWS
#define MODS_SEARCH_MAX 32
#define MODS_SEARCH_WIDTH 29
#define MODS_SEARCH_FIELD_WIDTH (MODS_SEARCH_WIDTH - 3)

static int				 num_mods = 0;
static int				 first_mod = 0;
static int				 mods_cursor = 0;
int						 mods_prev_cursor = 0;
static int				 mod_loaded_from_menu = 0;
static menuticker_t		 m_mods_ticker;
static filelist_item_t **mods_sorted;
static filelist_item_t **mods_filtered;
static char				 mods_search[MODS_SEARCH_MAX + 1];
static qboolean mods_keyboard;
static int mods_keyboard_cursor;
static qboolean		 mods_catalogue_view;
static int				 mods_catalogue_control_hover;
static int				 mods_catalogue_indices[ADDON_CATALOG_MAX_ENTRIES];
static addon_catalog_entry_t mods_catalogue_entries[ADDON_CATALOG_MAX_ENTRIES];
static int				 mods_catalogue_source_count = -1;
static qboolean		 mods_catalogue_refresh_pending;
static addon_catalog_state_t mods_catalogue_last_state = ADDON_CATALOG_IDLE;
static qboolean mods_catalogue_details, mods_catalogue_install_active;
static addon_catalog_entry_t mods_catalogue_approved;
static char mods_catalogue_feedback[160];

/* Server-requested add-ons require an explicit user decision. */
static int m_servermod_cursor;
static qboolean m_servermod_accept_sent;
static double m_servermod_opened;
static char m_update_server[MAX_OSPATH]; /* joined again after an update */

static qboolean M_Mods_CatalogueMatches (const addon_catalog_entry_t *item)
{
	return item && (!mods_search[0] ||
		q_strcasestr (item->name, mods_search) ||
		q_strcasestr (item->gamedir, mods_search) ||
		q_strcasestr (item->author, mods_search) ||
		q_strcasestr (item->description, mods_search));
}

/* AddonCatalog_Entry returns a snapshot replaced by the next lookup. */
static int M_Mods_CatalogueEntry (int match, addon_catalog_entry_t *copy)
{
	if (match < 0 || match >= num_mods)
		return -1;
	if (copy)
		*copy = mods_catalogue_entries[match];
	return mods_catalogue_indices[match];
}

static int M_Mods_Compare (const void *a, const void *b)
{
	const filelist_item_t *left = *(filelist_item_t *const *)a;
	const filelist_item_t *right = *(filelist_item_t *const *)b;
	const char			  *left_name = Modlist_GetFullName (left);
	const char			  *right_name = Modlist_GetFullName (right);
	int					   result = q_strcasecmp (left_name ? left_name : left->name, right_name ? right_name : right->name);

	return result ? result : q_strcasecmp (left->name, right->name);
}

static void M_Mods_KeepCursorVisible (void)
{
	if (num_mods <= 0)
	{
		mods_cursor = 0;
		first_mod = 0;
		return;
	}

	mods_cursor = CLAMP (0, mods_cursor, num_mods - 1);
	if (num_mods <= MAX_MODS_ON_SCREEN)
		first_mod = 0;
	else
	{
		first_mod = CLAMP (0, first_mod, num_mods - MAX_MODS_ON_SCREEN);
		if (mods_cursor < first_mod)
			first_mod = mods_cursor;
		else if (mods_cursor >= first_mod + MAX_MODS_ON_SCREEN)
			first_mod = mods_cursor - MAX_MODS_ON_SCREEN + 1;
	}
}

static void M_Mods_UpdateFilter (void)
{
	if (mods_catalogue_view)
	{
		int count = 0;
		mods_catalogue_source_count = AddonCatalog_Count ();
		for (int i = 0; i < mods_catalogue_source_count && count < ADDON_CATALOG_MAX_ENTRIES; ++i)
		{
			const addon_catalog_entry_t *item = AddonCatalog_Entry (i);
			if (M_Mods_CatalogueMatches (item))
			{
				mods_catalogue_indices[count] = i;
				mods_catalogue_entries[count++] = *item;
			}
		}
		num_mods = count;
	}
	else
	{
		VEC_CLEAR (mods_filtered);
		for (int i = 0; i < VEC_SIZE (mods_sorted); ++i)
		{
			filelist_item_t *item = mods_sorted[i];
			const char *fullname = Modlist_GetFullName (item);

			if (mods_search[0] && !q_strcasestr (fullname ? fullname : item->name, mods_search) && !q_strcasestr (item->name, mods_search))
				continue;

			VEC_PUSH (mods_filtered, item);
		}

		num_mods = VEC_SIZE (mods_filtered);
	}
	mods_cursor = 0;
	first_mod = 0;
	mods_prev_cursor = -1;
	M_Mods_KeepCursorVisible ();
}

static qboolean M_Mods_SetCatalogue (qboolean catalogue)
{
	if (mods_catalogue_view == catalogue)
		return false;
	mods_catalogue_view = catalogue;
	mods_keyboard = false;
	mods_catalogue_last_state = AddonCatalog_State ();
	M_Mods_UpdateFilter ();
	scrollbar_grab = slider_grab = false;
	scrollbar_size = 0;
	M_MenuChanged ();
	return true;
}

static void M_Mods_RebuildInstalled (void)
{
	VEC_CLEAR (mods_sorted);
	for (filelist_item_t *item = modlist; item; item = item->next)
		VEC_PUSH (mods_sorted, item);
	if (VEC_SIZE (mods_sorted) > 1)
		qsort (mods_sorted, VEC_SIZE (mods_sorted), sizeof (*mods_sorted), M_Mods_Compare);
}

static void M_Mods_RefreshInstalled (void)
{
	char selected[sizeof (((filelist_item_t *)0)->name)] = "";
	if (!mods_catalogue_view && mods_cursor >= 0 && mods_cursor < VEC_SIZE (mods_filtered))
		q_strlcpy (selected, mods_filtered[mods_cursor]->name, sizeof (selected));
	VEC_CLEAR (mods_filtered);
	VEC_CLEAR (mods_sorted);
	Modlist_Rebuild ();
	M_Mods_RebuildInstalled ();
	M_Mods_UpdateFilter ();
	for (int i = 0; selected[0] && i < num_mods; ++i)
		if (!q_strcasecmp (mods_filtered[i]->name, selected))
		{
			mods_cursor = i;
			break;
		}
	M_Mods_KeepCursorVisible ();
	scrollbar_grab = slider_grab = false;
	scrollbar_size = 0;
	M_MenuChanged ();
}

static void M_Mods_PlayInstalled (const char *gamedir)
{
	mods_keyboard = false;
	IN_Activate ();
	key_dest = key_game;
	m_state = m_none;
	M_QueueSinglePlayerSettings ();
	Cbuf_AddText ("playgame \"");
	Cbuf_AddText (gamedir);
	Cbuf_AddText ("\"\n");
	mod_loaded_from_menu = 1;
}

static void M_Mods_SelectInstalled (const char *gamedir)
{
	int i;
	M_Mods_SetCatalogue (false);
	for (i = 0; i < num_mods; ++i)
		if (!q_strcasecmp (mods_filtered[i]->name, gamedir))
			break;
	if (i == num_mods)
	{
		/* Catalogue filters may match author or description instead of the mod. */
		mods_search[0] = '\0';
		M_Mods_UpdateFilter ();
		for (i = 0; i < num_mods; ++i)
			if (!q_strcasecmp (mods_filtered[i]->name, gamedir))
				break;
	}
	if (i < num_mods)
	{
		mods_cursor = i;
		M_Mods_KeepCursorVisible ();
	}
}

static void M_Mods_ConfirmCatalogueInstall (void)
{
	addon_catalog_entry_t current;
	int index;
	if (AddonCatalog_State () != ADDON_CATALOG_READY)
	{
		q_strlcpy (mods_catalogue_feedback, "Catalogue is not ready; return and refresh.", sizeof (mods_catalogue_feedback));
		return;
	}
	index = AddonCatalog_FindGameDir (mods_catalogue_approved.gamedir, &current);
	if (index < 0 || !AddonCatalog_EntryMatchesApproved (&current, &mods_catalogue_approved))
	{
		q_strlcpy (mods_catalogue_feedback, "Entry changed. Return and select it again.", sizeof (mods_catalogue_feedback));
		return;
	}
	const char *local = AddonCatalog_InstalledGameDir (&current);
	if (local)
	{
		mods_catalogue_details = false;
		M_Mods_SelectInstalled (local);
		return;
	}
	if (AddonCatalog_StartInstallApproved (index, &mods_catalogue_approved, true))
	{
		mods_catalogue_install_active = true;
		mods_catalogue_feedback[0] = '\0';
	}
	else
		q_strlcpy (mods_catalogue_feedback, AddonCatalog_Message (), sizeof (mods_catalogue_feedback));
}

static void M_Mods_OpenCatalogueEntry (int match)
{
	addon_catalog_entry_t item;
	if (M_Mods_CatalogueEntry (match, &item) < 0)
		return;
	const char *local = AddonCatalog_InstalledGameDir (&item);
	if (local)
	{
		M_Mods_PlayInstalled (local);
		return;
	}
	if (AddonCatalog_State () == ADDON_CATALOG_INSTALLING ||
		AddonCatalog_State () == ADDON_CATALOG_REFRESHING)
		return;
	mods_catalogue_approved = item;
	mods_catalogue_feedback[0] = '\0';
	mods_catalogue_details = true;
}

static void M_Mods_FinishCatalogueInstall (void)
{
	addon_catalog_entry_t installed;
	const addon_catalog_state_t state = AddonCatalog_State ();
	if (!mods_catalogue_install_active || state == ADDON_CATALOG_INSTALLING)
		return;
	mods_catalogue_install_active = false;
	if (state == ADDON_CATALOG_READY && AddonCatalog_FindGameDir (mods_catalogue_approved.gamedir, &installed) >= 0 && AddonCatalog_InstalledGameDir (&installed))
	{
		int i;
		Modlist_Init ();
		M_Mods_RebuildInstalled ();
		M_Mods_UpdateFilter ();
		if (mods_catalogue_view)
		{
			for (i = 0; i < num_mods; ++i)
				if (!q_strcasecmp (mods_catalogue_entries[i].gamedir,
					mods_catalogue_approved.gamedir))
					break;
			if (i < num_mods)
				mods_cursor = i;
		}
		else
			M_Mods_SelectInstalled (mods_catalogue_approved.gamedir);
		M_Mods_KeepCursorVisible ();
		mods_catalogue_details = false;
	}
}

static void M_Mods_PrintWrapped (cb_context_t *cbx, int x, int y, const char *text, int rows)
{
	const int chars_per_line = 36;
	const size_t length = strlen (text);
	for (size_t offset = 0, row = 0; offset < length && row < (size_t)rows;
		offset += chars_per_line, ++row, y += CHARACTER_SIZE)
	{
		char line[37];
		const size_t count = q_min ((size_t)chars_per_line, length - offset);
		memcpy (line, text + offset, count);
		line[count] = '\0';
		if (row + 1 == (size_t)rows && offset + count < length)
			memcpy (line + count - 3, "...", 3);
		M_PrintWhite (cbx, x, y, line);
	}
	if (!length)
		M_PrintWhite (cbx, x, y, "(none)");
}

static void M_Mods_RefreshCatalogue (void)
{
	const addon_catalog_state_t state = AddonCatalog_State ();
	if (state == ADDON_CATALOG_REFRESHING || state == ADDON_CATALOG_INSTALLING)
		return;
	M_Mods_RefreshInstalled ();
	mods_catalogue_refresh_pending = true;
	AddonCatalog_Refresh ();
}

static void M_Mods_Back (void);

/* All shortcuts and pointer controls reuse the same native actions. */
static void M_Mods_ActivateControl (int control)
{
	const addon_catalog_state_t state = AddonCatalog_State ();
	switch (control)
	{
	case MOD_BROWSER_CONTROL_INSTALLED:
	case MOD_BROWSER_CONTROL_DOWNLOADS:
	{
		const qboolean catalogue = control == MOD_BROWSER_CONTROL_DOWNLOADS;
		if (catalogue == mods_catalogue_view)
			return;
		if (mods_catalogue_view && (state == ADDON_CATALOG_REFRESHING || state == ADDON_CATALOG_INSTALLING))
			AddonCatalog_Cancel ();
		M_Mods_SetCatalogue (catalogue);
		if (mods_catalogue_view && state == ADDON_CATALOG_IDLE)
			M_Mods_RefreshCatalogue ();
		S_LocalSound ("misc/menu1.wav");
		break;
	}
	case MOD_BROWSER_CONTROL_REFRESH:
		if (state == ADDON_CATALOG_REFRESHING || state == ADDON_CATALOG_INSTALLING)
			return;
		if (mods_catalogue_view)
			M_Mods_RefreshCatalogue ();
		else
			M_Mods_RefreshInstalled ();
		S_LocalSound ("misc/menu2.wav");
		break;
	case MOD_BROWSER_CONTROL_CLOSE:
		M_Mods_Back ();
		break;
	}
}

static void M_Menu_Mods_f (void)
{
	M_MenuChanged ();
	IN_DeactivateForMenu ();
	key_dest = key_menu;
	m_state = m_mods;
	m_entersound = true;
	mods_search[0] = '\0';
	mods_catalogue_view = false;
	mods_catalogue_details = false;
	mods_keyboard = false;
	M_Mods_RefreshInstalled ();

	M_Ticker_Init (&m_mods_ticker);
}

static void M_Mods_Char (int key);

static void M_Mods_KeyboardSet (qboolean enabled)
{
	mods_keyboard = enabled;
	scrollbar_grab = slider_grab = false;
	scrollbar_size = 0;
	if (enabled)
		mods_keyboard_cursor = mods_search[0] ? MOD_BROWSER_KEY_COUNT - 1 : 0;
	M_MenuChanged ();
}

/* Adapt the inherited keyboard to the native bounded filter owner. */
static void M_Mods_KeyboardActivate (void)
{
	const size_t length = strlen (mods_search);
	const int key = mods_keyboard_cursor;
	if (key < 26)
		M_Mods_Char ('A' + key);
	else if (key < 36)
		M_Mods_Char ('0' + key - 26);
	else if (key == 36)
	{
		if (length && mods_search[length - 1] != ' ')
			M_Mods_Char (' ');
	}
	else if (key <= 39)
		M_Mods_Char ("-_."[key - 37]);
	else if (key == 40 || key == 41)
	{
		if (length)
		{
			mods_search[key == 40 ? length - 1 : 0] = '\0';
			M_Mods_UpdateFilter ();
		}
	}
	else
		M_Mods_KeyboardSet (false);
}

static void M_Mods_KeyboardKey (int key)
{
	switch (key)
	{
	case K_MOUSE2:
	case K_ESCAPE:
	case K_BBUTTON:
	case K_YBUTTON:
		M_Mods_KeyboardSet (false);
		break;
	case K_LEFTARROW:
	case K_RIGHTARROW:
		mods_keyboard_cursor = (mods_keyboard_cursor + MOD_BROWSER_KEY_COUNT +
			(key == K_LEFTARROW ? -1 : 1)) % MOD_BROWSER_KEY_COUNT;
		break;
	case K_UPARROW:
	case K_VR_RIGHT_STICK_UP:
	case K_DOWNARROW:
	case K_VR_RIGHT_STICK_DOWN:
		mods_keyboard_cursor = ModBrowser_KeyVertical (mods_keyboard_cursor,
			key == K_UPARROW || key == K_VR_RIGHT_STICK_UP ? -1 : 1);
		break;
	case K_BACKSPACE:
	case K_DEL:
	case K_XBUTTON:
	{
		const size_t length = strlen (mods_search);
		if (length)
		{
			mods_search[key == K_BACKSPACE ? length - 1 : 0] = '\0';
			M_Mods_UpdateFilter ();
		}
		break;
	}
	case K_MOUSE1:
		if (!ModBrowser_Contains (ModBrowser_KeyRect (mods_keyboard_cursor), m_mouse_x, m_mouse_y))
			return;
		/* fall through */
	case K_ENTER:
	case K_KP_ENTER:
	case K_ABUTTON:
		M_Mods_KeyboardActivate ();
		break;
	default:
		return;
	}
	S_LocalSound ("misc/menu1.wav");
}

static void M_Mods_KeyboardDraw (cb_context_t *cbx)
{
	char field[MODS_SEARCH_MAX + 2];
	M_PrintWhite (cbx, 8, 4, mods_catalogue_view ? "SEARCH CATALOGUE" : "SEARCH INSTALLED");
	Draw_Fill (cbx, 8, 24, 304, 22, 4, 0.95f);
	q_snprintf (field, sizeof (field), "%s_", mods_search);
	M_PrintWhite (cbx, 16, 31, field);
	for (int key = 0; key < MOD_BROWSER_KEY_COUNT; ++key)
	{
		const mod_browser_rect_t r = ModBrowser_KeyRect (key);
		char glyph[2] = {key < 26 ? 'A' + key : '0' + key - 26, 0};
		const char *label = key < 36 ? glyph :
			key == 36 ? "SP" : key == 37 ? "-" : key == 38 ? "_" :
			key == 39 ? "." : key == 40 ? "Backspace" : key == 41 ? "Clear" : "Done";
		M_Mouse_UpdateCursor (&mods_keyboard_cursor, r.x, r.x + r.w - 1, r.y, r.h - 1, key);
		Draw_Fill (cbx, r.x, r.y, r.w, r.h, key == mods_keyboard_cursor ? 14 : 4, 0.9f);
		M_PrintWhite (cbx, r.x + (r.w - (int)strlen (label) * CHARACTER_SIZE) / 2, r.y + 7, label);
	}
	if (V_TrackedSessionActive ())
	{
		char line[64];
		M_PrintWhite (cbx, 8, 180, "Aim at a key and pull the trigger");
		q_snprintf (line, sizeof (line), "%s: done", M_PromptKey (M_PROMPT_BACK));
		M_PrintWhite (cbx, 8, 190, line);
	}
	else
	{
		M_PrintWhite (cbx, 8, 180, "Arrows: choose  Enter/A: type");
		M_PrintWhite (cbx, 8, 190, "Y/B/Esc: done   X/Del: clear");
	}
}

/* Control under the pointer for hover feedback. Computed from geometry every
 * frame (not from the sticky hover-registration cursor) so the highlight
 * tracks the desktop mouse and the VR laser exactly. */
static int M_Mods_PointerControl (void)
{
	if (scrollbar_grab || slider_grab)
		return MOD_BROWSER_CONTROL_NONE;
	if (mods_catalogue_view && mods_catalogue_details)
		return ModBrowser_DetailButtonAt (m_mouse_x, m_mouse_y, AddonCatalog_State () == ADDON_CATALOG_INSTALLING);
	return ModBrowser_ControlAt (m_mouse_x, m_mouse_y);
}

/* Register a control with the shared hover gate so a VR trigger pull over it
 * is delivered as a pointer click instead of the Enter fallback. */
static void M_Mods_RegisterControl (mod_browser_control_rect_t r, int control)
{
	M_Mouse_UpdateCursor (&mods_catalogue_control_hover, r.left, r.right, r.top, r.bottom - r.top, control);
}

/* Filled button; a hovered one takes the on-screen keyboard's highlighted
 * key fill, with the label in the menu's gold so it stays readable on it. */
static void M_Mods_DrawButton (cb_context_t *cbx, int x, int y, int w, int h, int label_dx, qboolean hover, const char *label)
{
	Draw_Fill (cbx, x, y, w, h, hover ? 14 : 4, hover ? 0.9f : 0.85f);
	if (hover)
		M_Print (cbx, x + label_dx, y + (h - CHARACTER_SIZE) / 2, label);
	else
		M_PrintWhite (cbx, x + label_dx, y + (h - CHARACTER_SIZE) / 2, label);
}

static void M_Mods_DrawDetailButton (cb_context_t *cbx, int control, qboolean installing, const char *label)
{
	const mod_browser_control_rect_t r = ModBrowser_DetailButtonRect (control, installing);

	/* Start one pixel down so the fill clears the status line above; the
	 * label stays on its former y=184 baseline. */
	M_Mods_DrawButton (cbx, r.left, r.top + 1, r.right - r.left + 1, r.bottom - r.top, 4,
		M_Mods_PointerControl () == control, label);
	M_Mods_RegisterControl (r, control);
}

static void M_Mods_Draw (cb_context_t *cbx)
{
	const mod_browser_layout_t layout = ModBrowser_Layout ();
	const qboolean vr = V_TrackedSessionActive ();
	M_Mods_FinishCatalogueInstall ();
	if (mods_catalogue_view)
	{
		const addon_catalog_state_t state = AddonCatalog_State ();
		if (AddonCatalog_Count () != mods_catalogue_source_count ||
			(mods_catalogue_refresh_pending && state != ADDON_CATALOG_REFRESHING) ||
			(mods_catalogue_last_state == ADDON_CATALOG_REFRESHING && state != ADDON_CATALOG_REFRESHING))
		{
			M_Mods_UpdateFilter ();
			if (state != ADDON_CATALOG_REFRESHING)
				mods_catalogue_refresh_pending = false;
		}
		mods_catalogue_last_state = state;
	}
	if (mods_keyboard)
	{
		M_Mods_KeyboardDraw (cbx);
		return;
	}
	M_DrawTransPic (cbx, 16, 4, Draw_CachePic ("gfx/qplaque.lmp"));
	qpic_t *p = Draw_CachePic ("gfx/p_mods.lmp");
	M_DrawPic (cbx, (320 - p->width) / 2, 4, p);
	if (mods_catalogue_view && mods_catalogue_details)
	{
		const addon_catalog_state_t state = AddonCatalog_State ();
		const qboolean installing = state == ADDON_CATALOG_INSTALLING;
		char line[160];
		M_PrintWhite (cbx, 16, 32, "Name:");
		M_Mods_PrintWrapped (cbx, 16, 40, mods_catalogue_approved.name, 2);
		M_PrintWhite (cbx, 16, 56, "Gamedir:");
		M_PrintScroll (cbx, 16, 64, 288, mods_catalogue_approved.gamedir, realtime * 0.25, false);
		M_PrintWhite (cbx, 16, 72, "Author:");
		M_Mods_PrintWrapped (cbx, 16, 80, mods_catalogue_approved.author, 2);
		M_PrintWhite (cbx, 16, 96, "Description:");
		M_Mods_PrintWrapped (cbx, 16, 104, mods_catalogue_approved.description, 4);
		if (mods_catalogue_approved.size_text[0])
			q_snprintf (line, sizeof (line), "Package size: %s (%s)", mods_catalogue_approved.size_text,
				AddonCatalog_SourceName (mods_catalogue_approved.source));
		else
			q_snprintf (line, sizeof (line), "Package size: %d bytes", mods_catalogue_approved.size);
		M_PrintWhite (cbx, 16, 144, line);
		M_PrintWhite (cbx, 16, 152, mods_catalogue_approved.verified ?
			"Package verified by catalogue." : "UNVERIFIED: unsigned; no digest.");
		M_PrintWhite (cbx, 16, 160, installing ? M_PromptLine (NULL, "cancel and return") : M_PromptLine ("install", "back"));
		if (installing)
		{
			const float raw = AddonCatalog_Progress ();
			const int bytes = (int)CLAMP (0.0f, raw, (float)mods_catalogue_approved.size);
			q_snprintf (line, sizeof (line), "Downloading: %d%% (%d/%d bytes)",
				mods_catalogue_approved.size > 0 ? (int)((double)bytes * 100.0 / mods_catalogue_approved.size) : 0,
				bytes, mods_catalogue_approved.size);
			M_PrintWhite (cbx, 16, 168, line);
			M_PrintScroll (cbx, 16, 176, 288, AddonCatalog_Message (), realtime * 0.25, false);
			M_Mods_DrawDetailButton (cbx, MOD_BROWSER_CONTROL_BACK, true, "Cancel and return");
		}
		else
		{
			const char *status = mods_catalogue_feedback[0] ? mods_catalogue_feedback :
				(state == ADDON_CATALOG_ERROR ? AddonCatalog_Message () : "");
			if (*status)
				M_PrintScroll (cbx, 16, 176, 288, status, realtime * 0.25, false);
			M_Mods_DrawDetailButton (cbx, MOD_BROWSER_CONTROL_CONFIRM, false, "Confirm install");
			M_Mods_DrawDetailButton (cbx, MOD_BROWSER_CONTROL_BACK, false, "Back");
		}
		return;
	}
	M_Mods_KeepCursorVisible ();
	int mods_height = q_min (MAX_MODS_ON_SCREEN, q_max (0, num_mods - first_mod));

	if (mods_prev_cursor != mods_cursor)
	{
		mods_prev_cursor = mods_cursor;
		M_Ticker_Init (&m_mods_ticker);
	}
	else
		M_Ticker_Update (&m_mods_ticker);

	// to trigger scroll faster
	M_Ticker_Update (&m_mods_ticker);

	{
		const int hover = M_Mods_PointerControl ();
		static const char *const labels[] = {"Installed", "Downloads", NULL, NULL};
		for (int control = MOD_BROWSER_CONTROL_INSTALLED; control <= MOD_BROWSER_CONTROL_CLOSE; ++control)
		{
			const mod_browser_control_rect_t r = ModBrowser_ControlRect (control);
			const int w = r.right - r.left + 1;
			const char *label = labels[control];
			qboolean active = false;
			if (control == MOD_BROWSER_CONTROL_REFRESH)
				label = mods_catalogue_view ? "Refresh" : "Scan";
			else if (control == MOD_BROWSER_CONTROL_CLOSE)
				label = mods_catalogue_view ? "Back" : "Close";
			else
				active = (control == MOD_BROWSER_CONTROL_DOWNLOADS) == mods_catalogue_view;
			M_Mods_DrawButton (cbx, r.left, r.top, w - 1, CHARACTER_SIZE, (w - 1 - (int)strlen (label) * CHARACTER_SIZE) / 2,
				hover == control || active, label);
			/* The open tab keeps an underline so it reads as selected even
			 * while the pointer is elsewhere. */
			if (active)
				Draw_Fill (cbx, r.left, r.bottom, w - 1, 1, 192, 1.0f);
		}
	}

	for (int i = 0; i < mods_height; ++i)
	{
		const qboolean selected = (mods_cursor == first_mod + i);

		if (mods_catalogue_view)
		{
			addon_catalog_entry_t item;
			if (M_Mods_CatalogueEntry (first_mod + i, &item) < 0)
				continue;
			M_PrintScroll (cbx, MENU_LABEL_X, layout.list_top + i * layout.row_height,
				20 * CHARACTER_SIZE, item.name,
				selected ? m_mods_ticker.scroll_time : 0.0, true);
			M_PrintWhite (cbx, 240, layout.list_top + i * layout.row_height,
				AddonCatalog_InstalledGameDir (&item) ? "Installed" :
				(item.verified ? "Verified" : "Unverified"));
		}
		else
		{
			filelist_item_t *item = mods_filtered[first_mod + i];
			const char *fullname = Modlist_GetFullName (item);
			M_PrintScroll (
				cbx, MENU_LABEL_X, layout.list_top + i * layout.row_height, 32 * CHARACTER_SIZE, fullname ? fullname : item->name,
				selected ? m_mods_ticker.scroll_time : 0.0, true);
		}
	}

	if (num_mods == 0)
	{
		if (mods_catalogue_view)
		{
			const addon_catalog_state_t state = AddonCatalog_State ();
			if (mods_search[0])
				M_PrintWhite (cbx, MENU_LABEL_X, layout.list_top, "No catalogue matches.");
			else if (state == ADDON_CATALOG_REFRESHING || state == ADDON_CATALOG_ERROR || state == ADDON_CATALOG_UNAVAILABLE)
				M_PrintScroll (cbx, MENU_LABEL_X, layout.list_top, 32 * CHARACTER_SIZE,
					AddonCatalog_Message (), 0.0, true);
			else
				M_PrintWhite (cbx, MENU_LABEL_X, layout.list_top, vr ? "Aim at Refresh + trigger." : "F1/X or click Refresh.");
		}
		else
			M_PrintWhite (cbx, MENU_LABEL_X, layout.list_top, mods_search[0] ? "No installed mods match." : "No installed mods found.");
	}
	M_PrintWhite (cbx, 16, layout.search_text_y, vr ? "Filter:" : "Filter (Y):");
	if (M_Mods_PointerControl () == MOD_BROWSER_CONTROL_SEARCH)
		Draw_Character (cbx, 4, layout.search_text_y, 12 + ((int)(realtime * 4) & 1));
	M_DrawTextBox (cbx, 96, layout.search_box_y, MODS_SEARCH_FIELD_WIDTH, 1);
	{
		const int length = (int)strlen (mods_search);
		const int ofs = q_max (0, length + 1 - MODS_SEARCH_FIELD_WIDTH);
		int		 i;
		for (i = ofs; i < length; ++i)
			Draw_Character (cbx, 104 + (i - ofs) * CHARACTER_SIZE, layout.search_text_y, mods_search[i]);
		Draw_Character (cbx, 104 + (i - ofs) * CHARACTER_SIZE, layout.search_text_y, 10 + ((int)(realtime * 4) & 1));
	}

	M_Mouse_UpdateListCursor (&mods_cursor, 12, layout.list_right, layout.list_top, layout.row_height, mods_height, first_mod);
	/* Register the labelled controls with the common hover gate so the VR
	 * pointer can activate them as well as an ordinary mouse click. */
	for (int control = MOD_BROWSER_CONTROL_FIRST; control <= MOD_BROWSER_CONTROL_LAST; ++control)
		M_Mods_RegisterControl (ModBrowser_ControlRect (control), control);
	M_PrintWhite (cbx, 16, layout.search_box_y + 24, M_PromptLine (mods_catalogue_view ? "details" : "play", "back"));
	if (num_mods > 0)
		Draw_Character (cbx, MENU_CURSOR_X, layout.list_top + (mods_cursor - first_mod) * layout.row_height, 12 + ((int)(realtime * 4) & 1));
	if (num_mods > MAX_MODS_ON_SCREEN)
		M_DrawScrollbar (cbx, ModBrowser_ScrollbarX (MENU_SCROLLBAR_X, CHARACTER_SIZE, M_MenuCanvasVisibleRight ()),
			layout.list_top + CHARACTER_SIZE,
			(float)(first_mod) / (float)(num_mods - MAX_MODS_ON_SCREEN), MAX_MODS_ON_SCREEN - 2);
}

/* Back: leave the Downloads tab (cancelling its work), else close the menu. */
static void M_Mods_Back (void)
{
	if (AddonCatalog_State () == ADDON_CATALOG_INSTALLING)
		AddonCatalog_Cancel ();
	if (mods_catalogue_view)
	{
		if (AddonCatalog_State () == ADDON_CATALOG_REFRESHING)
			AddonCatalog_Cancel ();
		M_Mods_SetCatalogue (false);
		S_LocalSound ("misc/menu1.wav");
	}
	else
		M_Menu_Main_f ();
}

static void M_Mods_Key (int key)
{
	const mod_browser_layout_t layout = ModBrowser_Layout ();
	if (mods_keyboard)
	{
		M_Mods_KeyboardKey (key);
		return;
	}
	if (key == K_VR_RIGHT_STICK_UP)
		key = K_PGUP;
	else if (key == K_VR_RIGHT_STICK_DOWN)
		key = K_PGDN;
	if (mods_catalogue_view && mods_catalogue_details)
	{
		const int button = ModBrowser_DetailButtonAt (m_mouse_x, m_mouse_y, AddonCatalog_State () == ADDON_CATALOG_INSTALLING);
		if (key == K_MOUSE2 || key == K_ESCAPE || key == K_BBUTTON ||
			(key == K_MOUSE1 && button == MOD_BROWSER_CONTROL_BACK))
		{
			if (AddonCatalog_State () == ADDON_CATALOG_INSTALLING)
				AddonCatalog_Cancel ();
			mods_catalogue_details = false;
			S_LocalSound ("misc/menu1.wav");
			return;
		}
		if (key == K_MOUSE1)
		{
			if (button == MOD_BROWSER_CONTROL_CONFIRM && AddonCatalog_State () != ADDON_CATALOG_INSTALLING)
				M_Mods_ConfirmCatalogueInstall ();
			return;
		}
		if (key == K_ENTER || key == K_KP_ENTER || key == K_ABUTTON)
		{
			if (AddonCatalog_State () != ADDON_CATALOG_INSTALLING)
				M_Mods_ConfirmCatalogueInstall ();
			return;
		}
		return;
	}

	if (key == K_YBUTTON || (key == K_MOUSE1 && !scrollbar_grab &&
		ModBrowser_ControlAt (m_mouse_x, m_mouse_y) == MOD_BROWSER_CONTROL_SEARCH))
	{
		M_Mods_KeyboardSet (true);
		return;
	}

	/* A scrollbar drag re-sends Mouse1 every frame; never let it wander into
	 * the controls row and toggle the tab or refresh repeatedly. */
	if (key == K_MOUSE1 && !scrollbar_grab && m_mouse_y >= layout.controls_y && m_mouse_y < layout.controls_y + CHARACTER_SIZE)
	{
		const int control = ModBrowser_ControlAt (m_mouse_x, m_mouse_y);
		if (control >= MOD_BROWSER_CONTROL_INSTALLED && control <= MOD_BROWSER_CONTROL_CLOSE)
			M_Mods_ActivateControl (control);
		return;
	}

	if (key == K_TAB || key == K_LTHUMB || key == K_RTHUMB)
	{
		M_Mods_ActivateControl (mods_catalogue_view ? MOD_BROWSER_CONTROL_INSTALLED : MOD_BROWSER_CONTROL_DOWNLOADS);
		return;
	}

	if (key == K_F1 || key == K_XBUTTON)
	{
		M_Mods_ActivateControl (MOD_BROWSER_CONTROL_REFRESH);
		return;
	}
	/* Shared VR input maps the offhand stick/pad axes to arrows. Give tabs
	 * direct access without requiring a profile-specific click or keyboard. */
	if (V_TrackedSessionActive () && (key == K_LEFTARROW || key == K_RIGHTARROW))
	{
		M_Mods_ActivateControl (key == K_RIGHTARROW ? MOD_BROWSER_CONTROL_DOWNLOADS : MOD_BROWSER_CONTROL_INSTALLED);
		return;
	}

	if (key == K_BACKSPACE)
	{
		const size_t length = strlen (mods_search);
		if (length > 0)
		{
			mods_search[length - 1] = '\0';
			M_Mods_UpdateFilter ();
			S_LocalSound ("misc/menu1.wav");
		}
		return;
	}
	if (key == K_DEL && mods_search[0])
	{
		mods_search[0] = '\0';
		M_Mods_UpdateFilter ();
		S_LocalSound ("misc/menu1.wav");
		return;
	}

	if (M_Ticker_Key (&m_mods_ticker, key))
		return;

	if (M_HandleScrollBarKeys (key, &mods_cursor, &first_mod, num_mods, MAX_MODS_ON_SCREEN))
		return;

	switch (key)
	{
	case K_MOUSE2:
	case K_ESCAPE:
	case K_BBUTTON:
		M_Mods_Back ();
		break;

	case K_MOUSE1:
		if (ModBrowser_RowAt (m_mouse_x, m_mouse_y, q_min (MAX_MODS_ON_SCREEN, q_max (0, num_mods - first_mod))) < 0)
			break;
		if (mods_catalogue_view)
		{
			M_Mods_OpenCatalogueEntry (mods_cursor);
			break;
		}
		/* A mouse click activates only a visible mod row. */
		/* fall through */
	case K_ENTER:
	case K_KP_ENTER:
	case K_ABUTTON:
		if (mods_catalogue_view && num_mods > 0 && mods_cursor >= 0 && mods_cursor < num_mods)
			M_Mods_OpenCatalogueEntry (mods_cursor);
		else if (!mods_catalogue_view && num_mods > 0 && mods_cursor >= 0 && mods_cursor < num_mods)
			M_Mods_PlayInstalled (mods_filtered[mods_cursor]->name);
		break;
	}
}

static void M_Mods_Char (int key)
{
	size_t length;

	if (key < ' ' || key > '~')
		return;

	length = strlen (mods_search);
	if (length >= MODS_SEARCH_MAX)
		return;

	mods_search[length] = (char)key;
	mods_search[length + 1] = '\0';
	M_Mods_UpdateFilter ();
}

//=============================================================================
/* SERVER-REQUESTED ADD-ON DOWNLOAD */

static int M_ServerMod_PrintWrapped (cb_context_t *cbx, int x, int y, const char *text)
{
	const int columns = 36;
	const char *start = text ? text : "";

	while (*start)
	{
		const char *end, *space = NULL;
		char line[37];
		int length;

		while (*start == ' ')
			++start;
		if (!*start)
			break;

		end = start;
		while (*end && end - start < columns)
		{
			if (*end == ' ')
				space = end;
			++end;
		}
		if (*end && space)
			end = space;
		length = q_min ((int)sizeof (line) - 1, (int)(end - start));
		memcpy (line, start, length);
		line[length] = '\0';
		M_PrintWhite (cbx, x, y, line);
		y += CHARACTER_SIZE;
		start = end;
	}
	return y;
}

static int M_ServerMod_PrintField (cb_context_t *cbx, int x, int y,
	const char *label, const char *value)
{
	char field[256];
	q_snprintf (field, sizeof (field), "%s: %s", label,
		value && value[0] ? value : "(not provided)");
	return M_ServerMod_PrintWrapped (cbx, x, y, field);
}

void M_Menu_ServerModDownload_f (void)
{
	M_MenuChanged ();
	IN_Deactivate (modestate == MS_WINDOWED);
	key_dest = key_menu;
	m_state = m_servermod;
	m_servermod_cursor = 0;
	m_servermod_opened = realtime;
	m_servermod_accept_sent = false;
	m_entersound = true;
}

void M_ServerModDownload_Close (void)
{
	if (m_state != m_servermod)
		return;
	IN_Activate ();
	key_dest = key_game;
	m_state = m_none;
}

static void M_DrawProgressBar (cb_context_t *cbx, int x, int y, int width, double fraction)
{
	const int height = 10;
	fraction = CLAMP (0.0, fraction, 1.0);
	Draw_Fill (cbx, x, y, width, height, 6, 1.0f);
	Draw_Fill (cbx, x + 1, y + 1, width - 2, height - 2, 0, 1.0f);
	if (fraction > 0)
		Draw_Fill (cbx, x + 2, y + 2, (float)((width - 4) * fraction), height - 4, 228, 1.0f);
}

static const char *M_FormatSize (double bytes, char *out, size_t size)
{
	if (bytes >= 1024.0 * 1024.0 * 1024.0)
		q_snprintf (out, size, "%.2f GB", bytes / (1024.0 * 1024.0 * 1024.0));
	else if (bytes >= 1024.0 * 1024.0)
		q_snprintf (out, size, "%.1f MB", bytes / (1024.0 * 1024.0));
	else
		q_snprintf (out, size, "%.0f KB", bytes / 1024.0);
	return out;
}

static const char *M_FormatTime (double seconds, char *out, size_t size)
{
	const int left = (int)CLAMP (1.0, seconds, 359999.0);
	if (left >= 3600)
		q_snprintf (out, size, "%d h %02d min left", left / 3600, left / 60 % 60);
	else if (left >= 60)
		q_snprintf (out, size, "%d min %02d s left", left / 60, left % 60);
	else
		q_snprintf (out, size, "%d s left", left);
	return out;
}

/* A list of choices that also works with the laser pointer. */
static void M_DrawChoices (cb_context_t *cbx, int y, const char *const *labels, int count, int *cursor)
{
	*cursor = CLAMP (0, *cursor, count - 1);
	for (int i = 0; i < count; ++i)
	{
		M_Print (cbx, 48, y + i * 12, labels[i]);
		M_Mouse_UpdateCursor (cursor, 24, 296, y + i * 12, 12, i);
	}
	Draw_Character (cbx, 32, y + *cursor * 12, 12 + ((int)(realtime * 4) & 1));
}

typedef enum
{
	SERVERMOD_UPDATE,
	SERVERMOD_JOIN,
	SERVERMOD_CANCEL
} servermod_choice_t;

/* The screens about the server's own files and version. */
static int M_ServerMod_Choices (const cl_servermod_info_t *info, const char *labels[3], servermod_choice_t choices[3])
{
	int count = 0;
	if (info->phase == CL_SERVERMOD_VERSION)
	{
		game_update_info_t update;
		GameUpdate_GetInfo (&update);
		if (update.state != GAME_UPDATE_CURRENT)
		{
			labels[count] = "Update the game";
			choices[count++] = SERVERMOD_UPDATE;
		}
		labels[count] = "Join anyway";
		choices[count++] = SERVERMOD_JOIN;
	}
	else if (info->own_copy)
	{
		labels[count] = "Join with my own files";
		choices[count++] = SERVERMOD_JOIN;
	}
	labels[count] = "Cancel";
	choices[count++] = SERVERMOD_CANCEL;
	return count;
}

static qboolean M_ServerMod_HasChoices (const cl_servermod_info_t *info)
{
	return info->phase == CL_SERVERMOD_VERSION || info->phase == CL_SERVERMOD_TRANSFER ||
		(info->phase == CL_SERVERMOD_ERROR && info->own_copy);
}

static void M_ServerMod_DrawTransfer (cb_context_t *cbx, const cl_servermod_info_t *info)
{
	const char		  *labels[3];
	servermod_choice_t choices[3];
	const int		   count = M_ServerMod_Choices (info, labels, choices);
	char			   done[24], total[24], left[32];
	int				   y = 36;

	M_DrawTransPic (cbx, 16, 4, Draw_CachePic ("gfx/qplaque.lmp"));
	M_DrawTextBox (cbx, 8, 24, 36, 18);
	if (info->phase == CL_SERVERMOD_VERSION)
	{
		game_update_info_t update;
		GameUpdate_GetInfo (&update);
		M_PrintWhite (cbx, 112, 8, "NEWER SERVER");
		M_PrintWhite (cbx, 24, y, va ("Server version:  %s", info->server_version));
		M_PrintWhite (cbx, 24, y + 10, va ("Your version:    %s", QSVR_VERSION));
		y = M_ServerMod_PrintWrapped (cbx, 24, y + 28,
			"This server runs a newer version of the game. You can still join, but some things may not work.");
		if (update.state == GAME_UPDATE_CURRENT)
			M_ServerMod_PrintWrapped (cbx, 24, y + 8, "No newer release is available yet.");
		else if (update.state == GAME_UPDATE_AVAILABLE)
			M_ServerMod_PrintWrapped (cbx, 24, y + 8, va ("Version %s is ready to download.", update.latest));
	}
	else if (info->phase == CL_SERVERMOD_ERROR)
	{
		M_PrintWhite (cbx, 112, 8, "SERVER MOD");
		y = M_ServerMod_PrintField (cbx, 24, y, "Mod", info->game);
		y = M_ServerMod_PrintWrapped (cbx, 24, y + 8, "The server's files could not be fetched:");
		M_ServerMod_PrintWrapped (cbx, 24, y, info->message);
	}
	else
	{
		modtransfer_info_t transfer;
		ModTransfer_GetInfo (&transfer);
		M_PrintWhite (cbx, 112, 8, "SERVER MOD");
		if (info->game[0])
			y = M_ServerMod_PrintField (cbx, 24, y, "Mod", info->game);
		if (transfer.bytes_total)
		{
			const double fraction = (double)transfer.bytes_done / (double)transfer.bytes_total;
			y = M_ServerMod_PrintWrapped (cbx, 24, y + 4, transfer.installed ?
				"Your copy differs from the server's. Getting a separate copy for this server; your own files stay as they are." :
				"You do not have this mod yet. Downloading it from the server.");
			y += 8;
			M_DrawProgressBar (cbx, 24, y, 272, fraction);
			y += 14;
			M_PrintWhite (cbx, 24, y, va ("%3d%%  %s of %s", (int)(fraction * 100.0),
				M_FormatSize ((double)transfer.bytes_done, done, sizeof (done)),
				M_FormatSize ((double)transfer.bytes_total, total, sizeof (total))));
			y += 10;
			if (transfer.state == MODTRANSFER_DOWNLOADING && transfer.bytes_per_second > 1)
			{
				M_PrintWhite (cbx, 24, y, va ("%s/s, %s", M_FormatSize (transfer.bytes_per_second, done, sizeof (done)),
					M_FormatTime ((double)(transfer.bytes_total - transfer.bytes_done) / transfer.bytes_per_second, left, sizeof (left))));
				y += 10;
				M_Print (cbx, 24, y, va ("%.36s", transfer.file));
			}
			else if (transfer.message[0])
				M_ServerMod_PrintWrapped (cbx, 24, y, transfer.message);
		}
		else
			M_ServerMod_PrintWrapped (cbx, 24, y + 8, transfer.message[0] ? transfer.message : "Please wait...");
	}
	M_DrawChoices (cbx, 172 - count * 12, labels, count, &m_servermod_cursor);
	{
		const char *line = M_PromptLine ("select", "cancel");
		M_Print (cbx, (320 - (int)strlen (line) * CHARACTER_SIZE) / 2, 188, line);
	}
}

static void M_ServerModDownload_Draw (cb_context_t *cbx)
{
	cl_servermod_info_t info;
	char detail[64];
	int y, action_y;
	qboolean prompt;

	if (!CL_ServerModDownload_GetInfo (&info))
	{
		M_Menu_Main_f ();
		return;
	}

	if (M_ServerMod_HasChoices (&info))
	{
		M_ServerMod_DrawTransfer (cbx, &info);
		return;
	}
	prompt = info.phase == CL_SERVERMOD_PROMPT && !m_servermod_accept_sent;
	M_DrawTransPic (cbx, 16, 4, Draw_CachePic ("gfx/qplaque.lmp"));
	M_PrintWhite (cbx, 112, 8, "SERVER ADD-ON");
	M_DrawTextBox (cbx, 8, 24, 38, 20);

	y = 32;
	if (prompt)
	{
		M_PrintWhite (cbx, 24, y, "The server requires this add-on:");
		y += CHARACTER_SIZE;
		y = M_ServerMod_PrintField (cbx, 24, y, "Name", info.name);
		y = M_ServerMod_PrintField (cbx, 24, y, "Gamedir", info.game);
		y = M_ServerMod_PrintField (cbx, 24, y, "Author", info.author);
		y = M_ServerMod_PrintField (cbx, 24, y, "Description", info.description);
		q_snprintf (detail, sizeof (detail), "Package size: %d bytes", info.size);
		y = M_ServerMod_PrintWrapped (cbx, 24, y, detail);
		if (info.verified)
			y = M_ServerMod_PrintWrapped (cbx, 24, y, "Package marked verified by catalogue.");
		else
		{
			y = M_ServerMod_PrintWrapped (cbx, 24, y,
				"UNVERIFIED: no digest or checksum.");
			y = M_ServerMod_PrintWrapped (cbx, 24, y,
				"Download only if you trust this server.");
		}

		action_y = q_max (132, y + 4);
		M_Print (cbx, 48, action_y, "Download & Connect");
		M_Print (cbx, 48, action_y + 12, "Cancel");
		M_Mouse_UpdateCursor (&m_servermod_cursor, 24, 296, action_y, 12, 0);
		M_Mouse_UpdateCursor (&m_servermod_cursor, 24, 296, action_y + 12, 12, 1);
		Draw_Character (cbx, 32, action_y + m_servermod_cursor * 12,
			12 + ((int)(realtime * 4) & 1));
	}
	else
	{
		if (info.name[0])
			y = M_ServerMod_PrintField (cbx, 24, y, "Name", info.name);
		y = M_ServerMod_PrintField (cbx, 24, y, "Gamedir", info.game);

		switch (info.phase)
		{
		case CL_SERVERMOD_VERSION:
		case CL_SERVERMOD_TRANSFER:
			break;
		case CL_SERVERMOD_CHECKING:
			M_PrintWhite (cbx, 24, y, "Checking the add-on catalogue...");
			y += CHARACTER_SIZE;
			break;
		case CL_SERVERMOD_INSTALLING:
			M_PrintWhite (cbx, 24, y, "Downloading and installing...");
			y += CHARACTER_SIZE;
			break;
		case CL_SERVERMOD_ERROR:
			M_PrintWhite (cbx, 24, y, "Unable to prepare the server add-on:");
			y += CHARACTER_SIZE;
			break;
		case CL_SERVERMOD_PROMPT:
			M_PrintWhite (cbx, 24, y, "Starting the requested download...");
			y += CHARACTER_SIZE;
			break;
		}
		if (info.message[0])
			y = M_ServerMod_PrintField (cbx, 24, y, "Status", info.message);
		if (!info.verified && info.phase != CL_SERVERMOD_CHECKING &&
			info.phase != CL_SERVERMOD_ERROR)
			y = M_ServerMod_PrintWrapped (cbx, 24, y,
				"UNVERIFIED: no digest/checksum.");
		if (info.phase == CL_SERVERMOD_INSTALLING && info.size > 0)
		{
			double progress = (double)AddonCatalog_Progress ();
			const double total = (double)info.size;
			int percent;

			if (!isfinite (progress) || progress < 0.0)
				progress = 0.0;
			if (progress > total)
				progress = total;
			/* Keep multiplication out of integer arithmetic: package sizes can
			 * reach 512 MiB, while the displayed percentage remains 0..100. */
			percent = (int)(progress * 100.0 / total);
			q_snprintf (detail, sizeof (detail), "Download: %d%% (%.0f/%.0f bytes)",
				percent, progress, total);
			y = M_ServerMod_PrintWrapped (cbx, 24, y, detail);
			M_DrawProgressBar (cbx, 24, y + 4, 272, progress / total);
		}

		action_y = 160;
		M_Print (cbx, 48, action_y, "Cancel and Return to Menu");
		M_Mouse_UpdateCursor (&m_servermod_cursor, 24, 296, action_y, 12, 0);
		Draw_Character (cbx, 32, action_y, 12 + ((int)(realtime * 4) & 1));
	}

	if (V_TrackedSessionActive ())
		M_Print (cbx, 8, 192, VR_InputDominantPhysicalHand () == 0 ?
			"L-Trigger/R-A: select L-B: cancel" :
			"R-Trigger/L-A: select R-B: cancel");
	else
		M_Print (cbx, 48, 192, "Enter/A: select  Esc/B: cancel");
}

static void M_ServerModDownload_ReturnToMain (void)
{
	M_Menu_Main_f ();
}

static void M_ServerMod_Choose (const cl_servermod_info_t *info)
{
	const char		  *labels[3];
	servermod_choice_t choices[3];
	const int		   count = M_ServerMod_Choices (info, labels, choices);

	/* The press that started the connection may still be on its way. */
	if (realtime - m_servermod_opened < 0.4)
		return;
	S_LocalSound ("misc/menu2.wav");
	switch (choices[CLAMP (0, m_servermod_cursor, count - 1)])
	{
	case SERVERMOD_UPDATE:
	{
		char server[MAX_OSPATH];
		q_strlcpy (server, CL_JoiningServer (), sizeof (server));
		CL_ServerModDownload_Cancel ();
		M_Menu_Update_f ();
		q_strlcpy (m_update_server, server, sizeof (m_update_server));
		GameUpdate_Install ();
		break;
	}
	case SERVERMOD_JOIN:
		m_servermod_cursor = 0;
		m_servermod_opened = realtime;
		CL_ServerModDownload_JoinAnyway ();
		break;
	case SERVERMOD_CANCEL:
		M_ServerModDownload_ReturnToMain ();
		break;
	}
}

static void M_ServerModDownload_Key (int key)
{
	cl_servermod_info_t info;

	if (!CL_ServerModDownload_GetInfo (&info))
	{
		M_Menu_Main_f ();
		return;
	}
	if (M_ServerMod_HasChoices (&info))
	{
		const char		  *labels[3];
		servermod_choice_t choices[3];
		const int		   count = M_ServerMod_Choices (&info, labels, choices);
		switch (key)
		{
		case K_UPARROW:
		case K_MWHEELUP:
			S_LocalSound ("misc/menu1.wav");
			m_servermod_cursor = (m_servermod_cursor + count - 1) % count;
			return;
		case K_DOWNARROW:
		case K_MWHEELDOWN:
			S_LocalSound ("misc/menu1.wav");
			m_servermod_cursor = (m_servermod_cursor + 1) % count;
			return;
		case K_MOUSE1:
		case K_ENTER:
		case K_KP_ENTER:
		case K_ABUTTON:
			M_ServerMod_Choose (&info);
			return;
		}
	}

	switch (key)
	{
	case K_MOUSE2:
	case K_ESCAPE:
	case K_BBUTTON:
		M_ServerModDownload_ReturnToMain ();
		return;

	case K_UPARROW:
	case K_DOWNARROW:
	case K_LEFTARROW:
	case K_RIGHTARROW:
	case K_MWHEELUP:
	case K_MWHEELDOWN:
		if (info.phase == CL_SERVERMOD_PROMPT && !m_servermod_accept_sent)
		{
			m_servermod_cursor ^= 1;
			S_LocalSound ("misc/menu1.wav");
		}
		return;

	case K_MOUSE1:
	case K_ENTER:
	case K_KP_ENTER:
	case K_ABUTTON:
		if (info.phase == CL_SERVERMOD_PROMPT && !m_servermod_accept_sent)
		{
			if (m_servermod_cursor == 0)
			{
				/* Latch before calling the backend in case it updates asynchronously. */
				m_servermod_accept_sent = true;
				S_LocalSound ("misc/menu2.wav");
				CL_ServerModDownload_Accept ();
			}
			else
				M_ServerModDownload_ReturnToMain ();
		}
		else
			M_ServerModDownload_ReturnToMain ();
		return;
	}
}

//=============================================================================
/* GAME UPDATE */

typedef enum
{
	UPDATE_INSTALL,
	UPDATE_RESTART,
	UPDATE_CHECK,
	UPDATE_PAGE,
	UPDATE_CANCEL,
	UPDATE_AUTOMATIC,
	UPDATE_BACK
} update_choice_t;

static int m_update_cursor;

static void M_Menu_Update_f (void)
{
	M_MenuChanged ();
	IN_DeactivateForMenu ();
	key_dest = key_menu;
	m_state = m_update;
	m_entersound = true;
	m_update_cursor = 0;
	m_update_server[0] = 0;
	GameUpdate_Check (false);
}

static int M_Update_Choices (const game_update_info_t *info, const char *labels[5], update_choice_t choices[5])
{
	int count = 0;
#define ADD(choice, label) (labels[count] = (label), choices[count++] = (choice))
	switch (info->state)
	{
	case GAME_UPDATE_AVAILABLE:
		ADD (UPDATE_INSTALL, "Download and install");
		break;
	case GAME_UPDATE_READY:
		ADD (UPDATE_RESTART, m_update_server[0] ? "Restart and join the server" : "Restart now");
		break;
	case GAME_UPDATE_CHECKING:
	case GAME_UPDATE_DOWNLOADING:
		ADD (UPDATE_CANCEL, "Cancel");
		break;
	case GAME_UPDATE_INSTALLING:
		break;
	default:
		ADD (UPDATE_CHECK, "Check now");
		break;
	}
	if (info->state == GAME_UPDATE_AVAILABLE || info->state == GAME_UPDATE_ERROR)
		ADD (UPDATE_PAGE, "Open the download page");
	ADD (UPDATE_AUTOMATIC, cl_updatecheck.value ? "Check automatically: on" : "Check automatically: off");
	ADD (UPDATE_BACK, info->state == GAME_UPDATE_READY ? "Later" : "Back");
#undef ADD
	return count;
}

static void M_Update_Draw (cb_context_t *cbx)
{
	game_update_info_t info;
	const char		  *labels[5];
	update_choice_t	   choices[5];
	char			   done[24], total[24];
	int				   count, y = 36;

	GameUpdate_GetInfo (&info);
	count = M_Update_Choices (&info, labels, choices);
	M_DrawTransPic (cbx, 16, 4, Draw_CachePic ("gfx/qplaque.lmp"));
	M_PrintWhite (cbx, 116, 8, "GAME UPDATE");
	M_DrawTextBox (cbx, 8, 24, 36, 18);
	M_PrintWhite (cbx, 24, y, va ("Installed version:  %s", QSVR_VERSION));
	M_PrintWhite (cbx, 24, y + 10, va ("Latest release:     %s", info.latest[0] ? info.latest : "unknown"));
	y += 28;
	switch (info.state)
	{
	case GAME_UPDATE_AVAILABLE:
		M_ServerMod_PrintWrapped (cbx, 24, y, "A newer version can be installed. Your settings, saves and mods are kept.");
		break;
	case GAME_UPDATE_DOWNLOADING:
		if (info.bytes_total)
		{
			const double fraction = (double)info.bytes_done / (double)info.bytes_total;
			M_PrintWhite (cbx, 24, y, "Downloading from GitHub...");
			M_DrawProgressBar (cbx, 24, y + 14, 272, fraction);
			M_PrintWhite (cbx, 24, y + 28, va ("%3d%%  %s of %s", (int)(fraction * 100.0),
				M_FormatSize ((double)info.bytes_done, done, sizeof (done)), M_FormatSize ((double)info.bytes_total, total, sizeof (total))));
		}
		break;
	case GAME_UPDATE_READY:
		M_ServerMod_PrintWrapped (cbx, 24, y, va ("Version %s is installed. It is used from the next start of the game.", info.latest));
		break;
	default:
		M_ServerMod_PrintWrapped (cbx, 24, y, info.message);
		break;
	}
	M_DrawChoices (cbx, 172 - count * 12, labels, count, &m_update_cursor);
	{
		const char *line = M_PromptLine ("select", "back");
		M_Print (cbx, (320 - (int)strlen (line) * CHARACTER_SIZE) / 2, 188, line);
	}
}

static void M_Update_Key (int key)
{
	game_update_info_t info;
	const char		  *labels[5];
	update_choice_t	   choices[5];
	int				   count;

	GameUpdate_GetInfo (&info);
	count = M_Update_Choices (&info, labels, choices);
	m_update_cursor = CLAMP (0, m_update_cursor, count - 1);
	switch (key)
	{
	case K_MOUSE2:
	case K_ESCAPE:
	case K_BBUTTON:
		M_Menu_Options_f ();
		return;
	case K_UPARROW:
	case K_MWHEELUP:
		S_LocalSound ("misc/menu1.wav");
		m_update_cursor = (m_update_cursor + count - 1) % count;
		return;
	case K_DOWNARROW:
	case K_MWHEELDOWN:
		S_LocalSound ("misc/menu1.wav");
		m_update_cursor = (m_update_cursor + 1) % count;
		return;
	case K_MOUSE1:
	case K_ENTER:
	case K_KP_ENTER:
	case K_ABUTTON:
		break;
	default:
		return;
	}
	S_LocalSound ("misc/menu2.wav");
	switch (choices[m_update_cursor])
	{
	case UPDATE_INSTALL:
		GameUpdate_Install ();
		break;
	case UPDATE_RESTART:
		Cbuf_AddText (m_update_server[0] ? va ("game_update restart \"%s\"\n", m_update_server) : "game_update restart\n");
		break;
	case UPDATE_CHECK:
		GameUpdate_Check (true);
		break;
	case UPDATE_PAGE:
		GameUpdate_OpenReleasePage ();
		break;
	case UPDATE_CANCEL:
		GameUpdate_Cancel ();
		break;
	case UPDATE_AUTOMATIC:
		Cvar_SetValueQuick (&cl_updatecheck, !cl_updatecheck.value);
		break;
	case UPDATE_BACK:
		M_Menu_Options_f ();
		break;
	}
}

//=============================================================================
/* MAPS MENU (from Ironwail) */

/*
================
M_DrawQuakeBar
================
*/
static void M_DrawQuakeBar (cb_context_t *cbx, int x, int y, int cols)
{
	Draw_Character (cbx, x, y, '\35');
	x += CHARACTER_SIZE;
	cols -= 2;
	while (cols-- > 0)
	{
		Draw_Character (cbx, x, y, '\36');
		x += CHARACTER_SIZE;
	}
	Draw_Character (cbx, x, y, '\37');
}

/*
================
M_DrawEllipsisBar
================
*/
static void M_DrawEllipsisBar (cb_context_t *cbx, int x, int y, int cols)
{
	while (cols > 0)
	{
		Draw_Character (cbx, x, y, '.' | 0x80);
		cols -= 2;
		x += CHARACTER_SIZE * 2;
	}
}

typedef struct
{
	const char			  *name;
	const filelist_item_t *source;
	int					   mapidx;
	qboolean			   active;
} mapitem_t;

static struct
{
	int				 cursor;
	int				 scroll;
	int				 numitems;
	int				 mapcount; // not all items represent actual maps!
	int				 prev_cursor;
	menuticker_t	 ticker;
	menulistlayout_t layout;
	mapitem_t		*items;
	struct
	{
		int	 len;
		char text[33];
	} search;
} mapsmenu;

static const char *M_Maps_GetMessage (const mapitem_t *item)
{
	if (!item->source)
		return item->name;
	return ExtraMaps_GetMessage (item->source);
}

static qboolean M_Maps_IsActive (const char *map)
{
	return cls.state == ca_connected && cls.signon == SIGNONS && !strcmp (cl.mapname, map);
}

static void M_Maps_AddDecoration (const char *text)
{
	mapitem_t item;
	memset (&item, 0, sizeof (item));
	item.name = text;
	item.mapidx = -1;
	VEC_PUSH (mapsmenu.items, item);
	mapsmenu.numitems++;
}

static void M_Maps_AddSeparator (maptype_t before, maptype_t after)
{
#define QBAR "\35\36\37"

	if (after >= MAPTYPE_ID_START)
	{
		if (before < MAPTYPE_ID_START)
		{
			M_Maps_AddDecoration ("");
			M_Maps_AddDecoration (QBAR " Original Quake levels " QBAR);
		}
		M_Maps_AddDecoration ("");
	}
	else if (after >= MAPTYPE_CUSTOM_ID_START && before < MAPTYPE_CUSTOM_ID_START)
	{
		M_Maps_AddDecoration ("");
		M_Maps_AddDecoration (QBAR " Custom Quake levels " QBAR);
		M_Maps_AddDecoration ("");
	}
	else if (after >= MAPTYPE_MOD_START && before < MAPTYPE_MOD_START)
	{
		M_Maps_AddDecoration ("");
		M_Maps_AddDecoration (QBAR " Official mod levels " QBAR);
		M_Maps_AddDecoration ("");
	}

#undef QBAR
}

static qboolean M_Maps_IsSelectable (int index)
{
	return mapsmenu.items[index].source != NULL;
}

static qboolean M_Maps_Match (int index)
{
	return mapsmenu.items[index].mapidx >= 0 && ExtraMaps_Match (mapsmenu.items[index].source, mapsmenu.search.text);
}

static void M_Maps_ClearSearch (void)
{
	mapsmenu.search.len = 0;
	mapsmenu.search.text[0] = '\0';
}

static int M_Maps_GetOverflow (void)
{
	return mapsmenu.numitems - mapsmenu.layout.rows;
}

static void M_Maps_ClampScroll (void)
{
	mapsmenu.scroll = CLAMP (0, mapsmenu.scroll, q_max (M_Maps_GetOverflow (), 0));
}

static void M_Maps_AutoScroll (void)
{
	if (mapsmenu.numitems <= mapsmenu.layout.rows)
		return;
	if (mapsmenu.cursor < mapsmenu.scroll)
	{
		mapsmenu.scroll = mapsmenu.cursor;
		// show decorations right above the selected item (e.g. a section header)
		while (mapsmenu.scroll > 0 && mapsmenu.scroll > mapsmenu.cursor - mapsmenu.layout.rows + 1 && !M_Maps_IsSelectable (mapsmenu.scroll - 1))
			--mapsmenu.scroll;
	}
	else if (mapsmenu.cursor >= mapsmenu.scroll + mapsmenu.layout.rows)
		mapsmenu.scroll = mapsmenu.cursor - mapsmenu.layout.rows + 1;
	M_Maps_ClampScroll ();
}

static void M_Maps_UpdateLayout (void)
{
	if (M_ListLayout (&mapsmenu.layout))
	{
		M_Maps_ClampScroll ();
		M_Maps_AutoScroll ();
	}
}

static void M_Maps_CenterCursor (void)
{
	if (mapsmenu.cursor >= mapsmenu.layout.rows)
		mapsmenu.scroll = mapsmenu.cursor - mapsmenu.layout.rows / 2; // keep centered
	else
		mapsmenu.scroll = 0;
	M_Maps_ClampScroll ();
}

static qboolean M_Maps_SelectNextMatch (qboolean (*match_fn) (int idx), int start, int dir, qboolean wrap)
{
	int i, j;

	if (mapsmenu.numitems <= 0)
		return false;

	if (!wrap)
		start = CLAMP (0, start, mapsmenu.numitems - 1);

	for (i = 0, j = start; i < mapsmenu.numitems; i++, j += dir)
	{
		if (j < 0)
		{
			if (!wrap)
				return false;
			j = mapsmenu.numitems - 1;
		}
		else if (j >= mapsmenu.numitems)
		{
			if (!wrap)
				return false;
			j = 0;
		}
		if (!M_Maps_IsSelectable (j))
			continue;
		if (!match_fn || match_fn (j))
		{
			mapsmenu.cursor = j;
			M_Maps_AutoScroll ();
			return true;
		}
	}

	return false;
}

static qboolean M_Maps_SelectNextSearchMatch (int start, int dir)
{
	return M_Maps_SelectNextMatch (M_Maps_Match, start, dir, true);
}

static qboolean M_Maps_SelectNextActive (int start, int dir, qboolean wrap)
{
	return M_Maps_SelectNextMatch (NULL, start, dir, wrap);
}

static void M_Maps_UpdateMouseSelection (void)
{
	if (mapsmenu.cursor < mapsmenu.scroll)
		M_Maps_SelectNextActive (mapsmenu.scroll, 1, false);
	else if (mapsmenu.cursor >= mapsmenu.scroll + mapsmenu.layout.rows)
		M_Maps_SelectNextActive (mapsmenu.scroll + mapsmenu.layout.rows - 1, -1, false);
}

static void M_Maps_Init (void)
{
	int				 i, active;
	maptype_t		 type, prev_type;
	filelist_item_t *item;

	M_Maps_ClearSearch ();
	mapsmenu.cursor = -1;
	mapsmenu.scroll = 0;
	mapsmenu.numitems = 0;
	mapsmenu.mapcount = 0;
	VEC_CLEAR (mapsmenu.items);

	M_Ticker_Init (&mapsmenu.ticker);

	for (i = 0, active = -1, prev_type = (maptype_t)-1; (item = ExtraMaps_NextLevel (&i)) != NULL;)
	{
		mapitem_t map;

		type = ExtraMaps_GetType (item);
		if (prev_type != (maptype_t)-1 && prev_type != type)
			M_Maps_AddSeparator (prev_type, type);
		prev_type = type;

		map.name = item->name;
		map.active = M_Maps_IsActive (item->name);
		map.source = item;
		map.mapidx = mapsmenu.mapcount++;
		if (map.active)
			active = VEC_SIZE (mapsmenu.items);
		if ((map.active && !cls.demoplayback) || (mapsmenu.cursor == -1 && ExtraMaps_IsStart (type)))
			mapsmenu.cursor = VEC_SIZE (mapsmenu.items);
		VEC_PUSH (mapsmenu.items, map);
		mapsmenu.numitems++;
	}

	if (mapsmenu.cursor == -1)
		mapsmenu.cursor = (active != -1) ? active : 0;

	M_Maps_UpdateLayout ();
	M_Maps_CenterCursor ();

	mapsmenu.prev_cursor = mapsmenu.cursor;
}

static void M_Menu_Maps_f (void)
{
	M_MenuChanged ();
	IN_DeactivateForMenu ();
	key_dest = key_menu;
	m_state = m_maps;
	m_entersound = true;
	M_Maps_Init ();
}

static void M_Menu_Maps_Cmd_f (void)
{
	M_Menu_Maps_f ();

	// handle optional map argument
	if (Cmd_Argc () >= 2)
	{
		char   mapname[MAX_QPATH];
		size_t i;

		COM_StripExtension (Cmd_Argv (1), mapname, sizeof (mapname));

		for (i = 0; i < VEC_SIZE (mapsmenu.items); i++)
			if (q_strcasecmp (mapname, mapsmenu.items[i].name) == 0)
				break;

		if (i == VEC_SIZE (mapsmenu.items))
		{
			Con_SafePrintf ("Couldn't find map \"%s\".\n", mapname);
			return;
		}

		mapsmenu.cursor = i;
		M_Maps_UpdateLayout ();
		M_Maps_CenterCursor ();
		M_SetSkillMenuMap (mapname);
		M_Menu_Skill_f ();
	}
}

static void M_Maps_UpdateMouse (void)
{
	int i, yrel, numvis;

	if (scrollbar_grab || slider_grab)
		return;
	if (m_mouse_x < mapsmenu.layout.x - CHARACTER_SIZE || m_mouse_x > mapsmenu.layout.x + mapsmenu.layout.cols * CHARACTER_SIZE)
		return;

	yrel = m_mouse_y - mapsmenu.layout.top;
	numvis = q_min (mapsmenu.scroll + mapsmenu.layout.rows, mapsmenu.numitems) - mapsmenu.scroll;
	if (!numvis || yrel < 0)
		return;
	i = yrel / CHARACTER_SIZE;
	if (i >= numvis)
		return;

	i += mapsmenu.scroll;
	if (M_Maps_IsSelectable (i))
	{
		m_mouse_hover_state = m_state;
		m_mouse_hover_cursor = &mapsmenu.cursor;
		m_mouse_hover_value = i;
	}
	if (!m_mouse_moved)
		return;
	if (mapsmenu.cursor == i)
		return;

	if (!M_Maps_IsSelectable (i))
	{
		// snap to the closest selectable item instead (from Ironwail)
		int firstvis = mapsmenu.scroll;
		int before, after;
		yrel += firstvis * CHARACTER_SIZE;

		for (before = i - 1; before >= firstvis; before--)
			if (M_Maps_IsSelectable (before))
				break;
		for (after = i + 1; after < firstvis + numvis; after++)
			if (M_Maps_IsSelectable (after))
				break;

		if (before >= firstvis && after < firstvis + numvis)
		{
			int distbefore = yrel - CHARACTER_SIZE / 2 - before * CHARACTER_SIZE;
			int distafter = after * CHARACTER_SIZE + CHARACTER_SIZE / 2 - yrel;
			i = distbefore < distafter ? before : after;
		}
		else if (before >= firstvis)
			i = before;
		else if (after < firstvis + numvis)
			i = after;
		else
			return;

		if (mapsmenu.cursor == i)
			return;
	}

	mapsmenu.cursor = i;
}

static void M_Maps_Draw (cb_context_t *cbx)
{
	const char *str;
	int			x, y, i, j, cols;
	int			firstvis, numvis;
	int			firstvismap, numvismaps;
	int			namecols, desccols;

	M_Maps_UpdateLayout ();
	M_Maps_UpdateMouse ();

	x = mapsmenu.layout.x;
	cols = mapsmenu.layout.cols;
	namecols = mapsmenu.layout.namecols;
	desccols = cols - 1 - namecols;

	if (mapsmenu.prev_cursor != mapsmenu.cursor)
	{
		mapsmenu.prev_cursor = mapsmenu.cursor;
		M_Ticker_Init (&mapsmenu.ticker);
	}
	else
		M_Ticker_Update (&mapsmenu.ticker);

	// to trigger scroll faster
	M_Ticker_Update (&mapsmenu.ticker);

	M_PrintWhite (cbx, x, mapsmenu.layout.top - 24, "Levels");
	M_DrawQuakeBar (cbx, x - CHARACTER_SIZE, mapsmenu.layout.top - 16, namecols + 1);
	M_DrawQuakeBar (cbx, x + namecols * CHARACTER_SIZE, mapsmenu.layout.top - 16, cols + 1 - namecols);

	y = mapsmenu.layout.top;

	firstvismap = -1;
	numvismaps = 0;
	firstvis = mapsmenu.scroll;
	numvis = q_min (firstvis + mapsmenu.layout.rows, mapsmenu.numitems) - firstvis;
	for (i = 0; i < numvis; i++)
	{
		int				 idx = i + firstvis;
		const mapitem_t *item = &mapsmenu.items[idx];
		const char		*message = M_Maps_GetMessage (item);
		int				 mask = item->active ? 128 : 0;
		qboolean		 selected = (idx == mapsmenu.cursor);

		if (!item->source)
		{
			M_PrintWhite (cbx, x + (cols - strlen (item->name)) / 2 * CHARACTER_SIZE, y + i * CHARACTER_SIZE, item->name);
		}
		else
		{
			char buf[256];
			if (mapsmenu.search.len > 0)
				COM_TintSubstring (item->name, mapsmenu.search.text, buf, sizeof (buf));
			else
				q_strlcpy (buf, item->name, sizeof (buf));

			if (firstvismap == -1)
				firstvismap = item->mapidx;
			numvismaps++;

			for (j = 0; j < namecols - 2 && buf[j]; j++)
				Draw_Character (cbx, x + j * CHARACTER_SIZE, y + i * CHARACTER_SIZE, buf[j] ^ mask);

			if (!message || message[0])
			{
				if (!message) // still parsing, show a fully dotted line
				{
					int dots = q_min (desccols, (int)sizeof (buf) - 1);
					memset (buf, '.' | 0x80, dots);
					buf[dots] = '\0';
				}
				else if (mapsmenu.search.len > 0)
					COM_TintSubstring (message, mapsmenu.search.text, buf, sizeof (buf));
				else
					q_strlcpy (buf, message, sizeof (buf));

				GL_SetCanvasColor (1, 1, 1, 0.375f);
				for (/**/; j < namecols; j++)
					Draw_Character (cbx, x + j * CHARACTER_SIZE, y + i * CHARACTER_SIZE, '.' | mask);
				if (message)
					GL_SetCanvasColor (1, 1, 1, 1);

				M_PrintScroll (
					cbx, x + namecols * CHARACTER_SIZE, y + i * CHARACTER_SIZE, desccols * CHARACTER_SIZE, buf, selected ? mapsmenu.ticker.scroll_time : 0.0,
					true);

				if (!message)
					GL_SetCanvasColor (1, 1, 1, 1);
			}
		}

		if (selected)
			Draw_Character (cbx, x - CHARACTER_SIZE, y + i * CHARACTER_SIZE, 12 + ((int)(realtime * 4) & 1));
	}

	str = va ("%d-%d of %d", firstvismap + 1, firstvismap + numvismaps, mapsmenu.mapcount);
	M_Print (cbx, x + (cols - strlen (str)) * CHARACTER_SIZE, mapsmenu.layout.top - 24, str);

	if (M_Maps_GetOverflow () > 0)
	{
		M_DrawScrollbar (
			cbx, x + cols * CHARACTER_SIZE - CHARACTER_SIZE, y + CHARACTER_SIZE, (float)mapsmenu.scroll / (float)M_Maps_GetOverflow (),
			mapsmenu.layout.rows - 2);

		if (mapsmenu.scroll > 0)
			M_DrawEllipsisBar (cbx, x, y - CHARACTER_SIZE, cols);
		if (mapsmenu.scroll + mapsmenu.layout.rows < mapsmenu.numitems)
			M_DrawEllipsisBar (cbx, x, y + mapsmenu.layout.rows * CHARACTER_SIZE, cols);
	}

	if (mapsmenu.search.len > 0)
	{
		int ofs = q_max (0, mapsmenu.search.len + 1 - namecols);
		int cy = y + mapsmenu.layout.rows * CHARACTER_SIZE + 4;
		M_DrawTextBox (cbx, x - CHARACTER_SIZE, cy - CHARACTER_SIZE, namecols, 1);
		for (i = ofs; i < mapsmenu.search.len; i++)
			Draw_Character (cbx, x + (i - ofs) * CHARACTER_SIZE, cy, mapsmenu.search.text[i]);
		Draw_Character (cbx, x + (i - ofs) * CHARACTER_SIZE, cy, 10 + ((int)(realtime * 4) & 1));
	}
}

static qboolean M_Maps_ListKey (int key)
{
	qboolean overflow = M_Maps_GetOverflow () > 0;

	switch (key)
	{
	case K_BACKSPACE:
		if (mapsmenu.search.len)
		{
			if (keydown[K_CTRL])
				M_Maps_ClearSearch ();
			else
			{
				mapsmenu.search.len--;
				mapsmenu.search.text[mapsmenu.search.len] = '\0';
			}
			return true;
		}
		return false;

	case K_ESCAPE:
	case K_BBUTTON:
	case K_MOUSE4:
	case K_MOUSE2:
		if (mapsmenu.search.len)
		{
			M_Maps_ClearSearch ();
			return true;
		}
		return false;

	case K_HOME:
	case K_KP_HOME:
		S_LocalSound ("misc/menu1.wav");
		if (mapsmenu.search.len)
			M_Maps_SelectNextSearchMatch (0, 1);
		else
		{
			M_Maps_SelectNextActive (0, 1, false);
			mapsmenu.scroll = 0;
			M_Maps_AutoScroll ();
		}
		return true;

	case K_END:
	case K_KP_END:
		S_LocalSound ("misc/menu1.wav");
		if (mapsmenu.search.len)
			M_Maps_SelectNextSearchMatch (mapsmenu.numitems - 1, -1);
		else
			M_Maps_SelectNextActive (mapsmenu.numitems - 1, -1, false);
		return true;

	case K_PGDN:
	case K_KP_PGDN:
		S_LocalSound ("misc/menu1.wav");
		if (mapsmenu.search.len)
			M_Maps_SelectNextSearchMatch (mapsmenu.cursor + 1, 1);
		else
		{
			qboolean sel;
			if (mapsmenu.cursor - mapsmenu.scroll < mapsmenu.layout.rows - 1)
				sel = M_Maps_SelectNextActive (mapsmenu.scroll + mapsmenu.layout.rows - 1, 1, false);
			else
				sel = M_Maps_SelectNextActive (mapsmenu.cursor + mapsmenu.layout.rows - 1, 1, false);
			if (!sel)
				M_Maps_SelectNextActive (mapsmenu.numitems - 1, -1, false);
		}
		return true;

	case K_PGUP:
	case K_KP_PGUP:
		S_LocalSound ("misc/menu1.wav");
		if (mapsmenu.search.len)
			M_Maps_SelectNextSearchMatch (mapsmenu.cursor - 1, -1);
		else
		{
			qboolean sel;
			if (mapsmenu.cursor > mapsmenu.scroll)
				sel = M_Maps_SelectNextActive (mapsmenu.scroll, -1, false);
			else
				sel = M_Maps_SelectNextActive (mapsmenu.cursor - mapsmenu.layout.rows + 1, -1, false);
			if (!sel)
				M_Maps_SelectNextActive (0, 1, false);
		}
		return true;

	case K_UPARROW:
	case K_KP_UPARROW:
		S_LocalSound ("misc/menu1.wav");
		if (mapsmenu.search.len)
			M_Maps_SelectNextSearchMatch (mapsmenu.cursor - 1, -1);
		else
			M_Maps_SelectNextActive (mapsmenu.cursor - 1, -1, true);
		return true;

	case K_DOWNARROW:
	case K_KP_DOWNARROW:
		S_LocalSound ("misc/menu1.wav");
		if (mapsmenu.search.len)
			M_Maps_SelectNextSearchMatch (mapsmenu.cursor + 1, 1);
		else
			M_Maps_SelectNextActive (mapsmenu.cursor + 1, 1, true);
		return true;

	case K_MWHEELUP:
		if (!overflow)
			return false;
		mapsmenu.scroll -= 3;
		M_Maps_ClampScroll ();
		M_Maps_UpdateMouseSelection ();
		return true;

	case K_MWHEELDOWN:
		if (!overflow)
			return false;
		mapsmenu.scroll += 3;
		M_Maps_ClampScroll ();
		M_Maps_UpdateMouseSelection ();
		return true;

	default:
		return false;
	}
}

static void M_Maps_Key (int key)
{
	M_Maps_UpdateLayout ();
	if (M_Maps_ListKey (key))
		return;

	if (M_Ticker_Key (&mapsmenu.ticker, key))
		return;

	switch (key)
	{
	case K_MOUSE2:
	case K_ESCAPE:
	case K_BBUTTON:
		M_Menu_SinglePlayer_f ();
		break;

	case K_MOUSE1:
		if (M_InScrollbar () && M_Maps_GetOverflow () > 0 && !slider_grab)
		{
			scrollbar_grab = true;
			int clamped_mouse = CLAMP (scrollbar_y + 8, m_mouse_y, scrollbar_y + scrollbar_size - 8);
			mapsmenu.scroll = (int)(((float)clamped_mouse - scrollbar_y - 8) / (scrollbar_size - 16) * M_Maps_GetOverflow () + 0.5f);
			M_Maps_ClampScroll ();
			M_Maps_UpdateMouseSelection ();
			break;
		}
		/* fall through */
	case K_ENTER:
	case K_KP_ENTER:
	case K_ABUTTON:
		if (mapsmenu.numitems > 0 && mapsmenu.items[mapsmenu.cursor].source)
		{
			const char *mapname = mapsmenu.items[mapsmenu.cursor].name;
			M_Maps_ClearSearch ();
			m_entersound = true;
			M_SetSkillMenuMap (mapname);
			M_Menu_Skill_f ();
		}
		else
			S_LocalSound ("misc/menu3.wav");
		break;

	default:
		break;
	}
}

static void M_Maps_Char (int key)
{
	int start;

	if (mapsmenu.numitems <= 0)
		return;

	// don't allow starting with a space
	if (mapsmenu.search.len <= 0 && key == ' ')
		return;

	if (mapsmenu.search.len >= (int)sizeof (mapsmenu.search.text) - 1)
	{
		S_LocalSound ("misc/menu2.wav");
		return;
	}

	mapsmenu.search.text[mapsmenu.search.len++] = (char)key;
	mapsmenu.search.text[mapsmenu.search.len] = '\0';

	if (mapsmenu.cursor < 0)
		mapsmenu.cursor = 0;

	start = mapsmenu.cursor;
	if (mapsmenu.search.len == 1)
		start++;

	if (!M_Maps_SelectNextSearchMatch (start, 1))
	{
		mapsmenu.search.len--;
		mapsmenu.search.text[mapsmenu.search.len] = '\0';
		S_LocalSound ("misc/menu2.wav");
	}
}

static qboolean M_Maps_TextEntry (void)
{
	return true;
}

//=============================================================================
/* SKILL MENU */

static int			  m_skill_cursor;
static qboolean		  m_skill_usegfx;
static qboolean		  m_skill_usecustomtitle;
static char			  m_skill_mapname[MAX_QPATH];
static char			  m_skill_maptitle[1024];
static menuticker_t	  m_skill_ticker;
static enum m_state_e m_skill_prevmenu;

static void M_SetSkillMenuMap (const char *name)
{
	q_strlcpy (m_skill_mapname, name, sizeof (m_skill_mapname));
	if (!Mod_LoadMapDescription (m_skill_maptitle, sizeof (m_skill_maptitle), name) || !m_skill_maptitle[0])
		q_strlcpy (m_skill_maptitle, name, sizeof (m_skill_maptitle));
}

static void M_Menu_Skill_f (void)
{
	M_MenuChanged ();
	IN_DeactivateForMenu ();
	key_dest = key_menu;
	m_skill_prevmenu = m_state;
	m_state = m_skill;
	m_entersound = true;
	M_Ticker_Init (&m_skill_ticker);

	m_skill_cursor = (int)skill.value;
	m_skill_cursor = CLAMP (0, m_skill_cursor, 3);
}

static void M_Skill_Draw (cb_context_t *cbx)
{
	int		x, y, f;
	qpic_t *p;

	M_DrawTransPic (cbx, 16, 4, Draw_CachePic ("gfx/qplaque.lmp"));
	p = Draw_CachePic (m_skill_usecustomtitle ? "gfx/p_skill.lmp" : "gfx/ttl_sgl.lmp");
	M_DrawPic (cbx, (320 - p->width) / 2, 4, p);

	x = 72;
	y = 32;

	M_Ticker_Update (&m_skill_ticker);
	M_PrintScroll (cbx, x, y, 30 * CHARACTER_SIZE, m_skill_maptitle, m_skill_ticker.scroll_time, false);

	y += 16;

	if (m_skill_usegfx)
	{
		M_DrawTransPic (cbx, x, y, Draw_CachePic ("gfx/skillmenu.lmp"));
		M_Mouse_UpdateListCursor (&m_skill_cursor, x, 320, y, 20, 4, 0);
		f = (int)(realtime * 10) % 6;
		M_DrawTransPic (cbx, x - 18, y + m_skill_cursor * 20, Draw_CachePic (va ("gfx/menudot%i.lmp", f + 1)));
	}
	else
	{
		static const char *const skills[] = {
			"EASY",
			"NORMAL",
			"HARD",
			"NIGHTMARE",
		};

		for (f = 0; f < 4; f++)
			M_Print (cbx, x, y + f * 16 + 2, skills[f]);

		M_Mouse_UpdateListCursor (&m_skill_cursor, x, 320, y, 16, 4, 0);
		Draw_Character (cbx, x - 16, y + m_skill_cursor * 16 + 4, 12 + ((int)(realtime * 4) & 1));
	}
}

static void M_Skill_Key (int key)
{
	if (M_Ticker_Key (&m_skill_ticker, key))
		return;

	switch (key)
	{
	case K_MOUSE2:
	case K_ESCAPE:
	case K_BBUTTON:
		m_state = m_skill_prevmenu;
		m_entersound = true;
		break;

	case K_DOWNARROW:
	case K_KP_DOWNARROW:
		S_LocalSound ("misc/menu1.wav");
		if (++m_skill_cursor > 3)
			m_skill_cursor = 0;
		break;

	case K_UPARROW:
	case K_KP_UPARROW:
		S_LocalSound ("misc/menu1.wav");
		if (--m_skill_cursor < 0)
			m_skill_cursor = 3;
		break;

	case K_MOUSE1:
	case K_ENTER:
	case K_KP_ENTER:
	case K_ABUTTON:
		IN_Activate ();
		key_dest = key_game;
		m_state = m_none;
		if (sv.active)
			Cbuf_AddText ("disconnect\n");
		Cbuf_AddText (va ("skill %d\n", m_skill_cursor));
		Cbuf_AddText ("maxplayers 1\n");
		Cbuf_AddText ("deathmatch 0\n");
		Cbuf_AddText ("coop 0\n");
		Cbuf_AddText (va ("map \"%s\"\n", m_skill_mapname));
		break;
	}
}

//=============================================================================
/* QUIT MENU */

static enum m_state_e m_quit_prevstate;
static qboolean		  was_in_menus;

void M_Menu_Quit_f (void)
{
	if (m_state == m_quit)
		return;
	if (!mod_loaded_from_menu)
	{
		was_in_menus = (key_dest == key_menu);
		IN_DeactivateForMenu ();
		key_dest = key_menu;
		m_quit_prevstate = m_state;
		m_state = m_quit;
		m_entersound = true;
	}
	else
	{
		mod_loaded_from_menu = 0;
		Cbuf_AddText ("game " GAMENAME "\n");
	}
}

static void M_Quit_Key (int key)
{
	if (key == K_ESCAPE)
	{
		if (was_in_menus)
		{
			m_state = m_quit_prevstate;
			m_entersound = true;
		}
		else
		{
			IN_Activate ();
			key_dest = key_game;
			m_state = m_none;
		}
	}
}

static void M_Quit_Char (int key)
{
	switch (key)
	{
	case 'n':
	case 'N':
		if (was_in_menus)
		{
			m_state = m_quit_prevstate;
			m_entersound = true;
		}
		else
		{
			IN_Activate ();
			key_dest = key_game;
			m_state = m_none;
		}
		break;

	case 'y':
	case 'Y':
	case ' ':
		m_is_quitting = true;
		IN_DeactivateForMenu ();
		key_dest = key_console;
		Cbuf_InsertText ("quit");
		break;

	default:
		break;
	}
}

static qboolean M_Quit_TextEntry (void)
{
	return true;
}

static void M_Quit_Draw (cb_context_t *cbx) // johnfitz -- modified for new quit message
{
	char msg1[40];
	char msg2[] = "by Axel Gneiting and devs"; /* msg2/msg3 are mostly [40] */
	char msg3[] = "Press y/space to quit";
	int	 boxlen;

	if (!cl_confirmquit.value)
		return;

	if (was_in_menus)
	{
		m_state = m_quit_prevstate;
		m_recursiveDraw = true;
		M_Draw (cbx);
		m_state = m_quit;
	}

	q_snprintf (msg1, sizeof (msg1), ENGINE_NAME_AND_VER);

	// okay, this is kind of fucked up.  M_DrawTextBox will always act as if
	// width is even. Also, the width and lines values are for the interior of the box,
	// but the x and y values include the border.
	boxlen = q_max (strlen (msg1), q_max ((sizeof (msg2) - 1), (sizeof (msg3) - 1))) + 1;
	if (boxlen & 1)
		boxlen++;
	M_DrawTextBox (cbx, 160 - 4 * (boxlen + 2), 76, boxlen, 4);

	// now do the text
	M_Print (cbx, 160 - 4 * strlen (msg1), 88, msg1);
	M_Print (cbx, 160 - 4 * (sizeof (msg2) - 1), 96, msg2);
	M_PrintWhite (cbx, 160 - 4 * (sizeof (msg3) - 1), 104, msg3);
}

//=============================================================================
/* LAN CONFIG MENU */

static int lan_config_cursor = -1;
#define NUM_LANCONFIG_CMDS 4
/* Join: the fixed rows, then one row per recently joined server. */
static int M_LanConfig_Count (void)
{
	char recent[CL_RECENT_SERVERS][CL_RECENT_SERVER_LENGTH];
	return JoiningGame ? NUM_LANCONFIG_CMDS + CL_RecentServers (recent) : NUM_LANCONFIG_CMDS;
}

static int	lan_config_port;
static char lan_config_portname[5 + 1];
static char lan_config_joinname[36 + 1];

static void M_Menu_LanConfig_f (void)
{
	M_MenuChanged ();
	IN_DeactivateForMenu ();
	key_dest = key_menu;
	m_state = m_lanconfig;
	if (lan_config_cursor == -1)
	{
		if (JoiningGame && TCPIPConfig)
			lan_config_cursor = 2;
		else
			lan_config_cursor = 1;
	}
	if (StartingGame && lan_config_cursor >= 2)
		lan_config_cursor = 1;
	lan_config_port = DEFAULTnet_hostport;
	q_snprintf (lan_config_portname, sizeof (lan_config_portname), "%u", lan_config_port);

	m_return_onerror = false;
	m_return_reason[0] = 0;
}

static void M_LanConfig_Draw (cb_context_t *cbx)
{
	qpic_t	   *p;
	int			basex;
	int			y;
	int			numaddresses, i;
	qhostaddr_t addresses[16];
	const char *startJoin;
	const char *protocol;

	M_DrawTransPic (cbx, 16, 4, Draw_CachePic ("gfx/qplaque.lmp"));
	p = Draw_CachePic ("gfx/p_multi.lmp");
	basex = (320 - p->width) / 2;
	M_DrawPic (cbx, basex, 4, p);
	//
	basex = 72 - (8 * 2);

	if (StartingGame)
		startJoin = "New Game";
	else
		startJoin = "Join Game";
	if (IPXConfig)
		protocol = "IPX";
	else
		protocol = "TCP/IP";
	M_Print (cbx, basex + 8 * 4, 32, va ("%s - %s", startJoin, protocol));
	basex += 8;

	y = 52;
	M_Print (cbx, basex, y, "Address:");
	numaddresses = NET_ListAddresses (addresses, countof (addresses));
	if (!numaddresses)
	{
		M_Print (cbx, basex + 9 * 8, y, "NONE KNOWN");
		y += 8;
	}
	else
	{
		/* Two lines leave room for the recent servers below. */
		for (i = 0; i < numaddresses && i < 2; i++)
		{
			M_Print (cbx, basex + 9 * 8, y, addresses[i]);
			y += 8;
		}
		if (numaddresses > 2)
		{
			M_Print (cbx, basex + 9 * 8, y, va ("(+%d more)", numaddresses - 2));
			y += 8;
		}
	}

	y += 8; // for the port's box
	M_Print (cbx, basex, y, "Port");
	M_DrawTextBox (cbx, basex + 8 * 8, y - 8, countof (lan_config_portname), 1);
	M_Print (cbx, basex + 9 * 8, y, lan_config_portname);
	M_Mouse_UpdateCursor (&lan_config_cursor, basex, 320, y, 8, 0);
	if (lan_config_cursor == 0)
	{
		Draw_Character (cbx, basex + 9 * 8 + 8 * strlen (lan_config_portname), y, 10 + ((int)(realtime * 4) & 1));
		Draw_Character (cbx, basex - 8, y, 12 + ((int)(realtime * 4) & 1));
	}
	y += 20;

	if (JoiningGame)
	{
		M_Print (cbx, basex, y, "Search for local games...");
		M_Mouse_UpdateCursor (&lan_config_cursor, basex, 320, y, 8, 1);
		if (lan_config_cursor == 1)
			Draw_Character (cbx, basex - 8, y, 12 + ((int)(realtime * 4) & 1));
		y += 8;

		M_Print (cbx, basex, y, "Search for public games...");
		M_Mouse_UpdateCursor (&lan_config_cursor, basex, 320, y, 8, 2);
		if (lan_config_cursor == 2)
			Draw_Character (cbx, basex - 8, y, 12 + ((int)(realtime * 4) & 1));
		y += 20; /* four recent servers must end above line 200 */

		M_Print (cbx, basex, y, "Join game at:");
		y += 12;
		M_DrawTextBox (cbx, basex + 8, y - 8, countof (lan_config_joinname), 1);
		M_Print (cbx, basex + 16, y, lan_config_joinname);
		M_Mouse_UpdateCursor (&lan_config_cursor, basex, 320, y, 8, 3);
		if (lan_config_cursor == 3)
		{
			Draw_Character (cbx, basex + 16 + 8 * strlen (lan_config_joinname), y, 10 + ((int)(realtime * 4) & 1));
			Draw_Character (cbx, basex - 8, y, 12 + ((int)(realtime * 4) & 1));
		}
		y += 14;
		{
			char recent[CL_RECENT_SERVERS][CL_RECENT_SERVER_LENGTH];
			const int count = CL_RecentServers (recent);
			if (count)
			{
				M_Print (cbx, basex, y, "Recent servers:");
				y += 9;
			}
			for (i = 0; i < count; ++i)
			{
				char shown[34];
				q_strlcpy (shown, recent[i], sizeof (shown));
				M_PrintWhite (cbx, basex + 16, y, shown);
				M_Mouse_UpdateCursor (&lan_config_cursor, basex, 320, y, 8, NUM_LANCONFIG_CMDS + i);
				if (lan_config_cursor == NUM_LANCONFIG_CMDS + i)
					Draw_Character (cbx, basex - 8, y, 12 + ((int)(realtime * 4) & 1));
				y += 8;
			}
		}
	}
	else
	{
		M_DrawTextBox (cbx, basex, y - 8, 2, 1);
		M_Print (cbx, basex + 8, y, "OK");
		M_Mouse_UpdateCursor (&lan_config_cursor, basex, 320, y, 8, 1);
		if (lan_config_cursor == 1)
			Draw_Character (cbx, basex - 8, y, 12 + ((int)(realtime * 4) & 1));
		y += 16;
	}

	if (*m_return_reason)
		M_PrintWhite (cbx, basex, JoiningGame ? 42 : 148, m_return_reason);
}

static void validate_LanConfig (void)
{
	char raw_join_address[countof (lan_config_joinname)];

	// make a copy of lan_config_joinname because of q_strsplit / q_strtrim on-place modification.
	q_strlcpy (raw_join_address, lan_config_joinname, sizeof (lan_config_joinname));

	// Check if the resulting raw_join_address is of form 'address:port', in this case overwrite lan_config_portname with it
	size_t nb_parts = 0;

	char **split_address = q_strsplit (raw_join_address, ":", &nb_parts);

	if (nb_parts == 2 && atoi (split_address[1]) > 0 && atoi (split_address[1]) <= 65535)
	{
		// set join name from the first part:
		q_strlcpy (lan_config_joinname, q_strtrim (split_address[0]), sizeof (lan_config_joinname));

		// overwrite existing port value from the second part:
		q_strlcpy (lan_config_portname, q_strtrim (split_address[1]), sizeof (lan_config_portname));
	}
	else
	{
		q_strlcpy (lan_config_joinname, q_strtrim (raw_join_address), sizeof (lan_config_joinname));
	}
	Mem_Free (split_address);
}

static void M_LanConfig_Char (int key);

static void M_LanConfig_Connect (void)
{
	validate_LanConfig ();
	/* A port typed with the address has just moved to the port field. */
	if (atoi (lan_config_portname) > 0)
		net_hostport = lan_config_port = atoi (lan_config_portname);
	m_return_state = m_state;
	m_return_onerror = true;
	IN_Activate ();
	key_dest = key_game;
	m_state = m_none;
	Cbuf_AddText (va ("connect \"%s\"\n", lan_config_joinname));
}

/* The keyboard's Connect key on the join field. */
static void M_LanConfig_KeyboardConnect (void)
{
	if (!lan_config_joinname[0])
		return;
	m_entersound = true;
	M_ConfigureNetSubsystem ();
	M_LanConfig_Connect ();
}

static void M_LanConfig_Key (int key)
{
	int l;

	switch (key)
	{
	case K_MOUSE2:
	case K_ESCAPE:
	case K_BBUTTON:
		M_Menu_Net_f ();
		break;

	case K_UPARROW:
		S_LocalSound ("misc/menu1.wav");
		lan_config_cursor--;
		if (lan_config_cursor < 0)
			lan_config_cursor = M_LanConfig_Count () - 1;
		break;

	case K_DOWNARROW:
		S_LocalSound ("misc/menu1.wav");
		lan_config_cursor++;
		if (lan_config_cursor >= M_LanConfig_Count ())
			lan_config_cursor = 0;
		break;

	case K_MOUSE1:
	case K_ENTER:
	case K_KP_ENTER:
	case K_ABUTTON:
		if ((lan_config_cursor == 0 || (JoiningGame && lan_config_cursor == 3)) && M_Keyboard_Wanted (key))
		{
			if (lan_config_cursor == 0)
				M_Keyboard_Open ("Port", lan_config_portname, M_LanConfig_Char, M_LanConfig_Key, NULL, NULL);
			else
				M_Keyboard_Open ("Join game at (address or address:port)", lan_config_joinname, M_LanConfig_Char,
					M_LanConfig_Key, "Connect", M_LanConfig_KeyboardConnect);
			break;
		}
		if (lan_config_cursor == 0)
			break;

		m_entersound = true;

		M_ConfigureNetSubsystem ();

		if (StartingGame)
		{
			if (lan_config_cursor == 1)
				M_Menu_MPGameOptions_f ();
		}
		else
		{
			if (lan_config_cursor == 1)
				M_Menu_Search_f (SLIST_LAN);
			else if (lan_config_cursor == 2)
				M_Menu_Search_f (SLIST_INTERNET);
			else if (lan_config_cursor == 3)
				M_LanConfig_Connect ();
			else if (lan_config_cursor >= NUM_LANCONFIG_CMDS)
			{
				char recent[CL_RECENT_SERVERS][CL_RECENT_SERVER_LENGTH];
				const int index = lan_config_cursor - NUM_LANCONFIG_CMDS;
				if (index < CL_RecentServers (recent))
				{
					q_strlcpy (lan_config_joinname, recent[index], sizeof (lan_config_joinname));
					m_return_state = m_state;
					m_return_onerror = true;
					IN_Activate ();
					key_dest = key_game;
					m_state = m_none;
					/* The Port field above is not about this server. */
					if (CL_ServerNameHasPort (recent[index]))
						Cbuf_AddText (va ("connect \"%s\"\n", recent[index]));
					else
						Cbuf_AddText (va ("connect \"%s:%d\"\n", recent[index], CL_RECENT_SERVER_PORT));
				}
			}
		}

		break;

	case K_BACKSPACE:
		if (lan_config_cursor == 0)
		{
			if (strlen (lan_config_portname))
				lan_config_portname[strlen (lan_config_portname) - 1] = 0;
		}

		if (lan_config_cursor == 3)
		{
			if (strlen (lan_config_joinname))
				lan_config_joinname[strlen (lan_config_joinname) - 1] = 0;
		}
		break;

	case 'v':
	case 'V':
		// Ctrl + v : paste a hostname
		if (lan_config_cursor == 3 &&
#if defined(PLATFORM_OSX) || defined(PLATFORM_MAC)
			(keydown[K_COMMAND])
#else
			(keydown[K_CTRL])
#endif
		)
		{
			const int current_joinname_size = strlen (lan_config_joinname);

			const int joinname_remaining_room_size = countof (lan_config_joinname) - 1 - current_joinname_size;

			if (joinname_remaining_room_size > 0)
			{
				char *clipboard_text = PL_GetClipboardData ();

				// append the existing clipboard text
				if (clipboard_text)
					q_strlcpy (lan_config_joinname + current_joinname_size, clipboard_text, joinname_remaining_room_size);

				// Check if the resulting raw_join_address is of form 'address:port', in this case overwrite lan_config_portname with it
				validate_LanConfig ();

				Mem_Free (clipboard_text);
			} // end if enough room to Ctrl+v
		}
		break;
	}

	if (StartingGame && lan_config_cursor >= 2)
	{
		if (key == K_UPARROW)
			lan_config_cursor = 1;
		else
			lan_config_cursor = 0;
	}

	l = atoi (lan_config_portname);
	if (l > 65535)
		l = lan_config_port;
	else
		lan_config_port = l;
	q_snprintf (lan_config_portname, sizeof (lan_config_portname), "%u", lan_config_port);
}

static void M_LanConfig_Char (int key)
{
	int l;

	switch (lan_config_cursor)
	{
	case 0:
		if (key < '0' || key > '9')
			return;
		/* An emptied port reads back as "0"; typing replaces it. */
		if (!strcmp (lan_config_portname, "0"))
			lan_config_portname[0] = 0;
		l = strlen (lan_config_portname);
		// append one character, assure null-termination
		if (l < countof (lan_config_portname) - 1)
		{
			lan_config_portname[l + 1] = 0;
			lan_config_portname[l] = key;
		}
		break;
	case 3:
		l = strlen (lan_config_joinname);
		if (l < countof (lan_config_joinname) - 1)
		{
			lan_config_joinname[l + 1] = 0;
			lan_config_joinname[l] = key;
		}
		break;
	}
}

static qboolean M_LanConfig_TextEntry (void)
{
	return (lan_config_cursor == 0 || lan_config_cursor == 3);
}

//=============================================================================
/* GAME OPTIONS MENU */

typedef struct
{
	const char *name;
	const char *description;
} level_t;

static level_t levels[] = {
	{"start", "Entrance"}, // 0

	{"e1m1", "Slipgate Complex"}, // 1
	{"e1m2", "Castle of the Damned"},
	{"e1m3", "The Necropolis"},
	{"e1m4", "The Grisly Grotto"},
	{"e1m5", "Gloom Keep"},
	{"e1m6", "The Door To Chthon"},
	{"e1m7", "The House of Chthon"},
	{"e1m8", "Ziggurat Vertigo"},

	{"e2m1", "The Installation"}, // 9
	{"e2m2", "Ogre Citadel"},
	{"e2m3", "Crypt of Decay"},
	{"e2m4", "The Ebon Fortress"},
	{"e2m5", "The Wizard's Manse"},
	{"e2m6", "The Dismal Oubliette"},
	{"e2m7", "Underearth"},

	{"e3m1", "Termination Central"}, // 16
	{"e3m2", "The Vaults of Zin"},
	{"e3m3", "The Tomb of Terror"},
	{"e3m4", "Satan's Dark Delight"},
	{"e3m5", "Wind Tunnels"},
	{"e3m6", "Chambers of Torment"},
	{"e3m7", "The Haunted Halls"},

	{"e4m1", "The Sewage System"}, // 23
	{"e4m2", "The Tower of Despair"},
	{"e4m3", "The Elder God Shrine"},
	{"e4m4", "The Palace of Hate"},
	{"e4m5", "Hell's Atrium"},
	{"e4m6", "The Pain Maze"},
	{"e4m7", "Azure Agony"},
	{"e4m8", "The Nameless City"},

	{"end", "Shub-Niggurath's Pit"}, // 31

	{"dm1", "Place of Two Deaths"}, // 32
	{"dm2", "Claustrophobopolis"},
	{"dm3", "The Abandoned Base"},
	{"dm4", "The Bad Place"},
	{"dm5", "The Cistern"},
	{"dm6", "The Dark Zone"}};

// MED 01/06/97 added hipnotic levels
static level_t hipnoticlevels[] = {
	{"start", "Command HQ"}, // 0

	{"hip1m1", "The Pumping Station"}, // 1
	{"hip1m2", "Storage Facility"},
	{"hip1m3", "The Lost Mine"},
	{"hip1m4", "Research Facility"},
	{"hip1m5", "Military Complex"},

	{"hip2m1", "Ancient Realms"}, // 6
	{"hip2m2", "The Black Cathedral"},
	{"hip2m3", "The Catacombs"},
	{"hip2m4", "The Crypt"},
	{"hip2m5", "Mortum's Keep"},
	{"hip2m6", "The Gremlin's Domain"},

	{"hip3m1", "Tur Torment"}, // 12
	{"hip3m2", "Pandemonium"},
	{"hip3m3", "Limbo"},
	{"hip3m4", "The Gauntlet"},

	{"hipend", "Armagon's Lair"}, // 16

	{"hipdm1", "The Edge of Oblivion"} // 17
};

// PGM 01/07/97 added rogue levels
// PGM 03/02/97 added dmatch level
static level_t roguelevels[] = {{"start", "Split Decision"},   {"r1m1", "Deviant's Domain"}, {"r1m2", "Dread Portal"},		{"r1m3", "Judgement Call"},
								{"r1m4", "Cave of Death"},	   {"r1m5", "Towers of Wrath"},	 {"r1m6", "Temple of Pain"},	{"r1m7", "Tomb of the Overlord"},
								{"r2m1", "Tempus Fugit"},	   {"r2m2", "Elemental Fury I"}, {"r2m3", "Elemental Fury II"}, {"r2m4", "Curse of Osiris"},
								{"r2m5", "Wizard's Keep"},	   {"r2m6", "Blood Sacrifice"},	 {"r2m7", "Last Bastion"},		{"r2m8", "Source of Evil"},
								{"ctf1", "Division of Change"}};

typedef struct
{
	const char *description;
	int			firstLevel;
	int			levels;
} episode_t;

static episode_t episodes[] = {{"Welcome to Quake", 0, 1}, {"Doomed Dimension", 1, 8}, {"Realm of Black Magic", 9, 7}, {"Netherworld", 16, 7},
							   {"The Elder World", 23, 8}, {"Final Level", 31, 1},	   {"Deathmatch Arena", 32, 6}};

// MED 01/06/97  added hipnotic episodes
static episode_t hipnoticepisodes[] = {{"Scourge of Armagon", 0, 1}, {"Fortress of the Dead", 1, 5}, {"Dominion of Darkness", 6, 6},
									   {"The Rift", 12, 4},			 {"Final Level", 16, 1},		 {"Deathmatch Arena", 17, 1}};

// PGM 01/07/97 added rogue episodes
// PGM 03/02/97 added dmatch episode
static episode_t rogueepisodes[] = {{"Introduction", 0, 1}, {"Hell's Fortress", 1, 7}, {"Corridors of Time", 8, 8}, {"Deathmatch Arena", 16, 1}};

static int startepisode;
static int startlevel;
static int maxplayers;

static int mpgameoptions_cursor_table[] = {40, 56, 64, 72, 80, 88, 96, 112, 120};
#define NUM_MPGAMEOPTIONS 9
static int mpgameoptions_cursor;

static void M_Menu_MPGameOptions_f (void)
{
	M_MenuChanged ();
	IN_DeactivateForMenu ();
	key_dest = key_menu;
	m_state = m_mpgameoptions;
	if (maxplayers == 0)
		maxplayers = svs.maxclients;
	if (maxplayers < 2)
		maxplayers = 4;
}

static void M_MPGameOptions_Draw (cb_context_t *cbx)
{
	qpic_t *p;

#define OPTION_NAMES_CX	 64
#define OPTION_VALUES_CX 176

	M_DrawTransPic (cbx, 16, 4, Draw_CachePic ("gfx/qplaque.lmp"));
	p = Draw_CachePic ("gfx/p_multi.lmp");
	M_DrawPic (cbx, (320 - p->width) / 2, 4, p);

	M_DrawTextBox (cbx, OPTION_NAMES_CX - 4, 32, 10, 1);
	M_Print (cbx, OPTION_NAMES_CX + 4, 40, "begin game");

	M_Print (cbx, OPTION_NAMES_CX, 56, "Max players");
	M_Print (cbx, OPTION_VALUES_CX, 56, va ("%i", maxplayers));

	M_Print (cbx, OPTION_NAMES_CX, 64, "Game Type");
	if (coop.value)
		M_Print (cbx, OPTION_VALUES_CX, 64, "Cooperative");
	else
		M_Print (cbx, OPTION_VALUES_CX, 64, "Deathmatch");

	M_Print (cbx, OPTION_NAMES_CX, 72, "Teamplay");
	if (rogue)
	{
		const char *msg;

		switch ((int)teamplay.value)
		{
		case 1:
			msg = "No Friendly Fire";
			break;
		case 2:
			msg = "Friendly Fire";
			break;
		case 3:
			msg = "Tag";
			break;
		case 4:
			msg = "Capture the Flag";
			break;
		case 5:
			msg = "One Flag CTF";
			break;
		case 6:
			msg = "Three Team CTF";
			break;
		default:
			msg = "Off";
			break;
		}
		M_Print (cbx, OPTION_VALUES_CX, 72, msg);
	}
	else
	{
		const char *msg;

		switch ((int)teamplay.value)
		{
		case 1:
			msg = "No Friendly Fire";
			break;
		case 2:
			msg = "Friendly Fire";
			break;
		default:
			msg = "Off";
			break;
		}
		M_Print (cbx, OPTION_VALUES_CX, 72, msg);
	}

	M_Print (cbx, OPTION_NAMES_CX, 80, "Skill");
	if (skill.value == 0)
		M_Print (cbx, OPTION_VALUES_CX, 80, "Easy difficulty");
	else if (skill.value == 1)
		M_Print (cbx, OPTION_VALUES_CX, 80, "Normal difficulty");
	else if (skill.value == 2)
		M_Print (cbx, OPTION_VALUES_CX, 80, "Hard difficulty");
	else
		M_Print (cbx, OPTION_VALUES_CX, 80, "Nightmare difficulty");

	M_Print (cbx, OPTION_NAMES_CX, 88, "Frag Limit");
	if (fraglimit.value == 0)
		M_Print (cbx, OPTION_VALUES_CX, 88, "none");
	else
		M_Print (cbx, OPTION_VALUES_CX, 88, va ("%i frags", (int)fraglimit.value));

	M_Print (cbx, OPTION_NAMES_CX, 96, "Time Limit");
	if (timelimit.value == 0)
		M_Print (cbx, OPTION_VALUES_CX, 96, "none");
	else
		M_Print (cbx, OPTION_VALUES_CX, 96, va ("%i minutes", (int)timelimit.value));

	M_Print (cbx, OPTION_NAMES_CX, 112, "Episode");
	// MED 01/06/97 added hipnotic episodes
	if (hipnotic)
		M_Print (cbx, OPTION_VALUES_CX, 112, hipnoticepisodes[startepisode].description);
	// PGM 01/07/97 added rogue episodes
	else if (rogue)
		M_Print (cbx, OPTION_VALUES_CX, 112, rogueepisodes[startepisode].description);
	else
		M_Print (cbx, OPTION_VALUES_CX, 112, episodes[startepisode].description);

	M_Print (cbx, OPTION_NAMES_CX, 120, "Level");
	// MED 01/06/97 added hipnotic episodes
	if (hipnotic)
	{
		M_Print (cbx, OPTION_VALUES_CX, 120, hipnoticlevels[hipnoticepisodes[startepisode].firstLevel + startlevel].description);
		M_Print (cbx, OPTION_VALUES_CX, 128, hipnoticlevels[hipnoticepisodes[startepisode].firstLevel + startlevel].name);
	}
	// PGM 01/07/97 added rogue episodes
	else if (rogue)
	{
		M_Print (cbx, OPTION_VALUES_CX, 120, roguelevels[rogueepisodes[startepisode].firstLevel + startlevel].description);
		M_Print (cbx, OPTION_VALUES_CX, 128, roguelevels[rogueepisodes[startepisode].firstLevel + startlevel].name);
	}
	else
	{
		M_Print (cbx, OPTION_VALUES_CX, 120, levels[episodes[startepisode].firstLevel + startlevel].description);
		M_Print (cbx, OPTION_VALUES_CX, 128, levels[episodes[startepisode].firstLevel + startlevel].name);
	}

	// line cursor
	for (int i = 0; i < NUM_MPGAMEOPTIONS; ++i)
		M_Mouse_UpdateCursor (&mpgameoptions_cursor, 0, 400, mpgameoptions_cursor_table[i], 8, i);
	Draw_Character (cbx, OPTION_NAMES_CX - 8, mpgameoptions_cursor_table[mpgameoptions_cursor], 12 + ((int)(realtime * 4) & 1));

#undef OPTION_NAMES_CX
#undef OPTION_VALUES_CX
}

static void M_NetStart_Change (int dir)
{
	int	  count;
	float f;

	switch (mpgameoptions_cursor)
	{
	case 1:
		maxplayers += dir;
		if (maxplayers > svs.maxclientslimit)
			maxplayers = svs.maxclientslimit;
		if (maxplayers < 2)
			maxplayers = 2;
		break;

	case 2:
		Cvar_Set ("coop", coop.value ? "0" : "1");
		break;

	case 3:
		count = (rogue) ? 6 : 2;
		f = teamplay.value + dir;
		if (f > count)
			f = 0;
		else if (f < 0)
			f = count;
		Cvar_SetValue ("teamplay", f);
		break;

	case 4:
		f = skill.value + dir;
		if (f > 3)
			f = 0;
		else if (f < 0)
			f = 3;
		Cvar_SetValue ("skill", f);
		break;

	case 5:
		f = fraglimit.value + dir * 10;
		if (f > 100)
			f = 0;
		else if (f < 0)
			f = 100;
		Cvar_SetValue ("fraglimit", f);
		break;

	case 6:
		f = timelimit.value + dir * 5;
		if (f > 60)
			f = 0;
		else if (f < 0)
			f = 60;
		Cvar_SetValue ("timelimit", f);
		break;

	case 7:
		startepisode += dir;
		// MED 01/06/97 added hipnotic count
		if (hipnotic)
			count = 6;
		// PGM 01/07/97 added rogue count
		// PGM 03/02/97 added 1 for dmatch episode
		else if (rogue)
			count = 4;
		else if (registered.value)
			count = 7;
		else
			count = 2;

		if (startepisode < 0)
			startepisode = count - 1;

		if (startepisode >= count)
			startepisode = 0;

		startlevel = 0;
		break;

	case 8:
		startlevel += dir;
		// MED 01/06/97 added hipnotic episodes
		if (hipnotic)
			count = hipnoticepisodes[startepisode].levels;
		// PGM 01/06/97 added hipnotic episodes
		else if (rogue)
			count = rogueepisodes[startepisode].levels;
		else
			count = episodes[startepisode].levels;

		if (startlevel < 0)
			startlevel = count - 1;

		if (startlevel >= count)
			startlevel = 0;
		break;
	}
}

static void M_MPGameOptions_Key (int key)
{
	switch (key)
	{
	case K_MOUSE2:
	case K_ESCAPE:
	case K_BBUTTON:
		M_Menu_Net_f ();
		break;

	case K_UPARROW:
		S_LocalSound ("misc/menu1.wav");
		mpgameoptions_cursor--;
		if (mpgameoptions_cursor < 0)
			mpgameoptions_cursor = NUM_MPGAMEOPTIONS - 1;
		break;

	case K_DOWNARROW:
		S_LocalSound ("misc/menu1.wav");
		mpgameoptions_cursor++;
		if (mpgameoptions_cursor >= NUM_MPGAMEOPTIONS)
			mpgameoptions_cursor = 0;
		break;

	case K_LEFTARROW:
		if (mpgameoptions_cursor == 0)
			break;
		S_LocalSound ("misc/menu3.wav");
		M_NetStart_Change (-1);
		break;

	case K_RIGHTARROW:
		if (mpgameoptions_cursor == 0)
			break;
		S_LocalSound ("misc/menu3.wav");
		M_NetStart_Change (1);
		break;

	case K_MOUSE1:
	case K_ENTER:
	case K_KP_ENTER:
	case K_ABUTTON:
		S_LocalSound ("misc/menu2.wav");
		if (mpgameoptions_cursor == 0)
		{
			if (sv.active)
				Cbuf_AddText ("disconnect\n");
			Cbuf_AddText ("listen 0\n"); // so host_netport will be re-examined
			Cbuf_AddText (va ("maxplayers %u\n", maxplayers));
			SCR_BeginLoadingPlaque ();

			if (hipnotic)
				Cbuf_AddText (va ("map %s\n", hipnoticlevels[hipnoticepisodes[startepisode].firstLevel + startlevel].name));
			else if (rogue)
				Cbuf_AddText (va ("map %s\n", roguelevels[rogueepisodes[startepisode].firstLevel + startlevel].name));
			else
				Cbuf_AddText (va ("map %s\n", levels[episodes[startepisode].firstLevel + startlevel].name));

			return;
		}

		M_NetStart_Change (1);
		break;
	}
}

//=============================================================================
/* SEARCH MENU */

static qboolean			 search_complete = false;
static double			 search_complete_time;
static enum slistScope_e search_last_scope = SLIST_LAN;

static void M_Menu_Search_f (enum slistScope_e scope)
{
	M_MenuChanged ();
	IN_DeactivateForMenu ();
	key_dest = key_menu;
	m_state = m_search;
	slist_silent = true;
	slist_scope = search_last_scope = scope;
	search_complete = false;
	NET_Slist_f ();
}

static void M_Search_Draw (cb_context_t *cbx)
{
	qpic_t *p;
	int		x;

	p = Draw_CachePic ("gfx/p_multi.lmp");
	M_DrawPic (cbx, (320 - p->width) / 2, 4, p);
	x = (320 / 2) - ((12 * 8) / 2) + 4;
	M_DrawTextBox (cbx, x - 8, 32, 12, 1);
	M_Print (cbx, x, 40, "Searching...");

	if (slistInProgress)
	{
		NET_Poll ();
		return;
	}

	if (!search_complete)
	{
		search_complete = true;
		search_complete_time = realtime;
	}

	if (hostCacheCount)
	{
		M_Menu_ServerList_f ();
		return;
	}

	M_PrintWhite (cbx, (320 / 2) - ((22 * 8) / 2), 64, "No Quake servers found");
	if ((realtime - search_complete_time) < 3.0)
		return;

	M_Menu_LanConfig_f ();
}

static void M_Search_Key (int key) {}

//=============================================================================
/* SLIST MENU */

static int		slist_cursor;
static int		slist_first;
static qboolean slist_sorted;
#define SERVER_LIST_MAX_ON_SCREEN 21

static void M_Menu_ServerList_f (void)
{
	M_MenuChanged ();
	IN_DeactivateForMenu ();
	key_dest = key_menu;
	m_state = m_slist;
	slist_cursor = 0;
	slist_first = 0;
	m_return_onerror = false;
	m_return_reason[0] = 0;
	slist_sorted = false;
}

static void M_ServerList_Draw (cb_context_t *cbx)
{
	size_t	n;
	qpic_t *p;

	if (!slist_sorted)
	{
		slist_sorted = true;
		NET_SlistSort ();
	}

	if (hostCacheCount > SERVER_LIST_MAX_ON_SCREEN)
		M_DrawScrollbar (cbx, MENU_SCROLLBAR_X, 40, (float)(slist_first) / (hostCacheCount - SERVER_LIST_MAX_ON_SCREEN), SERVER_LIST_MAX_ON_SCREEN - 2);
	const int server_list_height = CLAMP (0, (int)hostCacheCount - slist_first, SERVER_LIST_MAX_ON_SCREEN);
	M_Mouse_UpdateListCursor (&slist_cursor, 12, 400, 32, 8, server_list_height, slist_first);

	p = Draw_CachePic ("gfx/p_multi.lmp");
	M_DrawPic (cbx, (320 - p->width) / 2, 4, p);

	for (n = 0; n < (size_t)server_list_height; n++)
	{
		M_Print (cbx, 28 - CHARACTER_SIZE, 32 + 8 * n, NET_SlistPrintServer (slist_first + n));
	}

	Draw_Character (cbx, 16 - CHARACTER_SIZE, 32 + (slist_cursor - slist_first) * 8, 12 + ((int)(realtime * 4) & 1));

	if (*m_return_reason)
		M_PrintWhite (cbx, 16, 148, m_return_reason);
}

static void M_ServerList_Key (int k)
{
	if (M_HandleScrollBarKeys (k, &slist_cursor, &slist_first, hostCacheCount, SERVER_LIST_MAX_ON_SCREEN))
		return;

	switch (k)
	{
	case K_MOUSE2:
	case K_ESCAPE:
	case K_BBUTTON:
		M_Menu_LanConfig_f ();
		break;

	case K_SPACE:
		M_Menu_Search_f (search_last_scope);
		break;

	case K_MOUSE1:
	case K_ENTER:
	case K_KP_ENTER:
	case K_ABUTTON:
		S_LocalSound ("misc/menu2.wav");
		m_return_state = m_state;
		m_return_onerror = true;
		slist_sorted = false;
		IN_Activate ();
		key_dest = key_game;
		m_state = m_none;
		Cbuf_AddText (va ("connect \"%s\"\n", NET_SlistPrintServerName (slist_cursor)));
		break;

	default:
		break;
	}
}

//=============================================================================
/* Custom gfx checks (from Ironwail) */

static qboolean M_CheckCustomGfx (const char *custompath, const char *basepath, int knownlength, const unsigned int *hashes, int numhashes)
{
	unsigned int id_custom, id_base;
	int			 h;
	qfilesize_t	 length;
	qboolean	 ret = false;

	if (!COM_FileExists (custompath, &id_custom))
		return false;

	length = COM_OpenFile (basepath, &h, &id_base);
	if (length == -1)
		return false;

	if (id_custom >= id_base)
		ret = true;
	else if (length == knownlength)
	{
		byte *data = (byte *)Mem_Alloc (length);
		if (length == Sys_FileRead (h, data, length))
		{
			unsigned int hash = COM_HashBlock (data, length);
			while (numhashes-- > 0 && !ret)
				if (hash == *hashes++)
					ret = true;
		}
		Mem_Free (data);
	}

	COM_CloseFile (h);

	return ret;
}

void M_CheckMods (void)
{
	const unsigned int sp_hashes[] = {0x86a6f086}, sgl_hashes[] = {0x7bba813d};

	m_singleplayer_showlevels = M_CheckCustomGfx ("gfx/sp_maps.lmp", "gfx/sp_menu.lmp", 14856, sp_hashes, countof (sp_hashes));
	m_skill_usegfx = M_CheckCustomGfx ("gfx/skillmenu.lmp", "gfx/sp_menu.lmp", 14856, sp_hashes, countof (sp_hashes));
	m_skill_usecustomtitle = M_CheckCustomGfx ("gfx/p_skill.lmp", "gfx/ttl_sgl.lmp", 6728, sgl_hashes, countof (sgl_hashes));
}

//=============================================================================
/* Credits menu -- used by the 2021 re-release */

static void M_Menu_Credits_f (void) {}

//=============================================================================
/* Menu Subsystem */

void M_Init (void)
{
	Cvar_RegisterVariable (&ui_live_preview);
	Cmd_AddCommand ("togglemenu", M_ToggleMenu_f);

	Cmd_AddCommand ("menu_main", M_Menu_Main_f);
	Cmd_AddCommand ("menu_singleplayer", M_Menu_SinglePlayer_f);
	Cmd_AddCommand ("menu_load", M_Menu_Load_f);
	Cmd_AddCommand ("menu_save", M_Menu_Save_f);
	Cmd_AddCommand ("menu_maps", M_Menu_Maps_Cmd_f);
	Cmd_AddCommand ("menu_multiplayer", M_Menu_MultiPlayer_f);
	Cmd_AddCommand ("menu_setup", M_Menu_Setup_f);
	Cmd_AddCommand ("menu_options", M_Menu_Options_f);
	Cmd_AddCommand ("menu_keys", M_Menu_Keys_f);
	Cmd_AddCommand ("menu_voice", M_Menu_VoiceOptions_f);
	Cmd_AddCommand ("menu_video", M_Menu_Video_f);
	Cmd_AddCommand ("menu_mods", M_Menu_Mods_f);
	Cmd_AddCommand ("help", M_Menu_Help_f);
	Cmd_AddCommand ("menu_quit", M_Menu_Quit_f);
	Cmd_AddCommand ("menu_credits", M_Menu_Credits_f); // needed by the 2021 re-release

	Cvar_RegisterVariable (&ui_mouse);
}

void M_NewGame (void)
{
	m_main_cursor = 0;
	startepisode = startlevel = 0; // the mission packs have shorter lists
	if (m_state == m_maps || m_state == m_skill) // the map list is about to be rebuilt
		m_state = m_main;
}

void M_UpdateMouse (void)
{
	if (V_TrackedSessionActive () && m_vr_pointer_override)
	{
		if (m_vr_pointer_valid)
		{
			m_mouse_x = m_vr_pointer_x;
			m_mouse_y = m_vr_pointer_y;
		}
		else
		{
			m_mouse_x = -1;
			m_mouse_y = -1;
		}

		m_mouse_moved = !menu_changed && m_vr_pointer_update_pending && m_vr_pointer_moved;
		m_vr_pointer_update_pending = false;
		menu_changed = false;
	}
	else
	{
		// IN_GetMousePos scales window coordinates to drawable pixels, which is what
		// M_PixelToMenuCanvasCoord expects; the two differ on high pixel density displays
		int new_mouse_x;
		int new_mouse_y;
		if (!ui_mouse.value)
		{
			m_mouse_moved = false;
			m_mouse_x = m_mouse_y = INT_MIN;
			scrollbar_grab = slider_grab = false;
			scrollbar_size = 0;
			return;
		}
		IN_GetMousePos (&new_mouse_x, &new_mouse_y);

		m_mouse_moved = !menu_changed && ((m_mouse_x_pixels != new_mouse_x) || (m_mouse_y_pixels != new_mouse_y));
		m_mouse_x_pixels = new_mouse_x;
		m_mouse_y_pixels = new_mouse_y;
		menu_changed = false;

		m_mouse_x = new_mouse_x;
		m_mouse_y = new_mouse_y;
		M_PixelToMenuCanvasCoord (&m_mouse_x, &m_mouse_y);

		m_vr_pointer_valid = false;
		m_vr_pointer_state = m_none;
		m_vr_pointer_update_pending = false;
		m_vr_pointer_override = false;
	}

	if (scrollbar_grab)
	{
		/* A laser that briefly leaves the panel mid-drag reports (-1,-1);
		 * hold the list where it is instead of snapping it to the top. */
		const qboolean vr_ray_lost = m_vr_pointer_override && !m_vr_pointer_valid;
		if (keydown[K_MOUSE1] && vr_ray_lost)
		{
			/* keep the grab; resume when the ray returns */
		}
		else if (keydown[K_MOUSE1] && M_InScrollbar ())
			M_Keydown (K_MOUSE1, false);
		else
			scrollbar_grab = false;
	}
	else if (slider_grab)
	{
		const bool graphic_option_has_sliders = M_GraphicsOptionIsSlider (M_GraphicsOption ());

		const bool game_option_has_sliders = ((game_options_cursor >= GAME_OPT_SCALE) && (game_options_cursor <= GAME_OPT_VIEWROLL)) ||
											 (game_options_cursor == GAME_OPT_CROSSHAIR_SIZE) || (game_options_cursor == GAME_OPT_CROSSHAIR_OPACITY);

		if (keydown[K_MOUSE1] && (m_state == m_game) && game_option_has_sliders)
			M_GameOptions_AdjustSliders (0, true);
		else if (keydown[K_MOUSE1] && (m_state == m_graphics) && graphic_option_has_sliders)
			M_GraphicsAdjust (0, true);
		else if (keydown[K_MOUSE1] && (m_state == m_sound) && (sound_options_cursor >= SOUND_OPT_SNDVOL) && (sound_options_cursor <= SOUND_OPT_MUSICVOL))
			M_SoundOptions_AdjustSliders (0, true);
		else if (keydown[K_MOUSE1] && (m_state == m_voice) && M_VoiceOptions_CursorHasSlider ())
			M_VoiceOptions_Adjust (0, true);
		else
			slider_grab = false;
	}

	scrollbar_size = 0;
}

void M_SetVRPointerPosition (int x, int y, qboolean valid)
{
	if (!V_TrackedSessionActive ())
	{
		m_vr_pointer_override = false;
		m_vr_pointer_valid = false;
		m_vr_pointer_state = m_none;
		m_vr_pointer_update_pending = false;
		return;
	}

	m_vr_pointer_override = true;
	/* The menu canvas can extend beyond its normal height when scaled or letterboxed.
	 * The panel/ray owner supplies validity using the displayed canvas bounds. */
	m_vr_pointer_moved = valid && (!m_vr_pointer_valid || m_vr_pointer_x != x || m_vr_pointer_y != y);
	m_vr_pointer_update_pending = true;
	m_mouse_moved = m_vr_pointer_moved;
	m_vr_pointer_valid = valid;

	if (valid)
	{
		m_vr_pointer_x = x;
		m_vr_pointer_y = y;
		m_vr_pointer_state = m_state;
		m_mouse_x = x;
		m_mouse_y = y;
	}
	else
	{
		m_vr_pointer_state = m_none;
		m_mouse_x = -1;
		m_mouse_y = -1;
		m_mouse_hover_state = m_none;
		m_mouse_hover_cursor = NULL;
	}
}

void M_SetVRPointerPixelPosition (int x, int y, qboolean valid)
{
	if (valid)
		valid = M_PixelToMenuCanvasCoord (&x, &y);
	M_SetVRPointerPosition (x, y, valid);
}

qboolean M_VRPointerPixelInMenuCanvas (int x, int y)
{
	return M_PixelToMenuCanvasCoord (&x, &y);
}

void M_Draw (cb_context_t *cbx)
{
	const qboolean recursive = m_recursiveDraw;
	m_mouse_hover_state = m_none;
	m_mouse_hover_cursor = NULL;
	M_UpdatePreview ();

	if (m_state == m_none || key_dest != key_menu)
		return;

	if (menu_preview.kind == PREVIEW_CENTERPRINT && M_MenuPreviewFraction () > 0.0f)
		SCR_DrawCenterPrintPreview (cbx, M_MenuPreviewFraction ());
	Draw_SetOpacity (1.0f - M_MenuPreviewFraction ());
	if (!m_recursiveDraw)
	{
		if (scr_con_current && !cbx->ui_panel_active)
		{
			Draw_ConsoleBackground (cbx);
			S_ExtraUpdate ();
		}

		if (!cbx->ui_panel_active)
			Draw_FadeScreen (cbx); // johnfitz -- fade even if console fills screen
	}
	else
	{
		m_recursiveDraw = false;
	}

	GL_SetCanvas (cbx, CANVAS_MENU); // johnfitz
	if (cbx->ui_panel_active && !recursive)
		Draw_Fill (cbx, 0, 0, 320, M_MenuCanvasHeight (), 0, 0.72f * M_MenuLivePreviewFadeAlpha ());

	/* The on-screen keyboard replaces its menu while open, so the menu
	 * below registers no pointer targets. */
	if (M_Keyboard_Active ())
		M_Keyboard_Draw (cbx);
	else switch (m_state)
	{
	case m_none:
		break;

	case m_main:
		M_Main_Draw (cbx);
		break;

	case m_singleplayer:
		M_SinglePlayer_Draw (cbx);
		break;

	case m_load:
		M_Load_Draw (cbx);
		break;

	case m_save:
		M_Save_Draw (cbx);
		break;

	case m_multiplayer:
		M_MultiPlayer_Draw (cbx);
		break;

	case m_setup:
		M_Setup_Draw (cbx);
		break;

	case m_net:
		M_Net_Draw (cbx);
		break;

	case m_options:
		M_Options_Draw (cbx);
		break;

	case m_vroptions:
		M_VROptions_Draw (cbx);
		break;

	case m_controller:
		M_ControllerOptions_Draw (cbx);
		break;

	case m_game:
		M_GameOptions_Draw (cbx);
		break;

	case m_keys:
		M_Keys_Draw (cbx);
		break;

	case m_video:
		M_Video_Draw (cbx);
		break;

	case m_graphics:
		M_GraphicsOptions_Draw (cbx);
		break;

	case m_sound:
		M_SoundOptions_Draw (cbx);
		break;

	case m_voice:
		M_VoiceOptions_Draw (cbx);
		break;

	case m_help:
		M_Help_Draw (cbx);
		break;

	case m_mods:
		M_Mods_Draw (cbx);
		break;

	case m_update:
		M_Update_Draw (cbx);
		break;

	case m_servermod:
		M_ServerModDownload_Draw (cbx);
		break;

	case m_maps:
		M_Maps_Draw (cbx);
		break;

	case m_skill:
		M_Skill_Draw (cbx);
		break;

	case m_quit:
		if (!cl_confirmquit.value)
		{ /* QuakeSpasm customization: */
			/* Quit now! S.A. */
			m_is_quitting = true;
			key_dest = key_console;
			Cbuf_InsertText ("quit");
		}
		else
			M_Quit_Draw (cbx);
		break;

	case m_lanconfig:
		M_LanConfig_Draw (cbx);
		break;

	case m_mpgameoptions:
		M_MPGameOptions_Draw (cbx);
		break;

	case m_search:
		M_Search_Draw (cbx);
		break;

	case m_slist:
		M_ServerList_Draw (cbx);
		break;
	}

	Draw_SetOpacity (1.0f);

	if (m_entersound)
	{
		S_LocalSound ("misc/menu2.wav");
		m_entersound = false;
	}

	S_ExtraUpdate ();
}

static qboolean M_Mouse_ClickValid (void)
{
	return M_WaitingForKeyBinding () || m_state == m_help || m_mouse_hover_state == m_state || M_InScrollbar ();
}

qboolean M_VRPointerCanClick (void)
{
	return V_TrackedSessionActive () && m_vr_pointer_valid && m_vr_pointer_state == m_state && key_dest == key_menu &&
		   m_state != m_none && M_Mouse_ClickValid ();
}

qboolean M_VRPointerRequiresHit (void)
{
	return (m_state == m_mods && mods_keyboard) || (key_dest == key_menu && m_state == m_keys && keys_command_editor) ||
		   M_Keyboard_Active ();
}

qboolean M_VRPointerBindingGrab (void)
{
	return key_dest == key_menu && m_state == m_keys && bind_grab;
}

static qboolean M_IsMouseKey (int key)
{
	return (key >= K_MOUSE1 && key <= K_MOUSE5) || key == K_MWHEELUP || key == K_MWHEELDOWN;
}

void M_Keydown (int key, qboolean repeat)
{
	if (!ui_mouse.value && !V_TrackedSessionActive () && !M_WaitingForKeyBinding () && M_IsMouseKey (key))
		return;
	if (key == K_ESCAPE && key_dest == key_menu && M_CancelPendingConnection ())
		return;

	// Repeat navigation and editing, but never menu activation or binding capture.
	if (repeat)
	{
		if (M_WaitingForKeyBinding ())
			return;
		switch (key)
		{
		case K_UPARROW:
		case K_DOWNARROW:
		case K_LEFTARROW:
		case K_RIGHTARROW:
		case K_PGUP:
		case K_PGDN:
		case K_HOME:
		case K_END:
		case K_MWHEELUP:
		case K_MWHEELDOWN:
		case K_BACKSPACE:
		case K_DEL:
			break;
		default:
			return;
		}
	}

	if (key == K_MOUSE1 && !M_Mouse_ClickValid ())
		return;
	if (key == K_MOUSE1 && m_mouse_hover_state == m_state && m_mouse_hover_cursor)
		*m_mouse_hover_cursor = m_mouse_hover_value;

	if (M_Keyboard_Active ())
	{
		M_Keyboard_Key (key);
		return;
	}

	switch (m_state)
	{
	case m_none:
		return;

	case m_main:
		M_Main_Key (key);
		return;

	case m_singleplayer:
		M_SinglePlayer_Key (key);
		return;

	case m_load:
		M_Load_Key (key);
		return;

	case m_save:
		M_Save_Key (key);
		return;

	case m_multiplayer:
		M_MultiPlayer_Key (key);
		return;

	case m_setup:
		M_Setup_Key (key);
		return;

	case m_net:
		M_Net_Key (key);
		return;

	case m_options:
		M_Options_Key (key);
		return;

	case m_vroptions:
		M_VROptions_Key (key);
		return;

	case m_controller:
		M_ControllerOptions_Key (key);
		return;

	case m_game:
		M_GameOptions_Key (key);
		return;

	case m_graphics:
		M_GraphicsOptions_Key (key);
		return;

	case m_mods:
		M_Mods_Key (key);
		break;

	case m_update:
		M_Update_Key (key);
		break;

	case m_servermod:
		M_ServerModDownload_Key (key);
		return;

	case m_maps:
		M_Maps_Key (key);
		break;

	case m_skill:
		M_Skill_Key (key);
		break;

	case m_keys:
		M_Keys_Key (key);
		return;

	case m_video:
		M_Video_Key (key);
		return;

	case m_sound:
		M_SoundOptions_Key (key);
		return;

	case m_voice:
		M_VoiceOptions_Key (key);
		return;

	case m_help:
		M_Help_Key (key);
		return;

	case m_quit:
		M_Quit_Key (key);
		return;

	case m_lanconfig:
		M_LanConfig_Key (key);
		return;

	case m_mpgameoptions:
		M_MPGameOptions_Key (key);
		return;

	case m_search:
		M_Search_Key (key);
		break;

	case m_slist:
		M_ServerList_Key (key);
		return;
	}
}

void M_Charinput (int key)
{
	if (M_Keyboard_Active ())
	{
		M_Keyboard_Char (key);
		return;
	}
	switch (m_state)
	{
	case m_keys:
		M_Keys_CommandChar (key);
		return;
	case m_setup:
		M_Setup_Char (key);
		return;
	case m_mods:
		M_Mods_Char (key);
		return;
	case m_maps:
		M_Maps_Char (key);
		return;
	case m_quit:
		M_Quit_Char (key);
		return;
	case m_lanconfig:
		M_LanConfig_Char (key);
		return;
	default:
		return;
	}
}

qboolean M_TextEntry (void)
{
	if (M_Keyboard_Active ())
		return true;
	switch (m_state)
	{
	case m_keys:
		return key_dest == key_menu && keys_command_editor;
	case m_setup:
		return M_Setup_TextEntry ();
	case m_mods:
		return true;
	case m_maps:
		return M_Maps_TextEntry ();
	case m_quit:
		return M_Quit_TextEntry ();
	case m_lanconfig:
		return M_LanConfig_TextEntry ();
	default:
		return false;
	}
}

qboolean M_WaitingForKeyBinding (void)
{
	return key_dest == key_menu && m_state == m_keys && bind_grab;
}

void M_ConfigureNetSubsystem (void)
{
	// enable/disable net systems to match desired config
	Cbuf_AddText ("stopdemo\n");

	if (IPXConfig || TCPIPConfig)
		net_hostport = lan_config_port;
}
