/*
cl_view.c - player rendering positioning
Copyright (C) 2009 Uncle Mike

This program is free software: you can redistribute it and/or modify
it under the terms of the GNU General Public License as published by
the Free Software Foundation, either version 3 of the License, or
(at your option) any later version.

This program is distributed in the hope that it will be useful,
but WITHOUT ANY WARRANTY; without even the implied warranty of
MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
GNU General Public License for more details.
*/

#include "common.h"
#include "client.h"
#include "cl_tent.h"
#include "const.h"
#include "entity_types.h"
#include "vgui_draw.h"
#include "sound.h"
#include "input.h" // touch
#include "platform/platform.h" // GL_UpdateSwapInterval

/*
===============
V_CalcViewRect

calc frame rectangle (Quake1 style)
===============
*/
static void V_CalcViewRect( void )
{
	qboolean	full = false;
	int	sb_lines;
	float	size;

	if( Host_IsQuakeCompatible( ))
	{
		// intermission is always full screen
		if( cl.intermission ) size = 120.0f;
		else size = scr_viewsize.value;

		if( size >= 120.0f )
			sb_lines = 0;		// no status bar at all
		else if( size >= 110.0f )
			sb_lines = 24;		// no inventory
		else sb_lines = 48;

		if( scr_viewsize.value >= 100.0f )
		{
			full = true;
			size = 100.0f;
		}
		else size = scr_viewsize.value;

		if( cl.intermission )
		{
			size = 100.0f;
			sb_lines = 0;
			full = true;
		}
		size /= 100.0f;
	}
	else
	{
		full = true;
		sb_lines = 0;
		size = 1.0f;
	}

	clgame.viewport[2] = refState.width * size;
	clgame.viewport[3] = refState.height * size;

	if( clgame.viewport[3] > refState.height - sb_lines )
		clgame.viewport[3] = refState.height - sb_lines;
	if( clgame.viewport[3] > refState.height )
		clgame.viewport[3] = refState.height;

	clgame.viewport[0] = ( refState.width - clgame.viewport[2] ) / 2;
	if( full ) clgame.viewport[1] = 0;
	else clgame.viewport[1] = ( refState.height - sb_lines - clgame.viewport[3] ) / 2;

}

/*
===============
VIEWMODEL SWAY (engine-level, works with any mod)

Weapon "lag" effect: the viewmodel trails behind the view rotation.
Enable globally via start parameter  -viewmodelswayios 1   (same style as -game)
or from the console:  viewmodelswayios 1 / 0.
Also adjustable from console:
   viewmodelswayios_scale  strength of the lag
   viewmodelswayios_speed  how fast the weapon catches up
Reference feel: GoldClient viewmodel_lag_scale/speed, CS1.6 MH Vmodel Lag/Sway.
===============
*/
CVAR_DEFINE_AUTO( viewmodelswayios, "1", 0, "engine-level viewmodel sway (weapon lag): 1=on 0=off" );
CVAR_DEFINE_AUTO( viewmodelswayios_scale, "0.5", 0, "viewmodel sway strength (how far weapon lags behind view)" );
CVAR_DEFINE_AUTO( viewmodelswayios_speed, "8.0", 0, "viewmodel sway spring rate (how fast weapon catches up)" );

/*
===============
engine-level experimental custom shaders / post-processing switch.
The renderer (ref/gl/gl_post.c) reads this cvar when presenting the
scene. Enable globally via start parameter  -customshader 1   (same
style as -game) or from the console:  customshader 1 / 0.
===============
*/
CVAR_DEFINE_AUTO( customshader, "1", 0, "engine-level experimental custom shaders / post-processing (ref_gl): 1=on 0=off" );

void V_InitCustomShader( void )
{
	char buf[16];

	Cvar_RegisterVariable( &customshader );

	// global start parameter: -customshader 1 (same style as -game)
	if( Sys_GetParmFromCmdLine( "-customshader", buf ))
		Cvar_DirectSet( &customshader, buf );
}


