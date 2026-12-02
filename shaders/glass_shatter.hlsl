cbuffer ShatterParams : register(b0)
{
    float4 WindowRect;   // xy = left, top; zw = right, bottom (monitor-local pixels)
    float4 AnchorRect;   // xy = left, top; zw = right, bottom (monitor-local pixels)
    float2 ScreenSize;   // monitor width, height in pixels
    float  Progress;     // 0.0 = intact flat window, 1.0 = shattered / dissolved
    float  Time;         // elapsed seconds
    float2 GridSize;     // Voronoi cols, rows (e.g., 14 x 10)
    float  Direction;    // +1.0 = Out (shatter/close/min), -1.0 = In (assemble/open/restore)
    float  Spread;       // Explosion / gravity spread multiplier (default 1.0)
};

struct VSIn
{
    float2 quadUv : TEXCOORD0; // [0..1]^2 unit quad corners
    uint   instId : SV_InstanceID;
};

struct VSOut
{
    float4 pos       : SV_POSITION;
    float2 winUv     : TEXCOORD0; // Un-deformed [0..1]^2 window UV for exact Voronoi & texture lookup
    float3 worldNorm : TEXCOORD1;
    float  flight    : TEXCOORD2; // 0 = intact flat, >0 = in flight
    float  alpha     : TEXCOORD3;
    nointerpolation uint2 cellId : TEXCOORD4;
};

float Hash21(float2 p)
{
    p = frac(p * float2(127.1, 311.7));
    p += dot(p, p + 34.5);
    return frac(p.x * p.y);
}

float2 Hash22(float2 p)
{
    float n1 = Hash21(p);
    float n2 = Hash21(p + float2(19.37, 47.13));
    return float2(n1, n2);
}

// Deterministic jittered Voronoi seed in grid space [0..cols] x [0..rows]
float2 VoronoiSeedGrid(int2 cell)
{
    float2 rnd = Hash22(float2(cell));
    return float2(cell) + 0.14 + 0.72 * rnd;
}

float Smooth01(float x)
{
    x = saturate(x);
    return x * x * (3.0 - 2.0 * x);
}

float3 RotateEuler(float3 p, float3 a)
{
    float cx = cos(a.x), sx = sin(a.x);
    float cy = cos(a.y), sy = sin(a.y);
    float cz = cos(a.z), sz = sin(a.z);

    p = float3(p.x, p.y * cx - p.z * sx, p.y * sx + p.z * cx);
    p = float3(p.x * cy + p.z * sy, p.y, -p.x * sy + p.z * cy);
    p = float3(p.x * cz - p.y * sz, p.x * sz + p.y * cz, p.z);
    return p;
}

