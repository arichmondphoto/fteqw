#ifdef FRAGMENT_SHADER
	#define w_fogcolour		w_fogcolours.rgb
	#define w_fogalpha		w_fogcolours.a

	//view depth, from the near plane. (not from gl_FragCoord.z: reflections have a near plane that's tilted to match the water's surface, which changes what it means.)
	float fogdepth(void)
	{
		return max(1.0 / gl_FragCoord.w - 4.0, 0.0);
	}

	//the standard fog factor (1 = no fog, 0 = fully fogged) at view depth z.
	float fogfactor(in float z)
	{
		float fac;
		if (cvar_r_fog_linear) {
			fac = (w_fogdensity - z) / (w_fogdensity - w_fogdepthbias);
		} else {
			z = w_fogdensity * z;
			z = max(0.0,z-w_fogdepthbias);
			if (cvar_r_fog_exp2)
				z *= z;
			fac = exp2(-(z * 1.442695));
		}
		return (1.0-w_fogalpha) + (clamp(fac, 0.0, 1.0)*w_fogalpha);
	}

#ifdef HAVE_VOLFOG
	//froxel fog (vulkan lit/volumetric fog). rgb = fog light gathered between the eye and this fragment, a = how much of the fragment still shows.
	//beyond the grid's range the fog carries on as standard fog.
	vec4 volfog(void)
	{
		float z = gl_FragCoord.z / gl_FragCoord.w;
		vec2 uv = gl_FragCoord.xy * w_volfogrect.xy + w_volfogrect.zw;
		float slices = w_volfogslice.w;
		float s = log2(max(z, w_volfogslice.x) / w_volfogslice.x) * w_volfogslice.y;	//0 at the first slice, 1 at the last
		vec4 g = texture(s_volfog, vec3(uv, (clamp(s, 0.0, 1.0)*(slices-1.0)+0.5)/float(textureSize(s_volfog, 0).z)));	//(the range may only use some of the image's slices)
		if (z > w_volfogslice.z)
		{	//past the grid: the rest of the standard fog, seen through what the grid already gathered.
			float far = fogfactor(w_volfogslice.z);
			float rest = (far > 0.0) ? clamp(fogfactor(z) / far, 0.0, 1.0) : 1.0;
			g.rgb += w_fogcolour * g.a * (1.0 - rest);
			g.a *= rest;
		}
		return g;
	}
	#define VOLFOG (FOG && w_volfogactive)
#else
	vec4 volfog(void) { return vec4(0.0, 0.0, 0.0, 1.0); }
	#define VOLFOG false
#endif

	vec3 fog3(in vec3 regularcolour)
	{
		if (!FOG)
			return regularcolour;
		if (VOLFOG)
		{
	#ifdef HAVE_VOLFOG
			if (w_volfogdebug)
			{	//red = across the grid, green = down it, blue = depth slice. should be smooth gradients filling the whole view.
				vec2 uv = gl_FragCoord.xy * w_volfogrect.xy + w_volfogrect.zw;
				float z = gl_FragCoord.z / gl_FragCoord.w;
				float s = log2(max(z, w_volfogslice.x) / w_volfogslice.x) * w_volfogslice.y;
				vec3 c = vec3(uv, clamp(s, 0.0, 1.0));
				if (any(lessThan(uv, vec2(0.0))) || any(greaterThan(uv, vec2(1.0))))
					c = vec3(1.0, 1.0, 1.0);	//outside the grid
				return c;
			}
	#endif
			vec4 g = volfog();
			return regularcolour * g.a + g.rgb;
		}
		return mix(w_fogcolour, regularcolour, fogfactor(fogdepth()));
	}
	vec3 fog3additive(in vec3 regularcolour)
	{
		if (!FOG)
			return regularcolour;
		if (VOLFOG)
			return regularcolour * volfog().a;
		return regularcolour * fogfactor(fogdepth());
	}
	vec4 fog4(in vec4 regularcolour)
	{
		if (!FOG)
			return regularcolour;
		return vec4(fog3(regularcolour.rgb), 1.0) * regularcolour.a;
	}
	vec4 fog4additive(in vec4 regularcolour)
	{
		if (!FOG)
			return regularcolour;
		float fac = VOLFOG ? volfog().a : fogfactor(fogdepth());
		return regularcolour * vec4(fac, fac, fac, 1.0);
	}
	vec4 fog4blend(in vec4 regularcolour)
	{
		if (!FOG)
			return regularcolour;
		float fac = VOLFOG ? volfog().a : fogfactor(fogdepth());
		return regularcolour * vec4(1.0, 1.0, 1.0, fac);
	}
#endif