/*
===============
post-processing / lighting settings owned by the engine side.

The ref dll registers its own copies of these cvars, but that registration
path has proven unreliable on iOS; owning them here guarantees they always
exist, so the console and the in-game settings panel can drive them.
===============
*/
static const char *v_postCvars[][2] =
{
	{ "post_ssao",           "1"    },
	{ "post_ssao_strength",  "1.2"  },
	{ "post_ssao_radius",    "0.02" },
	{ "post_ssr",            "1"    },
	{ "post_ssr_strength",   "0.75" },
	{ "post_ssr_maxdist",    "900"  },
	{ "post_ssr_steps",      "26"   },
	{ "post_bloom",          "1"    },
	{ "post_bloom_strength", "0.6"  },
	{ "post_fxaa",           "1"    },
	{ "post_pseudonormal",   "1"    },
};

// one handler for the prefix-less toggles: "ssao", "ssao 0", ...
static void V_PostFeatureCommand( void )
{
	const char *cmd = Cmd_Argv( 0 );
	const char *cvar = NULL;

	if( !Q_stricmp( cmd, "ssao" ))            cvar = "post_ssao";
	else if( !Q_stricmp( cmd, "ssr" ))        cvar = "post_ssr";
	else if( !Q_stricmp( cmd, "bloom" ))      cvar = "post_bloom";
	else if( !Q_stricmp( cmd, "fxaa" ))       cvar = "post_fxaa";
	else if( !Q_stricmp( cmd, "postfx" ))     cvar = "customshader";
	else if( !Q_stricmp( cmd, "sway" ))       cvar = "viewmodelswayios";
	else if( !Q_stricmp( cmd, "flashlight" )) cvar = "flashlight";
	else if( !Q_stricmp( cmd, "water" ))      cvar = "r_water_reflect";

	if( !cvar )
		return;

	if( Cmd_Argc() > 1 )
		Cvar_Set( cvar, Cmd_Argv( 1 ));
	else
		Cvar_SetValue( cvar, Cvar_VariableValue( cvar ) != 0.0f ? 0.0f : 1.0f );

	Con_Printf( "%s = %s\n", cvar, Cvar_VariableString( cvar ));
}

void V_InitPostSettings( void )
{
	int i;

	for( i = 0; i < (int)( sizeof( v_postCvars ) / sizeof( v_postCvars[0] )); i++ )
		Cvar_Get( v_postCvars[i][0], v_postCvars[i][1], 0, "post-processing" );

	Cvar_Get( "flashlight", "1", 0, "view-attached flashlight dynamic light" );
	Cvar_Get( "r_water_reflect", "1", 0, "fresnel reflection tint on water surfaces" );
	Cvar_Get( "r_viewmodel_envshadow", "1", 0, "darken viewmodel when the player is in shadow" );

	Cmd_AddCommand( "ssao", V_PostFeatureCommand, "toggle SSAO" );
	Cmd_AddCommand( "ssr", V_PostFeatureCommand, "toggle screen space reflections" );
	Cmd_AddCommand( "bloom", V_PostFeatureCommand, "toggle bloom" );
	Cmd_AddCommand( "fxaa", V_PostFeatureCommand, "toggle FXAA" );
	Cmd_AddCommand( "postfx", V_PostFeatureCommand, "toggle the whole post chain" );
	Cmd_AddCommand( "sway", V_PostFeatureCommand, "toggle viewmodel sway" );
	Cmd_AddCommand( "flashlight", V_PostFeatureCommand, "toggle the flashlight" );
	Cmd_AddCommand( "water", V_PostFeatureCommand, "toggle water reflections" );
}

/*
===============
V_UpdateFlashlight - keep a dlight glued to the view.

The ref applies the cone falloff for slot 0, so this stays a cheap
"Source style" spot light without touching the surface lighting code.
===============
*/
static void V_UpdateFlashlight( void )
{
	dlight_t *dl;
	vec3_t forward, right, up;

	if( Cvar_VariableValue( "flashlight" ) == 0.0f )
		return;

	dl = CL_AllocDlight( 0 );
	if( !dl )
		return;

	AngleVectors( cl.viewangles, forward, right, up );
	VectorCopy( clgame.viewent.origin, dl->origin );
	VectorMA( dl->origin, 10.0f, forward, dl->origin );
	dl->origin[2] += 4.0f;

	dl->radius = 620.0f;
	// dlight_t::color is uint8 0..255, not 0..1 -- writing floats here truncated
	// to 1/0/0 and painted a red blob around the player
	dl->color.r = 255;
	dl->color.g = 249;
	dl->color.b = 232;
	dl->minlight = 0.0f;
	dl->dark = false;
	dl->die = cl.time + 0.2f;
	dl->decay = 0.0f;
}

