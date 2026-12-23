!!samps 1
//halves the size of the bloom, smoothly.
//(e_glowmod.st is the size of one of the source's pixels)

varying vec2 tc;

#ifdef VERTEX_SHADER
attribute vec2 v_texcoord;
void main ()
{
	tc = v_texcoord;
	gl_Position = ftetransform();
}
#endif
#ifdef FRAGMENT_SHADER
uniform vec3 e_glowmod;
void main ()
{
	//13 reads in five overlapping 2*2 boxes. spreading them out like this stops small bright things from shimmering as they move.
	vec2 p = e_glowmod.st;
	vec3 a = texture2D(s_t0, tc + p*vec2(-2.0,-2.0)).rgb;
	vec3 b = texture2D(s_t0, tc + p*vec2( 0.0,-2.0)).rgb;
	vec3 c = texture2D(s_t0, tc + p*vec2( 2.0,-2.0)).rgb;
	vec3 d = texture2D(s_t0, tc + p*vec2(-2.0, 0.0)).rgb;
	vec3 e = texture2D(s_t0, tc).rgb;
	vec3 f = texture2D(s_t0, tc + p*vec2( 2.0, 0.0)).rgb;
	vec3 g = texture2D(s_t0, tc + p*vec2(-2.0, 2.0)).rgb;
	vec3 h = texture2D(s_t0, tc + p*vec2( 0.0, 2.0)).rgb;
	vec3 i = texture2D(s_t0, tc + p*vec2( 2.0, 2.0)).rgb;
	vec3 j = texture2D(s_t0, tc + p*vec2(-1.0,-1.0)).rgb;
	vec3 k = texture2D(s_t0, tc + p*vec2( 1.0,-1.0)).rgb;
	vec3 l = texture2D(s_t0, tc + p*vec2(-1.0, 1.0)).rgb;
	vec3 m = texture2D(s_t0, tc + p*vec2( 1.0, 1.0)).rgb;
	gl_FragColor = vec4(e*0.125 + (a+c+g+i)*0.03125 + (b+d+f+h)*0.0625 + (j+k+l+m)*0.125, 1.0);
}
#endif
