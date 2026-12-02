cbuffer VoxelParams : register(b0)
{
    float4 WindowRect;   // xy = left, top; zw = right, bottom (monitor-local pixels)
    float4 AnchorRect;   // xy = left, top; zw = right, bottom (monitor-local pixels)
    float2 ScreenSize;   // monitor width, height in pixels
    float  Progress;     // 0.0 = assembled flat window, 1.0 = collapsed into anchor icon
    float  Time;         // elapsed seconds
    float2 GridSize;     // cols, rows
    float  SwirlAmount;  // lateral arc swirl multiplier
    float  Direction;    // +1.0 = Out (dissolve to icon), -1.0 = In (assemble from icon)
};

struct VSIn
{
    float3 pos    : POSITION;    // Unit cube [-0.5 .. +0.5]^3
    float3 normal : NORMAL;      // Cube face normal
    float2 faceUv : TEXCOORD0;   // [0..1] within the face
    uint   instId : SV_InstanceID;
};

struct VSOut
{
    float4 pos       : SV_POSITION;
    float2 texUv     : TEXCOORD0;
    float3 worldNorm : TEXCOORD1;
    float  flight    : TEXCOORD2; // 0 = locked in plane, 1 = mid-flight
    float  alpha     : TEXCOORD3;
    float  isFront   : TEXCOORD4;
};

float Hash21(float2 p)
{
    p = frac(p * float2(123.34, 456.21));
    p += dot(p, p + 45.32);
    return frac(p.x * p.y);
}

float Smooth01(float x)
{
    x = saturate(x);
    return x * x * (3.0 - 2.0 * x);
}