static vec3_t vsway_lastangles;
static float  vsway_side = 0.0f;
static float  vsway_up   = 0.0f;

void V_InitViewModelSway( void )
{
	char buf[16];

	Cvar_RegisterVariable( &viewmodelswayios );
	Cvar_RegisterVariable( &viewmodelswayios_scale );
	Cvar_RegisterVariable( &viewmodelswayios_speed );

	// global start parameter: -viewmodelswayios 1 (same style as -game)
	if( Sys_GetParmFromCmdLine( "-viewmodelswayios", buf ))
		Cvar_DirectSet( &viewmodelswayios, buf );
}

// apply sway to viewmodel position; call after pfnCalcRefdef each frame
static void V_ApplyViewModelSway( const ref_params_t *rp )
{
	float frametime, scale, speed, k, dyaw, dpitch, targetSide, targetUp;
	vec3_t forward, right, up;

	if( !viewmodelswayios.value )
	{
		vsway_side = vsway_up = 0.0f;
		VectorCopy( rp->viewangles, vsway_lastangles );
		return;
	}

	if( !clgame.viewent.model )
		return; // no viewmodel drawn

	frametime = host.frametime;
	if( frametime <= 0.0f )
		frametime = 0.001f;

	// angular delta since last frame, wrapped to [-180,180]
	dyaw   = anglemod( rp->viewangles[1] - vsway_lastangles[1] );
	dpitch = anglemod( rp->viewangles[0] - vsway_lastangles[0] );
	if( dyaw > 180.0f ) dyaw -= 360.0f;
	else if( dyaw < -180.0f ) dyaw += 360.0f;
	if( dpitch > 180.0f ) dpitch -= 360.0f;
	else if( dpitch < -180.0f ) dpitch += 360.0f;
	VectorCopy( rp->viewangles, vsway_lastangles );

	scale = viewmodelswayios_scale.value;
	speed = viewmodelswayios_speed.value;
	if( speed < 1.0f ) speed = 1.0f;

	// weapon lags against the turn: turning right pushes it left, turning up pushes it down
	// 0.01 was far too small to see (a few degrees/frame * 0.5 * 0.01 ~= 0.02 units).
	// Use a per-degree amount in viewmodel units, then clamp so it never looks broken.
	targetSide = -dyaw   * scale * 0.45f;
	targetUp   =  dpitch * scale * 0.45f;
	if( targetSide >  6.0f ) targetSide =  6.0f;
	if( targetSide < -6.0f ) targetSide = -6.0f;
	if( targetUp   >  5.0f ) targetUp   =  5.0f;
	if( targetUp   < -5.0f ) targetUp   = -5.0f;

	k = Q_min( 1.0f, frametime * speed );
	vsway_side += ( targetSide - vsway_side ) * k;
	vsway_up   += ( targetUp   - vsway_up   ) * k;

	AngleVectors( rp->viewangles, forward, right, up );
	clgame.viewent.origin[0] += right[0] * vsway_side + up[0] * vsway_up;
	clgame.viewent.origin[1] += right[1] * vsway_side + up[1] * vsway_up;
	clgame.viewent.origin[2] += right[2] * vsway_side + up[2] * vsway_up;
}

/*
===============
V_SetupViewModel
===============
*/
static void V_SetupViewModel( void )
{
	cl_entity_t	*view = &clgame.viewent;
	player_info_t	*info = &cl.players[cl.playernum];

	if( !cl.local.weaponstarttime )
		cl.local.weaponstarttime = cl.time;

	// setup the viewent variables
	view->curstate.colormap = (info->topcolor & 0xFFFF)|((info->bottomcolor << 8) & 0xFFFF);
	view->curstate.number = cl.playernum + 1;
	view->index = cl.playernum + 1;
	view->model = CL_ModelHandle( cl.local.viewmodel );
	view->curstate.modelindex = cl.local.viewmodel;
	view->curstate.sequence = cl.local.weaponsequence;
	view->curstate.rendermode = kRenderNormal;

	// alias models has another animation methods
	if( view->model && view->model->type == mod_studio )
	{
		view->curstate.animtime = cl.local.weaponstarttime;
		view->curstate.frame = 0.0f;
	}
}

