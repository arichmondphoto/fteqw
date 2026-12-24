//ssao_blur.frag with 16-bit maths where the picture doesn't need more, which apple's gpus are faster at.
//used instead of the converted one. made by hand from it (build.sh with a folder name writes those out), so it needs redoing when that changes.
//spirv 0xceb71df61588c0dd
#pragma clang diagnostic ignored "-Wmissing-prototypes"

#include <metal_stdlib>
#include <simd/simd.h>

using namespace metal;

struct entityblock
{
    float4x4 m_modelviewproj;
    float4x4 m_model;
    float4x4 m_modelinv;
    packed_float3 e_eyepos;
    float e_time;
    packed_float3 e_light_ambient;
    float epad1;
    packed_float3 e_light_dir;
    float epad2;
    packed_float3 e_light_mul;
    float epad3;
    float4 e_lmscales[4];
    packed_float3 e_uppercolour;
    float epad4;
    packed_float3 e_lowercolour;
    float epad5;
    packed_float3 e_glowmod;
    float epad6;
    float4 e_colourident;
    float4 w_fogcolours;
    float w_fogdensity;
    float w_fogdepthbias;
    float2 epad7;
    float4 w_volfogrect;
    float4 w_volfogslice;
};

struct fte_main_out
{
    half4 outcolour [[color(0)]];
};

struct fte_main_in
{
    float2 tc [[user(locn0)]];
};

static inline __attribute__((always_inline))
float viewdist(float2 t, constant entityblock& _21, texture2d<float> s_upper, sampler s_upperSmplr)
{
    return _21.e_colourident.y / (s_upper.sample(s_upperSmplr, t).x - _21.e_colourident.x);
}

fragment fte_main_out fte_main(fte_main_in in [[stage_in]], constant entityblock& _21 [[buffer(10)]], texture2d<half> s_diffuse [[texture(2)]], texture2d<float> s_upper [[texture(3)]], sampler s_diffuseSmplr [[sampler(2)]], sampler s_upperSmplr [[sampler(3)]])
{
    fte_main_out out = {};
    if (s_upper.sample(s_upperSmplr, in.tc).x >= 0.999989986419677734375)
    {
        out.outcolour = half4(1.0h, 0.5h, 0.5h, 1.0h);
        return out;
    }
    float cd = viewdist(in.tc, _21, s_upper, s_upperSmplr);
    float icd = 20.0 / cd;
    half4 sum = s_diffuse.sample(s_diffuseSmplr, in.tc);
    half wsum = 1.0h;
    for (int i = 0; i < 2; i++)
    {
        half g = (i == 0) ? 1.489028h : 0.459988h;
        float2 o = float2(_21.e_glowmod[0], _21.e_glowmod[1]) * ((i == 0) ? 1.407333 : 3.294215);
        //(the limit is for the sky, which is infinitely far away)
        half w = g / half(1.0 + min(abs(viewdist(in.tc + o, _21, s_upper, s_upperSmplr) - cd) * icd, 10000.0));
        sum += s_diffuse.sample(s_diffuseSmplr, in.tc + o) * w;
        wsum += w;
        w = g / half(1.0 + min(abs(viewdist(in.tc - o, _21, s_upper, s_upperSmplr) - cd) * icd, 10000.0));
        sum += s_diffuse.sample(s_diffuseSmplr, in.tc - o) * w;
        wsum += w;
    }
    out.outcolour = sum / wsum;
    return out;
}

