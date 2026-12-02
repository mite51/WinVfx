cbuffer MorphParams : register(b0)
{
    float4 StartRect;    // xy = left, top; zw = right, bottom (monitor-local pixels)
    float4 EndRect;      // xy = left, top; zw = right, bottom (monitor-local pixels)
    float2 ScreenSize;   // monitor width, height in pixels
    float  Progress;     // 0.0 = StartRect (BeforeTex), 1.0 = EndRect (AfterTex)
    float  HasAfterTex;  // 1.0 if AfterTex is valid, 0.0 to render StartTex only
    float2 TexSize;      // source texture width, height in pixels
    float  DpiScale;     // per-window DPI / 96.0
    float  Overshoot;    // Spring settle overshoot (default 0.012)
};

struct VSIn
{
    float2 uv : TEXCOORD0;
};

struct VSOut
{
    float4 pos     : SV_POSITION;
    float2 uv      : TEXCOORD0; // [0..1] across current animated rect
    float2 curSize : TEXCOORD1; // current animated rect width, height in pixels
    float  blend   : TEXCOORD2;
};

// Smooth cubic ease-out with subtle crisp settle (no wavy edge distortion)
float SpringEase(float t)
{
    t = saturate(t);
    float inv = 1.0 - t;
    float base = 1.0 - inv * inv * inv;
    float overshoot = sin(t * 3.14159265) * Overshoot * (1.0 - t);
    return base + overshoot;
}

VSOut VSMain(VSIn input)
{
    VSOut output;

    float e = SpringEase(Progress);
    float4 curRect = lerp(StartRect, EndRect, e);
    float curW = max(1.0, curRect.z - curRect.x);
    float curH = max(1.0, curRect.w - curRect.y);

    float x = lerp(curRect.x, curRect.z, input.uv.x);
    float y = lerp(curRect.y, curRect.w, input.uv.y);

    float ndcX = (x / ScreenSize.x) * 2.0 - 1.0;
    float ndcY = 1.0 - (y / ScreenSize.y) * 2.0;

    output.pos = float4(ndcX, ndcY, 0.0, 1.0);
    output.uv = input.uv;
    output.curSize = float2(curW, curH);
    output.blend = saturate(Progress * Progress * (3.0 - 2.0 * Progress));
    return output;
}

// 1D 3-slice mapping: preserves exact 1:1 pixel scale inside [0..m0] and [len-m1..len],
// stretching only the middle span! Exact identity when curLen == texLen.
float MapAxis9Slice(float p, float curLen, float texLen, float marginStart, float marginEnd)
{
    float minLen = min(curLen, texLen);
    float m0 = min(marginStart, minLen * 0.45);
    float m1 = min(marginEnd, minLen * 0.45);

    float texPx;
    if (p < m0)
    {
        texPx = p;
    }
    else if (p > curLen - m1)
    {
        texPx = texLen - (curLen - p);
    }
    else
    {
        float midCur = max(1.0, curLen - m0 - m1);
        float midT = saturate((p - m0) / midCur);
        texPx = lerp(m0, texLen - m1, midT);
    }
    return saturate(texPx / max(1.0, texLen));
}

Texture2D    BeforeTex : register(t0);
Texture2D    AfterTex  : register(t1);
SamplerState LinearSmp : register(s0);

float4 PSMain(VSOut input) : SV_TARGET
{
    float curW = input.curSize.x;
    float curH = input.curSize.y;
    float texW = max(1.0, TexSize.x);
    float texH = max(1.0, TexSize.y);
    float s = max(1.0, DpiScale);

    float px = input.uv.x * curW;
    float py = input.uv.y * curH;

    // Preserve exact 1:1 DPI-scaled window chrome heights:
    // Top titlebar (~36px) & Bottom status bar (~28px) stay razor-sharp without scaling/popping!
    float topBar = 36.0 * s;
    float botBar = 28.0 * s;

    float v = MapAxis9Slice(py, curH, texH, topBar, botBar);

    float minH = min(curH, texH);
    float effTop = min(topBar, minH * 0.45);
    float effBot = min(botBar, minH * 0.45);

    float u;
    if (py < effTop)
    {
        // Titlebar band: keep app icon/title (left) and Min/Max/Close buttons (right) at 1:1 scale!
        u = MapAxis9Slice(px, curW, texW, 130.0 * s, 148.0 * s);
    }
    else if (py > curH - effBot)
    {
        // Status bar band: keep left/right status bar labels at 1:1 scale!
        u = MapAxis9Slice(px, curW, texW, 160.0 * s, 160.0 * s);
    }
    else
    {
        // Client body: keep crisp window edges & right scrollbar at 1:1 scale
        u = MapAxis9Slice(px, curW, texW, 16.0 * s, 18.0 * s);
    }

    float4 c0 = BeforeTex.Sample(LinearSmp, float2(u, v));
    float4 c1 = AfterTex.Sample(LinearSmp, input.uv);
    float b = input.blend * HasAfterTex;
    return lerp(c0, c1, b);
}
