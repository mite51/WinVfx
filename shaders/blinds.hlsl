// GPU-Instanced Blinds Slice Shader
// Chops the window into Horizontal, Vertical, or Diagonal strips that travel over a
// configurable fade-out distance with per-strip stagger, optional Slam Impact Shake,
// and customizable RGB Glowing Cut Edges that cool down smoothly on settle.

cbuffer BlindsParams : register(b0)
{
    float4 WindowRect;   // xy = left, top; zw = right, bottom (monitor-local pixels)
    float4 AnchorRect;   // xy = left, top; zw = right, bottom (monitor-local pixels)
    float2 ScreenSize;   // monitor width, height in pixels
    float  Progress;     // 0.0 = intact flat window, 1.0 = blinds fully faded out
    float  Time;         // elapsed seconds
    float  Direction;    // +1.0 = Out (Close/Min), -1.0 = In (Open/Restore)
    float  Orientation;  // 0 = Horizontal, 1 = Vertical, 2 = Diagonal
    float  TravelMode;   // 0 = Alternating, 1 = MiddleCut (Outward), 2 = Cascade
    float  StripCount;   // Number of strips across the cut axis
    float  SlamShake;    // 1.0 = enabled, 0.0 = disabled
    float  GlowingEdges; // 1.0 = enabled, 0.0 = disabled
    float  TravelDistPx; // Pixel distance strips travel while fading out (80..1400)
    float  Stagger;      // Per-strip timing stagger (0.00..0.70)
    float3 GlowColor;    // Linear/sRGB glow color [0..1]
    float  GlowSizePx;   // Cut-edge glow width in pixels (2..36)
    float  GlowCoolTime; // Cooling / settle duration fraction (0.08..0.55)
    float3 Pad0;
};

struct VSIn
{
    float2 quadUv : TEXCOORD0; // [0..1]^2 unit quad
    uint   instId : SV_InstanceID;
};

struct VSOut
{
    float4 pos       : SV_POSITION;
    float2 winUv     : TEXCOORD0;
    float2 stripPx   : TEXCOORD1; // Pixel distance inside strip (x along travel, y across thickness)
    float2 stripSize : TEXCOORD2; // Full strip dimensions in pixels
    float  edgeHeat  : TEXCOORD3; // 0 = cool, 1 = blazing hot cut edge
    float  alpha     : TEXCOORD4;
    nointerpolation float hasMiddleSeam : TEXCOORD5;
    nointerpolation float halfIdx       : TEXCOORD6;
};

float Smooth01(float x)
{
    x = saturate(x);
    return x * x * (3.0 - 2.0 * x);
}

float Hash11(float p)
{
    p = frac(p * 0.1031);
    p *= p + 33.33;
    p *= p + p;
    return frac(p);
}

