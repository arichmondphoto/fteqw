#ifdef FRAGMENT_SHADER
	//vid_hdr_color_glow: makes the glowing parts of textures brighter.
	//bloom has its own strength, so it has to work from how bright things were without this. the scene's alpha says how much was added (1 is nothing, 1.5 is 0.5).
	layout(constant_id=1) const bool glowmask = false;	//the engine sets this while the scene's alpha is free for that, for anything that isn't blended.

	float brightest(vec3 c)
	{
		return max(c.r, max(c.g, c.b));
	}
	//how much light to add to a glowing colour. brighter parts gain more, so faint ones stay faint.
	vec3 hdrglow(vec3 c)
	{
		return c * (e_hdrglow * sqrt(max(brightest(c), 0.0)));
	}
	//'extra' is how much of the final colour came from hdrglow.
	void markglow(inout vec4 col, vec3 extra)
	{
		if (glowmask)
			col.a = 1.0 + max(brightest(col.rgb) - brightest(col.rgb - extra), 0.0);
	}
#endif
