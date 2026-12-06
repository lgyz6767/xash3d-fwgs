/*
gl_post.c - experimental engine-level custom shaders / post-processing
Copyright (C) 2026

Experimental deferred-ish post chain on top of the existing FBO pipeline.
Master switch is the engine cvar "customshader" (set at startup via
-start parameter "-customshader 1", same style as -game). When on, the
3D scene is rendered into an offscreen target and then processed by a
chain of GLSL passes (pseudo-normal reconstruction -> SSAO -> bloom -> FXAA)
before it is presented. Works with any mod.

Reference feel: MetahookSv post-processing, FXAA 3.11 (public domain),
GoldClient-style tunable strength.
*/

#include "gl_local.h"

#include <stdlib.h> // malloc/free for shader info logs
#include <stdarg.h>

// one-shot logging helper: every call site prints at most once, so the console
// stays readable but we can tell exactly how far the chain got
static unsigned int g_postLogMask = 0;

void GL_PostLog( int id, const char *fmt, ... )
{
	char buf[512];
	va_list ap;

	if( id < 0 || id > 31 || ( g_postLogMask & ( 1u << id )))
		return;

	g_postLogMask |= ( 1u << id );
	va_start( ap, fmt );
	Q_vsnprintf( buf, sizeof( buf ), fmt, ap );
	va_end( ap );
	gEngfuncs.Con_Printf( "[post] %s\n", buf );
}

// Only the desktop GL and GLES3 renderers have a programmable pipeline that can
// run this post chain.  gles1 (NanoGL) and gles2 (gl-wes) are skipped: they have
// no fragment shaders (gles1) or use a different shader dialect (gles2).  For
// those, GL_RunPostIfEnabled() is stubbed below and returns false.
#if !XASH_GLES || XASH_GLES3COMPAT

// GLSL version/header selection: desktop uses GLSL 1.10; GLES3 (gles3compat)
// accepts GLSL ES 1.00 shaders, which share the attribute/varying/texture2D/
// gl_FragColor dialect we use, so only the #version and precision lines differ.
#if XASH_GLES3COMPAT
#define POST_GLSL_HEADER_VERT "#version 100\nprecision highp float;\n"
#define POST_GLSL_HEADER_FRAG "#version 100\nprecision highp float;\nprecision highp int;\nprecision highp sampler2D;\n"
#else
#define POST_GLSL_HEADER_VERT "#version 110\n"
#define POST_GLSL_HEADER_FRAG "#version 110\n"
#endif

/*
===============
Post cvars (renderer-side, settable from console in any mod)
===============
*/
static CVAR_DEFINE_AUTO( post_ssao, "1", 0, "enable SSAO (ambient occlusion from scene depth)" );
static CVAR_DEFINE_AUTO( post_pseudonormal, "1", 0, "enable pseudo-normal reconstruction from depth (feeds SSAO)" );
static CVAR_DEFINE_AUTO( post_bloom, "1", 0, "enable bloom (bright pass + blur + composite)" );
static CVAR_DEFINE_AUTO( post_fxaa, "1", 0, "enable FXAA anti-aliasing" );
static CVAR_DEFINE_AUTO( post_bloom_strength, "0.6", 0, "bloom intensity" );
static CVAR_DEFINE_AUTO( post_ssao_strength, "1.2", 0, "SSAO strength" );
static CVAR_DEFINE_AUTO( post_ssao_radius, "0.02", 0, "SSAO sampling radius (fraction of screen)" );
static CVAR_DEFINE_AUTO( post_ssr, "1", 0, "enable screen space reflections" );
static CVAR_DEFINE_AUTO( post_ssr_strength, "0.75", 0, "SSR blend strength" );
static CVAR_DEFINE_AUTO( post_ssr_maxdist, "900", 0, "SSR ray length in world units" );
static CVAR_DEFINE_AUTO( post_ssr_steps, "26", 0, "SSR ray march steps (8-40)" );

static qboolean g_post_init = false;
static qboolean g_post_supported = false;

typedef struct
{
	GLhandleARB	prog;
	GLuint		vao;
	GLuint		vbo;
} post_prog_t;

static post_prog_t	g_prog_ssao;
static post_prog_t	g_prog_blur;
static post_prog_t	g_prog_bright;
static post_prog_t	g_prog_final;
static post_prog_t	g_prog_fxaa;
static post_prog_t	g_prog_copy;
static post_prog_t	g_prog_ssr;

// ES2 core has no vertex array objects (they are an OES extension that Xash only
// maps when the context advertises it). Using pglBindVertexArray there is a call
// through a NULL pointer -> instant crash on the first post pass, so fall back to
// a plain VBO + attrib pointer setup.
static qboolean g_post_vao = false;
static GLuint   g_post_vbo = 0;