/*
===============
V_SetRefParams
===============
*/
static void V_SetRefParams( ref_params_t *fd )
{
	memset( fd, 0, sizeof( ref_params_t ));

	VectorCopy( refState.vieworg, fd->vieworg );
	VectorCopy( refState.viewangles, fd->viewangles );

	// Compute view vectors from angles each frame
	AngleVectors( fd->viewangles, fd->forward, fd->right, fd->up );

	fd->frametime = host.frametime;
	fd->time = cl.time;

	fd->intermission = cl.intermission;
	fd->paused = (cl.paused != 0);
	fd->spectator = (cls.spectator != 0);
	fd->onground = (cl.local.onground != -1);
	fd->waterlevel = cl.local.waterlevel;

	VectorCopy( cl.simvel, fd->simvel );
	VectorCopy( cl.simorg, fd->simorg );

	VectorCopy( cl.viewheight, fd->viewheight );
	fd->idealpitch = cl.local.idealpitch;

	VectorCopy( cl.viewangles, fd->cl_viewangles );
	fd->health = cl.local.health;
	VectorCopy( cl.crosshairangle, fd->crosshairangle );
	if( Host_IsQuakeCompatible( ))
		fd->viewsize = scr_viewsize.value;
	else fd->viewsize = 120.0f;

	VectorCopy( cl.punchangle, fd->punchangle );
	fd->maxclients = cl.maxclients;
	fd->viewentity = cl.viewentity;
	fd->playernum = cl.playernum;
	fd->max_entities = clgame.maxEntities;
	fd->demoplayback = cls.demoplayback;
	fd->hardware = 1; // OpenGL

	if( cl.first_frame || cl.skip_interp )
	{
		cl.first_frame = false;		// now can be unlocked
		fd->smoothing = true;		// NOTE: currently this used to prevent ugly un-duck effect while level is changed
	}
	else fd->smoothing = cl.local.pushmsec;		// enable smoothing in multiplayer by server request (AMX uses)

	// get pointers to movement vars and user cmd
	fd->movevars = &clgame.movevars;
	fd->cmd = &cl.cmd;

	// setup viewport
	fd->viewport[0] = clgame.viewport[0];
	fd->viewport[1] = clgame.viewport[1];
	fd->viewport[2] = clgame.viewport[2];
	fd->viewport[3] = clgame.viewport[3];

	fd->onlyClientDraw = 0;	// reset clientdraw
	fd->nextView = 0;		// reset nextview
}

/*
===============
V_MergeOverviewRefdef

merge refdef with overview settings
===============
*/
static void V_RefApplyOverview( ref_viewpass_t *rvp )
{
	ref_overview_t	*ov = &clgame.overView;

	if( !CL_IsDevOverviewMode( ))
		return;

	// NOTE: Xash3D may use 16:9 or 16:10 aspects
	float aspect = (float)refState.width / (float)refState.height;

	float size_x = fabs( 8192.0f / ov->flZoom );
	float size_y = fabs( 8192.0f / (ov->flZoom * aspect ));

	// compute rectangle
	ov->xLeft = -(size_x / 2);
	ov->xRight = (size_x / 2);
	ov->yTop = -(size_y / 2);
	ov->yBottom = (size_y / 2);

	if( CL_IsDevOverviewMode() == 1 )
	{
		Con_NPrintf( 0, " Overview: Zoom %.2f, Map Origin (%.2f, %.2f, %.2f), Z Min %.2f, Z Max %.2f, Rotated %i\n",
		ov->flZoom, ov->origin[0], ov->origin[1], ov->origin[2], ov->zNear, ov->zFar, ov->rotated );
	}

	VectorCopy( ov->origin, rvp->vieworigin );
	rvp->vieworigin[2] = ov->zFar + ov->zNear;
	vec2_t mins = Vec2( rvp->vieworigin );
	vec2_t maxs = Vec2( rvp->vieworigin );

	mins[!ov->rotated] += ov->xLeft;
	maxs[!ov->rotated] += ov->xRight;
	mins[ov->rotated] += ov->yTop;
	maxs[ov->rotated] += ov->yBottom;

	rvp->viewangles[0] = 90.0f;
	rvp->viewangles[1] = 90.0f;
	rvp->viewangles[2] = (ov->rotated) ? (ov->flZoom < 0.0f) ? 180.0f : 0.0f : (ov->flZoom < 0.0f) ? -90.0f : 90.0f;

	SetBits( rvp->flags, RF_DRAW_OVERVIEW );

	ref.dllFuncs.GL_OrthoBounds( mins, maxs );
}