VSOut VSMain(VSIn input)
{
    VSOut output;

    int orient = (int)round(Orientation);
    int travel = (int)round(TravelMode);
    int strips = max(1, (int)round(StripCount));
    int halves = (travel == 1) ? 2 : 1;

    int stripIdx = (int)(input.instId / (uint)halves);
    int halfIdx  = (int)(input.instId % (uint)halves);

    float2 winSize = max(float2(1.0, 1.0), WindowRect.zw - WindowRect.xy);
    float2 winCenter = 0.5 * (WindowRect.xy + WindowRect.zw);

    float2 travelDir = float2(1.0, 0.0);
    float2 cutAxis   = float2(0.0, 1.0);
    float  spanTravel = winSize.x;
    float  spanCut    = winSize.y;

    if (orient == 1)
    {
        travelDir = float2(0.0, 1.0);
        cutAxis   = float2(1.0, 0.0);
        spanTravel = winSize.y;
        spanCut    = winSize.x;
    }
    else if (orient == 2)
    {
        const float invSqrt2 = 0.70710678;
        travelDir = float2(invSqrt2, -invSqrt2);
        cutAxis   = float2(invSqrt2,  invSqrt2);
        spanTravel = (winSize.x + winSize.y) * invSqrt2;
        spanCut    = (winSize.x + winSize.y) * invSqrt2;
    }

    float stripThick = spanCut / (float)strips;
    float halfSpanT  = spanTravel * 0.5;
    float halfSpanC  = spanCut * 0.5;

    float c0 = -halfSpanC + (float)stripIdx * stripThick;
    float c1 = c0 + stripThick;

    float t0 = -halfSpanT;
    float t1 =  halfSpanT;
    if (travel == 1)
    {
        if (halfIdx == 0) { t0 = -halfSpanT; t1 = 0.0; }
        else              { t0 = 0.0;        t1 = halfSpanT; }
    }

    float localTCoord = lerp(t0, t1, input.quadUv.x);
    float localCCoord = lerp(c0, c1, input.quadUv.y);
    float2 restPx = winCenter + travelDir * localTCoord + cutAxis * localCCoord;
    float2 winUv  = (restPx - WindowRect.xy) / winSize;

    // Per-strip direction & normalized stagger order [0..1]
    float slideSign = 1.0;
    float normStrip = (strips > 1) ? ((float)stripIdx / (float)(strips - 1)) : 0.0;
    float rndStrip  = Hash11((float)stripIdx * 7.13 + (float)halfIdx * 23.7 + 1.9);
    float stagAmt   = clamp(Stagger, 0.0, 2.00); // 0% .. 200%
    float stripOrder = 0.0;

    if (travel == 0)
    {
        // Alternating: even strips +, odd strips -
        slideSign = ((stripIdx & 1) == 0) ? 1.0 : -1.0;
        stripOrder = lerp(abs(normStrip - 0.5) * 2.0, rndStrip, 0.55);
    }
    else if (travel == 1)
    {
        // Middle Cut: left/top half shoots -travelDir, right/bottom shoots +travelDir,
        // with distinct per-strip + half stagger so blinds depart & slam at different times!
        slideSign = (halfIdx == 0) ? -1.0 : 1.0;
        stripOrder = lerp(abs(normStrip - 0.5) * 2.0, rndStrip, 0.72);
    }
    else
    {
        // Cascade: progressive directional wave across strips
        slideSign = 1.0;
        stripOrder = normStrip;
    }

    float p = saturate(Progress);
    bool hasSettle = (GlowingEdges >= 0.5) || (SlamShake >= 0.5);
    float settleZone = hasSettle ? clamp(GlowCoolTime, 0.08, 0.55) : 0.0;

    float edgeHeat = 0.0;
    float2 shakeOffset = float2(0.0, 0.0);
    float alpha = 1.0;

    if (p > 1e-4)
    {
        // Active motion phase [settleZone .. 1.0] mapped to [0..1]
        // span = 1 / (1 + stagAmt) guarantees every strip finishes cleanly by rawMove == 1.0
        // even at Stagger = 200% (rapid sequential fire)!
        float rawMove = saturate((p - settleZone) / max(0.05, 1.0 - settleZone));
        float span = 1.0 / (1.0 + stagAmt);
        float stripDelay = stripOrder * (1.0 - span);
        float localMove = saturate((rawMove - stripDelay) / max(1e-4, span));

        // Crisp accelerating-slam curve so strips snap cleanly into place on arrival
        float slideProgress = pow(localMove, 1.32);

        float flyDist = clamp(TravelDistPx > 20.0 ? TravelDistPx : 520.0, 60.0, 1800.0);
        float2 slideOffset = travelDir * (slideSign * slideProgress * flyDist);

        // Smooth fade-out strictly over the configured travel distance
        alpha = 1.0 - Smooth01((localMove - 0.10) / 0.90);

        // Optional Window Shake right when blinds slam into place at p == settleZone
        if (SlamShake >= 0.5 && settleZone > 1e-3 && p < settleZone + 0.05)
        {
            float impactT = saturate(1.0 - p / settleZone);
            float env = exp(-impactT * 5.2) * smoothstep(0.0, 0.035, p);
            float amp = (Direction < 0.0) ? 9.5 : 4.5;
            float osc1 = sin(impactT * 30.0);
            float osc2 = cos(impactT * 43.0) * 0.45;
            shakeOffset = (travelDir * osc1 + cutAxis * osc2) * (amp * env);
        }

        // Optional Glowing Cut Edges that flare hot while sliced and cool smoothly over GlowCoolTime
        if (GlowingEdges >= 0.5)
        {
            if (p <= settleZone)
            {
                float coolFrac = saturate(p / max(1e-4, settleZone));
                edgeHeat = pow(coolFrac, 0.72);
            }
            else
            {
                edgeHeat = lerp(1.0, 0.70, slideProgress);
            }
        }

        restPx += slideOffset + shakeOffset;
    }

    float ndcX = (restPx.x / ScreenSize.x) * 2.0 - 1.0;
    float ndcY = 1.0 - (restPx.y / ScreenSize.y) * 2.0;

    output.pos = float4(ndcX, ndcY, 0.0, 1.0);
    output.winUv = winUv;
    output.stripPx = float2(input.quadUv.x * (t1 - t0), input.quadUv.y * stripThick);
    output.stripSize = float2(t1 - t0, stripThick);
    output.edgeHeat = edgeHeat;
    output.alpha = alpha;
    output.hasMiddleSeam = (travel == 1) ? 1.0 : 0.0;
    output.halfIdx = (float)halfIdx;
    return output;
}