// dumps every gate the chain has to pass; called once at first frame and again
// whenever customshader is toggled, so the console always tells us where it died
static void Post_DumpState( const char *why )
{
	GLenum err = pglGetError( );

	gEngfuncs.Con_Printf( "=== post state (%s) ===\n", why );
	gEngfuncs.Con_Printf( "gl        : %d.%d  ext_fbo=%d  es3=%d\n",
		glConfig.version_major, glConfig.version_minor,
		GL_Support( GL_FRAMEBUFFER_OBJECT_EXT ), glConfig.version_major >= 3 );
	gEngfuncs.Con_Printf( "targets   : active=%d scene=%dx%d msaa=%d screen=%dx%d failed=%d drawn=%d\n",
		tr.targets.screen.fbo != 0, tr.targets.scene.width, tr.targets.scene.height,
		tr.targets.msaa.samples, tr.targets.screen.width, tr.targets.screen.height,
		tr.targets.failed, glState.sceneTargetDrawn );
	gEngfuncs.Con_Printf( "chain     : customshader=%.0f init=%d supported=%d\n",
		gEngfuncs.pfnGetCvarFloat( "customshader" ), g_post_init, g_post_supported );
	gEngfuncs.Con_Printf( "programs  : ssao=%d blur=%d bright=%d final=%d fxaa=%d copy=%d ssr=%d\n",
		g_prog_ssao.prog, g_prog_blur.prog, g_prog_bright.prog, g_prog_final.prog,
		g_prog_fxaa.prog, g_prog_copy.prog, g_prog_ssr.prog );
	gEngfuncs.Con_Printf( "cvars     : ssao=%.2f str=%.2f rad=%.3f bloom=%.2f str=%.2f fxaa=%.2f ssr=%.2f str=%.2f pn=%.2f\n",
		gEngfuncs.pfnGetCvarFloat( "post_ssao" ), gEngfuncs.pfnGetCvarFloat( "post_ssao_strength" ),
		gEngfuncs.pfnGetCvarFloat( "post_ssao_radius" ),
		gEngfuncs.pfnGetCvarFloat( "post_bloom" ), gEngfuncs.pfnGetCvarFloat( "post_bloom_strength" ),
		gEngfuncs.pfnGetCvarFloat( "post_fxaa" ),
		gEngfuncs.pfnGetCvarFloat( "post_ssr" ), gEngfuncs.pfnGetCvarFloat( "post_ssr_strength" ),
		gEngfuncs.pfnGetCvarFloat( "post_pseudonormal" ));
	gEngfuncs.Con_Printf( "glGetError: 0x%04x\n", (unsigned)err );
}

void GL_PostInitDiag( void )
{
	static qboolean done;
	static float lastCustom = -1.0f;
	float cur = gEngfuncs.pfnGetCvarFloat( "customshader" );

	if( !done )
	{
		done = true;
		lastCustom = cur;
		Post_DumpState( "first frame" );
	}
	else if( cur != lastCustom )
	{
		lastCustom = cur;
		Post_DumpState( "customshader changed" );
	}
}


static const char *g_post_vert =
	POST_GLSL_HEADER_VERT
	"attribute vec2 aPos;\n"
	"varying vec2 vUv;\n"
	"void main() { vUv = aPos * 0.5 + 0.5; gl_Position = vec4( aPos, 0.0, 1.0 ); }\n";

static const char *g_copy_frag =
	POST_GLSL_HEADER_FRAG
	"uniform sampler2D tex;\n"
	"varying vec2 vUv;\n"
	"void main() { gl_FragColor = texture2D( tex, vUv ); }\n";

static const char *g_fxaa_frag =
	POST_GLSL_HEADER_FRAG
	"uniform sampler2D tex; uniform vec2 invSize;\n"
	"varying vec2 vUv;\n"
	"#define FXAA_SPAN_MAX 8.0\n"
	"#define FXAA_REDUCE_MUL (1.0/8.0)\n"
	"void main() {\n"
	"  vec3 rgbNW = texture2D( tex, vUv + vec2( -1.0, -1.0 ) * invSize ).rgb;\n"
	"  vec3 rgbNE = texture2D( tex, vUv + vec2( 1.0, -1.0 ) * invSize ).rgb;\n"
	"  vec3 rgbSW = texture2D( tex, vUv + vec2( -1.0, 1.0 ) * invSize ).rgb;\n"
	"  vec3 rgbSE = texture2D( tex, vUv + vec2( 1.0, 1.0 ) * invSize ).rgb;\n"
	"  vec3 rgbM  = texture2D( tex, vUv ).rgb;\n"
	"  vec3 luma = vec3( 0.299, 0.587, 0.114 );\n"
	"  float lNW = dot( rgbNW, luma ); float lNE = dot( rgbNE, luma );\n"
	"  float lSW = dot( rgbSW, luma ); float lSE = dot( rgbSE, luma );\n"
	"  float lM  = dot( rgbM,  luma );\n"
	"  float lMin = min( lM, min( min( lNW, lNE ), min( lSW, lSE ) ) );\n"
	"  float lMax = max( lM, max( max( lNW, lNE ), max( lSW, lSE ) ) );\n"
	"  vec2 dir = vec2( -(( lNW + lNE ) - ( lSW + lSE )), (( lNW + lSW ) - ( lNE + lSE )) );\n"
	"  float dirReduce = max( ( lNW + lNE + lSW + lSE ) * ( 0.25 * FXAA_REDUCE_MUL ), 1.0/128.0 );\n"
	"  float rcpDirMin = 1.0 / ( min( abs( dir.x ), abs( dir.y ) ) + dirReduce );\n"
	"  dir = min( vec2( FXAA_SPAN_MAX, FXAA_SPAN_MAX ), max( vec2( -FXAA_SPAN_MAX, -FXAA_SPAN_MAX ), dir * rcpDirMin )) * invSize;\n"
	"  vec3 rgbA = 0.5 * ( texture2D( tex, vUv + dir * ( 1.0 / 3.0 - 0.5 ) ).rgb + texture2D( tex, vUv + dir * ( 2.0 / 3.0 - 0.5 ) ).rgb );\n"
	"  vec3 rgbB = rgbA * 0.5 + 0.25 * ( texture2D( tex, vUv + dir * -0.5 ).rgb + texture2D( tex, vUv + dir * 0.5 ).rgb );\n"
	"  float lB = dot( rgbB, luma );\n"
	"  if( ( lB < lMin ) || ( lB > lMax ) ) rgbB = rgbA;\n"
	"  gl_FragColor = vec4( rgbB, 1.0 );\n"
	"}\n";