/*
====================
V_CalcFov
====================
*/
static float V_CalcFov( float *fov_x, float width, float height )
{
	if( *fov_x < 1.0f || *fov_x > 179.0f )
		*fov_x = 90.0f; // default value

	float x = width / tan( DEG2RAD( *fov_x ) * 0.5f );
	float half_fov_y = atan( height / x );

	return RAD2DEG( half_fov_y ) * 2;
}

/*
====================
V_AdjustFov
====================
*/
static void V_AdjustFov( float *fov_x, float *fov_y, float width, float height, qboolean lock_x )
{
	float x, y;

	if( width * 3 == 4 * height || width * 4 == height * 5 )
	{
		// 4:3 or 5:4 ratio
		return;
	}

	if( lock_x )
	{
		*fov_y = 2 * atan((width * 3) / (height * 4) * tan( *fov_y * M_PI_F / 360.0f * 0.5f )) * 360 / M_PI_F;
		return;
	}

	y = V_CalcFov( fov_x, 640, 480 );
	x = *fov_x;

	*fov_x = V_CalcFov( &y, height, width );
	if( *fov_x < x ) *fov_x = x;
	else *fov_y = y;
}

/*
=============
V_GetRefParams
=============
*/
static void V_GetRefParams( ref_params_t *fd, ref_viewpass_t *rvp )
{
	// part1: deniable updates
	VectorCopy( fd->simvel, cl.simvel );
	VectorCopy( fd->simorg, cl.simorg );
	VectorCopy( fd->punchangle, cl.punchangle );
	VectorCopy( fd->viewheight, cl.viewheight );

	// part2: really used updates
	VectorCopy( fd->crosshairangle, cl.crosshairangle );
	VectorCopy( fd->cl_viewangles, cl.viewangles );

	// setup ref_viewpass
	rvp->viewport[0] = fd->viewport[0];
	rvp->viewport[1] = fd->viewport[1];
	rvp->viewport[2] = fd->viewport[2];
	rvp->viewport[3] = fd->viewport[3];

	VectorCopy( fd->vieworg, rvp->vieworigin );
	VectorCopy( fd->viewangles, rvp->viewangles );

	rvp->viewentity = fd->viewentity;

	// calc FOV
	rvp->fov_x = bound( 10.0f, cl.local.scr_fov, 150.0f ); // this is a final fov value

	// first we need to compute FOV and other things that needs for frustum properly work
	rvp->fov_y = V_CalcFov( &rvp->fov_x, clgame.viewport[2], clgame.viewport[3] );

	// adjust FOV for widescreen
	if( refState.wideScreen && r_adjust_fov.value )
		V_AdjustFov( &rvp->fov_x, &rvp->fov_y, clgame.viewport[2], clgame.viewport[3], false );

	rvp->flags = 0;

	if( fd->onlyClientDraw )
		SetBits( rvp->flags, RF_ONLY_CLIENTDRAW );
	SetBits( rvp->flags, RF_DRAW_WORLD );
}

/*
==================
V_PreRender

==================
*/
qboolean V_PreRender( void )
{
	// too early
	if( !ref.initialized )
		return false;

	if( host.status == HOST_SLEEP )
		return false;

	// if the screen is disabled (loading plaque is up)
	if( cls.disable_screen )
	{
		if(( host.realtime - cls.disable_screen ) > cl_timeout.value )
		{
			Con_Reportf( "%s: loading plaque timed out\n", __func__ );
			cls.disable_screen = 0.0f;
		}
		return false;
	}

	V_CheckGamma();

	ref.dllFuncs.R_BeginFrame( !cl.paused && ( cls.state == ca_active ));

	GL_UpdateSwapInterval( );

	return true;
}

