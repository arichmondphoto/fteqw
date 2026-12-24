//converts the vulkan renderer's shaders to metal's shading language, for metal/mtl_vulkan.m.
//see README.md for how to run it.
//everything is given fixed slots, so the renderer doesn't need any reflection:
//	textures+samplers: [[texture(binding)]] and [[sampler(binding)]]
//	uniform+storage buffers: [[buffer(MTLSLOT_UNIFORM+binding)]]
//	push constants: [[buffer(MTLSLOT_PUSH)]]
//	vertex streams: [[buffer(0-6)]] (set up by the renderer)
#include "spirv_msl.hpp"
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>
#include <stdexcept>
#include "../../engine/metal/mtl_slots.h"

#include "../../engine/vk/vk_volfog_spv.h"
struct blob {std::string name, data;};
static bool readblob(const char *path, blob &b)
{
	FILE *f = fopen(path, "rb");
	char buf[4096]; size_t n;
	if (!f) return false;
	while ((n = fread(buf, 1, sizeof(buf), f)) > 0) b.data.append(buf, n);
	fclose(f);
	b.name = path;
	b.name = b.name.substr(b.name.find_last_of('/')+1);
	b.name = b.name.substr(0, b.name.rfind('.'));
	return true;
}

static uint64_t fnv(const void *d, size_t len)
{	//keep in sync with MTL_HashSPIRV
	const unsigned char *b = (const unsigned char*)d;
	uint64_t h = 0xcbf29ce484222325ull;
	while (len--) h = (h ^ *b++) * 0x100000001b3ull;
	return h;
}
struct out {uint64_t hash; std::string name, src; uint32_t wg[3];};
static std::vector<out> outs;
static int errors;

//hand-made versions in half/, which are used instead of the converted ones. they say which spir-v they were made from, so we can tell if that's changed since.
static void addhalf(const char *path)
{
	blob b;
	out o;
	size_t p;
	if (!readblob(path, b) || (p = b.data.find("//spirv 0x")) == std::string::npos) {fprintf(stderr, "%s: couldn't read it\n", path); errors++; return;}
	o.hash = strtoull(b.data.c_str()+p+8, NULL, 16);
	o.name = b.name + ".half";
	o.src = b.data;
	memset(o.wg, 0, sizeof(o.wg));
	for (auto &e : outs)
		if (e.name == b.name && e.hash == o.hash)
		{
			outs.push_back(o);
			return;
		}
	fprintf(stderr, "%s: the vulkan shader has changed, so this needs updating to match\n", path);
	errors++;
}