static const char *g_bright_frag =
	POST_GLSL_HEADER_FRAG
	"uniform sampler2D tex; uniform float strength;\n"
	"varying vec2 vUv;\n"
	"void main() {\n"
	"  vec3 c = texture2D( tex, vUv ).rgb;\n"
	"  float l = dot( c, vec3( 0.299, 0.587, 0.114 ) );\n"
	"  float b = max( l - 0.6, 0.0 );\n"
	"  gl_FragColor = vec4( c * b * strength, 1.0 );\n"
	"}\n";

// ---------- screen space reflections ----------
static const char *g_ssr_frag =
	POST_GLSL_HEADER_FRAG
	"uniform sampler2D depth; uniform sampler2D color;\n"
	"uniform vec2 invSize;\n"
	"uniform vec3 camPos; uniform vec3 camFwd; uniform vec3 camRight; uniform vec3 camUp;\n"
	"uniform vec2 tanHalf; uniform float zNear; uniform float zFar;\n"
	"uniform float strength; uniform float maxDist; uniform float steps;\n"
	"varying vec2 vUv;\n"
	"float lin( vec2 uv ) {\n"
	"  float d = texture2D( depth, uv ).r;\n"
	"  float z = d * 2.0 - 1.0;\n"
	"  return ( 2.0 * zNear * zFar ) / ( zFar + zNear - z * ( zFar - zNear ) );\n"
	"}\n"
	"vec3 rayDir( vec2 uv ) {\n"
	"  vec2 n = uv * 2.0 - 1.0;\n"
	"  return normalize( camFwd + camRight * n.x * tanHalf.x + camUp * n.y * tanHalf.y );\n"
	"}\n"
	"vec3 posAt( vec2 uv, float ld ) {\n"
	"  vec3 r = rayDir( uv );\n"
	"  return camPos + r * ( ld / max( dot( r, camFwd ), 0.05 ) );\n"
	"}\n"
	"void main() {\n"
	"  vec4 base = texture2D( color, vUv );\n"
	"  float d0 = texture2D( depth, vUv ).r;\n"
	"  if( d0 > 0.99999 ) { gl_FragColor = base; return; }\n"
	"  float ld0 = lin( vUv );\n"
	"  if( ld0 > maxDist * 1.5 ) { gl_FragColor = base; return; }\n"
	"  vec3 P = posAt( vUv, ld0 );\n"
	"  vec3 Px = posAt( vUv + vec2( invSize.x, 0.0 ), lin( vUv + vec2( invSize.x, 0.0 ) ) );\n"
	"  vec3 Py = posAt( vUv + vec2( 0.0, invSize.y ), lin( vUv + vec2( 0.0, invSize.y ) ) );\n"
	"  vec3 N = normalize( cross( Px - P, Py - P ) );\n"
	"  vec3 V = normalize( P - camPos );\n"
	"  if( dot( N, V ) > 0.0 ) N = -N;\n"
	"  float ndv = clamp( dot( -V, N ), 0.0, 1.0 );\n"
	"  float fres = pow( 1.0 - ndv, 2.5 );\n"
	"  if( fres < 0.03 ) { gl_FragColor = base; return; }\n"
	"  vec3 R = reflect( V, N );\n"
	"  vec3 hitCol = vec3( 0.0 );\n"
	"  float hitMask = 0.0;\n"
	"  float t = 0.35 + ld0 * 0.01;\n"
	"  float stepSize = max( 1.0, maxDist / max( steps, 8.0 ) );\n"
	"  for( int i = 0; i < 40; i++ ) {\n"
	"    if( float( i ) >= steps || t > maxDist ) break;\n"
	"    vec3 Q = P + R * t;\n"
	"    vec3 rel = Q - camPos;\n"
	"    float cz = dot( rel, camFwd );\n"
	"    if( cz <= zNear ) break;\n"
	"    vec2 suv = vec2( 0.5 + dot( rel, camRight ) / ( cz * tanHalf.x ) * 0.5,\n"
	"                     0.5 + dot( rel, camUp ) / ( cz * tanHalf.y ) * 0.5 );\n"
	"    if( suv.x < 0.002 || suv.x > 0.998 || suv.y < 0.002 || suv.y > 0.998 ) break;\n"
	"    float sd = lin( suv );\n"
	"    float diff = cz - sd;\n"
	"    float thick = clamp( sd * 0.06, 2.5, 40.0 );\n"
	"    if( diff > 0.0 && diff < thick ) {\n"
	"      hitCol = texture2D( color, suv ).rgb;\n"
	"      float edge = smoothstep( 0.0, 0.12, min( min( suv.x, 1.0 - suv.x ), min( suv.y, 1.0 - suv.y ) ) );\n"
	"      hitMask = ( 1.0 - smoothstep( maxDist * 0.65, maxDist, t ) ) * edge;\n"
	"      break;\n"
	"    }\n"
	"    t += stepSize * ( 1.0 + float( i ) * 0.06 );\n"
	"  }\n"
	"  float a = clamp( fres * strength * hitMask * 1.6, 0.0, 0.85 );\n"
	"  gl_FragColor = vec4( mix( base.rgb, hitCol, a ), base.a );\n"
	"}\n";

static const char *g_blur_frag =
	POST_GLSL_HEADER_FRAG
	"uniform sampler2D tex; uniform vec2 dir; uniform vec2 invSize;\n"
	"varying vec2 vUv;\n"
	"void main() {\n"
	"  vec3 sum = vec3( 0.0 );\n"
	"  sum += texture2D( tex, vUv - dir * 3.0 * invSize ).rgb * 0.16;\n"
	"  sum += texture2D( tex, vUv - dir * 2.0 * invSize ).rgb * 0.22;\n"
	"  sum += texture2D( tex, vUv - dir * 1.0 * invSize ).rgb * 0.25;\n"
	"  sum += texture2D( tex, vUv ).rgb * 0.28;\n"
	"  sum += texture2D( tex, vUv + dir * 1.0 * invSize ).rgb * 0.25;\n"
	"  sum += texture2D( tex, vUv + dir * 2.0 * invSize ).rgb * 0.22;\n"
	"  sum += texture2D( tex, vUv + dir * 3.0 * invSize ).rgb * 0.16;\n"
	"  gl_FragColor = vec4( sum * 0.3175, 1.0 );\n"
	"}\n";

