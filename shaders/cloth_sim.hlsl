// Real-Time 3D Verlet Cloth Simulation Shader
// Renders dynamically simulated 3D cloth vertices with exact z=0 screen-plane perspective,
// two-sided sculptural fold lighting, grazing silk Fresnel sheen, and soft crease shading.

cbuffer ClothParams : register(b0)
{
    float2 ScreenSize;   // monitor width, height in pixels
    float  Alpha;        // global cloth opacity [0..1]
    float  ShadeBlend;   // 0.0 = exact unlit 1:1 window, 1.0 = full 3D fabric lighting
    float  SheenAmt;     // 0.0..2.0 silk sheen & fold contrast multiplier
    float3 Pad0;
};

struct VSIn
{
    float3 pos    : POSITION;
    float3 normal : NORMAL;
    float2 uv     : TEXCOORD0;
};

struct VSOut
{
    float4 pos       : SV_POSITION;
    float2 uv        : TEXCOORD0;
    float3 worldNorm : TEXCOORD1;
    float  depthZ    : TEXCOORD2;
};

VSOut VSMain(VSIn input)
{
    VSOut output;

    // Exact screen-plane perspective projection (z = 0 => exact 1:1 pixel match!)
    float camZ = 1400.0;
    float2 screenCenter = ScreenSize * 0.5;
    float persp = camZ / max(180.0, camZ + input.pos.z);
    float2 projPx = screenCenter + (input.pos.xy - screenCenter) * persp;

    float ndcX = (projPx.x / ScreenSize.x) * 2.0 - 1.0;
    float ndcY = 1.0 - (projPx.y / ScreenSize.y) * 2.0;
    float ndcZ = saturate((input.pos.z + 700.0) / 1800.0);

    output.pos = float4(ndcX, ndcY, ndcZ, 1.0);
    output.uv = input.uv;
    output.worldNorm = input.normal;
    output.depthZ = input.pos.z;
    return output;
}

Texture2D    WindowTex : register(t0);
SamplerState LinearSmp : register(s0);

float4 PSMain(VSOut input) : SV_TARGET
{
    if (Alpha <= 1e-4) discard;

    float4 col = WindowTex.Sample(LinearSmp, input.uv);
    float sb = saturate(ShadeBlend);
    if (sb <= 1e-4 && Alpha >= 0.999)
    {
        return col;
    }

    float3 n = normalize(input.worldNorm);
    bool backFace = (n.z > 0.0);
    if (backFace) n = -n;

    // Sculptural 3-point cloth lighting (overhead warm key, cool side fill, soft specular fold highlight)
    float3 keyDir  = normalize(float3(-0.32, -0.58, -0.75));
    float3 fillDir = normalize(float3( 0.55,  0.22, -0.80));
    float3 viewDir = float3(0.0, 0.0, -1.0);

    float ndlKey  = saturate(dot(n, keyDir));
    float ndlFill = saturate(dot(n, fillDir));

    float sheenScale = clamp(SheenAmt, 0.0, 2.5);
    float foldContrast = lerp(0.50, 1.15, saturate(sheenScale * 0.65));

    // Diffuse fold illumination + gentle depth darkening in deep folds
    float lit = lerp(1.0 - 0.42 * foldContrast, 1.0 + 0.16 * foldContrast, ndlKey * 0.78 + ndlFill * 0.22);

    // Velvet / silk Fresnel grazing sheen + broad fabric specular on fold crests
    float grazing = pow(saturate(1.0 - abs(n.z)), 2.2);
    float3 halfVec = normalize(keyDir + viewDir);
    float spec = pow(saturate(dot(n, halfVec)), 10.0);
    float silkHighlight = (grazing * 0.24 + spec * 0.20) * sheenScale;

    float winA = saturate(col.a);
    float3 shadedRgb = col.rgb * lit;

    // Subtle underside darkening when a corner folds completely over itself
    if (backFace)
    {
        float lum = dot(shadedRgb, float3(0.299, 0.587, 0.114));
        shadedRgb = lerp(shadedRgb, float3(lum, lum, lum) * 0.85, 0.35) * 0.76;
    }

    shadedRgb += float3(0.92, 0.96, 1.0) * (silkHighlight * winA);

    // Blend smoothly from exact unlit window (sb == 0) to full 3D fabric shading (sb == 1)
    float3 finalRgb = lerp(col.rgb, shadedRgb, sb);
    float outA = winA * Alpha;
    return float4(finalRgb * Alpha, outA);
}