static void replaceall(std::string &s, const char *a, const char *b)
{
	for (size_t p = 0; (p = s.find(a, p)) != std::string::npos; p += strlen(b))
		s.replace(p, strlen(a), b);
}
static void convert(const uint32_t *code, size_t words, const std::string &name)
{
	using namespace spirv_cross;
	uint64_t h = fnv(code, words*4);
	for (auto &o : outs) if (o.hash == h) return;	//shared by several programs
	try
	{
		CompilerMSL c(code, words);
		auto mo = c.get_msl_options();
		mo.platform = CompilerMSL::Options::macOS;
		mo.set_msl_version(2,3);	//macos 11, the oldest we build for.
		mo.pad_fragment_output_components = true;
		c.set_msl_options(mo);
		auto go = c.get_common_options();
		go.vertex.flip_vert_y = true;	//vulkan's clip space is upside down.
		c.set_common_options(go);
		auto stage = c.get_execution_model();
		auto res = c.get_shader_resources();
		auto bind = [&](const Resource &r)
		{
			MSLResourceBinding b;
			b.stage = stage;
			b.desc_set = c.get_decoration(r.id, spv::DecorationDescriptorSet);
			b.binding = c.get_decoration(r.id, spv::DecorationBinding);
			b.count = 1;
			b.msl_texture = b.msl_sampler = b.binding;
			b.msl_buffer = MTLSLOT_UNIFORM + b.binding;
			c.add_msl_resource_binding(b);
		};
		for (auto &r : res.uniform_buffers) bind(r);
		for (auto &r : res.storage_buffers) bind(r);
		for (auto &r : res.sampled_images) bind(r);
		for (auto &r : res.storage_images) bind(r);
		if (res.push_constant_buffers.size())
		{
			MSLResourceBinding b;
			b.stage = stage;
			b.desc_set = kPushConstDescSet;
			b.binding = kPushConstBinding;
			b.count = 1;
			b.msl_buffer = MTLSLOT_PUSH;
			c.add_msl_resource_binding(b);
		}
		c.rename_entry_point("main", "fte_main", stage);
		out o;
		o.hash = h;
		o.name = name;
		o.src = c.compile();
		//every pass that draws the same surface has to get exactly the same depth.
		replaceall(o.src, "[[position]]", (stage==spv::ExecutionModelVertex)?"[[position, invariant]]":"[[position]]");
		memset(o.wg, 0, sizeof(o.wg));
		if (stage == spv::ExecutionModelGLCompute)
			for (int i = 0; i < 3; i++)
				o.wg[i] = c.get_execution_mode_argument(spv::ExecutionModeLocalSize, i);
		outs.push_back(o);
	}
	catch (std::exception &e)
	{
		fprintf(stderr, "%s: %s\n", name.c_str(), e.what());
		errors++;
	}
}
int main(int argc, char **argv)
{
	struct hdr {unsigned char magic[4]; unsigned int ver, defaulttextures, numtextures, permutations, cvarsoffset, cvarslength, vertoffset, vertlength, fragoffset, fraglength;};
	const char *outname = argv[1], *outdir = NULL;
	std::vector<const char*> halves;
	for (int a = 2; a < argc; a++)
	{
		blob b;
		if (!strcmp(argv[a], "-d")) {outdir = argv[++a]; continue;}
		if (strstr(argv[a], ".metal")) {halves.push_back(argv[a]); continue;}
		if (!readblob(argv[a], b)) {fprintf(stderr, "%s: couldn't read it\n", argv[a]); errors++; continue;}
		std::vector<uint32_t> copy((b.data.size()+3)/4);
		memcpy(copy.data(), b.data.data(), b.data.size());
		const hdr *h = (const hdr*)copy.data();
		if (memcmp(h->magic, "\xffSPV", 4) || h->ver != 1) {fprintf(stderr, "%s: not a shader blob\n", b.name.c_str()); errors++; continue;}
		if (h->permutations & (1u<<31))
			continue;	//needs hardware raytracing, which the metal renderer doesn't offer.
		convert((uint32_t*)((char*)copy.data()+h->vertoffset), h->vertlength/4, b.name+".vert");
		convert((uint32_t*)((char*)copy.data()+h->fragoffset), h->fraglength/4, b.name+".frag");
	}
	convert(volfog_grid_spv, sizeof(volfog_grid_spv)/4, "volfog_grid.comp");
	for (auto h : halves) addhalf(h);
	if (errors) return 1;
	FILE *f = fopen(outname, "wb");
	fprintf(f, "//generated by tools/metal-shaders from the vulkan renderer's shaders. don't edit by hand.\n"
		"//looked up by a hash of the spir-v that each was made from.\n");
	for (auto &o : outs)
	{
		if (outdir)
		{	//also write them out as files, to read or compile by hand.
			FILE *s = fopen((std::string(outdir)+"/"+o.name+".metal").c_str(), "wb");
			fwrite(o.src.data(), 1, o.src.size(), s); fclose(s);
		}
		fprintf(f, "{0x%016llxull, \"%s\", {%u,%u,%u},\n", (unsigned long long)o.hash, o.name.c_str(), o.wg[0], o.wg[1], o.wg[2]);
		size_t p = 0;
		while (p < o.src.size())
		{
			size_t e = o.src.find('\n', p);
			if (e == std::string::npos) e = o.src.size();
			fputc('"', f);
			for (size_t i = p; i < e; i++)
			{
				if (o.src[i] == '"' || o.src[i] == '\\') fputc('\\', f);
				fputc(o.src[i], f);
			}
			fputs("\\n\"\n", f);
			p = e+1;
		}
		fputs("},\n", f);
	}
	fclose(f);
	printf("%u shaders converted\n", (unsigned)outs.size());
}