VSOut VSMain(VSIn input)
{
    VSOut output;

    uint cols = max(1u, (uint)GridSize.x);
    uint rows = max(1u, (uint)GridSize.y);
    uint gx = input.instId % cols;
    uint gy = input.instId / cols;

    float2 gridF = float2((float)cols, (float)rows);

    // Oversized 3x3 cell bounding quad clamped to [0..1]^2 guarantees full Voronoi polygon coverage
    float2 minUv = saturate((float2((float)gx, (float)gy) - 1.05) / gridF);
    float2 maxUv = saturate((float2((float)gx, (float)gy) + 2.05) / gridF);
    float2 winUv = lerp(minUv, maxUv, input.quadUv);

    float2 seedUv = VoronoiSeedGrid(int2((int)gx, (int)gy)) / gridF;
    float2 winSize = max(float2(1.0, 1.0), WindowRect.zw - WindowRect.xy);
    float2 pivotPx = WindowRect.xy + seedUv * winSize;
    float2 restPx  = WindowRect.xy + winUv * winSize;
    float3 localPos = float3(restPx - pivotPx, 0.0);

    float2 winCenter = 0.5 * (WindowRect.xy + WindowRect.zw);
    float2 anchorCenter = 0.5 * (AnchorRect.xy + AnchorRect.zw);

    float rnd1 = Hash21(float2((float)gx * 1.3 + 5.1, (float)gy * 2.1 + 3.7));
    float rnd2 = Hash21(float2((float)gy * 3.1 + 11.4, (float)gx * 1.7 + 7.9));
    float rnd3 = Hash21(float2((float)gx * 2.7 + 17.2, (float)gy * 1.9 + 23.1));

    // Radial fracture propagation wave from center (Out) or anchor-nearest side (In)
    float2 waveOrigin = (Direction > 0.0) ? lerp(winCenter, anchorCenter, 0.15) : anchorCenter;
    float maxDist = length(winSize) + 1.0;
    float distFromOrigin = length(pivotPx - waveOrigin);
    float minDistApprox = max(0.0, length(winCenter - waveOrigin) - 0.5 * maxDist);
    float wave = saturate((distFromOrigin - minDistApprox) / maxDist);

    float delay = lerp(wave, rnd1, 0.30) * 0.28;
    float span = 0.72;
    float localT = saturate((Progress - delay) / span);
    float eased = Smooth01(localT);

    // Subtle crack-opening impulse followed by dynamic 3D shatter / reassembly
    float2 radialVec = pivotPx - winCenter;
    float radialLen = max(1.0, length(radialVec));
    float2 radialDir = radialVec / radialLen;

    float2 offsetXY = float2(0.0, 0.0);
    float curZ = 0.0;
    float scale = 1.0;
    float3 rotAngles = float3(0.0, 0.0, 0.0);

    if (Direction > 0.0)
    {
        // Close / Minimize: Explosive crystalline glass burst + gravity tumble
        float sp = max(0.3, Spread);
        float burst = pow(localT, 0.85) * (95.0 + 170.0 * rnd2) * sp;
        float gravityDrop = (localT * localT) * (340.0 + 260.0 * rnd3) * sp;
        float2 toAnchor = (anchorCenter - pivotPx) * (eased * eased * 0.28);
        offsetXY = radialDir * burst + float2(0.0, gravityDrop) + toAnchor;
        curZ = (-sin(localT * 3.14159265) * (90.0 + 180.0 * rnd1) + localT * localT * (140.0 * (rnd2 - 0.35))) * sp;
        scale = lerp(1.0, 0.52, eased * eased);
        rotAngles = float3(
            (rnd1 - 0.5) * 5.2,
            (rnd2 - 0.5) * 5.8,
            (rnd3 - 0.5) * 4.2
        ) * (localT * 1.15 * sp);
    }
    else
    {
        // Open / Restore: Glass shards stream in from anchor & magnetically snap into place
        float2 anchorSpread = (float2(rnd2, rnd3) - 0.5) * float2(140.0, 90.0);
        float2 travel = (anchorCenter + anchorSpread) - pivotPx;
        float2 perp = float2(-travel.y, travel.x) / max(1.0, length(travel));
        float arc = sin(eased * 3.14159265);
        float swirl = ((rnd1 > 0.5) ? 1.0 : -1.0) * min(160.0, length(travel) * 0.22) * (0.4 + 0.6 * rnd2);
        offsetXY = travel * eased + perp * (swirl * arc);
        curZ = -arc * (120.0 + 160.0 * rnd3);
        scale = lerp(1.0, 0.25, eased * eased);
        rotAngles = float3(
            (rnd1 - 0.5) * 5.6,
            (rnd2 - 0.5) * 5.6,
            (rnd3 - 0.5) * 4.4
        ) * (eased * (1.0 + 0.25 * arc));
    }

    float3 scaledLocal = localPos * scale;
    float3 rotLocal = RotateEuler(scaledLocal, rotAngles);
    float3 rotNorm = normalize(RotateEuler(float3(0.0, 0.0, -1.0), rotAngles));
    float3 worldPos = float3(pivotPx + offsetXY, curZ) + rotLocal;

    // Exact screen-plane perspective projection (z = 0 => exact 1:1 pixel alignment!)
    float camZ = 1400.0;
    float2 screenCenter = ScreenSize * 0.5;
    float persp = camZ / max(140.0, camZ + worldPos.z);
    float2 projPx = screenCenter + (worldPos.xy - screenCenter) * persp;

    float ndcX = (projPx.x / ScreenSize.x) * 2.0 - 1.0;
    float ndcY = 1.0 - (projPx.y / ScreenSize.y) * 2.0;
    float ndcZ = saturate((worldPos.z + 700.0) / 1800.0);

    output.pos = float4(ndcX, ndcY, ndcZ, 1.0);
    output.winUv = winUv;
    output.worldNorm = rotNorm;
    output.flight = localT;
    output.alpha = 1.0 - Smooth01((localT - 0.68) / 0.32);
    output.cellId = uint2(gx, gy);
    return output;
}

