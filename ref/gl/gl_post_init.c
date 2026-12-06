/*
gl_post_init.c - link-time stub for renderers without post-processing.

gl_post.c (only built for ref_gles3compat) provides the real
GL_InitPostProcessing(). ref_gles1 has no gl_post.c, so it needs *some*
definition to link. Guarding on XASH_GLES3COMPAT avoids two competing
definitions in the gles3compat build (weak/strong contention let the no-op win,
which silently disabled post_* registration).
*/
#if !defined( XASH_GLES3COMPAT )
void GL_InitPostProcessing( void )
{
	/* no post-processing in this renderer */
}
#endif