//============================================================================

/*
====================
V_ApplyRefUnderwater

apply underwater fov effect
====================
*/
static void V_ApplyRefUnderwater( ref_viewpass_t *rvp )
{
	if( !FBitSet( rvp->flags, RF_DRAW_CUBEMAP|RF_DRAW_OVERVIEW ))
		return;

	if( !FBitSet( host.features, ENGINE_QUAKE_COMPATIBLE ))
		return;

	if( cl.local.waterlevel < 3 )
		return;

	rvp->fov_x = atan( tan( DEG2RAD( rvp->fov_x ) / 2 ) * ( 0.97f + sin( cl.time * 1.5f ) * 0.03f )) * 2 / (M_PI_F / 180.0f);
	rvp->fov_y = atan( tan( DEG2RAD( rvp->fov_y ) / 2 ) * ( 1.03f - sin( cl.time * 1.5f ) * 0.03f )) * 2 / (M_PI_F / 180.0f);

}

/*
==================
V_RenderView

==================
*/
void V_RenderView( void )
{
	// HACKHACK: make ref params static
	// not really critical but allows client.dll to take address of refdef and don't trigger ASan
	static ref_params_t	rp;
	ref_viewpass_t	rvp;
	int		viewnum = 0;

	if( !cl.video_prepped || ( !ui_renderworld.value && UI_IsVisible() && !cl.background ))
		return; // still loading

	V_CalcViewRect ();	// compute viewport rectangle
	V_SetRefParams( &rp );
	V_SetupViewModel ();
	ref.dllFuncs.R_Set2DMode( false );
	SCR_DirtyScreen();
	ref.dllFuncs.GL_BackendStartFrame ();

	do
	{
		clgame.dllFuncs.pfnCalcRefdef( &rp );

		// client dll may replace viewmodel in pfnCalcRefdef, so set animtime again
		// V_SetupViewModel did it only for the model known before this call
		if( clgame.viewent.model && clgame.viewent.model->type == mod_studio )
			clgame.viewent.curstate.animtime = cl.local.weaponstarttime;

		// engine-level viewmodel sway (weapon lag), works with any mod
		if( viewnum == 0 && !CL_IsDevOverviewMode( ))
			V_ApplyViewModelSway( &rp );
			V_UpdateFlashlight();

		V_GetRefParams( &rp, &rvp );
		V_RefApplyOverview( &rvp );
		V_ApplyRefUnderwater( &rvp );

		if( viewnum == 0 && FBitSet( rvp.flags, RF_ONLY_CLIENTDRAW ))
		{
			ref.dllFuncs.R_ClearScreen();
		}

		GL_RenderFrame( &rvp );
		S_UpdateFrame( &rvp );
		viewnum++;

	} while( rp.nextView );

	// draw debug triangles on a server
	SV_DrawDebugTriangles ();
	ref.dllFuncs.GL_BackendEndFrame ();
}

#define POINT_SIZE		16.0f
#define NODE_INTERVAL_X(x)	(x * 16.0f)
#define NODE_INTERVAL_Y(x)	(x * 16.0f)

static void R_DrawLeafNode( float x, float y, float scale )
{
	float downScale = scale * 0.25f;// * POINT_SIZE;

	ref.dllFuncs.R_DrawStretchPic( x - downScale * 0.5f, y - downScale * 0.5f, downScale, downScale, 0, 0, 1, 1, R_GetBuiltinTexture( REF_PARTICLE_TEXTURE ) );
}

static void R_DrawNodeConnection( float x, float y, float x2, float y2 )
{
	ref.dllFuncs.Begin( TRI_LINES );
		ref.dllFuncs.Vertex3f( x, y, 0 );
		ref.dllFuncs.Vertex3f( x2, y2, 0 );
	ref.dllFuncs.End( );
}

