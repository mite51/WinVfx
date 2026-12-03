// Unified GPU-Instanced Tile Effect Shader
// 5 watertight tile shapes: Square Grid, Perfect Regular Hexagons, Circles, Diamonds,
// and Tetris Tetrominoes (I/O/T/L/J/S/Z).
// 6 behaviors: Thanos Snap, E. Gadd Teleport, Tetris Drop (250px fade), Turbulent Wind,
// 3D Portal Flip, and Shrink/Grow Wave.
// Supports customizable RGB glowing tile edges with cooling time and down to 4px fine tiles.

cbuffer TileParams : register(b0)
{
    float4 WindowRect;   // xy = left, top; zw = right, bottom (monitor-local pixels)
    float4 AnchorRect;   // xy = left, top; zw = right, bottom (monitor-local pixels)
    float2 ScreenSize;   // monitor width, height in pixels
    float  Progress;     // 0.0 = intact flat window, 1.0 = fully transitioned
    float  Time;         // elapsed seconds
    float2 GridSize;     // instanced grid dimensions (cols, rows)
    float  Direction;    // +1.0 = Out (Close/Min), -1.0 = In (Open/Restore)
    float  Intensity;    // 0.40..2.00 motion strength
    float  ShapeId;      // 0=Square, 1=Hex, 2=Circle, 3=Diamond, 4=Tetris
    float  BehaviorId;   // 0=Thanos, 1=EGadd, 2=TetrisDrop, 3=Wind, 4=Flip3D, 5=ShrinkGrow
    float  WaveMode;     // 0=Directional, 1=AllAtOnce, 2=CenterOut, 3=RandomStagger
    float  TileSizePx;   // nominal tile size in pixels (4..140)
    float2 GridOrigin;   // index offset for padded tessellations (0 or -1)
    float2 CoreGrid;     // unpadded visible cols, rows (for Tetris: macroCols, macroRows)
    float3 GlowColor;    // Custom RGB glow color [0..1]
    float  GlowingEdges; // 1.0 = enabled, 0.0 = disabled
    float  GlowSizePx;   // Glow width in pixels (2..28)
    float  GlowCoolTime; // Cooling / settle duration fraction (0.00..0.55)
    float2 Pad0;
};

struct VSIn
{
    float2 quadUv : TEXCOORD0; // [0..1]^2 unit quad corners
    uint   instId : SV_InstanceID;
};

struct VSOut
{
    float4 pos       : SV_POSITION;
    float2 winUv     : TEXCOORD0; // Un-deformed [0..1]^2 window UV
    float2 localPos  : TEXCOORD1; // Tile-local coordinates for SDF / Tetris 4x4 lookup
    float3 worldNorm : TEXCOORD2;
    float  flight    : TEXCOORD3; // 0 = intact flat, >0 = animating
    float  alpha     : TEXCOORD4;
    float  glowAmt   : TEXCOORD5; // Behavior accent energy (E. Gadd / Thanos)
    float  edgeHeat  : TEXCOORD6; // Custom tile edge glow heat (cools to 0 over GlowCoolTime)
    nointerpolation int2 cellCoord : TEXCOORD7;
    nointerpolation float2 tileScalePx : TEXCOORD8;
};

static const float PI = 3.14159265;

// 6 exact 100%-watertight 4x4 Tetris packings (4 connected 4-cell Tetrominoes each: I/O/T/L/J/S/Z)
static const int TETRIS_PACKS[6][16] = {
    { 0, 0, 0, 1,
      2, 0, 1, 1,
      2, 3, 3, 1,
      2, 2, 3, 3 },
    { 0, 0, 0, 0,
      1, 1, 1, 2,
      3, 1, 2, 2,
      3, 3, 3, 2 },
    { 0, 0, 1, 3,
      0, 0, 1, 3,
      2, 1, 1, 3,
      2, 2, 2, 3 },
    { 0, 0, 1, 1,
      2, 0, 0, 1,
      2, 2, 3, 1,
      2, 3, 3, 3 },
    { 0, 0, 0, 1,
      0, 2, 1, 1,
      2, 2, 1, 3,
      2, 3, 3, 3 },
    { 0, 1, 1, 1,
      0, 1, 2, 2,
      0, 3, 2, 2,
      0, 3, 3, 3 }
};

