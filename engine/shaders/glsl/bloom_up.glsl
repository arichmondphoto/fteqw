!!samps 2
//adds the next size down of the bloom (blurred as it's enlarged) to this one. doing this for every size makes a glow that's strong in the middle and fades out smoothly.
//(e_glowmod.st is the size of one of the smaller one's pixels, .z how much of the result is this size)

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
	vec2 p = e_glowmod.st;
	vec3 wide = texture2D(s_t0, tc).rgb * 4.0;
	wide += (texture2D(s_t0, tc + vec2(p.x, 0.0)).rgb + texture2D(s_t0, tc - vec2(p.x, 0.0)).rgb + texture2D(s_t0, tc + vec2(0.0, p.y)).rgb + texture2D(s_t0, tc - vec2(0.0, p.y)).rgb) * 2.0;
	wide += texture2D(s_t0, tc + p).rgb + texture2D(s_t0, tc - p).rgb + texture2D(s_t0, tc + vec2(p.x, -p.y)).rgb + texture2D(s_t0, tc + vec2(-p.x, p.y)).rgb;
	gl_FragColor = vec4(mix(wide * 0.0625, texture2D(s_t1, tc).rgb, e_glowmod.z), 1.0);
}
#endif