static const char *g_final_frag =
	POST_GLSL_HEADER_FRAG
	"uniform sampler2D base; uniform sampler2D glow; uniform float strength;\n"
	"varying vec2 vUv;\n"
	"void main() {\n"
	"  vec3 c = texture2D( base, vUv ).rgb + texture2D( glow, vUv ).rgb * strength;\n"
	"  gl_FragColor = vec4( c, 1.0 );\n"
	"}\n";

static const char *g_ssao_frag =
	POST_GLSL_HEADER_FRAG
	"uniform sampler2D depth; uniform sampler2D color;\n"
	"uniform vec2 invSize; uniform float strength; uniform float radius;\n"
	"uniform vec2 tanHalf; uniform float zNear; uniform float zFar;\n"
	"varying vec2 vUv;\n"
	"float linDepth( vec2 uv ) {\n"
	"  float d = texture2D( depth, uv ).r;\n"
	"  float z = d * 2.0 - 1.0;\n"
	"  return ( 2.0 * zNear * zFar ) / ( zFar + zNear - z * ( zFar - zNear ) );\n"
	"}\n"
	"vec3 viewPos( vec2 uv ) {\n"
	"  float ld = linDepth( uv );\n"
	"  vec2 n = uv * 2.0 - 1.0;\n"
	"  return vec3( n.x * tanHalf.x * ld, n.y * tanHalf.y * ld, -ld );\n"
	"}\n"
	"void main() {\n"
	"  vec3 c = texture2D( color, vUv ).rgb;\n"
	"  float d0 = texture2D( depth, vUv ).r;\n"
	"  if( d0 > 0.99999 ) { gl_FragColor = vec4( c, 1.0 ); return; }\n"
	"  vec3 P  = viewPos( vUv );\n"
	"  vec3 Px = viewPos( vUv + vec2( invSize.x, 0.0 ) );\n"
	"  vec3 Py = viewPos( vUv + vec2( 0.0, invSize.y ) );\n"
	"  vec3 N  = normalize( cross( Px - P, Py - P ) );\n"
	"  float rad = max( radius * 60.0, 0.5 );\n"
	"  float occ = 0.0;\n"
	"  for( int i = 0; i < 12; i++ ) {\n"
	"    float fi = float( i );\n"
	"    float ang = 2.399963 * fi;\n"
	"    float rr = 0.25 + 0.75 * sqrt( ( fi + 0.5 ) / 12.0 );\n"
	"    vec2 tap = vUv + vec2( cos( ang ), sin( ang ) ) * ( radius * rr );\n"
	"    vec3 Q = viewPos( tap );\n"
	"    vec3 v = Q - P;\n"
	"    float dist = length( v );\n"
	"    float range = 1.0 - smoothstep( 0.0, rad, dist );\n"
	"    float ndv = max( 0.0, dot( N, v / max( dist, 0.001 ) ) - 0.15 );\n"
	"    occ += range * ndv;\n"
	"  }\n"
	"  occ = clamp( occ * ( 1.0 / 12.0 ) * strength * 2.5, 0.0, 1.0 );\n"
	"  gl_FragColor = vec4( c * ( 1.0 - occ ), 1.0 );\n"
	"}\n";

static GLhandleARB Post_CompileShader( GLenum type, const char *src )
{
	GLint status;
	GLhandleARB id = pglCreateShaderObjectARB( type );
	GLint len = Q_strlen( src );

	pglShaderSourceARB( id, 1, (const char **)&src, &len );
	pglCompileShaderARB( id );
	pglGetObjectParameterivARB( id, GL_OBJECT_COMPILE_STATUS_ARB, &status );

	if( status == GL_FALSE )
	{
		GLint infolen = 0;
		char *log = NULL;
		pglGetObjectParameterivARB( id, GL_OBJECT_INFO_LOG_LENGTH_ARB, &infolen );
		if( infolen > 0 && ( log = (char *)malloc( infolen + 1 )))
		{
			pglGetInfoLogARB( id, infolen, NULL, log );
			gEngfuncs.Con_Reportf( S_ERROR "gl_post: shader compile failed:\n%s\n", log );
			free( log );
		}
		pglDeleteObjectARB( id );
		return 0;
	}

	return id;
}

static qboolean Post_LinkProgram( GLhandleARB prog )
{
	GLint status;
	GLint infolen = 0;
	char *log = NULL;

	pglLinkProgramARB( prog );
	pglGetObjectParameterivARB( prog, GL_OBJECT_LINK_STATUS_ARB, &status );

	if( status == GL_FALSE )
	{
		pglGetObjectParameterivARB( prog, GL_OBJECT_INFO_LOG_LENGTH_ARB, &infolen );
		if( infolen > 0 && ( log = (char *)malloc( infolen + 1 )))
		{
			pglGetInfoLogARB( prog, infolen, NULL, log );
			gEngfuncs.Con_Reportf( S_ERROR "gl_post: program link failed:\n%s\n", log );
			free( log );
		}
		return false;
	}

	return true;
}