float Smooth01(float x)
{
    x = saturate(x);
    return x * x * (3.0 - 2.0 * x);
}

float Hash21(float2 p)
{
    p = frac(p * float2(127.1, 311.7));
    p += dot(p, p + 34.5);
    return frac(p.x * p.y);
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

int LookupTetrisPiece(int mx, int my, int lx, int ly)
{
    if (lx < 0 || lx > 3 || ly < 0 || ly > 3) return -1;
    float h = Hash21(float2((float)mx * 3.7 + 1.3, (float)my * 5.9 + 2.7));
    int variant = (int)floor(h * 48.0);
    int pack = variant % 6;
    int rot  = (variant / 6) % 4;
    int flip = (variant / 24) % 2;

    int x = flip ? (3 - lx) : lx;
    int y = ly;
    int rx = x, ry = y;
    if (rot == 1)      { rx = 3 - y; ry = x; }
    else if (rot == 2) { rx = 3 - x; ry = 3 - y; }
    else if (rot == 3) { rx = y;     ry = 3 - x; }

    return TETRIS_PACKS[pack][ry * 4 + rx];
}

float2 TetrisPieceCentroid(int mx, int my, int pieceId)
{
    float2 sum = float2(0.0, 0.0);
    float cnt = 0.0;
    [unroll]
    for (int y = 0; y < 4; ++y)
    {
        [unroll]
        for (int x = 0; x < 4; ++x)
        {
            if (LookupTetrisPiece(mx, my, x, y) == pieceId)
            {
                sum += float2((float)x + 0.5, (float)y + 0.5);
                cnt += 1.0;
            }
        }
    }
    return (cnt > 0.5) ? (sum / cnt) : float2(2.0, 2.0);
}

// EXACT Pointy-Top Regular Hexagon SDF (flat-to-flat width = 1.0, apothem r = 0.5, all 6 edges = 1/sqrt(3))
float HexSdf(float2 p, float r)
{
    p = abs(p);
    float c = dot(p, float2(0.5, 0.86602540));
    return max(c, p.x) - r;
}

VSOut VSMain(VSIn input)
{
    VSOut output;

    int shape = (int)round(ShapeId);
    int behavior = (int)round(BehaviorId);
    int waveMode = (int)round(WaveMode);

    uint instCols = max(1u, (uint)round(GridSize.x));
    float2 winSize = max(float2(1.0, 1.0), WindowRect.zw - WindowRect.xy);
    float2 anchorCenter = 0.5 * (AnchorRect.xy + AnchorRect.zw);

    float coreCols = max(1.0, CoreGrid.x);
    float coreRows = max(1.0, CoreGrid.y);
    float2 cellPx = winSize / float2(coreCols, coreRows);

    int gx = 0;
    int gy = 0;
    float2 pivotPx = float2(0.0, 0.0);
    float2 restPx = float2(0.0, 0.0);
    float2 localPos = float2(0.0, 0.0);
    float2 tileScalePx = cellPx;
    int2 cellCoordOut = int2(0, 0);

    if (shape == 1)
    {
        // Perfect Regular Hexagons (pointy-top 2-sublattice grid: row stride = hexW * sqrt(3)/2)
        gx = (int)(input.instId % instCols) + (int)round(GridOrigin.x);
        gy = (int)(input.instId / instCols) + (int)round(GridOrigin.y);
        float hexW = max(4.0, TileSizePx);
        float rowStep = hexW * 0.86602540;
        float xShift = ((gy & 1) != 0) ? 0.5 : 0.0;
        pivotPx = WindowRect.xy + float2(((float)gx + xShift) * hexW, (float)gy * rowStep);
        float2 halfExt = float2(hexW * 0.52, hexW * 0.60);
        restPx = pivotPx + (input.quadUv - 0.5) * 2.0 * halfExt;
        localPos = (restPx - pivotPx) / hexW;
        tileScalePx = float2(hexW, hexW);
        cellCoordOut = int2(gx, gy);
    }
    else if (shape == 3)
    {
        // Interlocking 45-degree Diamonds (2-sublattice checkerboard grid)
        gx = (int)(input.instId % instCols) + (int)round(GridOrigin.x);
        gy = (int)(input.instId / instCols) + (int)round(GridOrigin.y);
        float diaSz = max(4.0, TileSizePx * 1.35);
        float xShift = ((gy & 1) != 0) ? 0.5 : 0.0;
        pivotPx = WindowRect.xy + float2(((float)gx + xShift) * diaSz, (float)gy * (diaSz * 0.5));
        float2 halfExt = float2(diaSz * 0.52, diaSz * 0.52);
        restPx = pivotPx + (input.quadUv - 0.5) * 2.0 * halfExt;
        localPos = (restPx - pivotPx) / diaSz;
        tileScalePx = float2(diaSz, diaSz);
        cellCoordOut = int2(gx, gy);
    }
    else if (shape == 4)
    {
        // Tetris Tetrominoes: instId = macroIdx * 4 + pieceId (4 exact pieces per 4x4 macro-block)
        uint macroIdx = input.instId / 4u;
        int pieceId   = (int)(input.instId % 4u);
        uint mCols = max(1u, (uint)round(CoreGrid.x));
        int mx = (int)(macroIdx % mCols);
        int my = (int)(macroIdx / mCols);
        gx = mx * 4 + pieceId;
        gy = my;

        float blockSz = max(4.0, TileSizePx);
        float macroSz = blockSz * 4.0;
        float2 macroOrigin = WindowRect.xy + float2((float)mx * macroSz, (float)my * macroSz);
        float2 pieceCenter = TetrisPieceCentroid(mx, my, pieceId);
        pivotPx = macroOrigin + pieceCenter * blockSz;
        restPx  = macroOrigin + input.quadUv * macroSz;
        localPos = input.quadUv * 4.0;
        tileScalePx = float2(blockSz, blockSz);
        cellCoordOut = int2(mx + my * 1024, pieceId);
    }
    else
    {
        // Square Grid (0) or Circles (2)
        gx = (int)(input.instId % instCols) + (int)round(GridOrigin.x);
        gy = (int)(input.instId / instCols) + (int)round(GridOrigin.y);
        float2 minUv = float2((float)gx / coreCols, (float)gy / coreRows);
        float2 maxUv = float2((float)(gx + 1) / coreCols, (float)(gy + 1) / coreRows);
        float2 qUv = lerp(minUv, maxUv, input.quadUv);
        pivotPx = WindowRect.xy + (float2((float)gx, (float)gy) + 0.5) * cellPx;
        restPx = WindowRect.xy + qUv * winSize;
        localPos = input.quadUv;
        tileScalePx = cellPx;
        cellCoordOut = int2(gx, gy);
    }

    float2 winUv = (restPx - WindowRect.xy) / winSize;
    float2 normCenter = saturate((pivotPx - WindowRect.xy) / winSize);

    float rnd1 = Hash21(float2((float)gx * 1.37 + 5.1, (float)gy * 2.13 + 3.7));
    float rnd2 = Hash21(float2((float)gy * 3.11 + 11.4, (float)gx * 1.73 + 7.9));
    float rnd3 = Hash21(float2((float)gx * 2.71 + 17.2, (float)gy * 1.91 + 23.1));

    float waveVal = 0.0;
    if (waveMode == 0)      waveVal = saturate(normCenter.x * 0.58 + normCenter.y * 0.42);
    else if (waveMode == 1) waveVal = 0.0;
    else if (waveMode == 2) waveVal = saturate(length((normCenter - 0.5) * 2.0) / 1.42);
    else                    waveVal = rnd1;

    // Reserve [0.00 .. settleZone] for Tile Glow cooling when GlowingEdges & GlowCoolTime are active!
    float rawP = saturate(Progress);
    float settleZone = (GlowingEdges >= 0.5) ? clamp(GlowCoolTime, 0.0, 0.55) : 0.0;
    float moveP = (settleZone > 1e-4)
        ? saturate((rawP - settleZone) / max(0.05, 1.0 - settleZone))
        : rawP;

    float staggerAmt = (waveMode == 1) ? 0.0 : 0.48;
    float delay = waveVal * staggerAmt;
    float span = max(0.25, 1.0 - staggerAmt);
    float localT = saturate((moveP - delay) / span);
    float eased = Smooth01(localT);

    float inten = clamp(Intensity > 0.05 ? Intensity : 1.0, 0.35, 2.5);
    float2 offsetXY = float2(0.0, 0.0);
    float curZ = 0.0;
    float scale = 1.0;
    float3 rotAngles = float3(0.0, 0.0, 0.0);
    float alpha = 1.0;
    float glowAmt = 0.0;
    float edgeHeat = 0.0;

    if (rawP > 1e-4 && GlowingEdges >= 0.5)
    {
        if (settleZone > 1e-4 && rawP <= settleZone)
        {
            // Cooling phase: tiles are locked cleanly in place while glowing seams cool to 0!
            float coolFrac = saturate(rawP / settleZone);
            edgeHeat = pow(coolFrac, 0.72);
        }
        else
        {
            // Active motion phase: hot glowing seams
            edgeHeat = (settleZone > 1e-4) ? 1.0 : smoothstep(0.0, 0.08, max(localT, moveP * 0.6));
        }
    }

    if (moveP > 1e-4)
    {
        if (behavior == 0)
        {
            // THANOS SNAP: disintegrating dust wave drifting up-right & fading into ash
            float thanosWave = saturate(normCenter.x * 0.55 + (1.0 - normCenter.y) * 0.25 + rnd1 * 0.35);
            float tLocal = (waveMode == 1) ? moveP : saturate((moveP - thanosWave * 0.48) / 0.52);
            localT = tLocal;

            float driftX = (90.0 + 210.0 * rnd2) * pow(tLocal, 1.15) * inten;
            float driftY = -(65.0 + 170.0 * rnd3) * pow(tLocal, 1.10) * inten + sin(tLocal * 9.0 + rnd1 * 6.28) * 18.0 * tLocal;
            offsetXY = float2(driftX, driftY);
            curZ = -sin(tLocal * PI) * (50.0 + 90.0 * rnd1) * inten;
            scale = lerp(1.0, 0.12, pow(tLocal, 0.95));
            rotAngles = float3((rnd1 - 0.5) * 3.2, (rnd2 - 0.5) * 3.8, (rnd3 - 0.5) * 4.5) * tLocal * inten;
            alpha = 1.0 - Smooth01((tLocal - 0.48) / 0.52);
            glowAmt = sin(saturate(tLocal * 2.5) * PI) * 0.65;
        }
        else if (behavior == 1)
        {
            // E. GADD TELEPORT (Luigi's Mansion Pixelator!)
            float egWave = (waveMode == 1) ? 0.0 : saturate((1.0 - normCenter.y) * 0.42 + abs(normCenter.x - 0.5) * 0.25 + rnd1 * 0.18);
            float tLocal = saturate((moveP - egWave * 0.38) / 0.62);
            localT = tLocal;

            float flashT = saturate(tLocal / 0.30);
            float zipT = Smooth01(saturate((tLocal - 0.22) / 0.78));
            float2 toAnc = anchorCenter - pivotPx;
            float horizPull = Smooth01(saturate(zipT * 1.35));
            float vertPull = zipT * zipT;
            offsetXY = float2(toAnc.x * horizPull, toAnc.y * vertPull);
            curZ = -sin(zipT * PI) * 75.0 * inten;
            scale = lerp(1.0, 0.72, Smooth01(flashT)) * lerp(1.0, 0.18, zipT);
            glowAmt = saturate(sin(flashT * PI) * 1.15 + zipT * 0.85);
            alpha = 1.0 - Smooth01((tLocal - 0.78) / 0.22);
        }
        else if (behavior == 2)
        {
            // TETRIS DROP: fades cleanly over 250px (scaled by Intensity)!
            // Open/Restore (Direction < 0): falls down from 250px above, bottom rows landing first.
            // Close/Minimize (Direction > 0): bottom rows drop out first over 250px downward.
            float rowOrder = (Direction < 0.0) ? normCenter.y : (1.0 - normCenter.y);
            float tDelay = (waveMode == 1) ? 0.0 : saturate(rowOrder * 0.50 + rnd1 * 0.12);
            float tLocal = saturate((moveP - tDelay) / max(0.32, 1.0 - tDelay));
            localT = tLocal;

            float dropDist = 250.0 * inten;
            float fallCurve = pow(tLocal, 1.32);
            float distPx = dropDist * fallCurve;
            float dirY = (Direction < 0.0) ? -1.0 : 1.0;
            offsetXY = float2(0.0, dirY * distPx);

            // Snappy arcade 90-degree Tetris click-rotation mid-drop on ~55% of pieces
            if (rnd2 > 0.45)
            {
                float spinSign = (rnd3 > 0.5) ? 1.0 : -1.0;
                float snapT = Smooth01(saturate((tLocal - 0.12) / 0.30));
                rotAngles = float3(0.0, 0.0, spinSign * (PI * 0.5) * snapT);
            }
            // Smooth fade-out strictly over the 250px drop distance
            alpha = 1.0 - Smooth01((distPx / max(1.0, dropDist) - 0.06) / 0.94);
        }
        else if (behavior == 3)
        {
            // TURBULENT WIND
            float gustT = Smooth01(localT);
            float windAngle = sin(normCenter.y * 5.0 + Time * 4.5 + rnd1 * 3.0) * 0.45;
            float speed = (460.0 + 360.0 * rnd2) * inten;
            float swirlY = sin(localT * 7.5 + rnd1 * 6.28) * 95.0 * inten * localT;
            offsetXY = float2(cos(windAngle) * speed * pow(localT, 1.15),
                              sin(windAngle) * speed * pow(localT, 1.15) + swirlY - 80.0 * localT * inten);
            curZ = -sin(localT * PI) * (120.0 + 180.0 * rnd3) * inten;
            scale = lerp(1.0, 0.55, gustT * gustT);
            rotAngles = float3((rnd1 - 0.5) * 7.5, (rnd2 - 0.5) * 8.0, (rnd3 - 0.5) * 6.5) * localT * inten;
            alpha = 1.0 - Smooth01((localT - 0.65) / 0.35);
        }
        else if (behavior == 4)
        {
            // 3D FLIP (Portal / VoidChicken XtdXR2 style!)
            float flipAngle = eased * PI * (Direction >= 0.0 ? 1.0 : -1.0);
            rotAngles = float3(0.0, flipAngle, 0.0);
            curZ = -sin(eased * PI) * 28.0 * inten;
            alpha = 1.0 - Smooth01((localT - 0.48) / 0.16);
        }
        else
        {
            // SHRINK / GROW WAVE
            scale = max(0.0, 1.0 - eased);
            alpha = 1.0 - Smooth01((localT - 0.82) / 0.18);
        }
    }

    float3 local3 = float3(restPx - pivotPx, 0.0) * scale;
    float3 rotLocal = RotateEuler(local3, rotAngles);
    float3 rotNorm = normalize(RotateEuler(float3(0.0, 0.0, -1.0), rotAngles));
    float3 worldPos = float3(pivotPx + offsetXY, curZ) + rotLocal;

    float camZ = 1400.0;
    float2 screenCenter = ScreenSize * 0.5;
    float persp = camZ / max(160.0, camZ + worldPos.z);
    float2 projPx = screenCenter + (worldPos.xy - screenCenter) * persp;

    float ndcX = (projPx.x / ScreenSize.x) * 2.0 - 1.0;
    float ndcY = 1.0 - (projPx.y / ScreenSize.y) * 2.0;
    float ndcZ = saturate((worldPos.z + 700.0) / 1800.0);

    output.pos = float4(ndcX, ndcY, ndcZ, 1.0);
    output.winUv = winUv;
    output.localPos = localPos;
    output.worldNorm = rotNorm;
    output.flight = localT;
    output.alpha = alpha;
    output.glowAmt = glowAmt;
    output.edgeHeat = edgeHeat;
    output.cellCoord = cellCoordOut;
    output.tileScalePx = tileScalePx;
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

    int shape = (int)round(ShapeId);
    int behavior = (int)round(BehaviorId);

    float edgeAlpha = 1.0;
    float edgeDistPx = 1e4;
    float innerBevel = 0.0;

    if (shape == 1)
    {
        // Perfect Regular Hexagon exact clip
        float d = HexSdf(input.localPos, 0.5);
        if (d > 0.0) discard;
        edgeDistPx = (-d) * input.tileScalePx.x;
        if (input.flight > 1e-3)
        {
            edgeAlpha = smoothstep(0.0, 1.1, edgeDistPx);
        }
    }
    else if (shape == 2)
    {
        // Circle: exact full square at flight == 0 -> crisp circle as it animates
        float2 q = (input.localPos - 0.5) * 2.0;
        float boxD = max(abs(q.x), abs(q.y)) - 1.0;
        float cirD = length(q) - 1.0;
        float morph = smoothstep(0.0, 0.14, input.flight);
        float d = lerp(boxD, cirD, morph);
        if (d > 0.0) discard;
        edgeDistPx = (-d) * 0.5 * min(input.tileScalePx.x, input.tileScalePx.y);
        if (morph > 1e-3)
        {
            edgeAlpha = smoothstep(0.0, 1.2, edgeDistPx);
        }
    }
    else if (shape == 3)
    {
        // Interlocking 45-degree Diamond exact clip
        float d = abs(input.localPos.x) + abs(input.localPos.y) - 0.5;
        if (d > 0.0) discard;
        edgeDistPx = (-d) * input.tileScalePx.x * 0.70710678;
        if (input.flight > 1e-3)
        {
            edgeAlpha = smoothstep(0.0, 1.1, edgeDistPx);
        }
    }
    else if (shape == 4)
    {
        // Tetris Tetromino exact lookup inside 4x4 macro-block
        int mx = input.cellCoord.x % 1024;
        int my = input.cellCoord.x / 1024;
        int myPiece = input.cellCoord.y;

        int lx = clamp((int)floor(input.localPos.x), 0, 3);
        int ly = clamp((int)floor(input.localPos.y), 0, 3);
        if (LookupTetrisPiece(mx, my, lx, ly) != myPiece)
        {
            discard;
        }

        float2 subF = frac(input.localPos);
        float blockPx = input.tileScalePx.x;
        float dL = (LookupTetrisPiece(mx, my, lx - 1, ly) == myPiece) ? 1e4 : (subF.x * blockPx);
        float dR = (LookupTetrisPiece(mx, my, lx + 1, ly) == myPiece) ? 1e4 : ((1.0 - subF.x) * blockPx);
        float dT = (LookupTetrisPiece(mx, my, lx, ly - 1) == myPiece) ? 1e4 : (subF.y * blockPx);
        float dB = (LookupTetrisPiece(mx, my, lx, ly + 1) == myPiece) ? 1e4 : ((1.0 - subF.y) * blockPx);
        edgeDistPx = min(min(dL, dR), min(dT, dB));

        float subEdgePx = min(min(subF.x, 1.0 - subF.x), min(subF.y, 1.0 - subF.y)) * blockPx;
        innerBevel = (1.0 - smoothstep(0.0, 1.8, subEdgePx)) * smoothstep(0.0, 0.14, input.flight);
    }
    else
    {
        // Square Grid exact perimeter distance in pixels
        float2 distPx2 = min(input.localPos, 1.0 - input.localPos) * input.tileScalePx;
        edgeDistPx = min(distPx2.x, distPx2.y);
    }

    float4 col = WindowTex.Sample(LinearSmp, input.winUv);
    if (Progress <= 1e-4)
    {
        return col;
    }

    float3 n = normalize(input.worldNorm);
    bool backFace = (n.z > 0.0);
    if (backFace) n = -n;

    float3 lightDir = normalize(float3(-0.30, -0.50, -0.82));
    float shade = lerp(1.0, lerp(0.76, 1.12, saturate(dot(n, lightDir))), smoothstep(0.0, 0.25, input.flight));
    float3 rgb = col.rgb * shade;
    float winA = saturate(col.a);

    if (innerBevel > 1e-3)
    {
        rgb += float3(0.85, 0.92, 1.0) * (innerBevel * 0.18 * winA);
    }

    if (behavior == 1 && input.glowAmt > 1e-3)
    {
        float3 egCol = float3(0.18, 1.0, 0.62);
        float rim = (1.0 - smoothstep(0.0, 3.0, edgeDistPx)) * smoothstep(0.0, 0.12, input.flight);
        rgb = lerp(rgb, egCol * winA * 1.25, saturate(input.glowAmt * 0.65 + rim * 0.55));
    }
    else if (behavior == 0 && input.glowAmt > 1e-3)
    {
        float lum = dot(rgb, float3(0.299, 0.587, 0.114));
        float3 ash = float3(lum * 0.55, lum * 0.48, lum * 0.40);
        rgb = lerp(rgb, ash, saturate(input.flight * 0.78));
    }
    else if (behavior == 4 && backFace)
    {
        rgb = lerp(rgb, float3(0.16, 0.24, 0.34) * winA, 0.65);
    }

    // Customizable RGB Glowing Tile Edges with cooling ramp over GlowCoolTime
    if (GlowingEdges >= 0.5 && input.edgeHeat > 1e-3)
    {
        float heat = saturate(input.edgeHeat);
        float gSize = clamp(GlowSizePx > 1.0 ? GlowSizePx : 6.0, 1.5, 32.0);
        float coreW = max(1.0, gSize * 0.30);
        float haloW = gSize * lerp(0.55, 1.0, heat);

        float core = 1.0 - smoothstep(0.0, coreW, edgeDistPx);
        float halo = 1.0 - smoothstep(0.0, haloW, edgeDistPx);
        halo *= halo;

        float3 deepCol = GlowColor * 0.42;
        float3 hotCol  = lerp(GlowColor, float3(1.0, 0.98, 0.95), 0.68);
        float3 gCol = lerp(deepCol, GlowColor, smoothstep(0.06, 0.58, heat));
        gCol = lerp(gCol, hotCol, smoothstep(0.55, 1.0, heat) * core);

        rgb += gCol * ((core * 1.08 + halo * 0.52) * heat * winA);
    }
    else if (input.flight > 1e-3)
    {
        float rim = (1.0 - smoothstep(0.0, 2.2, edgeDistPx)) * smoothstep(0.0, 0.12, input.flight);
        rgb += float3(0.85, 0.94, 1.0) * (rim * 0.22 * winA);
    }

    float finalAlpha = input.alpha * edgeAlpha;
    float outA = winA * finalAlpha;
    return float4(rgb * finalAlpha, outA);
}
