cbuffer PortalParams : register(b0)
{
    float4 WindowRect;   // xy = left, top; zw = right, bottom (monitor-local pixels)
    float4 AnchorRect;   // xy = left, top; zw = right, bottom (monitor-local pixels)
    float2 ScreenSize;   // monitor width, height in pixels
    float  Progress;     // 0.0 = flat intact window, 1.0 = collapsed into wormhole singularity
    float  Time;         // elapsed seconds
    float  Direction;    // +1.0 = Out (suck into portal), -1.0 = In (emerge from portal)
    float  Twist;        // Vortex strength multiplier (0.20..6.00)
    float  RingGlow;     // Event-horizon ring glow multiplier (0.00..2.00)
    float  StartSpin;    // Rotation speed at full size (0.00..2.50)
    float  EndSpin;      // Rotation speed when small near singularity (0.00..4.00)
    float3 Pad0;
};

struct VSIn
{
    float2 uv : TEXCOORD0; // [0..1]^2 subdivided 48x48 grid
};

struct VSOut
{
    float4 pos        : SV_POSITION;
    float2 uv         : TEXCOORD0;
    float  radialDist : TEXCOORD1; // Normalized distance from window center [0..1.4]
    float  vortexAmt  : TEXCOORD2; // Local gravitational pull intensity
    float  alphaMask  : TEXCOORD3;
};

float Smooth01(float x)
{
    x = saturate(x);
    return x * x * (3.0 - 2.0 * x);
}

VSOut VSMain(VSIn input)
{
    VSOut output;

    float2 winSize = max(float2(1.0, 1.0), WindowRect.zw - WindowRect.xy);
    float2 winCenter = 0.5 * (WindowRect.xy + WindowRect.zw);
    float2 anchorCenter = 0.5 * (AnchorRect.xy + AnchorRect.zw);

    // Portal singularity glides smoothly between window center and launch/taskbar anchor
    float p = saturate(Progress);
    float pullP = Smooth01(p);
    float glideP = Smooth01(saturate((p - 0.10) / 0.90));
    float2 portalCenter = lerp(winCenter, anchorCenter, glideP * 0.72);

    float2 restPx = WindowRect.xy + input.uv * winSize;
    float2 rel = restPx - winCenter;

    // Aspect-normalized radial distance [0 at center, ~1 at corners]
    float2 normRel = (input.uv - 0.5) * 2.0;
    float r = length(normRel);
    float maxRadius = 0.5 * length(winSize);

    // Gravitational inward pull: inner pixels accelerate slightly earlier into the event horizon
    float innerBoost = lerp(1.22, 0.88, saturate(r / 1.35));
    float localPull = Smooth01(saturate(p * innerBoost));
    float shrink = 1.0 - localPull * 0.96;

    // Progressive gravitational spiral with separate Start (full-size) and End (small) rotation speeds:
    // Integrating omega(t) = lerp(StartSpin, EndSpin, t^1.6) from 0..p yields near-zero spin when
    // StartSpin is low & window is large, accelerating sharply into the vortex as it shrinks!
    float swirlDir = (Direction >= 0.0) ? 1.0 : -1.0;
    float sSpin = max(0.0, StartSpin);
    float eSpin = max(0.0, EndSpin);
    float integratedSpin = sSpin * p + (eSpin - sSpin) * (pow(p, 2.6) / 2.6);
    float radialTwist = 3.6 + 2.8 * (1.0 - saturate(r * 0.72));
    float angle = swirlDir * integratedSpin * radialTwist * max(0.15, Twist);

    float ca = cos(angle);
    float sa = sin(angle);
    float2 spun = float2(rel.x * ca - rel.y * sa, rel.x * sa + rel.y * ca);

    // Subtle radial gravitational lensing stretch near the outer rim during mid-warp
    float lensStretch = 1.0 + 0.10 * sin(p * 3.14159265) * saturate(r);
    float2 finalPx = portalCenter + spun * (shrink * lensStretch);

    float ndcX = (finalPx.x / ScreenSize.x) * 2.0 - 1.0;
    float ndcY = 1.0 - (finalPx.y / ScreenSize.y) * 2.0;

    output.pos = float4(ndcX, ndcY, 0.0, 1.0);
    output.uv = input.uv;
    output.radialDist = r;
    output.vortexAmt = p;
    output.alphaMask = 1.0 - Smooth01((p - 0.78) / 0.22);
    return output;
}

Texture2D    WindowTex : register(t0);
SamplerState LinearSmp : register(s0);

float4 PSMain(VSOut input) : SV_TARGET
{
    float p = input.vortexAmt;
    float2 centered = input.uv - 0.5;
    float r = length(centered) * 2.0; // 0 at center, 1 at edge, 1.41 at corners
    float2 dir = (r > 1e-4) ? (centered / max(1e-4, length(centered))) : float2(0.0, 0.0);

    // Subtle gravitational chromatic aberration (strictly 0 at Progress == 0!)
    float caAmt = p * (1.0 - p * 0.3) * 0.016 * saturate(r);
    float4 colG = WindowTex.Sample(LinearSmp, input.uv);
    float  colR = WindowTex.Sample(LinearSmp, saturate(input.uv + dir * caAmt)).r;
    float  colB = WindowTex.Sample(LinearSmp, saturate(input.uv - dir * caAmt)).b;
    float3 rgb = lerp(colG.rgb, float3(colR, colG.g, colB), saturate(p * 2.5));

    // Rounded elliptical aperture mask that tightens softly as the window enters the wormhole
    float apertureRadius = lerp(2.2, 0.96, Smooth01(saturate(p * 1.6)));
    float edgeFeather = lerp(0.02, 0.22, p);
    float apertureAlpha = 1.0 - smoothstep(apertureRadius - edgeFeather, apertureRadius, r);

    // Luminous cyan-violet event-horizon plasma ring along the aperture rim
    float rimDist = abs(r - (apertureRadius - edgeFeather * 0.45));
    float rimGlow = exp(-rimDist * rimDist * 42.0) * sin(p * 3.14159265);
    float theta = atan2(centered.y, centered.x);
    float plasmaWave = 0.72 + 0.28 * sin(theta * 6.0 - Time * 14.0 * Direction + r * 5.0);
    float3 portalColor = lerp(float3(0.18, 0.76, 1.0), float3(0.62, 0.34, 1.0), 0.5 + 0.5 * sin(theta * 3.0 + Time * 8.0));

    // Core singularity flare right before vanishing
    float coreFlare = exp(-r * r * 6.0) * smoothstep(0.45, 0.92, p) * (1.0 - smoothstep(0.88, 1.0, p));

    float maskFactor = apertureAlpha * input.alphaMask;
    float baseA = saturate(colG.a) * maskFactor;
    float glowScale = max(0.0, RingGlow);
    float glowA = saturate((rimGlow * plasmaWave * 0.85 + coreFlare * 0.75) * glowScale * input.alphaMask);
    float outA = saturate(baseA + glowA * (1.0 - baseA));

    float3 outRgb = rgb * maskFactor + portalColor * (rimGlow * plasmaWave * 0.95 + coreFlare * 1.25) * glowScale * input.alphaMask;
    return float4(outRgb, outA);
}