static post_prog_t Post_Create( const char *frag )
{
	post_prog_t pp;
	GLhandleARB vs, fs;
	const float tri[6] = { -1.0f, -1.0f,  3.0f, -1.0f,  -1.0f, 3.0f };

	memset( &pp, 0, sizeof( pp ));

	if( !( vs = Post_CompileShader( GL_VERTEX_SHADER_ARB, g_post_vert )))
		return pp;
	if( !( fs = Post_CompileShader( GL_FRAGMENT_SHADER_ARB, frag )))
	{
		pglDeleteObjectARB( vs );
		return pp;
	}

	pp.prog = pglCreateProgramObjectARB( );
	pglAttachObjectARB( pp.prog, vs );
	pglAttachObjectARB( pp.prog, fs );

	// bind aPos to location 0 BEFORE linking (GetAttribLocation is invalid pre-link)
	pglBindAttribLocationARB( pp.prog, 0, "aPos" );

	if( !Post_LinkProgram( pp.prog ))
	{
		pglDeleteObjectARB( pp.prog );
		pp.prog = 0;
	}
	else
	{
		// fullscreen triangle (positions only), aPos is bound to location 0 pre-link
		if( !g_post_vbo )
		{
			pglGenBuffersARB( 1, &g_post_vbo );
			pglBindBufferARB( GL_ARRAY_BUFFER_ARB, g_post_vbo );
			pglBufferDataARB( GL_ARRAY_BUFFER_ARB, sizeof( tri ), tri, GL_STATIC_DRAW_ARB );
			pglBindBufferARB( GL_ARRAY_BUFFER_ARB, 0 );
		}

		if( g_post_vao )
		{
			pglGenVertexArrays( 1, &pp.vao );
			pglBindVertexArray( pp.vao );
			pglBindBufferARB( GL_ARRAY_BUFFER_ARB, g_post_vbo );
			pglVertexAttribPointerARB( 0, 2, GL_FLOAT, GL_FALSE, 0, 0 );
			pglEnableVertexAttribArrayARB( 0 );
			pglBindVertexArray( 0 );
			pglBindBufferARB( GL_ARRAY_BUFFER_ARB, 0 );
		}
	}

	return pp;
}

// bind a sampler2D uniform to a texture on the given unit
static void Post_SetTex( const post_prog_t *pp, const char *name, GLuint tex, GLint unit )
{
	GLint loc = pglGetUniformLocationARB( pp->prog, name );
	if( loc < 0 ) return;
	pglActiveTexture( GL_TEXTURE0_ARB + unit );
	pglBindTexture( GL_TEXTURE_2D, tex );
	pglUniform1iARB( loc, unit );
}

// force a clean GL state so the fullscreen triangle is actually rasterized
// (the engine may leave culling / depth / blending enabled)
static void Post_SetRenderState( void )
{
	pglDisable( GL_DEPTH_TEST );
	pglDisable( GL_BLEND );
	pglDisable( GL_SCISSOR_TEST );
	pglDisable( GL_STENCIL_TEST );
	pglDisable( GL_CULL_FACE );
	pglColorMask( GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE );
	pglDepthMask( GL_FALSE );
}

static void Post_BindTri( const post_prog_t *pp )
{
	if( g_post_vao )
	{
		pglBindVertexArray( pp->vao );
		return;
	}
	pglBindBufferARB( GL_ARRAY_BUFFER_ARB, g_post_vbo );
	pglVertexAttribPointerARB( 0, 2, GL_FLOAT, GL_FALSE, 0, 0 );
	pglEnableVertexAttribArrayARB( 0 );
}

static void Post_ReleaseTri( void )
{
	if( g_post_vao )
	{
		pglBindVertexArray( 0 );
		return;
	}
	pglDisableVertexAttribArrayARB( 0 );
	pglBindBufferARB( GL_ARRAY_BUFFER_ARB, 0 );
}

static void Post_Draw( const post_prog_t *pp, GLuint dstFbo, int w, int h )
{
	pglBindFramebuffer( GL_FRAMEBUFFER, dstFbo );
	pglViewport( 0, 0, w, h );
	Post_SetRenderState();
	pglUseProgramObjectARB( pp->prog );
	Post_BindTri( pp );
	pglDrawArrays( GL_TRIANGLES, 0, 3 );
	Post_ReleaseTri();
	pglUseProgramObjectARB( 0 );
}

void GL_InitPostProcessing( void )
{
	if( g_post_init )
		return;
	g_post_init = true;

	// the post_* cvars are created engine-side in V_InitPostSettings() so they always
	// exist; registering the ref's local copies here would fight that (and silently
	// reset panel changes), so all reads go through pfnGetCvarFloat() by name.

	g_post_vao = GL_Support( GL_ARB_VERTEX_ARRAY_OBJECT_EXT );

	g_prog_ssao   = Post_Create( g_ssao_frag );
	g_prog_blur   = Post_Create( g_blur_frag );
	g_prog_bright = Post_Create( g_bright_frag );
	g_prog_final  = Post_Create( g_final_frag );
	g_prog_fxaa   = Post_Create( g_fxaa_frag );
	g_prog_copy   = Post_Create( g_copy_frag );
	g_prog_ssr    = Post_Create( g_ssr_frag );

	if( !g_prog_ssao.prog || !g_prog_blur.prog || !g_prog_bright.prog || !g_prog_final.prog
		|| !g_prog_fxaa.prog || !g_prog_copy.prog || !g_prog_ssr.prog )
	{
		gEngfuncs.Con_Reportf( S_WARN "gl_post: post-processing shaders failed, disabled (ssao %d blur %d bright %d final %d fxaa %d copy %d ssr %d)\n",
			g_prog_ssao.prog, g_prog_blur.prog, g_prog_bright.prog, g_prog_final.prog,
			g_prog_fxaa.prog, g_prog_copy.prog, g_prog_ssr.prog );
		g_post_supported = false;
	}
	else
	{
		g_post_supported = true;
		gEngfuncs.Con_Reportf( "gl_post: ready (GL %d.%d, ssao %d bloom %d fxaa %d ssr %d)\n",
			glConfig.version_major, glConfig.version_minor,
			g_prog_ssao.prog != 0, g_prog_bright.prog != 0, g_prog_fxaa.prog != 0, g_prog_ssr.prog != 0 );
	}
}

