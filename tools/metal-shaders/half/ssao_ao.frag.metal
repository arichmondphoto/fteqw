//ssao_ao.frag with 16-bit maths where the picture doesn't need more, which apple's gpus are faster at.
//used instead of the converted one. made by hand from it (build.sh with a folder name writes those out), so it needs redoing when that changes.
//spirv 0xb88ec13c6e7ccfc3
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

constant int cvar_r_ssao_tmp [[function_constant(256)]];
constant int cvar_r_ssao = is_function_constant_defined(cvar_r_ssao_tmp) ? cvar_r_ssao_tmp : 256;
constant bool _400 = (cvar_r_ssao >= 3);
constant float cvar_r_ssdo_radius_tmp [[function_constant(257)]];
constant float cvar_r_ssdo_radius = is_function_constant_defined(cvar_r_ssdo_radius_tmp) ? cvar_r_ssdo_radius_tmp : 257.0;
constant float cvar_r_ssdo_strength_tmp [[function_constant(258)]];
constant float cvar_r_ssdo_strength = is_function_constant_defined(cvar_r_ssdo_strength_tmp) ? cvar_r_ssdo_strength_tmp : 258.0;

struct fte_main_out
{
    half4 outcolour [[color(0)]];
};

struct fte_main_in
{
    float2 tc [[user(locn0)]];
};

static inline __attribute__((always_inline))
float3 viewpos(float2 t, constant entityblock& _31, texture2d<float> s_diffuse, sampler s_diffuseSmplr)
{
    float dist = _31.e_glowmod[1u] / (s_diffuse.sample(s_diffuseSmplr, t).x - _31.e_glowmod[0u]);
    return float3((((t * 2.0) - float2(1.0)) * _31.e_colourident.xy) * dist, dist);
}

//x = summed occlusion, yzw = view-space direction towards the occluders (weighted)
//distances need all 32 bits. once they've been turned into directions and fractions they don't.
static inline __attribute__((always_inline))
half4 occlusion(float3 p, half3 n, float radius, float ang0, constant entityblock& _31, texture2d<float> s_diffuse, sampler s_diffuseSmplr, float2 tc)
{
    float r2 = radius * radius;
    float invr2 = 1.0 / r2;
    float2 sr = float2((0.5 * radius) / p.z) / _31.e_colourident.xy;
    half fade = half(saturate(((sr.x / _31.e_colourident.w) - 1.5) / 2.5));
    if (fade <= 0.0h)
    {
        return half4(0.0h);
    }
    sr *= min(1.0, 0.12 / max(sr.x, sr.y));
    const half2 rot = half2(-0.8660254h, 0.5h);
    half2 dir = half2(float2(cos(ang0 + 1.3089969), sin(ang0 + 1.3089969)));
    half4 r = half4(0.0h);
    for (int i = 0; i < 12; i++)
    {
        float alpha = (float(i) + 0.5) / 12.0;
        float3 v = viewpos(tc + (float2(dir) * (sr * alpha)), _31, s_diffuse, s_diffuseSmplr) - p;
        dir = half2((dir.x * rot.x) - (dir.y * rot.y), (dir.x * rot.y) + (dir.y * rot.x));
        float vv = dot(v, v);
        if (vv < r2)
        {
            half3 vn = half3(v * rsqrt(vv + 0.0001));
            half o = (1.0h - half(vv * invr2)) * max(dot(vn, n) - 0.1h, 0.0h);
            r += half4(1.0h, vn) * o;
        }
    }
    return r * fade;
}

fragment fte_main_out fte_main(fte_main_in in [[stage_in]], constant entityblock& _31 [[buffer(10)]], texture2d<float> s_diffuse [[texture(2)]], sampler s_diffuseSmplr [[sampler(2)]], float4 gl_FragCoord [[position]])
{
    fte_main_out out = {};
    float d = s_diffuse.sample(s_diffuseSmplr, in.tc).x;
    if (d >= 0.999989986419677734375)
    {
        out.outcolour = half4(1.0h, 0.5h, 0.5h, 0.5h);
        return out;
    }
    float2 param = in.tc;
    float3 p = viewpos(param, _31, s_diffuse, s_diffuseSmplr);
    float2 tx = float2(_31.e_colourident.w, 0.0);
    float2 ty = float2(0.0, (_31.e_colourident.w * _31.e_colourident.x) / _31.e_colourident.y);
    float2 param_1 = in.tc + tx;
    float3 px1 = viewpos(param_1, _31, s_diffuse, s_diffuseSmplr);
    float2 param_2 = in.tc - tx;
    float3 px0 = viewpos(param_2, _31, s_diffuse, s_diffuseSmplr);
    float2 param_3 = in.tc + ty;
    float3 py1 = viewpos(param_3, _31, s_diffuse, s_diffuseSmplr);
    float2 param_4 = in.tc - ty;
    float3 py0 = viewpos(param_4, _31, s_diffuse, s_diffuseSmplr);
    float3 _311;
    if (abs(px1.z - p.z) < abs(p.z - px0.z))
    {
        _311 = px1 - p;
    }
    else
    {
        _311 = p - px0;
    }
    float3 ddx = _311;
    float3 _336;
    if (abs(py1.z - p.z) < abs(p.z - py0.z))
    {
        _336 = py1 - p;
    }
    else
    {
        _336 = p - py0;
    }
    float3 ddy = _336;
    float3 n = fast::normalize(cross(ddx, ddy));
    if (dot(n, p) > 0.0)
    {
        n = -n;
    }
    float ang0 = 6.283185482025146484375 * fract(52.98291778564453125 * fract(dot(gl_FragCoord.xy, float2(0.067110560834407806396484375, 0.005837149918079376220703125))));
    half3 hn = half3(n);
    half4 plain = occlusion(p, hn, _31.e_glowmod[2u], ang0, _31, s_diffuse, s_diffuseSmplr, in.tc);
    half ao = saturate(1.0h - ((half(_31.e_colourident.z) * plain.x) * 0.33333333h));
    half3 dirocc = half3(0.0h);
    if (_400)
    {
        half4 dir = plain;
        if (abs(cvar_r_ssdo_radius - _31.e_glowmod[2u]) >= 0.5)
        {
            dir = occlusion(p, hn, cvar_r_ssdo_radius, ang0, _31, s_diffuse, s_diffuseSmplr, in.tc);
        }
        half dao = saturate(1.0h - ((half(cvar_r_ssdo_strength) * dir.x) * 0.33333333h));
        half3 bent = normalize((hn * 1.001h) - (dir.yzw * 0.33333333h));
        bent.y = -bent.y;
        bent = normalize(((half3(_31.m_model[0].xyz) * bent.x) + (half3(_31.m_model[1].xyz) * bent.y)) + (half3(_31.m_model[2].xyz) * bent.z));
        dirocc = bent * (1.0h - dao);
    }
    out.outcolour = half4(ao, (dirocc * 0.5h) + half3(0.5h));
    return out;
}

