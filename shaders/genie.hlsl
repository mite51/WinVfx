cbuffer GenieParams : register(b0)
{
    float4 WindowRect;   // xy = left, top; zw = right, bottom (monitor-local pixels)
    float4 AnchorRect;   // xy = left, top; zw = right, bottom (monitor-local pixels)
    float2 ScreenSize;   // monitor width, height in pixels
    float  Progress;     // 0.0 = full window, 1.0 = sucked into anchor icon
    float  Time;         // elapsed seconds
    float  PinchPhase;   // 0.30..0.85 funnel pinch timing (default 0.55)
    float  Sheen;        // 0.00..0.35 specular fold highlight (default 0.12)
    float2 Pad0;
};

struct VSIn
{
    float2 uv : TEXCOORD0; // [0..1] grid coordinates across window
};

struct VSOut
{
    float4 pos       : SV_POSITION;
    float2 uv        : TEXCOORD0;
    float  bendAmt   : TEXCOORD1;
    float  alphaMask : TEXCOORD2;
};

float SmoothStep01(float x)
{
    x = saturate(x);
    return x * x * (3.0 - 2.0 * x);
}

// Smooth S-curve used for the macOS-style Genie funnel edges
float SCurve(float y)
{
    y = saturate(y);
    return 0.5 - 0.5 * cos(y * 3.14159265);
}

VSOut VSMain(VSIn input)
{
    VSOut output;

    float u = input.uv.x;
    float v = input.uv.y; // 0 = top of window, 1 = bottom of window

    float winL = WindowRect.x;
    float winT = WindowRect.y;
    float winR = WindowRect.z;
    float winB = WindowRect.w;

    float ancL = AnchorRect.x;
    float ancT = AnchorRect.y;
    float ancR = AnchorRect.z;
    float ancB = AnchorRect.w;

    // Two-stage Genie progress:
    // Stage 1 (0.0 -> PinchPhase): funnel/pinch edges toward the icon
    // Stage 2 (0.18 -> 1.0): slide the window smoothly into the icon
    float pinchP = SmoothStep01(Progress / max(0.25, PinchPhase));
    float slideP = SmoothStep01((Progress - 0.18) / 0.82);

    float baseY = lerp(winT, winB, v);
    float targetY = lerp(ancT, ancB, v);
    float y = lerp(baseY, targetY, slideP);

    // Handle anchor below window (normal taskbar) OR anchor above window (top icon/desktop)
    float winCy = 0.5 * (winT + winB);
    float ancCy = 0.5 * (ancT + ancB);
    float corridorT = 0.0;
    if (ancCy >= winCy)
    {
        float span = max(1.0, ancB - winT);
        corridorT = saturate((y - winT) / span);
    }
    else
    {
        float span = max(1.0, winB - ancT);
        corridorT = saturate((winB - y) / span);
    }

    // S-curve funnel width narrows smoothly as vertices approach the anchor icon
    float curve = SCurve(corridorT) * pinchP;

    float edgeL = lerp(winL, ancL, curve);
    float edgeR = lerp(winR, ancR, curve);
    float x = lerp(edgeL, edgeR, u);

    // Curvature approximation for subtle plastic sheen in pixel shader
    float bend = sin(corridorT * 3.14159265) * pinchP * (1.0 - slideP * 0.5);

    // Convert pixel coordinates to NDC (-1..+1, Y up)
    float ndcX = (x / ScreenSize.x) * 2.0 - 1.0;
    float ndcY = 1.0 - (y / ScreenSize.y) * 2.0;

    output.pos = float4(ndcX, ndcY, 0.0, 1.0);
    output.uv = input.uv;
    output.bendAmt = bend;
    output.alphaMask = 1.0 - SmoothStep01((Progress - 0.88) / 0.12);
    return output;
}

Texture2D    WindowTex : register(t0);
SamplerState LinearSmp : register(s0);

float4 PSMain(VSOut input) : SV_TARGET
{
    float4 col = WindowTex.Sample(LinearSmp, input.uv);

    // Subtle specular highlight along the curved plastic fold
    float edgeSpec = pow(saturate(1.0 - abs(input.uv.x * 2.0 - 1.0)), 2.5);
    float sheen = input.bendAmt * edgeSpec * Sheen;

    // Premultiplied alpha output for DirectComposition (DXGI_ALPHA_MODE_PREMULTIPLIED)
    float outA = saturate(col.a) * input.alphaMask;
    float3 outRgb = (col.rgb + sheen * col.a) * input.alphaMask;
    return float4(outRgb, outA);
}