// samplable depth copy for SSAO: the scene depth is a renderbuffer (with stencil),
// so we blit it into a depth texture here.
static GLuint g_depthCopyTex = 0;
static GLuint g_depthCopyFbo = 0;
static int g_depthCopyW = 0, g_depthCopyH = 0;

static qboolean Post_UpdateDepthCopy_( int w, int h );

static qboolean Post_UpdateDepthCopy( int w, int h )
{
	// depth copy is done with a framebuffer blit; without the extension the
	// pointer would be NULL, so just declare the depth-dependent passes unavailable
	if( !GL_Support( GL_FRAMEBUFFER_BLIT_EXT ))
		return false;

	return Post_UpdateDepthCopy_( w, h );
}

static qboolean Post_UpdateDepthCopy_( int w, int h )
{
	if( g_depthCopyW == w && g_depthCopyH == h && g_depthCopyTex )
		return true;

	if( g_depthCopyTex )
	{
		pglDeleteTextures( 1, &g_depthCopyTex );
		pglDeleteFramebuffers( 1, &g_depthCopyFbo );
		g_depthCopyTex = g_depthCopyFbo = 0;
	}

	pglGenTextures( 1, &g_depthCopyTex );
	pglBindTexture( GL_TEXTURE_2D, g_depthCopyTex );
	pglTexImage2D( GL_TEXTURE_2D, 0, GL_DEPTH_COMPONENT24, w, h, 0, GL_DEPTH_COMPONENT, GL_UNSIGNED_INT, NULL );
	pglTexParameteri( GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST );
	pglTexParameteri( GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST );
	pglTexParameteri( GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE );
	pglTexParameteri( GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE );
	pglBindTexture( GL_TEXTURE_2D, 0 );

	pglGenFramebuffers( 1, &g_depthCopyFbo );
	pglBindFramebuffer( GL_FRAMEBUFFER, g_depthCopyFbo );
	pglFramebufferTexture2D( GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_TEXTURE_2D, g_depthCopyTex, 0 );
	pglBindFramebuffer( GL_FRAMEBUFFER, 0 );

	g_depthCopyW = w;
	g_depthCopyH = h;
	return true;
}

static void Post_BlitDepth( int w, int h )
{
	const gl_rendertarget_t *src = tr.targets.msaa.fbo ? &tr.targets.msaa : &tr.targets.scene;

	pglBindFramebuffer( GL_READ_FRAMEBUFFER, src->fbo );
	pglBindFramebuffer( GL_DRAW_FRAMEBUFFER, g_depthCopyFbo );
	pglBlitFramebuffer( 0, 0, w, h, 0, 0, w, h, GL_DEPTH_BUFFER_BIT, GL_NEAREST );
	pglBindFramebuffer( GL_READ_FRAMEBUFFER, 0 );
	pglBindFramebuffer( GL_DRAW_FRAMEBUFFER, 0 );
}