Texture2D    WindowTex : register(t0);
SamplerState LinearSmp : register(s0);

float4 PSMain(VSOut input) : SV_TARGET
{
    int cols = max(1, (int)GridSize.x);
    int rows = max(1, (int)GridSize.y);
    int2 myCell = int2(input.cellId);

    float2 winSize = max(float2(1.0, 1.0), WindowRect.zw - WindowRect.xy);
    float2 cellPx = winSize / float2((float)cols, (float)rows);
    float normScale = 1.0 / max(1.0, min(cellPx.x, cellPx.y));
    float2 pGrid = input.winUv * float2((float)cols, (float)rows);

    // Exact 3x3 Voronoi test in isotropic pixel-scaled space:
    // Guarantees watertight, zero-overlap polygonal glass shards!
    float bestD = 1e9;
    float secondD = 1e9;
    int2 bestCell = int2(-1, -1);

    [unroll]
    for (int dy = -1; dy <= 1; ++dy)
    {
        int ny = myCell.y + dy;
        if (ny < 0 || ny >= rows) continue;

        [unroll]
        for (int dx = -1; dx <= 1; ++dx)
        {
            int nx = myCell.x + dx;
            if (nx < 0 || nx >= cols) continue;

            float2 s = VoronoiSeedGrid(int2(nx, ny));
            float2 diffPx = (pGrid - s) * cellPx * normScale;
            float d = length(diffPx);

            if (d < bestD)
            {
                secondD = bestD;
                bestD = d;
                bestCell = int2(nx, ny);
            }
            else if (d < secondD)
            {
                secondD = d;
            }
        }
    }

    if (bestCell.x != myCell.x || bestCell.y != myCell.y)
    {
        discard;
    }

    float4 col = WindowTex.Sample(LinearSmp, input.winUv);

    // Sharp crystalline fracture edge & specular glass gleam (strictly 0 when flat at rest!)
    float edgeDist = max(0.0, 0.5 * (secondD - bestD));
    float crackMask = smoothstep(0.0, 0.06, input.flight);
    float bevel = (1.0 - smoothstep(0.0, 0.048, edgeDist)) * crackMask;

    // Two-sided normal so tumbling glass shards catch overhead & side specular glints
    float3 n = normalize(input.worldNorm);
    if (n.z > 0.0) n = -n;

    float3 lightDir1 = normalize(float3(-0.35, -0.55, -0.75));
    float3 lightDir2 = normalize(float3(0.55, 0.30, -0.78));
    float spec1 = pow(saturate(dot(n, lightDir1)), 12.0);
    float spec2 = pow(saturate(dot(n, lightDir2)), 8.0);
    float faceShade = lerp(1.0, lerp(0.84, 1.12, saturate(dot(n, lightDir1))), saturate(input.flight * 2.0));

    float3 glassTint = float3(0.82, 0.94, 1.0);
    float3 shardRgb = col.rgb * faceShade;
    // Crisp bright crystalline rim + tumbling glass reflection flash
    float glint = (spec1 * 0.42 + spec2 * 0.22) * saturate(input.flight * 2.4);
    shardRgb += glassTint * (bevel * 0.52 + glint) * col.a;

    float outA = saturate(col.a) * input.alpha;
    return float4(shardRgb * input.alpha, outA);
}