float3 RotateEuler(float3 p, float3 angles)
{
    float cx = cos(angles.x), sx = sin(angles.x);
    float cy = cos(angles.y), sy = sin(angles.y);
    float cz = cos(angles.z), sz = sin(angles.z);

    // X
    p = float3(p.x, p.y * cx - p.z * sx, p.y * sx + p.z * cx);
    // Y
    p = float3(p.x * cy + p.z * sy, p.y, -p.x * sy + p.z * cy);
    // Z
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

    float winW = max(1.0, WindowRect.z - WindowRect.x);
    float winH = max(1.0, WindowRect.w - WindowRect.y);
    float cellW = winW / (float)cols;
    float cellH = winH / (float)rows;

    // Rest center of this voxel in monitor-local pixel coordinates (z = 0 exact plane)
    float2 restCenter = float2(
        WindowRect.x + ((float)gx + 0.5) * cellW,
        WindowRect.y + ((float)gy + 0.5) * cellH
    );

    float2 anchorCenter = 0.5 * (AnchorRect.xy + AnchorRect.zw);
    float2 anchorSize = max(float2(12.0, 12.0), AnchorRect.zw - AnchorRect.xy);

    // Compute normalized distance wave from the anchor icon so closer chunks lead
    float2 winCenter = 0.5 * (WindowRect.xy + WindowRect.zw);
    float maxDist = length(float2(winW, winH)) + 1.0;
    float distToAnchor = length(restCenter - anchorCenter);
    float minDistApprox = max(0.0, length(winCenter - anchorCenter) - 0.5 * maxDist);
    float wave = saturate((distToAnchor - minDistApprox) / maxDist);

    float rnd1 = Hash21(float2((float)gx, (float)gy));
    float rnd2 = Hash21(float2((float)gy + 19.3, (float)gx + 7.1));
    float rnd3 = Hash21(float2((float)gx * 1.7 + 3.1, (float)gy * 2.3 + 11.7));

    // Stagger each voxel so chunks stream in/out smoothly rather than moving as a rigid block
    float delay = lerp(wave, rnd1, 0.28) * 0.44;
    float span = 0.56;
    float localT = saturate((Progress - delay) / span);
    float eased = Smooth01(localT);

    // Mid-flight arc intensity (0 at rest and 0 at anchor, 1 at peak flight)
    float arc = sin(eased * 3.14159265);

    // Target scatter point inside anchor icon bounds
    float2 anchorOffset = (float2(rnd2, rnd3) - 0.5) * anchorSize * 0.7;
    float2 startPos = restCenter;
    float2 endPos = anchorCenter + anchorOffset;

    // Curved 3D trajectory with lateral swirl and pop-out toward camera (-Z is closer to viewer)
    float2 travelDir = endPos - startPos;
    float travelLen = max(1.0, length(travelDir));
    float2 perpDir = float2(-travelDir.y, travelDir.x) / travelLen;

    float swirlSign = (rnd1 > 0.5 ? 1.0 : -1.0);
    float swirlAmp = min(220.0, travelLen * 0.26) * (0.35 + 0.65 * rnd2) * SwirlAmount;

    float2 curXY = lerp(startPos, endPos, eased) + perpDir * (swirlSign * swirlAmp * arc);
    // Pop slightly out toward viewer (-Z) during flight, lock to exact z=0 at eased=0
    float curZ = -arc * (140.0 + 180.0 * rnd3);

    // Extrude cube depth during flight, flatten to 0 at exact rest so 2D handoff has zero seam
    float depthFactor = smoothstep(0.0, 0.14, eased);
    float voxelDepth = min(cellW, cellH) * 0.65 * depthFactor;

    // Scale shrinks smoothly as voxels enter the launch icon
    float scaleXY = lerp(1.0, 0.18, eased * eased);
    // Tiny pop boost mid-flight for tactile energy
    scaleXY *= (1.0 + 0.10 * arc);

    float3 localPos = float3(
        input.pos.x * cellW * scaleXY,
        input.pos.y * cellH * scaleXY,
        input.pos.z * voxelDepth
    );

    // 3D tumble rotation peaking mid-flight, returning cleanly to (0,0,0) at eased=0
    float spinEnvelope = sin(eased * 3.14159265) * (1.0 - 0.35 * eased);
    float3 rotAngles = float3(
        (rnd1 - 0.5) * 6.5,
        (rnd2 - 0.5) * 6.5,
        (rnd3 - 0.5) * 5.0
    ) * spinEnvelope * Direction;

    float3 rotPos = RotateEuler(localPos, rotAngles);
    float3 rotNorm = normalize(RotateEuler(input.normal, rotAngles));

    float3 worldPos = float3(curXY, curZ) + rotPos;

    // Exact perspective projection centered on monitor where z = 0 maps 1:1 to exact screen pixels!
    float camZ = 1400.0;
    float2 screenCenter = ScreenSize * 0.5;
    float persp = camZ / max(120.0, camZ + worldPos.z);
    float2 projPx = screenCenter + (worldPos.xy - screenCenter) * persp;

    float ndcX = (projPx.x / ScreenSize.x) * 2.0 - 1.0;
    float ndcY = 1.0 - (projPx.y / ScreenSize.y) * 2.0;

    // Depth for hardware Z-buffer (near = 0, far = 1)
    float ndcZ = saturate((worldPos.z + 600.0) / 1600.0);

    // UV sub-rect within captured window texture
    float2 cellMinUv = float2((float)gx / (float)cols, (float)gy / (float)rows);
    float2 cellMaxUv = float2((float)(gx + 1) / (float)cols, (float)(gy + 1) / (float)rows);
    float2 texUv = lerp(cellMinUv, cellMaxUv, input.faceUv);

    output.pos = float4(ndcX, ndcY, ndcZ, 1.0);
    output.texUv = texUv;
    output.worldNorm = rotNorm;
    output.flight = arc;
    output.alpha = 1.0 - Smooth01((eased - 0.84) / 0.16);
    output.isFront = (input.normal.z < -0.5) ? 1.0 : 0.0;
    return output;
}

Texture2D    WindowTex : register(t0);
SamplerState LinearSmp : register(s0);

float4 PSMain(VSOut input) : SV_TARGET
{
    float4 sampleCol = WindowTex.Sample(LinearSmp, input.texUv);

    // Directional lighting for 3D voxel faces during flight; exact unlit window color when flat (flight == 0)
    float3 lightDir = normalize(float3(-0.35, -0.55, -0.75));
    float ndl = saturate(dot(normalize(input.worldNorm), lightDir));
    float litShade = lerp(0.55, 1.15, ndl);

    // Side faces are slightly darker & catch a crisp holographic teleport accent glow
    float3 baseRgb = sampleCol.rgb;
    float3 shadedRgb = lerp(baseRgb * 0.72, baseRgb, input.isFront) * litShade;
    float3 finalRgb = lerp(baseRgb, shadedRgb, saturate(input.flight * 1.4));

    // Subtle holographic teleport shimmer on edges/sides while in motion
    float3 teleportTint = float3(0.30, 0.78, 1.0);
    float glowAmt = input.flight * lerp(0.45, 0.12, input.isFront);
    finalRgb += teleportTint * glowAmt * sampleCol.a;

    // Premultiplied alpha output for DirectComposition
    float outA = saturate(sampleCol.a) * input.alpha;
    return float4(finalRgb * input.alpha, outA);
}
