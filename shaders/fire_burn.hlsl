cbuffer FireParams : register(b0)
{
    float4 WindowRect;   // xy = left, top; zw = right, bottom (monitor-local pixels)
    float4 AnchorRect;   // xy = left, top; zw = right, bottom (monitor-local pixels)
    float2 ScreenSize;   // monitor width, height in pixels
    float  Progress;     // 0.0 = intact flat window, 1.0 = fully burned to embers
    float  Time;         // elapsed seconds
    float  Direction;    // +1.0 = Burn away, -1.0 = Ignite & materialize
    float  BurnFromTop;  // 1.0 = burn top-down on Close/Minimize, 0.0 = bottom-up
    float  FlameWidth;   // fire band width multiplier (default 1.0)
    float  EmberDensity; // ember spark intensity/density multiplier (default 1.0)
    float  HeatShimmer;  // localized heat-wave distortion multiplier (default 1.0)
    float  BurnArea;     // 0.25 (Short) .. 2.20 (Tall) burn frontier depth (default 1.0)
    float  EmberMotion;  // 0=RisingUpdraft, 1=SwirlingWind, 2=FallingAsh, 3=PullToAnchor, 4=GlowingCoals
    float  Pad0;
};

struct VSIn
{
    float2 uv : TEXCOORD0; // [0..1]^2 subdivided 48x48 grid
};

struct VSOut
{
    float4 pos     : SV_POSITION;
    float2 uv      : TEXCOORD0;
    float  prog    : TEXCOORD1;
    float  timeVal : TEXCOORD2;
};

float Hash21(float2 p)
{
    p = frac(p * float2(123.34, 456.21));
    p += dot(p, p + 45.32);
    return frac(p.x * p.y);
}

float ValueNoise(float2 p)
{
    float2 i = floor(p);
    float2 f = frac(p);
    f = f * f * (3.0 - 2.0 * f);

    float a = Hash21(i);
    float b = Hash21(i + float2(1.0, 0.0));
    float c = Hash21(i + float2(0.0, 1.0));
    float d = Hash21(i + float2(1.0, 1.0));
    return lerp(lerp(a, b, f.x), lerp(c, d, f.x), f.y);
}

float Fbm(float2 p)
{
    float v = 0.0;
    float amp = 0.5;
    [unroll]
    for (int i = 0; i < 4; ++i)
    {
        v += amp * ValueNoise(p);
        p = p * 2.04 + float2(17.1, 31.7);
        amp *= 0.5;
    }
    return v;
}

VSOut VSMain(VSIn input)
{
    VSOut output;

    // Keep the window geometry locked 1:1 on screen so the unburned portion stays rock-steady
    // and never slides; heat shimmer happens strictly in PS along the burning edge!
    float2 winSize = max(float2(1.0, 1.0), WindowRect.zw - WindowRect.xy);
    float2 px = WindowRect.xy + input.uv * winSize;

    float ndcX = (px.x / ScreenSize.x) * 2.0 - 1.0;
    float ndcY = 1.0 - (px.y / ScreenSize.y) * 2.0;

    output.pos = float4(ndcX, ndcY, 0.0, 1.0);
    output.uv = input.uv;
    output.prog = saturate(Progress);
    output.timeVal = Time;
    return output;
}

Texture2D    WindowTex : register(t0);
SamplerState LinearSmp : register(s0);