Texture2D    WindowTex : register(t0);
SamplerState LinearSmp : register(s0);

float4 PSMain(VSOut input) : SV_TARGET
{
    if (input.alpha <= 1e-4) discard;

    if (input.winUv.x < 0.0 || input.winUv.x > 1.0 || input.winUv.y < 0.0 || input.winUv.y > 1.0)
    {
        discard;
    }

    float4 col = WindowTex.Sample(LinearSmp, input.winUv);
    if (Progress <= 1e-4)
    {
        return col;
    }

    float3 rgb = col.rgb;
    float winA = saturate(col.a);

    if (input.edgeHeat > 1e-3 && GlowingEdges >= 0.5)
    {
        float distCutEdge = min(input.stripPx.y, input.stripSize.y - input.stripPx.y);
        if (input.hasMiddleSeam > 0.5)
        {
            float distMid = (input.halfIdx < 0.5)
                ? (input.stripSize.x - input.stripPx.x)
                : input.stripPx.x;
            distCutEdge = min(distCutEdge, distMid);
        }

        float heat = saturate(input.edgeHeat);
        float gSize = clamp(GlowSizePx > 1.0 ? GlowSizePx : 10.0, 2.0, 40.0);
        float coreW = max(1.2, gSize * 0.28);
        float haloW = max(2.5, gSize) * lerp(0.55, 1.0, heat);

        float coreBand = 1.0 - smoothstep(0.0, coreW, distCutEdge);
        float haloBand = 1.0 - smoothstep(0.0, haloW, distCutEdge);
        haloBand *= haloBand;

        // Custom RGB color cooling ramp:
        //   heat = 1.0 -> incandescent white-tinted core of chosen color
        //   heat = 0.55 -> vivid chosen GlowColor
        //   heat = 0.15 -> deep cooling ember of chosen color -> 0.0
        float3 baseCol = GlowColor;
        float3 deepCol = baseCol * 0.42;
        float3 hotCol  = lerp(baseCol, float3(1.0, 0.98, 0.95), 0.72);

        float3 glowCol = lerp(deepCol, baseCol, smoothstep(0.06, 0.58, heat));
        glowCol = lerp(glowCol, hotCol, smoothstep(0.55, 1.0, heat) * coreBand);

        float glowStrength = (coreBand * 1.18 + haloBand * 0.58) * heat;
        rgb += glowCol * glowStrength * winA;
    }

    float outA = winA * input.alpha;
    return float4(rgb * input.alpha, outA);
}
