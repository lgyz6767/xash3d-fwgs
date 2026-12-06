/*
cl_settingsui.c - in-game touch settings panel for the custom shader / sway build.

Toggle: the prefix-less console command "settings" (alias "ui").
Draw:   appended to CL_DrawHUD() so it sits on top of the HUD.
Input:  taps are consumed in IN_TouchEvent() before the touch layer sees them.

The panel is text + rects only, so it needs no new assets.
*/
#include "common.h"
#include "client.h"
#include "input.h"

static qboolean s_open = false;
static qboolean s_inited = false;

typedef enum { ROW_TOGGLE, ROW_STEP, ROW_CLOSE } rowkind_t;

typedef struct
{
	const char *label;   // shown text
	rowkind_t   kind;
	const char *cvar;    // engine cvar name driven by this row
	float       step;    // +/- step for ROW_STEP
	float       min;     // lower clamp for ROW_STEP (negative allowed when < 0)
} row_t;

static row_t s_rows[] =
{
	{ "Viewmodel Sway",   ROW_TOGGLE, "viewmodelswayios",       0.0f,   0.0f },
	// negative amount = weapon lags the other way, so clamp at -3 instead of 0
	{ "  Sway Amount",    ROW_STEP,   "viewmodelswayios_scale", 0.1f,  -3.0f },
	{ "  Sway Return",    ROW_STEP,   "viewmodelswayios_speed", 1.0f,   1.0f },
	{ "PostProcess",      ROW_TOGGLE, "customshader",           0.0f,   0.0f },
	{ "  SSAO",           ROW_TOGGLE, "post_ssao",              0.0f,   0.0f },
	{ "  SSAO Strength",  ROW_STEP,   "post_ssao_strength",     0.1f,   0.0f },
	{ "  SSAO Radius",    ROW_STEP,   "post_ssao_radius",       0.005f, 0.002f },
	{ "  Bloom",          ROW_TOGGLE, "post_bloom",             0.0f,   0.0f },
	{ "  Bloom Strength", ROW_STEP,   "post_bloom_strength",    0.1f,   0.0f },
	{ "  FXAA",           ROW_TOGGLE, "post_fxaa",              0.0f,   0.0f },
	{ "  Pseudo Normal",  ROW_TOGGLE, "post_pseudonormal",      0.0f,   0.0f },
	{ "  SSR",            ROW_TOGGLE, "post_ssr",               0.0f,   0.0f },
	{ "  SSR Strength",   ROW_STEP,   "post_ssr_strength",      0.1f,   0.0f },
	{ "Flashlight",       ROW_TOGGLE, "flashlight",             0.0f,   0.0f },
	{ "Water Reflect",    ROW_TOGGLE, "r_water_reflect",        0.0f,   0.0f },
	{ "Close",            ROW_CLOSE,  NULL,                     0.0f,   0.0f },
};

#define NUM_ROWS  (int)( sizeof( s_rows ) / sizeof( s_rows[0] ))
#define ROW_H     46.0f
#define PANEL_W   560.0f

static float PanelX( void ) { return Q_max( 10.0f, refState.width - PANEL_W - 16.0f ); }

static void FillRect( float x, float y, float w, float h, int r, int g, int b, int a )
{
	ref.dllFuncs.Color4ub( r, g, b, a );
	ref.dllFuncs.GL_SetRenderMode( kRenderTransTexture );
	ref.dllFuncs.R_DrawStretchPic( x, y, w, h, 0, 0, 1, 1, R_GetBuiltinTexture( REF_WHITE_TEXTURE ));
}

static void UI_SettingsToggle_f( void )
{
	s_open = !s_open;
	Con_Printf( "settings panel %s\n", s_open ? "shown" : "hidden" );
}

static void UI_SettingsInitOnce( void )
{
	if( s_inited )
		return;
	s_inited = true;
	Cmd_AddCommand( "settings", UI_SettingsToggle_f, "show/hide the in-game settings panel" );
	Cmd_AddCommand( "ui", UI_SettingsToggle_f, "alias of settings" );
}

void UI_SettingsInit( void )
{
	UI_SettingsInitOnce();
}

