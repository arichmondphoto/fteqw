#ifdef FRAGMENT_SHADER
	//vid_hdr_color_glow: makes the glowing parts of textures brighter.
	//bloom has its own strength, so it has to work from how bright things were without this. the scene's alpha says how much was added (1 is nothing, 1.5 is 0.5).
	//the alpha's already in use when drawing something see-through, so that gets drawn without any glow, and then has only its glow added on top.
	layout(constant_id=1) const int glowmode = 0;
	#define GLOWMODE_NORMAL	0	//nothing needs to know about it.
	#define GLOWMODE_MARK	1	//solid, and the alpha has to say how much was added.
	#define GLOWMODE_NONE	2	//see-through: without the glow
	#define GLOWMODE_ONLY	3	//see-through: just the glow (and how much of it). gets added to what's there.

	float brightest(vec3 c)
	{
		return max(c.r, max(c.g, c.b));
	}
	//how much light to add to a glowing colour. brighter parts gain more, so faint ones stay faint.
	vec3 hdrglow(vec3 c)
	{
		if (glowmode == GLOWMODE_NONE)
			return vec3(0.0);
		return c * (e_hdrglow * sqrt(max(brightest(c), 0.0)));
	}
	//for the final colour. 'extra' is how much of it came from hdrglow.
	void markglow(inout vec4 col, vec3 extra)
	{
		if (glowmode == GLOWMODE_MARK)
			col.a = 1.0 + max(brightest(col.rgb) - brightest(col.rgb - extra), 0.0);
		else if (glowmode == GLOWMODE_ONLY)
		{
			extra *= col.a;
			col = vec4(extra, brightest(extra));
		}
	}
#endif