static void R_ShowTree_r( mnode_t *node, float x, float y, float scale, int shownodes, mleaf_t *viewleaf )
{
	float	downScale = scale * 0.8f;

	downScale = Q_max( downScale, 1.0f );

	if( !node ) return;

	world.recursion_level++;

	if( node->contents < 0 )
	{
		mleaf_t	*leaf = (mleaf_t *)node;

		if( world.recursion_level > world.max_recursion )
			world.max_recursion = world.recursion_level;

		if( shownodes == 1 )
		{
			if( cl.worldmodel->leafs == leaf )
				ref.dllFuncs.Color4f( 1.0f, 1.0f, 1.0f, 1.0f );
			else if( viewleaf && viewleaf == leaf )
				ref.dllFuncs.Color4f( 1.0f, 0.0f, 0.0f, 1.0f );
			else ref.dllFuncs.Color4f( 0.0f, 1.0f, 0.0f, 1.0f );
			R_DrawLeafNode( x, y, scale );
		}
		world.recursion_level--;
		return;
	}

	if( shownodes == 1 )
	{
		ref.dllFuncs.Color4f( 0.0f, 0.0f, 1.0f, 1.0f );
		R_DrawLeafNode( x, y, scale );
	}
	else if( shownodes == 2 )
	{
		R_DrawNodeConnection( x, y, x - scale, y + scale );
		R_DrawNodeConnection( x, y, x + scale, y + scale );
	}

	R_ShowTree_r( node_child( node, 1, cl.worldmodel ), x - scale, y + scale, downScale, shownodes, viewleaf );
	R_ShowTree_r( node_child( node, 0, cl.worldmodel ), x + scale, y + scale, downScale, shownodes, viewleaf );

	world.recursion_level--;
}

static void R_ShowTree( void )
{
	float	x = (float)((refState.width - (int)POINT_SIZE) >> 1);
	float	y = NODE_INTERVAL_Y(1.0f);

	if( !cl.worldmodel || !r_showtree.value )
		return;

	world.recursion_level = 0;
	mleaf_t *viewleaf = Mod_PointInLeaf( refState.vieworg, cl.worldmodel->nodes, cl.worldmodel );

	ref.dllFuncs.TriRenderMode( kRenderTransTexture );

	//pglLineWidth( 2.0f );
	ref.dllFuncs.Color4f( 1, 0.7f, 0, 1.0f );
	//pglDisable( GL_TEXTURE_2D );
	R_ShowTree_r( cl.worldmodel->nodes, x, y, world.max_recursion * 3.5f, 2, viewleaf );
	//pglEnable( GL_TEXTURE_2D );
	//pglLineWidth( 1.0f );

	R_ShowTree_r( cl.worldmodel->nodes, x, y, world.max_recursion * 3.5f, 1, viewleaf );

	Con_NPrintf( 0, "max recursion %d\n", world.max_recursion );
}

/*
==================
V_PostRender

==================
*/
void V_PostRender( void )
{
	qboolean		draw_2d = false;

	ref.dllFuncs.R_AllowFog( false );
	ref.dllFuncs.R_Set2DMode( true );

	if( cls.state == ca_active && cls.signon == SIGNONS && cls.scrshot_action != scrshot_mapshot )
	{
		SCR_TileClear();
		CL_DrawHUD( CL_ACTIVE );
		VGui_Paint();
	}

	switch( cls.scrshot_action )
	{
	case scrshot_inactive:
	case scrshot_normal:
	case scrshot_snapshot:
		draw_2d = true;
		break;
	}

	if( draw_2d )
	{
		SCR_RSpeeds();
		SCR_NetSpeeds();
		SCR_DrawPos();
		SCR_DrawEnts();
		SCR_DrawNetGraph();
		SCR_DrawUserCmd();
		Joy_DrawDebug();
		IN_GyroDrawDebug();
		SV_DrawOrthoTriangles();
		CL_DrawDemoRecording();
		CL_DrawHUD( CL_CHANGELEVEL );
		ref.dllFuncs.R_ShowTextures();
		R_ShowTree();
		UI_UpdateMenu( host.realtime );
		Con_DrawVersion();
		Con_DrawConsole();
		Con_DrawDebug(); // must be last
		Touch_Draw();
		OSK_Draw();
		Platform_DrawCursor();

		S_ExtraUpdate();
	}

	SCR_MakeScreenShot();
	ref.dllFuncs.R_AllowFog( true );
	Platform_SetTimer( 0.0f );
	ref.dllFuncs.R_EndFrame();

	V_CheckGammaEnd();
}