void UI_SettingsDraw( void )
{
	float px, py, pw;
	int i;

	UI_SettingsInitOnce();

	if( !s_open )
		return;

	if( refState.width <= 0 || refState.height <= 0 )
		return;

	px = PanelX();
	py = 60.0f;
	pw = PANEL_W;

	// backdrop
	FillRect( px - 12.0f, py - 34.0f, pw + 24.0f, ( ROW_H * NUM_ROWS ) + 60.0f, 0, 0, 0, 190 );
	Con_DrawString( (int)px, (int)( py - 26.0f ), "SETTINGS (tap to change)", (rgba_t){ 255, 220, 80, 255 } );

	for( i = 0; i < NUM_ROWS; i++ )
	{
		float ry = py + ROW_H * i;
		const char *name = s_rows[i].cvar;
		float v = 0.0f;

		if( name )
			v = Cvar_VariableValue( name );

		if( i & 1 )
			FillRect( px, ry, pw, ROW_H - 2.0f, 255, 255, 255, 18 );

		if( s_rows[i].kind == ROW_TOGGLE )
		{
			char buf[128];
			Q_snprintf( buf, sizeof( buf ), "%s : %s", s_rows[i].label, v != 0.0f ? "ON" : "OFF" );
			Con_DrawString( (int)( px + 10.0f ), (int)( ry + 12.0f ), buf, (rgba_t){ 255, 255, 255, 255 } );
		}
		else if( s_rows[i].kind == ROW_STEP )
		{
			char buf[160];
			Q_snprintf( buf, sizeof( buf ), "%s  %.3f", s_rows[i].label, v );
			Con_DrawString( (int)( px + 10.0f ), (int)( ry + 12.0f ), buf, (rgba_t){ 255, 255, 255, 255 } );
			// +/- hit boxes (right side)
			FillRect( px + pw - 150.0f, ry + 6.0f, 60.0f, ROW_H - 14.0f, 255, 255, 255, 40 );
			Con_DrawString( (int)( px + pw - 132.0f ), (int)( ry + 12.0f ), "-", (rgba_t){ 255, 255, 255, 255 } );
			FillRect( px + pw - 80.0f, ry + 6.0f, 60.0f, ROW_H - 14.0f, 255, 255, 255, 40 );
			Con_DrawString( (int)( px + pw - 62.0f ), (int)( ry + 12.0f ), "+", (rgba_t){ 255, 255, 255, 255 } );
		}
		else
		{
			Con_DrawString( (int)( px + 10.0f ), (int)( ry + 12.0f ), s_rows[i].label, (rgba_t){ 255, 120, 120, 255 } );
		}
	}
}

qboolean UI_SettingsTouch( float x, float y )
{
	float px = PanelX(), py = 60.0f;
	float vx, vy;
	int i;

	if( !s_open )
		return false;

	vx = x * refState.width;
	vy = y * refState.height;

	if( vx < px || vx > px + PANEL_W )
		return false;

	for( i = 0; i < NUM_ROWS; i++ )
	{
		float ry = py + ROW_H * i;
		if( vy < ry || vy > ry + ROW_H )
			continue;

		if( s_rows[i].kind == ROW_CLOSE )
		{
			s_open = false;
			return true;
		}

		if( s_rows[i].kind == ROW_TOGGLE )
		{
			float v = Cvar_VariableValue( s_rows[i].cvar );
			Cvar_SetValue( s_rows[i].cvar, v != 0.0f ? 0.0f : 1.0f );
			return true;
		}

		if( s_rows[i].kind == ROW_STEP )
		{
			float v = Cvar_VariableValue( s_rows[i].cvar );
			if( vx > px + PANEL_W - 80.0f )
				v += s_rows[i].step;      // +
			else if( vx > px + PANEL_W - 150.0f )
				v -= s_rows[i].step;      // -
			else
				return false;
			if( v < s_rows[i].min ) v = s_rows[i].min;
			Cvar_SetValue( s_rows[i].cvar, v );
			return true;
		}

		return true;
	}

	return true; // taps inside the panel never leak to the game
}