static void GL_RunPostEffects( void )
{
	const gl_rendertarget_t *scene = &tr.targets.scene;
	static gl_rendertarget_t postA, postB, postC, postD;
	static qboolean tempReady = false;
	int sw = scene->width, sh = scene->height;
	qboolean wantSSAO = gEngfuncs.pfnGetCvarFloat( "post_ssao" ) != 0.0f;
	qboolean wantBloom = gEngfuncs.pfnGetCvarFloat( "post_bloom" ) != 0.0f;
	qboolean wantFXAA = gEngfuncs.pfnGetCvarFloat( "post_fxaa" ) != 0.0f;
	GLuint srcTex = scene->texnum;

	if( !g_post_supported )
		return;

	GL_PostLog( 13, "passes: ssao=%d bloom=%d fxaa=%d ssr=%d depthTex=%d",
		wantSSAO, wantBloom, wantFXAA, gEngfuncs.pfnGetCvarFloat( "post_ssr" ) != 0.0f,
		gEngfuncs.pfnGetCvarFloat( "post_pseudonormal" ) != 0.0f );

	// produce a samplable depth texture for SSAO / SSR
	{
		qboolean needDepth = wantSSAO || ( gEngfuncs.pfnGetCvarFloat( "post_ssr" ) != 0.0f );
		if( needDepth && Post_UpdateDepthCopy( sw, sh ))
			Post_BlitDepth( sw, sh );
		else
			wantSSAO = false;
	}

	// (re)create intermediate targets if size changed
	if( !tempReady || postA.width != sw || postA.height != sh )
	{
		if( tempReady )
		{
			GL_FreeRenderTarget( &postA );
			GL_FreeRenderTarget( &postB );
			GL_FreeRenderTarget( &postC );
			GL_FreeRenderTarget( &postD );
		}
		if( !GL_CreateRenderTarget( &postA, "*post_a", sw, sh, 0, RT_COLOR_TEXTURE ) ||
			!GL_CreateRenderTarget( &postB, "*post_b", sw, sh, 0, RT_COLOR_TEXTURE ) ||
			!GL_CreateRenderTarget( &postC, "*post_c", sw, sh, 0, RT_COLOR_TEXTURE ) ||
			!GL_CreateRenderTarget( &postD, "*post_d", sw, sh, 0, RT_COLOR_TEXTURE ))
		{
			tempReady = false;
			return;
		}
		tempReady = true;
	}

	// pass 1: pseudo-normal + SSAO (scene depth + color -> postA)
	if( wantSSAO )
	{
		GLint loc;
		pglUseProgramObjectARB( g_prog_ssao.prog );
	{
		GLint l;
		float znear = gEngfuncs.pfnGetCvarFloat( "r_znear" );
		if( znear <= 0.0f ) znear = 4.0f;
		l = pglGetUniformLocationARB( g_prog_ssao.prog, "tanHalf" );
		if( l >= 0 ) pglUniform2fARB( l, tan( DEG2RAD( RI.rvp.fov_x ) * 0.5f ), tan( DEG2RAD( RI.rvp.fov_y ) * 0.5f ));
		l = pglGetUniformLocationARB( g_prog_ssao.prog, "zNear" );
		if( l >= 0 ) pglUniform1fARB( l, znear );
		l = pglGetUniformLocationARB( g_prog_ssao.prog, "zFar" );
		if( l >= 0 ) pglUniform1fARB( l, RI.farClip > 0.0f ? RI.farClip : 4096.0f );
	}
		loc = pglGetUniformLocationARB( g_prog_ssao.prog, "invSize" );
		if( loc >= 0 ) pglUniform2fARB( loc, 1.0f / sw, 1.0f / sh );
		loc = pglGetUniformLocationARB( g_prog_ssao.prog, "strength" );
		if( loc >= 0 ) pglUniform1fARB( loc, gEngfuncs.pfnGetCvarFloat( "post_ssao_strength" ) );
		loc = pglGetUniformLocationARB( g_prog_ssao.prog, "radius" );
		if( loc >= 0 ) pglUniform1fARB( loc, gEngfuncs.pfnGetCvarFloat( "post_ssao_radius" ) );
		Post_SetTex( &g_prog_ssao, "depth", g_depthCopyTex, 0 );
		Post_SetTex( &g_prog_ssao, "color", scene->texnum, 1 );
		Post_BindTri( &g_prog_ssao );
		Post_SetRenderState();
		pglBindFramebuffer( GL_FRAMEBUFFER, postA.fbo );
		pglViewport( 0, 0, sw, sh );
		pglDrawArrays( GL_TRIANGLES, 0, 3 );
		Post_ReleaseTri();
		pglUseProgramObjectARB( 0 );
		srcTex = postA.texnum;
	}

	// pass 1.5: screen space reflections (scene color + depth -> postD)
	if( gEngfuncs.pfnGetCvarFloat( "post_ssr" ) != 0.0f )
	{
		GLint loc;
		vec3_t fwd, right, up;
		float znear = gEngfuncs.pfnGetCvarFloat( "r_znear" );

		AngleVectors( RI.rvp.viewangles, fwd, right, up );
		VectorScale( right, -1.0f, right );
		if( znear <= 0.0f ) znear = 4.0f;

		pglUseProgramObjectARB( g_prog_ssr.prog );
		loc = pglGetUniformLocationARB( g_prog_ssr.prog, "invSize" );
		if( loc >= 0 ) pglUniform2fARB( loc, 1.0f / sw, 1.0f / sh );
		loc = pglGetUniformLocationARB( g_prog_ssr.prog, "camPos" );
		if( loc >= 0 ) pglUniform3fARB( loc, RI.rvp.vieworigin[0], RI.rvp.vieworigin[1], RI.rvp.vieworigin[2] );
		loc = pglGetUniformLocationARB( g_prog_ssr.prog, "camFwd" );
		if( loc >= 0 ) pglUniform3fARB( loc, fwd[0], fwd[1], fwd[2] );
		loc = pglGetUniformLocationARB( g_prog_ssr.prog, "camRight" );
		if( loc >= 0 ) pglUniform3fARB( loc, right[0], right[1], right[2] );
		loc = pglGetUniformLocationARB( g_prog_ssr.prog, "camUp" );
		if( loc >= 0 ) pglUniform3fARB( loc, up[0], up[1], up[2] );
		loc = pglGetUniformLocationARB( g_prog_ssr.prog, "tanHalf" );
		if( loc >= 0 ) pglUniform2fARB( loc,
			tan( DEG2RAD( RI.rvp.fov_x ) * 0.5f ),
			tan( DEG2RAD( RI.rvp.fov_y ) * 0.5f ));
		loc = pglGetUniformLocationARB( g_prog_ssr.prog, "zNear" );
		if( loc >= 0 ) pglUniform1fARB( loc, znear );
		loc = pglGetUniformLocationARB( g_prog_ssr.prog, "zFar" );
		if( loc >= 0 ) pglUniform1fARB( loc, RI.farClip > 0.0f ? RI.farClip : 4096.0f );
		loc = pglGetUniformLocationARB( g_prog_ssr.prog, "strength" );
		if( loc >= 0 ) pglUniform1fARB( loc, gEngfuncs.pfnGetCvarFloat( "post_ssr_strength" ));
		loc = pglGetUniformLocationARB( g_prog_ssr.prog, "maxDist" );
		if( loc >= 0 ) pglUniform1fARB( loc, gEngfuncs.pfnGetCvarFloat( "post_ssr_maxdist" ));
		loc = pglGetUniformLocationARB( g_prog_ssr.prog, "steps" );
		if( loc >= 0 ) pglUniform1fARB( loc, gEngfuncs.pfnGetCvarFloat( "post_ssr_steps" ));
		Post_SetTex( &g_prog_ssr, "depth", g_depthCopyTex, 0 );
		Post_SetTex( &g_prog_ssr, "color", srcTex, 1 );
		Post_BindTri( &g_prog_ssr );
		Post_SetRenderState();
		pglBindFramebuffer( GL_FRAMEBUFFER, postD.fbo );
		pglViewport( 0, 0, sw, sh );
		pglDrawArrays( GL_TRIANGLES, 0, 3 );
		Post_ReleaseTri();
		pglUseProgramObjectARB( 0 );
		srcTex = postD.texnum;
	}

	// pass 2: bloom (bright -> blur X -> blur Y -> composite back onto src)
	if( wantBloom )
	{
		GLint loc;
		// bright pass: src -> postB
		pglUseProgramObjectARB( g_prog_bright.prog );
		loc = pglGetUniformLocationARB( g_prog_bright.prog, "strength" );
		if( loc >= 0 ) pglUniform1fARB( loc, gEngfuncs.pfnGetCvarFloat( "post_bloom_strength" ) );
		Post_SetTex( &g_prog_bright, "tex", srcTex, 0 );
		Post_BindTri( &g_prog_bright );
		Post_SetRenderState();
		pglBindFramebuffer( GL_FRAMEBUFFER, postB.fbo );
		pglViewport( 0, 0, sw, sh );
		pglDrawArrays( GL_TRIANGLES, 0, 3 );
		Post_ReleaseTri();
		pglUseProgramObjectARB( 0 );

		// preserve the un-bloomed base into postC (composite can't read postA while writing it)
		Post_SetTex( &g_prog_copy, "tex", srcTex, 0 );
		Post_Draw( &g_prog_copy, postC.fbo, sw, sh );

		// blur X: postB -> postA
		pglUseProgramObjectARB( g_prog_blur.prog );
		loc = pglGetUniformLocationARB( g_prog_blur.prog, "dir" );
		if( loc >= 0 ) pglUniform2fARB( loc, 1.0f, 0.0f );
		loc = pglGetUniformLocationARB( g_prog_blur.prog, "invSize" );
		if( loc >= 0 ) pglUniform2fARB( loc, 1.0f / sw, 1.0f / sh );
		Post_SetTex( &g_prog_blur, "tex", postB.texnum, 0 );
		Post_BindTri( &g_prog_blur );
		Post_SetRenderState();
		pglBindFramebuffer( GL_FRAMEBUFFER, postA.fbo );
		pglViewport( 0, 0, sw, sh );
		pglDrawArrays( GL_TRIANGLES, 0, 3 );
		Post_ReleaseTri();

		// blur Y: postA -> postB
		loc = pglGetUniformLocationARB( g_prog_blur.prog, "dir" );
		if( loc >= 0 ) pglUniform2fARB( loc, 0.0f, 1.0f );
		Post_SetTex( &g_prog_blur, "tex", postA.texnum, 0 );
		Post_BindTri( &g_prog_blur );
		Post_SetRenderState();
		pglBindFramebuffer( GL_FRAMEBUFFER, postB.fbo );
		pglViewport( 0, 0, sw, sh );
		pglDrawArrays( GL_TRIANGLES, 0, 3 );
		Post_ReleaseTri();
		pglUseProgramObjectARB( 0 );

		// composite: base(src) + glow(postB) -> postA
		pglUseProgramObjectARB( g_prog_final.prog );
		loc = pglGetUniformLocationARB( g_prog_final.prog, "strength" );
		if( loc >= 0 ) pglUniform1fARB( loc, gEngfuncs.pfnGetCvarFloat( "post_bloom_strength" ) );
		Post_SetTex( &g_prog_final, "base", postC.texnum, 0 );
		Post_SetTex( &g_prog_final, "glow", postB.texnum, 1 );
		Post_BindTri( &g_prog_final );
		Post_SetRenderState();
		pglBindFramebuffer( GL_FRAMEBUFFER, postA.fbo );
		pglViewport( 0, 0, sw, sh );
		pglDrawArrays( GL_TRIANGLES, 0, 3 );
		Post_ReleaseTri();
		pglUseProgramObjectARB( 0 );
		srcTex = postA.texnum;
	}

	// pass 3: final present (FXAA if enabled, else plain copy) into screen target
	if( wantFXAA )
	{
		GLint loc = pglGetUniformLocationARB( g_prog_fxaa.prog, "invSize" );
		pglUseProgramObjectARB( g_prog_fxaa.prog );
		if( loc >= 0 ) pglUniform2fARB( loc, 1.0f / sw, 1.0f / sh );
		Post_SetTex( &g_prog_fxaa, "tex", srcTex, 0 );
		Post_Draw( &g_prog_fxaa, tr.targets.screen.fbo, tr.targets.screen.width, tr.targets.screen.height );
	}
	else
	{
		Post_SetTex( &g_prog_copy, "tex", srcTex, 0 );
		Post_Draw( &g_prog_copy, tr.targets.screen.fbo, tr.targets.screen.width, tr.targets.screen.height );
	}

	glState.sceneTargetDrawn = false;
}

// entry called from GL_BindScreenTarget; returns true when the post chain ran
qboolean GL_RunPostIfEnabled( void )
{
	if( gEngfuncs.pfnGetCvarFloat( "customshader" ) == 0.0f )
	{
		static qboolean warned;
		if( !warned ) { warned = true; gEngfuncs.Con_Printf( S_WARN "gl_post: customshader is 0, post chain off\n" ); }
		return false;
	}

	GL_PostLog( 10, "GL_RunPostIfEnabled reached (customshader on)" );

	if( !g_post_init )
		GL_InitPostProcessing( );

	if( !g_post_supported )
	{
		GL_PostLog( 11, "chain skipped: g_post_supported is false" );
		return false;
	}

	GL_PostLog( 12, "running post chain on %dx%d scene target", tr.targets.scene.width, tr.targets.scene.height );
	GL_RunPostEffects( );
	return true;
}

#else // !XASH_GLES || XASH_GLES3COMPAT
// renderer has no programmable pipeline (gles1/gles2): post-processing no-op
qboolean GL_RunPostIfEnabled( void ) { return false; }
void GL_PostInitDiag( void ) {}
#endif