float4 PSMain(VSOut input) : SV_TARGET
{
    float p = input.prog;
    if (p <= 1e-4)
    {
        return WindowTex.Sample(LinearSmp, input.uv);
    }

    float2 winSize = max(float2(1.0, 1.0), WindowRect.zw - WindowRect.xy);
    float aspect = winSize.x / max(1.0, winSize.y);

    // BurnArea: 0.25 = Short compact burn line, 1.0 = Normal, 2.20 = Tall deep flame curtain
    float ba = clamp(BurnArea > 0.05 ? BurnArea : 1.0, 0.25, 2.20);
    float baT = saturate((ba - 0.25) / 1.95);

    // FIXED material consumption noise (zero Time translation!):
    // Once a region ignites and burns away, the charred hole stays in place and strictly
    // consumes outward monotonically instead of sliding across the window.
    float yFreq = lerp(7.8, 3.0, baT);
    float2 consumeUv = float2(input.uv.x * aspect * 5.5, input.uv.y * yFreq);
    float c1 = Fbm(consumeUv);
    float c2 = Fbm(consumeUv * 2.15 + float2(4.2, 9.7));
    float consumeNoise = c1 * 0.66 + c2 * 0.34;

    // Separate animated flame flicker noise ONLY modulates live flame glow, embers & heat shimmer
    float2 flickerUv = float2(input.uv.x * aspect * 6.5, input.uv.y * 6.5);
    float fl1 = Fbm(flickerUv + float2(0.0, input.timeVal * 4.2));
    float fl2 = Fbm(flickerUv * 2.0 + float2(11.3, input.timeVal * 6.8));
    float flicker = fl1 * 0.65 + fl2 * 0.35;

    // Burn front sweeps top-down (default for Close/Minimize) or bottom-up;
    // weights sum strictly to 1.0 so burnField always spans [0.0 .. 1.0] for any BurnArea!
    float noiseWeight = lerp(0.10, 0.54, baT);
    float edgeBias = 0.08 * (1.0 - abs(input.uv.x - 0.5) * 2.0);
    float sweepWeight = 1.0 - noiseWeight - 0.08;
    float sweepAxis = (BurnFromTop >= 0.5) ? input.uv.y : (1.0 - input.uv.y);
    float burnField = sweepAxis * sweepWeight + edgeBias + consumeNoise * noiseWeight;

    float fw = max(0.35, FlameWidth);
    float zoneScale = lerp(0.55, 1.65, baT);
    float bandScale = fw * zoneScale;
    float maxScorchDist = 0.145 * bandScale;
    float wakeSpan = 0.28 * zoneScale;

    // Cut advances monotonically from 100% intact (-maxScorchDist - 0.02) to 100% consumed
    float cut = lerp(-maxScorchDist - 0.02, 1.0 + wakeSpan * 0.55 + 0.04, p);
    float d = burnField - cut;

    // Glowing embers in the freshly burned wake (-wakeSpan < d < 0) with selectable physical movement
    if (d < 0.0)
    {
        if (EmberDensity <= 1e-3) discard;
        float wake = smoothstep(-wakeSpan, -0.008, d) * (1.0 - smoothstep(0.84, 1.0, p));
        if (wake <= 1e-3) discard;

        int motionMode = (int)round(EmberMotion);
        float2 aspectPos = float2(input.uv.x * aspect, input.uv.y);
        float t = input.timeVal;
        float2 drift = float2(0.0, 0.0);

        if (motionMode == 0)
        {
            // Rising Updraft: embers rise upward with gentle organic convection sway
            drift = float2(sin(input.uv.y * 7.0 + t * 3.8) * 0.45, t * 9.5);
        }
        else if (motionMode == 1)
        {
            // Swirling Wind: gusting diagonal drift + turbulent vortex curls
            drift = float2(
                -t * 8.5 + sin(input.uv.y * 9.5 + t * 6.0) * 1.25,
                 t * 6.2 + cos(input.uv.x * aspect * 9.5 - t * 5.2) * 1.05
            );
        }
        else if (motionMode == 2)
        {
            // Falling Ash: gravity-pulled downward drift with lazy side-to-side flutter
            drift = float2(sin(input.uv.y * 8.0 - t * 4.2) * 0.85, -t * 7.2);
        }
        else if (motionMode == 3)
        {
            // Pulled to Taskbar (Genie Anchor): stream cleanly toward AnchorRect with subtle curl
            float2 pxPos = WindowRect.xy + input.uv * winSize;
            float2 ancCenter = 0.5 * (AnchorRect.xy + AnchorRect.zw);
            float2 toAnc = ancCenter - pxPos;
            float lenAnc = length(toAnc);
            float2 dir = (lenAnc > 1.0) ? (toAnc / lenAnc) : float2(0.0, 1.0);
            float2 perp = float2(-dir.y, dir.x);
            drift = -dir * (t * 11.5) + perp * (sin(t * 5.5 + lenAnc * 0.025) * 0.65);
        }
        // motionMode == 4 (Glowing Coals): drift stays (0, 0) — stationary twinkling coals

        float thresh = saturate(0.90 - 0.10 * EmberDensity);
        float densityGain = saturate(EmberDensity);

        // Layer 1: Primary bright embers
        float2 grid1 = aspectPos * 24.0 + drift;
        float2 cell1 = floor(grid1);
        float2 f1 = frac(grid1) - 0.5;
        float r1a = Hash21(cell1);
        float r1b = Hash21(cell1 + 13.7);
        float2 jit1 = (float2(r1a, r1b) - 0.5) * 0.62;
        float twinkle1 = (motionMode == 4) ? (0.55 + 0.45 * sin(t * 9.5 + r1b * 6.2831853)) : 1.0;
        float spark1 = smoothstep(0.17, 0.02, length(f1 - jit1)) * step(thresh, r1a) * twinkle1;

        // Layer 2: Finer parallax sparks moving slightly faster for depth
        float2 grid2 = aspectPos * 40.0 + drift * 1.32 + float2(7.3, 19.1);
        float2 cell2 = floor(grid2);
        float2 f2 = frac(grid2) - 0.5;
        float r2a = Hash21(cell2 + 31.4);
        float r2b = Hash21(cell2 + 57.9);
        float2 jit2 = (float2(r2a, r2b) - 0.5) * 0.60;
        float twinkle2 = (motionMode == 4) ? (0.45 + 0.55 * sin(t * 12.0 + r2b * 6.2831853)) : 1.0;
        float spark2 = smoothstep(0.15, 0.02, length(f2 - jit2)) * step(saturate(thresh + 0.03), r2a) * twinkle2 * 0.78;

        float spark = saturate(max(spark1, spark2)) * wake * densityGain;
        if (spark <= 1e-3) discard;

        float temp = (spark1 >= spark2) ? r1b : r2b;
        float3 sparkCol = lerp(float3(1.0, 0.30, 0.04), float3(1.0, 0.94, 0.60), temp);
        return float4(sparkCol * spark, spark);
    }

    // Rising convection heat-haze refraction visible on the intact window ahead of the approaching flame
    // (does not move the stationary burn contour; strictly 0 at Progress == 0 or HeatShimmer == 0)
    float shimmerRange = max(0.28, maxScorchDist * 3.0);
    float heatMask = (1.0 - smoothstep(0.0, shimmerRange, d)) * smoothstep(0.0, 0.08, p);
    float waveH = sin(input.uv.y * 42.0 + input.timeVal * 18.0 + fl1 * 6.2831853);
    float waveV = cos(input.uv.x * 34.0 + input.timeVal * 13.0 + fl2 * 6.2831853);
    float2 heatOffset = float2(
        waveH * 0.0085 + (fl2 - 0.5) * 0.018,
        waveV * 0.0045 - fl1 * 0.012
    ) * heatMask * HeatShimmer;
    float2 heatUv = saturate(input.uv + heatOffset);
    float4 col = WindowTex.Sample(LinearSmp, heatUv);

    // Combustion bands scaled cleanly by FlameWidth & BurnArea, with live flame flicker inside the fire edge
    float scorch = 1.0 - smoothstep(0.065 * bandScale, maxScorchDist, d);
    float flameBand = 1.0 - smoothstep(0.018 * bandScale, 0.082 * bandScale, d);
    float hotCore = 1.0 - smoothstep(0.000, 0.030 * bandScale, d);

    // Live crackling flame modulation inside the glowing edge (never moves the consumed hole!)
    float flamePulse = lerp(0.76, 1.24, flicker);
    float hotFlicker = saturate(hotCore * lerp(0.75, 1.30, fl2));

    float3 rgb = col.rgb * lerp(1.0, 0.22, scorch);
    float flameGrad = saturate(1.0 - d / max(1e-4, 0.082 * bandScale));
    float3 fireCol = lerp(float3(0.88, 0.12, 0.02), float3(1.0, 0.54, 0.06), saturate(flameGrad * flamePulse));
    fireCol = lerp(fireCol, float3(1.0, 0.96, 0.78), hotFlicker);

    rgb = lerp(rgb, fireCol * saturate(col.a) * (1.15 + 0.20 * flicker), saturate(flameBand * 0.92 + hotFlicker));

    float edgeAlpha = smoothstep(0.0, 0.014 * bandScale, d);
    float outA = saturate(col.a) * edgeAlpha;
    return float4(rgb * edgeAlpha, outA);
}
